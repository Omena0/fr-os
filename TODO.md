# TODO

What Fr OS needs in order to run real programs, the most important first.

`[x]` is there already, `[ ]` is still to do. A feature goes away when all of it is done.

## P1: Next

In this order, except that the programs can be improved at any time.

- [ ] **A shell from elsewhere**
  - [ ] Build programs from outside the tree with Fr Libc
  - [ ] `dash`
    - [ ] Builds
    - [ ] Runs scripts, and is usable at the prompt
    - [ ] Fix what it reveals
  - [ ] `zsh`, later
    - [ ] Wide characters and locales in the libc
  - [ ] `xsave` in the context switch, for programs that find AVX with `cpuid`

- [ ] **Better programs** ([docs](docs/src/userspace/programs.md))
  - [x] Options from a table, with `args.h`
  - [x] Comparison with GNU, in `make tool-cases`
  - [x] Programs for files and text
  - [ ] `args.h` in the rest
    - [ ] `df`, `free`, `ps`
    - [ ] `mount`, `umount`
    - [ ] `insmod`, `rmmod`, `lsmod`, `modinfo`
    - [ ] Those in `accounts/`
  - [ ] New ones
    - [ ] `sed`
    - [ ] `less`
    - [ ] `diff`
    - [ ] `stty`
    - [ ] `dmesg`
    - [ ] `nohup`
    - [ ] `sha256sum`
  - [ ] Processor time in `time` (needs "CPU time" in P2)

- [ ] **Benchmarks** ([docs](docs/src/architecture/performance-mandate.md))
  - [ ] Programs that run on Fr OS and on Linux
    - [ ] System calls and context switches
    - [ ] Pipes
    - [ ] `fork` and `exec`
    - [ ] Page faults and memory
    - [ ] Files
  - [ ] Linux in the same kind of virtual machine
  - [ ] A script that runs both, and compares

## P2: For more complex programs

Needed for bigger software, but a lot works without it.

### Processes and threads

- [ ] **Threads**
  - [x] Private TLS, create and join, mutexes, condition variables
  - [ ] Detached threads
  - [ ] Cancellation
  - [ ] Robust futexes
  - [ ] `pthread_once`, thread-specific keys
  - [ ] Read-write locks, spinlocks, barriers, semaphores
  - [ ] `pthread_setname_np`

- [ ] **Signals**
  - [x] Sessions, process groups, job control
  - [ ] A real `ucontext_t` for handlers, which is all zero now

- [ ] **System calls for processes**
  - [x] `prctl`, and those for users and groups
  - [ ] `setfsuid`, `setfsgid`
  - [ ] `clone3`
  - [ ] `pidfd_open`, `pidfd_getfd`, `pidfd_send_signal`

- [ ] **Resource limits**
  - [x] `getrlimit` and `setrlimit` store them
  - [ ] Enforce them
    - [ ] Files: `NOFILE`, `FSIZE`
    - [ ] Memory: `AS`, `DATA`, `STACK`, `RSS`, `MEMLOCK`
    - [ ] Processes: `NPROC`, `CPU`, `CORE`, `SIGPENDING`, `MSGQUEUE`
    - [ ] Scheduling: `NICE`, `RTPRIO`, `RTTIME`

- [ ] **Time**
  - [x] Clocks and timers, in steps of 10 ms
  - [ ] High-resolution timers
  - [ ] CPU time of each thread and process
    - [ ] `CLOCK_PROCESS_CPUTIME_ID`, which answers with the uptime now
    - [ ] `CLOCK_THREAD_CPUTIME_ID`
    - [ ] `getrusage`, `times`
    - [ ] `ITIMER_VIRTUAL`, `ITIMER_PROF`
  - [ ] `SIGEV_THREAD`
  - [ ] Setting the clock: `clock_settime` (for `date -s`), `adjtimex`

