/*
 * tty.c — the kernel side of a process's terminal, and the PS/2 keyboard that
 * feeds it.
 *
 * Two rings, and neither of them is a scheduler. The output ring decouples a
 * process's write() from the console: a process must never block because the
 * UART is slow, and the console must never be entered with the ring lock held.
 * The input ring decouples the input interrupts from read(): both the keyboard
 * and COM1 push a byte, tty_read() takes it out, and a byte arriving while a
 * reader is asleep wakes that reader through the scheduler rather than making
 * the reader come and fetch it.
 *
 * Two input sources feed the one ring. The keyboard is on IRQ1 and COM1 on
 * IRQ4, and both are drained completely in their handlers. COM1 is also polled
 * once per pass of tty_read(), which is a fallback for a UART whose receive
 * interrupt does not arrive rather than a replacement for it -- see
 * tty_poll_serial().
 */
#include <console.h>
#include <interrupt.h>
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <sched.h>
#include <signals.h>
#include <spinlock.h>
#include <tty.h>
#include <types.h>
#include <uapi/errno.h>
#include <cpu_features.h>
#include <drivers/serial.h>
#include <drivers/ps2kbd.h>
#include <drivers/sb16.h>
#include <drivers/ps2mouse.h>

KLOG_SUBSYSTEM("tty");

/* ------------------------------------------------------------- rings -------- */

/*
 * Both rings are the same structure, so they share one set of primitives. The
 * capacity is fixed and generous: the output ring only has to absorb the window
 * between a process's memcpy and the drain that follows it in the same call, and
 * the input ring only has to survive a program that does not read fast enough.
 * Neither is a place where a bigger buffer changes any behaviour other than how
 * often a drop is reported.
 */
#define TTY_RING_CAP 4096

struct tty_ring {
    u8    *buf;
    size_t head;   /* next position written */
    size_t tail;   /* next position read */
    size_t count;  /* bytes currently held */
};

/* Explicit count rather than a head/tail comparison: the ring is empty exactly
 * when the indices coincide, and keeping that invariant in one field means no
 * caller has to know how many modulo operations the indices have been through. */
static struct tty_ring out_ring = { .buf = NULL, .head = 0, .tail = 0, .count = 0 };
static struct tty_ring in_ring  = { .buf = NULL, .head = 0, .tail = 0, .count = 0 };

static u8 out_storage[TTY_RING_CAP];
static u8 in_storage[TTY_RING_CAP];

/* The console termios. Guarded by in_lock. */
static struct termios tty_term;

/* The foreground process group of the controlling terminal (job control).
 * 0 means none configured; ISIG characters then signal only the reading
 * task. Guarded by in_lock. */
static int tty_fg_pgrp_id;

/*
 * Zero-initialised is a valid lock state ({0, 0} is SPINLOCK_INIT), so the rings
 * are usable before tty_init() runs. That matters: a process can be entered
 * before the keyboard is brought up, and a write() that faults on a half-built
 * terminal is a worse boot failure than a terminal that starts a moment late.
 * tty_init() still initialises them explicitly, so the order dependency is
 * visible rather than implied by .bss.
 */
static spinlock_t out_lock;
static spinlock_t in_lock;

/* Bytes that could not be stored. Counted rather than dropped quietly: a tty
 * that loses output without saying so produces a bug report about "random
 * missing text" that is close to impossible to reproduce. */
static u64 out_dropped;
static u64 in_dropped;

/*
 * Reported through tty_write_dropped() only once per burst; the input counter
 * is not reported from the handler at all, for the reason given at tty_in_push(). */
static bool out_dropped_reported;

/* The process that owns the screen, or 0. See tty_screen_claim() in tty.h. */
static u32 screen_owner_pid = 0;

int tty_screen_claim(void)
{
    struct task *t = current_task();

    if (!t)
        return -EPERM;
    if (tty_screen_owned() && tty_screen_owner_pid() != t->pid)
        return -EPERM;
    screen_owner_pid = t->pid;
    return 0;
}

void tty_screen_release(void)
{
    screen_owner_pid = 0;
}

bool tty_screen_owned(void)
{
    return screen_owner_pid != 0;
}

u32 tty_screen_owner_pid(void)
{
    return screen_owner_pid;
}

/* Amount copied out of the output ring before releasing the lock, so the console
 * is never entered with out_lock held. Small enough to stay on the stack. */
#define TTY_DRAIN_CHUNK 64

/* Copy in, returning how many bytes fit. The remainder is the caller's loss to
 * account for; the ring itself has no notion of a drop. */
