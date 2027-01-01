/*
 * execl.c - execve(2) with the arguments one after the other.
 */
#include <stdarg.h>
#include <stddef.h>
#include <unistd.h>

/* The arguments after `first`, up to a NULL. They are on the stack already, so there is room
 * for their pointers too. */
#define COLLECT(argv, first, ap)                            \
    size_t count = 1;                                       \
    va_start(ap, first);                                    \
    while (va_arg(ap, char *))                              \
        count++;                                            \
    va_end(ap);                                             \
    char *argv[count + 1];                                  \
    argv[0] = (char *)(first);                              \
    va_start(ap, first);                                    \
    for (size_t i = 1; i <= count; i++)                     \
        argv[i] = va_arg(ap, char *)

int execl(const char *path, const char *first, ...)
{
    va_list ap;

    COLLECT(argv, first, ap);
    va_end(ap);
    return execv(path, argv);
}

int execlp(const char *file, const char *first, ...)
{
    va_list ap;

    COLLECT(argv, first, ap);
    va_end(ap);
    return execvp(file, argv);
}

/* The environment comes after the NULL. */
int execle(const char *path, const char *first, ...)
{
    char *const *environment;
    va_list ap;

    COLLECT(argv, first, ap);
    environment = va_arg(ap, char *const *);
    va_end(ap);
    return execve(path, argv, environment);
}
