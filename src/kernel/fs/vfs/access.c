/*
 * access.c - who may do what with a file. Everything here is about the current process.
 */
#include <cred.h>
#include <export.h>
#include <process.h>
#include <uapi/errno.h>
#include "internal.h"

#define GROUP_EXEC  00010u
#define ANY_EXEC    00111u

static bool is_owner(const struct vfs_inode *in)
{
    return current_fsuid() == in->uid || capable(CAP_FOWNER);
}

static bool is_member(u32 gid)
{
    struct cred cred;

    cred_read(current_task(), &cred);
    return cred_in_group(&cred, gid);
}

/* `want` is a sum of R_OK, W_OK and X_OK, which are the bits of a mode. */
static int check(const struct vfs_inode *in, u32 want, const struct cred *cred)
{
    u32 mode = in->mode;

    if (cred->fsuid == 0)       /* who can run what nobody can? */
        return (want & X_OK) && !vfs_is_dir(in) && !(mode & ANY_EXEC) ? -EACCES : 0;
    if (cred->fsuid == in->uid)
        mode >>= 6;
    else if (cred_in_group(cred, in->gid))
        mode >>= 3;
    return want & ~mode & 7 ? -EACCES : 0;
}

int vfs_permission(const struct vfs_inode *in, u32 want)
{
    struct cred cred;

    cred_read(current_task(), &cred);
    return check(in, want, &cred);
}

/* For access(2), with which a set-user-ID program asks about whoever runs it. */
int vfs_permission_real(const struct vfs_inode *in, u32 want)
{
    struct cred cred;

    cred_read(current_task(), &cred);
    cred.fsuid = cred.uid;
    cred.fsgid = cred.gid;
    return check(in, want, &cred);
}

int vfs_may_change_names(const struct vfs_inode *dir, const struct vfs_inode *old)
{
    int rc = vfs_permission(dir, W_OK | X_OK);

    if (rc < 0 || !old || !(dir->mode & VFS_STICKY))
        return rc;
    return is_owner(old) || is_owner(dir) ? 0 : -EPERM;
}

/* Another name keeps a file from going away, and with it a bug that an update has fixed.
 * So it is for those who could also have made a copy. */
int vfs_may_link(const struct vfs_inode *in)
{
    if (is_owner(in))
        return 0;
    if ((in->mode & VFS_IFMT) != VFS_IFREG || vfs_has_privileges(in) ||
        vfs_permission(in, R_OK | W_OK) < 0)
        return -EPERM;
    return 0;
}

/* Without execution by the group, the set-group-ID bit means something else. */
bool vfs_has_privileges(const struct vfs_inode *in)
{
    return (in->mode & VFS_IFMT) == VFS_IFREG &&
           ((in->mode & VFS_SET_UID) ||
            ((in->mode & VFS_SET_GID) && (in->mode & GROUP_EXEC)));
}

static u32 without_privileges(const struct vfs_inode *in)
{
    return in->mode & ~(VFS_SET_UID | (in->mode & GROUP_EXEC ? VFS_SET_GID : 0));
}

void vfs_drop_privileges(struct vfs_inode *in)
{
    if (!vfs_has_privileges(in) || capable(CAP_FSETID))
        return;
    in->mode = without_privileges(in);
    if (in->i_ops->store)
        in->i_ops->store(in, VFS_ATTR_MODE);
}

int vfs_may_setattr(const struct vfs_inode *in, struct vfs_attr *attr)
{
    const u32 times = VFS_ATTR_ATIME | VFS_ATTR_MTIME;
    bool owner = is_owner(in);

    if ((attr->valid & VFS_ATTR_UID) && !capable(CAP_CHOWN) &&
        (!owner || attr->uid != in->uid))
        return -EPERM;
    if ((attr->valid & VFS_ATTR_GID) && !capable(CAP_CHOWN) &&
        (!owner || (attr->gid != in->gid && !is_member(attr->gid))))
        return -EPERM;
    if ((attr->valid & VFS_ATTR_MODE) && !owner)
        return -EPERM;
    if ((attr->valid & times) && !owner) {
        /* Setting both to now is what a write does as well. */
        if (!(attr->valid & VFS_ATTR_NOW))
            return -EPERM;
        if (vfs_permission(in, W_OK) < 0)
            return -EACCES;
    }

    if ((attr->valid & VFS_ATTR_MODE) && !capable(CAP_FSETID) && !is_member(in->gid))
        attr->mode &= ~VFS_SET_GID;
    /* The bits were for the owner of before. */
    if ((attr->valid & (VFS_ATTR_UID | VFS_ATTR_GID)) && !(attr->valid & VFS_ATTR_MODE) &&
        vfs_has_privileges(in)) {
        attr->mode = without_privileges(in);
        attr->valid |= VFS_ATTR_MODE;
    }
    return 0;
}

void vfs_inode_init_owner(struct vfs_inode *in, const struct vfs_inode *dir, u32 mode)
{
    struct cred cred;

    cred_read(current_task(), &cred);
    in->uid = cred.fsuid;
    in->gid = cred.fsgid;
    /* In a directory with the set-group-ID bit, everything belongs to its group. */
    if (dir->mode & VFS_SET_GID) {
        in->gid = dir->gid;
        if ((mode & VFS_IFMT) == VFS_IFDIR)
            mode |= VFS_SET_GID;
    }
    in->mode = mode;
}
EXPORT_SYMBOL(vfs_inode_init_owner);
