/*
 * mount.c - superblocks, and what is mounted where.
 *
 * A mount counts the paths in it: open files, working directories and the mounts on top
 * of it. It is in the tree until umount, and goes with its last user. A superblock
 * counts its mounts, and goes with the last one.
 */
#include <block.h>
#include <klog.h>
#include <kstring.h>
#include <module.h>
#include <uapi/device.h>
#include <uapi/errno.h>
#include "internal.h"

KLOG_SUBSYSTEM("vfs");

/* What a mount is asked for, and what it remembers. */
#define MOUNT_FLAGS (MS_RDONLY | MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_SYNCHRONOUS | \
                     MS_NOATIME | MS_NODIRATIME | MS_RELATIME | MS_STRICTATIME)

struct list_head vfs_mounts = LIST_HEAD_INIT(vfs_mounts);
struct list_head vfs_supers = LIST_HEAD_INIT(vfs_supers);
struct vfs_mount *vfs_root;

/* ------------------------------------------------------------- superblocks -- */

/* Write everything, and free the superblock. Nobody uses it any more. */
static void super_close(struct vfs_super *sb)
{
    struct block_device *dev = sb->s_dev;
    int rc = 0;

    if (sb->s_root) {
        vfs_d_drop_super(sb);
        vfs_dentry_put(sb->s_root);
    }
    vfs_inode_put(sb->s_root_inode);
    sb->s_root = NULL;
    sb->s_root_inode = NULL;
    if (!list_empty(&sb->s_inodes))
        klog(KLOG_ERROR, "%s: an inode is still in use", sb->s_name);
    if (sb->s_ops && sb->s_ops->stop && !(sb->s_flags & VFS_RDONLY))
        rc = sb->s_ops->stop(sb);
    if (rc < 0)
        klog(KLOG_ERROR, "could not write all of %s: %d", sb->s_name, rc);
    if (dev)
        dev->super = NULL;
    if (sb->s_ops && sb->s_ops->release)
        sb->s_ops->release(sb);         /* sb is not there any more */
    if (dev)
        block_put(dev);
}

static void super_put(struct vfs_super *sb)
{
    struct module *owner;

    if (--sb->s_mounts)
        return;
    owner = sb->s_type->owner;
    list_del(&sb->s_list);
    super_close(sb);
    module_put(owner);
}

/* Use the filesystem that is on a device already, or return 0 if there is none. */
static int super_share(struct fs_type *fs, const struct vfs_source *source,
                       struct vfs_super **out)
{
    struct vfs_super *sb = source->dev->super;

    if (!sb)
        return !source->read_only &&
               (block_is_written(source->dev) || block_is_mounted(source->dev)) ? -EBUSY : 0;
    if (strcmp(sb->s_name, fs->name) ||
        source->read_only != !!(sb->s_flags & VFS_RDONLY))
        return -EBUSY;
    sb->s_mounts++;
    *out = sb;
    return 1;
}

int vfs_super_open(struct fs_type *fs, const struct vfs_source *source,
                   struct vfs_super **out)
{
    static u32 anonymous;
    struct vfs_super *sb;
    int rc = source->dev ? super_share(fs, source, out) : 0;

    if (rc)
        return MIN(rc, 0);
    if (!module_get(fs->owner))
        return -ENODEV;
    rc = fs->mount(source, &sb);
    if (rc < 0) {
        module_put(fs->owner);
        return rc;
    }
    if (sb->s_root) {
        module_put(fs->owner);          /* it is mounted already, and has one */
    } else {
        sb->s_root = vfs_dentry_create(sb->s_root_inode, "/", NULL);
        if (!sb->s_root) {
            super_close(sb);
            module_put(fs->owner);
            return -ENOMEM;
        }
        sb->s_type = fs;
        sb->s_dev = source->dev;
        sb->s_dev_id = sb->s_dev ? block_device_number(sb->s_dev)
                                 : DEV_MAKE(0u, ++anonymous);
        if (sb->s_dev) {
            sb->s_dev->super = sb;
            block_get(sb->s_dev);       /* it was found under vfs_lock() */
        }
        if (source->read_only)
            sb->s_flags |= VFS_RDONLY;
        list_add_tail(&sb->s_list, &vfs_supers);
    }
    sb->s_mounts++;
    *out = sb;
    return 0;
}