- [ ] **Scheduler** ([docs](docs/src/syscalls/scheduling-syscalls.md))
  - [x] Queues for deadlines, real time, 8 normal levels and idle
  - [x] `sched_yield`, `getcpu`
  - [ ] System calls to choose
    - [ ] `sched_setscheduler`, `sched_setparam`, and those that read them
    - [ ] `sched_setattr`, `sched_getattr`, for `SCHED_DEADLINE`
    - [ ] `sched_setaffinity`, `sched_getaffinity`
    - [ ] `sched_rr_get_interval`
  - [ ] Priority inheritance for futexes
  - [ ] Several processors
    - [x] A run queue for each, and a list for moving tasks
    - [ ] Start the second one (needs ACPI `MADT`)
    - [ ] Placement that thinks of the caches
    - [ ] Work stealing
    - [ ] Cores of different speed

### Memory

- [ ] **Advanced memory**
  - [x] `mmap` and its relatives, for memory and files, with copy-on-write
  - [ ] The rest of `madvise`, such as `MADV_FREE`
  - [ ] `mlockall`, `munlockall`, `mincore`
  - [ ] Huge pages (`MAP_HUGETLB`)
  - [ ] Under pressure
    - [ ] Reclaim pages
    - [ ] Compaction
    - [ ] A policy for overcommitting
  - [ ] `membarrier`, `userfaultfd`, `process_vm_readv`, `process_vm_writev`
  - [ ] Protection keys: `pkey_alloc`, `pkey_free`, `pkey_mprotect`
  - [ ] NUMA policies

### Communication

- [ ] **Networking** ([docs](docs/src/networking/overview.md))
  - [ ] Drivers: virtio-net, e1000
  - [ ] Loopback
  - [ ] Protocols
    - [ ] Ethernet, ARP
    - [ ] IPv4, ICMP
    - [ ] UDP
    - [ ] TCP
    - [ ] DHCP and DNS, in userspace
  - [ ] System calls
    - [ ] `socket`, `bind`, `connect`, `listen`, `accept`, `accept4`, `shutdown`
    - [ ] `send`, `sendto`, `sendmsg`, `recv`, `recvfrom`, `recvmsg`
    - [ ] `getsockopt`, `setsockopt`, `getsockname`, `getpeername`
    - [ ] `socketpair`, and local sockets
    - [ ] `sendmmsg`, `recvmmsg`

- [ ] **Named pipes and device nodes**
  - [ ] `mknod`, `mkfifo`
  - [ ] Opening a pipe by name
    - [ ] ramfs
    - [ ] ext4
    - [ ] 9P
  - [ ] `cp -r` of special files

- [ ] **Other IPC** ([docs](docs/src/syscalls/ipc-syscalls.md))
  - [x] Pipes, futexes, `eventfd`, `signalfd`, `timerfd`, `epoll`
  - [ ] `inotify`
  - [ ] System V
    - [ ] Message queues
    - [ ] Semaphores
    - [ ] Shared memory
  - [ ] POSIX message queues
  - [ ] `splice`, `vmsplice`

### Files

- [ ] **ext4** ([docs](docs/src/filesystem/ext4-overview.md))
  - [x] Reads and writes what `mkfs.ext4` makes by default
  - [ ] Delayed allocation, for faster appending
  - [ ] Inline data, for small files
  - [ ] System calls for extended attributes
  - [ ] Files without extents, of volumes that were once ext3

- [ ] **Sharing with the host** ([docs](docs/src/filesystem/host-share.md))
  - [x] 9P, without a cache
  - [ ] virtio-fs, which needs `virtiofsd` on the host
    - [ ] A FUSE client
    - [ ] A cache that the host can invalidate
    - [ ] `mmap` of shared files

- [ ] **Hierarchy and mounts** ([docs](docs/src/filesystem/mount-system.md))
  - [x] `mount` and `umount2`, with bind, move and remount
  - [ ] `/proc`
    - [x] Processes and the system
    - [ ] `net/`, `sys/`
    - [ ] Files that can be written
  - [ ] `/sys`
  - [ ] `pivot_root`
  - [ ] Propagation: shared, slave, unbindable

### Shell and system

- [ ] **Shell: the rest** ([docs](docs/src/userspace/shell.md))
  - [x] POSIX, and much of bash and zsh
  - [ ] Arrays
  - [ ] `=~`
  - [ ] `<(command)` (needs named pipes, or `/dev/fd`)
  - [ ] `select`, `fc`
  - [ ] `ulimit` (needs limits that are enforced)
  - [ ] `times` (needs CPU time)

