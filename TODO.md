# TODO

Stuff that needs to be implemented in order to run real programs.

## P1: Next

In this order, except that the programs can be improved at any time.

| Feature | What exists now | What to add | Notes |
| :-- | :-- | :-- | :-- |
| **A shell from elsewhere** | Only our own programs, and those of frscript, were ever built for Fr OS. | Build an existing shell with Fr Libc and run it, first a small one such as `dash`, and later one such as `zsh`. Fix what that reveals. | Needs a way to build programs from outside the tree. Programs that find AVX with `cpuid` need `xsave` in the context switch. |
| **Users and login** | Users, groups and permissions in the kernel. Everything runs as root. | `/etc/shadow`, more users, `login` with a login shell and its profile, `su`, `id`. | `docs/src/security/user-group-model.md`. |
| **Better programs** | The coreutils know few options, and some are not good. | Go through all of them: the options of POSIX, correct errors, the exit status, and input from a pipe. Merge or remove what is there twice. | The list of those that are missing is in P3. |
| **Benchmarks** | Measurements by hand. | Programs that measure system calls, context switches, pipes, `fork` and `exec`, page faults, memory and files, and run on Linux as well. A script that runs them in both, with Linux in the same kind of virtual machine, and compares. | `docs/src/architecture/performance-mandate.md`. |

## P2: For more complex programs

These will be needed for bigger software, but you can get a lot done without them.

