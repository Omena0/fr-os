/*
 * attr.c - what a thread is created with.
 */
#include <errno.h>
#include <stdio.h>
#include <sys/resource.h>
#include "thread.h"

#define PAGE 4096u
#define STACK_SIZE_DEFAULT (8u << 20)   /* only what is used takes memory */

int pthread_attr_init(pthread_attr_t *attr)
{
    *attr = (pthread_attr_t){ .stack_size = STACK_SIZE_DEFAULT, .guard_size = PAGE };
    return 0;
}

int pthread_attr_destroy(pthread_attr_t *attr)
{
    (void)attr;
    return 0;
}

int pthread_attr_setdetachstate(pthread_attr_t *attr, int state)
{
    if (state != PTHREAD_CREATE_JOINABLE && state != PTHREAD_CREATE_DETACHED)
        return EINVAL;
    attr->detached = state;
    return 0;
}

int pthread_attr_getdetachstate(const pthread_attr_t *attr, int *state)
{
    *state = attr->detached;
    return 0;
}

int pthread_attr_setstacksize(pthread_attr_t *attr, size_t size)
{
    if (size < PTHREAD_STACK_MIN)
        return EINVAL;
    attr->stack_size = size;
    return 0;
}

int pthread_attr_getstacksize(const pthread_attr_t *attr, size_t *size)
{
    *size = attr->stack_size;
    return 0;
}

int pthread_attr_setguardsize(pthread_attr_t *attr, size_t size)
{
    if (size > SIZE_MAX / 4)
        return EINVAL;
    attr->guard_size = (size + PAGE - 1) & -(size_t)PAGE;
    return 0;
}

int pthread_attr_getguardsize(const pthread_attr_t *attr, size_t *size)
{
    *size = attr->guard_size;
    return 0;
}

int pthread_attr_setstack(pthread_attr_t *attr, void *stack, size_t size)
{
    if (size < PTHREAD_STACK_MIN || !stack || ((uintptr_t)stack + size) % 16)
        return EINVAL;
    attr->stack = stack;
    attr->stack_size = size;
    return 0;
}

int pthread_attr_getstack(const pthread_attr_t *attr, void **stack, size_t *size)
{
    *stack = attr->stack;
    *size = attr->stack_size;
    return 0;
}

int pthread_attr_setscope(pthread_attr_t *attr, int scope)
{
    (void)attr;
    return scope == PTHREAD_SCOPE_SYSTEM ? 0 : scope == PTHREAD_SCOPE_PROCESS ? ENOTSUP : EINVAL;
}

int pthread_attr_getscope(const pthread_attr_t *attr, int *scope)
{
    (void)attr;
    *scope = PTHREAD_SCOPE_SYSTEM;
    return 0;
}

/* Programs cannot choose how they are scheduled yet, so there is only one answer. */
int pthread_attr_setinheritsched(pthread_attr_t *attr, int inherit)
{
    (void)attr;
    return inherit == PTHREAD_INHERIT_SCHED ? 0 :
           inherit == PTHREAD_EXPLICIT_SCHED ? ENOTSUP : EINVAL;
}

int pthread_attr_getinheritsched(const pthread_attr_t *attr, int *inherit)
{
    (void)attr;
    *inherit = PTHREAD_INHERIT_SCHED;
    return 0;
}

/* The stack of the first thread is where the kernel put it. */
static int first_stack(pthread_attr_t *attr)
{
    FILE *maps = fopen("/proc/self/maps", "re");
    char line[512];
    unsigned long start, end, here = (unsigned long)__builtin_frame_address(0);
    int err = ENOENT;

    if (!maps)
        return errno;
    while (err && fgets(line, sizeof(line), maps))
        if (sscanf(line, "%lx-%lx", &start, &end) == 2 && here >= start && here < end) {
            attr->stack = (void *)start;
            attr->stack_size = end - start;
            err = 0;
        }
    fclose(maps);
    return err;
}

int pthread_getattr_np(pthread_t thread, pthread_attr_t *attr)
{
    const struct thread *t = (const struct thread *)thread;

    *attr = (pthread_attr_t){ .stack_size = t->stack_size, .guard_size = t->guard_size,
                              .stack = t->stack, .detached = t->state == THREAD_DETACHED };
    if (t->stack)
        return 0;
    return t == this_thread() ? first_stack(attr) : ENOTSUP;
}
