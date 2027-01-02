# AGENTS.md - Fr OS

Read this before touching the tree. `STATE.md` is older history from earlier
sessions; its hardware facts and environment traps still hold (summarised below),
but its status and ownership sections are stale. For current status, read
`TODO.md` and `git log`. Update: `STATE.md` has been deprecated and deleted
in favor of this very document.

Please **DO** update this file if there is anything helpful you feel like
you would've wanted to know when you started on this tree. And dont just
append to the file, edit it properly. Don't let it get cluttered.

## What this is

Fr OS is an x86-64 OS for QEMU, written from scratch in C11 and x86-64 assembly.
The project has six named parts; the names are macros in `src/include/version.h`:

| Name | Where | What |
|---|---|---|
| Fr OS | - | The project |
| Fr Core | `src/kernel` | The kernel. Its banner and panics say Fr Core, not Fr OS |
| Fr Boot | `src/boot` | Stage 1 (MBR) and stage 2 (into long mode) |
| Fr Libc | `src/libc` | C runtime shared by userland |
| Fr Init | `src/userspace/init` | First process; runs `login` on the console, again and again |
| Fr Userland | `src/userspace/*` | The shell (`sh`), `accounts/` (login, su, ...), coreutils, games, paint, triangle, ansi |

- `prompt.txt` is the original, aspirational spec. It is not a description of
  current state. Do not edit it.
- `TODO.md` is the working list of missing features, as nested checklists in priority order
  (P1, P2, P3). It is the source of truth for what to build next.
- `changelog.md` lists the changes in each version. See "Versions and releases".
- `docs/src/` holds the design docs (published by `.github/workflows/pages.yml` with fr-docs).
  A new page needs an entry in the sidebar, in `docs/config.json`; `make docs-check` tells.
  The spec asks for documentation under `docs/`.
- **Known doc error:** except in `file-syscalls.md`, the syscall numbers in
  `docs/src/syscalls/*.md` do not match `src/include/uapi/syscall.h`. The header is what the kernel dispatches.
  Trust the header and fix the doc when you touch it.

## Repo map

- `src/include/uapi/` - the userspace ABI, shared by kernel and libc:
  `syscall.h` (numbers and structs), `signal.h`, `sysinfo.h`, `errno.h`, ...
- `src/kernel/` - `arch/` (asm entry, IDT, GDT), `syscalls/` (the dispatch table
  and the handlers, one file for each subject), `proc/` (process, fd, signals),
  `sched/` (scheduler, tasks, wait queues), `time/` (clocks, timers), `mm/` (pmm, vmm, kmalloc, address spaces, page faults),
  `tty/` (terminals, line discipline, sessions), `console/` (screen output), `input/` (what keys and mice mean), `fs/` (VFS and page cache, block cache for metadata, `ext4/`, `9p/`, FrFS, ramfs, devfs, `proc/`, pipes), `drivers/` (`pci/`, `video/` (displays),
  `virtio/`, `block/`, `sound/`, `usb/` and single files), `module/` (the loader of `.ko` files), `core/` (klog, panic, kprintf), `include/` (kernel headers),
  `link.ld` (image layout and budget).
- `filesystem/` is the root filesystem source tree, packed into an ext4 volume by
  `tools/mkext4.py` (or with `make FS_TYPE=frfs` into FrFS by `tools/mkfs.py`),
  `build/fs.img`, and attached as a virtio disk (`FS_BUS=nvme`, `ahci` or `ide` for others). The guest writes to
  that image, and it keeps the changes until `make` repacks it because a program
  or a file under `filesystem/` changed; put anything worth keeping in
  `filesystem/`. The build installs
  its programs into `filesystem/bin/`; files added there by hand are packed and
  never deleted. Files that are not simply root's are in `tools/permissions.txt`.
- `src/libc/src/*.c` and the files in its directories, such as `thread/`, are collected automatically; public headers are in
  `src/libc/include/`.
