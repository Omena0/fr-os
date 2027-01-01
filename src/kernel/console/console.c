/*
 * console.c - text for the serial port and the screen. See console.h.
 */
#include <console.h>
#include <display.h>
#include <drivers/serial.h>
#include <kprintf.h>
#include <kstring.h>
#include <tty.h>
#include "screen.h"
#include "terminal.h"

#define BLINK_NS        500000000ull

/* The serial port comes first, because it works whatever state the kernel is in. With
 * `lines`, a newline also returns to the first column. */
static void write_text(const char *text, size_t size, bool lines)
{
    u64 flags = display_lock();

    for (size_t i = 0; i < size; i++) {
        if (lines && text[i] == '\n')
            serial_putc_blocking('\r');
        serial_putc_blocking(text[i]);
    }
    for (size_t i = 0; i < size; i++) {
        if (lines && text[i] == '\n')
            terminal_write('\r');
        terminal_write(text[i]);
    }
    screen_update();
    display_unlock(flags);
}

void console_write(const char *s)
{
    write_text(s, strlen(s), true);
}

void console_write_raw(const char *s, size_t n)
{
    write_text(s, n, false);
}

/* The text is made before the lock is taken. A line that does not fit is cut off. */
void kvprintf_to_console(const char *fmt, __builtin_va_list ap)
{
    char text[512];

    kvsnprintf(text, sizeof(text), fmt, ap);
    console_write(text);
}

void kprintf(const char *fmt, ...)
{
    __builtin_va_list ap;

    __builtin_va_start(ap, fmt);
    kvprintf_to_console(fmt, ap);
    __builtin_va_end(ap);
}

/* If somebody is writing it waits for the next tick, as this is an interrupt handler. */
void console_blink_tick(u64 now_ns)
{
    static bool visible = true;
    bool now = now_ns / BLINK_NS % 2 == 0;

    if (now == visible || !display_trylock())
        return;
    visible = now;
    screen_set_blink(visible);
    screen_update();
    display_unlock_irq();
}

void console_redraw(void)
{
    u64 flags = display_lock();

    screen_forget();
    screen_update();
    display_unlock(flags);
}

void console_begin_panic(void)
{
    display_break_lock();
    tty_screen_take_back();
}

void console_sync(void)
{
    u64 flags = display_lock();

    display_sync();
    display_unlock(flags);
}
