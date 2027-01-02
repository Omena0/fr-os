# IPC Syscalls

## Syscall Table: IPC and Events (Numbers 128–159)

The range also holds audio calls and a few process calls that no longer fit in 0–31. `src/include/uapi/syscall.h` has all numbers.

| Number | Name | Signature | Description |
|---|---|---|---|
| 128 | `sys_pipe` | `int sys_pipe(int fds[2])` | Create anonymous pipe. `fds[0]` = read end, `fds[1]` = write end. |
| 129 | `sys_pipe2` | `int sys_pipe2(int fds[2], int flags)` | Like `pipe`, with `O_CLOEXEC` and `O_NONBLOCK`. |
| 130 | `sys_futex` | `int sys_futex(uint32_t *uaddr, int op, uint32_t val, const struct timespec *timeout, uint32_t *uaddr2, uint32_t val3)` | Fast userspace mutex primitive. |
| 134 | `sys_rt_sigqueueinfo` | `int sys_rt_sigqueueinfo(pid_t pid, int sig, const siginfo_t *info)` | Send a signal with a value. |
| 135 | `sys_eventfd2` | `int sys_eventfd2(unsigned int initval, int flags)` | A counter behind a descriptor. |
| 136 | `sys_timerfd_create` | `int sys_timerfd_create(clockid_t clock, int flags)` | A timer behind a descriptor. |
| 137 | `sys_timerfd_settime` | `int sys_timerfd_settime(int fd, int flags, const struct itimerspec *value, struct itimerspec *old)` | Start or stop it. With `TFD_TIMER_CANCEL_ON_SET`, reads tell when somebody has set the clock. |
| 138 | `sys_timerfd_gettime` | `int sys_timerfd_gettime(int fd, struct itimerspec *value)` | The time that is left. |
| 139 | `sys_signalfd4` | `int sys_signalfd4(int fd, const sigset_t *mask, size_t sigsetsize, int flags)` | Pending signals behind a descriptor. |
| 140 | `sys_waitid` | `int sys_waitid(idtype_t type, id_t id, siginfo_t *info, int options)` | Wait for a child. |
| 141 | `sys_rt_sigsuspend` | `int sys_rt_sigsuspend(const sigset_t *mask, size_t sigsetsize)` | Replace the signal mask and wait for a signal. |
| 142 | `sys_rt_sigtimedwait` | `int sys_rt_sigtimedwait(const sigset_t *set, siginfo_t *info, const struct timespec *timeout, size_t sigsetsize)` | Take a pending signal, or wait for one. |
| 143 | `sys_setitimer` | `int sys_setitimer(int which, const struct itimerval *value, struct itimerval *old)` | Send a signal later: `SIGALRM` with `ITIMER_REAL`, and after CPU time of the process `SIGVTALRM` (`ITIMER_VIRTUAL`, only in the program) or `SIGPROF` (`ITIMER_PROF`, also in the kernel). Those two are looked at on the tick, so they are up to 10 ms of CPU time late. |
| 144 | `sys_getitimer` | `int sys_getitimer(int which, struct itimerval *value)` | The time that is left. |
| 145 | `sys_clock_nanosleep` | `int sys_clock_nanosleep(clockid_t clock, int flags, const struct timespec *req, struct timespec *rem)` | Sleep for a time, or until one. |
| 146 | `sys_timer_create` | `int sys_timer_create(clockid_t clock, struct sigevent *event, int *id)` | Create a timer that sends a signal, to the process or with `SIGEV_THREAD_ID` to one thread. The libc makes `SIGEV_THREAD` from that. |
| 147 | `sys_timer_settime` | `int sys_timer_settime(int id, int flags, const struct itimerspec *value, struct itimerspec *old)` | Start or stop it. |
| 148 | `sys_timer_gettime` | `int sys_timer_gettime(int id, struct itimerspec *value)` | The time that is left. |
| 149 | `sys_timer_getoverrun` | `int sys_timer_getoverrun(int id)` | Expiries that were missed before the last signal was taken. |
| 150 | `sys_timer_delete` | `int sys_timer_delete(int id)` | Delete it. |
| 151 | `sys_getrusage` | `int sys_getrusage(int who, struct rusage *usage)` | The CPU time that was used. |
| 152 | `sys_set_robust_list` | `int sys_set_robust_list(struct robust_list_head *head, size_t size)` | The locks to give up when the thread ends. |
| 153 | `sys_get_robust_list` | `int sys_get_robust_list(int tid, struct robust_list_head **head, size_t *size)` | Read it, only for the calling thread. |

