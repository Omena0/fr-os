/*
 * vfs.c - the virtual filesystem layer: its lock, the drivers, and what is mounted at
 * boot. The other files of this directory have one subject each.
 *
 * Names that were looked up are cached, see dentry.c, except that a VFS_SHARED
 * filesystem is asked each time and only keeps the ones in use. Symlinks are followed up to VFS_SYMLINK_MAX. The dentry holds the
 * inode reference; an open file holds a dentry reference. A dentry also holds
 * its parent, so ".." and getcwd stay valid in a directory that was removed.
 *
 * Locking: one lock, vfs_lock(), serializes all of it, driver I/O included. It is a
 * spinlock because the block drivers poll, so there is nothing to sleep on. Once they
 * use interrupts it has to become one that sleeps, and finer.
 */
#include <cmdline.h>
#include <export.h>
#include <block.h>
#include <klog.h>
#include <kprintf.h>
#include <kstring.h>
#include <module.h>
#include <uapi/errno.h>
#include "internal.h"

static struct list_head vfs_types = LIST_HEAD_INIT(vfs_types);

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
EXPORT_SYMBOL(vfs_lock);

void vfs_unlock(void)
{
    if (--vfs_lock_depth == 0) {
        __atomic_store_n(&vfs_lock_owner, VFS_NO_OWNER, __ATOMIC_RELAXED);
        spinlock_release(&vfs_big_lock);
    }
    spinlock_preempt_enable();
}
EXPORT_SYMBOL(vfs_unlock);

/* ---------------------------------------------------------------- drivers -- */

/* For /proc/filesystems. */
void vfs_show_types(struct textbuf *out)
{
    struct fs_type *fs;

    list_for_each_entry(fs, &vfs_types, list)
        text_printf(out, "%s\t%s\n", fs->flags & VFS_ON_DEVICE ? "" : "nodev", fs->name);
}

int vfs_register_type(struct fs_type *fs)
{
    int rc = -EEXIST;

    vfs_lock();
    if (!vfs_find_type(fs->name)) {
        list_add_tail(&fs->list, &vfs_types);
        rc = 0;
    }
    vfs_unlock();
    return rc;
}
EXPORT_SYMBOL(vfs_register_type);

void vfs_unregister_type(struct fs_type *fs)
{
    vfs_lock();
    list_del(&fs->list);
    vfs_unlock();
}
EXPORT_SYMBOL(vfs_unregister_type);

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

/* ------------------------------------------------------------------- boot -- */

/* The filesystems that can be at /, in the order they are looked for. A directory of the
 * host comes first, because somebody has to ask for that. */
static const struct {
    const char *type, *source;
} root_types[] = {
    { "9p", "root" }, { "ext4", "" }, { "frfs", "" },
};

/* root= and ro of the command line. */
static struct {
    char device[32];            /* empty for any disk */
    bool read_only;
} root_wish;

static void read_root_wish(void)
{
    const char *text = boot_cmdline();
    char key[16], value[sizeof(root_wish.device)];
    bool has_value;

    while (cmdline_next(&text, key, sizeof(key), value, sizeof(value), &has_value)) {
        if (!strcmp(key, "root"))
            strlcpy(root_wish.device, value, sizeof(root_wish.device));
        else if (!strcmp(key, "ro"))
            root_wish.read_only = true;
    }
}

static int open_disk(struct fs_type *fs, struct block_device *dev, struct vfs_super **out)
{
    struct vfs_source source = {
        .name = "", .dev = dev, .data = "", .read_only = !dev->write || root_wish.read_only,
    };

    return vfs_super_open(fs, &source, out);
}

/* Open a filesystem of this type on the disk of root=, or on any. Returns -ENODEV if none has
 * one. Partitions have to be asked for: one that is just there can be the system that
 * somebody has on this computer, and we would write to it. */
static int open_any_disk(struct fs_type *fs, struct vfs_super **out)
{
    if (*root_wish.device) {
        struct block_device *dev = block_device_named(root_wish.device);

        return dev ? open_disk(fs, dev, out) : -ENODEV;
    }
    for (int i = 0; i < block_device_count(); i++) {
        struct block_device *dev = block_device_at(i);

        if (dev && open_disk(fs, dev, out) == 0)
            return 0;
    }
    return -ENODEV;
}

static int mount_first(void)
{
    struct vfs_super *sb;
    int rc = -ENODEV;

    for (size_t i = 0; i < ARRAY_SIZE(root_types) && rc < 0; i++) {
        struct vfs_source source = { .name = root_types[i].source, .data = "" };
        struct fs_type *fs = vfs_find_type(root_types[i].type);
        char name[32];

        if (!fs || (*root_wish.device && !(fs->flags & VFS_ON_DEVICE)))
            continue;
        rc = fs->flags & VFS_ON_DEVICE ? open_any_disk(fs, &sb)
                                       : vfs_super_open(fs, &source, &sb);
        if (rc < 0)
            continue;
        ksnprintf(name, sizeof(name), "%s%s", sb->s_dev ? "/dev/" : "",
                  sb->s_dev ? sb->s_dev->name : source.name);
        vfs_root = vfs_mount_create(sb, sb->s_root, sb->s_flags & VFS_RDONLY, name);
        if (!vfs_root)
            return -ENOMEM;
        list_add_tail(&vfs_root->mnt_list, &vfs_mounts);
    }
    return rc;
}

void vfs_init(void)
{
    vfs_d_init();
    vfs_i_init();
}

/* Old drivers that are not part of the kernel, for a root that nothing else can read. */
static const char *const last_resorts[] = { "frfs", "ata" };

static int mount_root(void)
{
    int rc;

    vfs_lock();
    rc = mount_first();
    vfs_unlock();
    return rc;
}

/* Mount the first disk with a filesystem at /, a writable RAM filesystem at /tmp, the
 * devices at /dev and procfs at /proc. main.c calls this when the drivers have started. */
int vfs_mount_root(void)
{
    static const struct {
        const char *type, *target;
    } others[] = { { "ramfs", "/tmp" }, { "devfs", "/dev" }, { "proc", "/proc" } };
    int rc;

    read_root_wish();
    rc = mount_root();
    for (size_t i = 0; rc < 0 && i < ARRAY_SIZE(last_resorts); i++)
        if (module_request(last_resorts[i]) == 0)
            rc = mount_root();
    if (rc < 0) {
        klog_emit(KLOG_ERROR, "vfs", "nothing to mount at /: %d", rc);
        return rc;
    }
    for (size_t i = 0; i < ARRAY_SIZE(others); i++) {
        rc = vfs_mount(others[i].type, others[i].target, others[i].type, 0, "");
        if (rc < 0)
            klog_emit(KLOG_WARN, "vfs", "could not mount %s at %s: %d", others[i].type,
                      others[i].target, rc);
    }
    return 0;
}