| Feature | What exists now | What to add | Why | Notes |
| :-- | :-- | :-- | :-- | :-- |
| **Full threading support** | Threads with private TLS, create/join, mutexes and condition variables. | Detached threads, cancellation, robust futexes and the remaining POSIX thread APIs, such as `pthread_setname_np`. | Needed for multi-threaded programs (runtimes, servers). | |
| **Networking** | `socket` syscall number exists but no implementation. | Implement a minimal socket layer (at least `socket`, `bind`, `connect`, `listen`, `accept`, `send`, `recv`, `sendto`, `recvfrom`, `shutdown`). Even if just loopback/virtio-net, it's needed. | Only needed if you want network clients/servers. | This is the biggest dependency if you go this route (drivers + protocol stack). Design in `docs/src/networking/overview.md`. |
| **Advanced memory** | `mmap` and its relatives, for memory and files, and copy-on-write. | `MADV_FREE` and the other advice of Linux. Huge page support (`MAP_HUGETLB`). NUMA-aware allocation policies. Memory compaction daemon, page reclamation subsystem, configurable overcommit policy. | Mostly for performance/correctness of some allocators and programs. | |
| **Process/session features** | Sessions, process groups, job control. | A real `ucontext_t` for signal handlers (it is all zero now). | Shells and language runtimes. | |
| **Modules** | Loading and removing them, parameters, dependencies. | Signatures. | Only what was built here can change the kernel. | `docs/src/kernel/module-system.md`. |
| **Split large files** | Several files hold many subjects. The largest are `src/kernel/sched/sched.c` (2000 lines), `src/boot/stage2.c` (1800), `fs/frfs.c` and `mm/pmm.c` (1300-1400 each). | Split them into smaller files that each have one subject, inside a folder where that fits, as `src/kernel/syscalls/` does. The same for large tests and userland programs. | Easier to find, review and change things. | The Makefile finds kernel sources in any subfolder of `src/kernel`, but libc sources only directly in `src/libc/src`. |
| **Security: Capabilities** | `capable()` is asked everywhere, and true for root. | Capability bitmask in `cred`, file capabilities (extended attributes), `sys_capget`/`sys_capset`. | Fine-grained privilege separation (e.g., network stack with `CAP_NET_ADMIN` only). | Design in `docs/src/security/capabilities.md`. |
| **Security: Seccomp/syscall filtering** | None. | `sys_seccomp` (or `prctl(PR_SET_SECCOMP)`), BPF filter program attached to task, evaluated on every syscall entry. | Sandbox untrusted code (browsers, containers). | Design in `docs/src/security/syscall-filtering.md`. |
| **Security: ASLR** | Partial: randomised mmap region base per process. | Full KASLR (kernel text base randomised at boot), stack base randomisation, heap base randomisation, VDSO randomisation, `AT_RANDOM` in auxv (exists). | Exploit mitigation. | Design in `docs/src/security/aslr.md`. |
| **Security: Stack canaries** | None in kernel. Userspace libc has none. | Per-thread kernel stack canaries, userspace `__stack_chk_guard` initialised by kernel at execve, `-fstack-protector-strong` in build. | Buffer overflow mitigation. | Design in `docs/src/security/stack-canaries.md`. |
| **Security: Hardened allocator** | `kmalloc`/`slab` exist but no guard regions, no red zones, no quarantine. | Guard pages around allocations, red zones, use-after-free quarantine, freelist randomisation, per-CPU cache poisoning checks. | Heap exploitation mitigation. | Design in `docs/src/security/hardened-allocator.md`. |
| **Security: Namespace isolation** | None. | `CLONE_NEWNS` (mount), `CLONE_NEWPID`, `CLONE_NEWNET`, `CLONE_NEWUTS`, `CLONE_NEWIPC`, `CLONE_NEWUSER`, `CLONE_NEWCGROUP`. `unshare(2)`, `setns(2)`. | Container runtimes, sandboxing. | Design in `docs/src/security/namespaces.md`. |
| **Device management: More and newer drivers** | PCI enumeration with interrupts (MSI, MSI-X and lines), a virtio layer and virtio-blk, NVMe, AHCI, Intel HDA, USB (xHCI) with hubs, keyboards, mice, tablets and disks. The local and I/O APIC, and the timer of the APIC. virtio-gpu. Everything else is for old PC hardware: 16550 serial. | Somewhat more modern counterparts: interrupts for NVMe and AHCI, and more than one request at a time; the root filesystem on a USB disk; volume, recording and jacks for HDA; e1000 and virtio-net. The configuration space of PCI Express beyond 256 bytes needs ACPI (`MCFG`), and so does a second processor or a line that is connected differently (`MADT`). | Runs on current machines, and is faster in QEMU. | The old drivers stay as modules. `ata`, `sb16` and `ps2` are; the rest become ones when something newer does their work. |
| **Device management: Hybrid driver architecture** | All drivers in the kernel, most of them as modules. | Kernel-space minimal core drivers + userspace drivers for most functionality. Shared memory + event-based communication. | Failure containment, privilege separation. | Design in `docs/src/drivers/hybrid-architecture.md` and `userspace-drivers.md`. |
| **Device management: Display system** | A layer for displays with changing sizes, virtio-gpu, the framebuffer of the BIOS, and basic graphics via `gfx_info`/`gfx_present`. | Several screens and framebuffers, modes that programs choose, page flipping with vsync, hardware acceleration, and drivers for the cards of the real machines. | GUI programs, Wayland/X11 compositors. | Design in `docs/src/drivers/display-driver.md`. |
| **Device management: Hotplug & lazy activation** | USB devices can come and go, and their drivers are loaded when needed. Others are probed at boot. | PCI hotplug, udev-like event daemon, driver probe on demand, driver unload when unused. | Laptops, USB devices, dynamic hardware. | Design in `docs/src/drivers/hotplug.md` and `driver-isolation.md`. |
| **Shell: the rest** | POSIX and much of bash and zsh. | Arrays, `=~`, `<(command)`, `select`, `fc`. `umask`, `ulimit` and `times` need `umask(2)`, limits that are enforced, and the processor time of each process. | `docs/src/userspace/shell.md`. |
| **Init system** | `src/userspace/init/init.c` runs the command from `init=`, and keeps a shell running on the console. | Service unit files (`/etc/init/*.unit`), dependency DAG, parallel startup, restart policies, control socket (`epoll`), runlevels/targets, graceful shutdown sequence. | Production OS needs managed services. | Design in `docs/src/userspace/init-system.md`. |
| **Kernel tracing & observability** | `klog` with severity levels, serial output. | `ftrace`-like function tracer, tracepoints, `perf`-compatible PMU counters, `sys_perf_event_open`, kprobes/uprobes, LTTng-compatible userspace tracepoints. | Debugging, profiling, production monitoring. | Design in `docs/src/debugging/kernel-tracing.md`, `event-logging.md`, `performance-counters.md`, `profiling.md`. |
| **Filesystem: ext4** | Reads and writes what `mkfs.ext4` makes by default. | Delayed allocation, inline data, system calls for extended attributes, and files without extents. | Faster appending, small files, and volumes that were once ext3. | `docs/src/filesystem/ext4-overview.md`. |
| **Filesystem: virtio-fs** | Directories of the host over 9P, where every operation is a few messages and nothing is cached. | A FUSE client over virtio-fs, next to the 9P one, with a cache that the host can invalidate. | Faster sharing, and `mmap` of shared files. | Needs `virtiofsd` on the host. `docs/src/filesystem/host-share.md`. |
| **Filesystem: hierarchy** | `mount` and `umount2` with bind, move and remount. `/proc`. All mounts are private. | `/sys`, and more of `/proc`: `net/`, `sys/`, and files that can be written. `sys_pivot_root`, mount propagation (shared, slave, unbindable). | Standard Linux filesystem hierarchy. | Design in `docs/src/filesystem/mount-system.md`. |
| **Scheduler: Real-time class** | MLFQ with 8 levels, deadline scheduler (EDF) exists but not fully integrated. | Full `SCHED_FIFO`/`SCHED_RR` POSIX real-time policies, priority inheritance for futexes, deadline-aware scheduling (`SCHED_DEADLINE`). | Real-time workloads, audio/video. | `docs/src/architecture/performance-mandate.md` and `syscalls/scheduling-syscalls.md`. |
| **Scheduler: Multi-core enhancements** | Per-CPU runqueues, global migration list, basic load balancing. | Cache-aware task placement, CPU affinity (`sched_setaffinity`/`sched_getaffinity` syscalls), heterogeneous CPU performance awareness (core weighting), work-stealing load distribution. | NUMA, big.LITTLE, optimal scaling. | |
| **IPC: System V / POSIX message queues, semaphores, shared memory** | Pipes and `futex` only. | `sys_msgget`/`msgsnd`/`msgrcv`/`msgctl`, `sys_semget`/`semop`/`semctl`, `sys_shmget`/`shmat`/`shmdt`/`shmctl`. POSIX `mq_open`/`mq_send`/`mq_receive`/`mq_notify`. | Legacy and some modern software depends on these. | `docs/src/syscalls/ipc-syscalls.md`. |
| **IPC: inotify** | None. | `inotify_init1`/`inotify_add_watch`/`inotify_rm_watch`. | Modern event loops, systemd, containers. | |
| **Core scheduling syscalls** | `sched_yield`, `getcpu`. | `sched_setaffinity`/`sched_getaffinity`, `sched_setparam`/`sched_getparam`, `sched_setscheduler`/`sched_getscheduler`, `sched_rr_get_interval`, `sched_setattr`/`sched_getattr` (for `SCHED_DEADLINE`). | Thread pool control, real-time tuning. | `docs/src/syscalls/scheduling-syscalls.md`. |
| **Time & timers** | Clocks and timers with a resolution of one 10 ms tick. | High-resolution timers (hrtimers), CPU time by thread and process (`CLOCK_PROCESS_CPUTIME_ID` answers with the uptime now; `CLOCK_THREAD_CPUTIME_ID`, `getrusage`, `times`, `ITIMER_VIRTUAL`, `ITIMER_PROF`), `SIGEV_THREAD`, `clock_settime`, `adjtimex`/`ntp_adjtime`. | Precision timing, profiling. | |
| **Resource limits enforcement** | `getrlimit`/`setrlimit` store limits but nothing enforces them. | Enforce `RLIMIT_CPU`, `RLIMIT_FSIZE`, `RLIMIT_DATA`/`RLIMIT_AS`, `RLIMIT_STACK`, `RLIMIT_CORE`, `RLIMIT_RSS`, `RLIMIT_NPROC`, `RLIMIT_NOFILE`, `RLIMIT_MEMLOCK`, `RLIMIT_SIGPENDING`, `RLIMIT_MSGQUEUE`, `RLIMIT_NICE`, `RLIMIT_RTPRIO`, `RLIMIT_RTTIME`. | Prevent resource exhaustion, DoS. | |
| **Syscalls: Missing file ops** | The common calls. `uapi/syscall.h` has the list. | `splice`, `vmsplice`. | Full POSIX file API. | Numbers reserved in `uapi/syscall.h`. |
| **Syscalls: Missing process ops** | The common calls. `uapi/syscall.h` has the list. | `prctl`, `setuid`/`setgid`/`seteuid`/`setegid`/`setreuid`/`setregid`, `setfsuid`/`setfsgid`, `getresuid`/`getresgid`, `setresuid`/`setresgid`, `capget`/`capset`, `seccomp`, `clone3`, `pidfd_send_signal`, `pidfd_open`, `pidfd_getfd`. | Full process control. | Numbers reserved in `uapi/syscall.h`. |
| **Syscalls: Missing socket ops** | `socket` (stub). | `bind`, `connect`, `listen`, `accept`/`accept4`, `send`/`sendto`/`sendmsg`, `recv`/`recvfrom`/`recvmsg`, `shutdown`, `getsockopt`/`setsockopt`, `getsockname`/`getpeername`, `socketpair`, `recvmmsg`/`sendmmsg`. | BSD socket API. | Numbers reserved in `uapi/syscall.h` (161-168). |
| **Syscalls: Missing memory ops** | The common calls. `uapi/syscall.h` has the list. | `mlockall`/`munlockall`, `mincore`, `madvise` (full), `pkey_mprotect`/`pkey_alloc`/`pkey_free`, `userfaultfd`, `membarrier`, `process_vm_readv`/`process_vm_writev`, `remap_file_pages`. | Advanced memory management. | Numbers reserved in `uapi/syscall.h`. |

