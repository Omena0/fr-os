/*
 * futex.h - waiting for a word in memory to change, which locks of programs are made of.
 */
#ifndef KERNEL_FUTEX_H
#define KERNEL_FUTEX_H

#include <types.h>

struct task;

/* Sleep while the word at `address` is `expected`, until a wakeup with a bit that is also in
 * `bits`, or until `deadline`, a time of `clock` or WAIT_FOREVER. A wait without a deadline
 * starts again after a signal whose handler has SA_RESTART. */
long futex_wait(u64 address, u32 expected, int clock, u64 deadline, u32 bits);

/* Wake up to `count` tasks. Returns how many. */
long futex_wake(u64 address, u32 count, u32 bits);

/* Wake up to `wake` tasks, and let up to `move` others wait for the word at `target`
 * instead. With `expected`, only if the word at `address` has that value. Returns how many
 * were woken or moved. */
long futex_requeue(u64 address, u32 wake, u32 move, u64 target, const u32 *expected);

/* The current task ends or runs another program: give up the locks on its robust list, and
 * say that it is gone where set_tid_address() asked for it. */
void futex_release(struct task *task);

#endif
