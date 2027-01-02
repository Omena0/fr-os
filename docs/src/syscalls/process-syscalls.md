# Process Syscalls

## Syscall Table: Process Management (Numbers 0–17)

| Number | Name | Signature | Description |
|---|---|---|---|
| 0 | `sys_fork` | `pid_t sys_fork(void)` | Clone calling process. Child returns 0; parent returns child PID. |
| 1 | `sys_execve` | `int sys_execve(const char *path, char *const argv[], char *const envp[])` | Replace current process image with new program. |
| 2 | `sys_exit` | `void sys_exit(int status)` | Terminate the calling thread. |
| 3 | `sys_exit_group` | `void sys_exit_group(int status)` | Terminate all threads in the calling process. |
| 4 | `sys_wait4` | `pid_t sys_wait4(pid_t pid, int *wstatus, int options, struct rusage *ru)` | Wait for a child process to exit. |
| 140 | `sys_waitid` | `int sys_waitid(int idtype, id_t id, siginfo_t *infop, int options)` | Wait for a child to exit, stop or continue, as chosen by `WEXITED`, `WSTOPPED` and `WCONTINUED`. `WNOWAIT` leaves the event for a later wait. |
| 5 | `sys_getpid` | `pid_t sys_getpid(void)` | Return the calling process's PID. |
| 6 | `sys_getppid` | `pid_t sys_getppid(void)` | Return the parent process's PID. |
| 7 | `sys_gettid` | `tid_t sys_gettid(void)` | Return the calling thread's TID. |
| 8 | `sys_clone` | `int sys_clone(uint64_t flags, void *stack, void *parent_tid, void *child_tid, void *tls)` | Create a new thread or process with fine-grained flag control. |
| 9 | `sys_kill` | `int sys_kill(pid_t pid, int sig)` | Send signal `sig` to process `pid`. |
| 10 | `sys_getpgid` | `pid_t sys_getpgid(pid_t pid)` | Return process group ID. |
| 11 | `sys_setpgid` | `int sys_setpgid(pid_t pid, pid_t pgid)` | Set process group ID. |
| 12 | `sys_setsid` | `pid_t sys_setsid(void)` | Create new session (detach from terminal). |
| 13 | `sys_nanosleep` | `int sys_nanosleep(const struct timespec *req, struct timespec *rem)` | Sleep for at least `req` nanoseconds. |
| 14 | `sys_clock_gettime` | `int sys_clock_gettime(clockid_t clk, struct timespec *tp)` | Read a clock. [Time](../kernel/timekeeping.md) has the list. |
| 210 | `sys_clock_settime` | `int sys_clock_settime(clockid_t clk, const struct timespec *tp)` | Set `CLOCK_REALTIME`. |
| 211 | `sys_clock_adjtime` | `int sys_clock_adjtime(clockid_t clk, struct timex *tx)` | Change its speed. |
| 15 | `sys_getuid` | `uid_t sys_getuid(void)` | Return the calling process's real UID. |
| 16 | `sys_getgid` | `gid_t sys_getgid(void)` | Return the calling process's real GID. |
| 17 | `sys_arch_prctl` | `int sys_arch_prctl(int code, uint64_t addr)` | Per-thread register control (FS/GS base). |

The full syscall number assignment is in `src/include/uapi/syscall.h`. Numbers are grouped by domain: process (0–31), memory (32–63), files (64–127), IPC (128–159), sockets (160–199), scheduling (200–231), security (256–287).

## New Processes and Threads

`fork`, `clone`, `clone3` and `thread_create` are all `process_clone()` in `src/kernel/proc/fork.c`:

1. Copy the areas and page tables of the parent (`mm_fork()`), or share them with `CLONE_VM`. The pages are shared until one of the two writes to them.
2. Copy the table of descriptors, or share it. Both have the same open files.
3. Do the rest that can fail, such as storing the ids. Nobody has seen the child until then.
4. Copy or share the signal handlers, and start the child. It continues where the parent made the system call, with the same registers but 0 as the result.

`clone` has the flags in its first argument, with the signal that the parent gets at the end in the lowest byte. `clone3` takes a `struct clone_args` and its size (`uapi/sched.h`), so that it can grow: a program for a newer kernel works as long as it does not use what this one does not know.

| Flag | Effect |
|---|---|
| `CLONE_VM` | The same memory |
| `CLONE_FILES` | The same table of descriptors |
| `CLONE_FS` | The same working directory and umask |
| `CLONE_SIGHAND` | The same signal handlers. Needs `CLONE_VM` |
| `CLONE_THREAD` | A thread of the same process. Needs both |
| `CLONE_SETTLS` | Set the thread pointer (`FS`) |
| `CLONE_PARENT_SETTID`, `CLONE_CHILD_SETTID` | Store the id of the child |
| `CLONE_CHILD_CLEARTID` | Store 0 there when it ends, and wake a futex |
| `CLONE_VFORK` | The parent waits until the child ends or calls `execve`. A signal does not end that, unless it ends the process |
| `CLONE_PIDFD` | Open a pidfd for the child, see below |
| `CLONE_CLEAR_SIGHAND` | No signal has a handler in the child. Only with `clone3` |

