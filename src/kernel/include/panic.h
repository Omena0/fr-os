/*
 * panic.h - stopping when it is not possible to go on.
 */
#ifndef PANIC_H
#define PANIC_H

#include <types.h>

struct interrupt_frame;

/*
 * Say why, where and who, and what led there, and stop the machine. It can be called from
 * anywhere. docs/src/kernel/panic-system.md explains what it prints.
 */
__noreturn void panic(const char *fmt, ...)
    __attribute__((format(printf, 1, 2)));

/* The same for an exception. `frame_pointer` is the rbp of the code that it hit. */
__noreturn void panic_exception(const struct interrupt_frame *f, u64 frame_pointer,
                                const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

/*
 * Panic if something does not hold that always has to: where going on would corrupt
 * memory. Not for what can happen.
 */
#define BUG_ON(cond)                                                      \
    do {                                                                  \
        if (unlikely(cond))                                               \
            panic("BUG at %s:%d: %s", __FILE__, __LINE__, #cond);         \
    } while (0)

#define BUG() panic("BUG at %s:%d", __FILE__, __LINE__)

/* The same the other way around, with an explanation. */
#define ASSERT_MSG(cond, ...)                                             \
    do {                                                                  \
        if (unlikely(!(cond)))                                            \
            panic("assertion failed: " #cond "\n  " __VA_ARGS__);         \
    } while (0)

#endif /* PANIC_H */