static size_t ring_push(struct tty_ring *r, const u8 *src, size_t count)
{
    size_t space;
    size_t n;

    /*
     * A ring with no storage is not a ring that should be pushed into, and
     * `r->buf[r->head]` on a null buf is a write to address 0 -- which is
     * indistinguishable, from the fault that reports it, from a wild store
     * anywhere else. Refusing here and saying so is the difference between a
     * located fault and a mystery. tty_init() checks the same invariant when
     * it attaches the storage, so reaching this means something detached it
     * afterwards.
     */
    if (!r->buf) {
        klog(KLOG_FATAL, "tty: ring push with no storage attached\n");
        return 0;
    }

    space = TTY_RING_CAP - r->count;
    n = MIN(count, space);

    for (size_t i = 0; i < n; i++) {
        r->buf[r->head] = src[i];
        if (++r->head == TTY_RING_CAP)
            r->head = 0;
    }
    r->count += n;
    return n;
}

/* Copy out, returning how many bytes were available. */
static size_t ring_pop(struct tty_ring *r, u8 *dst, size_t count)
{
    size_t n = MIN(count, r->count);

    for (size_t i = 0; i < n; i++) {
        dst[i] = r->buf[r->tail];
        if (++r->tail == TTY_RING_CAP)
            r->tail = 0;
    }
    r->count -= n;
    return n;
}

/* ------------------------------------------------------------- output ------- */

/*
 * Move everything in the output ring to the console.
 *
 * One chunk at a time, with the lock released in between, because the console
 * takes its own lock and the two must never nest. The bytes a process wrote are
 * already committed at that point: the drain is not part of write()'s contract
 * and cannot fail, so there is nothing to hold a lock across.
 *
 * Raw, not console_write(): a process writing 0x1B is writing a byte, and
 * interpreting it as a clear-screen would let a program scribble on the kernel
 * log. The kernel's own messages go through kprintf() and are unaffected.
 */
static void tty_drain(void)
{
    u8 chunk[TTY_DRAIN_CHUNK];

    for (;;) {
        u64 flags = spinlock_irqsave(&out_lock);
        size_t n = ring_pop(&out_ring, chunk, TTY_DRAIN_CHUNK);

        spinlock_unlock_irqrestore(&out_lock, flags);

        if (n == 0)
            return;
        console_write_raw((const char *)chunk, n);
    }
}

void tty_write(const char *buf, size_t count)
{
    size_t accepted;
    u64 dropped_now = 0;
    bool first = false;

    if (!buf || count == 0)
        return;

    u64 flags = spinlock_irqsave(&out_lock);

    accepted = ring_push(&out_ring, (const u8 *)buf, count);
    if (accepted < count) {
        dropped_now = count - accepted;
        out_dropped += dropped_now;
        /* Warn on the first drop of a burst only. Every drop reporting
         * itself would fill the console with the very output that did not
         * fit, which is a feedback loop. */
        first = !out_dropped_reported;
        out_dropped_reported = true;
    }

    spinlock_unlock_irqrestore(&out_lock, flags);

    if (first)
        klog(KLOG_WARN, "tty: output ring full, %lu byte(s) dropped "
             "(%lu total)\n", (unsigned long)dropped_now,
             (unsigned long)out_dropped);

    tty_drain();
}

u64 tty_write_dropped(void)
{
    u64 flags = spinlock_irqsave(&out_lock);
    u64 n = out_dropped;

    spinlock_unlock_irqrestore(&out_lock, flags);
    return n;
}

/* ------------------------------------------------------------- input -------- */

/*
 * The task blocked in tty_read(), if any.
 *
 * One pointer rather than a queue, because one tty has one reader: two processes
 * reading the same terminal is a race for bytes, not a queue, and a queue here
 * would only decide who lost it. A second reader arriving while one is blocked
 * overwrites this and the first is never woken -- which is a caller bug (both
 * are blocked in read() on the same descriptor) and not something a tty can
 * make correct.
 *
 * Guarded by in_lock, and that is the whole correctness argument for the
 * wakeup: tty_read() publishes and re-checks the ring under in_lock, and the
 * interrupt handler pushes and reads this pointer under the same in_lock. The
 * two therefore cannot interleave, which is what makes the publish-then-recheck
 * order in tty_read() sufficient rather than merely hopeful.
 */
static struct task *tty_waiter;

struct wait_queue tty_input_queue = WAIT_QUEUE_INIT(tty_input_queue);

/*
 * Canonical input state. Bytes are moved from the input ring into canon_buf by
 * the reader, under in_lock. canon_buf holds the editing line followed by
 * committed bytes: the first canon_commit bytes are complete lines (or the part
 * of one a reader took early) and may be read; the rest is still being typed.
 * canon_eof records a VEOF typed on an empty line, which the next read reports
 * as end of file.
 */