static int super_remount(struct vfs_super *sb, bool read_only)
{
    struct vfs_inode *in;
    int rc = 0;

    if (read_only == !!(sb->s_flags & VFS_RDONLY))
        return 0;
    if (read_only) {
        if (sb->s_writers)
            return -EBUSY;
        /* A removed file that is still open has to be released later. */
        list_for_each_entry(in, &sb->s_inodes, i_sb_list)
            if (!in->nlink && !(sb->s_flags & VFS_SHARED))
                return -EBUSY;
    } else if (sb->s_dev && (!sb->s_dev->write || block_is_written(sb->s_dev) ||
                             block_is_mounted(sb->s_dev))) {
        return sb->s_dev->write ? -EBUSY : -EROFS;
    }
    if (sb->s_ops && sb->s_ops->remount)
        rc = sb->s_ops->remount(sb, read_only);
    if (rc == 0)
        sb->s_flags = (sb->s_flags & ~VFS_RDONLY) | (read_only ? VFS_RDONLY : 0);
    return rc;
}

/* ------------------------------------------------------------------ mounts -- */

static char *copy_string(const char *s)
{
    size_t size = strlen(s) + 1;
    char *copy = kmalloc(size);

    return copy ? memcpy(copy, s, size) : NULL;
}

/* A mount of `sb` that is nowhere yet. Takes over the count that the caller has in
 * s_mounts, also if it fails. */
struct vfs_mount *vfs_mount_create(struct vfs_super *sb, struct vfs_dentry *root,
                                   u32 flags, const char *source)
{
    static u32 last_id;
    struct vfs_mount *m = kmalloc_zeroed(sizeof(*m));

    if (m)
        m->mnt_source = copy_string(source);
    if (!m || !m->mnt_source) {
        kfree(m, sizeof(*m));
        super_put(sb);
        return NULL;
    }
    m->mnt_sb = sb;
    m->mnt_root = vfs_dentry_get(root);
    m->mnt_flags = flags & MOUNT_FLAGS;
    m->mnt_id = ++last_id;
    m->mnt_refs = 1;
    list_init(&m->mnt_child);
    list_init(&m->mnt_list);
    return m;
}

static void mount_put(struct vfs_mount *m)
{
    if (--m->mnt_refs)
        return;
    vfs_dentry_put(m->mnt_root);
    super_put(m->mnt_sb);
    kfree(m->mnt_source, strlen(m->mnt_source) + 1);
    kfree(m, sizeof(*m));
}

struct vfs_path vfs_path_get(const struct vfs_path *path)
{
    if (path->dentry) {
        vfs_lock();
        path->mnt->mnt_refs++;
        vfs_dentry_get(path->dentry);
        vfs_unlock();
    }
    return *path;
}

void vfs_path_put(struct vfs_path *path)
{
    struct vfs_path old;

    if (!path->dentry)
        return;
    vfs_lock();
    old = *path;
    *path = (struct vfs_path){ 0 };
    vfs_dentry_put(old.dentry);
    mount_put(old.mnt);
    vfs_unlock();
}

static void mount_attach(struct vfs_mount *m, const struct vfs_path *on)
{
    m->mnt_on = vfs_path_get(on);
    list_add(&m->mnt_child, &on->dentry->d_mounts);
    on->dentry->d_flags |= DCACHE_MOUNTED;
}

static void mount_detach(struct vfs_mount *m)
{
    struct vfs_dentry *d = m->mnt_on.dentry;

    if (!d)
        return;
    list_del_init(&m->mnt_child);
    if (list_empty(&d->d_mounts))
        d->d_flags &= ~DCACHE_MOUNTED;
    vfs_path_put(&m->mnt_on);
}

void vfs_follow_mounts(struct vfs_path *path)
{
    struct vfs_mount *m;

again:
    if (!(path->dentry->d_flags & DCACHE_MOUNTED))
        return;
    list_for_each_entry(m, &path->dentry->d_mounts, mnt_child) {
        if (m->mnt_on.mnt == path->mnt) {
            struct vfs_path root = { m, m->mnt_root };

            root = vfs_path_get(&root);
            vfs_path_put(path);
            *path = root;
            goto again;
        }
    }
}