`CLONE_SYSVSEM`, `CLONE_IO`, `CLONE_UNTRACED` and `CLONE_DETACHED` have no effect. Everything else fails with `EINVAL`, such as `CLONE_PARENT`, the namespaces, and `set_tid` and `cgroup` of `clone3`.

A child with another signal than `SIGCHLD`, or none, is only waited for with `__WALL` or `__WCLONE`. After `execve`, and with a new parent, it is a normal one.

## Descriptors for Processes

The id of a process can belong to another one later. A pidfd cannot, and it can be waited for together with other descriptors. `src/kernel/syscalls/pidfd.c`:

| Number | Name | Description |
|---|---|---|
| 154 | `sys_pidfd_open(pid, flags)` | One for a process. `PIDFD_NONBLOCK` is the only flag |
| 155 | `sys_pidfd_send_signal(pidfd, sig, info, flags)` | As `kill`, or with an `info` as `rt_sigqueueinfo`. `ESRCH` when somebody has waited for the process already |
| 156 | `sys_pidfd_getfd(pidfd, fd, flags)` | A descriptor for what `fd` is in that process. For those who may look into its memory |
| 157 | `sys_clone3(args, size)` | See above |

`poll` and `epoll` report a pidfd as readable when the process has ended, and `waitid` takes one with `P_PIDFD`.

## `sys_execve` Implementation

1. Path resolution and permission check (execute bit, not a directory).
2. Parse ELF64 header and program headers.
3. Check ELF magic (`0x7F 'E' 'L' 'F'`), machine (`EM_X86_64`), type (`ET_EXEC` or `ET_DYN`).
4. Discard current address space (unmap all VMAs, free page tables).
5. Apply ASLR bases for the new address space.
6. Map ELF segments (LOAD segments) into the new address space.
7. Map VDSO and stack.
8. Build argument/environment/auxiliary vector on the new stack.
9. Set `RIP` = ELF entry point, `RSP` = new stack top. Jump (SYSRET).

## Resource Limits

`getrlimit`, `setrlimit` and `prlimit` (270) are in `src/kernel/proc/limits.c`. Limits are of the process, and a child gets a copy. Each has a soft value, which counts, and a hard one, up to which the process can raise it. Only root can raise the hard one. `prlimit` can also change those of another process of the same user.

| Limit | What happens above it | At first |
|---|---|---|
| `RLIMIT_AS`, `RLIMIT_DATA` | `mmap`, `brk`, `mremap` and `mprotect` return `ENOMEM`. Data is private memory that can be written, without the stack | none |
| `RLIMIT_STACK` | `SIGSEGV`. A new program gets a stack of this size, between 256 KiB and 1 GiB | 8 MiB |
| `RLIMIT_MEMLOCK` | `mlock` returns `EAGAIN`, but not for root | 8 MiB |
| `RLIMIT_FSIZE` | `SIGXFSZ`, and `EFBIG` if the program handles or ignores that. A write that starts below the limit writes what fits | none |
| `RLIMIT_NOFILE` | `EMFILE` | 256 |
| `RLIMIT_NPROC` | `fork` and new threads return `EAGAIN`, but not for root. All threads of the user count | 256 |
| `RLIMIT_CPU` | `SIGXCPU` in each second above the soft value, `SIGKILL` at the hard one | none |
| `RLIMIT_SIGPENDING` | `sigqueue` returns `EAGAIN`. Real-time signals for all processes of the user count | none |

`RLIMIT_RSS` has no effect, as on Linux, and neither have `RLIMIT_CORE` and `RLIMIT_LOCKS`, as there are no core dumps and no such locks. `RLIMIT_NICE`, `RLIMIT_RTPRIO`, `RLIMIT_RTTIME` and `RLIMIT_MSGQUEUE` are stored, for system calls that do not exist yet.

## Related Documents

- [overview.md](overview.md)
- [dispatch-path.md](dispatch-path.md)
- [memory-syscalls.md](memory-syscalls.md)
- [ipc/signals.md](../ipc/signals.md)
- [scheduling/multicore-overview.md](../scheduling/multicore-overview.md)

## CPU time

`getrusage` (151), `wait4` with a `struct rusage`, and `clock_gettime` with
`CLOCK_PROCESS_CPUTIME_ID` or `CLOCK_THREAD_CPUTIME_ID` tell how long a process has had the
processor. `times` and `clock` of the libc are made from them.

- The time is measured with the TSC on every way into the kernel and back (`usage.h`), so what
  was in the program and what in the kernel are exact. It costs about 10 ns for a system call.
- A thread hands its time to its process on each tick and when it loses the CPU. What ended
  threads used therefore still counts.
- A child counts for `RUSAGE_CHILDREN` when it was waited for, together with its own children.
- Page faults and switches are counted too. The other fields of `struct rusage` are 0.
