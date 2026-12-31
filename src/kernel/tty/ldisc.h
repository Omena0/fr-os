/*
 * ldisc.h - the line discipline: what the termios make of input and output.
 *
 * Everything here runs with tty->lock held.
 */
#ifndef TTY_LDISC_H
#define TTY_LDISC_H

#include <tty.h>

/* The most that one byte of output can become: a tab as spaces. The driver needs
 * this much room for the output to go on. */
#define LDISC_EXPANSION 8

/*
 * Process one byte of input. Returns the signal to send to the foreground group, or
 * 0. If the byte has to wait for room, *full is set and nothing has happened.
 */
int ldisc_input(struct tty *tty, u8 c, bool *full);

/* Whether there is room for another byte of input. */
bool ldisc_has_room(const struct tty *tty);

/* Process output and pass it to the driver. Returns how much of it was used. */
size_t ldisc_output(struct tty *tty, const u8 *buf, size_t count);

/* Bytes that a read could take now. */
size_t ldisc_available(const struct tty *tty);

/* Canonical: whether there is a line or an end of file. Raw: whether there is
 * enough for a read to return without waiting. */
bool ldisc_readable(const struct tty *tty);

/* Take up to `count` bytes, in canonical mode of one line only. In that mode, 0
 * means end of file if ldisc_readable() said yes. */
size_t ldisc_take(struct tty *tty, u8 *buf, size_t count);

void ldisc_flush_input(struct tty *tty);
void ldisc_set_termios(struct tty *tty, const struct termios *t);

#endif /* TTY_LDISC_H */
