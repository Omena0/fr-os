# TODO

Stuff that needs to be implemented in order to run real programs.

## P0: Blockers for most non-trivial programs

These are missing entirely or barely stubbed and will cause crashes/compile errors for almost anything beyond the existing Fr Userland programs.

| Feature | What exists now | What to add | Why it's #1 | Notes |
| :-- | :-- | :-- | :-- | :-- |
| **Core filesystem operations** | FrFS at `/` and ramfs at `/tmp`, both writable. | ext4, the spec's primary FS. | Almost every real program writes files, creates temp files, or needs to chdir. | The VFS design is in `docs/src/filesystem/vfs-layer.md`. |
| **Live access from the host** | The host can only change files in `filesystem/`, which needs a new image and a reboot. | Share a directory of the host (such as `./host`) with the running OS: QEMU's `-virtfs` and a 9P client (`9P2000.L` over virtio) as a filesystem driver, mounted at `/host`, or as `/` for a system that lives in a directory. virtio-fs later. | Look into a running system, and try a new build of one program without a reboot. | After ext4. No daemon of our own: QEMU is the server. |

## P1: High impact for portability

These will unblock a lot of real programs once P0 is done.

| Feature | What exists now | What to add | Why | Notes |
| :-- | :-- | :-- | :-- | :-- |
| **Environment & exec details** | `environ`/`__environ` are set by crt1 from the kernel-built stack, and an `execve` with `envp = { NULL }` is covered by a runtime test. | `prctl` is missing. Consider `PR_SET_NAME`/`PR_GET_NAME` and `PR_SET_PDEATHSIG`, which libraries and babysitting processes use. | Debuggers, service managers, and containers use these. | |
| **VFS layer & multi-FS support** | A dentry-cache VFS (`vfs.h`, `vfs.c`) with separate `inode_ops`/`file_ops`, `register_filesystem`, path walking with dentry cache and mount-point following, and two writable drivers (frfs at `/`, ramfs at `/tmp`). | A `mount(2)` syscall and runtime mount/unmount; the drivers currently register at boot via `vfs_mount_root`. | Required for ext4, tmpfs, procfs, sysfs, devtmpfs. | Design in `docs/src/filesystem/vfs-layer.md` and `vfs-api.md`. |
| **Page cache, inode cache, dentry cache** | Dentries and inodes are cached but never evicted. FrFS keeps one block per kind of access and otherwise goes to the block device on every `read()` and `write()`. | Unified page cache (backing `struct address_space`); LRU eviction for the inode and dentry caches. | Critical for filesystem performance; required by VFS design. | See `docs/src/filesystem/page-cache.md`, `inode-cache.md`, `dentry-cache.md`. |

## P2: For more complex programs

These will be needed for bigger software, but you can get a lot done without them.

