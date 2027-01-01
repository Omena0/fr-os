/*
 * vfs.c - the virtual filesystem layer: its lock, the drivers, and what is mounted at
 * boot. The other files of this directory have one subject each.
 *
 * Mount model: every mount has an mnt_root dentry (a mount root has no parent).
 * A mountpoint dentry in the parent tree owns the mount (DCACHE_MOUNTED and a
 * link on its d_mounts). Path lookup crosses into the mounted root when it
 * lands on a mountpoint, and ".." from a mount root jumps to the mountpoint's
 * parent so a mount cannot be escaped underneath. The global mount list makes
 * that jump findable from either direction.
 *
 * Dentry cache: driver-resolved names hang under their parent's d_subdirs and
 * are reused, except that a VFS_SHARED filesystem is asked each time and only keeps
 * the ones in use. Symlinks are followed up to VFS_SYMLINK_MAX. The dentry holds the
 * inode reference; an open file holds a dentry reference. A dentry also holds
 * its parent, so ".." and getcwd stay valid in a directory that was removed.
 *
 * Locking: one lock, vfs_lock(), serializes all of it, driver I/O included. It is a
 * spinlock because the block drivers poll, so there is nothing to sleep on. Once they
 * use interrupts it has to become one that sleeps, and finer.
 */
#include <klog.h>
#include <kstring.h>
#include <uapi/errno.h>
#include "internal.h"

static struct list_head vfs_types = LIST_HEAD_INIT(vfs_types);
struct vfs_mount *vfs_root;

/* ------------------------------------------------------------------- lock -- */

#define VFS_NO_OWNER (~0u)

static spinlock_t vfs_big_lock = SPINLOCK_INIT;
static u32 vfs_lock_owner = VFS_NO_OWNER;    /* CPU holding the lock */
static u32 vfs_lock_depth;

/* The holder cannot be descheduled, so the owning CPU identifies it. Preemption
 * is disabled first: a migration between reading this CPU's id and comparing it
 * could otherwise match somebody else's ownership. */
void vfs_lock(void)
{
    spinlock_preempt_disable();
    if (__atomic_load_n(&vfs_lock_owner, __ATOMIC_RELAXED) != this_cpu_id()) {
        spinlock_acquire(&vfs_big_lock);
        __atomic_store_n(&vfs_lock_owner, this_cpu_id(), __ATOMIC_RELAXED);
    }
    vfs_lock_depth++;
}

void vfs_unlock(void)
{
    if (--vfs_lock_depth == 0) {
        __atomic_store_n(&vfs_lock_owner, VFS_NO_OWNER, __ATOMIC_RELAXED);
        spinlock_release(&vfs_big_lock);
    }
    spinlock_preempt_enable();
}

/* ---------------------------------------------------------------- drivers -- */

int vfs_register_type(struct fs_type *fs)
{
    struct fs_type *p;

    if (!fs || !fs->name || !fs->mount)
        return -EINVAL;

    list_for_each_entry(p, &vfs_types, list) {
        if (!strcmp(p->name, fs->name))
            return -EEXIST;
    }
    list_add_tail(&fs->list, &vfs_types);
    return 0;
}

struct fs_type *vfs_find_type(const char *name)
{
    struct fs_type *p;

    if (!name)
        return NULL;
    list_for_each_entry(p, &vfs_types, list)
        if (!strcmp(p->name, name))
            return p;
    return NULL;
}

bool vfs_mounted(void)
{
    return vfs_root != NULL;
}

struct vfs_mount *vfs_root_mount(void)
{
    return vfs_root;
}

/* ------------------------------------------------------------------- boot -- */

/* The filesystems that can be at /, in the order they are looked for. A directory of the
 * host comes first, because somebody has to ask for that. */
static const struct {
    const char *type, *device;
} root_types[] = {
    { "9p", "root" }, { "ext4", "" }, { "frfs", "" },
};

/* Mount the first disk with a filesystem at /, a writable RAM filesystem at /tmp and
 * the devices at /dev. main.c calls this when the block devices are there and the
 * drivers are registered.
 *
 * The first mount is special: there is no root yet, so vfs_path_lookup on the
 * "/" target would fail before the filesystem exists. The root driver builds
 * its superblock and root dentry directly; every later mount (including /tmp)
 * resolves its mountpoint through it. */
int vfs_mount_root(void)
{
    struct vfs_mount *mnt = NULL;
    int rc = -ENODEV;

    if (vfs_root)
        return 0;

    vfs_lock();
    for (size_t i = 0; i < ARRAY_SIZE(root_types) && rc < 0; i++) {
        struct fs_type *fs = vfs_find_type(root_types[i].type);

        if (fs)
            rc = fs->mount(fs, root_types[i].device, &mnt);
    }
    vfs_unlock();
    if (rc < 0) {
        klog_emit(KLOG_ERROR, "vfs", "nothing to mount at /: %d", rc);
        return rc;
    }
    if (!mnt || !mnt->mnt_root) {
        if (mnt)
            kfree(mnt, sizeof(*mnt));
        return -EIO;
    }
    mnt->mnt_mountpoint = NULL;         /* it is the root: no parent */
    mnt->mnt_flags = 0;
    strlcpy(mnt->mnt_devname, "", sizeof(mnt->mnt_devname));
    list_add_tail(&mnt->mnt_global, &vfs_mounts_global);
    vfs_root = mnt;

    rc = vfs_mount("ramfs", "", "/tmp", 0);
    if (rc < 0)
        klog_emit(KLOG_WARN, "vfs", "could not mount ramfs at /tmp: %d", rc);
    rc = vfs_mount("devfs", "", "/dev", 0);
    if (rc < 0)
        klog_emit(KLOG_WARN, "vfs", "could not mount devfs at /dev: %d", rc);
    return 0;
}
