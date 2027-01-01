/*
 * mount.c - mount(2), umount2(2) and statfs(2).
 */
#include <types.h>
#include <cred.h>
#include <process.h>
#include <vfs.h>
#include <syscall.h>
#include "syscalls.h"

/* An argument that can be NULL, which is the same as "". */
static long optional_string(u64 user, char **out)
{
    *out = NULL;
    return user ? path_from_user(user, out) : 0;
}

/* mount(source, target, type, flags, data) */
long sc_mount(struct syscall_regs *r)
{
    char *source = NULL, *target = NULL, *type = NULL, *data = NULL;
    u32 flags = (u32)arg3(r);
    long rc;

    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    rc = path_from_user(arg1(r), &target);
    if (rc == 0)
        rc = optional_string(arg0(r), &source);
    if (rc == 0)
        rc = optional_string(arg2(r), &type);
    if (rc == 0)
        rc = optional_string(arg4(r), &data);
    if (rc == 0)
        rc = vfs_mount(source ? source : "", target, type ? type : "", flags,
                       data ? data : "");
    path_free(source);
    path_free(target);
    path_free(type);
    path_free(data);
    return rc;
}

long sc_umount2(struct syscall_regs *r)
{
    char *target;
    long rc;

    if (!capable(CAP_SYS_ADMIN))
        return -EPERM;
    rc = path_from_user(arg0(r), &target);
    if (rc < 0)
        return rc;
    rc = vfs_umount(target, (u32)arg1(r));
    path_free(target);
    return rc;
}

static long statfs_to_user(const struct vfs_path *path, u64 user)
{
    struct statfs st;
    long rc = vfs_statfs(path, &st);

    if (rc < 0)
        return rc;
    return copy_to_user(user, &st, sizeof(st)) < 0 ? -EFAULT : 0;
}

long sc_statfs(struct syscall_regs *r)
{
    struct vfs_path path;
    char *name;
    long rc = path_from_user(arg0(r), &name);

    if (rc < 0)
        return rc;
    rc = vfs_lookup(NULL, name, true, &path);
    path_free(name);
    if (rc < 0)
        return rc;
    rc = statfs_to_user(&path, arg1(r));
    vfs_path_put(&path);
    return rc;
}

long sc_fstatfs(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    long rc;

    if (!f)
        return -EBADF;
    rc = vfs_file_is_fs(f) ? statfs_to_user(&f->path, arg1(r)) : -ENOSYS;
    file_put(f);
    return rc;
}