- [ ] **Init system** ([docs](docs/src/userspace/init-system.md))
  - [x] The command of `init=`, and logging in on the console
  - [ ] Services
    - [ ] Unit files, `/etc/init/*.unit`
    - [ ] Dependencies, and starting in parallel
    - [ ] Restart policies
    - [ ] Targets
  - [ ] A control socket
  - [ ] An orderly shutdown

- [ ] **Modules** ([docs](docs/src/kernel/module-system.md))
  - [x] Loading, removing, parameters, dependencies
  - [ ] Signatures, so that only what was built here gets in

### Devices

- [ ] **More and newer drivers**
  - [x] PCI with MSI, MSI-X and lines, local and I/O APIC
  - [x] virtio-blk, virtio-gpu
  - [ ] ACPI tables
    - [ ] `MCFG`: the configuration space of PCI Express beyond 256 bytes
    - [ ] `MADT`: more processors, and lines that are connected differently
  - [ ] Disks
    - [x] NVMe, AHCI, USB
    - [ ] Interrupts, not polling
    - [ ] More than one request at a time
    - [ ] The root filesystem on a USB disk
  - [ ] Intel HDA
    - [x] Playing
    - [ ] Volume
    - [ ] Recording
    - [ ] Jacks
  - [ ] Old drivers as modules, once something newer does their work
    - [x] `ata`, `sb16`, `ps2`
    - [ ] The others, such as the 16550 serial port

- [ ] **Displays** ([docs](docs/src/drivers/display-driver.md))
  - [x] Changing sizes, virtio-gpu, the framebuffer of the BIOS
  - [ ] Modes that programs choose
  - [ ] Several screens
  - [ ] Page flipping with vsync
  - [ ] Drivers for the cards of the real machines
  - [ ] Hardware acceleration

- [ ] **Hotplug** ([docs](docs/src/drivers/hotplug.md))
  - [x] USB, with drivers that are loaded when needed
  - [ ] PCI
  - [ ] Unload drivers that nobody uses
  - [ ] A daemon for events, such as udev

- [ ] **Drivers in userspace** ([docs](docs/src/drivers/hybrid-architecture.md))
  - [ ] Access to devices and interrupts from a process
  - [ ] Shared memory and events between driver and kernel
  - [ ] Move drivers there

### Security

- [ ] **Capabilities** ([docs](docs/src/security/capabilities.md))
  - [x] `capable()` is asked everywhere, and true for root
  - [ ] Single capabilities for a process
  - [ ] `capget`, `capset`
  - [ ] Capabilities of files (needs extended attributes)

- [ ] **Filtering system calls** ([docs](docs/src/security/syscall-filtering.md))
  - [ ] BPF programs
  - [ ] `seccomp`

- [ ] **Random addresses** ([docs](docs/src/security/aslr.md))
  - [x] `AT_RANDOM`
  - [ ] Stack, heap and `mmap`
  - [ ] Programs that can be loaded anywhere (PIE)
  - [ ] The kernel

- [ ] **Stack canaries** ([docs](docs/src/security/stack-canaries.md))
  - [x] A random value in each program
  - [ ] `-fstack-protector-strong` for programs
  - [ ] The same for the kernel, with a value for each thread

- [ ] **Hardened allocator** ([docs](docs/src/security/hardened-allocator.md))
  - [ ] Guard pages
  - [ ] Red zones
  - [ ] Quarantine for freed memory
  - [ ] Free lists in random order

- [ ] **Namespaces** ([docs](docs/src/security/namespaces.md))
  - [ ] `unshare`, `setns`
  - [ ] Mounts
  - [ ] Processes
  - [ ] Users
  - [ ] Network
  - [ ] Host name, IPC, cgroups

### Maintenance

