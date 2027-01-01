/*
 * virtio_gpu.c - the graphics card of virtual machines, without 3D.
 *
 * The picture is in our memory, as a "resource" of the device. The device copies the parts that
 * have changed when it is told to. That takes two commands, and is only done once at a time:
 * what changes in the meantime is copied when they are done, all at once. So drawing never
 * waits, and many small changes cost no more than the host can show.
 *
 * All of the state is under display_lock().
 */
#include <display.h>
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <ktime.h>
#include <module.h>
#include <pmm.h>
#include <uapi/errno.h>
#include <virtio.h>
#include <vmm.h>

MODULE_DESCRIPTION("virtio graphics cards");

KLOG_SUBSYSTEM("virtio-gpu");

/* ------------------------------------------------------- the protocol ----- */

enum {
    GET_DISPLAY_INFO = 0x0100, RESOURCE_CREATE_2D, RESOURCE_UNREF, SET_SCANOUT,
    RESOURCE_FLUSH, TRANSFER_TO_HOST_2D, RESOURCE_ATTACH_BACKING,
};
#define REPLY_OK_FIRST      0x1100      /* errors are from 0x1200 on */
#define REPLY_OK_LAST       0x11FF
#define FORMAT_BGRX         2           /* blue is in the lowest byte */
#define MAX_SCANOUTS        16

struct header {
    u32 type, flags;
    u64 fence;
    u32 context, padding;
};

struct gpu_rect {
    u32 x, y, width, height;
};

struct create_2d {
    struct header header;
    u32 resource, format, width, height;
};

struct unref {
    struct header header;
    u32 resource, padding;
};

struct set_scanout {
    struct header header;
    struct gpu_rect rect;
    u32 scanout, resource;
};

struct flush {
    struct header header;
    struct gpu_rect rect;
    u32 resource, padding;
};

struct transfer {
    struct header header;
    struct gpu_rect rect;
    u64 offset;
    u32 resource, padding;
};

struct attach_backing {
    struct header header;
    u32 resource, count;        /* and then that many of the next one */
};

struct memory_entry {
    u64 address;
    u32 length, padding;
};

struct display_info {
    struct header header;
    struct {
        struct gpu_rect rect;
        u32 enabled, flags;
    } modes[MAX_SCANOUTS];
};

struct gpu_config {
    u32 events, events_clear, scanouts, capsets;
};
#define EVENT_DISPLAY       1

/* ------------------------------------------------------------ the card ---- */

#define QUEUE_SIZE          64
#define MAX_BUFFERS         48          /* of a command, one for each page of it */
#define TIMEOUT_NS          (5 * NSEC_PER_SEC)

/* A page that the device reads and writes. */
struct shared {
    struct transfer transfer;
    struct flush flush;
    struct header transfer_reply, flush_reply;
    u8 command[256];
    union {
        struct header header;
        struct display_info info;
    } reply;
};
_Static_assert(sizeof(struct shared) <= PAGE_SIZE, "it has one page");

struct gpu {
    struct display display;
    struct virtio_device vdev;
    struct virtqueue *control;
    struct page *page;
    struct shared *shared;
    phys_addr_t shared_phys;
    u32 last_resource;
    unsigned flushing;          /* commands of the last flush that are not done */
    bool command_done;
    struct rect waiting;        /* what has changed since then, or a width of 0 */
    bool has_irq;
    bool dead;                  /* it stopped answering */
};

/* A surface of ours. */
struct picture {
    u32 resource;
    size_t size;
};

static struct virtq_buffer shared_buffer(struct gpu *gpu, const void *part, size_t size,
                                         bool from_device)
{
    return (struct virtq_buffer){
        .addr = gpu->shared_phys + (size_t)((const u8 *)part - (const u8 *)gpu->shared),
        .len = (u32)size, .from_device = from_device,
    };
}

static void give_up(struct gpu *gpu)
{
    klog(KLOG_ERROR, "no answer, giving it up");
    virtio_reset(&gpu->vdev);
    gpu->dead = true;
    gpu->flushing = 0;
}

