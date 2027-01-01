/*
 * report.c - the language that devices describe their reports in, and what the reports of
 * keyboards, mice and tablets say. See hid.h.
 */
#include "hid.h"
#include <input.h>
#include <kstring.h>
#include <uapi/errno.h>

/* ---------------------------------------------------------- description ---- */

/* The first byte of an item, without the two bits for its length. */
enum item {
    ITEM_INPUT = 0x80, ITEM_OUTPUT = 0x90, ITEM_COLLECTION = 0xA0, ITEM_FEATURE = 0xB0,
    ITEM_END_COLLECTION = 0xC0,
    ITEM_PAGE = 0x04, ITEM_MIN = 0x14, ITEM_MAX = 0x24, ITEM_SIZE = 0x74, ITEM_REPORT = 0x84,
    ITEM_COUNT = 0x94, ITEM_PUSH = 0xA4, ITEM_POP = 0xB4,
    ITEM_USAGE = 0x08, ITEM_USAGE_MIN = 0x18, ITEM_USAGE_MAX = 0x28,
};
#define ITEM_LONG               0xFE
#define COLLECTION_APPLICATION  1

/* Of an input or output. */
#define FIELD_CONSTANT          (1u << 0)       /* only fills a gap */
#define FIELD_VARIABLE          (1u << 1)       /* or else it is an array */
#define FIELD_RELATIVE          (1u << 2)

#define MAX_PUSH                4
#define MAX_REPORTS             16

/* What stays until it is changed. */
struct globals {
    u32 page;
    s32 min, max;
    u32 max_unsigned;
    u32 size, count;
    u8 report;
};

/* What is for the next field only. */
struct locals {
    u32 usages[HID_MAX_USAGES], min, max;
    unsigned count;
};

struct parser {
    struct hid *hid;
    struct globals now, stack[MAX_PUSH];
    struct locals locals;
    unsigned depth;
    u32 application;
    unsigned collections;
    /* How long each report is so far, in bits. */
    struct { u8 report; bool output; u32 bits; } reports[MAX_REPORTS];
    unsigned report_count;
};

static bool is_for_us(u32 application)
{
    return application == HID_POINTER || application == HID_MOUSE ||
           application == HID_KEYBOARD || application == HID_KEYPAD ||
           application == HID_CONSUMER_CONTROL;
}

static u32 *report_bits(struct parser *p, bool output)
{
    for (unsigned i = 0; i < p->report_count; i++)
        if (p->reports[i].report == p->now.report && p->reports[i].output == output)
            return &p->reports[i].bits;
    if (p->report_count == MAX_REPORTS)
        return NULL;
    p->reports[p->report_count].report = p->now.report;
    p->reports[p->report_count].output = output;
    p->reports[p->report_count].bits = 0;
    return &p->reports[p->report_count++].bits;
}

static int add_field(struct parser *p, bool output, u32 flags)
{
    struct hid *hid = p->hid;
    const struct globals *g = &p->now;
    u32 *bits = report_bits(p, output), at;
    struct hid_field *f;

    if (!bits || g->size > 32 || g->count > HID_MAX_REPORT * 8 ||
        *bits + g->size * g->count > HID_MAX_REPORT * 8)
        return -EINVAL;
    at = *bits;
    *bits += g->size * g->count;
    if (!output)
        hid->input_size = MAX(hid->input_size, (size_t)(*bits + 7) / 8);
    if (flags & FIELD_CONSTANT || !g->size || !g->count || !is_for_us(p->application) ||
        (!p->locals.count && !p->locals.max) || hid->field_count == HID_MAX_FIELDS)
        return 0;
    f = &hid->fields[hid->field_count++];
    *f = (struct hid_field){
        .report = g->report, .output = output, .is_array = !(flags & FIELD_VARIABLE),
        .is_relative = flags & FIELD_RELATIVE, .at = (u16)at, .count = (u16)g->count,
        .size = (u8)g->size, .min = g->min, .max = g->max,
        .usage_min = p->locals.min, .usage_max = p->locals.max,
        .usage_count = p->locals.count, .application = p->application,
    };
    /* Some devices write 255 as one byte, which is -1. */
    if (f->min >= 0 && f->max < f->min)
        f->max = (s32)g->max_unsigned;
    memcpy(f->usages, p->locals.usages, sizeof(f->usages));
    return 0;
}

/* A usage can have its page with it. */
static u32 full_usage(const struct parser *p, u32 value, unsigned length)
{
    return length == 4 ? value : HID_USAGE(p->now.page, value);
}