## P3: Spec compliance & polish

Items from the spec (prompt.txt) that are not yet addressed.

| Feature | What exists now | What to add | Notes |
| :-- | :-- | :-- | :-- |
| **Bootloader: Multiboot2 compliance** | Stage 1 (MBR) and Stage 2 (into long mode) exist. | Multiboot2 header, module loading, memory map tags, framebuffer tag, ACPI RSDP tag, ELF sections tag. | `docs/src/bootloader/multiboot.md`. |
| **Bootloader: Serial early output** | Serial driver exists, used by kernel. | Early serial output from bootloader (before kernel), structured logging with severity. | `docs/src/bootloader/serial-output.md`. |
| **Bootloader: Kernel handoff** | Basic handoff via registers. | Structured handoff: memory map, framebuffer info, ACPI tables, kernel command line, initrd location, boot module list. | `docs/src/bootloader/kernel-handoff.md`. |
| **Kernel: Early boot diagnostics** | Serial output works. | Structured early boot log with timestamps, subsystem init status, hardware detection results. | `docs/src/kernel/early-boot.md`. |
| **Kernel: Logging system** | `klog` with DEBUG..FATAL levels, per-subsystem tags. | The last entries in the report of a panic. Persistent log buffer (readable via `/dev/klog` or syscall), log rotation, userspace syslog daemon integration, structured logging (key-value pairs). | `docs/src/kernel/logging.md`. |
| **Userspace: GUI program** | `triangle`, `paint`, `paint_gui`, `tetris`, `snake`, `ansi` demos exist. | A real GUI application (e.g., terminal emulator, file manager, or simple window manager) using the graphics syscalls. | Spec asks for "userspace GUI program". |
| **Userspace: Dynamic linker** | Static linking only. | `ld.so` for ELF shared objects, `dlopen`/`dlclose`/`dlsym`/`dladdr`, RPATH/RUNPATH, `LD_LIBRARY_PATH`, symbol versioning. | `docs/src/userspace/dynamic-linker.md`. |
| **Userspace: Coreutils completeness** | `hello`, `paint`, `snake`, `tetris`, `triangle`, `ansi`, `uname`, `pwd`, `cp`, `ls`, `strlen`, `date`, `rm`, `uptime`, `help`, `tail`, `true`, `false`, `time`, `clear`, `whoami`, `touch`, `mkdir`, `echo`, `sleep`, `env`, `cat`, `lscpu`, `head`, `mem`, `df`, `mount`, `umount`. | Missing: `mv`, `ln`, `chmod`, `chown`, `chgrp`, `find`, `grep`, `sed`, `awk`, `tar`, `gzip`, `ps`, `top`, `kill`, `du`, `dd`, `md5sum`, `sha256sum`, `which`, `basename`, `dirname`, `readlink`, `stat`, `file`, `wc`, `sort`, `uniq`, `cut`, `tr`, `tee`, `xargs`, `nohup`, `setsid`, `timeout`, `stty`, `tput`, `reset`, `script`, `logger`, `dmesg`, `sysctl`. | Many need missing syscalls first. |
| **C library: POSIX completeness** | Partial: stdio, malloc, string, time, signal, pthread (stub), termios, poll, dirent, syscall, unistd, stdlib, assert, ctype, getopt, libgen, audio, sound, gfx, resource, sysinfo, scanf, printf, time_fmt, malloc_fork, utf8. | Missing: `regex`, `glob`, `fnmatch`, `wordexp`, `ftw`, `nftw`, `getopt_long`, `argp`, `crypt`, `getpass`, `ttyname`, `isatty`, `ctermid`, `getlogin`, `getpwnam`/`getpwuid`/`getgrnam`/`getgrgid` (need user DB), `syslog`, `openlog`/`closelog`, `setlogmask`, `tmpfile`/`tmpnam`/`mkstemp`/`mkdtemp`, `popen`/`pclose`, `fmemopen`/`open_memstream`, `dprintf`/`vdprintf`, `asprintf`/`vasprintf`, `getline`/`getdelim`, `fopencookie`, `funopen`, `iconv`, `nl_langinfo`, `setlocale`/`localeconv`, `strftime_l`, `wcsftime`, `mbrtowc`/`wcrtomb`, `mbsrtowcs`/`wcsrtombs`, `pthread` full API, `sem_*`/`pthread_rwlock_*`/`pthread_spin_*`/`pthread_barrier_*`, `aio_*`, `mq_*`, `timer_*`, `clock_*`, `sched_*`, `cpu_*`. | `docs/src/userspace/libc.md` and `libc-threading.md`. |
| **Documentation** | Design docs in `docs/src/` published via GitHub Pages. | Keep docs in sync with implementation. Fix syscall numbers in `docs/src/syscalls/*.md` to match `uapi/syscall.h`. | Known doc error: syscall numbers in docs don't match header. |

## Performance (low priority)

Known slow spots, the most important first.

Kernel:

- **Disk I/O stops everything else on its CPU.** The VFS is under one spinlock and the disk drivers poll with preemption off. Needs I/O by interrupt (MSI-X) and a lock that can sleep.
- **`^C` takes about 1.3 s to stop a CPU-bound program.** The cause is not known yet.
- **Timers have a resolution of 10 ms,** and more than one CPU is untested.

Tests and tooling:

- **`make check` runs its parts one after another.** In parallel they take about 20 s.
- **`shell-smoke` takes about 11 s,** partly fixed sleeps. Wait for the output instead, which is also less flaky.
- **CI takes about 1m40s:** about 25 s are runtime tests under emulation, and installing packages is a noticeable part.
- **The ext4 stress test is not in `make check`,** because it is slow without KVM: 20 s with it, for the default size. CI runs a smaller one.

**Recommendation:** Tackle in order: **Module system → Drivers → Networking → Security → Init system → GUI/Shell**.