#define TTY_CANON_CAP 256
static u8 canon_buf[TTY_CANON_CAP];
static size_t canon_len;
static size_t canon_commit;
static bool canon_eof;

static void canon_reset(void)
{
    canon_len = 0;
    canon_commit = 0;
    canon_eof = false;
}

/* Discard everything typed and not read. Runs under in_lock. */
static void tty_flush_input(void)
{
    in_ring.head = 0;
    in_ring.tail = 0;
    in_ring.count = 0;
    canon_reset();
}

/* The signal a typed byte stands for, or 0 if it is ordinary input. */
static int tty_isig_signal(u8 c, const struct termios *t)
{
    if (!(t->c_lflag & ISIG))
        return 0;
    if (c == t->c_cc[VINTR])
        return SIGINT;
    if (c == t->c_cc[VQUIT])
        return SIGQUIT;
    if (c == t->c_cc[VSUSP])
        return SIGTSTP;
    return 0;
}

/*
 * Push one byte of input, and wake the reader waiting for it.
 *
 * With ISIG, a signal character is not input: it discards what was typed before
 * it and signals the foreground process group, or the waiting reader's group
 * when none has been set. Doing that here and not in read() is what lets ^C
 * reach a program that never reads.
 *
 * Called from the keyboard interrupt and from the COM1 receive interrupt, both
 * of which run with interrupts already off, so the only contention is with a
 * reader on another CPU.
 *
 * The wakeup happens outside in_lock. sched_wake() takes the run queue's lock
 * and may switch tasks outright, and holding a ring lock across a context
 * switch is the lock nesting this file exists to avoid -- tty_drain() releases
 * out_lock before touching the console for exactly this reason. Taking the
 * waiter under the lock and calling sched_wake() after the unlock is safe
 * because the waiter has already been cleared: a second interrupt arriving in
 * the gap finds no waiter and leaves the task alone, rather than waking it
 * twice.
 *
 * A full input ring drops the new byte rather than the oldest. The old byte is
 * the one a program is most likely to be waiting on, and a program that is
 * overwritten loses data it had already consumed; the newest is the one no
 * reader has committed to yet.
 */
void tty_in_push(char c)
{
    struct task *wake = NULL;
    u64 flags = spinlock_irqsave(&in_lock);
    int sig = tty_isig_signal((u8)c, &tty_term);

    if (sig) {
        u32 pgrp = tty_fg_pgrp_id ? (u32)tty_fg_pgrp_id
                                  : tty_waiter ? tty_waiter->pgid : 0;

        tty_flush_input();
        spinlock_unlock_irqrestore(&in_lock, flags);
        if (pgrp)
            signal_group(pgrp, sig);
        return;
    }

    /*
     * No logging from here. This runs on every keystroke inside an interrupt
     * handler, and reporting a full ring through the console would recurse
     * into the 8042 handshakes on a controller that is by definition not
     * keeping up. tty_read_dropped() is how the loss is found.
     */
    if (ring_push(&in_ring, (const u8 *)&c, 1) == 0)
        in_dropped++;

    if (tty_waiter) {
        wake = tty_waiter;
        task_get(wake);
        tty_waiter = NULL;
    }

    spinlock_unlock_irqrestore(&in_lock, flags);

    if (wake) {
        /* A VTIME read waits with a timer, any other read without one. */
        sched_interrupt_sleep(wake);
        sched_wake(wake);
        task_put(wake);
    }
    wait_queue_wake(&tty_input_queue);

    /* No echo here: the line discipline does it when the byte is read, because
     * the console lock cannot be taken from an interrupt handler. */
}

/*
 * Move anything the serial port has received into the input ring.
 *
 * COM1 has a receive interrupt (com1_irq() below). Readers also poll, so that a
 * UART whose interrupt does not arrive still gives a usable terminal. The two
 * cannot take the same byte twice: it leaves the FIFO when it is read.
 */
static void tty_poll_serial(void)
{
    char c;

    while (serial_getc(&c))
        tty_in_push((uint8_t)c);
}

/* ------------------------------------------------- COM1 receive interrupt --- */

/*
 * Interrupt enable register. Offset 1 from the base, bit 0 = "received data
 * available".
 *
 * Named here rather than taken from drivers/serial.h because serial.h exposes
 * the base address and the line status bits and nothing else -- serial.c keeps
 * the IER bit definitions to itself, which is defensible for a header that
 * documents output. The consequence is that nobody outside serial.c can turn
 * the UART's interrupts on, and serial_init() writes 0x00 there: the receiver
 * is off from boot until something here sets it. Reported to whoever owns the
 * driver; until then this is where the bit is set, and it is set exactly once,
 * in tty_init().
 */