static void begin_flush(struct gpu *gpu)
{
    struct shared *sh = gpu->shared;
    const struct surface *s = &gpu->display.surface;
    const struct picture *p = s->private;
    const struct rect *r = &gpu->waiting;
    struct gpu_rect rect = { r->x, r->y, r->width, r->height };
    const struct virtq_buffer transfer[] = {
        shared_buffer(gpu, &sh->transfer, sizeof(sh->transfer), false),
        shared_buffer(gpu, &sh->transfer_reply, sizeof(sh->transfer_reply), true),
    };
    const struct virtq_buffer flush[] = {
        shared_buffer(gpu, &sh->flush, sizeof(sh->flush), false),
        shared_buffer(gpu, &sh->flush_reply, sizeof(sh->flush_reply), true),
    };

    sh->transfer = (struct transfer){
        .header.type = TRANSFER_TO_HOST_2D, .rect = rect, .resource = p->resource,
        .offset = (u64)r->y * s->pitch + (u64)r->x * 4,
    };
    sh->flush = (struct flush){
        .header.type = RESOURCE_FLUSH, .rect = rect, .resource = p->resource,
    };
    gpu->waiting.width = 0;
    if (virtqueue_add(gpu->control, transfer, ARRAY_SIZE(transfer), &sh->transfer) == 0)
        gpu->flushing++;
    if (virtqueue_add(gpu->control, flush, ARRAY_SIZE(flush), &sh->flush) == 0)
        gpu->flushing++;
    virtqueue_notify(gpu->control);
}

/* See what the device has done, and go on with the next flush. */
static void progress(struct gpu *gpu)
{
    const void *token;

    if (gpu->dead)
        return;
    while ((token = virtqueue_take(gpu->control, NULL)) != NULL) {
        if (token == gpu->shared->command)
            gpu->command_done = true;
        else
            gpu->flushing--;
    }
    if (!gpu->flushing && gpu->waiting.width)
        begin_flush(gpu);
}

static void gpu_sync(struct display *d)
{
    struct gpu *gpu = container_of(d, struct gpu, display);
    u64 deadline = ktime_mono_ns() + TIMEOUT_NS;

    for (progress(gpu); gpu->flushing; progress(gpu)) {
        if (ktime_mono_ns() > deadline) {
            give_up(gpu);
            return;
        }
        pause_cpu();
    }
}

static void gpu_flush(struct display *d, const struct rect *area)
{
    struct gpu *gpu = container_of(d, struct gpu, display);
    struct rect *w = &gpu->waiting;

    if (gpu->dead || !area->width || !area->height)
        return;
    if (w->width) {
        u32 right = MAX(w->x + w->width, area->x + area->width);
        u32 bottom = MAX(w->y + w->height, area->y + area->height);

        w->x = MIN(w->x, area->x);
        w->y = MIN(w->y, area->y);
        w->width = right - w->x;
        w->height = bottom - w->y;
    } else {
        *w = *area;
    }
    progress(gpu);
    if (!gpu->has_irq)
        gpu_sync(d);
}

/* Run the command in `shared->command`, with more data after it, and wait for its answer. */
static int run(struct gpu *gpu, size_t size, const void *data, size_t data_size,
               size_t reply_size)
{
    struct virtq_buffer buffers[MAX_BUFFERS];
    unsigned count = 0;
    struct shared *sh = gpu->shared;
    u64 deadline, flags;
    int rc;

    buffers[count++] = shared_buffer(gpu, sh->command, size, false);
    for (const u8 *at = data; data_size;) {
        size_t n = MIN(data_size, PAGE_SIZE - ((uintptr_t)at & (PAGE_SIZE - 1)));

        if (count == MAX_BUFFERS - 1)
            return -E2BIG;
        buffers[count++] = (struct virtq_buffer){ .addr = kernel_ptr_to_phys(at),
                                                  .len = (u32)n };
        at += n;
        data_size -= n;
    }
    buffers[count++] = shared_buffer(gpu, &sh->reply, reply_size, true);

    flags = display_lock();
    gpu->command_done = false;
    rc = gpu->dead ? -EIO : virtqueue_add(gpu->control, buffers, count, sh->command);
    if (rc == 0)
        virtqueue_notify(gpu->control);
    deadline = ktime_mono_ns() + TIMEOUT_NS;
    while (rc == 0 && !gpu->command_done) {
        progress(gpu);
        if (ktime_mono_ns() > deadline) {
            give_up(gpu);
            rc = -EIO;
        }
        pause_cpu();
    }
    display_unlock(flags);
    if (rc == 0 && (sh->reply.header.type < REPLY_OK_FIRST ||
                    sh->reply.header.type > REPLY_OK_LAST)) {
        klog(KLOG_ERROR, "command %#x failed: %#x", ((struct header *)sh->command)->type,
             sh->reply.header.type);
        rc = -EIO;
    }
    return rc;
}

