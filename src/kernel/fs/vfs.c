/*
 * vfs.c — the virtual filesystem layer: registration, mounts, path walk,
 * inode/dentry lifecycle, and the file dispatch the syscalls use.
 *
 * Mount model: every mount has an mnt_root dentry (a mount root has no parent).
 * A mountpoint dentry in the parent tree owns the mount (DCACHE_MOUNTED and a
 * link on its d_mounts). Path lookup crosses into the mounted root when it
 * lands on a mountpoint, and ".." from a mount root jumps to the mountpoint's
 * parent so a mount cannot be escaped underneath. The global mount list makes
 * that jump findable from either direction.
 *
 * Dentry cache: driver-resolved names hang under their parent's d_subdirs and
 * are reused; symlinks are followed up to VFS_SYMLINK_MAX. The dentry holds the
 * inode reference; an open file holds a dentry reference.
 */
#include <vfs.h>
#include <klog.h>
#include <kstring.h>
#include <sched.h>
#include <process.h>
#include <uapi/errno.h>

static struct list_head vfs_types = LIST_HEAD_INIT(vfs_types);
static struct list_head vfs_mounts_global = LIST_HEAD_INIT(vfs_mounts_global);
static struct vfs_mount *root_mount;
static struct vfs_mount *tmp_mount;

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

static struct fs_type *vfs_find_type(const char *name)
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
    return root_mount != NULL;
}

struct vfs_mount *vfs_root_mount(void)
{
    return root_mount;
}

struct vfs_mount *vfs_tmp_mount(void)
{
    return tmp_mount;
}

/* ------------------------------------------------------------------ inodes */

static u32 vfs_next_ino(void)
{
    static u32 global_ino;
    return (u32)__atomic_add_fetch(&global_ino, 1, __ATOMIC_RELAXED);
}

struct vfs_inode *vfs_inode_create(struct vfs_super *sb)
{
    struct vfs_inode *in = kmalloc_zeroed(sizeof(*in));

    if (!in)
        return NULL;
    in->i_sb = sb;
    in->ino = vfs_next_ino();
    refcount_set(&in->i_refs, 1);
    spinlock_init(&in->i_lock);
    list_init(&in->i_sb_list);
    if (sb) {
        u64 fl = spinlock_irqsave(&sb->s_lock);
        list_add_tail(&in->i_sb_list, &sb->s_inodes);
        spinlock_unlock_irqrestore(&sb->s_lock, fl);
    }
    return in;
}

struct vfs_inode *vfs_inode_get(struct vfs_inode *in)
{
    if (in)
        refcount_inc(&in->i_refs);
    return in;
}

void vfs_inode_put(struct vfs_inode *in)
{
    if (!in)
        return;
    if (refcount_dec_and_test(&in->i_refs)) {
        if (in->i_sb) {
            u64 fl = spinlock_irqsave(&in->i_sb->s_lock);

            list_del(&in->i_sb_list);
            list_init(&in->i_sb_list);
            spinlock_unlock_irqrestore(&in->i_sb->s_lock, fl);
        }
        if (in->i_ops && in->i_ops->iput)
            in->i_ops->iput(in);     /* frees driver-private state only */
        kfree(in, sizeof(*in));
    }
}

/* ----------------------------------------------------------------- dentries */

static struct vfs_dentry *vfs_dentry_create_internal(struct vfs_inode *in,
                                                     const char *name,
                                                     struct vfs_dentry *parent)
{
    struct vfs_dentry *d = kmalloc_zeroed(sizeof(*d));

    if (!d)
        return NULL;
    if (name)
        strlcpy(d->d_name, name, sizeof(d->d_name));
    d->d_parent = parent;
    d->d_inode = in;
    d->d_sb = in ? in->i_sb : NULL;
    refcount_set(&d->d_refs, 1);
    list_init(&d->d_child);
    list_init(&d->d_subdirs);
    list_init(&d->d_mounts);
    if (in) {
        vfs_inode_get(in);
        if (!in->i_dentry)
            in->i_dentry = d;
    }
    return d;
}

/* Public: build a dentry, taking a reference on `in`; the caller owns the
 * result. Used by fs drivers to build their root dentry. */
struct vfs_dentry *vfs_dentry_create(struct vfs_inode *in, const char *name,
                                     struct vfs_dentry *parent)
{
    return vfs_dentry_create_internal(in, name, parent);
}

struct vfs_dentry *vfs_dentry_get(struct vfs_dentry *d)
{
    if (d)
        refcount_inc(&d->d_refs);
    return d;
}
static void vfs_dentry_free(struct vfs_dentry *d)
{
    if (!d)
        return;
    if (d->d_inode)
        vfs_inode_put(d->d_inode);
    kfree(d, sizeof(*d));
}

