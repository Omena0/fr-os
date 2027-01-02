/*
 * fork.c - what programs want to do before and after fork(2) (pthread_atfork).
 */
#include <errno.h>
#include <stdlib.h>
#include "thread.h"

struct handlers {
    void (*run[3])(void);
    struct handlers *older, *newer;
};

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct handlers *newest, *oldest;

int pthread_atfork(void (*prepare)(void), void (*parent)(void), void (*child)(void))
{
    struct handlers *h = malloc(sizeof(*h));

    if (!h)
        return ENOMEM;
    *h = (struct handlers){ .run = { prepare, parent, child } };
    pthread_mutex_lock(&lock);
    h->older = newest;
    *(newest ? &newest->newer : &oldest) = h;
    newest = h;
    pthread_mutex_unlock(&lock);
    return 0;
}

/* The newest comes first before the fork, and last after it. The list is locked meanwhile. */
void __atfork_run(int when)
{
    if (!when)
        pthread_mutex_lock(&lock);
    for (struct handlers *h = when ? oldest : newest; h; h = when ? h->newer : h->older)
        if (h->run[when])
            h->run[when]();
    if (when == 2)
        lock = (pthread_mutex_t)PTHREAD_MUTEX_INITIALIZER;
    else if (when)
        pthread_mutex_unlock(&lock);
}
