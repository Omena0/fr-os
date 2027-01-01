/*
 * pointer.c - where the pointer is. See input.h.
 */
#include <console.h>
#include <export.h>
#include <input.h>
#include <klog.h>
#include <spinlock.h>

KLOG_SUBSYSTEM("pointer");

static struct {
    spinlock_t lock;
    s32 x, y;
    s32 width, height;          /* of the screen, in pixels */
    u16 wheel;
    u8 buttons;
    unsigned devices;
} pointer = { .lock = SPINLOCK_INIT };

static s32 clamp(s32 value, s32 size)
{
    return value < 0 ? 0 : value >= size ? size - 1 : value;
}

static void update(s32 x, s32 y, s32 wheel, unsigned buttons)
{
    pointer.x = clamp(x, pointer.width);
    pointer.y = clamp(y, pointer.height);
    pointer.wheel = (u16)(pointer.wheel + wheel);
    pointer.buttons = (u8)buttons;
}

void pointer_move(s32 dx, s32 dy, s32 wheel, unsigned buttons)
{
    u64 flags = spinlock_irqsave(&pointer.lock);

    update(pointer.x + dx, pointer.y + dy, wheel, buttons);
    spinlock_unlock_irqrestore(&pointer.lock, flags);
}
EXPORT_SYMBOL(pointer_move);

void pointer_place(u32 x, u32 y, u32 max_x, u32 max_y, s32 wheel, unsigned buttons)
{
    u64 flags;

    if (!max_x || !max_y)
        return;
    flags = spinlock_irqsave(&pointer.lock);
    update((s32)((u64)MIN(x, max_x) * (u32)(pointer.width - 1) / max_x),
           (s32)((u64)MIN(y, max_y) * (u32)(pointer.height - 1) / max_y), wheel, buttons);
    spinlock_unlock_irqrestore(&pointer.lock, flags);
}
EXPORT_SYMBOL(pointer_place);

void pointer_register(const char *name)
{
    u64 flags = spinlock_irqsave(&pointer.lock);

    pointer.devices++;
    spinlock_unlock_irqrestore(&pointer.lock, flags);
    klog(KLOG_INFO, "%s", name);
}
EXPORT_SYMBOL(pointer_register);

void pointer_unregister(void)
{
    u64 flags = spinlock_irqsave(&pointer.lock);

    pointer.devices--;
    pointer.buttons = 0;
    spinlock_unlock_irqrestore(&pointer.lock, flags);
}
EXPORT_SYMBOL(pointer_unregister);

void pointer_init(void)
{
    struct framebuffer_info info;
    u32 cell_width = 0, cell_height = 0;

    if (console_framebuffer_get_info(&info) && info.width && info.height) {
        pointer.width = (s32)info.width;
        pointer.height = (s32)info.height;
    } else {                    /* text */
        console_font_cell(&cell_width, &cell_height);
        pointer.width = (s32)(console_columns() * cell_width);
        pointer.height = (s32)(console_rows() * cell_height);
    }
    pointer.x = pointer.width / 2;
    pointer.y = pointer.height / 2;
}

void pointer_get(struct mouse_state *out)
{
    u32 cell_width = 0, cell_height = 0;
    u64 flags;

    console_font_cell(&cell_width, &cell_height);
    flags = spinlock_irqsave(&pointer.lock);
    *out = (struct mouse_state){
        .size = sizeof(*out),
        .x = pointer.x,
        .y = pointer.y,
        .char_x = clamp(pointer.x / (s32)cell_width, (s32)console_columns()),
        .char_y = clamp(pointer.y / (s32)cell_height, (s32)console_rows()),
        .pixel_width = (u32)pointer.width,
        .pixel_height = (u32)pointer.height,
        .char_width = console_columns(),
        .char_height = console_rows(),
        .buttons = pointer.buttons,
        .present = pointer.devices != 0,
        .wheel = pointer.wheel,
    };
    spinlock_unlock_irqrestore(&pointer.lock, flags);
}