void vfs_dentry_put(struct vfs_dentry *d)
{
    if (!d)
        return;
    if (refcount_dec_and_test(&d->d_refs))
        vfs_dentry_free(d);
}
static struct vfs_dentry *vfs_cache_lookup(struct vfs_dentry *dir,
                                           const char *name)
{
    struct vfs_dentry *d;

    list_for_each_entry(d, &dir->d_subdirs, d_child) {
        if (!strcmp(d->d_name, name))
            return vfs_dentry_get(d);
    }
    return NULL;
}

static struct vfs_dentry *vfs_cache_install(struct vfs_dentry *dir,
                                            const char *name,
                                            struct vfs_inode *in)
{
    struct vfs_dentry *d = vfs_dentry_create_internal(in, name, dir);

    if (!d)
        return NULL;
    list_add_tail(&d->d_child, &dir->d_subdirs);
    return d;
}

/* Drop the cached child dentry named `name` from `dir`'s dcache. The driver
 * has already removed the name from the on-disk directory, so any cached
 * dentry (and the inode it pins) must be released or it leaks: the dentry
 * stays in d_subdirs forever and keeps the inode's ramfs storage alive. */
static void vfs_cache_remove(struct vfs_dentry *dir, const char *name)
{
    struct vfs_dentry *d, *tmp;

    list_for_each_entry_safe(d, tmp, &dir->d_subdirs, d_child) {
        if (!strcmp(d->d_name, name)) {
            list_del_init(&d->d_child);
            vfs_dentry_put(d);
            break;
        }
    }
}

/* ------------------------------------------------------------------ mounts */

/* The mount rooted at dentry `d` (d is a mount root), or NULL. */
static struct vfs_mount *vfs_mount_at_root(const struct vfs_dentry *d)
{
    struct vfs_mount *m;

    list_for_each_entry(m, &vfs_mounts_global, mnt_global)
        if (m->mnt_root == d)
            return m;
    return NULL;
}

/* The mount grafted onto mountpoint `d`, or NULL. */
static struct vfs_mount *vfs_mount_at_point(const struct vfs_dentry *d)
{
    struct vfs_mount *m;

    list_for_each_entry(m, &d->d_mounts, mnt_child)
        return m;
    return NULL;
}

static struct vfs_dentry *vfs_follow_mount(struct vfs_dentry *d)
{
    struct vfs_dentry *out = vfs_dentry_get(d);

    while (out && out->d_flags & DCACHE_MOUNTED) {
        struct vfs_mount *m = vfs_mount_at_point(out);

        if (!m || !m->mnt_root)
            break;
        vfs_dentry_put(out);
        out = vfs_dentry_get(m->mnt_root);
    }
    return out;
}

int vfs_mount(const char *fstype, const char *devname, const char *target,
              u32 flags)
{
    struct fs_type *fs = vfs_find_type(fstype);
    struct vfs_dentry *mp = NULL;
    struct vfs_mount *mnt = NULL;
    int rc;

    if (!fs)
        return -ENODEV;
    rc = vfs_path_lookup(target, NULL, &mp);
    if (rc < 0)
        return rc;
    if (!mp->d_inode || !(mp->d_inode->mode & VFS_IFDIR)) {
        vfs_dentry_put(mp);
        return -ENOTDIR;
    }
    /* Cannot mount over an existing mount (no stacking yet). */
    if (mp->d_flags & DCACHE_MOUNTED) {
        vfs_dentry_put(mp);
        return -EBUSY;
    }

    rc = fs->mount(fs, devname, &mnt);
    if (rc < 0) {
        vfs_dentry_put(mp);
        return rc;
    }
    mnt->mnt_mountpoint = mp;          /* steal the reference */
    mnt->mnt_flags = flags;
    if (devname)
        strlcpy(mnt->mnt_devname, devname, sizeof(mnt->mnt_devname));
    list_add_tail(&mnt->mnt_child, &mp->d_mounts);
    list_add_tail(&mnt->mnt_global, &vfs_mounts_global);
    mp->d_flags |= DCACHE_MOUNTED;
    return 0;
}

/* --------------------------------------------------------------- path walk */

