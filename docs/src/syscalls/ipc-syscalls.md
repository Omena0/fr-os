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
| 137 | `sys_timerfd_settime` | `int sys_timerfd_settime(int fd, int flags, const struct itimerspec *value, struct itimerspec *old)` | Start or stop it. |
| 138 | `sys_timerfd_gettime` | `int sys_timerfd_gettime(int fd, struct itimerspec *value)` | The time that is left. |
| 139 | `sys_signalfd4` | `int sys_signalfd4(int fd, const sigset_t *mask, size_t sigsetsize, int flags)` | Pending signals behind a descriptor. |
| 140 | `sys_waitid` | `int sys_waitid(idtype_t type, id_t id, siginfo_t *info, int options)` | Wait for a child. |
| 141 | `sys_rt_sigsuspend` | `int sys_rt_sigsuspend(const sigset_t *mask, size_t sigsetsize)` | Replace the signal mask and wait for a signal. |
| 142 | `sys_rt_sigtimedwait` | `int sys_rt_sigtimedwait(const sigset_t *set, siginfo_t *info, const struct timespec *timeout, size_t sigsetsize)` | Take a pending signal, or wait for one. |
| 143 | `sys_setitimer` | `int sys_setitimer(int which, const struct itimerval *value, struct itimerval *old)` | Send `SIGALRM` later. Only `ITIMER_REAL`. |
| 144 | `sys_getitimer` | `int sys_getitimer(int which, struct itimerval *value)` | The time that is left. |
| 145 | `sys_clock_nanosleep` | `int sys_clock_nanosleep(clockid_t clock, int flags, const struct timespec *req, struct timespec *rem)` | Sleep for a time, or until one. |
| 146 | `sys_timer_create` | `int sys_timer_create(clockid_t clock, struct sigevent *event, int *id)` | Create a timer that sends a signal. `SIGEV_THREAD` is not supported. |
| 147 | `sys_timer_settime` | `int sys_timer_settime(int id, int flags, const struct itimerspec *value, struct itimerspec *old)` | Start or stop it. |
| 148 | `sys_timer_gettime` | `int sys_timer_gettime(int id, struct itimerspec *value)` | The time that is left. |
| 149 | `sys_timer_getoverrun` | `int sys_timer_getoverrun(int id)` | Expiries that were missed before the last signal was taken. |
| 150 | `sys_timer_delete` | `int sys_timer_delete(int id)` | Delete it. |

POSIX shared memory, semaphores and message queues are not implemented.

## `sys_futex` Operations

| `op` | Description |
|---|---|
| `FUTEX_WAIT` | If `*uaddr == val`: sleep until FUTEX_WAKE or timeout |
| `FUTEX_WAKE` | Wake up to `val` threads waiting on `uaddr` |
| `FUTEX_WAIT_PRIVATE` | Like `FUTEX_WAIT` but for process-private futex (faster hash key) |
| `FUTEX_WAKE_PRIVATE` | Like `FUTEX_WAKE` but process-private |
| `FUTEX_REQUEUE` | Wake `val` threads; requeue remaining from `uaddr` to `uaddr2` (for `pthread_cond_broadcast`) |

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

`FUTEX_WAIT`:
1. Read `*uaddr` (via `copy_from_user` with SMAP).
2. If `*uaddr != val`: return `EAGAIN` (value changed before we slept).
3. Compute futex key: `(page_phys, offset_in_page)`.
4. Add current thread to the futex wait queue at that key.
5. Schedule (block).
6. On wakeup: return 0.

## Related Documents

- [overview.md](overview.md)
- [ipc/pipes.md](../ipc/pipes.md)
- [ipc/waiting.md](../ipc/waiting.md)
- [ipc/shared-memory.md](../ipc/shared-memory.md)
- [ipc/synchronization-primitives.md](../ipc/synchronization-primitives.md)
- [ipc/signals.md](../ipc/signals.md)
