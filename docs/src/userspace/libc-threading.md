# POSIX Threads

## Overview

Threads are a part of Fr Libc (`src/libc/src/thread/`), and not a library of their own. They use two things of the kernel: `thread_create`, and [`futex`](../syscalls/ipc-syscalls.md#sys_futex-operations) for everything that waits. The functions are in `pthread.h`, `semaphore.h`, `sched.h`, and `threads.h` (C11).

| File | What |
|---|---|
| `create.c`, `attr.c`, `name.c` | The life of a thread, its attributes and its name |
| `cancel.c`, `cancel_point.S` | Cancellation |
| `mutex.c`, `cond.c`, `rwlock.c`, `barrier.c`, `semaphore.c` | What threads wait for, see [synchronization-primitives.md](../ipc/synchronization-primitives.md) |
| `once.c` | `pthread_once` and thread-specific keys |
| `fork.c` | `pthread_atfork` |
| `c11.c` | `threads.h` |

## The Memory of a Thread

`pthread_create` makes one mapping with all that a thread has:

```
| guard page | stack | thread-local variables | struct thread |
```

The guard cannot be used, so a stack that is too small ends the program and does not damage other memory. A `pthread_t` is the address of the `struct thread`. With `pthread_attr_setstack`, the stack is that of the program, and has no guard.

The first thread has the stack from the kernel, and a static `struct thread`.

## The End

A thread ends when its function returns, with `pthread_exit`, or when it is cancelled. It runs its cleanup handlers and the destructors of its keys, gives its free blocks back to the [heap](../memory/userspace-malloc.md), and releases the robust mutexes that it has. The process ends with `exit(0)` if this was the last thread.

`pthread_join` sleeps until the kernel has cleared the id of the thread in `struct thread`, which is the last thing that happens, and then unmaps the memory. A detached thread does that itself: the last instructions unmap the stack and exit without using it (`__unmap_and_exit`). Threads are not children, and `wait` does not know them.

## Thread-Local Storage (TLS)

The values that the `__thread` variables of each thread start with are in the `PT_TLS` segment of the program. The library finds it through the program headers (`AT_PHDR`), and gives each thread a copy that is followed by a pointer to itself:

```
| the variables | thread pointer |
                ^ FS base
```

The compiler knows how far below the thread pointer a variable is, so it can use it with one instruction, such as `mov %fs:-8, %eax`. For its address it reads the thread pointer from `%fs:0`.

The first thread sets its FS base with `arch_prctl(ARCH_SET_FS)` before anything else (`src/libc/src/tls.c`), and for other threads the kernel does it, as an argument of `thread_create` says. It keeps the FS base for each thread, and knows nothing else about thread-local storage.

## Cancellation

`pthread_cancel` sets a flag in the `struct thread` and sends signal 32. Programs cannot block or handle that signal, and for them `SIGRTMIN` is 34.

The system calls that can wait for long are cancellation points. They go through a few instructions in `cancel_point.S`, which look at the flag and then make the call. The handler of the signal looks where the thread was:

- Between the look at the flag and the end of the call: the handler continues it at the code that cancels the thread. If the call has done something already, the thread is past that range, and the result is not lost.
- Anywhere else: nothing happens until the next such call, or the thread ends at once if it asked for that (`PTHREAD_CANCEL_ASYNCHRONOUS`).

A thread that has a lock of the library, for example that of a `FILE`, is not cancelled until it has given it back.

## `fork`

The child has only the thread that called `fork`. The handlers of `pthread_atfork` run around it, and the heap is locked meanwhile, so the child can use `malloc`.

## Related Documents

- [libc.md](libc.md)
- [ipc/synchronization-primitives.md](../ipc/synchronization-primitives.md)
- [syscalls/ipc-syscalls.md](../syscalls/ipc-syscalls.md)
- [scheduling/multicore-overview.md](../scheduling/multicore-overview.md)
- [memory/userspace-malloc.md](../memory/userspace-malloc.md)
