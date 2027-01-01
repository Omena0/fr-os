/*
 * color.h - the colours of text. A colour is 0xRRGGBB, or COLOR_INDEX() of the palette that
 * terminals have.
 */
#ifndef CONSOLE_COLOR_H
#define CONSOLE_COLOR_H

#include <types.h>

#define COLOR_IS_INDEX      0x01000000u
#define COLOR_INDEX(n)      (COLOR_IS_INDEX | (u8)(n))
#define COLOR_RGB(r, g, b)  ((u32)(u8)(r) << 16 | (u32)(u8)(g) << 8 | (u8)(b))

enum text_style {
    STYLE_BOLD = 1 << 0, STYLE_DIM = 1 << 1, STYLE_ITALIC = 1 << 2, STYLE_UNDERLINE = 1 << 3,
    STYLE_BLINK = 1 << 4, STYLE_INVERSE = 1 << 5, STYLE_HIDDEN = 1 << 6, STYLE_STRIKE = 1 << 7,
    STYLE_OVERLINE = 1 << 8,
    STYLE_CURSOR = 1 << 9,      /* the cursor is there, which swaps the colours once more */
};

/* The colours that are drawn, as 0xRRGGBB. */
void color_resolve(u32 *foreground, u32 *background, u16 style);
/* The nearest ones that the text mode of a VGA card has. */
u8 color_vga_attribute(u32 foreground, u32 background);

#endif /* CONSOLE_COLOR_H */
