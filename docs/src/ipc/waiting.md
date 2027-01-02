# Waiting for Events

How a program waits for descriptors, and how the kernel wakes it.

## Interfaces

| Call | For |
|---|---|
| `poll`, `ppoll` | A list of descriptors. |
| `select`, `pselect` | The same as bit sets, for descriptors below 1024. |
| `epoll_create1`, `epoll_ctl`, `epoll_wait`, `epoll_pwait` | Many descriptors, or the same ones again and again. |

`ppoll`, `pselect` and `epoll_pwait` install a signal mask for the time of the wait. A signal that only the new mask lets in ends the call with `EINTR`, and its handler runs before the old mask is back. So a program can block a signal, check a flag, and wait, without missing a signal in between.

A call never returns before its time is up, and a few microseconds after it if the processor is free.

## Timers and Signals as Events

- `timerfd_create` gives a descriptor that is readable once its timer has expired. A read returns how often it did.
- `signalfd` gives a descriptor that is readable while one of its signals is pending. A read takes the signals. Block them first with `sigprocmask`, or they are delivered the usual way. A descriptor that is shared with a child shows each process its own signals.
- `sigwait`, `sigwaitinfo` and `sigtimedwait` take a pending signal without a descriptor.

Timers (`src/kernel/include/timer.h`) interrupt the processor at the time they are for. With the old 8254 timer, and while the kernel cannot be interrupted, they wait for the [tick](../kernel/interrupt-handling.md#the-tick) of 10 ms. A timer with an interval interrupts at most every 50 µs, and counts how often it should have expired.

## Wait Queues

An object that can be waited for has a `struct wait_queue` (`src/kernel/include/waitqueue.h`), and calls `wait_queue_wake()` whenever its state may have changed. An entry on the queue has a function that says what to do then:

- For a waiting task, the function wakes the task.
- For an epoll item, it puts the item on the ready list of its instance, and wakes the queue of the instance.

A wakeup is a hint. The waiter looks at the object again, and goes back to sleep if there is nothing to do.

```c
waiter_init(&w);
waiter_add(&w, &entry, &object->queue);
for (;;) {
    waiter_reset(&w);
    if (look_at(object) || signal_interrupted())
        break;
    waiter_sleep(&w, deadline);
}
wait_queue_remove(&entry.entry);
```

A wakeup between `waiter_reset()` and `waiter_sleep()` is not lost: `waiter_sleep()` marks the task as blocked first, and then checks if it was woken. `file_wait_io()` is this loop for the read and write operations of a file.

## Making a File Pollable

`file_ops.poll` calls `poll_wait(table, queue)` with the queue that is woken when the answer may change, and then returns everything the file is ready for, as `POLL*` bits. The caller picks out what the program asked for.

```c
static u32 example_poll(struct file *f, struct poll_table *table)
{
    struct example *e = f->private;

    poll_wait(table, &e->changed);
    return example_has_data(e) ? POLL_READABLE : 0;
}
```

- Call `poll_wait()` before looking at the state. The other way round, a change in between is lost.
- A file names one queue at most, and the queue has to exist for as long as the file is open.
- A file without the operation is always readable and writable, and cannot be added to an epoll instance (`EPERM`).

## epoll

An item belongs to an open file and a descriptor number. It stays on the wait queue of the file, so `epoll_wait` only looks at files that something happened to.

| Mode | An item is reported |
|---|---|
| Level-triggered (default) | By every `epoll_wait`, for as long as the file is ready |
| `EPOLLET` | Once for each wakeup of the file |
| `EPOLLONESHOT` | Once, until `EPOLL_CTL_MOD` arms it again |

- The item goes away when the last descriptor of the open file is closed. A copy made with `dup` or `fork` keeps it.
- With more ready items than fit in one call, the next call continues with the others. One call returns at most 256 events.
- An instance is itself pollable, and other instances can watch it, up to 5 levels deep. A circle fails with `ELOOP`.
- `EPOLLWAKEUP` and `EPOLLEXCLUSIVE` are accepted and have no effect.

## Related Documents

- [pipes.md](pipes.md)
- [signals.md](signals.md)
- [../syscalls/ipc-syscalls.md](../syscalls/ipc-syscalls.md)
