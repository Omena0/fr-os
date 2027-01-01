/*
 * codec.c - finding a way through a codec, from a converter to each output. See hda.h.
 *
 * A node has a list of the nodes that it can take sound from. Starting at a pin, which is
 * where a jack or a speaker is, following these lists leads to a converter (DAC), with
 * mixers and selectors in between.
 */
#include "hda.h"
#include <klog.h>
#include <uapi/errno.h>
#include <vmm.h>

KLOG_SUBSYSTEM("hda");

/* ------------------------------------------------------------ commands ----- */

#define GET_PARAMETER(n)    (0xF0000u | (n))
#define   PARAM_NODES         0x04u     /* the first one below, and how many */
#define   PARAM_GROUP_TYPE    0x05u
#define     GROUP_AUDIO         0x01u
#define   PARAM_WIDGET        0x09u
#define   PARAM_RATES         0x0Au
#define   PARAM_PIN           0x0Cu
#define     PIN_HEADPHONE       (1u << 3)
#define     PIN_OUTPUT          (1u << 4)
#define     PIN_AMPLIFIER       (1u << 16)  /* an external one, with a switch (EAPD) */
#define   PARAM_INPUT_AMP     0x0Du
#define   PARAM_CONNECTIONS   0x0Eu
#define     CONNECTIONS_LONG    (1u << 7)   /* 16 bits for each, and not 8 */
#define   PARAM_OUTPUT_AMP    0x12u
#define GET_CONNECTIONS(n)  (0xF0200u | (n))
#define GET_PIN_DEFAULT     0xF1C00u

#define SET_CONNECTION(n)   (0x70100u | (n))
#define SET_POWER_ON        0x70500u
#define SET_STREAM(n)       (0x70600u | (n) << 4)
#define SET_PIN(n)          (0x70700u | (n))
#define   PIN_ENABLE_OUTPUT   0x40u
#define   PIN_ENABLE_HEADPHONE 0x80u
#define SET_EXTERNAL_AMP_ON 0x70C02u
#define SET_FORMAT(n)       (0x20000u | (n))
#define SET_AMP(n)          (0x30000u | (n))
#define   AMP_OUTPUT          0x8000u
#define   AMP_INPUT(n)        (0x4000u | (n) << 8)
#define   AMP_BOTH_SIDES      0x3000u

/* PARAM_WIDGET */
#define WIDGET_HAS_INPUT_AMP    (1u << 1)
#define WIDGET_HAS_OUTPUT_AMP   (1u << 2)
#define WIDGET_OWN_AMP          (1u << 3)   /* and not the parameters of the group */
#define WIDGET_OWN_FORMAT       (1u << 4)
#define WIDGET_HAS_CONNECTIONS  (1u << 8)
#define WIDGET_DIGITAL          (1u << 9)
#define WIDGET_HAS_POWER        (1u << 10)
#define WIDGET_TYPE(caps)       ((caps) >> 20 & 0xF)

enum widget_type { WIDGET_DAC = 0, WIDGET_MIXER = 2, WIDGET_SELECTOR = 3, WIDGET_PIN = 4 };

/* GET_PIN_DEFAULT: what the maker of the machine has connected to a pin. */
#define DEFAULT_CONNECTION(config)  ((config) >> 30)
#define   NOT_CONNECTED               1u
#define DEFAULT_DEVICE(config)      ((config) >> 20 & 0xF)
#define   DEVICE_HEADPHONES           2u    /* 0 is a line output, and 1 a speaker */

/* --------------------------------------------------------------- graph ----- */

#define MAX_NODES       256u
#define MAX_CONNECTIONS 32u
#define MAX_DEPTH       6u

struct graph {
    struct hda *hda;
    struct hda_output *out;
    unsigned codec, group;
    u32 rates;                  /* those that all converters have */
    bool used[MAX_NODES];       /* the node is part of a way to a converter */
};

static u32 ask(const struct graph *g, unsigned node, u32 verb)
{
    return hda_command(g->hda, g->codec, node, verb);
}

