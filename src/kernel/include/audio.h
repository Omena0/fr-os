/*
 * audio.h - sound cards, and the one stream of sound that programs write.
 *
 * A card plays a ring of memory over and over, and says when it has played a period of
 * it. audio.c keeps the ring filled ahead of the card, and with silence when the program
 * is late. Programs write 8-bit mono samples at any rate, which become what the card
 * wants. docs/src/drivers/sound.md describes both sides.
 */
#ifndef AUDIO_H
#define AUDIO_H

#include <list.h>
#include <types.h>

struct module;

enum audio_format { AUDIO_U8_MONO, AUDIO_S16_STEREO };

struct audio_device {
    struct module *owner;       /* THIS_MODULE, which stays while it plays */
    const char *name;
    enum audio_format format;
    /* The rates that it can play, the lowest first, with a 0 after the last. */
    const u32 *rates;
    u32 ring_size;              /* in bytes: a power of two, and at least a page */
    u32 period;                 /* and after how many it calls audio_period_done() */
    u32 memory;                 /* GFP_DMA if it reaches only the lowest 16 MiB */
    /* Play the ring from its start. Both are called with interrupts off. */
    int (*start)(struct audio_device *dev, phys_addr_t ring, u32 rate);
    void (*stop)(struct audio_device *dev);
    void *private;

    /* Not for the driver. */
    u8 *ring;
    struct list_head list;
};

int audio_register(struct audio_device *dev);
void audio_unregister(struct audio_device *dev);        /* when it does not play */

/* From the interrupt handler of a card that plays: a period has ended. */
void audio_period_done(struct audio_device *dev);

/* ------------------------------------------------------------ for programs -- */

/* Add samples. Returns how many, which is less than `count` when the ring is full, or
 * -ENODEV if there is no card. */
ssize_t audio_write(const u8 *samples, size_t count);

/* Stop at once, and forget what has not been played. */
void audio_stop(void);

/* The rate of the samples that are written. It counts from the next start. */
void audio_set_rate(u32 rate);

#endif /* AUDIO_H */
