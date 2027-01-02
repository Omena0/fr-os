# Synchronization Primitives

All of these are in the C library (`src/libc/src/thread/`). They are a few words of memory, and the kernel only knows them while somebody sleeps, through the [`futex`](../syscalls/ipc-syscalls.md#sys_futex-operations) system call. Without a conflict, none of them needs a system call. In shared memory they also work between processes.

Everything that waits has a variant with a time limit, for the real-time or the monotonic clock.

## Mutexes

The word of a `pthread_mutex_t` is 0, or the id of the thread that has it. `FUTEX_WAITERS` is set in it when somebody may sleep, so that only then `pthread_mutex_unlock` makes a system call.

| Type | Locked again by the same thread | Unlocked by another thread |
|---|---|---|
| `PTHREAD_MUTEX_NORMAL` | waits forever | not checked |
| `PTHREAD_MUTEX_ERRORCHECK` | `EDEADLK` | `EPERM` |
| `PTHREAD_MUTEX_RECURSIVE` | counts | `EPERM` |

A **robust** mutex is on a list while a thread has it, and the kernel knows the list (`set_robust_list`). If the thread or its whole process ends, the next one that locks it gets `EOWNERDEAD`. It repairs what the mutex protects and calls `pthread_mutex_consistent`; otherwise the mutex is `ENOTRECOVERABLE` from then on.

## Condition Variables

A number goes up with each signal. A thread that waits reads it while it has the mutex, unlocks the mutex, and sleeps only if the number is still the same. So no signal is lost in between. Threads can wake without a signal, as POSIX allows: check the condition in a loop.

## Read-Write Locks

Many threads can have one for reading, or one thread for writing. Readers do not wait for a writer that waits, since they may have the lock already. So a steady flow of readers can keep a writer waiting.

## Semaphores

A `sem_t` has its value and the number of threads that wait in one word of 64 bits. `sem_post` changes it in one step and then knows whether to wake somebody, so the semaphore may be destroyed as soon as somebody else got past `sem_wait`. `sem_post` can be used in a signal handler.

Semaphores with a name (`sem_open`) do not exist yet.

## Barriers and Spinlocks

`pthread_barrier_wait` returns when as many threads as the barrier was made for have called it, and returns `PTHREAD_BARRIER_SERIAL_THREAD` in one of them.

A `pthread_spinlock_t` does not sleep in the kernel. Use it only for a few instructions.

## Related Documents

- [shared-memory.md](shared-memory.md)
- [ipc/overview.md](overview.md)
- [userspace/libc-threading.md](../userspace/libc-threading.md)
- [syscalls/ipc-syscalls.md](../syscalls/ipc-syscalls.md)
