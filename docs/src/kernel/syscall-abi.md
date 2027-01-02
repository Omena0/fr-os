# Syscall ABI

## Overview

The syscall ABI is the stable contract between userspace and the kernel[^sysv-abi]. See [architecture/abi-stability.md](../architecture/abi-stability.md) for versioning policy.

## Syscall Table

Syscalls are dispatched by number. The table is a statically allocated array of function pointers, indexed by syscall number. The table is read-only after boot.

| Numbers | For | Described in |
|---|---|---|
| 0-31 | Processes | [process-syscalls.md](../syscalls/process-syscalls.md) |
| 32-63 | Memory | [memory-syscalls.md](../syscalls/memory-syscalls.md) |
| 64-127, 232-255 | Files | [file-syscalls.md](../syscalls/file-syscalls.md) |
| 128-159 | Communication, timers and signals | [ipc-syscalls.md](../syscalls/ipc-syscalls.md) |
| 160-199 | Sockets | [socket-syscalls.md](../syscalls/socket-syscalls.md) |
| 200-231 | Scheduling | [scheduling-syscalls.md](../syscalls/scheduling-syscalls.md) |
| 256-287 | Security | [security-syscalls.md](../syscalls/security-syscalls.md) |

The numbers are in `src/include/uapi/syscall.h`, and the kernel takes them from there. A number that is not used returns `-ENOSYS`.

## Dispatch Path

See [syscalls/dispatch-path.md](../syscalls/dispatch-path.md) for the detailed fast-path implementation.

## Related Documents

- [architecture/abi-stability.md](../architecture/abi-stability.md)
- [syscalls/overview.md](../syscalls/overview.md)
- [privilege-levels.md](privilege-levels.md)

[sysv-abi]: https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/abi.md "System V AMD64 ABI"
[intel-sdm-syscall]: https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html#vol3a "Intel SDM Volume 3A: System Call and SYSENTER/SYSEXIT"
