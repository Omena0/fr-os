
# Changelog

## Unreleased

- `futex` has time limits, bit sets and requeueing, and the kernel gives up the locks on the robust list of a thread that ends.
- Threads are complete: detached ones, cancellation, robust, recursive and error-checking mutexes, time limits, read-write locks, spinlocks, barriers, semaphores, `pthread_once`, keys, names, `pthread_atfork`, and `threads.h` of C11. A stack that is too small ends the program instead of damaging other memory.
- A new `malloc`: blocks have no header, each thread has free blocks of its own, memory goes back to the kernel, and freeing a block twice is found. It is about three times as fast.
- `/proc/PID/comm` can be written, to give a thread of the same process a name.
- `wait` no longer reports threads, only processes.
- The limits of `setrlimit` count: for memory, the stack, the size of files, CPU time, processes, locked memory and queued signals. They belong to the process, and not to each thread. New are `prlimit`, `/proc/PID/limits`, and `ulimit` in the shell.
- Sleeps, time limits and timers end a few microseconds after their time, and not up to 10 ms.
- `setitimer` has timers for CPU time, `ITIMER_VIRTUAL` and `ITIMER_PROF`. `getrusage` and `/proc/PID/status` (`VmHWM`) tell the most memory that a process had.
- `timer_create` can call a function in a new thread (`SIGEV_THREAD`), or signal one thread (`SIGEV_THREAD_ID`).
- Fixed: `pthread_kill` in a signal handler could wait for ever, and a handler could run on the stack of a thread that was ending.
- The clock can be set, with `date -s`, `clock_settime` and `settimeofday`, and go faster or slower, with `adjtimex` and `adjtime`. Sleeps and timers until a time of day follow it.
- Fixed: in a program with threads, `read` and other calls that failed with `ECANCELED` ended the thread.
- `setfsuid` and `setfsgid`: a file server can be its client for files, and stay root for the rest.
- Descriptors for processes: `pidfd_open`, `pidfd_send_signal`, `pidfd_getfd`, and `waitid` with `P_PIDFD`. `clone3`, and `clone` in the libc.
- `clone` takes the signal for the end of the child, `CLONE_VFORK` and `CLONE_PIDFD`. As in Linux, a child without `SIGCHLD` needs `__WALL` to be waited for. `vfork` no longer copies the page tables.
- The libc has `syscall`.
- Reading or writing something that cannot be, such as an epoll instance, fails with `EINVAL` and not `EBADF`.
- Fixed: `chdir` in a thread changed the directory only for that thread.
- `mlock` gets the pages at once. `/proc/PID/status` has `VmData` and `VmLck`.

## 1A

The first full version: users and a real shell, drivers for current hardware, kernel modules, and a C library that is complete enough for bash, dash and Lua.

### Shell and programs

- A real shell, `/bin/sh`: pipes, redirection, variables, conditions, loops, functions, patterns and scripts, most of what POSIX asks for. What you type has colours, suggestions, completion with Tab, and a history that stays. Scripts can start with `#!`.
- About 60 new programs, among them `grep`, `sed`, `find`, `sort`, `diff`, `less`, `ps`, `df`, `mount`, `stat`, `xargs`, `stty` and `dmesg`. `ls`, `cp`, `rm`, `head`, `tail`, `cat` and `date` have most of the usual options.
- Options can be combined, have long names and can come after the files, as in `ls /tmp -lA`. Each program explains itself with `--help`. `mem` and `strlen` are gone.
- Programs from elsewhere: `tools/port.py build bash dash lua` downloads, compiles and installs them, and `tools/fr-cc` compiles others.
- `exit` ends the session and no longer turns the machine off; `poweroff` does. `rm` needs `-r` or `-d` for directories.

### Users and security

- Users, groups and passwords: `login`, `su`, `passwd`, `useradd`, `userdel` and `id`. Root is logged in without a question after the start; `/etc/autologin` or `AUTOLOGIN=` changes that.
- Files have owners and permissions that count, with the set-user-ID, set-group-ID and sticky bits. `/proc` and signals are limited in the same way.
- Added `/dev/random`, `/dev/urandom`, `getrandom` and `getentropy`.
- The code of the kernel is read-only, its data is not executable, and it cannot use the memory of programs by accident (SMEP, SMAP).
- Fixed two holes: any program could take over or stop the system by changing the register GS, or through I/O ports and the trap flag.

### Files and disks

- `mount` and `umount`, for other disks, directories at another place and filesystems in memory, with options such as `ro` and `noexec`.
- Disks and their partitions (MBR and GPT) are in `/dev`. `root=` on the command line of the kernel chooses the one for `/`; a partition is never used without that.
- Added `/proc`, with the formats of Linux.
- Added named pipes, device nodes, `/dev/fd` and `/dev/stdin`, `stdout` and `stderr`.
- Files that were read stay in memory while there is room. Large directories are fast, and `/tmp` is limited only by the memory.

