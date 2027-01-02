/*
 * timers.c - timers that send a signal, and timers behind a descriptor.
 */
#include <signal.h>
#include <sys/time.h>
#include <sys/timerfd.h>
#include <time.h>
#include <unistd.h>

extern int sys_setitimer(int which, const struct itimerval *value,
                         struct itimerval *old);
extern int sys_getitimer(int which, struct itimerval *value);
extern int sys_timer_create(clockid_t clock, struct sigevent *event, int *id);
extern int sys_timer_settime(int id, int flags, const struct itimerspec *value,
                             struct itimerspec *old);
extern int sys_timer_gettime(int id, struct itimerspec *value);
extern int sys_timer_getoverrun(int id);
extern int sys_timer_delete(int id);
/* For SIGEV_THREAD, in thread/timer.c. */
extern int __timer_create_thread(clockid_t clock, const struct sigevent *event, timer_t *timer);
extern void __timer_forget(timer_t timer);
extern int sys_timerfd_create(clockid_t clock, int flags);
extern int sys_timerfd_settime(int fd, int flags, const struct itimerspec *value,
                               struct itimerspec *old);
extern int sys_timerfd_gettime(int fd, struct itimerspec *value);

int setitimer(int which, const struct itimerval *value, struct itimerval *old)
{
    return sys_setitimer(which, value, old);
}

int getitimer(int which, struct itimerval *value)
{
    return sys_getitimer(which, value);
}

/* Returns what was left of the last alarm, rounded up so that a running alarm does not
 * look like none. */
unsigned int alarm(unsigned int seconds)
{
    struct itimerval value = { .it_value.tv_sec = seconds }, old;

    if (sys_setitimer(ITIMER_REAL, &value, &old) < 0)
        return 0;
    return (unsigned int)old.it_value.tv_sec + (old.it_value.tv_usec != 0);
}

int timer_create(clockid_t clock, struct sigevent *event, timer_t *timer)
{
    if (event && event->sigev_notify == SIGEV_THREAD)
        return __timer_create_thread(clock, event, timer);
    return sys_timer_create(clock, event, timer);
}

int timer_settime(timer_t timer, int flags, const struct itimerspec *value,
                  struct itimerspec *old)
{
    return sys_timer_settime(timer, flags, value, old);
}

int timer_gettime(timer_t timer, struct itimerspec *value)
{
    return sys_timer_gettime(timer, value);
}

int timer_getoverrun(timer_t timer)
{
    return sys_timer_getoverrun(timer);
}

int timer_delete(timer_t timer)
{
    /* First, because then another timer can get the id. */
    __timer_forget(timer);
    return sys_timer_delete(timer);
}

int timerfd_create(clockid_t clock, int flags)
{
    return sys_timerfd_create(clock, flags);
}

int timerfd_settime(int fd, int flags, const struct itimerspec *value,
                    struct itimerspec *old)
{
    return sys_timerfd_settime(fd, flags, value, old);
}

int timerfd_gettime(int fd, struct itimerspec *value)
{
    return sys_timerfd_gettime(fd, value);
}
