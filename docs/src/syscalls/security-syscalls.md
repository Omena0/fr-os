# Security Syscalls

## Syscall Table

| Number | Name | Signature | Description |
|---|---|---|---|
| 15, 16 | `sys_getuid`, `sys_getgid` | `uid_t sys_getuid(void)` | The real user, and group |
| 256 | `sys_prctl` | `int sys_prctl(int option, uint64_t arg2, ...)` | Settings of a process |
| 257 to 259 | `sys_init_module`, `sys_finit_module`, `sys_delete_module` | | See [module-system.md](../kernel/module-system.md) |
| 260, 261 | `sys_getresuid`, `sys_getresgid` | `int sys_getresuid(uid_t *real, uid_t *effective, uid_t *saved)` | All three ids |
| 262, 263 | `sys_setuid`, `sys_setgid` | `int sys_setuid(uid_t uid)` | For root, set all three. For others, set the effective id to the real or the saved one |
| 264, 265 | `sys_setresuid`, `sys_setresgid` | `int sys_setresuid(uid_t real, uid_t effective, uid_t saved)` | Set each that is not -1. For others than root, to one that the process has |
| 266 | `sys_getgroups` | `int sys_getgroups(int size, gid_t *list)` | The other groups. With size 0, how many there are |
| 267 | `sys_setgroups` | `int sys_setgroups(size_t count, const gid_t *list)` | Set them, for root |
| 268 | `sys_getsid` | `pid_t sys_getsid(pid_t pid)` | The session of a process, or with 0 of this one |
| 269 | `sys_getrandom` | `ssize_t sys_getrandom(void *buf, size_t size, unsigned flags)` | Random numbers, as from `/dev/urandom` |
| 271, 272 | `sys_setfsuid`, `sys_setfsgid` | `int sys_setfsuid(uid_t uid)` | Set the id that counts for files, to any for root and else to one that the process has. Returns the one before |

They change all threads of the process. The libc builds `geteuid`, `seteuid`, `setreuid` and the like from them. What the ids mean is in [user-group-model.md](../security/user-group-model.md).

Planned, without a number yet: `sys_capget`, `sys_capset`, `sys_seccomp`, `sys_unshare` and `sys_setns`.

## `sys_capget` / `sys_capset` Structures

```c
struct cap_header {
    uint32_t version;   // LINUX_CAPABILITY_VERSION_3
    int32_t  pid;       // 0 = self
};

struct cap_data {
    uint32_t effective;   // low 32 bits of effective capability set
    uint32_t permitted;   // low 32 bits of permitted set
    uint32_t inheritable; // low 32 bits of inheritable set
    // Second struct cap_data provides bits 32–63 (version 3)
};
```

## `sys_prctl` Options

Implemented, with the values of Linux (`uapi/prctl.h`):

| `option` | Effect | fork | execve |
|---|---|---|---|
| `PR_SET_NAME`, `PR_GET_NAME` | The name of the calling thread, 16 bytes with the terminator. Kernel messages show it. | copied | name of the program |
| `PR_SET_PDEATHSIG`, `PR_GET_PDEATHSIG` | The signal that the process gets when its parent ends, or 0. | cleared | kept |
| `PR_SET_CHILD_SUBREAPER`, `PR_GET_CHILD_SUBREAPER` | Descendants that lose their parent become children of this process, and not of init. | cleared | kept |
| `PR_SET_NO_NEW_PRIVS`, `PR_GET_NO_NEW_PRIVS` | `execve` never gives more privileges. Cannot be taken back. The set-user-ID bit of a program has no effect. | copied | kept |

The parent of a process is the thread that forked it. So the parent-death signal is also sent when that thread ends and the rest of its process goes on, as in Linux. The setting belongs to the whole process, where Linux has one for each thread.

Planned: `PR_SET_DUMPABLE` with core dumps, and `PR_CAP_AMBIENT` with capabilities.

## `sys_seccomp` Operations

| `op` | Description |
|---|---|
| `SECCOMP_SET_MODE_STRICT` | Allow only `read`, `write`, `exit`, `sigreturn`. Kill on any other. |
| `SECCOMP_SET_MODE_FILTER` | Install BPF-like filter (our scfilt format). |
| `SECCOMP_GET_ACTION_AVAIL` | Check if a filter action type is supported. |

Requires `PR_SET_NO_NEW_PRIVS` to have been set, or `CAP_SYS_ADMIN`.

## `sys_unshare` Implementation

1. Validate `flags` (only known `CLONE_NEW*` bits).
2. Requires `CAP_SYS_ADMIN`.
3. For each namespace type in `flags`:
   - Allocate a new namespace of that type.
   - Initialize it (copy parent namespace state where appropriate).
   - Update `current->ns_ptrs[type]` to point to the new namespace.
4. Return 0 on success.

## Related Documents

- [overview.md](overview.md)
- [security/capabilities.md](../security/capabilities.md)
- [security/syscall-filtering.md](../security/syscall-filtering.md)
- [security/user-group-model.md](../security/user-group-model.md)
- [security/namespaces.md](../security/namespaces.md)