static bool is_mount_root(const struct vfs_path *path)
{
    return path->dentry == path->mnt->mnt_root;
}

/* Whether `m` is `top`, or somewhere on it. */
static bool is_within(const struct vfs_mount *m, const struct vfs_mount *top)
{
    while (m && m != top)
        m = m->mnt_on.mnt;
    return m != NULL;
}

/* Take the mounts of `list` that are within `top` out of the tree, the last one first,
 * so that none goes before what is on it. */
static void unmount_tree(struct list_head *list, struct vfs_mount *top)
{
    struct list_head *pos = list->prev;

    while (pos != list) {
        struct vfs_mount *m = list_entry(pos, struct vfs_mount, mnt_list);

        pos = pos->prev;
        if (!is_within(m, top))
            continue;
        list_del_init(&m->mnt_list);
        mount_detach(m);
        mount_put(m);
    }
}

/* ---------------------------------------------------------------- mount(2) -- */

/* The device that `source` names. */
static int find_device(const char *source, struct block_device **out)
{
    struct vfs_path path;
    u32 number;
    int rc;

    if (!*source)
        return -EINVAL;
    rc = vfs_walk(NULL, source, true, &path);
    if (rc < 0)
        return rc;
    number = path.dentry->d_inode->rdev;
    if ((path.dentry->d_inode->mode & VFS_IFMT) != VFS_IFBLK)
        rc = -ENOTBLK;
    else if (path.mnt->mnt_flags & MS_NODEV)
        rc = -EACCES;
    vfs_path_put(&path);
    if (rc < 0)
        return rc;
    *out = block_device_find(number);
    return *out ? 0 : -ENXIO;
}

static int mount_new(const char *name, const struct vfs_path *on, const char *fstype,
                     u32 flags, const char *data)
{
    struct vfs_source source = {
        .name = name, .read_only = flags & MS_RDONLY, .data = data,
    };
    struct fs_type *fs = vfs_find_type(fstype);
    struct vfs_super *sb;
    struct vfs_mount *m;
    int rc;

    if (!fs)
        return -ENODEV;
    if (fs->flags & VFS_ON_DEVICE) {
        rc = find_device(name, &source.dev);
        if (rc < 0)
            return rc;
        if (!source.dev->write)
            source.read_only = true;
    }
    rc = vfs_super_open(fs, &source, &sb);
    if (rc < 0)
        return rc;
    m = vfs_mount_create(sb, sb->s_root, flags, *name ? name : "none");
    if (!m)
        return -ENOMEM;
    mount_attach(m, on);
    list_add_tail(&m->mnt_list, &vfs_mounts);
    return 0;
}

/* Another mount of what `m` shows from `root` on. */
static struct vfs_mount *mount_copy(const struct vfs_mount *m, struct vfs_dentry *root)
{
    m->mnt_sb->s_mounts++;
    return vfs_mount_create(m->mnt_sb, root, m->mnt_flags, m->mnt_source);
}

static bool is_below(const struct vfs_dentry *d, const struct vfs_dentry *top)
{
    while (d && d != top)
        d = d->d_parent;
    return d != NULL;
}

/* Show the directory or file `from` at `on` too. With `all`, what is mounted below it
 * comes along. Mounts are in the list after the ones they are on, and so are the
 * copies. */
static int mount_bind(const struct vfs_path *from, const struct vfs_path *on, bool all)
{
    struct list_head copies = LIST_HEAD_INIT(copies);
    struct vfs_mount *top = mount_copy(from->mnt, from->dentry);
    struct vfs_mount *m;

    if (!top)
        return -ENOMEM;
    list_add_tail(&top->mnt_list, &copies);
    list_for_each_entry(m, &vfs_mounts, mnt_list)
        m->mnt_copy = NULL;
    from->mnt->mnt_copy = top;
    list_for_each_entry(m, &vfs_mounts, mnt_list) {
        struct vfs_path place = { NULL, m->mnt_on.dentry };

        if (!all || !place.dentry)
            continue;
        place.mnt = m->mnt_on.mnt->mnt_copy;
        if (!place.mnt || (place.mnt == top && !is_below(place.dentry, from->dentry)))
            continue;
        m->mnt_copy = mount_copy(m, m->mnt_root);
        if (!m->mnt_copy) {
            unmount_tree(&copies, top);
            return -ENOMEM;
        }
        mount_attach(m->mnt_copy, &place);
        list_add_tail(&m->mnt_copy->mnt_list, &copies);
    }
    mount_attach(top, on);
    while (!list_empty(&copies)) {
        struct list_head *first = copies.next;

        list_del(first);
        list_add_tail(first, &vfs_mounts);
    }
    return 0;
}

