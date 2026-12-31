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

When a handler is invoked, the kernel pushes a `sigframe` onto the user stack:

```c
struct sigframe {
    struct sigaction  sa;           // signal action for re-entrance protection
    siginfo_t         info;         // signal information (si_signo, si_code, ...)
    ucontext_t        uc;           // saved user registers (all GPRs + RIP + RFLAGS)
    // guard word (random canary) follows
};
```

The thread begins executing the handler with `RSP` pointing to the `sigframe`. When the handler calls `sigreturn()`, the kernel restores the saved `ucontext_t` and returns to the original execution point.

## Pending Signal Bitmap

```c
struct task {
    uint64_t sig_pending;       // bitmap of pending signals (signals 1–64)
    uint64_t sig_mask;          // currently blocked signals
    struct sigaction sig_actions[64]; // per-signal disposition
};
```

A signal is pending if its bit is set in `sig_pending` and not set in `sig_mask`.

## Sending Signals

```c
int sys_kill(pid_t pid, int sig);         // send to process
int sys_tkill(tid_t tid, int sig);        // send to specific thread
int sys_rt_sigqueueinfo(pid_t pid, int sig, siginfo_t *info);  // with info
```

Sending a signal sets the corresponding bit in the target process/thread's `sig_pending`.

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
  `rt_sigpending` store per-task state. SIGKILL and SIGSTOP cannot be caught,
  ignored or blocked. execve resets caught signals to default, and fork inherits
  dispositions and the mask but not the pending set.
- **Sending.** `kill` marks the signal pending on the named process, on a process
  group (`pid == 0`, `pid < -1`), or on every process except init and the caller
  (`pid == -1`). `sig == 0` checks existence and permission only. A sender may
  signal a process with the same uid, or any process when it is root.
- **Delivery points.** Pending signals are delivered on return from a syscall and
  on return from an interrupt to ring 3. Fault signals (SIGSEGV, SIGFPE, SIGILL,
  SIGTRAP) are raised by the exception layer and take the same path.
- **Default actions.** Terminate for most signals; that ends every thread of the
  process, whichever one takes the signal, and the process then reports the
  signal number through `wait4` (`WIFSIGNALED`, `WTERMSIG`). Ignored by default:
  SIGCHLD, SIGURG, SIGWINCH. The stop signals (SIGSTOP, SIGTSTP, SIGTTIN,
  SIGTTOU) default to stopping the task; SIGCONT resumes a stopped task and,
  for a running task, is a no-op discard.
- **Stop and continue.** A stop-default signal (SIGSTOP, or a caught-able stop
  with the default disposition) parks the task off the CPU in `TASK_STOPPED`;
  the task reports the stop through `wait4` with `WUNTRACED` (status
  `WIFSTOPPED`/`WSTOPSIG`) and stays stopped until a SIGCONT. SIGCONT wakes it,
  `wait4(... WCONTINUED)` reports the resume, and continue drops any pending
  stop signals. SIGKILL wakes a stopped task so it can be terminated.
- **Handlers.** A handler is entered with its return address set to the libc
  restorer, which issues `rt_sigreturn`. The handler's signal is blocked during
  the call unless `SA_NODEFER`; `sa_mask` is added to the mask; `SA_RESETHAND`
  restores the default disposition on entry.
- **SA_SIGINFO.** With `SA_SIGINFO` the handler receives three arguments —
  the signal number, a pointer to a `siginfo_t` (with `si_signo`, `si_code`
  (`SI_USER` for `kill`/`raise`/`tkill`), and `si_pid`/`si_uid` naming the
  sender), and a pointer to an opaque context. A fault records the
  faulting task as the sender, and the terminal's signal characters record 0.
- **Interruption of blocking calls.** Only a signal that runs a handler or ends
  the process interrupts a call. A stop happens inside the call, which goes on
  waiting after SIGCONT, and ignored signals have no effect. With `SA_RESTART`
  the kernel runs `wait4`, `waitid`, and reads and writes of the terminal, a pipe or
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
  settings or the foreground group. If it blocks or ignores the signal, the read
  fails with `EIO` and the change is allowed. Background output is not restricted.

Not implemented yet, so the sections above are not yet true for these:

- **Frame layout.** The frame holds the saved general registers, RIP, RFLAGS, RSP
  and the old mask, plus (for `SA_SIGINFO`) a staged `siginfo_t` and an opaque
  context. It has no `sigframe.sa`, `ucontext_t` fields or guard word.
- **Controlling terminals.** Every session uses the one console. No session owns
  it, and nothing is sent when a session leader exits.
- **Process-directed signals.** `kill` with a positive pid signals one thread of the
  process, and a group signal reaches every thread of every process in the group.
  There is no pending set shared by a process. Dispositions belong to a thread
  too: `sigaction` in one thread does not affect the others that already exist.
