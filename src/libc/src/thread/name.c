/*
 * name.c - names of threads, which ps and /proc show.
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/prctl.h>
#include <unistd.h>
#include "thread.h"

#define NAME_SIZE 16

static int open_name(const struct thread *t, int flags)
{
    char path[64];

    snprintf(path, sizeof(path), "/proc/self/task/%u/comm", t->tid);
    return open(path, flags | O_CLOEXEC);
}

int pthread_setname_np(pthread_t thread, const char *name)
{
    const struct thread *t = (const struct thread *)thread;
    size_t length = strlen(name);
    int fd, err = 0, state;

    if (length >= NAME_SIZE)
        return ERANGE;
    if (t == this_thread())
        return prctl(PR_SET_NAME, (unsigned long)name, 0, 0, 0) < 0 ? errno : 0;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &state);
    fd = open_name(t, O_WRONLY);
    if (fd < 0 || write(fd, name, length) < 0)
        err = errno;
    if (fd >= 0)
        close(fd);
    pthread_setcancelstate(state, NULL);
    return err;
}

int pthread_getname_np(pthread_t thread, char *name, size_t size)
{
    const struct thread *t = (const struct thread *)thread;
    int fd, err = 0, state;
    ssize_t n;

    if (size < NAME_SIZE)
        return ERANGE;
    if (t == this_thread())
        return prctl(PR_GET_NAME, (unsigned long)name, 0, 0, 0) < 0 ? errno : 0;
    pthread_setcancelstate(PTHREAD_CANCEL_DISABLE, &state);
    fd = open_name(t, O_RDONLY);
    n = fd < 0 ? -1 : read(fd, name, size);
    if (n < 0)
        err = errno;
    else
        name[n ? n - 1 : 0] = '\0';     /* in place of the newline */
    if (fd >= 0)
        close(fd);
    pthread_setcancelstate(state, NULL);
    return err;
}