static int parse_item(struct parser *p, u8 item, u32 value, s32 number, unsigned length)
{
    struct locals *l = &p->locals;
    int rc = 0;

    switch (item) {
    case ITEM_PAGE: p->now.page = value & 0xFFFF; return 0;
    case ITEM_MIN: p->now.min = number; return 0;
    case ITEM_MAX: p->now.max = number; p->now.max_unsigned = value; return 0;
    case ITEM_SIZE: p->now.size = value; return 0;
    case ITEM_COUNT: p->now.count = value; return 0;
    case ITEM_REPORT:
        p->now.report = (u8)value;
        p->hid->has_numbers = true;
        return value && value < 256 ? 0 : -EINVAL;
    case ITEM_PUSH:
        if (p->depth == MAX_PUSH)
            return -EINVAL;
        p->stack[p->depth++] = p->now;
        return 0;
    case ITEM_POP:
        if (!p->depth)
            return -EINVAL;
        p->now = p->stack[--p->depth];
        return 0;
    case ITEM_USAGE:
        if (l->count < HID_MAX_USAGES)
            l->usages[l->count++] = full_usage(p, value, length);
        return 0;
    case ITEM_USAGE_MIN: l->min = full_usage(p, value, length); return 0;
    case ITEM_USAGE_MAX: l->max = full_usage(p, value, length); return 0;
    case ITEM_COLLECTION:
        if (!p->collections++ || value == COLLECTION_APPLICATION)
            p->application = l->count ? l->usages[0] : 0;
        break;
    case ITEM_END_COLLECTION:
        if (!p->collections)
            return -EINVAL;
        if (!--p->collections)
            p->application = 0;
        break;
    case ITEM_INPUT:
    case ITEM_OUTPUT:
        rc = add_field(p, item == ITEM_OUTPUT, value);
        break;
    case ITEM_FEATURE:
        break;
    default:                    /* units and names, which do not matter */
        return 0;
    }
    *l = (struct locals){ .count = 0 };
    return rc;
}

/* The usage of a value of a field, or that an array has for the number `i`. */
static u32 field_usage(const struct hid_field *f, u32 i)
{
    if (f->usage_count)
        return f->is_array && i >= f->usage_count
                   ? 0 : f->usages[MIN(i, (u32)f->usage_count - 1)];
    return i <= f->usage_max - f->usage_min ? f->usage_min + i : 0;
}

static bool field_is_keys(const struct hid_field *f)
{
    u32 page = HID_PAGE(field_usage(f, 0));

    return page == HID_PAGE_KEYS || page == HID_PAGE_CONSUMER;
}

int hid_parse(struct hid *hid, const u8 *descriptor, size_t size)
{
    struct parser p = { .hid = hid };
    size_t at = 0;

    memset(hid, 0, sizeof(*hid));
    while (at < size) {
        u8 head = descriptor[at++];
        unsigned length = (head & 3) == 3 ? 4 : head & 3;
        u32 value = 0;
        s32 number;
        int rc;

        if (head == ITEM_LONG) {
            if (size - at < 2)
                return -EINVAL;
            at += 2u + descriptor[at];
            continue;
        }
        if (size - at < length)
            return -EINVAL;
        for (unsigned i = 0; i < length; i++)
            value |= (u32)descriptor[at + i] << 8 * i;
        at += length;
        number = length == 1 ? (s8)value : length == 2 ? (s16)value : (s32)value;
        rc = parse_item(&p, head & 0xFC, value, number, length);
        if (rc < 0)
            return rc;
    }
    hid->input_size += hid->has_numbers;
    for (unsigned i = 0; i < hid->field_count; i++) {
        const struct hid_field *f = &hid->fields[i];

        if (f->output)
            continue;
        if (field_is_keys(f))
            hid->has_keys = true;
        for (u32 n = 0; !f->is_array && n < f->count; n++)
            if (field_usage(f, n) == HID_X)
                hid->has_pointer = true;
    }
    return hid->has_keys || hid->has_pointer ? 0 : -ENODEV;
}

/* ---------------------------------------------------------------- keys ----- */