| Feature | What exists now | What to add | Why | Notes |
| :-- | :-- | :-- | :-- | :-- |
| **Full threading support** | Threads with private TLS, create/join, mutexes and condition variables. | Detached threads, cancellation, robust futexes and the remaining POSIX thread APIs. | Needed for multi-threaded programs (runtimes, servers). | |
| **Networking** | `socket` syscall number exists but no implementation. | Implement a minimal socket layer (at least `socket`, `bind`, `connect`, `listen`, `accept`, `send`, `recv`, `sendto`, `recvfrom`, `shutdown`). Even if just loopback/virtio-net, it's needed. | Only needed if you want network clients/servers. | This is the biggest dependency if you go this route (drivers + protocol stack). Design in `docs/src/networking/overview.md`. |
| **Advanced memory** | `mmap`/`munmap`/`mprotect`/`brk`/`mremap`/`mlock` exist. | `madvise` is partially stubbed (only accepts MADV_NORMAL/DONTNEED), expand it. `munlock`, `msync`. Huge page support (`MAP_HUGETLB`). NUMA-aware allocation policies. Memory compaction daemon, page reclamation subsystem, configurable overcommit policy. | Mostly for performance/correctness of some allocators and programs. | Less critical than P0/P1. |
| **Process/session features** | Sessions, process groups, job control. | `getsid`. A real `ucontext_t` for signal handlers (it is all zero now). | Shells and language runtimes. | |
| **Dynamic module system** | None. Kernel is monolithic. | ELF module loader (`.ko` files), symbol versioning (CRC), dependency resolution, `init_module`/`cleanup_module`, `sys_finit_module`/`sys_delete_module`. Module memory region in kernel vmalloc space. Security: `CAP_SYS_MODULE` gate. | Allows loading drivers, filesystems, protocols at runtime. | Design in `docs/src/kernel/module-system.md`. |
| **Split large files** | Several files hold many subjects. The largest are `src/kernel/proc/process.c` (2200 lines), `sched/sched.c` (2000), `src/boot/stage2.c` (1800), `fs/frfs.c`, `console/console.c`, `mm/pmm.c` and `fs/vfs.c` (1300-1400 each). | Split them into smaller files that each have one subject, inside a folder where that fits, as `src/kernel/syscalls/` does. The same for large tests and userland programs. | Easier to find, review and change things. | The Makefile finds kernel sources in any subfolder of `src/kernel`, but libc sources only directly in `src/libc/src`. |
| **Security: User/group model** | Single user (UID 0), no groups, no permission checks on VFS. | UID/GID tracking in `struct task`, `cred` struct, permission checks in VFS inode ops (`inode_permission`), setuid/setgid exec, `sys_setuid`/`sys_setgid`/`sys_getuid`/`sys_getgid` (partially exist but not enforced). | Multi-user isolation is a baseline requirement. | Design in `docs/src/security/user-group-model.md`. |
| **Security: Capabilities** | None. | Capability bitmask in `cred`, `capable()` check, file capabilities (extended attributes), `sys_capget`/`sys_capset`. | Fine-grained privilege separation (e.g., network stack with `CAP_NET_ADMIN` only). | Design in `docs/src/security/capabilities.md`. |
| **Security: Seccomp/syscall filtering** | None. | `sys_seccomp` (or `prctl(PR_SET_SECCOMP)`), BPF filter program attached to task, evaluated on every syscall entry. | Sandbox untrusted code (browsers, containers). | Design in `docs/src/security/syscall-filtering.md`. |
| **Security: ASLR** | Partial: randomised mmap region base per process. | Full KASLR (kernel text base randomised at boot), stack base randomisation, heap base randomisation, VDSO randomisation, `AT_RANDOM` in auxv (exists). | Exploit mitigation. | Design in `docs/src/security/aslr.md`. |
| **Security: Stack canaries** | None in kernel. Userspace libc has none. | Per-thread kernel stack canaries, userspace `__stack_chk_guard` initialised by kernel at execve, `-fstack-protector-strong` in build. | Buffer overflow mitigation. | Design in `docs/src/security/stack-canaries.md`. |
| **Security: Hardened allocator** | `kmalloc`/`slab` exist but no guard regions, no red zones, no quarantine. | Guard pages around allocations, red zones, use-after-free quarantine, freelist randomisation, per-CPU cache poisoning checks. | Heap exploitation mitigation. | Design in `docs/src/security/hardened-allocator.md`. |
| **Security: Namespace isolation** | None. | `CLONE_NEWNS` (mount), `CLONE_NEWPID`, `CLONE_NEWNET`, `CLONE_NEWUTS`, `CLONE_NEWIPC`, `CLONE_NEWUSER`, `CLONE_NEWCGROUP`. `unshare(2)`, `setns(2)`. | Container runtimes, sandboxing. | Design in `docs/src/security/namespaces.md`. |
| **Device management: More and newer drivers** | PCI enumeration, a virtio layer and virtio-blk. Everything else is for old PC hardware: PIT and PIC, PS/2 keyboard and mouse, ATA PIO, Sound Blaster 16, VGA/VBE framebuffer, 16550 serial. | Somewhat more modern counterparts: AHCI and NVMe for ATA PIO; xHCI with USB keyboard, mouse and storage for PS/2; Intel HDA and virtio-snd for the SB16; APIC timer or HPET for the PIT, I/O APIC and MSI for the PIC; virtio-gpu; e1000 and virtio-net. Interrupts of PCI devices come first (local APIC, MSI and MSI-X), because most of these need them. The configuration space of PCI Express beyond 256 bytes needs ACPI (`MCFG`). | Runs on current machines, and is faster in QEMU. | Keep the old drivers for compatibility. Once there are kernel modules, they become modules that are disabled by default. |
| **Device management: Hybrid driver architecture** | All drivers in kernel (serial, PS/2, ATA, SB16, framebuffer). | Kernel-space minimal core drivers + userspace drivers for most functionality. Shared memory + event-based communication. | Failure containment, privilege separation. | Design in `docs/src/drivers/hybrid-architecture.md` and `userspace-drivers.md`. |
| **Device management: Display system** | Framebuffer console (text + basic graphics via `gfx_info`/`gfx_present` syscalls). | GPU abstraction layer (DRM/KMS-like), multiple framebuffers, hardware acceleration, vsync, modesetting. | GUI programs, Wayland/X11 compositors. | Design in `docs/src/drivers/display-driver.md`. |
| **Device management: Hotplug & lazy activation** | Devices probed at boot, always active. | PCI/USB hotplug, udev-like event daemon, driver probe on demand, driver unload when unused. | Laptops, USB devices, dynamic hardware. | Design in `docs/src/drivers/hotplug.md` and `driver-isolation.md`. |
| **Init system** | A shell in `src/userspace/init/init.c` that runs programs from `PATH`. | Service unit files (`/etc/init/*.unit`), dependency DAG, parallel startup, restart policies, control socket (`epoll`), runlevels/targets, graceful shutdown sequence. | Production OS needs managed services. | Design in `docs/src/userspace/init-system.md`. |
| **Kernel tracing & observability** | `klog` with severity levels, serial output. | `ftrace`-like function tracer, tracepoints, `perf`-compatible PMU counters, `sys_perf_event_open`, kprobes/uprobes, LTTng-compatible userspace tracepoints. | Debugging, profiling, production monitoring. | Design in `docs/src/debugging/kernel-tracing.md`, `event-logging.md`, `performance-counters.md`, `profiling.md`. |
| **Filesystem: ext4** | FrFS (read-write, no journal, 4 MiB files). | ext4-compatible implementation: extents, journaling, inline data, delayed allocation, metadata checksums. | Spec's primary filesystem. | Design in `docs/src/filesystem/ext4-overview.md`, `ext4-extents.md`, `ext4-journaling.md`. |
| **Filesystem: mount syscall & hierarchy** | `/`, `/tmp` and `/dev` are mounted at boot, and nothing else can be. | `sys_mount`, `sys_umount`, `sys_pivot_root`, mount propagation (shared/slave/private/unbindable), `/proc` and `/sys`. | Standard Linux filesystem hierarchy. | Design in `docs/src/filesystem/mount-system.md`. |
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
| **Syscalls: Missing memory ops** | The common calls. `uapi/syscall.h` has the list. | `munlock`, `mlockall`/`munlockall`, `msync`, `mincore`, `madvise` (full), `pkey_mprotect`/`pkey_alloc`/`pkey_free`, `userfaultfd`, `membarrier`, `process_vm_readv`/`process_vm_writev`, `remap_file_pages`. | Advanced memory management. | Numbers reserved in `uapi/syscall.h`. |