static struct vfs_dentry *vfs_lookup_child(struct vfs_dentry *dir,
                                           const char *name)
{
    struct vfs_inode *child = NULL;
    struct vfs_dentry *out;
    int rc;

    if (!dir || !dir->d_inode || !(dir->d_inode->mode & VFS_IFDIR))
        return NULL;

    out = vfs_cache_lookup(dir, name);
    if (out)
        return vfs_follow_mount(out);

    if (!dir->d_inode->i_ops || !dir->d_inode->i_ops->lookup)
        return NULL;

    rc = dir->d_inode->i_ops->lookup(dir->d_inode, name, &child);
    if (rc < 0 || !child)
        return NULL;

    out = vfs_cache_install(dir, name, child);
    if (!out) {
        vfs_inode_put(child);
        return NULL;
    }
    vfs_inode_put(child);      /* the cache holds the inode reference now */
    return vfs_follow_mount(out);
}

/* Walk the absolute path `p` (no components left to interpret) from `cur`.
 * Returns 0 and *out with a new-ref dentry, or an errno. When follow_final is
 * false, a symlink at the last component is returned itself (readlink/lstat
 * semantics) instead of being resolved. */
static int vfs_walk_rest(const char *p, struct vfs_dentry *cur,
                         struct vfs_dentry **out, bool follow_final)
{
    struct vfs_dentry *next;
    char name[VFS_NAME_MAX + 1];
    int hops = 0;

    while (*p) {
        while (*p == '/')
            p++;
        if (!*p)
            break;
        size_t len = 0;
        while (*p && *p != '/') {
            if (len >= sizeof(name) - 1)
                goto ename;
            name[len++] = *p++;
        }
        name[len] = '\0';

        if (!strcmp(name, ".")) {
            continue;
        }
        if (!strcmp(name, "..")) {
            if (cur->d_parent) {
                next = vfs_dentry_get(cur->d_parent);
            } else {
                /* Root of a mount: climb to its mountpoint's parent. */
                struct vfs_mount *m = vfs_mount_at_root(cur);

                if (!m || !m->mnt_mountpoint || !m->mnt_mountpoint->d_parent)
                    next = NULL;
                else
                    next = vfs_dentry_get(m->mnt_mountpoint->d_parent);
            }
            if (!next)
                goto enoent;
            vfs_dentry_put(cur);
            cur = vfs_follow_mount(next);
            vfs_dentry_put(next);
            continue;
        }

        next = vfs_lookup_child(cur, name);
        if (!next)
            goto enoent;
        vfs_dentry_put(cur);
        cur = next;

        /* Resolve a symlink here unless this is the final component and the
         * caller asked for a no-follow lookup (readlink/lstat). "Final" means
         * only slashes (or nothing) remain in the path. */
        {
            const char *q = p;
            bool final = true;

            while (*q) {
                if (*q != '/') {
                    final = false;
                    break;
                }
                q++;
            }
            if (follow_final || !final) {
                while (cur->d_inode &&
                       (cur->d_inode->mode & VFS_IFMT) == VFS_IFLNK) {
                    char target[VFS_PATH_MAX];
                    ssize_t n;
                    struct vfs_dentry *tbase, *resolved = NULL;
                    int rc;

                    if (++hops > VFS_SYMLINK_MAX)
                        goto eloop;
                    n = cur->d_inode->i_ops->readlink(cur->d_inode, target,
                                                      sizeof(target) - 1);
                    if (n < 0)
                        goto enoent;
                    target[n] = '\0';
                    if (target[0] == '/')
                        tbase = vfs_dentry_get(root_mount->mnt_root);
                    else
                        tbase = vfs_dentry_get(cur->d_parent ?
                                               cur->d_parent :
                                               root_mount->mnt_root);
                    vfs_dentry_put(cur);
                    rc = vfs_path_lookup(target, tbase, &resolved);
                    vfs_dentry_put(tbase);
                    if (rc < 0)
                        return -ENOENT;
                    cur = resolved;
                }
            }
        }
    }

    *out = cur;
    return 0;

ename:
    vfs_dentry_put(cur);
    return -ENAMETOOLONG;
eloop:
    vfs_dentry_put(cur);
    return -ELOOP;
enoent:
    vfs_dentry_put(cur);
    return -ENOENT;
}

static int vfs_path_lookup_flags(const char *path, struct vfs_dentry *base,
                                 struct vfs_dentry **out, bool follow_final);

int vfs_path_lookup(const char *path, struct vfs_dentry *base,
                    struct vfs_dentry **out)
{
    return vfs_path_lookup_flags(path, base, out, true);
}

/* Resolve a path against a directory file descriptor, following the
 * openat/fstatat rules: AT_FDCWD uses the task's cwd; a directory fd uses its
 * dentry. Returns a new-ref base dentry via *base (caller puts it). */