### Drivers and modules

- Kernel modules, with parameters and dependencies: `insmod`, `rmmod`, `lsmod` and `modinfo`. Those for PCI devices are loaded when their device is there.
- Disks: NVMe and SATA (AHCI). IDE is a module for old machines.
- USB (xHCI) with hubs, keyboards, mice, tablets and disks, which can be plugged in and pulled out at any time.
- Sound: Intel High Definition Audio, at any rate from 4000 to 48000 Hz. The Sound Blaster 16 is a module.
- Graphics: virtio-gpu, whose screen follows the size of the window.
- The keyboard has all its keys and lights, and the layouts `us` and `fi` are right. The mouse has a wheel.

### Console

- A visible cursor, many more escape sequences, wide characters and an alternate screen for full-screen programs. Scrolling is faster.
- The text comes back when a program that draws on the screen ends.

### Kernel

- `fork` copies memory only when it is written to. `mmap` maps files, shared memory works between processes, and `mprotect`, `munmap` and `mremap` work on any range.
- System calls take a third of the time, and starting programs and switching between them less than half. Files and pipes are about four times as fast. `make bench` compares the speed with that of Linux.
- Interrupts go through the APIC, and the clock is the timer in the processor. Fixed the clock, which was wrong on busy hosts and many processors of Intel.
- Programs can use AVX, AVX2 and AVX-512.
- Handlers for signals get a real `ucontext_t` with all registers and the reason of an exception. Fixed handlers that changed registers of what they had interrupted, and signals of timers that came up to 10 ms late.
- The CPU time of processes is counted, for `time`, `ps`, `getrusage` and others.
- Arguments and environment can have up to 2 MiB, and paths up to 4095 bytes.
- A panic is always visible. It names the function, source file and process, and lists the calls that led there, the other processes and the last messages.
- Fixed processes that did not let go of their files, memory and the screen when they ended, and a crash when two tasks used large pieces of kernel memory. The kernel needs 700 KiB less.

### C library

- Floating-point numbers in `printf`, `scanf` and `strtod` with all digits right, and `math.h`.
- Wide characters, locales, regular expressions, `glob`, `popen`, `setjmp`, streams in memory, the databases of users and groups, and many more functions that programs from elsewhere use.
- Output to a file or a pipe is written when the buffer is full and not after each line, and everything is written when a program ends.
- Fixed `realloc`, which damaged memory when it made a block a little smaller, and `setenv`, `unsetenv` and `system`, which always failed.

## 0D

A root filesystem that survives crashes, in the format of Linux, and a directory that the running system shares with the host.

- The root filesystem is ext4, with a journal. After a crash or a power failure the files are intact, and what `fsync` returned for is there. The format is the one of Linux, and `e2fsck` can check `build/fs.img`.
- Files can be larger than 4 MiB, and volumes larger than 128 MiB with more than 1023 files.
- Large directories have an index on the disk, and `fallocate` reserves storage without writing zeroes.
- What programs write gets to the disk within about 5 seconds, also without `fsync`, and `shutdown` writes everything before it turns the machine off.
- `/host` is a directory of the host, which both sides can use at the same time: `host/` next to `run.sh`, or `HOST_DIR`. A new build of a program runs without a reboot. With `FS_BUS=9p` the whole root filesystem is a directory.
- Building needs `e2fsprogs`. `make FS_TYPE=frfs` builds the root filesystem of before and does not.

## 0C

A complete terminal layer with pseudo-terminals, a `/dev` directory, PCI with fast virtio disks, file times, and support for all the memory of larger machines.

### Terminal

- Input is echoed and edited while it is typed, also when no program reads it.
- `^S` stops output and `^Q` starts it again. `^W` erases a word, `^V` takes the next key literally, and control characters are shown as `^C`.
- `INLCR`, `IGNCR`, `ISTRIP`, `IXON`, `IXANY`, `OCRNL`, `ONOCR`, `ONLRET`, `TAB3`, `VEOL`, `VEOL2`, `NOFLSH`, `ECHONL` and `TOSTOP` work, and so does output without `OPOST`.
- `cfmakeraw` also turns off output processing. `kbd_poll_mode` leaves it on.
- Lines can be 4096 bytes long. The limit was 255.
- Added `TIOCSWINSZ`, which sends `SIGWINCH`, and `FIONREAD`, `TIOCSCTTY`, `TIOCNOTTY`, `tcflush`, `tcflow`, `tcdrain`, `tcgetsid`, `cfsetospeed` and its companions.
- `isatty` looks at the descriptor. It used to say yes to 0, 1 and 2 only, whatever they were.
- A backspace moves the cursor and no longer erases the character on the screen.
- A program that reads single keys no longer hangs at the start now and then, waiting for a whole line.
- Pseudo-terminals: `/dev/ptmx` and `/dev/pts/N`, with `posix_openpt`, `openpty`, `forkpty`, `login_tty`, `ptsname`, `ttyname` and `ctermid`.

