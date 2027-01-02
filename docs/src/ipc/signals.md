# Signals

## Overview

Signals are an asynchronous notification mechanism. They deliver a notification to a process or thread, interrupting whatever it is currently doing and invoking a handler function.

## Signal Model

- 64 signals are defined (1–64). Signals 1–31 are standard POSIX signals. Signals 32–64 are real-time signals.
- Each process has a signal disposition table: for each signal, the action is one of: default, ignore, or a userspace handler function pointer.
- Each thread has a signal mask: a set of signals that are blocked (pending delivery until unblocked).

## Signal Delivery

Signals are delivered at defined safe points:

1. On return from a syscall (checked in the syscall exit path).
2. On return from an interrupt handler (checked in the interrupt exit path).
3. Never in the middle of a non-preemptible kernel section.

**Delivery procedure**:

1. Find the lowest-numbered pending, unblocked signal.
2. If the disposition is SIG_DFL: apply the default action (terminate, stop, or ignore).
3. If the disposition is SIG_IGN: discard the signal.
4. If the disposition is a handler: inject a signal frame onto the user stack and set the thread's `RIP` to the handler.

## Signal Frame

When a handler is invoked, the kernel puts a `struct sig_frame` (`proc/signal_frame.c`) on the user stack, or on the alternate one. From the lowest address up, it has:

| What | |
|---|---|
| The address of the restorer | The handler returns to it, and it calls `rt_sigreturn` |
| `ucontext_t` | All registers, the signal mask, the alternate stack, and the number, error code and address of the last exception |
| `siginfo_t` | What is known about the signal |
| The registers of the x87, SSE and AVX | As `XSAVE` stores them, with the marks of Linux; `uc_mcontext.fpregs` points to them |

The layouts of `ucontext_t` and `mcontext_t` are those of Linux (`uapi/ucontext.h`). The handler gets pointers to them as its second and third argument, and starts with these registers as a new program has them.

`rt_sigreturn` restores everything from there, so a handler can change where and with what the program goes on. It cannot choose the flags that are not for programs, such as the one for interrupts. The return is an `IRETQ` if `RCX` and `R11` have values of their own, which `SYSRETQ` would destroy: an interrupt can have stopped the program anywhere, and not only in a system call.

## Exceptions

An exception in a program is a signal to the thread that caused it (`proc/exception.c`). `si_code` says what was wrong and `si_addr` where:

| Signal | `si_code` | `si_addr` |
|---|---|---|
| `SIGSEGV` | `SEGV_MAPERR`, `SEGV_ACCERR` | The address of the access |
| `SIGSEGV` | `SI_KERNEL`: an instruction that is not for programs, or an address that cannot be one | None |
| `SIGBUS` | `BUS_ADRERR` after the end of a file, `BUS_OBJERR` for an error of the disk | The address of the access |
| `SIGFPE` | `FPE_INTDIV`, `FPE_FLTDIV`, `FPE_FLTINV`, ... | The instruction |
| `SIGILL` | `ILL_ILLOPN` | The instruction |
| `SIGTRAP` | `SI_KERNEL` for `INT3`, `TRAP_TRACE` for a single step | The instruction after the step |

Such a signal is delivered also if it is blocked or ignored, and ends the program then, as it cannot go on.

## Shared and Private State

A process can have several threads, and each part of the signal state belongs to one of them or to all:

| State | Where | Belongs to |
|---|---|---|
| Dispositions | `struct sighand` | Every task created with `CLONE_SIGHAND`, so all threads of a process |
| Signals sent to the process | `struct sig_process`, a `struct sig_queue` | All threads of the process |
| Signals sent to one thread | `struct task`, a `struct sig_queue` | The thread |
| Mask and alternate stack | `struct task` | The thread |
| Being stopped, and how the process ended | `struct sig_process` | All threads of the process |

A `struct sig_queue` (`src/kernel/include/sigqueue.h`) holds a bitmap of pending signals and a `siginfo_t` for each. A thread can take a signal that is pending in its own queue or in that of the process, and that its mask does not block.

## Sending Signals

```c
int sys_kill(pid_t pid, int sig);         // send to process
int sys_tkill(tid_t tid, int sig);        // send to specific thread
int sys_rt_sigqueueinfo(pid_t pid, int sig, siginfo_t *info);  // with info
```

`kill` and `rt_sigqueueinfo` make the signal pending for the process, and one thread that does not block it takes it. `tkill` makes it pending for one thread.

## Real-Time Signals

Signals 32–64 are real-time signals:

- **Queued**: Multiple instances can be pending simultaneously (unlike standard signals which are deduplicated).
- **Ordered delivery**: Delivered in lowest-signal-number order.
- **Carry data**: `siginfo_t.si_value` carries an integer or pointer payload.
- Used for timer notifications (`SIGRTMIN+N`), custom application events, and POSIX AIO completion.

## Signal Safety

Signal handlers have restricted access to functions. Only **async-signal-safe** functions (as defined by POSIX) may be called from a signal handler. Key safe functions: `write`, `_exit`, `signal`, `kill`, `sem_post`. Notably unsafe: `malloc`, `printf`, any function using global state.

## Related Documents

- [ipc/overview.md](overview.md)
- [kernel/interrupt-handling.md](../kernel/interrupt-handling.md)
- [syscalls/process-syscalls.md](../syscalls/process-syscalls.md)

## Implementation Status

What exists today, measured against the sections above:

- **Dispositions and masks.** `rt_sigaction`, `rt_sigprocmask` and
  `rt_sigpending`. Dispositions are shared by the
  threads of a process; the mask is per thread. SIGKILL and SIGSTOP cannot be caught,
  ignored or blocked. execve resets caught signals to default, and fork inherits
  dispositions and the mask but not the pending set. Setting a signal to be
  ignored drops one that is pending.
