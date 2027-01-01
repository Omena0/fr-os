/*
 * export.h - what modules may use of the kernel, and of other modules.
 */
#ifndef EXPORT_H
#define EXPORT_H

#include <types.h>

struct kernel_symbol {
    const void *address;
    const char *name;
};

/* Goes after the definition. Nothing else can be used from a module. */
#define EXPORT_SYMBOL(symbol) \
    static const struct kernel_symbol __export_##symbol \
        __attribute__((used, section(".ksymtab"), aligned(8))) = { &symbol, #symbol }

#endif /* EXPORT_H */
