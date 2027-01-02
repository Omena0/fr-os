/*
 * test_crash.c - a module that stops the kernel, for tests/panic_smoke.py.
 */
#include <kstring.h>
#include <module.h>
#include <panic.h>
#include <uapi/errno.h>

MODULE_DESCRIPTION("Stops the kernel");

static char how[16];
MODULE_PARAM(how, "read, call, user, write, stack, panic or assert");

static int *volatile nowhere = (int *)0x18;
static void (*volatile no_code)(void);

static __attribute__((noinline)) int crash_read(void)
{
    return *nowhere + 1;
}

static __attribute__((noinline)) int crash_call(void)
{
    no_code();
    return 1;
}

/* The stack of the program is mapped there, but that is not for the kernel. */
static int *volatile of_program = (int *)0x7fffffffeff0;

static __attribute__((noinline)) int crash_user(void)
{
    return *of_program + 1;
}

/* The code of the kernel is read-only. */
static __attribute__((noinline)) int crash_write(void)
{
    *(volatile char *)(uintptr_t)strcmp = 0;
    return 1;
}

/* Calls itself until the stack is full. */
static volatile bool forever = true;

static __attribute__((noinline)) int crash_stack(volatile char *before)
{
    volatile char here[256];

    here[0] = before ? before[0] : 1;
    return forever ? crash_stack(here) + here[0] : 0;
}

static int crash_init(void)
{
    if (!strcmp(how, "read"))
        return crash_read() + 1;
    if (!strcmp(how, "call"))
        return crash_call() + 1;
    if (!strcmp(how, "user"))
        return crash_user() + 1;
    if (!strcmp(how, "write"))
        return crash_write() + 1;
    if (!strcmp(how, "stack"))
        return crash_stack(NULL) + 1;
    if (!strcmp(how, "panic"))
        panic("the module wants it, %d", 42);
    ASSERT_MSG(strcmp(how, "assert"), "it was asked for");
    return -EINVAL;
}

module_init(crash_init);