/* The nodes that `node` can take sound from. An entry can also stand for all nodes from
 * the one before up to itself. */
static unsigned connections(const struct graph *g, unsigned node, u8 list[MAX_CONNECTIONS])
{
    u32 length = ask(g, node, GET_PARAMETER(PARAM_CONNECTIONS)), word = 0;
    unsigned bits = length & CONNECTIONS_LONG ? 16 : 8, count = 0;
    unsigned in_word = 32 / bits, entries = length & 0x7F;

    for (unsigned i = 0; i < entries; i++) {
        unsigned entry, to;
        bool is_range;

        if (i % in_word == 0)
            word = ask(g, node, GET_CONNECTIONS(i));
        entry = word >> (i % in_word * bits) & ((1u << bits) - 1);
        is_range = entry >> (bits - 1);
        to = entry & ((1u << (bits - 1)) - 1);
        if (to >= MAX_NODES)
            break;
        for (unsigned n = is_range && count ? list[count - 1] + 1u : to; n <= to; n++) {
            if (count == MAX_CONNECTIONS)
                return count;
            list[count++] = (u8)n;
        }
    }
    return count;
}

/* Turn an amplifier on, without making the sound louder or quieter. */
static void open_amp(const struct graph *g, unsigned node, u32 caps, u32 parameter, u32 which)
{
    u32 amp = ask(g, caps & WIDGET_OWN_AMP ? node : g->group, GET_PARAMETER(parameter));

    ask(g, node, SET_AMP(which | AMP_BOTH_SIDES | (amp & 0x7F)));
}

static void open_node(struct graph *g, unsigned node, u32 caps, unsigned input)
{
    g->used[node] = true;
    if (caps & WIDGET_HAS_POWER)
        ask(g, node, SET_POWER_ON);
    if (caps & WIDGET_HAS_OUTPUT_AMP)
        open_amp(g, node, caps, PARAM_OUTPUT_AMP, AMP_OUTPUT);
    if (caps & WIDGET_HAS_INPUT_AMP && WIDGET_TYPE(caps) != WIDGET_DAC)
        open_amp(g, node, caps, PARAM_INPUT_AMP, AMP_INPUT(input));
}

static bool add_dac(struct graph *g, unsigned node, u32 caps)
{
    struct hda_output *out = g->out;

    if (out->dac_count == HDA_MAX_DACS)
        return false;
    out->dacs[out->dac_count++] = (u8)node;
    g->rates &= ask(g, caps & WIDGET_OWN_FORMAT ? node : g->group,
                    GET_PARAMETER(PARAM_RATES));
    return true;
}