- [ ] **Split large files**, so that each has one subject
  - [ ] `src/kernel/sched/sched.c` (1800 lines)
  - [ ] `src/boot/stage2.c` (1800)
  - [ ] `src/kernel/fs/frfs.c` (1600)
  - [ ] `src/kernel/proc/signal.c` (1400)
  - [ ] `src/kernel/mm/pmm.c` (1300)
  - [ ] `src/kernel/drivers/usb/xhci.c` (1200)
  - [ ] Tests: `test_process_syscalls.c`, `test_file_syscalls.c`, `boot_smoke.py`
  - [ ] `src/userspace/tetris/tetris.c` (1200)
  - [ ] Let the Makefile find sources in subfolders of `src/libc/src`

- [ ] **Tracing** ([docs](docs/src/debugging/kernel-tracing.md))
  - [x] `klog` with levels
  - [ ] Tracepoints
  - [ ] A function tracer
  - [ ] Performance counters, and `perf_event_open`
  - [ ] kprobes, uprobes

## P3: The spec, and polish

From `prompt.txt`, and not done yet.

- [ ] **Bootloader**
  - [x] Stage 1 and stage 2, into long mode
  - [x] A structure for the kernel, with memory map, framebuffer and ACPI pointer
  - [ ] Early serial output ([docs](docs/src/bootloader/serial-output.md))
  - [ ] Multiboot2 ([docs](docs/src/bootloader/multiboot.md))
    - [ ] Header
    - [ ] Tags: memory map, framebuffer, ACPI, ELF sections
    - [ ] Modules

- [ ] **Logging** ([docs](docs/src/kernel/logging.md))
  - [x] Levels, and a name for each subsystem
  - [ ] The last entries in the report of a panic
  - [ ] Reading it from userspace, for `dmesg`
  - [ ] A syslog daemon, with rotation
  - [ ] Key-value pairs
  - [ ] An early boot log with times and what hardware was found ([docs](docs/src/kernel/early-boot.md))

- [ ] **A real GUI program**
  - [x] Demos: `paint`, `tetris`, `snake`, `triangle`
  - [ ] A terminal emulator, a file manager or a window manager

- [ ] **Dynamic linker** ([docs](docs/src/userspace/dynamic-linker.md))
  - [ ] `ld.so` for shared objects
  - [ ] `dlopen`, `dlsym`, `dlclose`, `dladdr`
  - [ ] `RPATH`, `RUNPATH`, `LD_LIBRARY_PATH`
  - [ ] Versions of symbols

- [ ] **More programs**
  - [ ] `awk`
  - [ ] `tar`, `gzip`
  - [ ] `top`
  - [ ] `dd`, `file`
  - [ ] `setsid`, `script`, `logger`, `sysctl`
  - [ ] `tput`, `reset`

- [ ] **The rest of the C library** ([docs](docs/src/userspace/libc.md))
  - [ ] Streams: `fmemopen`, `open_memstream`, `dprintf`, `tmpfile`, `fopencookie`
  - [ ] Wide characters
    - [x] `wctype.h`
    - [ ] `mbrtowc`, `wcrtomb`, `mbsrtowcs`, `wcsrtombs`, `wcwidth`
    - [ ] `wcsftime`
  - [ ] Locales: `setlocale`, `localeconv`, `nl_langinfo`, `iconv`
  - [ ] Times: `strptime`, `timegm`
  - [ ] Processes: `posix_spawn`, `wordexp`
  - [ ] Users: `getlogin`
  - [ ] `syslog`
  - [ ] `aio_*`
  - [ ] `argp`

- [ ] **Documentation**
  - [x] Published, with a check of its links
  - [ ] The numbers in `docs/src/syscalls/*.md`, which are not those of `uapi/syscall.h`

## Performance

Low priority for now, the most important first.

- [ ] **Kernel**
  - [ ] Disk I/O stops everything else on its CPU
    - [ ] I/O by interrupt
    - [ ] A lock for the VFS that can sleep
  - [ ] `^C` takes about 1.3 s to stop a program that only computes. The cause is not known yet
- [ ] **Tests and tools**
  - [ ] Run the parts of `make check` in parallel, which takes about 30 s
  - [ ] Wait for output in `shell-smoke` and not for fixed times
  - [ ] CI: the runtime tests under emulation, and installing packages
