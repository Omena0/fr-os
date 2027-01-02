# procfs

`/proc` has what the kernel knows about itself and about the processes, as text files. The formats are those of Linux, so that programs can read them. The code is in `src/kernel/fs/proc/`.

It is mounted at boot. `mount -t proc proc DIRECTORY` shows it at another place too; there is only one.

## The System

| File | Contents |
|---|---|
| `cmdline` | The command line of the kernel |
| `cpuinfo` | Each processor: its name, speed and what it can do (`flags`) |
| `filesystems` | The kinds of filesystem. `nodev` means that no disk is needed |
| `loadavg` | How many threads want to run, on average over 1, 5 and 15 minutes; how many do now, of how many there are; and the last process ID |
| `meminfo` | How the memory is used |
| `modules` | The [modules](../kernel/module-system.md) in the kernel: size, users, state and address |
| `mounts` | A link to `self/mounts` |
| `self`, `thread-self` | Links to the directory of the process, or the thread, that reads them |
| `interrupts` | How often each interrupt came, and for which drivers |
| `kallsyms` | The address and name of each function of the kernel and its modules |
| `stat` | CPU time of each processor in hundredths of a second, task switches (`ctxt`) and the time of the boot (`btime`) |
| `uptime` | Seconds since the boot, and of that without anything to do |
| `version` | The version of the kernel |

## A Process

`/proc/<pid>/` is there until somebody has waited for the process. `/proc/<pid>/task/<tid>/` has the same for each thread.

| Name | Contents |
|---|---|
| `cmdline`, `environ` | What `execve` was given, each string with a NUL at its end. The program can change it |
| `comm` | The name of the thread (`PR_SET_NAME`). Threads of the same process can write to it |
| `cwd`, `exe`, `root` | Links to the working directory, the program, and `/` |
| `fd/` | A link for each open file. Opening it opens the same file, also if it was removed |
| `limits` | What `setrlimit` set ([limits](../syscalls/process-syscalls.md#resource-limits)) |
| `maps` | The memory: addresses, what is allowed, and the file that is mapped |
| `mounts` | What is mounted, as in `fstab`. Blanks in a name are octal numbers, such as `\040` |
| `stack` | In which functions of the kernel it waits, the innermost first |
| `stat`, `statm` | Numbers in one line, see `proc(5)` of Linux |
| `status` | The same and more for people to read |

What the kernel does not count is 0.

A process without memory of its own, such as a zombie or a thread of the kernel, has an empty `cmdline` and `maps`, and no `exe`.

## Reading

The contents are made when a program reads the start of a file, and stay the same while it reads the rest. `lseek` to 0 makes them again. The size of a file is 0, as on Linux. Nothing can be written yet.

## Adding a File

A part of the kernel adds a file with one call, and writes the whole text in the callback:

```c
static void show_interrupts(struct textbuf *out)
{
    text_printf(out, "...\n");
}

procfs_add("interrupts", show_interrupts);
```

A file for each process is a line in `task_entries` in `task.c`.

## How It Works

No inode is kept. The filesystem has the flag `VFS_SHARED`, so that the VFS looks up each name again, and a process that has ended is not found. An inode only says which entry it is, and of which task. Process numbers are not used twice, so an open file never shows another process: reading it is `ESRCH` when its own is gone.

A link such as `fd/3` has `inode_ops.follow`, which returns the place itself. So it works for a file without a path too.

`task_get_mm()` and `fd_get_of()` take the memory and the files of another process with a reference. A process that ends meanwhile gives them up, and they go with the last user.

## Related Documents

- [vfs-layer.md](vfs-layer.md)
- [mount-system.md](mount-system.md)
- [debugging/debug-filesystem.md](../debugging/debug-filesystem.md)
