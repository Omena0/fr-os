/*
 * fd.c - opening files, and descriptors.
 */
#include <types.h>
#include <process.h>
#include <vfs.h>
#include <syscall.h>
#include "syscalls.h"

/* The shared open core: resolve `path` against `base` (a ref the caller
 * must free) and return a descriptor. Used by open(2) with the cwd and by
 * openat(2) with a directory fd. */
static long open_at_base(struct vfs_dentry *base, char *path, u32 flags,
                         u32 mode)
{
    const u32 supported = O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC |
                          O_APPEND | O_NONBLOCK | O_DIRECTORY | O_CLOEXEC |
                          O_NOCTTY;
    struct vfs_dentry *d = NULL;
    struct vfs_inode *in;
    struct file *f = NULL;
    long rc;
    int fd;

    if (flags & ~supported || (flags & O_ACCMODE) == O_ACCMODE) {
        vfs_dentry_put(base);
        return -EINVAL;
    }

    rc = vfs_path_lookup(path, base, &d);
    if (rc == 0) {
        /* The name exists. O_EXCL...O_CREAT must not clobber it. */
        if ((flags & O_EXCL) && (flags & O_CREAT)) {
            vfs_dentry_put(d);
            vfs_dentry_put(base);
            return -EEXIST;
        }
    } else if (rc == -ENOENT && (flags & O_CREAT)) {
        /* O_CREAT creates the file in its parent when the name is absent.
         * A read-only mount refuses it, like writing an existing file does
         * below. */
        rc = vfs_creat_base(base, path, (mode & 07777) | VFS_IFREG);
        if (rc == 0)
            rc = vfs_path_lookup(path, base, &d);
        if (rc < 0 || !d) {
            vfs_dentry_put(d);
            vfs_dentry_put(base);
            return rc;
        }
    } else {
        vfs_dentry_put(base);
        return rc;
    }
    in = d->d_inode;
    if ((flags & O_DIRECTORY) && !(in->mode & VFS_IFDIR)) {
        vfs_dentry_put(d);
        vfs_dentry_put(base);
        return -ENOTDIR;
    }
    if ((in->mode & VFS_IFDIR) &&
        ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC)))) {
        vfs_dentry_put(d);
        vfs_dentry_put(base);
        return -EISDIR;
    }
    /* A read-only mount refuses every write-bearing open here, where the
     * caller can see why, rather than at the first write. O_CREAT without a write flag is still a
     * write: it mutates the directory. */
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_CREAT))
        if (in->i_sb && (in->i_sb->s_flags & VFS_RDONLY)) {
            vfs_dentry_put(d);
            vfs_dentry_put(base);
            return -EROFS;
        }
    /* There is nothing to cut off in a device. */
    if ((flags & O_TRUNC) && (in->mode & VFS_IFMT) != VFS_IFCHR) {
        long trc = vfs_truncate_inode(in, 0);

        if (trc < 0) {
            vfs_dentry_put(d);
            vfs_dentry_put(base);
            return trc;
        }
    }

    /*
     * Creation, directory selection and close-on-exec are open-time
     * controls, not file status flags. Keep only status flags in the
     * shared open-file description and store CLOEXEC on the descriptor.
     * O_NOCTTY is for a terminal, which takes it out itself.
     */
    rc = vfs_open_dentry(d, flags & ~(O_CLOEXEC | O_DIRECTORY |
                                      O_CREAT | O_EXCL | O_TRUNC), &f);
    vfs_dentry_put(d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    fd = fd_install(caller(), f, flags & O_CLOEXEC ? FD_CLOEXEC : 0);
    if (fd < 0)
        file_put(f);
    return fd;
}

/* open(2): resolve against the cwd. */
long sc_open(struct syscall_regs *r)
{
    char path[256];
    u32 flags = (u32)arg1(r);
    u32 mode = (u32)arg2(r);
    struct vfs_dentry *base;
    long rc;

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    base = vfs_cwd();
    rc = open_at_base(base, path, flags, mode);
    return rc;
}

/* openat(2): resolve against a directory fd (AT_FDCWD = the cwd). */
long sc_openat(struct syscall_regs *r)
{
    char path[256];
    int dirfd = (int)(s32)arg0(r);
    u32 flags = (u32)arg2(r);
    u32 mode = (u32)arg3(r);
    struct vfs_dentry *base;
    long rc;

    if (copy_string_from_user(path, arg1(r), sizeof(path)) < 0)
        return -EFAULT;
    rc = vfs_dirfd_base(dirfd, &base);
    if (rc < 0)
        return rc;
    return open_at_base(base, path, flags, mode);
}

long sc_close(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);

    return fd_close(t, fd);
}

long sc_dup(struct syscall_regs *r)
{
    struct task *t = caller();

    return fd_dup_min(t, (int)(s32)arg0(r), 0, false);
}

long sc_dup3(struct syscall_regs *r)
{
    struct task *t = caller();
    int oldfd = (int)(s32)arg0(r);
    int newfd = (int)(s32)arg1(r);
    u64 flags = arg2(r);

    if (flags & ~(u64)O_CLOEXEC)
        return -EINVAL;
    return fd_dup_to(t, oldfd, newfd, (flags & O_CLOEXEC) != 0);
}

long sc_fcntl(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    int cmd = (int)(s32)arg1(r);
    long arg = (long)(s32)arg2(r);
    struct file *f;
    long rc;

    if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC) {
        if (arg < 0 || arg >= TASK_MAX_FDS)
            return -EINVAL;
        return fd_dup_min(t, fd, (int)arg, cmd == F_DUPFD_CLOEXEC);
    }

    if (cmd == F_GETFD || cmd == F_SETFD) {
        u8 flags;
        if (cmd == F_GETFD) {
            rc = fd_get_flags(t, fd, &flags);
            return rc < 0 ? rc : (flags & FD_CLOEXEC);
        }
        rc = fd_get_flags(t, fd, &flags);
        if (rc < 0)
            return rc;
        flags = (u8)((flags & ~FD_CLOEXEC) | ((u8)arg & FD_CLOEXEC));
        return fd_set_flags(t, fd, flags);
    }

    f = fd_get(t, fd);
    if (!f)
        return -EBADF;

    switch (cmd) {
    case F_GETFL:
        rc = (long)__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE);
        break;
    case F_SETFL: {
        const u32 settable = O_NONBLOCK | O_APPEND;
        u32 old_flags = __atomic_load_n(&f->f_flags, __ATOMIC_RELAXED);
        u32 new_flags;

        do {
            new_flags = (old_flags & ~settable) | ((u32)arg & settable);
        } while (!__atomic_compare_exchange_n(&f->f_flags, &old_flags,
                         new_flags, false, __ATOMIC_RELEASE,
                         __ATOMIC_RELAXED));
        rc = 0;
        break;
    }
    default:
        rc = -EINVAL;
        break;
    }

    file_put(f);
    return rc;
}

long sc_ioctl(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    long rc;

    if (!f)
        return -EBADF;
    if (!f->ops || !f->ops->ioctl)
        rc = -ENOTTY;
    else
        rc = f->ops->ioctl(f, (unsigned long)arg1(r), (void *)arg2(r));
    file_put(f);
    return rc;
}
