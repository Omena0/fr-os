/*
 * console.h - what the kernel and the programs of the console print.
 *
 * It goes to the serial port, which always works, and to the screen as soon as there is
 * memory for its text. The screen is a display (display.h), or the text mode of a VGA card
 * if there is none.
 *
 *   console.c   both of them, for the rest of the kernel
 *   terminal.c  what characters and escape sequences mean for the screen
 *   screen.c    the text on the screen, and drawing it
 *   color.c     colours
 *
 * All of it is under display_lock(), so what two CPUs print does not get mixed.
 */
#ifndef CONSOLE_H
#define CONSOLE_H

#include <types.h>

struct surface;
struct console_grid;

/* Write a string. A newline starts a new line. */
void console_write(const char *s);

/* Write what a terminal sends to its screen. Unlike in console_write(), a newline
 * only moves down: the terminal has already added the carriage return. */
void console_write_raw(const char *s, size_t n);

/* See kprintf.h for the formats. */
void kprintf(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void kvprintf_to_console(const char *fmt, __builtin_va_list ap);

/* Blinking text, from the timer. */
void console_blink_tick(u64 now_ns);
/* A program is done with the screen: bring the text back. */
void console_redraw(void);

/* For a panic: take the lock and the screen from whoever has them, and at the end wait until
 * everything is visible. */
void console_begin_panic(void);
void console_sync(void);

/* The size of the text, and of a character in pixels. */
u32 console_columns(void);
u32 console_rows(void);
void console_font_cell(u32 *width, u32 *height);

/*
 * For display.c: the text for a surface, or for the text mode if it is NULL. Using one needs
 * display_lock(), takes over the text of the last one, and returns that.
 */
struct console_grid *console_grid_create(const struct surface *s);
struct console_grid *console_grid_use(struct console_grid *grid);
void console_grid_free(struct console_grid *grid);

#endif /* CONSOLE_H */
