/*
 * console_tty.c - the console as a terminal: the screen and the serial port for
 * output, the keyboard and the serial port for input.
 */
#include <console.h>
#include <drivers/serial.h>
#include <input.h>
#include <irq.h>
#include <klog.h>
#include <tty.h>
#include <uapi/device.h>
#include "ldisc.h"

KLOG_SUBSYSTEM("tty");

struct tty console_tty;

/* The console takes everything at once. */
static size_t console_room(struct tty *tty)
{
    (void)tty;
    return TTY_INPUT_SIZE;
}

static void console_output(struct tty *tty, const u8 *buf, size_t count)
{
    (void)tty;
    console_write_raw((const char *)buf, count);
}

/* console_tty_init() keeps a reference for good. */
static void console_free(struct tty *tty)
{
    (void)tty;
}

static const struct tty_ops console_ops = {
    .room = console_room,
    .write = console_output,
    .free = console_free,
};

/* A key that finds the buffer full is lost. This runs in interrupt handlers, so it
 * is counted and not logged. */
static void typed(char c)
{
    if (!tty_receive(&console_tty, (const u8 *)&c, 1))
        console_tty.input_dropped++;
}

/* Empty the receive buffer: the interrupt comes again only after it has been below
 * the trigger level. */
static void com1_irq(void *arg)
{
    /* More than the 16 bytes that the device can hold. A loop over a device needs a
     * limit, or a missing one hangs the machine. */
    unsigned int limit = 64;
    char c;

    (void)arg;
    while (limit-- && serial_getc(&c))
        typed(c);
}

void console_tty_resize(void)
{
    struct winsize ws = {
        .ws_row = (u16)console_rows(), .ws_col = (u16)console_columns(),
    };

    if (console_tty.ops)
        tty_set_winsize(&console_tty, &ws);
}

void console_tty_init(void)
{
    tty_setup(&console_tty, &console_ops, DEV_CONSOLE);
    console_tty_resize();

    keyboard_init(typed);

    irq_request(IRQ_LINE_COM1, IRQ_EDGE, com1_irq, NULL, "serial");
    serial_enable_receive_irq();
    klog(KLOG_INFO, "console with %u columns and %u rows", console_tty.winsize.ws_col,
         console_tty.winsize.ws_row);
}