/* The numbers of HID_PAGE_KEYS. */
static const u8 keys[] = {
    [0x04] = KEY_A, KEY_B, KEY_C, KEY_D, KEY_E, KEY_F, KEY_G, KEY_H, KEY_I, KEY_J, KEY_K,
    KEY_L, KEY_M, KEY_N, KEY_O, KEY_P, KEY_Q, KEY_R, KEY_S, KEY_T, KEY_U, KEY_V, KEY_W, KEY_X,
    KEY_Y, KEY_Z, KEY_1, KEY_2, KEY_3, KEY_4, KEY_5, KEY_6, KEY_7, KEY_8, KEY_9, KEY_0,
    KEY_ENTER, KEY_ESC, KEY_BACKSPACE, KEY_TAB, KEY_SPACE, KEY_MINUS, KEY_EQUAL,
    KEY_LEFTBRACE, KEY_RIGHTBRACE, KEY_BACKSLASH,
    KEY_BACKSLASH,              /* the same key on keyboards that are not from the US */
    KEY_SEMICOLON, KEY_APOSTROPHE, KEY_GRAVE, KEY_COMMA, KEY_DOT, KEY_SLASH, KEY_CAPSLOCK,
    KEY_F1, KEY_F2, KEY_F3, KEY_F4, KEY_F5, KEY_F6, KEY_F7, KEY_F8, KEY_F9, KEY_F10, KEY_F11,
    KEY_F12, KEY_SYSRQ, KEY_SCROLLLOCK, KEY_PAUSE, KEY_INSERT, KEY_HOME, KEY_PAGEUP,
    KEY_DELETE, KEY_END, KEY_PAGEDOWN, KEY_RIGHT, KEY_LEFT, KEY_DOWN, KEY_UP, KEY_NUMLOCK,
    KEY_KPSLASH, KEY_KPASTERISK, KEY_KPMINUS, KEY_KPPLUS, KEY_KPENTER, KEY_KP1, KEY_KP2,
    KEY_KP3, KEY_KP4, KEY_KP5, KEY_KP6, KEY_KP7, KEY_KP8, KEY_KP9, KEY_KP0, KEY_KPDOT,
    KEY_102ND, KEY_MENU,
    [0x7F] = KEY_MUTE, KEY_VOLUMEUP, KEY_VOLUMEDOWN,
    [0xE0] = KEY_LEFTCTRL, KEY_LEFTSHIFT, KEY_LEFTALT, KEY_LEFTMETA, KEY_RIGHTCTRL,
    KEY_RIGHTSHIFT, KEY_RIGHTALT, KEY_RIGHTMETA,
};

_Static_assert(ARRAY_SIZE(keys) == 0xE8, "the last one is the right Meta key");

#define TOO_MANY_KEYS   HID_USAGE(HID_PAGE_KEYS, 1)

static unsigned key_of(u32 usage)
{
    switch (usage) {
    case HID_USAGE(HID_PAGE_CONSUMER, 0xE2): return KEY_MUTE;
    case HID_USAGE(HID_PAGE_CONSUMER, 0xE9): return KEY_VOLUMEUP;
    case HID_USAGE(HID_PAGE_CONSUMER, 0xEA): return KEY_VOLUMEDOWN;
    }
    return HID_PAGE(usage) == HID_PAGE_KEYS && (usage & 0xFFFF) < ARRAY_SIZE(keys)
               ? keys[usage & 0xFFFF] : 0;
}

static void say_key(u32 usage, bool down)
{
    unsigned key = key_of(usage);

    if (key)
        keyboard_key(key, down);
}

/* ------------------------------------------------------------- reports ----- */

static u32 read_bits(const u8 *data, size_t size, u32 at, unsigned count)
{
    u32 value = 0;

    for (unsigned i = 0; i < count; i++, at++)
        if (at / 8 < size && data[at / 8] >> (at % 8) & 1)
            value |= 1u << i;
    return value;
}

static s32 read_value(const struct hid_field *f, const u8 *data, size_t size, unsigned i)
{
    u32 value = read_bits(data, size, f->at + i * f->size, f->size);

    if (f->min < 0 && f->size < 32 && value >> (f->size - 1))
        value |= ~0u << f->size;
    return (s32)value;
}

static bool contains(const u32 *list, unsigned count, u32 value)
{
    for (unsigned i = 0; i < count; i++)
        if (list[i] == value)
            return true;
    return false;
}

static void keys_from_array(struct hid_field *f, const u8 *data, size_t size)
{
    u32 on[HID_MAX_ARRAY] = { 0 };
    unsigned count = MIN((unsigned)f->count, (unsigned)HID_MAX_ARRAY);

    for (unsigned i = 0; i < count; i++) {
        s32 value = read_value(f, data, size, i);

        if (value >= f->min && value <= f->max)
            on[i] = field_usage(f, (u32)(value - f->min));
        if (on[i] == TOO_MANY_KEYS)
            return;             /* it does not know which ones */
    }
    for (unsigned i = 0; i < count; i++)
        if (f->on[i] && !contains(on, count, f->on[i]))
            say_key(f->on[i], false);
    for (unsigned i = 0; i < count; i++)
        if (on[i] && !contains(f->on, count, on[i]))
            say_key(on[i], true);
    memcpy(f->on, on, sizeof(on));
}

