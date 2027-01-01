/*
 * display.c - which display is used, and with what size. See display.h.
 */
#include <console.h>
#include <display.h>
#include <export.h>
#include <input.h>
#include <klog.h>
#include <kstring.h>
#include <mutex.h>
#include <spinlock.h>
#include <tty.h>
#include <uapi/errno.h>
#include <vmm.h>
#include <worker.h>

KLOG_SUBSYSTEM("display");

/* A window of the host can be made smaller than anybody can use. */
#define MIN_WIDTH   320u
#define MIN_HEIGHT  200u
#define MAX_WIDTH   3840u
#define MAX_HEIGHT  2160u

static spinlock_t lock;
static struct mutex changing = MUTEX_INIT(changing);    /* the list, and what is used */
static struct list_head displays = LIST_HEAD_INIT(displays);
static struct display *current;

static struct worker worker;
static struct work size_work;
static bool worker_runs;

/* ---------------------------------------------------------- the lock ------- */

u64 display_lock(void)
{
    return spinlock_irqsave(&lock);
}
EXPORT_SYMBOL(display_lock);

void display_unlock(u64 flags)
{
    spinlock_unlock_irqrestore(&lock, flags);
}
EXPORT_SYMBOL(display_unlock);

bool display_trylock(void)
{
    return spinlock_trylock(&lock);
}

void display_unlock_irq(void)
{
    spinlock_release(&lock);
}

void display_break_lock(void)
{
    spinlock_init(&lock);
}

/* ------------------------------------------------------------ drawing ------ */

const struct surface *display_surface(void)
{
    return current ? &current->surface : NULL;
}

void display_flush(const struct rect *area)
{
    if (current && current->flush)
        current->flush(current, area);
}

void display_sync(void)
{
    if (current && current->sync)
        current->sync(current);
}

static void flush_all(void)
{
    if (current)
        display_flush(&(struct rect){ 0, 0, current->surface.width, current->surface.height });
}

bool display_get_surface(struct surface *out)
{
    u64 flags = display_lock();
    bool any = current != NULL;

    if (any) {
        *out = current->surface;
        out->pixels = NULL;
    }
    display_unlock(flags);
    return any;
}

int display_write(u64 offset, const void *data, size_t size)
{
    u64 flags = display_lock();
    const struct surface *s = display_surface();
    const u8 *from = data;
    u64 row = s ? (u64)s->width * 4 : 0;
    int rc = 0;

    if (!s || s->bpp != 32)
        rc = -ENODEV;
    else if (offset > row * s->height || size > row * s->height - offset)
        rc = -EINVAL;
    while (rc == 0 && size) {
        size_t at = (size_t)(offset % row), n = MIN(size, (size_t)row - at);

        memcpy(s->pixels + offset / row * s->pitch + at, from, n);
        from += n;
        offset += n;
        size -= n;
    }
    display_unlock(flags);
    return rc;
}

void display_present(void)
{
    u64 flags = display_lock();

    flush_all();
    display_unlock(flags);
}

/* ------------------------------------------------------------ changing ----- */

/* Draw on this from now on. `old` gets what its display had before. */
static int use(struct display *d, const struct surface *s, struct surface *old)
{
    struct console_grid *grid = console_grid_create(s);
    u64 flags;

    if (!grid)
        return -ENOMEM;
    flags = display_lock();
    if (d) {
        *old = d->surface;
        d->surface = *s;
    }
    current = d;
    grid = console_grid_use(grid);
    display_unlock(flags);

    console_grid_free(grid);
    pointer_set_area(s ? s->width : 0, s ? s->height : 0);
    console_tty_resize();
    return 0;
}

static int set_size(struct display *d, u32 width, u32 height)
{
    struct surface s = { 0 }, old = { 0 };
    u64 flags;
    int rc = d->create(d, width, height, &s);

    if (rc < 0)
        return rc;
    rc = use(d, &s, &old);
    if (rc < 0) {
        d->destroy(d, &s);
        return rc;
    }
    rc = d->show(d, &d->surface);
    flags = display_lock();
    flush_all();
    display_unlock(flags);
    if (old.pixels)
        d->destroy(d, &old);
    klog(KLOG_INFO, "%s: %u x %u", d->name, width, height);
    return rc;
}

static void find_size(struct display *d, u32 *width, u32 *height)
{
    *width = *height = 0;
    d->preferred_size(d, width, height);
    *width = MIN(*width, MAX_WIDTH);
    *height = MIN(*height, MAX_HEIGHT);
}

/* A program that draws knows only the size from when it started. It is asked again when the
 * screen is free. */
static void update_size(struct work *work)
{
    struct display *d;
    u32 width, height;

    (void)work;
    mutex_lock(&changing);
    d = current;
    if (d && d->create && !tty_screen_owned()) {
        find_size(d, &width, &height);
        if (width >= MIN_WIDTH && height >= MIN_HEIGHT &&
            (width != d->surface.width || height != d->surface.height) &&
            set_size(d, width, height) < 0)
            klog(KLOG_ERROR, "%s: cannot have a size of %u x %u", d->name, width, height);
    }
    mutex_unlock(&changing);
}

void display_size_changed(void)
{
    if (worker_runs)
        worker_queue(&worker, &size_work);
}
EXPORT_SYMBOL(display_size_changed);

/* The one that was used before, or text if there is none. */
static void use_previous(void)
{
    struct display *d = list_empty(&displays)
                            ? NULL : list_entry(displays.prev, struct display, node);
    struct surface s = d ? d->surface : (struct surface){ 0 }, old;

    if (use(d, d ? &s : NULL, &old) < 0) {
        u64 flags = display_lock();

        /* Without the text, but not with memory that is gone either. */
        current = NULL;
        console_grid_use(NULL);
        display_unlock(flags);
    }
}

int display_register(struct display *d)
{
    u32 width, height;
    int rc = 0;

    mutex_lock(&changing);
    if (!worker_runs) {
        work_init(&size_work, update_size);
        rc = worker_start(&worker, "display");
        worker_runs = rc == 0;
    }
    if (rc == 0) {
        find_size(d, &width, &height);
        rc = set_size(d, MAX(width, MIN_WIDTH), MAX(height, MIN_HEIGHT));
        if (rc == 0)
            list_add_tail(&d->node, &displays);
        else if (current == d)
            use_previous();
        if (rc < 0 && d->surface.pixels)
            d->destroy(d, &d->surface);
    }
    mutex_unlock(&changing);
    return rc;
}
EXPORT_SYMBOL(display_register);

void display_unregister(struct display *d)
{
    mutex_lock(&changing);
    list_del(&d->node);
    if (current == d)
        use_previous();
    d->destroy(d, &d->surface);
    mutex_unlock(&changing);
}
EXPORT_SYMBOL(display_unregister);

void display_init(const struct bootinfo *boot)
{
    static struct display firmware = { .name = "firmware" };
    const struct framebuffer_info *fb = &boot->fb;

    if (boot->flags & BOOT_FLAG_HAS_FRAMEBUFFER && fb->address &&
        (fb->bpp == 32 || fb->bpp == 24)) {
        firmware.surface = (struct surface){
            .width = fb->width, .height = fb->height, .pitch = fb->pitch, .bpp = fb->bpp,
            .red_shift = fb->red_shift, .green_shift = fb->green_shift,
            .blue_shift = fb->blue_shift, .pixels = vmm_boot_ptr(fb->address),
        };
        list_add_tail(&firmware.node, &displays);
    }
    use_previous();
}
