/*
 * module.h - parts of the kernel that start by themselves.
 *
 * A driver or a filesystem names its init function here, and nothing else has to know
 * that it exists. docs/src/kernel/module-system.md describes it.
 */
#ifndef MODULE_H
#define MODULE_H

/* Returns 0 or a negative errno, such as -ENODEV if the hardware is not there. */
typedef int (*initcall_t)(void);

/* The alignment makes the linker put them together as an array. */
struct initcall {
    initcall_t call;
    const char *name;
} __attribute__((aligned(16)));

/* The levels run in this order. In one level, the order is that of the source paths. */
#define __INITCALL(level, fn) \
    static const struct initcall __initcall_##fn \
        __attribute__((used, section(".initcalls." #level))) = { fn, #fn }

#define bus_initcall(fn) __INITCALL(1, fn)      /* finds devices */
#define fs_initcall(fn)  __INITCALL(2, fn)      /* a kind of filesystem */
#define module_init(fn)  __INITCALL(3, fn)      /* everything else */

/* Run all of them. */
void initcalls_run(void);

#endif /* MODULE_H */