static void keys_from_bits(struct hid *hid, const struct hid_field *f, const u8 *data,
                           size_t size)
{
    for (unsigned i = 0; i < f->count; i++) {
        u32 usage = field_usage(f, i), number = usage & 0xFF;
        bool on = read_value(f, data, size, i) != 0;

        /* Keys of other pages can have the number of one that is down. Saying twice that a
         * key is up does no harm. */
        if (HID_PAGE(usage) != HID_PAGE_KEYS) {
            say_key(usage, on);
            continue;
        }
        if ((hid->down[number / 64] >> (number % 64) & 1) == on)
            continue;
        hid->down[number / 64] ^= 1ull << (number % 64);
        say_key(usage, on);
    }
}

struct movement {
    bool any, is_place;
    s32 dx, dy, wheel;
};

static void pointer_from(struct hid *hid, const struct hid_field *f, const u8 *data, size_t size,
                         struct movement *m)
{
    for (unsigned i = 0; i < f->count; i++) {
        u32 usage = field_usage(f, i), button = (usage & 0xFFFF) - 1;
        s32 value = read_value(f, data, size, i);

        if (HID_PAGE(usage) == HID_PAGE_BUTTONS && button < 32) {
            m->any = true;
            hid->buttons = (hid->buttons & ~(1u << button)) | (value ? 1u << button : 0);
        } else if (usage == HID_WHEEL) {
            m->any = true;
            m->wheel += value;
        } else if (usage == HID_X || usage == HID_Y) {
            u32 place = (u32)(MAX(MIN(value, f->max), f->min) - f->min);

            m->any = true;
            m->is_place |= !f->is_relative;
            if (f->is_relative) {
                *(usage == HID_X ? &m->dx : &m->dy) += value;
            } else if (usage == HID_X) {
                hid->x = place;
                hid->max_x = (u32)(f->max - f->min);
            } else {
                hid->y = place;
                hid->max_y = (u32)(f->max - f->min);
            }
        }
    }
}

void hid_input(struct hid *hid, const u8 *report, size_t size)
{
    u8 number = hid->has_numbers && size ? report[0] : 0;
    struct movement m = { .any = false };

    if (hid->has_numbers && size) {
        report++;
        size--;
    }
    for (unsigned i = 0; i < hid->field_count; i++) {
        struct hid_field *f = &hid->fields[i];

        /* One that was cut off would release keys. */
        if (f->output || f->report != number || (size_t)f->at + f->size * f->count > size * 8)
            continue;
        if (!field_is_keys(f)) {
            if (!f->is_array)
                pointer_from(hid, f, report, size, &m);
        } else if (f->is_array) {
            keys_from_array(f, report, size);
        } else {
            keys_from_bits(hid, f, report, size);
        }
    }
    if (!m.any || !hid->has_pointer)
        return;
    /* The first three buttons are in the order of BUTTON_*. */
    if (m.is_place)
        pointer_place(hid->x, hid->y, hid->max_x, hid->max_y, m.wheel, hid->buttons & 7);
    else
        pointer_move(m.dx, m.dy, m.wheel, hid->buttons & 7);
}

size_t hid_leds(const struct hid *hid, unsigned leds, u8 report[HID_MAX_REPORT])
{
    const struct hid_field *first = NULL;
    u32 bits = 0;

    memset(report, 0, HID_MAX_REPORT);
    for (unsigned i = 0; i < hid->field_count; i++) {
        const struct hid_field *f = &hid->fields[i];

        if (!f->output || f->is_array || HID_PAGE(field_usage(f, 0)) != HID_PAGE_LEDS ||
            (first && f->report != first->report))
            continue;
        if (!first)
            first = f;
        /* Num Lock, Caps Lock and Scroll Lock are 1 to 3, as the bits of LED_*. */
        for (unsigned n = 0; n < f->count; n++) {
            u32 led = (field_usage(f, n) & 0xFFFF) - 1, at = f->at + n * f->size + 8;

            if (led < 3 && leds >> led & 1 && at / 8 < HID_MAX_REPORT)
                report[at / 8] |= (u8)(1u << (at % 8));
        }
        bits = MAX(bits, (u32)(f->at + f->size * f->count));
    }
    if (!first)
        return 0;
    report[0] = first->report;
    return MIN((size_t)(bits + 7) / 8 + 1, (size_t)HID_MAX_REPORT);
}
