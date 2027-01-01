/*
 * symbols.h - which function an address of the kernel or of a module is in, and the
 * calls that led to one.
 *
 * tools/symbols.py makes the table of the kernel from its linked image, and the loader of
 * modules keeps one for each. Nothing here takes a lock, allocates or faults, so that it
 * works in a panic.
 */
#ifndef SYMBOLS_H
#define SYMBOLS_H

#include <types.h>

struct task;
struct textbuf;

struct symbol {
    const char *name;
    const char *file;           /* as "mm/pmm.c", or NULL in a module */
    const char *module;         /* or NULL */
    u64 start, size;
};

/* Longer names are cut. */
#define SYMBOL_TEXT_MAX 96

bool symbol_find(u64 address, struct symbol *out);

/* "name+0x12/0x80 (mm/pmm.c)", or only the address. For a return address, `address` is
 * the one after the call, which can be in another function already. */
const char *symbol_text(char *buf, size_t size, u64 address, bool is_return);

#define STACK_DEPTH_MAX 32

/* Where the calls return to, the innermost first, from the frame that `frame_pointer`
 * points to. */
size_t stack_walk(u64 frame_pointer, u64 *out, size_t max);
/* The same for a task that is not running: where it waits comes first. */
size_t stack_walk_task(const struct task *t, u64 *out, size_t max);

/* Whether the page of a kernel address can be read. */
bool address_is_mapped(u64 address);

#endif /* SYMBOLS_H */