#define UART_IER          1
#define UART_IER_RX_AVAILABLE 0x01

/*
 * Bytes the receive interrupt handler will take in one pass.
 *
 * A 16550 receive FIFO holds 16. Four times that is comfortably more than the
 * device can hold, so the bound cannot be reached with bytes still in the FIFO
 * -- and it is there anyway because a poll with no bound is a hang, which is
 * this file's own rule for every other device poll in it.
 *
 * The bound is not what makes a burst arrive whole; draining to the data-ready
 * bit going clear is. The line is level-sensitive on the FIFO trigger level, so
 * a device that still had bytes left would re-raise it anyway.
 */
#define COM1_FIFO_CAP     16
#define COM1_DRAIN_LIMIT  (COM1_FIFO_CAP * 4)

/*
 * Master 8259 data port, shared with the keyboard's unmask below. The remap in
 * idt.c left both lines masked; IRQ1 is bit 1 of that byte and IRQ4 is bit 4.
 */
#define PIC1_DATA_PORT       0x21
#define PIC1_IRQ_COM1_BIT    0x10

/*
 * The pins. All four are about the same failure: an interrupt that is never
 * delivered because a number was wrong, which looks exactly like a device that
 * does not work.
 *
 * VECTOR_IRQ_COM1 was 37 for a while -- one higher than the remap delivers --
 * and while it was, every IRQ in the kernel landed on the wrong vector. Nothing
 * inside the kernel can see that: the handler is installed on the number it is
 * named, the CPU arrives on a different one, and the two only disagree in a
 * register dump nobody takes. This assert is the check that would have caught
 * it, evaluated by the compiler instead of by a boot.
 */
_Static_assert(VECTOR_IRQ_COM1 == VECTOR_IRQ_BASE + 4,
           "COM1 is IRQ4 and the remap delivers VECTOR_IRQ_BASE + irq; a "
           "handler on any other vector is never entered");
_Static_assert(VECTOR_IRQ_COM1 < VECTOR_STUB_MAX,
           "interrupt_entry.S generates no stub at or past VECTOR_STUB_MAX, "
           "so this vector would be absorbed by the default handler");
_Static_assert(VECTOR_IRQ_COM1 != VECTOR_IRQ_KEYBOARD,
           "two drivers on one vector is the race idt_set_handler() warns "
           "about");
_Static_assert(PIC1_IRQ_COM1_BIT == (1u << 4),
           "IRQ4 is bit 4 of the master's interrupt mask register");
_Static_assert(UART_IER_RX_AVAILABLE == 1,
           "bit 0 of the UART's interrupt enable register is the receiver");
_Static_assert(COM1_DRAIN_LIMIT >= COM1_FIFO_CAP,
           "the drain bound must exceed what the receive FIFO can hold, or a "
           "burst is truncated with bytes still in the device");

/*
 * The register offsets this file touches are not assertable against each other
 * and are deliberately not pretended to be. Only UART_IER is named here; the
 * receive buffer and line status offsets live inside serial.c and are reached
 * through serial_getc(), so a constant that would "check" them would be checking
 * this file's copy of a number rather than the driver's.
 */

/*
 * COM1 receive interrupt.
 *
 * Drains the FIFO completely, in a loop, and that loop is not a refinement.
 *
 * The receive interrupt is level-sensitive on the trigger level rather than
 * latched per byte: reading the line status register does not acknowledge
 * anything, and it is the FIFO dropping below the trigger level that ends the
 * interrupt. So a handler that takes one byte and returns has, at that
 * moment, a FIFO still above the trigger with an interrupt line still asserted
 * -- and the PIC has already been told, by the EOI that interrupt_dispatch()
 * issues on the way out, that IRQ4 has been serviced. Whether the next byte is
 * ever delivered then depends on the device re-asserting a line the
 * acknowledgement just told it was cleared. Taking the whole burst in one pass
 * is what removes the question.
 *
 * The same reasoning is why this cannot be a single serial_getc() call: the
 * loop is the handler.
 *
 * Nothing is logged from here. This runs in interrupt context with the console
 * lock reachable from the interrupted code, and tty_in_push() already declines
 * to log for the same reason. tty_read_dropped() and the boot line from
 * tty_init() are how the path reports itself.
 */
static void com1_irq(struct interrupt_frame *frame)
{
    unsigned int drained = 0;
    char c;

    (void)frame;

    while (drained < COM1_DRAIN_LIMIT && serial_getc(&c)) {
        tty_in_push((uint8_t)c);
        drained++;
    }
}