POSIX shared memory, semaphores and message queues are not implemented.

## `sys_futex` Operations

| `op` | Description |
|---|---|
| `FUTEX_WAIT` | Sleep if `*uaddr == val`, until a wakeup or for the time `timeout` |
| `FUTEX_WAIT_BITSET` | The same until the time `timeout` of `CLOCK_MONOTONIC`, or of `CLOCK_REALTIME` with `FUTEX_CLOCK_REALTIME`. Only wakeups with a bit that is also in `val3` count |
| `FUTEX_WAKE` | Wake up to `val` threads that wait for `uaddr`, and return how many |
| `FUTEX_WAKE_BITSET` | The same for those that have a bit in common with `val3` |
| `FUTEX_REQUEUE` | Wake up to `val` threads, and let as many others as the fourth argument says wait for `uaddr2`. Returns the sum |
| `FUTEX_CMP_REQUEUE` | The same, but only if `*uaddr == val3` |

`FUTEX_PRIVATE_FLAG` is accepted, and makes no difference. The operations with priority inheritance, and `FUTEX_WAKE_OP`, are `ENOSYS`.

| Error | Meaning |
|---|---|
| `EAGAIN` | The word has another value |
| `ETIMEDOUT` | The time is over |
| `EINTR` | A handler for a signal ran. Without a time limit and with `SA_RESTART`, the wait starts again instead |

## Locks of Threads That End

`sys_set_robust_list(head, size)` tells the kernel where a thread keeps a list of the locks that it has, as a `struct robust_list_head`. When the thread ends or its process runs another program, the kernel looks at the word of each lock. If that has the id of the thread, it becomes `FUTEX_OWNER_DIED`, and one thread that waits for the lock is woken. The kernel looks at 2048 locks at most, and ignores what is not a valid address.

## `sys_rt_sigaction` Structure

```c
struct sigaction {
    void     (*sa_handler)(int);   // SIG_DFL, SIG_IGN, or function pointer
    sigset_t   sa_mask;            // signals blocked during handler execution
    uint32_t   sa_flags;           // SA_RESTART, SA_SIGINFO, SA_NODEFER, etc.
    void     (*sa_restorer)(void); // must be set to __restore (libc internal)
};
```

`SA_SIGINFO`: use `sa_sigaction(int, siginfo_t *, ucontext_t *)` instead of `sa_handler`.
`SA_RESTART`: automatically restart interrupted syscalls on signal return.

## `sys_rt_sigprocmask` Operations

| `how` | Effect |
|---|---|
| `SIG_BLOCK` | Add `set` to current signal mask |
| `SIG_UNBLOCK` | Remove `set` from current signal mask |
| `SIG_SETMASK` | Replace current signal mask with `set` |

Signals `SIGKILL` and `SIGSTOP` cannot be blocked.

## `sys_pipe` Implementation

1. Allocate a `struct pipe` (with 64 KB ring buffer).
2. Allocate two `struct file` objects (read end and write end), backed by the pipe.
3. Install both into the process fd table. Return both fd numbers via `copy_to_user(fds, ...)`.

## `sys_futex` Implementation

`src/kernel/proc/futex.c` has a table of the tasks that wait, by the word that they wait for. That is the address space and the address, or for shared memory the file and the place in it, so different processes find each other.

`FUTEX_WAIT` enters the task in the table and only then looks at the word. Who changes the word does that before the wakeup, so either the task sees the change, or the wakeup finds the task. After that it waits as in [ipc/waiting.md](../ipc/waiting.md).

## Related Documents

- [overview.md](overview.md)
- [ipc/pipes.md](../ipc/pipes.md)
- [ipc/waiting.md](../ipc/waiting.md)
- [ipc/shared-memory.md](../ipc/shared-memory.md)
- [ipc/synchronization-primitives.md](../ipc/synchronization-primitives.md)
- [ipc/signals.md](../ipc/signals.md)
