/*
 * test_loop.c - a module that needs itself, which cannot work.
 */
#include <module.h>

MODULE_DEPENDS("test_loop");

static int loop_init(void)
{
    return 0;
}

module_init(loop_init);
