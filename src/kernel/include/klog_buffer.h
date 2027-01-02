/*
 * klog_buffer.h - the last messages of the kernel, for /dev/kmsg and for the report of a panic.
 */
#ifndef KLOG_BUFFER_H
#define KLOG_BUFFER_H

#include <klog.h>
#include <waitqueue.h>

#define KLOG_TEXT_MAX      512
#define KLOG_SUBSYSTEM_MAX 16

struct klog_entry {
    u64 number;                 /* they count from 0 */
    u64 time;                   /* in microseconds since klog_init() */
    u32 cpu;
    klog_level_t level;
    char subsystem[KLOG_SUBSYSTEM_MAX];
    char text[KLOG_TEXT_MAX];
};

/* Add a message. It can be called from anywhere, and never waits for a reader. */
void klog_store(klog_level_t level, u32 cpu, u64 time, const char *subsystem,
                const char *text);

/* Get the oldest message whose number is at least `number`. Returns false if there is none. */
bool klog_fetch(u64 number, struct klog_entry *out);

/* The number that the next message gets. */
u64 klog_next_number(void);

/* For a panic, which can interrupt code that holds the lock. */
void klog_break_lock(void);

/* Woken after new messages, but only by the next tick of the clock: a message can come from code
 * that holds the locks which waking a task needs. */
extern struct wait_queue klog_readers;
void klog_tick(void);

#endif /* KLOG_BUFFER_H */