int vfs_dirfd_base(int dirfd, struct vfs_dentry **base)
{
    struct task *t = current_task();

    *base = NULL;
    if (dirfd == AT_FDCWD) {
        *base = vfs_cwd();
        return 0;
    }
    struct file *f = fd_get(t, dirfd);

    if (!f)
        return -EBADF;
    if (!vfs_file_is_fs(f) || !f->dentry || !f->dentry->d_inode) {
        file_put(f);
        return -ENOTDIR;
    }
    /* POSIX: the dirfd must refer to a directory. */
    if (!(f->dentry->d_inode->mode & VFS_IFDIR)) {
        file_put(f);
        return -ENOTDIR;
    }
    *base = vfs_dentry_get(f->dentry);
    file_put(f);
    return 0;
}

/* Like vfs_path_lookup, but the final component is not dereferenced if it is a
 * symlink: the caller gets the link's own dentry (readlink/lstat). */
int vfs_path_lookup_nofollow(const char *path, struct vfs_dentry *base,
                             struct vfs_dentry **out)
{
    return vfs_path_lookup_flags(path, base, out, false);
}

static int vfs_path_lookup_flags(const char *path, struct vfs_dentry *base,
                                 struct vfs_dentry **out, bool follow_final)
{
    struct vfs_dentry *cur;

    if (!path || !*path || !root_mount)
        return -ENOENT;

    if (path[0] == '/' || !base)
        cur = vfs_dentry_get(root_mount->mnt_root);
    else
        cur = vfs_dentry_get(base);

    return vfs_walk_rest(path, cur, out, follow_final);
}

int vfs_d_path(const struct vfs_dentry *d, char *buf, size_t size)
{
    char stack[VFS_PATH_MAX];
    const struct vfs_dentry *cur = d;
    size_t len = 1;         /* the leading '/' */
    size_t components = 0;
    size_t pos;

    if (!buf || !size)
        return -EINVAL;

    /* First pass: length of "/" plus every component name plus a '/' between
     * neighbours. A mount root has no parent; climb through its mountpoint
     * (e.g. ramfs at /tmp resolves as /tmp/...) exactly like ".." does. */
    for (;;) {
        if (cur->d_parent) {
            len += strlen(cur->d_name) + (components ? 1 : 0);
            components++;
            cur = cur->d_parent;
            continue;
        }
        struct vfs_mount *m = vfs_mount_at_root(cur);

        if (!m || !m->mnt_mountpoint) {
            /* The real root: its name "/" is the stack's leading slash and
             * there is nothing to its left, so it contributes no length. */
            break;
        }
        cur = m->mnt_mountpoint;
    }
    if (len >= sizeof(stack))
        return -ENAMETOOLONG;

    /* Second pass: fill from the end so the root component lands right
     * after '/'. */
    cur = d;
    pos = len;
    stack[len] = '\0';
    stack[0] = '/';
    for (;;) {
        if (cur->d_parent) {
            size_t nl = strlen(cur->d_name);

            pos -= nl;
            memcpy(stack + pos, cur->d_name, nl);
            if (pos > 1)
                stack[--pos] = '/';
            cur = cur->d_parent;
            continue;
        }
        struct vfs_mount *m = vfs_mount_at_root(cur);

        if (!m || !m->mnt_mountpoint)
            break;
        cur = m->mnt_mountpoint;
    }

    if (size <= strlen(stack))
        return -ERANGE;
    strlcpy(buf, stack, size);
    return (int)strlen(buf);
}

/* ------------------------------------------------------------- cwd ------ */

static struct vfs_dentry *vfs_task_cwd_base(void)
{
    struct task *t = current_task();

    if (!t || !t->cwd_dentry)
        return root_mount ? root_mount->mnt_root : NULL;
    return t->cwd_dentry;
}

struct vfs_dentry *vfs_cwd(void)
{
    return vfs_dentry_get(vfs_task_cwd_base());
}

int vfs_set_cwd(const char *path)
{
    struct task *t = current_task();
    struct vfs_dentry *d = NULL;
    int rc;

    if (!t)
        return -ESRCH;
    rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);
    if (rc < 0)
        return rc;
    if (!(d->d_inode->mode & VFS_IFDIR)) {
        vfs_dentry_put(d);
        return -ENOTDIR;
    }
    vfs_dentry_put(t->cwd_dentry);
    t->cwd_dentry = d;
    return 0;
}

/* fchdir(2): adopt an already-resolved directory dentry (a reference moves
 * in from the caller) as the task's cwd. Takes ownership of `d` even on the
 * error path. */