/* Maximum bytes moved from the ring per lock hold, and the echo a single
 * byte can produce (erase is "\b \b"), bounding the echo buffer. */
#define TTY_CANON_BATCH 64
#define TTY_ECHO_CAP   (TTY_CANON_BATCH * 3)

/* c_iflag translation, which applies in both modes. */
static u8 tty_input_map(u8 c, const struct termios *t)
{
    return (t->c_iflag & ICRNL) && c == '\r' ? '\n' : c;
}

/* Apply one input byte to the line discipline. Runs under in_lock; echo is
 * appended to echo[] and written by the caller after the lock is dropped. */
static void canon_feed(u8 c, const struct termios *t, u8 *echo, size_t *elen)
{
    bool echo_on = (t->c_lflag & ECHO) != 0;

    if (c == t->c_cc[VERASE]) {
        if (canon_len > canon_commit) {
            /* Erase the whole last UTF-8 character, not just its final
             * byte, so a dangling lead byte (which renders as U+FFFD)
             * is never left behind in canon_buf. Each character occupies
             * exactly one screen column, so a single "\b \b" erases it. */
            size_t lead = canon_len - 1;
            while (lead > canon_commit &&
                   (canon_buf[lead] & 0xC0) == 0x80)
                lead--;
            canon_len = lead;
            if (echo_on && (t->c_lflag & ECHOE)) {
                echo[(*elen)++] = '\b';
                echo[(*elen)++] = ' ';
                echo[(*elen)++] = '\b';
            }
        }
        return;
    }

    if (c == t->c_cc[VKILL]) {
        canon_len = canon_commit;
        if (echo_on && (t->c_lflag & ECHOK))
            echo[(*elen)++] = '\n';
        return;
    }

    if (c == t->c_cc[VEOF]) {
        if (canon_len == canon_commit)
            canon_eof = true;
        else
            canon_commit = canon_len;
        return;
    }

    if (c == '\n') {
        if (canon_len < TTY_CANON_CAP) {
            canon_buf[canon_len++] = '\n';
            canon_commit = canon_len;
        }
        if (echo_on)
            echo[(*elen)++] = '\n';
        return;
    }

    if (canon_len + 1 >= TTY_CANON_CAP)
        return;
    canon_buf[canon_len++] = c;
    if (echo_on)
        echo[(*elen)++] = c;
}

/*
 * Sleep until input arrives, a signal needs handling, or `ns` passes (0 means
 * no time limit). Called with in_lock held, which it releases: publishing the
 * waiter and leaving the run queue under the lock that tty_in_push() takes is
 * what makes a byte arriving in between wake this task and not get lost.
 *
 * Returns -ERESTARTSYS if a signal ends the read. After 0 the caller looks at
 * the ring again, whatever the reason for the wakeup was.
 */
static int tty_wait_unlock(struct task *me, u64 ns, u64 flags)
{
    if (signal_has_unblocked_action(me)) {
        spinlock_unlock_irqrestore(&in_lock, flags);
        return signal_interrupted() ? -ERESTARTSYS : 0;
    }

    tty_waiter = me;
    if (ns)
        sched_prepare_sleep_current(ns);
    else
        sched_prepare_block_current();
    spinlock_unlock_irqrestore(&in_lock, flags);

    schedule();

    sched_finish_sleep_current();
    flags = spinlock_irqsave(&in_lock);
    if (tty_waiter == me)
        tty_waiter = NULL;
    spinlock_unlock_irqrestore(&in_lock, flags);
    return signal_interrupted() ? -ERESTARTSYS : 0;
}

/* Take buffered input through the line discipline until the echo buffer is full
 * or the input ends. Runs under in_lock. */
static void canon_pump(u8 *echo, size_t *elen)
{
    for (size_t i = 0; i < TTY_CANON_BATCH; i++) {
        u8 c;

        /* A complete line is waiting and there is no room after it: leave the
         * rest in the ring until a reader has taken the line. */
        if (canon_commit && canon_len + 1 >= TTY_CANON_CAP)
            break;
        if (ring_pop(&in_ring, &c, 1) == 0)
            break;
        canon_feed(tty_input_map(c, &tty_term), &tty_term, echo, elen);
    }
}

/*
 * Bring canon_buf up to date with the input ring. Echo is written with in_lock
 * dropped, and the ring is then looked at again. Returns with in_lock held and
 * its saved flags as the result.
 */
static u64 canon_settle_lock(void)
{
    for (;;) {
        u8 echo[TTY_ECHO_CAP];
        size_t elen = 0;
        u64 flags = spinlock_irqsave(&in_lock);

        canon_pump(echo, &elen);
        if (!elen)
            return flags;
        spinlock_unlock_irqrestore(&in_lock, flags);
        tty_write((const char *)echo, elen);
    }
}

