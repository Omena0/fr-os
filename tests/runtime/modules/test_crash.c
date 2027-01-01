/*
 * test_crash.c - a module that stops the kernel, for tests/panic_smoke.py.
 */
#include <kstring.h>
#include <module.h>
#include <panic.h>
#include <uapi/errno.h>

MODULE_DESCRIPTION("Stops the kernel");

static char how[16];
MODULE_PARAM(how, "read, call, panic or assert");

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

static int crash_init(void)
{
    if (!strcmp(how, "read"))
        return crash_read() + 1;
    if (!strcmp(how, "call"))
        return crash_call() + 1;
    if (!strcmp(how, "panic"))
        panic("the module wants it, %d", 42);
    ASSERT_MSG(strcmp(how, "assert"), "it was asked for");
    return -EINVAL;
}

module_init(crash_init);