int vfs_set_cwd_dentry(struct vfs_dentry *d)
{
    struct task *t = current_task();

    if (!t) {
        vfs_dentry_put(d);
        return -ESRCH;
    }
    if (!d || !d->d_inode || !(d->d_inode->mode & VFS_IFDIR)) {
        vfs_dentry_put(d);
        return -ENOTDIR;
    }
    vfs_dentry_put(t->cwd_dentry);
    t->cwd_dentry = d;
    return 0;
}

int vfs_getcwd(char *buf, size_t size)
{
    struct vfs_dentry *base = vfs_task_cwd_base();

    if (!base)
        return -ENOENT;
    return vfs_d_path(base, buf, size);
}

/* Open a resolved dentry as a file. The file keeps one reference each on the
 * inode (file_alloc's private) and the dentry, both released by vfs_file_ops
 * on close. */
struct file *vfs_open_dentry(struct vfs_dentry *d, u32 flags)
{
    struct vfs_inode *in;

    if (!d || !d->d_inode)
        return NULL;
    in = d->d_inode;
    if (!in->i_fops)
        return NULL;
    return vfs_open_inode(in, flags);
}

struct file *vfs_open_inode(struct vfs_inode *in, u32 flags)
{
    struct file *f;

    if (!in || !in->i_fops)
        return NULL;
    f = file_alloc(in->i_fops, vfs_inode_get(in), flags);
    if (!f)
        return NULL;
    f->ino = in->ino;
    f->dentry = in->i_dentry ? vfs_dentry_get(in->i_dentry) : NULL;
    return f;
}

struct file *vfs_open_path(const char *path, u32 flags)
{
    struct vfs_dentry *d = NULL;
    struct file *f;
    int rc;

    rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);
    if (rc < 0)
        return NULL;
    f = vfs_open_dentry(d, flags);
    vfs_dentry_put(d);
    return f;
}

bool vfs_file_is_fs(const struct file *f)
{
    return f && f->dentry;
}

struct vfs_inode *vfs_file_inode(const struct file *f)
{
    if (!f)
        return NULL;
    if (f->dentry)
        return f->dentry->d_inode;
    return (struct vfs_inode *)f->private;
}

/* The file holds two references opened by vfs_open_*: one on the inode
 * (file_alloc's private) and one on the dentry it was opened through. Both
 * must be dropped here; the dentry's own put releases the inode reference it
 * holds. */

int vfs_file_release(struct file *f)
{
    if (!f)
        return 0;
    if (f->dentry)
        vfs_dentry_put(f->dentry);
    f->dentry = NULL;
    if (f->private)
        vfs_inode_put(f->private);
    f->private = NULL;
    return 0;
}

/* ---------------------------------------------- generic file operations ---- */

/* The shared file layer every filesystem driver uses. An open file is served
 * entirely through the inode's i_ops, so a driver only has to fill the inode
 * operation table; the file-level read/write/stat/readdir below are the same
 * for ramfs and frfs. */

static ssize_t vfs_file_read(struct file *f, void *buf, size_t count)
{
    struct vfs_inode *in = vfs_file_inode(f);
    ssize_t n;

    if (!in || !in->i_ops || !in->i_ops->read)
        return -EBADF;
    if (f->f_pos >= in->size)
        return 0;
    n = in->i_ops->read(in, f->f_pos, buf, count);
    if (n > 0)
        f->f_pos += (u64)n;
    return n;
}

static ssize_t vfs_file_write(struct file *f, const void *buf, size_t count)
{
    struct vfs_inode *in = vfs_file_inode(f);
    ssize_t n;

    if (!in || !in->i_ops || !in->i_ops->write)
        return -EROFS;
    n = in->i_ops->write(in, f->f_pos, buf, count);
    if (n > 0)
        f->f_pos += (u64)n;
    return n;
}

static int vfs_file_stat(struct file *f, struct kstat *st)
{
    struct vfs_inode *in = vfs_file_inode(f);

    if (!in || !in->i_ops || !in->i_ops->getattr)
        return -EBADF;
    return in->i_ops->getattr(in, st);
}

static int vfs_file_readdir(struct file *f, struct kdirent *out, size_t cap)
{
    struct vfs_inode *in = vfs_file_inode(f);

    if (!in || !(in->mode & VFS_IFDIR) || !in->i_ops || !in->i_ops->readdir)
        return -ENOTDIR;
    return in->i_ops->readdir(in, &f->f_pos, out, cap);
}

const struct file_ops vfs_file_ops = {
    .read    = vfs_file_read,
    .write   = vfs_file_write,
    .stat    = vfs_file_stat,
    .readdir = vfs_file_readdir,
    .release = vfs_file_release,
};

