/*
 * screen.h - the text on the screen, for terminal.c. Everything is called with
 * display_lock().
 *
 * The functions only change the text. screen_update() draws what has changed since the last
 * time, so a lot of output at once is drawn once.
 */
#ifndef CONSOLE_SCREEN_H
#define CONSOLE_SCREEN_H

#include <types.h>

struct cell {
    u32 foreground, background;         /* see color.h */
    u16 style;
    u16 character;                      /* of the font */
};

u32 screen_columns(void);               /* 0 before there is a screen */
u32 screen_rows(void);

void screen_put(u32 x, u32 y, const struct cell *cell);
/* `count` cells from there on, which may go on in the next rows. */
void screen_fill(u32 x, u32 y, u32 count, const struct cell *cell);
/* Move the rows from `top` to before `bottom` up by `count`, or down if it is negative, and
 * fill what becomes free. */
void screen_scroll(u32 top, u32 bottom, int count, const struct cell *cell);
/* The same for the cells from `x` to the end of a row: to the left, or to the right. */
void screen_shift(u32 x, u32 y, int count, const struct cell *cell);

/* There are two screens, and one of them is visible. A full-screen program uses the alternate
 * one, and the text from before it is still on the other. */
void screen_select(bool alternate);

void screen_set_cursor(u32 x, u32 y, bool visible);
void screen_update(void);
/* Whether blinking text is visible now. */
void screen_set_blink(bool visible);
/* Somebody else has drawn on the screen. */
void screen_forget(void);

/* In terminal.c: the screen has another size now. The text was moved up by `up`, and that of the
 * other screen by `hidden_up`. */
void terminal_resized(u32 up, u32 hidden_up);

#endif /* CONSOLE_SCREEN_H */