- `src/userspace/<name>/` - userland programs, packed into the initrd by
  `tools/initrd.py` and installed in `filesystem/bin/`. Each `.c` file under a
  directory (except `src/userspace/init/`) that has a `main` is a program, named
  after the file: `paint/paint_gui.c` builds `paint_gui`. One without is a library
  for that directory: it is compiled and linked into every program there. Adding a
  file is enough; the Makefile generates the link rules and both program lists.
- `host/` is `/host` in the running OS (QEMU's 9P server), and git ignores what is in
  it. To try a program without a reboot, copy it there and run `/host/prog`. With
  `FS_BUS=9p ./run.sh` the whole root is the directory `filesystem/`. See
  `docs/src/filesystem/host-share.md`.
- `ports/` - recipes for programs from elsewhere (bash, dash, lua), which `tools/port.py build NAME`
  downloads, compiles with `tools/fr-cc` and installs in `filesystem/`. See
  `docs/src/userspace/ports.md`.
- `tests/runtime/framework/` - in-OS test framework. Suites are in
  `tests/runtime/kernel/*.c` and `tests/runtime/init/`.
- `tests/*.py`, `tests/*.sh`, `tests/*.c` - host-side harnesses: `boot_smoke.py`
  (boots the image and asserts milestones), context-switch harness.
- `tools/` - `initrd.py`, `disk.py`, `verify_isa.py` (ISA gate: kernel must be
  GPR-only), `ownership.py` (file claims), `release.py` (versions and release notes), `detect_kbd_layout.sh`, `psf2c.py`,
  `bin2c.py`.
- `run.sh` - interactive QEMU launcher.
- Generated and junk files: `build/` is gitignored. **18 generated or backup
  files are tracked in git** (`*.c.d`, `*.S.d`, `*.bak`, `*.debug`, for example
  `src/libc/src/crt1.c.d`, `tests/runtime/framework/test_runner.c.debug`). Never
  add new ones, and never stage them. Cleaning them up is its own commit, and
  only when asked.

## Build, run, test

```
make            # build/os.img and build/fs.img
make kernel     # kernel ELF only (with debug info; the images get a stripped .boot)
make run        # boot interactively under QEMU (or ./run.sh)
make clean      # remove build/
make check      # the full gate; see below
make dist       # build/fr-os-<version>.tar.xz, the release archive
make help       # every target and the boot-smoke environment variables
make frscript-smoke  # compile frscript's fr-os hello, boot it, run it
```

`./run.sh` positional arguments are kernel command-line words (passed via QEMU
fw_cfg, e.g. `./run.sh loglevel=0 postloglevel=0 init=hello`); the kernel parses
`loglevel=`, `postloglevel=` and `init=`/`autorun=`, and words such as `PS1=x` are
environment variables. See `docs/src/build/run-script.md` for run.sh's environment variables and
behaviour.

`make check` runs, in order: `release-test`, `docs-check`, `verify-isa-test`, `boot-smoke`, `shell-smoke`, `shell-cases`, `libc-cases`, `tool-cases`, `host-share`,
`mount-disks`, `machine-smoke`, `display-smoke`, `input-smoke`, `usb-disks`, `partitions`, `accounts`, `sound-smoke`, `panic-smoke`, `test-harnesses` and `test-runtime`, and finishes with `all checks passed`. It is the gate. Before
you claim a kernel change works, run it and read the output.

- `.github/workflows/test.yml` runs `make check` on `ubuntu-latest` on pushes to
  `main` and on pull requests. The runners have no `/dev/kvm`, so everything runs
  under emulation there (`BOOT_SMOKE_ALLOW_TCG=1`), and slower.

- `test-runtime` boots the OS with `build/test-runner` as the initrd program.
  The suites print `=== Suite ... ===` and a `Tests:` summary on the console.
- **Per-test `[FAIL]` lines are not in `make check` output.** They are in the
  serial log the harness writes: `build/boot-smoke/serial-<pid>.log`. Grep there
  first when a suite reports failures.
- `boot-smoke` needs `/dev/kvm`. Without it the harness can skip (exit 77).
  Skips are reported as `check: the boot smoke test was SKIPPED`. A green
  `make check` with a SKIPPED line did not exercise the boot path. Set
  `BOOT_SMOKE_ALLOW_TCG=1` to run under emulation.
- The test targets boot a scratch copy of `build/fs.img`, and `shell-smoke` a FrFS
  volume. `test-runtime` and `shell-smoke` then run `tools/fsck_image.py` on it, so leaked
  blocks or wrong link counts fail them even when every case passes.
  `python3 tools/fsck_image.py IMAGE` checks any ext4 or FrFS image.
- `make fs-stress` puts the ext4 driver under stress, with crashes and power failures
  (`tests/fs_stress.py`). Run it after any change in `src/kernel/fs/ext4/`, `buffer.c`, `pagecache.c` or a
  disk driver: 20 s with KVM. `tests/fs_stress.py --bus nvme` or `ahci` uses another driver. It is not in `make check`; CI runs a smaller one.
- `make shell-smoke` types at the shell prompt over the serial port and checks job
  control. `tests/shell_smoke.py` is the place for tests that need somebody who types. Harnesses
  boot with the prompt `boot_smoke.PROMPT`, not the one of the user.
- `make shell-cases` compares the shell with bash, on the scripts in `tests/shell_cases.txt`. The
  first half runs on the host with sanitizers: `python3 tests/shell_cases.py`, 5 s, no build.
- `DISKS=a.img:b.img` gives `run.sh` more disks; `tests/mount_disks.py` uses it.
- `python3 tests/boot_smoke.py --self-test` tests the boot-log classifier.
- `make frscript-smoke` builds `examples/fr-os/hello.fr` with the frscript
  compiler (a separate checkout, `FRSCRIPT_DIR`, default `../frscript`), checks
  it with the user ISA gate, and boots it with `--run-command frhello`. It is
  not part of `make check` because frscript is external. `--run-command` works
  for any program that exits; `triangle` is the exception, which waits for its
  frame marker.
- `make libc-cases` compares the libc with glibc on random arguments, on the host with sanitizers
  (`tests/libc/*.c`, 10 s, no build; `--seed N --rounds 10` for more). A new function goes there.
- `make tool-cases` compares the coreutils with those of GNU on `tests/tool_cases.txt`. Programs read
  their options with `args.h` (`docs/src/userspace/programs.md`), and not by hand.
- `make ports-test` builds bash, dash and Lua with the present libc and runs `ports/*/test` in the guest
  (1 min, needs the network once). Not in `make check`; CI has a job for it.
- `make bench` compares the speed with that of Linux in the same kind of VM (1 min, needs KVM).
- There is no separate lint or typecheck target. Compiler flags include
  `-Wall -Wextra -Werror=implicit-function-declaration -Werror=return-type`,
  so the build is the typecheck.

### Build and scratch environment

- **Clean build before you measure anything.** Make cannot see some header
  dependencies (mtime rewinds from tar or rsync), so stale objects happen. Use
  `make clean && make -j8`.
- When other agents share the tree, serialise builds:
  `flock /tmp/fr-build.lock make clean && flock /tmp/fr-build.lock make -j8`.
- Scratch directories: `TMPDIR` and `FR_TMPDIR` select them. If both are unset,
  the harnesses use `build/tmp`. Do not point them at a small `/tmp`. A full
  filesystem gives a 0-byte serial log and a zero exit code, which reads as a
  healthy guest.
- `KBD_LAYOUT` (`fi` or `us`) is chosen at build time from the host keymap
  (`tools/detect_kbd_layout.sh`). Override with `make KBD_LAYOUT=us`. Changing it
  rebuilds everything.

### QEMU and debugging traps

- Always stop QEMU with `timeout -s TERM`. `SIGKILL` loses the serial buffer and
  truncates the log.
- The serial chardev syntax has a colon: `-serial chardev:s0`. `chardev=s0`
  gives a 0-byte log and a one-line error that is easy to miss.
- `run.sh` needs `mux=on` for stdin to reach the guest.
- A character that is doubled in a serial log (`prrogram`) is from QEMU, not from the
  guest: `logfile=` repeats a byte each time the reader of the socket is slow. Harnesses
  use `boot_smoke.SerialPort`, which writes the log itself.
- Run gdb and QEMU in one bounded shell command (`qemu ... -S -s & sleep 4; gdb
  ...; kill %1`). Backgrounding them separately gives no output.
- A breakpoint on a standalone symbol does not prove a call did not happen: the
  compiler may have inlined it.
- Print the status byte an interrupt handler reads. Do not infer device state
  from the fact that the IRQ fired.

## Working rules for this repo

- **Commit only when asked.** When the user asks for features, each feature gets
  its own commit. No "misc" commits. Stage explicit paths with `git add <files>`,
  never `git add -A`, because the tree can contain untracked files you did not
  create (for example `.github/workflows/*`).
- Commit subjects are `subsystem: lowercase imperative summary`, for example
  `fd:`, `sys:`, `signal:`, `syscall:`, `console:`, `tests:`, `input:`. The body
  says what the change does, how it works, and what was **not** verified. The one
  exception is a release commit; see "Versions and releases".
- **TODO.md moves with the work.** When a commit implements part of a feature, tick
  its box in the same commit. Remove the feature when all of it is done. Split what is large
  into smaller boxes, and check in the code that something exists before you tick it.
- **changelog.md moves with the work too.** A commit that changes what a user or
  a program can notice adds a bullet under `## Unreleased` in the same commit.
  Write what changed for them, not how; skip refactors, test-only and docs-only
  commits.
- Before you edit a shared file in a multi-agent session, run
  `python3 tools/ownership.py check <file> --agent <name>`. Claim it with `claim`
  and release it with `release` when you finish. Claims expire after 3 hours.
  `view` lists current claims. A stale claim blocks other work, so release yours.
- **Maintain what you touch.** If you find a bug, fix it, in its own commit when it
  is not part of the work at hand. If you edit a file and see bad or outdated code
  or comments in it, clean them up at the same time. Say what you fixed; never do
  it silently.
- Do not hide failures with defaults that avoid the bug. Find the cause.
- Say what you verified and what you did not. "Built" and "booted" and "tested"
  are three different claims.

## Versions and releases

Versions are a major number and one uppercase letter, **not semver**: `0A` is the
first alpha, `1A` the first full version, then `1B`, `1C`, `2A`. The version is
stored only in `KERNEL_VERSION` in `src/include/version.h`.

- **Pushing a commit whose subject starts with `<version> - ` to `main` publishes
  a public release** (`.github/workflows/release.yml`), for example
  `0A - First alpha`. Never use that prefix for anything else. The user allows
  releases without asking when a good amount of features is done: finished
  batches, not half of one, and only when `make check` and CI pass.
- The workflow fails unless `KERNEL_VERSION` equals the version in the subject.
  Its notes come from the `## <version>` section of `changelog.md`, or from
  `## Unreleased` if there is none.
- **Release commits are empty** (`git commit --allow-empty`), so the message
  describes the whole version and not one change. Everything else goes in ordinary
  commits with the usual subject style: before it, one that renames
  `## Unreleased` to the version (`changelog: prepare 0A`); after it, one that adds
  a new `## Unreleased` and sets `KERNEL_VERSION` to the next version. Ask the
  user if it is not clear which version is next.
- `python3 tools/release.py check <version>` and `make dist` try it locally. The
  whole procedure is in `docs/src/build/releases.md`.

## Rules from user

List of rules explicitly specified by the user:

- Do NOT procrastinate by writing half-assed implementations. Writing the full thing now,
  it will be much easier than migrating a bad implementation for a good one later.
- Always consider expandability and maintainability. The full feature scope of the docs
  will be implemented at some point. It will be A LOT easier to create new systems if all
  the existing systems are ready for it.
- Don't be lazy in general. This is a big project, I know. It won't finish itself.
- Take pride in writing beautiful code.
- Broad hardware compatibility is not a priority. It has to work on the user's
  machines, an AMD desktop and an Intel laptop.

## Kernel conventions

**Syscall ABI** (`src/include/uapi/syscall.h`). Numbers are grouped by domain and
never reused: process 0-31, memory 32-63, file 64-127, IPC 128-159, socket
160-199, scheduling 200-231, more about files 232-255, security 256-287. `SYSCALL_MAX` is 288. An unknown
or unimplemented number returns `-ENOSYS` and logs a WARN with the caller's pid.
In the libc, give `__syscallN` every argument that the kernel reads. What is left out is whatever
an earlier call left in the register, so the mistake works most of the time.

To add a syscall:

1. Add the number to `uapi/syscall.h`, and any structs or flags to a uapi header.
2. Write the kernel implementation (in `src/kernel/proc/` or a subsystem file).
3. Add an `sc_*` handler in the file of `src/kernel/syscalls/` that fits, declare
   it in `syscalls.h` there, and enter it in the table in `syscall.c`.
4. Add the libc `sys_*` stub in `src/libc/src/syscall.c` (it uses `__syscallN`
   and `check0`), then the public API in a libc source and its header.
5. Add cases to a suite in `tests/runtime/kernel/`. A new suite also goes in the
   Makefile and in `tests/runtime/framework/test_runner.c`.

**Return values.** The kernel returns `-errno`. libc's `check0` sets errno and
returns -1.

**User pointers.** Never dereference them. Use `copy_from_user` and
`copy_to_user`, which return negative on a fault. Validate every pointer and
argument before you change any state, so a failed copy leaves the task
unchanged.

**Per-task state.** Lives in `struct task` (`src/kernel/include/task.h`) and is
zeroed by `task_alloc`. For each field, decide three things: what `task_alloc`
sets, whether `task_inherit` copies it for fork and clone, and whether `execve`
resets it. The fd table and fd flags follow this pattern. What the
threads of a process share, such as signals, exit and limits (`limits.h`), is in `struct sig_process`
(`signals.h`), guarded by `task_all_lock`. The task with `pid == tgid` stands for
the process, and stays as a zombie until the last thread is gone.

**Image budget.** `KERNEL_MAX_BYTES = 0x1D0000` in `src/kernel/link.ld` is a
link-time assert, not a guideline. Keep roughly 16 KiB of headroom. Do not add
large static per-CPU arrays: allocate what a CPU needs when it is there.

**Work that cannot wait here.** An interrupt handler gives it to a kernel thread with
`worker.h`. All of USB runs in one such thread (`docs/src/drivers/usb.md`). A kernel thread
has no parent, and is freed when its function returns.

**Sleeping and waking.** Wait with a wait queue (`waitqueue.h`, described in
`docs/src/ipc/waiting.md`), not by sleeping in slices. Any task may be woken for a reason it did not wait for, for
example by a child that exits. A blocking call has to check its own condition
again after it wakes, and `signal_interrupted()` without holding a lock: that
handles a stop on the spot, and is true when a signal has to end the call. Then
return `-ERESTARTSYS`, which becomes a restart or `EINTR`, or `-EINTR` if the call
must not be restarted. A blocking call that skips this check also keeps its
process from ending: threads are never torn down from outside. `task_all_lock` is not recursive: while you hold it, do not
call anything that looks a task up (`task_find_by_pid`) or sends a signal with
`signal_send`.

**Time.** `timer.h` calls a function at a time, `ktime_mono_ns()` is the clock, and
`sched_sleep_ns()` sleeps. They are exact to microseconds. The tick (`TICK_HZ`, 100) is for the
scheduler: do not count ticks to measure time.

**Logging.** Use `klog` with a `KLOG_SUBSYSTEM` name per file. Levels run from
DEBUG to FATAL. Do not log from interrupt handlers: a full input ring must not
recurse into the console. For boot-critical messages write to serial directly,
because `klog` buffers.

**Fragile asm.** `src/kernel/arch/syscall_entry.S` and `interrupt_entry.S` depend
on exact frame offsets, which must match `struct syscall_regs` and
`struct interrupt_frame`. Read the header comments before you change either the
asm or the struct. The compiler and the `_Static_assert`s check some of these
offsets, not all of them.

## Hardware and architecture facts (verified in earlier sessions)

- `LRETQ` pops RIP and CS and not RFLAGS. Only `IRET` pops flags.
- Long-mode IDT gates: `0x0E` is an interrupt gate (clears IF), `0x0F` a trap
  gate (does not). There is no size bit.
- A clear U/S bit in any upper-level page-table entry makes the whole
  translation supervisor-only. Every level needs it.
- GDT and TSS descriptors are pinned by `_Static_assert`. Loading a selector into
  GS refreshes the cached descriptor and replaces the hidden base. Do not remove
  that instruction to "fix" a symptom.
- 8042 status bit 2 is the self-test flag, set after POST. Auxiliary (mouse) data
  is bit 5 (`0x20`).
- A keyboard does not say what is printed on its keys. The layouts are in
  `src/kernel/input/keymap.c`, and `keyboard.layout=` chooses one at boot.
- The syscall return path reads the user RSP from the struct, and RIP and RFLAGS
  from stack copies. `ret_to_user` does not restore callee-saved registers, so a
  forked child that resumes compiled C code there gets kernel residue.
- In the kernel the base of GS is `&percpu_data[cpu]`, and in ring 3 that of the program. Every
  entry from and return to ring 3 needs its `SWAPGS`, with interrupts off (`percpu.h`).

## Current gaps (verified on this tree)

- The root filesystem is ext4 on the second disk; `/tmp` is a ramfs, `/dev` a devfs
  (`devfs.h`) and `/proc` a procfs (`procfs.h`). Only whole disks are searched for
  a root; keep it so, as a partition can be the real system of the user. What ext4 cannot do is in `docs/src/filesystem/ext4-overview.md`. Disks are
  virtio-blk, NVMe, AHCI or ATA PIO, and all of them poll. Drivers for old hardware, and FrFS, are modules in
  `filesystem/lib/modules/` (`MODULES` in the Makefile), and `run.sh` passes `modules=` for them.
- All of the VFS runs under one nesting spinlock, `vfs_lock()`, with preemption
  off during disk I/O. A thread ends only on its own way back to user mode,
  so a sleeping lock could replace it.
- Sockets: none. `SYS_socket` (160) has a number, but no handler. Documented numbers 161-168 are not
  implemented and return `-ENOSYS`.

For what is being built right now, see `TODO.md` and `git log`.

## Environment traps from earlier sessions

- `/tmp` has hit its quota before. A full filesystem makes `printf > file`
  return rc=1 and leave a 0-byte file. A 0-byte log from a QEMU run is not a
  result. Check `df` and the path first.
- `export TMPDIR=...` before running gcc, or it can fail writing assembly temp
  files.
- A missing value is not a value. If a command that should print something
  prints nothing, find out why before you rely on it. `grep -c` on an empty
  file prints nothing.
- Run a command bare first and read its error output before you reason about
  what it did.
- Do not announce a fix before measuring it. If you cannot measure, say
  "inferred".
- When a child crashes at the same source line its parent just ran, suspect the
  register context the kernel built for the child, not the arguments.
- When a disassembly line is ambiguous, read the opcode and ModRM bytes.
  `push 0xffff...` in objdump output can be `PUSH r/m` of memory contents.
- Derive nothing you can check. `_Static_assert` and disassembly beat reasoning
  about the expected layout.
