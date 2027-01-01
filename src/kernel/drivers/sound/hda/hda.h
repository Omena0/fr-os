/*
 * hda.h - the two halves of the driver for Intel High Definition Audio.
 *
 * A controller (controller.c) is a PCI device. It moves samples between memory and a link,
 * and carries commands to the codecs on that link. A codec (codec.c) is the chip with the
 * converters and the jacks: a graph of widgets, which differs for each model and has to be
 * asked for.
 */
#ifndef HDA_H
#define HDA_H

#include <audio.h>
#include <types.h>

/* The stream on the link that we play. 0 means none. */
#define HDA_STREAM 1u

#define HDA_MAX_CODECS  15u
#define HDA_MAX_DACS    8u
#define HDA_MAX_RATES   8u

struct hda;

/* The outputs of a codec, and the converters that feed them. */
struct hda_output {
    u8 codec;
    u8 dacs[HDA_MAX_DACS];
    unsigned dac_count;
    u32 rates[HDA_MAX_RATES];           /* as in struct audio_device */
};

/* Send a command to a node of a codec. Returns what it answers, or 0 if it does not. */
u32 hda_command(struct hda *hda, unsigned codec, unsigned node, u32 verb);

/* Look for outputs in a codec and connect them. Returns -ENODEV if there are none. */
int hda_codec_setup(struct hda *hda, unsigned codec, struct hda_output *out);
/* Let the converters take HDA_STREAM, in this format. */
void hda_codec_start(struct hda *hda, const struct hda_output *out, u16 format);
void hda_codec_stop(struct hda *hda, const struct hda_output *out);

/* How the controller and the converters call 16-bit stereo at `rate`. */
u16 hda_format(u32 rate);

#endif /* HDA_H */