static int mount_move(const struct vfs_path *from, const struct vfs_path *on)
{
    struct list_head moved = LIST_HEAD_INIT(moved);
    struct vfs_mount *top = from->mnt;
    struct vfs_mount *m, *next;

    if (!is_mount_root(from) || !top->mnt_on.dentry)
        return -EINVAL;
    if (is_within(on->mnt, top))
        return -ELOOP;
    list_for_each_entry_safe(m, next, &vfs_mounts, mnt_list) {
        if (is_within(m, top)) {
            list_del(&m->mnt_list);
            list_add_tail(&m->mnt_list, &moved);
        }
    }
    mount_detach(top);
    mount_attach(top, on);
    while (!list_empty(&moved)) {
        struct list_head *first = moved.next;

        list_del(first);
        list_add_tail(first, &vfs_mounts);
    }
    return 0;
}

static int mount_change(const struct vfs_path *on, u32 flags)
{
    struct vfs_mount *m = on->mnt;
    int rc = 0;

    if (!is_mount_root(on))
        return -EINVAL;
    if (!(flags & MS_BIND))
        rc = super_remount(m->mnt_sb, flags & MS_RDONLY);
    else if ((flags & MS_RDONLY) && m->mnt_writers)
        rc = -EBUSY;
    if (rc == 0)
        m->mnt_flags = flags & MOUNT_FLAGS;
    return rc;
}

static int mount_locked(const char *source, const struct vfs_path *on,
                        const char *fstype, u32 flags, const char *data)
{
    struct vfs_path from;
    int rc;

    if (flags & MS_REMOUNT)
        return mount_change(on, flags);
    if (flags & MS_PRIVATE)
        return is_mount_root(on) ? 0 : -EINVAL;
    if (!(flags & (MS_BIND | MS_MOVE)))
        return vfs_is_dir(on->dentry->d_inode)
                   ? mount_new(source, on, fstype, flags, data) : -ENOTDIR;

    rc = vfs_walk(NULL, source, true, &from);
    if (rc < 0)
        return rc;
    if (vfs_is_dir(from.dentry->d_inode) != vfs_is_dir(on->dentry->d_inode))
        rc = -ENOTDIR;
    else if (flags & MS_BIND)
        rc = mount_bind(&from, on, flags & MS_REC);
    else
        rc = mount_move(&from, on);
    vfs_path_put(&from);
    return rc;
}

/* A kind of filesystem that is not there yet can be in a module with its name. */
static void request_type(const char *name)
{
    bool there;

    vfs_lock();
    there = vfs_find_type(name);
    vfs_unlock();
    if (!there)
        module_request(name);
}

int vfs_mount(const char *source, const char *target, const char *fstype, u32 flags,
              const char *data)
{
    struct vfs_path on;
    int rc;

    if (flags & ~(MOUNT_FLAGS | MS_REMOUNT | MS_BIND | MS_MOVE | MS_PRIVATE | MS_REC |
                  MS_SILENT))
        return -EINVAL;
    if (!(flags & (MS_REMOUNT | MS_BIND | MS_MOVE | MS_PRIVATE)))
        request_type(fstype);
    vfs_lock();
    rc = vfs_walk(NULL, target, true, &on);
    if (rc == 0) {
        rc = on.dentry->d_inode->nlink
                 ? mount_locked(source, &on, fstype, flags, data) : -ENOENT;
        vfs_path_put(&on);
    }
    vfs_unlock();
    return rc;
}

/* --------------------------------------------------------------- umount(2) -- */

