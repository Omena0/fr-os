# Users and Groups

Every process acts for a user and for some groups, and every file belongs to one of each. The kernel only knows their numbers. The names are in `/etc/passwd` and `/etc/group`, which the libc reads. [accounts.md](../userspace/accounts.md) is about those, and how to log in.

## Credentials

They are in `struct cred` (`cred.h`), which all threads of a process share:

| | |
|---|---|
| `uid`, `gid` | The real ones: who started the process |
| `euid`, `egid` | The effective ones: who it acts for. These count for what it may do, and new files belong to them |
| `fsuid`, `fsgid` | The ones for files, which are the effective ones until `setfsuid` changes them. A file server uses that to act for a client |
| `suid`, `sgid` | The saved ones, which it can go back to |
| `groups` | Up to 32 more groups (`NGROUPS_MAX`) |

`fork` copies them. They only change with the system calls of [security-syscalls.md](../syscalls/security-syscalls.md), and when `execve` runs a program with the set-user-ID or set-group-ID bit: then the effective and the saved id are those of the file. This does not happen on a mount with `nosuid`, after `PR_SET_NO_NEW_PRIVS`, or for a script.

`AT_SECURE` in the auxiliary vector tells a program that it has more rights than whoever started it.

## Files

The three permissions of a file are for its owner, its group and all others. Only the first set that fits counts: an owner without permission does not get that of the group. Root can read and write everything, and run what somebody can run.

| To | you need |
|---|---|
| use a name in a directory | execution of it, and of every directory on the way |
| list a directory | reading |
| add, remove or rename a name | writing and execution of the directory |
| the same in one with the sticky bit, such as `/tmp` | also to own the file or the directory |
| move a directory to another one | also writing of itself, as its `..` changes |
| make another hard link | to own the file, or be able to read and write it |
| change permissions or times | to own it. Setting the times to now only needs writing |
| give it to another group | to own it, and be in that group |
| give it to another user | to be root |

These rules are in `src/kernel/fs/vfs/access.c`, and no driver has to know them. A driver only calls `vfs_inode_init_owner()` for a new inode.

They are checked when a file is opened. What is open stays usable, whoever has it.

- New files get the effective user and group, or the group of the directory if that has the set-group-ID bit. Their permissions are those that the program asks for, without the bits in its `umask`.
- When somebody writes to a file or it gets another owner, it loses the set-user-ID and set-group-ID bits. Root can write without that.
- On a [share of the host](../filesystem/host-share.md), files belong to whom they belong to on the host, and new ones to whoever runs QEMU.

`access` asks about the real user, for programs with the set-user-ID bit. `faccessat` with `AT_EACCESS`, or `eaccess`, asks about the effective one.

## Other things that are checked

Code asks `capable()` for one of the [capabilities](capabilities.md) of Linux. Root has all of them, and nobody else has any, until they are implemented.

| | |
|---|---|
| Signals | The sender's real or effective user has to be the real or saved one of the receiver. `SIGCONT` can be sent to everybody in the session |
| `/proc/PID` | `environ`, `maps`, `stack`, `fd`, `exe` and `cwd` are only for the same user. `/proc/kallsyms` is empty for users |
| Devices | Have an owner and permissions as files do. Disks are only for root |
| Mounting, kernel modules, turning the machine off, a higher hard limit | Only root |

## Tests

`tests/runtime/kernel/test_users.c`, which is part of `make test-runtime`.

## Related Documents

- [capabilities.md](capabilities.md)
- [syscall-filtering.md](syscall-filtering.md)
- [overview.md](overview.md)
- [syscalls/security-syscalls.md](../syscalls/security-syscalls.md)