/* ----------------------------------------------- mutating ops (path) ---- */

/* Refuse a mutating operation when the target's superblock is mounted
 * read-only: POSIX reports EROFS, not EACCES, for a read-only mount. */
static int vfs_may_write(struct vfs_inode *in)
{
    if (!in || !in->i_sb)
        return -ENXIO;
    if (in->i_sb->s_flags & VFS_RDONLY)
        return -EROFS;
    return 0;
}

/* Resolve the parent of `path` against `base` and return it plus a leaf
 * dentry (inode may be NULL). The leaf is not in the dcache; the caller
 * frees both refs. */
static int vfs_path_lookup_parent_base(struct vfs_dentry *base,
                                       const char *path,
                                       struct vfs_dentry **parent,
                                       struct vfs_dentry **d)
{
    char dir[VFS_PATH_MAX];
    const char *slash, *last;
    struct vfs_dentry *pd = NULL;
    struct vfs_dentry *leaf;
    int rc;

    if (!path || !*path)
        return -ENOENT;

    slash = strrchr(path, '/');
    if (!slash) {
        pd = vfs_dentry_get(base);
        last = path;
    } else if (slash == path) {
        pd = vfs_dentry_get(root_mount->mnt_root);
        last = path + 1;
    } else {
        size_t dirlen = (size_t)(slash - path);

        if (dirlen >= sizeof(dir))
            return -ENAMETOOLONG;
        memcpy(dir, path, dirlen);
        dir[dirlen] = '\0';
        rc = vfs_path_lookup(dir, base, &pd);
        if (rc < 0)
            return rc;
        last = slash + 1;
    }
    if (!pd || !pd->d_inode || !(pd->d_inode->mode & VFS_IFDIR)) {
        vfs_dentry_put(pd);
        return -ENOTDIR;
    }
    leaf = vfs_dentry_create_internal(NULL, last, pd);
    if (!leaf) {
        vfs_dentry_put(pd);
        return -ENOMEM;
    }
    *parent = pd;
    *d = leaf;
    return 0;
}

/* cwd-relative wrapper, kept for the path-based mutating syscalls. */
int vfs_path_lookup_parent(const char *path, struct vfs_dentry **parent,
                           struct vfs_dentry **d)
{
    return vfs_path_lookup_parent_base(vfs_task_cwd_base(), path, parent, d);
}

int vfs_mkdir(const char *path, u32 mode)
{
    return vfs_mkdir_base(vfs_task_cwd_base(), path, mode);
}

int vfs_mkdir_base(struct vfs_dentry *base, const char *path, u32 mode)
{
    struct vfs_dentry *pd, *d;
    int rc = vfs_path_lookup_parent_base(base, path, &pd, &d);

    if (rc < 0)
        return rc;
    rc = vfs_may_write(pd->d_inode);
    if (rc < 0)
        goto out;
    if (!pd->d_inode->i_ops || !pd->d_inode->i_ops->mkdir)
        rc = -EACCES;
    else
        rc = pd->d_inode->i_ops->mkdir(pd->d_inode, d->d_name, mode);
out:
    vfs_dentry_put(d);
    vfs_dentry_put(pd);
    return rc;
}

int vfs_unlink(const char *path)
{
    return vfs_unlink_base(vfs_task_cwd_base(), path);
}

int vfs_unlink_base(struct vfs_dentry *base, const char *path)
{
    struct vfs_dentry *pd, *d;
    int rc = vfs_path_lookup_parent_base(base, path, &pd, &d);

    if (rc < 0)
        return rc;
    rc = vfs_may_write(pd->d_inode);
    if (rc < 0)
        goto out;
    if (!pd->d_inode->i_ops || !pd->d_inode->i_ops->unlink)
        rc = -EACCES;
    else {
        rc = pd->d_inode->i_ops->unlink(pd->d_inode, d->d_name);
        if (rc == 0)
            vfs_cache_remove(pd, d->d_name);
    }
out:
    vfs_dentry_put(d);
    vfs_dentry_put(pd);
    return rc;
}

int vfs_rmdir(const char *path)
{
    return vfs_rmdir_base(vfs_task_cwd_base(), path);
}

int vfs_rmdir_base(struct vfs_dentry *base, const char *path)
{
    struct vfs_dentry *pd, *d;
    int rc = vfs_path_lookup_parent_base(base, path, &pd, &d);

    if (rc < 0)
        return rc;
    rc = vfs_may_write(pd->d_inode);
    if (rc < 0)
        goto out;
    if (!pd->d_inode->i_ops || !pd->d_inode->i_ops->rmdir)
        rc = -EACCES;
    else {
        rc = pd->d_inode->i_ops->rmdir(pd->d_inode, d->d_name);
        if (rc == 0)
            vfs_cache_remove(pd, d->d_name);
    }
out:
    vfs_dentry_put(d);
    vfs_dentry_put(pd);
    return rc;
}

