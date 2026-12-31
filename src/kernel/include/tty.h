/*
 * tty.h — the console tty: a ring-buffered line between the serial/VGA console
 * and user processes' stdin and stdout.
 */
#ifndef TTY_H
#define TTY_H

#include <types.h>
#include <uapi/syscall.h>

/*
 * Screen ownership. While a process owns the screen, the console skips VGA and
 * framebuffer output so that it does not draw over the owner's picture. Serial
 * output is not affected.
 *
 * tty_screen_claim() returns 0, or -EPERM if another process owns the screen.
 * Claiming again as the owner succeeds. Release is always allowed.
 */
int tty_screen_claim(void);
void tty_screen_release(void);
bool tty_screen_owned(void);
u32 tty_screen_owner_pid(void);

/*
 * Attach the ring storage, bring up the PS/2 keyboard driver, and unmask COM1.
 *
 * Must be called from kmain after idt_init() -- it calls idt_set_handler(), and
 * it deliberately installs the keyboard handler *before* unmasking the line, so
 * a keystroke cannot arrive with only the default handler behind it -- and
 * before any process is created, since process creation hands PID 1 file
 * descriptors that point at these rings.
 */
void tty_init(void);

/*
 * Read from the terminal as its termios say: a line at a time with ICANON, and
 * otherwise until VMIN and VTIME are satisfied. Returns the byte count, 0 at end
 * of file or when VTIME ran out, -EAGAIN when it would have to wait and `block`
 * is false, -EIO for a background process that ignores SIGTTIN, or -ERESTARTSYS.
 */
ssize_t tty_read(char *buf, size_t count, bool block);

/*
 * The console's termios. tty_termios_set() with flush_input discards unread
 * input (TCSETSF).
 */
void tty_termios_get(struct termios *t);
void tty_termios_set(const struct termios *t, bool flush_input);

/* The foreground process group of the controlling terminal. 0 when no job
 * control has been configured (TIOCSPGRP). Guarded by in_lock. */
int  tty_fg_pgrp(void);
int  tty_set_fg_pgrp(int pgrp);

/* Before a background process reads (SIGTTIN) or changes settings (SIGTTOU).
 * Returns 0 to go on, or the error for the system call. */
int tty_check_foreground(int sig);

/* Never blocks. Returns via tty_write_dropped() how much did not fit. */
void tty_write(const char *buf, size_t count);

/* Bytes dropped since the last call, reported once per burst. */
u64 tty_write_dropped(void);
u64 tty_read_dropped(void);

/* Whether a read() would return right now without waiting. */
bool tty_readable(void);

/* Push one byte into the tty input ring, as if it had been typed. Callable from
 * interrupt context. */
void tty_in_push(char c);

/* Forget a reader that is being torn down while it waits for input. */
void tty_cancel_task(struct task *t);

#endif /* TTY_H */