/* A command without more data, and with an answer that only says if it worked. */
#define RUN(gpu, type_of, ...) \
    (*(struct type_of *)(gpu)->shared->command = (struct type_of){ __VA_ARGS__ }, \
     run(gpu, sizeof(struct type_of), NULL, 0, sizeof(struct header)))

/* ------------------------------------------------------------ surfaces ---- */

static void gpu_preferred_size(struct display *d, u32 *width, u32 *height)
{
    struct gpu *gpu = container_of(d, struct gpu, display);
    const struct display_info *info = &gpu->shared->reply.info;

    *(struct header *)gpu->shared->command = (struct header){ .type = GET_DISPLAY_INFO };
    if (run(gpu, sizeof(struct header), NULL, 0, sizeof(*info)) < 0 || !info->modes[0].enabled)
        return;
    *width = info->modes[0].rect.width;
    *height = info->modes[0].rect.height;
}

/* Tell the device where the pixels are. The pages are anywhere in memory. */
static int attach_memory(struct gpu *gpu, const struct picture *p, const u8 *pixels)
{
    size_t pages = p->size / PAGE_SIZE, size = pages * sizeof(struct memory_entry);
    struct memory_entry *entries = kmalloc_zeroed(size);
    u32 count = 0;
    int rc;

    if (!entries)
        return -ENOMEM;
    for (size_t i = 0; i < pages; i++) {
        phys_addr_t phys = kernel_ptr_to_phys(pixels + i * PAGE_SIZE);
        struct memory_entry *last = count ? &entries[count - 1] : NULL;

        if (last && last->address + last->length == phys)
            last->length += PAGE_SIZE;
        else
            entries[count++] = (struct memory_entry){ .address = phys, .length = PAGE_SIZE };
    }
    *(struct attach_backing *)gpu->shared->command = (struct attach_backing){
        .header.type = RESOURCE_ATTACH_BACKING, .resource = p->resource, .count = count,
    };
    rc = run(gpu, sizeof(struct attach_backing), entries, count * sizeof(*entries),
             sizeof(struct header));
    kfree(entries, size);
    return rc;
}

static void gpu_destroy(struct display *d, struct surface *s)
{
    struct gpu *gpu = container_of(d, struct gpu, display);
    struct picture *p = s->private;

    if (!p)
        return;
    if (p->resource)
        RUN(gpu, unref, .header.type = RESOURCE_UNREF, .resource = p->resource);
    vfree(s->pixels);
    kfree(p, sizeof(*p));
    *s = (struct surface){ 0 };
}

static int gpu_create(struct display *d, u32 width, u32 height, struct surface *s)
{
    struct gpu *gpu = container_of(d, struct gpu, display);
    struct picture *p = kmalloc_zeroed(sizeof(*p));
    int rc;

    if (!p)
        return -ENOMEM;
    p->size = ALIGN_UP((size_t)width * height * 4, (size_t)PAGE_SIZE);
    *s = (struct surface){
        .width = width, .height = height, .pitch = width * 4, .bpp = 32,
        .red_shift = 16, .green_shift = 8, .blue_shift = 0,
        .pixels = vmalloc(p->size), .private = p,
    };
    if (!s->pixels) {
        gpu_destroy(d, s);
        return -ENOMEM;
    }
    memset(s->pixels, 0, p->size);
    rc = RUN(gpu, create_2d, .header.type = RESOURCE_CREATE_2D, .format = FORMAT_BGRX,
             .resource = gpu->last_resource + 1, .width = width, .height = height);
    if (rc == 0) {
        p->resource = ++gpu->last_resource;
        rc = attach_memory(gpu, p, s->pixels);
    }
    if (rc < 0)
        gpu_destroy(d, s);
    return rc;
}