## P3: Spec compliance & polish

Items from the spec (prompt.txt) that are not yet addressed.

| Feature | What exists now | What to add | Notes |
| :-- | :-- | :-- | :-- |
| **Bootloader: Multiboot2 compliance** | Stage 1 (MBR) and Stage 2 (into long mode) exist. | Multiboot2 header, module loading, memory map tags, framebuffer tag, ACPI RSDP tag, ELF sections tag. | `docs/src/bootloader/multiboot.md`. |
| **Bootloader: Serial early output** | Serial driver exists, used by kernel. | Early serial output from bootloader (before kernel), structured logging with severity. | `docs/src/bootloader/serial-output.md`. |
| **Bootloader: Kernel handoff** | Basic handoff via registers. | Structured handoff: memory map, framebuffer info, ACPI tables, kernel command line, initrd location, boot module list. | `docs/src/bootloader/kernel-handoff.md`. |
| **Kernel: Panic diagnostic dump** | Panic prints registers and backtrace. | Full diagnostic dump: memory map, task list, runqueue state, lock holder list, last N log entries, register state for all CPUs. | `docs/src/kernel/panic-system.md`. |
| **Kernel: Early boot diagnostics** | Serial output works. | Structured early boot log with timestamps, subsystem init status, hardware detection results. | `docs/src/kernel/early-boot.md`. |
| **Kernel: Logging system** | `klog` with DEBUG..FATAL levels, per-subsystem tags. | Persistent log buffer (readable via `/dev/klog` or syscall), log rotation, userspace syslog daemon integration, structured logging (key-value pairs). | `docs/src/kernel/logging.md`. |
| **Userspace: GUI program** | `triangle`, `paint`, `paint_gui`, `tetris`, `snake`, `ansi` demos exist. | A real GUI application (e.g., terminal emulator, file manager, or simple window manager) using the graphics syscalls. | Spec asks for "userspace GUI program". |
| **Userspace: Shell** | Init has a line editor and runs programs from `PATH`; it has job control (`^C`, `^Z`, `&`, `jobs`, `fg`, `bg`), and `cd` and `exit` are builtins. | Full POSIX shell: pipelines, redirection, functions, variables, builtins (`cd`, `export`, `unset`, `read`, `wait`, `trap`, `exec`, `eval`, `source`). | `docs/src/userspace/shell.md`. |
| **Userspace: Dynamic linker** | Static linking only. | `ld.so` for ELF shared objects, `dlopen`/`dlclose`/`dlsym`/`dladdr`, RPATH/RUNPATH, `LD_LIBRARY_PATH`, symbol versioning. | `docs/src/userspace/dynamic-linker.md`. |
| **Userspace: Coreutils completeness** | `hello`, `paint`, `snake`, `tetris`, `triangle`, `ansi`, `uname`, `pwd`, `cp`, `ls`, `strlen`, `date`, `rm`, `uptime`, `help`, `tail`, `true`, `false`, `time`, `clear`, `whoami`, `touch`, `mkdir`, `echo`, `sleep`, `env`, `cat`, `lscpu`, `head`, `mem`. | Missing: `mv`, `ln`, `chmod`, `chown`, `chgrp`, `find`, `grep`, `sed`, `awk`, `tar`, `gzip`, `ps`, `top`, `kill`, `df`, `du`, `mount`, `umount`, `dd`, `md5sum`, `sha256sum`, `which`, `basename`, `dirname`, `readlink`, `stat`, `file`, `wc`, `sort`, `uniq`, `cut`, `tr`, `tee`, `xargs`, `nohup`, `setsid`, `timeout`, `stty`, `tput`, `reset`, `script`, `logger`, `dmesg`, `sysctl`. | Many need missing syscalls first. |
| **C library: POSIX completeness** | Partial: stdio, malloc, string, time, signal, pthread (stub), termios, poll, dirent, syscall, unistd, stdlib, assert, ctype, getopt, libgen, audio, sound, gfx, resource, sysinfo, scanf, printf, time_fmt, malloc_fork, utf8. | Missing: `regex`, `glob`, `fnmatch`, `wordexp`, `ftw`, `nftw`, `getopt_long`, `argp`, `crypt`, `getpass`, `ttyname`, `isatty`, `ctermid`, `getlogin`, `getpwnam`/`getpwuid`/`getgrnam`/`getgrgid` (need user DB), `syslog`, `openlog`/`closelog`, `setlogmask`, `tmpfile`/`tmpnam`/`mkstemp`/`mkdtemp`, `popen`/`pclose`, `fmemopen`/`open_memstream`, `dprintf`/`vdprintf`, `asprintf`/`vasprintf`, `getline`/`getdelim`, `fopencookie`, `funopen`, `iconv`, `nl_langinfo`, `setlocale`/`localeconv`, `strftime_l`, `wcsftime`, `mbrtowc`/`wcrtomb`, `mbsrtowcs`/`wcsrtombs`, `pthread` full API, `sem_*`/`pthread_rwlock_*`/`pthread_spin_*`/`pthread_barrier_*`, `aio_*`, `mq_*`, `timer_*`, `clock_*`, `sched_*`, `cpu_*`. | `docs/src/userspace/libc.md` and `libc-threading.md`. |
| **Documentation** | Design docs in `docs/src/` published via GitHub Pages. | Keep docs in sync with implementation. Fix syscall numbers in `docs/src/syscalls/*.md` to match `uapi/syscall.h`. | Known doc error: syscall numbers in docs don't match header. |