- **Sending.** `kill` sends to the named process, to every process in a process
  group (`pid == 0`, `pid < -1`), or to every process except init and the caller
  (`pid == -1`). `sig == 0` checks existence and permission only. A sender may
  signal a process with the same uid, or any process when it is root. Each process
  gets the signal once. The main thread is preferred; if it blocks the signal,
  another thread takes it, and if all do, the first to unblock it. A real-time
  queue holds 32 signals, and `sigqueue` fails with `EAGAIN` when it is full.
- **Delivery points.** Pending signals are delivered on return from a syscall and
  on return from an interrupt to ring 3. Fault signals (SIGSEGV, SIGFPE, SIGILL,
  SIGTRAP) are raised by the exception layer and take the same path.
- **Default actions.** Terminate for most signals; that ends every thread of the
  process, whichever one takes the signal, and the process then reports the
  signal number through `wait4` (`WIFSIGNALED`, `WTERMSIG`). Ignored by default:
  SIGCHLD, SIGURG, SIGWINCH. The stop signals (SIGSTOP, SIGTSTP, SIGTTIN,
  SIGTTOU) default to stopping the task; SIGCONT resumes a stopped task and,
  for a running task, is a no-op discard.
- **Stop and continue.** A signal that stops, stops every thread, also one that is
  blocked in a system call. When the last has stopped, the parent can see it with
  `WUNTRACED`. SIGCONT lets all of them go on, whether it is blocked, caught or
  neither, and `WCONTINUED` reports it. It drops pending stop signals, and a stop
  signal drops a pending SIGCONT. SIGKILL also works on a stopped process.
- **SIGCHLD.** The parent gets it when a process ends, stops or continues, with
  `si_code`, `si_pid` and `si_status` as in `waitid`. `SA_NOCLDSTOP` limits it to
  the end. If the parent ignores SIGCHLD or sets `SA_NOCLDWAIT`, its children leave
  no zombies. SIGCHLD does not interrupt a wait that has a child to report.
- **End of a process.** A process ends with its last thread, not with its main
  thread. `exit_group`, `execve` and a fatal signal end the other threads.
  They wake up, leave their system call and exit by themselves, so nothing a call
  has allocated is lost.
- **Handlers.** A handler is entered with its return address set to the libc
  restorer, which issues `rt_sigreturn`. The handler's signal is blocked during
  the call unless `SA_NODEFER`; `sa_mask` is added to the mask; `SA_RESETHAND`
  restores the default disposition on entry.
- **siginfo_t.** `si_code` is `SI_USER` for `kill`, `SI_TKILL` for `tkill` and `raise`, and
  `SI_QUEUE` for `sigqueue`. `si_pid` and `si_uid` name the sender, and are 0 for the terminal's
  signal characters and for exceptions.
- **Interruption of blocking calls.** Only a signal that runs a handler or ends
  the process interrupts a call. A stop happens inside the call, which goes on
  waiting after SIGCONT, and ignored signals have no effect. With `SA_RESTART`
  the kernel runs `wait4`, `waitid`, a futex wait, and reads and writes of the terminal, a pipe or
  an eventfd again after the handler; without it they return `EINTR`.
  `nanosleep` and the `poll` family always return `EINTR`, and `nanosleep` writes the
  remaining interval. libc's `signal()` sets `SA_RESTART`.
- **Alternate signal stack.** `sigaltstack` sets the per-task alternate stack,
  and `SA_ONSTACK` handlers run on it with `SS_ONSTACK` reported while on it.
  `sigaltstack` rejects changes while the task is executing a handler there and
  reports `SS_DISABLE` once disabled.
- **TTY job control.** The terminal's `ISIG` mode raises `SIGINT`, `SIGQUIT`
  and `SIGTSTP` for the ^C/^\/^Z characters, in the foreground process group that
  `tcsetpgrp` sets. The group must have a member (`ESRCH`). A program outside that
  group gets `SIGTTIN` when it reads the terminal, and `SIGTTOU` when it changes the
  settings or the foreground group, or writes while `TOSTOP` is set. If it blocks or
  ignores the signal, the read fails with `EIO` and anything else is allowed.
- **Controlling terminals.** A terminal knows the one session that it controls, and
  a process finds its terminal through its session id. The console belongs to the
  first session. A session leader without a terminal gets one with `TIOCSCTTY`, or by
  opening one without `O_NOCTTY`. When the leader ends, or gives the terminal up with
  `TIOCNOTTY`, the foreground group gets `SIGHUP` and `SIGCONT` and the terminal is
  free again. Unlike on Linux, `TIOCNOTTY` fails for other processes: they leave
  with `setsid`.
- **Orphaned process groups.** A group is orphaned when no member has a parent in
  another group of the same session, so that no shell could continue it. `SIGTSTP`,
  `SIGTTIN` and `SIGTTOU` do not stop its processes, and background access to the
  terminal fails with `EIO`. A stopped group that becomes orphaned gets `SIGHUP` and
  `SIGCONT`.
- **The first process.** Only a fault ends it. Any other signal has an effect only if
  it has a handler, and that includes `SIGKILL` and `SIGSTOP`.

Not implemented yet, so the sections above are not yet true for these:

- **Frame layout.** The frame holds the saved general registers, RIP, RFLAGS, RSP
  and the old mask, plus (for `SA_SIGINFO`) a staged `siginfo_t` and an opaque
  context. It has no `sigframe.sa`, `ucontext_t` fields or guard word.
