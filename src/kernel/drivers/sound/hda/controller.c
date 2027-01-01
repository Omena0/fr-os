/*
 * controller.c - Intel High Definition Audio, the sound card of PCs since 2004. See hda.h.
 *
 * Commands go through a ring in memory (CORB), and their answers come back in another one
 * (RIRB). Samples are read by a stream descriptor from a list of buffers, which is the ring
 * of audio.c in pieces of one period.
 */
#include "hda.h"
#include <klog.h>
#include <module.h>
#include <pci.h>
#include <pmm.h>
#include <uapi/errno.h>
#include <vmm.h>
#include <wait.h>

MODULE_DESCRIPTION("Intel High Definition Audio");

KLOG_SUBSYSTEM("hda");

#define RING_SIZE   16384u
#define PERIOD      4096u       /* 21 ms at 48000 Hz */
#define PERIODS     (RING_SIZE / PERIOD)

#define RESET_TIMEOUT_US    100000u
#define COMMAND_TIMEOUT_US  10000u
#define STREAM_TIMEOUT_US   1000u

/* ----------------------------------------------------------- registers ----- */

#define REGISTERS_SIZE      0x1000u

#define REG_CAPABILITIES    0x00        /* 16 bits */
#define   HAS_64_BIT          0x0001
#define   INPUT_STREAMS(c)    ((c) >> 8 & 0xFu)
#define   OUTPUT_STREAMS(c)   ((c) >> 12 & 0xFu)
#define REG_CONTROL         0x08        /* 32 */
#define   CONTROL_RUN         0x1u      /* 0 is the reset */
#define REG_CODECS          0x0E        /* 16: which ones are there */
#define REG_IRQ_CONTROL     0x20        /* 32: a bit for each stream */
#define   IRQ_ENABLE          (1u << 31)
#define REG_IRQ_STATUS      0x24        /* 32 */

/* The two rings have the same registers, one after the other. */
#define CORB                0x40
#define RIRB                0x50
#define RING_BASE           0x0         /* 32 */
#define RING_BASE_HIGH      0x4         /* 32 */
#define RING_WRITE          0x8         /* 16 */
#define RIRB_IRQ_COUNT      0xA         /* 16 */
#define RING_CONTROL        0xC         /* 8 */
#define   RING_RUN            0x2
#define   RIRB_IRQ            0x1
#define RING_STATUS         0xD         /* 8, and a 1 clears a bit */
#define   RIRB_ALL            0x5
#define RING_LENGTH         0xE         /* 8 */
#define   LENGTH_256          0x2
#define   HAS_LENGTH_256      0x40
#define RING_ENTRIES        256u

#define STREAM(n)           (0x80 + 0x20 * (n))
#define STREAM_CONTROL      0x00        /* 32, with the status in the highest 8 */
#define   STREAM_RESET        (1u << 0)
#define   STREAM_RUN          (1u << 1)
#define   STREAM_IRQ          (1u << 2)
#define   STREAM_NUMBER(n)    ((n) << 20)
#define STREAM_STATUS       0x03        /* 8, and a 1 clears a bit */
#define   STREAM_DONE         0x04
#define   STREAM_ALL          0x1C
#define STREAM_LENGTH       0x08        /* 32: of the ring, in bytes */
#define STREAM_LAST         0x0C        /* 16: the last buffer */
#define STREAM_FORMAT       0x12        /* 16 */
#define STREAM_BUFFERS      0x18        /* 32 */
#define STREAM_BUFFERS_HIGH 0x1C        /* 32 */

/* In the PCI configuration space. */
#define EXPRESS_CONTROL         0x08
#define   EXPRESS_NO_SNOOP        0x0800
#define INTEL_TRAFFIC_CLASS     0x44
#define AMD_SNOOP               0x42
#define VENDOR_INTEL            0x8086
#define VENDOR_ATI              0x1002
#define VENDOR_AMD              0x1022