int vfs_rename(const char *oldpath, const char *newpath)
{
    return vfs_rename_base(vfs_task_cwd_base(), vfs_task_cwd_base(),
                           oldpath, newpath);
}

int vfs_rename_base(struct vfs_dentry *obase, struct vfs_dentry *nbase,
                    const char *oldpath, const char *newpath)
{
    struct vfs_dentry *opd, *od, *npd, *nd;
    int rc = vfs_path_lookup_parent_base(obase, oldpath, &opd, &od);

    if (rc < 0)
        return rc;
    rc = vfs_path_lookup_parent_base(nbase, newpath, &npd, &nd);
    if (rc < 0) {
        vfs_dentry_put(od);
        vfs_dentry_put(opd);
        return rc;
    }
    rc = vfs_may_write(opd->d_inode);
    if (rc < 0)
        goto out;
    rc = vfs_may_write(npd->d_inode);
    if (rc < 0)
        goto out;
    if (!opd->d_inode->i_ops || !opd->d_inode->i_ops->rename)
        rc = -EACCES;
    else {
        rc = opd->d_inode->i_ops->rename(opd->d_inode, od->d_name,
                                         npd->d_inode, nd->d_name);
        if (rc == 0) {
            /* The old name is gone; drop its cached dentry so it cannot pin
             * the inode (and its ramfs storage) forever. */
            vfs_cache_remove(opd, od->d_name);
        }
    }
out:
    vfs_dentry_put(nd);
    vfs_dentry_put(npd);
    vfs_dentry_put(od);
    vfs_dentry_put(opd);
    return rc;
}

int vfs_symlink(const char *target, const char *linkpath)
{
    struct vfs_dentry *pd, *d;
    int rc = vfs_path_lookup_parent(linkpath, &pd, &d);

    if (rc < 0)
        return rc;
    rc = vfs_may_write(pd->d_inode);
    if (rc < 0)
        goto out;
    if (!pd->d_inode->i_ops || !pd->d_inode->i_ops->symlink)
        rc = -EACCES;
    else
        rc = pd->d_inode->i_ops->symlink(pd->d_inode, d->d_name, target);
out:
    vfs_dentry_put(d);
    vfs_dentry_put(pd);
    return rc;
}

/* link(2): create a new directory entry `newpath` that shares the inode of
 * `oldpath`. The old path is resolved (following symlinks, like POSIX); the
 * new entry goes through the new parent's driver. */
int vfs_link(const char *oldpath, const char *newpath)
{
    struct vfs_dentry *src = NULL;
    struct vfs_dentry *npd, *nd;
    int rc = vfs_path_lookup(oldpath, vfs_task_cwd_base(), &src);

    if (rc < 0)
        return rc;
    rc = vfs_path_lookup_parent(newpath, &npd, &nd);
    if (rc < 0) {
        vfs_dentry_put(src);
        return rc;
    }
    rc = vfs_may_write(npd->d_inode);
    if (rc < 0)
        goto out;
    if (!npd->d_inode->i_ops || !npd->d_inode->i_ops->link)
        rc = -EACCES;
    else
        rc = npd->d_inode->i_ops->link(npd->d_inode, nd->d_name,
                                       src->d_inode);
out:
    vfs_dentry_put(nd);
    vfs_dentry_put(npd);
    vfs_dentry_put(src);
    return rc;
}