static int gpu_show(struct display *d, const struct surface *s)
{
    struct gpu *gpu = container_of(d, struct gpu, display);
    const struct picture *p = s->private;

    return RUN(gpu, set_scanout, .header.type = SET_SCANOUT, .resource = p->resource,
               .rect = { .width = s->width, .height = s->height });
}

/* -------------------------------------------------------------- driver ---- */

static void gpu_interrupt(void *arg)
{
    struct gpu *gpu = arg;
    volatile struct gpu_config *config = (volatile void *)gpu->vdev.config;
    u64 flags;

    if (!virtio_interrupted(&gpu->vdev))
        return;
    flags = display_lock();
    progress(gpu);
    display_unlock(flags);
    if (config->events & EVENT_DISPLAY) {
        config->events_clear = EVENT_DISPLAY;
        display_size_changed();
    }
}

static void gpu_free(struct gpu *gpu)
{
    if (gpu->has_irq)
        virtio_irq_free(&gpu->vdev, gpu);
    virtio_close(&gpu->vdev);
    virtqueue_destroy(gpu->control);
    if (gpu->page)
        pmm_free_pages(gpu->page, 0);
    kfree(gpu, sizeof(*gpu));
}

static int gpu_start(struct gpu *gpu, struct pci_device *pci)
{
    int rc = virtio_open(&gpu->vdev, pci, 0);

    if (rc < 0)
        return rc;
    if (!gpu->vdev.config || gpu->vdev.config_size < sizeof(struct gpu_config))
        return -ENODEV;
    gpu->page = pmm_alloc_pages(0, GFP_KERNEL);
    gpu->control = virtqueue_create(&gpu->vdev, 0, QUEUE_SIZE);
    if (!gpu->page || !gpu->control)
        return -ENOMEM;
    gpu->shared_phys = page_to_phys(gpu->page);
    gpu->shared = phys_to_virt(gpu->shared_phys);
    memset(gpu->shared, 0, PAGE_SIZE);
    if (virtio_irq_request(&gpu->vdev, gpu_interrupt, gpu, "virtio-gpu") == 0) {
        gpu->has_irq = true;
        virtqueue_interrupt(&gpu->vdev, gpu->control);
    }
    virtio_start(&gpu->vdev);
    gpu->display = (struct display){
        .name = "virtio-gpu", .preferred_size = gpu_preferred_size, .create = gpu_create,
        .show = gpu_show, .destroy = gpu_destroy, .flush = gpu_flush, .sync = gpu_sync,
    };
    return display_register(&gpu->display);
}

static int gpu_probe(struct pci_device *pci)
{
    struct gpu *gpu = kmalloc_zeroed(sizeof(*gpu));
    int rc;

    if (!gpu)
        return -ENOMEM;
    rc = gpu_start(gpu, pci);
    if (rc < 0) {
        gpu_free(gpu);
        return rc;
    }
    pci->driver_data = gpu;
    return 0;
}

static void gpu_remove(struct pci_device *pci)
{
    struct gpu *gpu = pci->driver_data;

    display_unregister(&gpu->display);
    gpu_free(gpu);
}

static const struct pci_id ids[] = {
    { .vendor = VIRTIO_PCI_VENDOR, .device = 0x1050 },
    { 0 },
};
MODULE_PCI_TABLE(ids);

static const struct pci_driver driver = {
    .name = "virtio-gpu", .ids = ids, .probe = gpu_probe, .remove = gpu_remove,
};

static int gpu_init(void)
{
    pci_register_driver(&driver);
    return 0;
}

static void gpu_exit(void)
{
    pci_unregister_driver(&driver);
}

module_init(gpu_init);
module_exit(gpu_exit);