/* Connect `node` to a converter. Two outputs can share a part of the way. */
static bool connect(struct graph *g, unsigned node, unsigned depth)
{
    u32 caps = ask(g, node, GET_PARAMETER(PARAM_WIDGET));
    u8 list[MAX_CONNECTIONS];
    unsigned count;

    if (g->used[node])
        return true;
    if (caps & WIDGET_DIGITAL)
        return false;
    switch (WIDGET_TYPE(caps)) {
    case WIDGET_DAC:
        if (!add_dac(g, node, caps))
            return false;
        open_node(g, node, caps, 0);
        return true;
    case WIDGET_PIN:
        if (depth)              /* that would be an input */
            return false;
        break;
    case WIDGET_MIXER:
    case WIDGET_SELECTOR:
        break;
    default:
        return false;
    }
    if (depth == MAX_DEPTH || !(caps & WIDGET_HAS_CONNECTIONS))
        return false;
    count = connections(g, node, list);
    for (unsigned i = 0; i < count; i++) {
        if (!connect(g, list[i], depth + 1))
            continue;
        /* A mixer takes all of its inputs, and the others stay muted. */
        if (count > 1 && WIDGET_TYPE(caps) != WIDGET_MIXER)
            ask(g, node, SET_CONNECTION(i));
        open_node(g, node, caps, i);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------- outputs ----- */

static bool is_output(const struct graph *g, unsigned node, u32 *pin)
{
    u32 caps = ask(g, node, GET_PARAMETER(PARAM_WIDGET)), config;

    if (WIDGET_TYPE(caps) != WIDGET_PIN || caps & WIDGET_DIGITAL)
        return false;
    *pin = ask(g, node, GET_PARAMETER(PARAM_PIN));
    config = ask(g, node, GET_PIN_DEFAULT);
    return *pin & PIN_OUTPUT && DEFAULT_CONNECTION(config) != NOT_CONNECTED &&
           DEFAULT_DEVICE(config) <= DEVICE_HEADPHONES;
}

static void setup_group(struct graph *g)
{
    u32 nodes = ask(g, g->group, GET_PARAMETER(PARAM_NODES)), pin;
    unsigned first = nodes >> 16 & 0xFF, end = first + (nodes & 0xFF);

    ask(g, g->group, SET_POWER_ON);
    for (unsigned node = first; node < end && node < MAX_NODES; node++) {
        if (!is_output(g, node, &pin) || !connect(g, node, 0))
            continue;
        ask(g, node, SET_PIN(PIN_ENABLE_OUTPUT |
                             (pin & PIN_HEADPHONE ? PIN_ENABLE_HEADPHONE : 0)));
        if (pin & PIN_AMPLIFIER)
            ask(g, node, SET_EXTERNAL_AMP_ON);
        klog(KLOG_DEBUG, "codec %u: output at node %u", g->codec, node);
    }
}

/* In the order of their bits in PARAM_RATES. */
static const struct {
    u32 rate;
    u16 format;
} formats[] = {
    /* 44100 or 48000, times and divided by something */
    { 8000, 0x0500 }, { 11025, 0x4300 }, { 16000, 0x0200 }, { 22050, 0x4100 },
    { 32000, 0x0A00 }, { 44100, 0x4000 }, { 48000, 0x0000 },
};

_Static_assert(ARRAY_SIZE(formats) < HDA_MAX_RATES, "there is a 0 after the last rate");

u16 hda_format(u32 rate)
{
    const u16 bits_16_stereo = 0x0011;

    for (size_t i = 0; i < ARRAY_SIZE(formats); i++)
        if (formats[i].rate == rate)
            return formats[i].format | bits_16_stereo;
    return bits_16_stereo;
}

int hda_codec_setup(struct hda *hda, unsigned codec, struct hda_output *out)
{
    struct graph *g = kmalloc_zeroed(sizeof(*g));
    unsigned count = 0;
    u32 groups;

    if (!g)
        return -ENOMEM;
    *out = (struct hda_output){ .codec = (u8)codec };
    g->hda = hda;
    g->out = out;
    g->codec = codec;
    g->rates = ~0u;
    groups = ask(g, 0, GET_PARAMETER(PARAM_NODES));
    for (unsigned i = 0; i < (groups & 0xFF) && !out->dac_count; i++) {
        g->group = (groups >> 16 & 0xFF) + i;
        if ((ask(g, g->group, GET_PARAMETER(PARAM_GROUP_TYPE)) & 0xFF) == GROUP_AUDIO)
            setup_group(g);
    }
    for (size_t i = 0; i < ARRAY_SIZE(formats); i++)
        if (g->rates & 1u << i)
            out->rates[count++] = formats[i].rate;
    kfree(g, sizeof(*g));
    return out->dac_count && count ? 0 : -ENODEV;
}

/* ------------------------------------------------------------- playing ----- */

void hda_codec_start(struct hda *hda, const struct hda_output *out, u16 format)
{
    for (unsigned i = 0; i < out->dac_count; i++) {
        hda_command(hda, out->codec, out->dacs[i], SET_FORMAT(format));
        hda_command(hda, out->codec, out->dacs[i], SET_STREAM(HDA_STREAM));
    }
}

void hda_codec_stop(struct hda *hda, const struct hda_output *out)
{
    for (unsigned i = 0; i < out->dac_count; i++)
        hda_command(hda, out->codec, out->dacs[i], SET_STREAM(0u));
}
