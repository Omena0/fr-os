
# Changelog

## Unreleased

- Added `mount` and `umount`, as system calls and as programs: a second disk, a directory at another place, or a new filesystem in memory. Options such as `ro`, `noexec`, `nodev` and `noatime` can be set for each place.
- Added `statfs`, `statvfs` and `df`.
- Disks are in `/dev`, as `vda` or `hda` and so on, and `DISKS=` attaches more of them to QEMU.
- Paths can have up to 4095 bytes; more than 255 were an error. `stat` says which filesystem a file is on (`st_dev`), and disks are block devices (`S_ISBLK`).
- Added `prctl` with `PR_SET_NAME`, `PR_SET_PDEATHSIG`, `PR_SET_CHILD_SUBREAPER` and `PR_SET_NO_NEW_PRIVS`, and `wait`.
- A process whose parent ended is reported to its new parent with `SIGCHLD`.
- `getppid` is right in every thread, also after the thread that created it or the parent process ended.
- `fork` is fast, whatever the size of the program: memory is copied when one of the two processes writes to it.
- `mremap` can move a mapping (`MREMAP_MAYMOVE`, `MREMAP_FIXED`), and `mmap` knows `MAP_FIXED_NOREPLACE`. The libc has `mremap`, `madvise`, `mlock` and `munlock`.
- `mprotect` and `munmap` work on any range, also over several mappings, and report errors as Linux does. `munmap` of nothing is not an error, and `brk` returns the current end of the heap when it cannot change it.
- Files that were read or written stay in memory as long as nobody else needs it, so reading them again is fast. The limit was 1/16 of the memory.
- `mmap` can map files, and `MAP_SHARED` memory is shared with child processes. Added `msync`. An access behind the end of a mapped file is `SIGBUS`, and futexes work between processes.
- Directories with many files are fast, and names that were looked up no longer fill the memory: those that were not used for a long time are dropped.
- Added `/proc`, with the formats of Linux: the system (`meminfo`, `cpuinfo`, `stat`, `uptime`, `mounts` and more) and each process (`status`, `maps`, `fd`, `cmdline`, `exe` and more).
- Added kernel modules: `insmod`, `rmmod`, `lsmod` and `modinfo`, with parameters and dependencies. `modules=` on the command line of the kernel loads them at boot.
- The drivers for IDE disks and the Sound Blaster 16, and FrFS, are modules that are only loaded when they are needed. `run.sh` takes care of it.
- Added `beep`. Sound can be written at any rate from 4000 to 48000 Hz. Without a sound card, `audio_write` is an error (`ENODEV`).
- A kernel panic says in which function, source file, module and process it was, lists the calls that led there and what all other processes were doing, and is shown on the screen too.
- Added `/proc/kallsyms`, and `/proc/PID/stack`, which says where in the kernel a process waits.
- Interrupts go through the APIC, and the clock is the timer in the processor, where there are such. `noapic` on the command line of the kernel uses the old ones. Added `/proc/interrupts`.
- Added a driver for Intel High Definition Audio, the sound card of current PCs. `run.sh` uses it, and `AUDIO_CARD=sb16` the Sound Blaster.
- Added drivers for NVMe and SATA (AHCI) disks, also for the root filesystem: `FS_BUS=nvme` or `FS_BUS=ahci` with `run.sh`.
- The keyboard has Home, End, Page Up and Down, Insert, Delete, the function keys, the keypad, Caps Lock and Num Lock with their lights, Alt, and Ctrl with the keys around the letters. `keyboard.layout=` on the command line of the kernel chooses `us` or `fi`.
- Fixed keyboard layouts: `^`, `~` and the backtick do not wait for a letter on a US keyboard, and a Finnish one has the right `´` and `¤`, and `€`, `£`, `µ` and `|` where they belong.
- The mouse has a wheel. Added `showkey`.
- Added USB (xHCI), with hubs, keyboards, mice and tablets, which can be plugged in at any time. `run.sh` uses them, and `INPUT=ps2` the PS/2 ones. Added `lsusb` and `/proc/usb`.
- Added USB sticks and disks. They are `/dev/sda` and so on, and can be mounted. One that is pulled out while it is in use gives errors, and can be unmounted.
- Partitions of disks (MBR and GPT) are in `/dev`, such as `/dev/sda1`, and in `/proc/partitions`. `root=` on the command line of the kernel chooses the disk or partition for `/`, and `ro` mounts it read-only. A partition is never used for `/` without that.
- Added a driver for the graphics card of QEMU (virtio-gpu). The screen has the size of the window, also when that changes, and programs in the foreground get `SIGWINCH`. `GPU=vga ./run.sh` uses the old card.
- The screen has a visible cursor, and knows many more escape sequences: moving the cursor relatively, inserting and deleting characters and lines, erasing parts, and scrolling a region. Text that fills the last column no longer scrolls too early.
- The text comes back when a program that draws on the screen ends, and a panic is visible even if a program had the screen.
- Modules for PCI devices are loaded when their device is there.
- Added `ps` and `free`. `mount` and `df` without arguments list everything that is mounted, and `lscpu` says which processor it is. The libc has `mntent.h`.
- `fstat` of a pipe says that it is one (`S_ISFIFO`).
- Programs can get up to 2 MiB of arguments and environment. It was an error to have more than 16 of them, or one with more than 127 characters. Running a directory is `EACCES`.
- Fixed processes that sometimes never let go of their files, memory and the screen when they ended, so that the screen kept the picture of a program that was gone.
- The last line of a file is visible when it does not end with a newline. The prompt was written over it; now it is marked with `%`, as in zsh.
- Reading a directory, as with `cat`, is `EISDIR` and no longer `EBADF`.
- Added a real shell, `/bin/sh`, in place of the few commands that init knew: pipes, redirection, variables, `if`, `for`, `while`, `case`, functions, patterns such as `*.c`, scripts, and most of what POSIX asks for. What you type has colours, suggestions, completion with Tab, a history that stays, and a search with `^R`.
- `exit` ends the session, and no longer turns the machine off. `poweroff` does.
- `init=` on the command line of the kernel takes anything that the shell does, and names in capitals, such as `PS1=`, are variables for all programs.
- Scripts that start with `#!` can be run like programs.
- The libc has `glob`, `fnmatch`, `setjmp`, `strsignal` and `getpwnam`, and `fopen` knows `e`.
- Fixed `realloc`: making a block smaller by 16 or 32 bytes damaged the memory after it.
- There are users: `login` on the console when a session ends, passwords, `su`, `passwd`, `useradd`, `userdel` and `id`. After the start, root is logged in without a question; `/etc/autologin` or `AUTOLOGIN=` changes that.
- Added `chmod`, `chown` and `chgrp`, and `umask` in the shell. `ls -l` shows names of users, and the special permissions.
- Users and groups count: each process acts for some, files have an owner and permissions, and the kernel checks them. There are the set-user-ID, set-group-ID and sticky bits, `umask`, and `setuid`, `setgroups` and the like. `/proc` and signals are limited in the same way.
- Added `/dev/random`, `/dev/urandom`, `getrandom` and `getentropy`.
- `rm` has `-r`, `-f`, `-i`, `-d` and `-v`. Without `-r` or `-d` it does not remove directories any more, and the new `rmdir` removes empty ones.
- The libc has `nftw`, `fdopendir`, `execl`, `execlp` and `execle`, and the functions for `/etc/group`.
- The libc has `fdopen`, `freopen`, `fseek`, `ftell`, `popen`, `crypt`, `getpass` and `getspnam`. `setenv`, `unsetenv` and `system` work, which always failed before, and files that are open when a program ends are written completely.
- Options of programs can be combined, have long names, and can come after the files, as in `ls /tmp -lA`. Each program explains itself with `--help`.
- New programs: `grep`, `find`, `sort`, `uniq`, `cut`, `tr`, `wc`, `tee`, `seq`, `xargs`, `basename`, `dirname`, `mv`, `ln`, `stat`, `du`, `readlink`, `realpath`, `mktemp`, `cmp`, `kill`, `timeout`, `which`, `tty` and `sync`. `time` now times a command and `env` can run one, `sleep` takes parts of seconds, and `mem` and `strlen` are gone.
- `ls` has columns, colours and most of the usual options, `cp` copies directories, and `mkdir -p`, `tail -f`, `head -c`, `cat -n`, `touch -d` and `date -d` work.
- Directories in `/tmp`, `/dev` and `/proc` list `.` and `..` too.
- The libc has regular expressions, `realpath`, `mkstemp`, `mkdtemp`, `getdelim`, `scandir`, `wctype.h`, and `args.h` for the options of a program. Reading large blocks with `fread` is much faster, and an error while reading is no longer taken for the end of the file.
- The kernel needs 700 KiB less memory.
- Fixed the clock: on a busy host it sometimes was wrong by some percent, or only counted in steps of 10 ms, and it was several times too fast or slow on many processors of Intel. KVM now says what the frequency is, so that it does not have to be measured.
- Fixed `truncate` of a file in `/host` that another program has open for reading. It failed with `EINVAL`.
- Files in `/tmp` can be as large as the memory allows, holes in them take none, and directories there can have any number of files. The limits were 8 MiB and 64 files. `df` shows how much is left.
- The console scrolls faster: it only draws the characters that change.
- Machines with little memory can use all of it. The first 16 MiB were only for old devices, and programs ran out of memory while they were free.
- Fixed a crash that was possible when one task freed a large piece of kernel memory while another asked for one, and a limit of 768 such pieces.
- Added `sed`, `stty`, `nohup` and `sha256sum`. `df`, `ps`, `mount`, `su`, `useradd` and the others that had their own way of reading options have long names and `--help` too.
- The CPU time of processes is counted, apart for the program and the kernel: `time` and `ps` show it, the shell has `times`, and the libc `getrusage`, `times`, `clock`, `wait3` and the clocks `CLOCK_PROCESS_CPUTIME_ID` and `CLOCK_THREAD_CPUTIME_ID`.
- `sysconf` answers what programs usually ask, with the real number of processors. Added `pathconf` and `confstr`.
- The C library has floating-point numbers in `printf`, `scanf` and `strtod`, and `math.h`. All digits are right.
- The C library has wide characters, `setlocale` and `nl_langinfo`, streams in memory (`fmemopen`, `open_memstream`, `fopencookie`), `inttypes.h`, `strings.h`, `err.h` and many more functions that programs from elsewhere use.
- Output to a file or a pipe is written when the buffer is full, and not after each line, which is faster. Streams that are opened for reading and writing do both.
- Programs from elsewhere: `tools/port.py build bash dash lua` downloads, compiles and installs them, and `tools/fr-cc` compiles others.
- `strftime` knows all letters, flags and widths, and `strptime`, `timegm`, `getpwnam_r`, `getlogin` and others are new. Threads can use the same stream.
- Fixed signal handlers of programs that do not clear all of `struct sigaction`, which crashed when they returned.
- Times in the log of the kernel are in seconds.
- Added `/proc/loadavg`, and the load in `uptime` and `sysinfo`, which also has the number of processes.
- Columns are right in the shell, `ls` and others when there are wide characters, such as those of East Asia.
- Fixed programs that went wrong after a signal had interrupted them: a handler changed `rcx`, `r11` and the floating-point registers of what it had interrupted.
- Added pipes with a name (`mkfifo`) and device nodes (`mknod`), on ext4, in memory and in `/host`, and programs for both. `cp -r` copies them.
- Added `/dev/fd`, `/dev/stdin`, `/dev/stdout` and `/dev/stderr`. A pipe can be opened through them.
- `setrlimit` with `RLIMIT_NOFILE` limits how many files a process has open.
- Added `od` and `expr`, `cat -v`, `-e` and `-t`, and `/etc/termcap`, which describes the console to programs that ask for it.
- Fixed a hole: a program could stop the whole system, and perhaps take it over, by changing the register GS. `WRGSBASE` and `WRFSBASE` are `SIGILL` now.
- The kernel is protected from its own mistakes: its code is read-only, its data is not executable, and it cannot use the memory of programs by accident (SMEP, SMAP).
- System calls take a third of the time, starting a program and switching between two less than half. Copying memory is 30 times as fast in programs, and reading and writing files and pipes about four times.
- Added `bench`, which measures how fast the system is, and `make bench`, which compares it with Linux.
- Added `dmesg` and `/dev/kmsg`: the last messages of the kernel, also those that were not shown. The report of a panic ends with the last ten.
- Added `diff`, for files and directories, with the unified and the context format.
- The screen has an alternate one for full-screen programs, so that the text from before comes back when they end.
- Added `less`, with search, filters, marks, line numbers, colours and following a file.
- Fixed: programs could use the I/O ports of some hardware, such as the disk and the keyboard controller, and could stop the whole system with the trap flag. Neither needed to be root.
- A kernel whose stack is full says so, and does not just reset the machine.
- `int3` is `SIGTRAP`, as debuggers expect, and not `SIGSEGV`. There is one message for a program that ends because of an exception, and none if it handles the signal.
- Handlers for signals get a real `ucontext_t`, with all registers of the program, and can change them. For exceptions, `siginfo_t` has the address and the reason.
- Programs can use AVX, AVX2 and AVX-512.
- Fixed: a signal from a timer reached a program that computes up to 10 ms late.
- Fixed: exceptions of SSE calculations were `SIGILL` and not `SIGFPE`.
- Fixed: after a handler had returned, the kernel thought that the program was off its alternate stack, also if another handler was still on it.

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
