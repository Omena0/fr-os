/*
 * audio.c - the stream of sound between programs and the sound card. See audio.h.
 */
#include <audio.h>
#include <klog.h>
#include <kstring.h>
#include <module.h>
#include <pmm.h>
#include <spinlock.h>
#include <types.h>
#include <uapi/errno.h>
#include <vmm.h>

KLOG_SUBSYSTEM("audio");

#define DEFAULT_RATE 22050u
/* The card starts when this many periods are full, so that it does not catch up with the
 * program at once. */
#define PERIODS_AHEAD 2u

/* The position between two samples of the program, as a fixed-point number. */
#define ONE_SAMPLE (1u << 16)

static struct list_head devices = LIST_HEAD_INIT(devices);
static spinlock_t lock = SPINLOCK_INIT;         /* for everything here */

static struct {
    struct audio_device *dev;   /* NULL until something is written */
    bool playing;
    u32 rate;                   /* of the program */
    u32 step;                   /* samples of the program for each one of the card */
    u32 phase;                  /* how far the card is past `sample` */
    u8 sample;
    /* In bytes since the start. Their remainders are places in the ring. */
    u64 written, played;
} stream = { .rate = DEFAULT_RATE };

/* ----------------------------------------------------------------- ring ----- */

static u32 frame_size(const struct audio_device *dev)
{
    return dev->format == AUDIO_S16_STEREO ? 4 : 1;
}

static void put_frame(struct audio_device *dev, u64 at, u8 sample)
{
    u8 *frame = dev->ring + at % dev->ring_size;

    if (dev->format == AUDIO_S16_STEREO)
        ((s16 *)frame)[0] = ((s16 *)frame)[1] = (s16)((sample - 128) * 256);
    else
        *frame = sample;
}

static void fill_silence(struct audio_device *dev, u64 from, u64 to)
{
    for (; from < to; from += frame_size(dev))
        put_frame(dev, from, 128);
}

/* --------------------------------------------------------------- stream ----- */

/* The rate of the card that is nearest to `rate`. */
static u32 card_rate(const struct audio_device *dev, u32 rate)
{
    u32 best = dev->rates[0];

    for (const u32 *r = dev->rates; *r; r++)
        if ((*r > rate ? *r - rate : rate - *r) < (best > rate ? best - rate : rate - best))
            best = *r;
    return best;
}

static int stream_open(void)
{
    struct audio_device *dev;

    if (stream.dev)
        return 0;
    if (list_empty(&devices))
        return -ENODEV;
    dev = list_entry(devices.next, struct audio_device, list);
    if (!module_get(dev->owner))
        return -ENODEV;
    stream.dev = dev;
    stream.step = (u32)(((u64)stream.rate << 16) / card_rate(dev, stream.rate));
    stream.phase = ONE_SAMPLE;
    stream.written = stream.played = 0;
    fill_silence(dev, 0, dev->ring_size);
    return 0;
}

static void stream_close(void)
{
    struct audio_device *dev = stream.dev;

    if (!dev)
        return;
    if (stream.playing)
        dev->stop(dev);
    stream.playing = false;
    stream.dev = NULL;
    module_put(dev->owner);
}

static size_t stream_fill(const u8 *samples, size_t count)
{
    struct audio_device *dev = stream.dev;
    size_t used = 0;

    for (;;) {
        for (; stream.phase >= ONE_SAMPLE; stream.phase -= ONE_SAMPLE) {
            if (used == count)
                return used;
            stream.sample = samples[used++];
        }
        if (stream.written - stream.played > dev->ring_size - frame_size(dev))
            return used;
        put_frame(dev, stream.written, stream.sample);
        stream.written += frame_size(dev);
        stream.phase += stream.step;
    }
}

ssize_t audio_write(const u8 *samples, size_t count)
{
    u64 flags = spinlock_irqsave(&lock);
    ssize_t rc = stream_open();

    if (rc == 0) {
        struct audio_device *dev = stream.dev;

        rc = (ssize_t)stream_fill(samples, count);
        if (!stream.playing && stream.written >= PERIODS_AHEAD * (u64)dev->period) {
            int error = dev->start(dev, virt_to_phys_direct((virt_addr_t)dev->ring),
                                   card_rate(dev, stream.rate));

            stream.playing = error == 0;
            if (error) {
                stream_close();
                rc = error;
            }
        }
    }
    spinlock_unlock_irqrestore(&lock, flags);
    return rc;
}

void audio_stop(void)
{
    u64 flags = spinlock_irqsave(&lock);

    stream_close();
    spinlock_unlock_irqrestore(&lock, flags);
}

void audio_set_rate(u32 rate)
{
    u64 flags = spinlock_irqsave(&lock);

    stream.rate = rate;
    spinlock_unlock_irqrestore(&lock, flags);
}

/* ---------------------------------------------------------------- cards ----- */

void audio_period_done(struct audio_device *dev)
{
    u64 flags = spinlock_irqsave(&lock);

    if (stream.playing && stream.dev == dev) {
        u64 needed;

        stream.played += dev->period;
        needed = stream.played + dev->period;
        if (stream.written < needed) {
            fill_silence(dev, MAX(stream.written, stream.played), needed);
            stream.written = needed;
        }
    }
    spinlock_unlock_irqrestore(&lock, flags);
}
EXPORT_SYMBOL(audio_period_done);

static unsigned ring_order(const struct audio_device *dev)
{
    unsigned order = 0;

    while ((PAGE_SIZE << order) < dev->ring_size)
        order++;
    return order;
}

int audio_register(struct audio_device *dev)
{
    struct page *pages = pmm_alloc_pages(ring_order(dev), GFP_KERNEL | dev->memory);
    u64 flags;

    if (!pages)
        return -ENOMEM;
    dev->ring = phys_to_virt(page_to_phys(pages));
    flags = spinlock_irqsave(&lock);
    list_add_tail(&dev->list, &devices);
    spinlock_unlock_irqrestore(&lock, flags);
    klog(KLOG_INFO, "%s: %s", dev->name,
         dev->format == AUDIO_S16_STEREO ? "16 bits, stereo" : "8 bits, mono");
    return 0;
}
EXPORT_SYMBOL(audio_register);

void audio_unregister(struct audio_device *dev)
{
    u64 flags = spinlock_irqsave(&lock);

    list_del(&dev->list);
    spinlock_unlock_irqrestore(&lock, flags);
    pmm_free_pages(phys_to_page(virt_to_phys_direct((virt_addr_t)dev->ring)),
                   ring_order(dev));
}
EXPORT_SYMBOL(audio_unregister);