/* A line, or the part of one that VEOF committed, or end of file. */
static bool canon_ready(void)
{
    return canon_commit > 0 || (canon_eof && canon_len == 0);
}

/* Take up to `count` bytes from the front of canon_buf. Under in_lock. */
static size_t canon_take(char *buf, size_t count, size_t available)
{
    size_t n = MIN(count, available);

    memcpy(buf, canon_buf, n);
    memmove(canon_buf, canon_buf + n, canon_len - n);
    canon_len -= n;
    canon_commit -= MIN(n, canon_commit);
    return n;
}

/*
 * The canonical read. Returns at most one line, part of one if count is
 * smaller, or 0 at end of file. `me` is the task to put to sleep until a line is
 * complete; without it an incomplete line is -EAGAIN.
 */
static ssize_t tty_read_canon(char *buf, size_t count, struct task *me)
{
    for (;;) {
        u64 flags;
        int rc;

        tty_poll_serial();
        flags = canon_settle_lock();

        if (canon_ready()) {
            size_t line = 0;
            size_t n;

            while (line < canon_commit && canon_buf[line++] != '\n')
                ;
            if (line == 0)
                canon_eof = false;
            n = canon_take(buf, count, line);
            spinlock_unlock_irqrestore(&in_lock, flags);
            return (ssize_t)n;
        }

        if (!me) {
            spinlock_unlock_irqrestore(&in_lock, flags);
            return -EAGAIN;
        }
        rc = tty_wait_unlock(me, 0, flags);
        if (rc < 0)
            return rc;
    }
}

/* VTIME counts tenths of a second. */
#define TTY_VTIME_NS 100000000ULL

/*
 * The non-canonical read. VMIN and VTIME decide when it returns:
 *
 *   VMIN > 0, VTIME = 0   when VMIN bytes have arrived;
 *   VMIN > 0, VTIME > 0   the same, or when VTIME passes after a byte with no
 *                         other one. The timer starts at the first byte;
 *   VMIN = 0, VTIME > 0   at the first byte, or with 0 after VTIME;
 *   VMIN = 0, VTIME = 0   at once, with whatever is there.
 *
 * A read for fewer than VMIN bytes returns when it has what it asked for. A
 * signal ends the read with the bytes it has, or with -ERESTARTSYS if there are none.
 * Without `me` a read that would wait returns what it has, or -EAGAIN.
 */
static ssize_t tty_read_raw(char *buf, size_t count, struct task *me,
                            const struct termios *t)
{
    size_t want = MIN(count, MAX((size_t)t->c_cc[VMIN], (size_t)1));
    u64 vtime = t->c_cc[VTIME] * TTY_VTIME_NS;
    bool polling = t->c_cc[VMIN] == 0 && vtime == 0;
    u64 deadline = 0;
    size_t got = 0;

    if (t->c_cc[VMIN] == 0 && vtime)
        deadline = sched_now_ns() + vtime;

    for (;;) {
        u64 flags, now;
        size_t n;
        int rc;

        /* The fallback for a UART whose receive interrupt does not fire. */
        tty_poll_serial();

        flags = spinlock_irqsave(&in_lock);
        n = ring_pop(&in_ring, (u8 *)buf + got, count - got);
        if (n) {
            spinlock_unlock_irqrestore(&in_lock, flags);
            for (size_t i = got; i < got + n; i++)
                buf[i] = (char)tty_input_map((u8)buf[i], t);
            if (t->c_lflag & ECHO)
                tty_write(buf + got, n);
            got += n;
            if (got >= want)
                return (ssize_t)got;
            if (t->c_cc[VMIN] && vtime)
                deadline = sched_now_ns() + vtime;
            continue;
        }

        now = sched_now_ns();
        if (!me || polling || (deadline && now >= deadline)) {
            spinlock_unlock_irqrestore(&in_lock, flags);
            return got || me || polling ? (ssize_t)got : -EAGAIN;
        }
        rc = tty_wait_unlock(me, deadline ? deadline - now : 0, flags);
        if (rc < 0)
            return got ? (ssize_t)got : rc;
    }
}

/*
 * Job control: a program that is not in the foreground process group must not
 * use the terminal. It gets `sig`, SIGTTIN for a read and SIGTTOU for a change
 * of settings, which stops it until the shell brings it to the foreground.
 *
 * A program that blocks or ignores the signal gets an error for a read and may
 * change settings. That is how a shell takes the terminal back. Without a
 * foreground group there is no job control and everything is allowed.
 */