### Devices

- PCI and PCI Express devices are found at boot and listed in the log.
- Virtio disks work, and the root filesystem uses one in QEMU. `FS_BUS=ide ./run.sh` has the IDE disk of before.
- A disk that is read-only is mounted read-only.
- `/dev` has `null`, `zero`, `full`, `tty`, `console`, `ptmx` and `pts`. `stat` reports device numbers in `st_rdev`.
- `open` accepts `O_NOCTTY`.

### Booting

- The system starts on machines without a floppy controller, such as `q35` in QEMU.
- The system starts on machines with about 8 GiB of memory or more, and uses memory above 4 GiB. It used to crash early in the boot.

### Files

- `ls` sorts the names, lists several files, and has `-l`, `-a` and `-d`. `cp` keeps the permissions, and programs on the disk are executable.
- Files have access, modification and change times with nanoseconds, and keep them on disk. Packed files have the time of their source file.
- Added `utimensat`, `futimens`, `utimes` and `utime`. `touch` updates a file that exists.
- Added `fallocate` and `posix_fallocate`, also to punch holes and to zero a range.
- Added `copy_file_range` and `sendfile`. `cp` and `cat` use the first between files.
- `fcntl` can turn `O_APPEND` on and off.
- Writing to a huge offset in `/tmp` fails with `EFBIG`. It used to hang the system.
- A disk that is slow to write no longer causes input/output errors. The limit was a few seconds.

### Processes

- The console belongs to one session. When the leader of a session ends, the foreground programs get `SIGHUP`.
- Stopped programs get `SIGHUP` and `SIGCONT` when their shell ends, and `^Z` no longer stops a program that nobody could continue.
- `setpgid` and `setsid` apply to every thread, and refuse groups of another session.
- Signals that would end or stop the first process have no effect, `SIGKILL` included.

## 0B

Job control in the shell, signals that belong to processes, and calls that wake up when something happens instead of checking again every few milliseconds.

### Shell

- `^C` ends the running program and `^Z` stops it. `jobs` lists the jobs, `fg` and `bg` continue one, and `command &` runs a program in the background.
- The shell restores the terminal after every program, so one that crashes no longer leaves the prompt without echo.
- Programs start with the usual line-at-a-time terminal mode. A program that needs single keys has to ask for them, for example with `cfmakeraw` or `kbd_poll_mode`.
- `^C` quits `snake`.

### Terminal

