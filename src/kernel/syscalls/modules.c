/*
 * modules.c - init_module(2), finit_module(2) and delete_module(2).
 */
#include <types.h>
#include <cred.h>
#include <kstring.h>
#include <module.h>
#include <process.h>
#include <syscall.h>
#include <uapi/errno.h>
#include <vfs.h>
#include <vmm.h>
#include "syscalls.h"

#define MODULE_FILE_MAX (16u << 20)
#define PARAMS_MAX      1024u

static long load(const void *image, size_t size, u64 user_params)
{
    char *params = kmalloc(PARAMS_MAX);
    long rc;

    if (!params)
        return -ENOMEM;
    rc = copy_string_from_user(params, user_params, PARAMS_MAX);
    if (rc >= 0)
        rc = module_load(image, size, params);
    kfree(params, PARAMS_MAX);
    return rc;
}

/* init_module(image, size, params) */
long sc_init_module(struct syscall_regs *r)
{
    size_t size = arg1(r);
    void *image;
    long rc;

    if (!capable(CAP_SYS_MODULE))
        return -EPERM;
    if (!size || size > MODULE_FILE_MAX)
        return -ENOEXEC;
    image = vmalloc(size);
    if (!image)
        return -ENOMEM;
    rc = copy_from_user(image, arg0(r), size) < 0 ? -EFAULT : load(image, size, arg2(r));
    vfree(image);
    return rc;
}

/* finit_module(fd, params, flags) */
long sc_finit_module(struct syscall_regs *r)
{
    struct file *f;
    void *image = NULL;
    size_t size = 0;
    long rc;

    if (!capable(CAP_SYS_MODULE))
        return -EPERM;
    if (arg2(r))
        return -EINVAL;
    f = fd_get(current_task(), (int)(s32)arg0(r));
    if (!f)
        return -EBADF;
    if ((f->f_flags & O_ACCMODE) == O_WRONLY)
        rc = -EBADF;
    else if (!f->path.dentry || (f->path.dentry->d_inode->mode & VFS_IFMT) != VFS_IFREG)
        rc = -ENOEXEC;
    else
        rc = vfs_read_all(f->path.dentry->d_inode, &image, &size);
    file_put(f);
    if (rc < 0)
        return rc;
    rc = load(image, size, arg1(r));
    kfree(image, size);
    return rc;
}

/* delete_module(name, flags): it never waits, so O_NONBLOCK makes no difference. */
long sc_delete_module(struct syscall_regs *r)
{
    char name[MODULE_NAME_MAX];
    long rc;

    if (!capable(CAP_SYS_MODULE))
        return -EPERM;
    rc = copy_string_from_user(name, arg0(r), sizeof(name));
    if (rc == -ENAMETOOLONG)
        return -ENOENT;
    if (rc < 0)
        return rc;
    return arg1(r) & ~(u64)(O_NONBLOCK | O_TRUNC) ? -EINVAL : module_unload(name);
}