int tty_check_foreground(int sig)
{
    struct task *me = current_task();

    for (;;) {
        int fg = tty_fg_pgrp();

        if (!me || fg == 0 || me->pgid == (u32)fg)
            return 0;
        if (signal_is_discarded(me, sig))
            return sig == SIGTTIN ? -EIO : 0;
        signal_group(me->pgid, sig);
        if (signal_interrupted())
            return -ERESTARTSYS;
    }
}

ssize_t tty_read(char *buf, size_t count, bool block)
{
    struct task *me = block ? current_task() : NULL;
    struct termios t;
    int rc;

    if (!buf || count == 0)
        return 0;
    rc = tty_check_foreground(SIGTTIN);
    if (rc < 0)
        return rc;

    tty_termios_get(&t);
    if (t.c_lflag & ICANON)
        return tty_read_canon(buf, count, me);
    return tty_read_raw(buf, count, me, &t);
}

bool tty_readable(void)
{
    struct termios t;
    bool ready;
    u64 flags;

    tty_termios_get(&t);
    if (t.c_lflag & ICANON) {
        /* Nobody else edits the line while the program polls for it. */
        flags = canon_settle_lock();
        ready = canon_ready();
    } else {
        /* Ready means a read returns without waiting. With VTIME set, one byte
         * is enough for the read to end by itself. */
        size_t want = t.c_cc[VTIME] ? 1 : MAX((size_t)t.c_cc[VMIN], (size_t)1);

        flags = spinlock_irqsave(&in_lock);
        ready = in_ring.count >= want;
    }
    spinlock_unlock_irqrestore(&in_lock, flags);
    return ready;
}

u64 tty_read_dropped(void)
{
    u64 flags = spinlock_irqsave(&in_lock);
    u64 n = in_dropped;

    spinlock_unlock_irqrestore(&in_lock, flags);
    return n;
}

/* ------------------------------------------------------- PS/2 keyboard ---- */
/* The PS/2 driver translates scancodes and delivers each resulting byte here. */
static void keyboard_callback(char c)
{
    tty_in_push(c);
}

/*
 * The console reads raw bytes and echoes nothing, so its defaults say so. Output
 * processing is what the console always does for '\n', so OPOST and ONLCR are
 * reported as set. The control characters are the usual terminal ones.
 */
static void tty_termios_defaults(struct termios *t)
{
    memset(t, 0, sizeof(*t));
    t->c_oflag = OPOST | ONLCR;
    t->c_cflag = CS8 | CREAD | CLOCAL;
    t->c_cc[VINTR] = 0x03;
    t->c_cc[VQUIT] = 0x1c;
    t->c_cc[VERASE] = 0x7f;
    t->c_cc[VKILL] = 0x15;
    t->c_cc[VEOF] = 0x04;
    t->c_cc[VSUSP] = 0x1a;
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}

void tty_termios_get(struct termios *t)
{
    u64 flags = spinlock_irqsave(&in_lock);

    *t = tty_term;
    spinlock_unlock_irqrestore(&in_lock, flags);
}

int tty_fg_pgrp(void)
{
    u64 flags = spinlock_irqsave(&in_lock);
    int pgrp = tty_fg_pgrp_id;

    spinlock_unlock_irqrestore(&in_lock, flags);
    return pgrp;
}

int tty_set_fg_pgrp(int pgrp)
{
    u64 flags;

    if (pgrp <= 0)
        return -EINVAL;
    if (signal_group((u32)pgrp, 0) == 0)
        return -ESRCH;
    flags = spinlock_irqsave(&in_lock);
    tty_fg_pgrp_id = pgrp;
    spinlock_unlock_irqrestore(&in_lock, flags);
    return 0;
}

/* Put canon_buf back at the front of the input ring. What does not fit is
 * counted as dropped input. Runs under in_lock. */
static void canon_to_ring(void)
{
    size_t n = MIN(canon_len, TTY_RING_CAP - in_ring.count);

    in_dropped += canon_len - n;
    for (size_t i = n; i-- > 0;) {
        in_ring.tail = (in_ring.tail ? in_ring.tail : TTY_RING_CAP) - 1;
        in_ring.buf[in_ring.tail] = canon_buf[i];
    }
    in_ring.count += n;
    canon_reset();
}

void tty_termios_set(const struct termios *t, bool flush_input)
{
    u64 flags = spinlock_irqsave(&in_lock);

    /* An unfinished line belongs to canonical mode: hand it to the raw reader,
     * ahead of anything still in the ring. */
    if (!(t->c_lflag & ICANON) && canon_len)
        canon_to_ring();
    tty_term = *t;
    if (flush_input)
        tty_flush_input();
    spinlock_unlock_irqrestore(&in_lock, flags);

    /* The same input can be readable in one mode and not in the other. */
    wait_queue_wake(&tty_input_queue);
}

