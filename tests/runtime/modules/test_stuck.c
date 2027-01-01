/*
 * test_stuck.c - a module that uses something that is not for modules.
 */
#include <module.h>
#include <process.h>

static int stuck_init(void)
{
    return process_create_init() ? 0 : -1;
}

module_init(stuck_init);
