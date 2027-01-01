/*
 * color.c - the palette of terminals, and what bold, dim and so on do to colours.
 */
#include "color.h"

/* The normal colours, and then the bright ones. */
static const u32 palette[16] = {
    0x000000, 0xAA0000, 0x00AA00, 0xAA5500, 0x0000AA, 0xAA00AA, 0x00AAAA, 0xAAAAAA,
    0x555555, 0xFF5555, 0x55FF55, 0xFFFF55, 0x5555FF, 0xFF55FF, 0x55FFFF, 0xFFFFFF,
};

/* The order of a VGA card, where blue and red are the other way around. */
static const u8 vga_order[8] = { 0, 4, 2, 6, 1, 5, 3, 7 };

static u32 to_rgb(u32 color)
{
    static const u8 ramp[6] = { 0, 95, 135, 175, 215, 255 };
    u8 n = (u8)color;

    if (!(color & COLOR_IS_INDEX))
        return color;
    if (n < 16)
        return palette[n];
    if (n >= 232) {
        u8 gray = (u8)(8 + (n - 232) * 10);

        return COLOR_RGB(gray, gray, gray);
    }
    n = (u8)(n - 16);
    return COLOR_RGB(ramp[n / 36], ramp[n / 6 % 6], ramp[n % 6]);
}

static u32 lighter(u32 rgb)
{
    u32 out = 0;

    for (int shift = 0; shift < 24; shift += 8) {
        u32 part = rgb >> shift & 0xFF;

        out |= (part + (0xFF - part) / 3) << shift;
    }
    return out;
}

static void swap(u32 *a, u32 *b)
{
    u32 t = *a;

    *a = *b;
    *b = t;
}

void color_resolve(u32 *foreground, u32 *background, u16 style)
{
    u32 fg = *foreground, bg = to_rgb(*background);

    if (style & STYLE_BOLD)
        fg = fg & COLOR_IS_INDEX && (u8)fg < 8 ? palette[(u8)fg + 8] : lighter(to_rgb(fg));
    else
        fg = to_rgb(fg);
    if (style & STYLE_DIM)
        fg = fg >> 1 & 0x7F7F7F;
    if (style & STYLE_INVERSE)
        swap(&fg, &bg);
    if (style & STYLE_HIDDEN)
        fg = bg;
    if (style & STYLE_CURSOR) {
        /* It has to be seen on hidden text too. */
        if (fg == bg)
            fg = bg ^ 0xFFFFFF;
        swap(&fg, &bg);
    }
    *foreground = fg;
    *background = bg;
}

static unsigned nearest(u32 rgb, unsigned count)
{
    unsigned best = 0;
    int least = 0x7FFFFFFF;

    for (unsigned i = 0; i < count; i++) {
        int r = (int)(rgb >> 16 & 0xFF) - (int)(palette[i] >> 16 & 0xFF);
        int g = (int)(rgb >> 8 & 0xFF) - (int)(palette[i] >> 8 & 0xFF);
        int b = (int)(rgb & 0xFF) - (int)(palette[i] & 0xFF);
        int distance = r * r + g * g + b * b;

        if (distance < least) {
            least = distance;
            best = i;
        }
    }
    return best;
}

u8 color_vga_attribute(u32 foreground, u32 background)
{
    unsigned fg = nearest(foreground, 16), bg = nearest(background, 8);

    return (u8)(vga_order[fg & 7] | (fg & 8) | vga_order[bg] << 4);
}
