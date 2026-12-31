/*
 * console_tty.c - the console as a terminal: the screen and the serial port for
 * output, the PS/2 keyboard and the serial port for input.
 */
#include <console.h>
#include <drivers/ps2kbd.h>
#include <drivers/ps2mouse.h>
#include <drivers/sb16.h>
#include <drivers/serial.h>
#include <interrupt.h>
#include <klog.h>
#include <tty.h>
#include <uapi/device.h>
#include "ldisc.h"

KLOG_SUBSYSTEM("tty");

#define IRQ_COM1 4

_Static_assert(VECTOR_IRQ_COM1 == VECTOR_IRQ_BASE + IRQ_COM1,
               "the interrupt controller delivers IRQ n at VECTOR_IRQ_BASE + n");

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
static void com1_irq(struct interrupt_frame *frame)
{
    /* More than the 16 bytes that the device can hold. A loop over a device needs a
     * limit, or a missing one hangs the machine. */
    unsigned int limit = 64;
    char c;

    (void)frame;
    while (limit-- && serial_getc(&c))
        typed(c);
}

void console_tty_init(void)
{
    tty_setup(&console_tty, &console_ops, DEV_CONSOLE);
    console_tty.winsize.ws_row = (uint16_t)console_rows();
    console_tty.winsize.ws_col = (uint16_t)console_columns();

    pic_remap();
    ps2kbd_init(typed);
    /* The keyboard and the mouse share a controller, which ps2kbd_init() sets up. */
    ps2mouse_init();
    sb16_init();

    /* The handler first: a line that is not masked needs one. */
    idt_set_handler(VECTOR_IRQ_COM1, com1_irq, IST_NONE, 0);
    serial_enable_receive_irq();
    pic_unmask(IRQ_COM1);

    klog(KLOG_INFO, "tty: console %ux%u, keyboard on vector %u, COM1 on vector %u\n",
         console_tty.winsize.ws_col, console_tty.winsize.ws_row,
         VECTOR_IRQ_KEYBOARD, VECTOR_IRQ_COM1);
}