static int umount_locked(const struct vfs_path *path, u32 flags)
{
    struct vfs_mount *m = path->mnt;

    if (!is_mount_root(path))
        return -EINVAL;
    if (m == vfs_root)
        return -EBUSY;
    /* One reference is that of the tree, and one is `path`. */
    if (!(flags & MNT_DETACH) && m->mnt_refs > 2)
        return -EBUSY;
    unmount_tree(&vfs_mounts, m);
    return 0;
}

int vfs_umount(const char *target, u32 flags)
{
    struct vfs_path path;
    int rc;

    if (flags & ~(u32)(MNT_FORCE | MNT_DETACH | UMOUNT_NOFOLLOW))
        return -EINVAL;
    vfs_lock();
    rc = vfs_walk(NULL, target, !(flags & UMOUNT_NOFOLLOW), &path);
    if (rc == 0) {
        rc = umount_locked(&path, flags);
        vfs_path_put(&path);
    }
    vfs_unlock();
    return rc;
}

/* ------------------------------------------------------------- information -- */

int vfs_may_write(const struct vfs_path *path)
{
    return ((path->mnt->mnt_sb->s_flags | path->mnt->mnt_flags) & VFS_RDONLY) ? -EROFS : 0;
}

/* Blanks separate the columns, so those in a name are written as octal numbers. */
static void show_column(struct textbuf *out, const char *text)
{
    for (; *text; text++) {
        if (*text == ' ' || *text == '\t' || *text == '\n' || *text == '\\')
            text_printf(out, "\\%03o", (unsigned)*text);
        else
            text_append(out, text, 1);
    }
    text_append(out, " ", 1);
}

/* As in fstab(5). A mount that no path leads to is left out. */
void vfs_show_mounts(struct textbuf *out)
{
    static const struct {
        u32 flag;
        const char *name;
    } options[] = {
        { MS_NOSUID, ",nosuid" }, { MS_NODEV, ",nodev" }, { MS_NOEXEC, ",noexec" },
        { MS_SYNCHRONOUS, ",sync" }, { MS_NOATIME, ",noatime" },
        { MS_NODIRATIME, ",nodiratime" }, { MS_RELATIME, ",relatime" },
    };
    char *path = kmalloc(VFS_PATH_MAX);
    struct vfs_mount *m;

    out->failed |= !path;
    list_for_each_entry(m, &vfs_mounts, mnt_list) {
        const struct vfs_path root = { m, m->mnt_root };

        if (!path || vfs_d_path(&root, path, VFS_PATH_MAX) < 0)
            continue;
        show_column(out, *m->mnt_source ? m->mnt_source : "none");
        show_column(out, path);
        show_column(out, m->mnt_sb->s_name);
        text_printf(out, "%s", vfs_may_write(&root) < 0 ? "ro" : "rw");
        for (size_t i = 0; i < ARRAY_SIZE(options); i++)
            if (m->mnt_flags & options[i].flag)
                text_printf(out, "%s", options[i].name);
        text_printf(out, " 0 0\n");
    }
    kfree(path, VFS_PATH_MAX);
}

int vfs_statfs(const struct vfs_path *path, struct statfs *out)
{
    /* The flags that have the same value in both. */
    const u32 same = MS_NOSUID | MS_NODEV | MS_NOEXEC | MS_SYNCHRONOUS | MS_NOATIME |
                     MS_NODIRATIME;
    struct vfs_super *sb = path->mnt->mnt_sb;
    u32 flags = path->mnt->mnt_flags;
    int rc = 0;

    *out = (struct statfs){
        .f_type = sb->s_magic,
        .f_bsize = sb->s_blocksize,
        .f_frsize = sb->s_blocksize,
        .f_namelen = VFS_NAME_MAX,
        .f_fsid = { (s32)sb->s_dev_id, 0 },
        .f_flags = (flags & same) | (flags & MS_RELATIME ? ST_RELATIME : 0) |
                   (vfs_may_write(path) < 0 ? ST_RDONLY : 0),
    };
    vfs_lock();
    if (sb->s_ops && sb->s_ops->statfs)
        rc = sb->s_ops->statfs(sb, out);
    vfs_unlock();
    return rc;
}