/* What the controller reads and writes. All parts are aligned to 128 bytes. */
struct shared {
    volatile u32 commands[RING_ENTRIES];
    volatile struct {
        u32 answer, from;
    } answers[RING_ENTRIES];
    struct {
        u64 address;
        u32 length;
        u32 irq;                /* when it has been played */
    } buffers[PERIODS];
};

_Static_assert(sizeof(struct shared) <= PAGE_SIZE, "it has one page");
_Static_assert(offsetof(struct shared, buffers) % 128 == 0, "the controller wants that");

struct hda {
    struct pci_device *pci;
    volatile u8 *regs;
    struct page *page;
    struct shared *shared;
    unsigned stream;            /* the descriptor that we use */
    u8 command, answer;         /* the last ones in the rings */
    struct hda_output out;
    struct audio_device card;
};

static u8 read8(const struct hda *hda, unsigned reg)
{
    return *(hda->regs + reg);
}

static u16 read16(const struct hda *hda, unsigned reg)
{
    return *(volatile u16 *)(hda->regs + reg);
}

static u32 read32(const struct hda *hda, unsigned reg)
{
    return *(volatile u32 *)(hda->regs + reg);
}

static void write8(struct hda *hda, unsigned reg, u8 value)
{
    *(hda->regs + reg) = value;
}

static void write16(struct hda *hda, unsigned reg, u16 value)
{
    *(volatile u16 *)(hda->regs + reg) = value;
}

static void write32(struct hda *hda, unsigned reg, u32 value)
{
    *(volatile u32 *)(hda->regs + reg) = value;
}

static void write_address(struct hda *hda, unsigned reg, phys_addr_t address)
{
    write32(hda, reg, (u32)address);
    write32(hda, reg + 4, (u32)(address >> 32));
}

struct bits {
    const struct hda *hda;
    unsigned reg;
    u32 mask, value;
};

static bool bits_are(void *arg)
{
    const struct bits *b = arg;

    return (read32(b->hda, b->reg) & b->mask) == b->value;
}

static bool wait_bits(const struct hda *hda, unsigned reg, u32 mask, u32 value, u32 timeout)
{
    return wait_poll(bits_are, &(struct bits){ hda, reg, mask, value }, timeout);
}

/* ------------------------------------------------------------ commands ----- */

static bool has_answer(void *arg)
{
    const struct hda *hda = arg;

    return (u8)read16(hda, RIRB + RING_WRITE) != hda->answer;
}

u32 hda_command(struct hda *hda, unsigned codec, unsigned node, u32 verb)
{
    hda->shared->commands[++hda->command] = codec << 28 | node << 20 | verb;
    write16(hda, CORB + RING_WRITE, hda->command);
    if (!wait_poll(has_answer, hda, COMMAND_TIMEOUT_US)) {
        klog(KLOG_WARN, "codec %u does not answer to %05x for node %u", codec, verb, node);
        return 0;
    }
    /* It waits for this after RIRB_IRQ_COUNT answers, although nobody gets the interrupt. */
    write8(hda, RIRB + RING_STATUS, RIRB_ALL);
    return hda->shared->answers[++hda->answer].answer;
}

static int start_ring(struct hda *hda, unsigned ring, phys_addr_t address, u8 control)
{
    if (!(read8(hda, ring + RING_LENGTH) & HAS_LENGTH_256))
        return -ENODEV;
    write8(hda, ring + RING_LENGTH, LENGTH_256);
    write_address(hda, ring + RING_BASE, address);
    write8(hda, ring + RING_CONTROL, control);
    return 0;
}

/* ---------------------------------------------------------- controller ----- */

/* Its accesses to memory have to see what is in the caches of the processor. */
static void make_coherent(struct pci_device *pci)
{
    unsigned express = pci_find_capability(pci, PCI_CAP_EXPRESS, 0);

    if (express)
        pci_write16(pci, express + EXPRESS_CONTROL,
                    pci_read16(pci, express + EXPRESS_CONTROL) & (u16)~EXPRESS_NO_SNOOP);
    if (pci->vendor == VENDOR_INTEL)
        pci_write8(pci, INTEL_TRAFFIC_CLASS, pci_read8(pci, INTEL_TRAFFIC_CLASS) & 0xF8);
    if (pci->vendor == VENDOR_ATI || pci->vendor == VENDOR_AMD)
        pci_write8(pci, AMD_SNOOP, (pci_read8(pci, AMD_SNOOP) & 0xF8) | 0x02);
}