## Performance (low priority)

Known slow spots, the most important first.

Kernel:

- **Disk I/O stops everything else on its CPU.** The VFS is under one spinlock and the disk drivers poll with preemption off. Needs I/O by interrupt (MSI-X) and a lock that can sleep.
- **`^C` takes about 1.3 s to stop a CPU-bound program.** The cause is not known yet.
- **Large directories are slow.** The cached names of a directory are a list that is searched one by one. Needs a hash table.
- **Caches never shrink.** Names and inodes stay in memory forever, and there is no shared page cache (see the cache row in P1).
- **IDE is slow:** about 509 µs for a 4 KiB read, against 12 µs on virtio. Matters on real hardware until there is AHCI or NVMe.
- **Timers have a resolution of 10 ms,** and more than one CPU is untested.

Tests and tooling:

- **`make check` runs its parts one after another.** In parallel they take about 20 s.
- **`shell-smoke` takes about 11 s,** partly fixed sleeps. Wait for the output instead, which is also less flaky.
- **CI takes about 1m40s:** about 25 s are runtime tests under emulation, and installing packages is a noticeable part.
- **The ext4 stress test is not in `make check`,** because it may take minutes at full size.

**Recommendation:** Tackle in order: **Ext4 → Live access from the host → VFS layer → Page cache → Networking → Security → Module system → Init system → GUI/Shell**.
