/*
 * display.h - what the picture of the computer is drawn on.
 *
 * A driver registers a display. The newest one is used: the console draws on it, and so do
 * programs that have claimed the screen. The framebuffer that the boot loader found is the
 * first display, and comes back when the driver of a better one is removed.
 */
#ifndef DISPLAY_H
#define DISPLAY_H

#include <boot.h>
#include <list.h>
#include <types.h>

/* Memory with the pixels. A pixel has 32 bits, or 24 with red in the third byte. */
struct surface {
    u32 width, height;
    u32 pitch;                  /* bytes from one row to the next */
    u8 bpp;
    u8 red_shift, green_shift, blue_shift;
    u8 *pixels;
    void *private;              /* of the driver */
};

struct rect {
    u32 x, y, width, height;
};

/*
 * The functions are called in a thread that may wait, one at a time, except for flush() and
 * sync(), which are called with display_lock(). Only the boot loader's display has none.
 */
struct display {
    const char *name;
    struct surface surface;     /* under display_lock() */

    /* The size that the display would like to have. */
    void (*preferred_size)(struct display *d, u32 *width, u32 *height);
    /* Make a surface that is not visible yet, make it visible, and free it again. */
    int (*create)(struct display *d, u32 width, u32 height, struct surface *out);
    int (*show)(struct display *d, const struct surface *s);
    void (*destroy)(struct display *d, struct surface *s);

    /* Part of the surface has changed. This does not wait until it is visible. NULL if the
     * hardware reads the memory all the time. */
    void (*flush)(struct display *d, const struct rect *area);
    /* Wait until it is, also without interrupts. */
    void (*sync)(struct display *d);

    struct list_head node;
};

int display_register(struct display *d);
void display_unregister(struct display *d);
/* The preferred size may be another one now. From anywhere. */
void display_size_changed(void);

/* The framebuffer that the boot loader found, if it did. */
void display_init(const struct bootinfo *boot);

/* A copy of the surface that is used now, without its pixels. False if there is none, and the
 * screen can only show text. */
bool display_get_surface(struct surface *out);
/* Write part of a picture that has 32 bits for each pixel and nothing between the rows. It is
 * visible after display_present(). */
int display_write(u64 offset, const void *data, size_t size);
void display_present(void);

/*
 * This lock also protects the text of the console. It is taken with interrupts off, and by
 * interrupt handlers.
 */
u64 display_lock(void);
void display_unlock(u64 flags);
bool display_trylock(void);                     /* only in interrupt handlers */
void display_unlock_irq(void);
void display_break_lock(void);                  /* for a panic */

/* With the lock. */
const struct surface *display_surface(void);    /* NULL if there is none */
void display_flush(const struct rect *area);
void display_sync(void);

#endif /* DISPLAY_H */