static int reset(struct hda *hda)
{
    write32(hda, REG_CONTROL, 0);
    if (!wait_bits(hda, REG_CONTROL, CONTROL_RUN, 0, RESET_TIMEOUT_US))
        return -EIO;
    wait_spin_us(100);
    write32(hda, REG_CONTROL, CONTROL_RUN);
    if (!wait_bits(hda, REG_CONTROL, CONTROL_RUN, CONTROL_RUN, RESET_TIMEOUT_US))
        return -EIO;
    wait_spin_us(1000);         /* the codecs report after 25 frames, about 0.5 ms */
    return 0;
}

static int start_controller(struct hda *hda)
{
    phys_addr_t shared = page_to_phys(hda->page);
    u16 caps;
    int rc = reset(hda);

    if (rc < 0)
        return rc;
    caps = read16(hda, REG_CAPABILITIES);
    if (!OUTPUT_STREAMS(caps))
        return -ENODEV;
    hda->stream = INPUT_STREAMS(caps);  /* the output streams come after them */
    /* The reset has set the positions in both rings to 0. */
    write16(hda, RIRB + RIRB_IRQ_COUNT, 1);
    rc = start_ring(hda, CORB, shared + offsetof(struct shared, commands), RING_RUN);
    if (rc == 0)
        rc = start_ring(hda, RIRB, shared + offsetof(struct shared, answers),
                        RING_RUN | RIRB_IRQ);
    return rc;
}

static int find_output(struct hda *hda)
{
    u16 codecs = read16(hda, REG_CODECS);

    for (unsigned codec = 0; codec < HDA_MAX_CODECS; codec++)
        if (codecs & 1u << codec && hda_codec_setup(hda, codec, &hda->out) == 0)
            return 0;
    return -ENODEV;
}

/* -------------------------------------------------------------- stream ----- */

static int hda_start(struct audio_device *dev, phys_addr_t ring, u32 rate)
{
    struct hda *hda = dev->private;
    unsigned stream = STREAM(hda->stream);
    u16 format = hda_format(rate);

    write32(hda, stream + STREAM_CONTROL, STREAM_RESET);
    if (!wait_bits(hda, stream + STREAM_CONTROL, STREAM_RESET, STREAM_RESET,
                   STREAM_TIMEOUT_US))
        return -EIO;
    write32(hda, stream + STREAM_CONTROL, 0);
    if (!wait_bits(hda, stream + STREAM_CONTROL, STREAM_RESET, 0, STREAM_TIMEOUT_US))
        return -EIO;

    for (unsigned i = 0; i < PERIODS; i++) {
        hda->shared->buffers[i].address = ring + i * PERIOD;
        hda->shared->buffers[i].length = PERIOD;
        hda->shared->buffers[i].irq = 1;
    }
    write_address(hda, stream + STREAM_BUFFERS,
                  page_to_phys(hda->page) + offsetof(struct shared, buffers));
    write32(hda, stream + STREAM_LENGTH, RING_SIZE);
    write16(hda, stream + STREAM_LAST, PERIODS - 1);
    write16(hda, stream + STREAM_FORMAT, format);
    hda_codec_start(hda, &hda->out, format);

    write32(hda, REG_IRQ_CONTROL, IRQ_ENABLE | 1u << hda->stream);
    write32(hda, stream + STREAM_CONTROL,
            STREAM_NUMBER(HDA_STREAM) | STREAM_IRQ | STREAM_RUN);
    klog(KLOG_INFO, "playing at %u Hz", rate);
    return 0;
}