void tty_init(void)
{
    u64 flags = irq_save();

    tty_termios_defaults(&tty_term);
    uint8_t config;

    pic_remap();

    /*
     * PS/2 keyboard: let the driver handle the controller, IRQ handler, and
     * PIC unmask. The driver calls our keyboard_callback() to deliver decoded
     * keystrokes into the input ring.
     */
    ps2kbd_init(keyboard_callback);

    /* The mouse shares the 8042 output buffer with the keyboard, so it is
     * initialised after the keyboard driver has written the controller
     * configuration byte it owns. */
    ps2mouse_init();

    /* Sound Blaster 16: DSP reset, IRQ5 handler, DMA channel 1. */
    sb16_init();

    spinlock_init(&out_lock);
    spinlock_init(&in_lock);
    out_ring.buf = out_storage;
    in_ring.buf  = in_storage;

    /*
     * Read the storage back and complain here if it did not stick.
     *
     * The rings are declared with `.buf = NULL` and get their storage here, so
     * a store that is lost, reordered past the calls below, or aimed at a
     * different object leaves a ring that looks initialised and is not. Every
     * later symptom is a write to address 0 from ring_push() on some process's
     * first write -- which says nothing about where the value went, and has
     * been seen to happen on roughly one boot in four and not at all on others.
     *
     * Checking it here turns that into a located failure at the point where the
     * invariant is established, which is the only place it can be checked. It
     * costs one load and one compare, once, before interrupts are re-enabled.
     */
    if (out_ring.buf != out_storage || in_ring.buf != in_storage) {
        klog(KLOG_FATAL,
             "tty: ring storage did not attach (out %p expected %p, "
             "in %p expected %p)\n",
             (void *)out_ring.buf, (void *)out_storage,
             (void *)in_ring.buf, (void *)in_storage);
        return;
    }

    /*
     * Handler before the line is unmasked, in that order and not the other
     * way round. An unmasked line whose vector is still the default handler
     * fires on every keystroke into a function that only counts, and worse,
     * it re-arms the line from inside a handler that has already been
     * entered by the same interrupt.
     */
    idt_set_handler(VECTOR_IRQ_COM1, com1_irq, IST_NONE, 0);

    /*
     * The UART's own half of the same rule. serial_init() programs the
     * interrupt enable register to 0x00, so the receiver has been raising
     * nothing since boot and no amount of unmasking IRQ4 would produce an
     * interrupt. Read-modify-write rather than a plain assignment: bit 1 is
     * the transmit-empty interrupt, which belongs to whoever wants it, and
     * silently clearing it here would make this file responsible for a
     * decision it did not make.
     *
     * ps2kbd_init() already cleared the IRQ1 (keyboard) bit, so only COM1
     * (bit 4) is cleared here.
     *
     * Still before the PIC unmask below, so the line cannot become visible
     * before there is something behind it.
     */
    outb(COM1 + UART_IER,
         (uint8_t)(inb(COM1 + UART_IER) | UART_IER_RX_AVAILABLE));

    config = inb(PIC1_DATA_PORT);
    config &= (uint8_t)~PIC1_IRQ_COM1_BIT;
    outb(PIC1_DATA_PORT, config);

    /*
     * Read back what the mask actually became. Keyboard is handled by
     * ps2kbd_init(); only COM1 has to pass this check. This is a pin and
     * not politeness -- the whole difference between a tty that can be
     * typed at and one that cannot comes down to whether this bit cleared
     * or did not. OCPW1 reads back what the driver is using rather than
     * what was written to it.
     */
    config = inb(PIC1_DATA_PORT);
    if (config & PIC1_IRQ_COM1_BIT) {
        klog(KLOG_FATAL, "tty: COM1 unmask did not take, mask is %#x\n",
             (unsigned)config);
        return;
    }

    if (!(inb(COM1 + UART_IER) & UART_IER_RX_AVAILABLE))
        klog(KLOG_FATAL, "tty: COM1 receive interrupt enable did not "
             "take, IER is %#x\n", (unsigned)inb(COM1 + UART_IER));


    irq_restore(flags);

    klog(KLOG_INFO, "tty: rings %u bytes each, 8042 up, keyboard on "
         "vector %u, COM1 receive on vector %u\n", (unsigned)TTY_RING_CAP,
         VECTOR_IRQ_KEYBOARD, VECTOR_IRQ_COM1);
}
