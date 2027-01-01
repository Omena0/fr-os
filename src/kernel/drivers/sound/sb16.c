/*
 * sb16.c - Creative Sound Blaster 16, a sound card for the ISA bus.
 *
 * It plays 8-bit mono with channel 1 of the 8237 DMA controller and IRQ 5, at the
 * addresses that the card has by default. The DSP gets a command and its arguments one
 * byte at a time, and tells in a status register when it is ready for the next.
 */
#include "sb16.h"
#include <audio.h>
#include <interrupt.h>
#include <io.h>
#include <klog.h>
#include <module.h>
#include <pmm.h>
#include <types.h>
#include <uapi/errno.h>

MODULE_DESCRIPTION("Creative Sound Blaster 16");

KLOG_SUBSYSTEM("sb16");

#define RING_SIZE   16384u
#define PERIOD      4096u
#define MAX_POLLS   50000u

/* ------------------------------------------------------------------ dsp ----- */

static int dsp_write(u8 byte)
{
    for (unsigned i = 0; i < MAX_POLLS; i++) {
        if (!(inb(SB16_DSP_WSTAT) & DSP_BUSY)) {
            outb(SB16_DSP_WRITE, byte);
            return 0;
        }
        pause_cpu();
    }
    klog(KLOG_WARN, "the DSP does not take 0x%02x", byte);
    return -EIO;
}

static int dsp_read(void)
{
    for (unsigned i = 0; i < MAX_POLLS; i++) {
        if (inb(SB16_DSP_RSTAT) & DSP_HAS_DATA)
            return inb(SB16_DSP_READ);
        pause_cpu();
    }
    return -EIO;
}

static int dsp_reset(void)
{
    outb(SB16_DSP_RESET, 1);
    /* It needs 3 us, and each of these takes about 1 us. */
    for (int i = 0; i < 10; i++)
        io_wait();
    outb(SB16_DSP_RESET, 0);
    return dsp_read() == DSP_READY ? 0 : -ENODEV;
}

static void mixer_write(u8 reg, u8 value)
{
    outb(SB16_MIXER_INDEX, reg);
    outb(SB16_MIXER_DATA, value);
}

/* ------------------------------------------------------------------ dma ----- */

/* Let the DMA controller go around the ring. It must not cross a multiple of 64 KiB, and
 * memory of the page allocator does not at this size. */
static void dma_start(phys_addr_t ring)
{
    u32 last = RING_SIZE - 1;

    outb(DMA_MASK_REG, DMA1_MASK_CH1_SET);
    outb(DMA_CLEAR_FLIPFLOP, 0);        /* the low byte comes first */
    outb(DMA1_BASE_ADDR, (u8)ring);
    outb(DMA1_BASE_ADDR, (u8)(ring >> 8));
    outb(DMA1_BASE_COUNT, (u8)last);
    outb(DMA1_BASE_COUNT, (u8)(last >> 8));
    outb(DMA1_PAGE, (u8)(ring >> 16));
    outb(DMA_MODE_REG, DMA1_MODE_PLAY_RING);
    outb(DMA_MASK_REG, DMA1_MASK_CH1_CLR);
}

/* ----------------------------------------------------------------- card ----- */

static int sb16_start(struct audio_device *dev, phys_addr_t ring, u32 rate)
{
    const u8 commands[] = {
        DSP_HALT_DMA8,
        DSP_SET_RATE, (u8)(rate >> 8), (u8)rate,
        DSP_SPEAKER_ON,
        DSP_PLAY_RING8, DSP_MODE_U8_MONO, (u8)(PERIOD - 1), (u8)((PERIOD - 1) >> 8),
    };

    (void)dev;
    dma_start(ring);
    for (size_t i = 0; i < ARRAY_SIZE(commands); i++)
        if (dsp_write(commands[i]) < 0)
            return -EIO;
    klog(KLOG_INFO, "playing at %u Hz", rate);
    return 0;
}

static void sb16_stop(struct audio_device *dev)
{
    (void)dev;
    dsp_write(DSP_HALT_DMA8);
    outb(DMA_MASK_REG, DMA1_MASK_CH1_SET);
    (void)inb(SB16_DSP_RSTAT);          /* an interrupt that is on its way */
    dsp_write(DSP_SPEAKER_OFF);
}

static const u32 rates[] = {
    5000, 8000, 11025, 12000, 16000, 22050, 24000, 32000, 44100, 0,
};

static struct audio_device card = {
    .owner = THIS_MODULE,
    .name = "Sound Blaster 16",
    .format = AUDIO_U8_MONO,
    .rates = rates,
    .ring_size = RING_SIZE,
    .period = PERIOD,
    .memory = GFP_DMA,
    .start = sb16_start,
    .stop = sb16_stop,
};

static void sb16_irq(struct interrupt_frame *frame)
{
    (void)frame;
    (void)inb(SB16_DSP_RSTAT);          /* this acknowledges it */
    audio_period_done(&card);
}

static int sb16_init(void)
{
    static const u8 volumes[] = {
        MIXER_MASTER_LEFT, MIXER_MASTER_RIGHT, MIXER_PCM_LEFT, MIXER_PCM_RIGHT,
    };
    int major, minor, rc = dsp_reset();

    if (rc < 0 || dsp_write(DSP_READ_VERSION) < 0)
        return -ENODEV;
    major = dsp_read();
    minor = dsp_read();
    if (major != 4) {
        klog(KLOG_WARN, "version %d.%d is not a Sound Blaster 16", major, minor);
        return -ENODEV;
    }
    for (size_t i = 0; i < ARRAY_SIZE(volumes); i++)
        mixer_write(volumes[i], MIXER_VOL_FULL);
    rc = audio_register(&card);
    if (rc < 0)
        return rc;
    idt_set_handler(SB16_IRQ_VECTOR, sb16_irq, IST_NONE, 0);
    pic_unmask(SB16_IRQ);
    return 0;
}

static void sb16_exit(void)
{
    pic_mask(SB16_IRQ);
    idt_clear_handler(SB16_IRQ_VECTOR);
    audio_unregister(&card);
}

module_init(sb16_init);
module_exit(sb16_exit);