static void hda_stop(struct audio_device *dev)
{
    struct hda *hda = dev->private;
    unsigned stream = STREAM(hda->stream);

    write32(hda, stream + STREAM_CONTROL, STREAM_NUMBER(HDA_STREAM));
    if (!wait_bits(hda, stream + STREAM_CONTROL, STREAM_RUN, 0, STREAM_TIMEOUT_US))
        klog(KLOG_WARN, "the stream does not stop");
    write8(hda, stream + STREAM_STATUS, STREAM_ALL);
    write32(hda, REG_IRQ_CONTROL, 0);
    hda_codec_stop(hda, &hda->out);
}

static void hda_irq(void *arg)
{
    struct hda *hda = arg;
    unsigned status = STREAM(hda->stream) + STREAM_STATUS;
    u8 events;

    if (!(read32(hda, REG_IRQ_STATUS) & 1u << hda->stream))
        return;
    events = read8(hda, status) & STREAM_ALL;
    write8(hda, status, events);
    if (events & STREAM_DONE)
        audio_period_done(&hda->card);
}

/* -------------------------------------------------------------- driver ----- */

static void hda_free(struct hda *hda)
{
    if (hda->regs) {
        /* It does not touch memory during a reset. */
        write32(hda, REG_CONTROL, 0);
        wait_bits(hda, REG_CONTROL, CONTROL_RUN, 0, RESET_TIMEOUT_US);
        mmio_unmap(hda->regs, REGISTERS_SIZE);
    }
    if (hda->page)
        pmm_free_pages(hda->page, 0);
    kfree(hda, sizeof(*hda));
}

static int hda_setup(struct hda *hda)
{
    u32 memory;
    int rc;

    pci_enable(hda->pci);
    make_coherent(hda->pci);
    hda->regs = pci_map_bar(hda->pci, 0, 0, REGISTERS_SIZE);
    if (!hda->regs)
        return -ENODEV;
    /* With 32 bits it could reach more than this, but there is no zone for that. */
    memory = read16(hda, REG_CAPABILITIES) & HAS_64_BIT ? 0 : GFP_DMA;
    hda->page = pmm_alloc_pages(0, GFP_KERNEL | GFP_ZERO | memory);
    if (!hda->page)
        return -ENOMEM;
    hda->shared = phys_to_virt(page_to_phys(hda->page));
    rc = start_controller(hda);
    if (rc == 0)
        rc = find_output(hda);
    if (rc < 0)
        return rc;
    hda->card = (struct audio_device){
        .owner = THIS_MODULE,
        .name = "Intel High Definition Audio",
        .format = AUDIO_S16_STEREO,
        .rates = hda->out.rates,
        .ring_size = RING_SIZE,
        .period = PERIOD,
        .memory = memory,
        .start = hda_start,
        .stop = hda_stop,
        .private = hda,
    };
    rc = pci_irq_request(hda->pci, hda_irq, hda, "hda");
    if (rc < 0)
        return rc;
    rc = audio_register(&hda->card);
    if (rc < 0)
        pci_irq_free(hda->pci, hda);
    return rc;
}

static int hda_probe(struct pci_device *pci)
{
    struct hda *hda = kmalloc_zeroed(sizeof(*hda));
    int rc;

    if (!hda)
        return -ENOMEM;
    hda->pci = pci;
    rc = hda_setup(hda);
    if (rc < 0) {
        hda_free(hda);
        return rc;
    }
    pci->driver_data = hda;
    return 0;
}

static void hda_remove(struct pci_device *pci)
{
    struct hda *hda = pci->driver_data;

    audio_unregister(&hda->card);
    pci_irq_free(pci, hda);
    hda_free(hda);
}

static const struct pci_id ids[] = {
    { .vendor = PCI_ANY, .device = PCI_ANY, .class_code = 0x040300, .class_mask = 0xFFFF00 },
    { 0 },
};
MODULE_PCI_TABLE(ids);

static const struct pci_driver driver = {
    .name = "hda", .ids = ids, .probe = hda_probe, .remove = hda_remove,
};

static int hda_init(void)
{
    pci_register_driver(&driver);
    return 0;
}

static void hda_exit(void)
{
    pci_unregister_driver(&driver);
}

module_init(hda_init);
module_exit(hda_exit);
