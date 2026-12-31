/*
 * tty.h - terminals.
 *
 * A struct tty is one terminal: its settings, the input that nobody has read yet,
 * and the session it controls. What is at the other end is its driver: the screen
 * and the keyboard for the console, a master descriptor for a pseudo-terminal.
 *
 *   program  -- write(2) -->  tty_write()    --> ops->write   the driver shows it
 *   program  <-- read(2) --   input buffer  <-- tty_receive()  the driver has input
 *
 * Both directions go through the line discipline (ldisc.c), which does what the
 * termios say. Input is processed when it arrives and not when it is read, so
 * echo, line editing and signal characters work while nobody reads.
 *
 * tty->lock guards everything in the struct that can change. The driver's
 * functions are called with it held and interrupts off.
 */
#ifndef TTY_H
#define TTY_H

#include <types.h>
#include <list.h>
#include <process.h>
#include <spinlock.h>
#include <task.h>
#include <uapi/syscall.h>
#include <waitqueue.h>

struct tty;

struct tty_ops {
    /* How many bytes write() can take now. */
    size_t (*room)(struct tty *tty);
    void (*write)(struct tty *tty, const u8 *buf, size_t count);
    /* Optional: a program has read input, so there is room for more. */
    void (*input_taken)(struct tty *tty);
    /* Optional: no program has the terminal open any more. */
    void (*last_close)(struct tty *tty);
    /* Free the terminal: the last reference is gone. Called without the lock. */
    void (*free)(struct tty *tty);
};

/* A power of two. It also limits the length of a line, as on Linux. */
#define TTY_INPUT_SIZE 4096

/*
 * Input that has not been read. The positions only grow; a byte is at
 * position % TTY_INPUT_SIZE. In canonical mode the bytes from `committed` on are
 * the line that is being typed, and `ends` marks the last byte of each line
 * before that. A marked 0 is the end-of-file character, which is not data.
 */
struct tty_input {
    u8 buf[TTY_INPUT_SIZE];
    u64 ends[TTY_INPUT_SIZE / 64];
    u32 read;
    u32 committed;
    u32 head;
};

struct tty {
    const struct tty_ops *ops;
    refcount_t refs;
    u32 rdev;                   /* device number, for stat(2) */
    u32 files;                  /* open files on it */
    struct list_head node;      /* on the list of all terminals */

    spinlock_t lock;
    struct termios termios;
    struct winsize winsize;
    u32 session;                /* the session it controls, or 0 */
    u32 foreground;             /* the process group that gets ^C, or 0 */
    bool stopped;               /* by VSTOP or tcflow() */
    bool hung_up;               /* the other end is gone for good */
    bool literal_next;          /* VLNEXT was typed */
    u32 column;                 /* of the output, to erase and expand tabs */
    u32 line_column;            /* where the line that is being typed starts */
    u64 input_dropped;
    struct tty_input input;

    /* Woken when there may be something to read, or room for output. */
    struct wait_queue changed;
};

/* Set up a terminal with the default settings and one reference. */
void tty_setup(struct tty *tty, const struct tty_ops *ops, u32 rdev);
void tty_get(struct tty *tty);
void tty_put(struct tty *tty);

/*
 * A new open file on the terminal. It holds a reference of its own. Without
 * O_NOCTTY in `flags`, the terminal becomes the controlling one of a session leader
 * that has none. Returns 0, -ENOMEM, or -EIO if the terminal has hung up.
 */
int tty_open_file(struct tty *tty, u32 flags, struct file **out);

/*
 * Input from the driver, as if it had been typed. Returns how much was used: the
 * rest did not fit, and may be offered again after ops->input_taken. Callable from
 * interrupt context.
 */
size_t tty_receive(struct tty *tty, const u8 *buf, size_t count);

/* ioctl(2) on the terminal. The master of a pseudo-terminal uses it as well. */
long tty_ioctl(struct tty *tty, unsigned long request, void *arg);

/* The other end is gone: end the session, and make every call fail. */
void tty_hang_up(struct tty *tty);

/* ------------------------------------------------------------- sessions ----- */

/* The controlling terminal of a session, with a reference, or NULL. */
struct tty *tty_of_session(u32 sid);

/* Give the current session this terminal, if it leads a session that has none and
 * nobody else has the terminal. open(2) tries, and ignores the result. */
int tty_attach(struct tty *tty);

/* The leader of session `sid` has ended or gives its terminal up. */
void tty_end_session(u32 sid);

/*
 * Before a background process reads (SIGTTIN), or writes or changes settings
 * (SIGTTOU). Returns 0 to go on, or the error for the system call.
 */
int tty_check_foreground(struct tty *tty, int sig);
int tty_set_foreground(struct tty *tty, int pgrp);

/* ------------------------------------------------------------ the console ---- */

extern struct tty console_tty;

/* Add /dev/tty, /dev/console, /dev/ptmx and the directory /dev/pts. */
void tty_devices_init(void);

/*
 * Bring up the console's input: the PS/2 keyboard and mouse, and COM1.
 *
 * Called after idt_init(), because it installs interrupt handlers, and before the
 * first process exists, because that starts with descriptors for the console.
 */
void console_tty_init(void);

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

#endif /* TTY_H */