- A program in the background is stopped when it reads the terminal or changes its settings.
- `tcsetpgrp` rejects a process group that has no members.
- Reads outside canonical mode follow `VMIN` and `VTIME`, so programs can wait for a number of bytes or give up after a time.
- `ICRNL` also works outside canonical mode.
- A canonical read returns one line at a time, also when several are waiting.
- `poll`, `select` and `epoll` see a finished line in canonical mode before anything has read it.
- A read with `O_NONBLOCK` and no input fails with `EAGAIN`. It used to return 0, which means end of file.
- `^C`, `^\` and `^Z` act when they are typed, so they also reach a program that never reads the terminal.
- Added the `TIOCSTI` ioctl, which types a byte into the terminal.

### Signals and Pipes

- Signals belong to the process. Threads share handlers, a signal is delivered once, and a stop or `^Z` stops every thread.
- Parents get `SIGCHLD` when a child ends, stops or continues. A parent that ignores it has no zombies.
- `^C` ends a program that waits for a mutex, a condition variable or a thread.
- `sigaction` has `sa_sigaction`, and `sigqueue` also passes its value with standard signals.
- `SA_RESTART` works: `wait4`, `waitid`, and reads and writes of the terminal, pipes and eventfds go on after the handler. `signal()` sets it.
- Stopping and continuing a program no longer makes the call it was waiting in fail with `EINTR`.
- Writing to a pipe without a reader raises `SIGPIPE` and fails with `EPIPE`, also when the pipe has room.
- Writes to a pipe of up to 4096 bytes are never split.
- Signals, `SIGKILL` included, reach a program that is waiting for a pipe.
- A large non-blocking read from a pipe returns the bytes that are there. It used to lose them and fail with `EAGAIN`.

### Waiting for Descriptors

- `poll`, `select` and `epoll` wake up as soon as something happens. They used to look again every 5 to 10 ms.
- `epoll` supports `EPOLLET` and `EPOLLONESHOT`, forgets closed files, and can watch other instances. `struct epoll_event` has the usual layout, with a `data` union.
- Added `pipe2`, `epoll_create`, `epoll_pwait`, `pselect`, `sigsuspend`, `eventfd`, `eventfd_read` and `eventfd_write`. `pause` works.
- `ppoll` runs the handler of a signal that only its own mask lets in.
- `select` counts every set bit, and fails with `EBADF` for a closed descriptor.
- `poll`, `ppoll` and `select` without descriptors sleep for the given time. They used to return at once.
- `epoll_wait` with a timeout of 0 reports what is ready. It used to report nothing.
- `EFD_CLOEXEC` and `EPOLL_CLOEXEC` work.
- `pread` and `pwrite` on a pipe or the terminal fail with `ESPIPE`.
- `sleep` and `usleep` return early when a signal arrives, and `sleep` returns the time that was left.

### Timers

- Added `timerfd_create`, `timerfd_settime` and `timerfd_gettime`, `setitimer` and `getitimer` for `ITIMER_REAL`, `timer_create` and its companions, and `clock_nanosleep`. `alarm` works.
- Added `signalfd`, `sigwait`, `sigwaitinfo` and `sigtimedwait`.
- `clock_gettime` serves `CLOCK_BOOTTIME` and `CLOCK_MONOTONIC_RAW`.
- `union sigval` is the type of `si_value`, and `SI_TKILL` has the same value as on Linux.

### Processes

- A process ends with its last thread, not with its main one, and `execve` ends the other threads.
- A thread can wait for a child that another thread created, and `wait` no longer returns threads.
- `_exit` ends the whole process, and `abort` raises `SIGABRT`.

### Kernel Fixes

- A fatal signal ends the whole process. It used to end only the thread that took it.
- A parent no longer waits forever when a thread other than the main one ends the process.
- Ending a process while one of its threads sleeps or reads the terminal no longer corrupts kernel memory.
- The bootloader read the wrong sectors when the kernel file was larger than 472 KiB, and the system reset during boot.
- Continuing a stopped process group with `kill(-pgrp, SIGCONT)` no longer hangs the system.
- `nanosleep` no longer returns early when a child process exits.
- The sound buffer can no longer overlap memory that is in use, and a program that passes a bad pointer to `audio_write` gets `EFAULT`.
- `poll`, `select`, `epoll` and `eventfd` no longer fail with `EINTR` because of a signal that is blocked or ignored.
- The console works without its text buffer. It used to write outside the framebuffer when that allocation failed.

## 0A

First alpha version: a 64-bit kernel that boots under QEMU, runs programs from a writable disk, and has a shell, a set of command-line tools and a few games.

### Boot and Kernel

- Two-stage bootloader that enters long mode and hands over to the kernel, with kernel command-line arguments (`init=`, `loglevel=`, `postloglevel=`) passed through `run.sh`.
- Physical and virtual memory management with per-process address spaces, demand paging, `mmap`, `munmap`, `mprotect`, `mremap` and `madvise(MADV_DONTNEED)`.
- Preemptive scheduler with thread groups, futexes and per-thread TLS.
- A program that faults is killed; the kernel keeps running.
- Leveled kernel log on the serial port and the screen, and a panic report with a register dump.

### Processes and Signals

- `fork`, `clone`, `execve`, `wait4`, `waitid`, process groups and sessions.
- Signals: handlers with `siginfo_t`, masks, alternate stacks, stop and continue, `kill` and `tkill`. Signals interrupt `nanosleep`, `wait4` and console reads.
- `uname`, `sysinfo`, `getrlimit` and `setrlimit`. Resource limits are stored but not enforced.

### Filesystem

- Virtual filesystem layer with a dentry cache, mount points, symbolic links and hard links.
- FrFS, a writable root filesystem on an ATA disk. Files are limited to 4 MiB, and there is no journal.
- Memory-backed `/tmp`.
- `fsync`, `fdatasync` and `sync`, the `*at` calls, and vectored and positional reads and writes.

### Input, Output and IPC

- `poll`, `select`, `ppoll`, `epoll`, `eventfd` and pipes.
- Terminal with canonical mode, echo, signal characters and termios settings.
- Framebuffer console with UTF-8, ANSI colors and styles, and cursor control.
- PS/2 keyboard with Finnish and US layouts, and PS/2 mouse.
- Framebuffer graphics for programs.
- Sound Blaster 16 PCM audio.

### Userland

- C library with stdio, strings, time, `getopt`, directory access and basic pthreads.
- Shell with a line editor that runs programs from `PATH`.
- Command-line tools, including `ls`, `cat`, `cp`, `rm`, `mkdir`, `head`, `tail`, `date`, `env`, `uname` and `uptime`.
- Snake, Tetris, two paint programs, and graphics and ANSI demos.
- frscript programs run with the `fr-os` build target.

### Build and Tests

- `make check` boots the system under QEMU, runs the in-system test suites and checks the filesystem image afterwards.
- Versions, this changelog and automatic GitHub releases.