int vfs_readlink(const char *path, char *buf, size_t size)
{
    struct vfs_dentry *d = NULL;
    int rc = vfs_path_lookup_nofollow(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    if ((d->d_inode->mode & VFS_IFMT) != VFS_IFLNK)
        rc = -EINVAL;
    else if (!d->d_inode->i_ops || !d->d_inode->i_ops->readlink)
        rc = -EACCES;
    else
        rc = (int)d->d_inode->i_ops->readlink(d->d_inode, buf, size);
    vfs_dentry_put(d);
    return rc;
}

int vfs_truncate_path(const char *path, u64 size)
{
    struct vfs_dentry *d = NULL;
    int rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    rc = vfs_may_write(d->d_inode);
    if (rc < 0)
        goto out;
    if ((d->d_inode->mode & VFS_IFMT) != VFS_IFREG)
        rc = -EINVAL;
    else if (!d->d_inode->i_ops || !d->d_inode->i_ops->truncate)
        rc = -EACCES;
    else
        rc = d->d_inode->i_ops->truncate(d->d_inode, size);
out:
    vfs_dentry_put(d);
    return rc;
}

int vfs_setattr_path(const char *path, u32 mode, u32 uid, u32 gid)
{
    struct vfs_dentry *d = NULL;
    int rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    rc = vfs_may_write(d->d_inode);
    if (rc < 0)
        goto out;
    if (!d->d_inode->i_ops || !d->d_inode->i_ops->setattr)
        rc = -EACCES;
    else
        rc = d->d_inode->i_ops->setattr(d->d_inode, mode, uid, gid);
out:
    vfs_dentry_put(d);
    return rc;
}

int vfs_read_all_path(const char *path, void **buf, size_t *size)
{
    struct vfs_dentry *d = NULL;
    struct vfs_inode *in;
    void *p;
    ssize_t n;
    int rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    in = d->d_inode;
    if (!in || (in->mode & VFS_IFMT) != VFS_IFREG ||
        !in->i_ops || !in->i_ops->read) {
        rc = -EISDIR;
        goto out;
    }
    if (in->size > (u64)SIZE_MAX) {
        rc = -EFBIG;
        goto out;
    }
    p = kmalloc(in->size ? (size_t)in->size : 1);
    if (!p) {
        rc = -ENOMEM;
        goto out;
    }
    n = in->size ? in->i_ops->read(in, 0, p, (size_t)in->size) : 0;
    if (n < 0) {
        kfree(p, in->size ? (size_t)in->size : 1);
        rc = (int)n;
        goto out;
    }
    *buf = p;
    *size = (size_t)n;
    rc = 0;
out:
    vfs_dentry_put(d);
    return rc;
}

int vfs_creat_base(struct vfs_dentry *base, const char *path, u32 mode)
{
    struct vfs_dentry *pd, *d;
    struct vfs_inode *created = NULL;
    int rc = vfs_path_lookup_parent_base(base, path, &pd, &d);

    if (rc < 0)
        return rc;
    rc = vfs_may_write(pd->d_inode);
    if (rc < 0)
        goto out;
    if (!pd->d_inode->i_ops || !pd->d_inode->i_ops->create)
        rc = -EACCES;
    else {
        rc = pd->d_inode->i_ops->create(pd->d_inode, d->d_name, mode,
                                        &created);
        if (rc == 0 && created) {
            struct vfs_dentry *cached =
                vfs_cache_install(pd, d->d_name, created);

            if (!cached)
                rc = -ENOMEM;
            vfs_inode_put(created);
        }
    }
out:
    vfs_dentry_put(d);
    vfs_dentry_put(pd);
    return rc;
}

/* cwd-relative wrapper (used by the path-based open path). */
int vfs_creat(const char *path, u32 mode)
{
    return vfs_creat_base(vfs_task_cwd_base(), path, mode);
}

/* Called after block_init(): mount the FrFS root at / and a writable RAM
 * filesystem at /tmp. main.c calls this; the fs drivers register themselves
 * first so vfs_mount can find them.
 *
 * The first mount is special: there is no root yet, so vfs_path_lookup on the
 * "/" target would fail before the filesystem exists. The root driver builds
 * its superblock and root dentry directly; every later mount (including /tmp)
 * resolves its mountpoint through it. */
int vfs_mount_root(void)
{
    struct fs_type *fs = vfs_find_type("frfs");
    struct vfs_mount *mnt = NULL;
    int rc;

    if (root_mount)
        return 0;
    if (!fs)
        return -ENODEV;

    rc = fs->mount(fs, "", &mnt);
    if (rc < 0)
        return rc;
    if (!mnt || !mnt->mnt_root) {
        if (mnt)
            kfree(mnt, sizeof(*mnt));
        return -EIO;
    }
    mnt->mnt_mountpoint = NULL;         /* it is the root: no parent */
    mnt->mnt_flags = VFS_RDONLY;
    strlcpy(mnt->mnt_devname, "", sizeof(mnt->mnt_devname));
    list_add_tail(&mnt->mnt_global, &vfs_mounts_global);
    root_mount = mnt;

    rc = vfs_mount("ramfs", "", "/tmp", 0);
    if (rc < 0)
        klog_emit(KLOG_WARN, "vfs", "could not mount ramfs at /tmp: %d", rc);

    list_for_each_entry(mnt, &vfs_mounts_global, mnt_global)
        if (mnt->mnt_mountpoint &&
            !strcmp(mnt->mnt_mountpoint->d_name, "/tmp")) {
            tmp_mount = mnt;
            break;
        }
    return 0;
}