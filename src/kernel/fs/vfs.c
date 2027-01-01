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
 * are reused, except that a VFS_SHARED filesystem is asked each time and only keeps
 * the ones in use. Symlinks are followed up to VFS_SYMLINK_MAX. The dentry holds the
 * inode reference; an open file holds a dentry reference. A dentry also holds
 * its parent, so ".." and getcwd stay valid in a directory that was removed.
 *
 * Locking: one lock, vfs_lock(), serializes all of it, driver I/O included. It is a
 * spinlock because the block drivers poll, so there is nothing to sleep on. Once they
 * use interrupts it has to become one that sleeps, and finer.
 */
#include <vfs.h>
#include <klog.h>
#include <kstring.h>
#include <ktime.h>
#include <sched.h>
#include <process.h>
#include <uapi/errno.h>

static struct list_head vfs_types = LIST_HEAD_INIT(vfs_types);
static struct list_head vfs_mounts_global = LIST_HEAD_INIT(vfs_mounts_global);
static struct vfs_mount *root_mount;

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
    in->atime = in->mtime = in->ctime = ktime_realtime_ns();
    refcount_set(&in->i_refs, 1);
    list_init(&in->i_sb_list);
    if (sb) {
        vfs_lock();
        list_add_tail(&in->i_sb_list, &sb->s_inodes);
        vfs_unlock();
    }
    return in;
}

struct vfs_inode *vfs_inode_get(struct vfs_inode *in)
{
    if (in)
        refcount_inc(&in->i_refs);
    return in;
}

/* The final decrement happens under the lock, so a driver searching s_inodes
 * never finds an inode that is on its way out. */
void vfs_inode_put(struct vfs_inode *in)
{
    if (!in)
        return;
    vfs_lock();
    if (refcount_dec_and_test(&in->i_refs)) {
        list_del_init(&in->i_sb_list);
        if (in->i_ops && in->i_ops->iput)
            in->i_ops->iput(in);     /* driver state, and storage if unlinked */
        kfree(in, sizeof(*in));
    }
    vfs_unlock();
}

/* ------------------------------------------------------------- times ------- */

void vfs_touch_ctime(struct vfs_inode *in)
{
    in->ctime = ktime_realtime_ns();
}

void vfs_touch(struct vfs_inode *in)
{
    in->mtime = in->ctime = ktime_realtime_ns();
}

/* How old the access time gets before a read updates it. */
#define ATIME_MAX_AGE_NS (24ULL * 3600 * NSEC_PER_SEC)

/*
 * Note that the contents have been read. Storing that every time would turn each
 * read into a write, so it is done if the last access was before the last change,
 * which is what programs look at, or a day ago. Under vfs_lock().
 */
static void vfs_accessed(struct vfs_inode *in)
{
    u64 now = ktime_realtime_ns();

    if (in->i_sb->s_flags & (VFS_RDONLY | VFS_SHARED))
        return;                 /* the other side does it, if it is shared */
    if (in->atime > in->mtime && in->atime > in->ctime &&
        now - in->atime < ATIME_MAX_AGE_NS)
        return;
    in->atime = now;
    /* The read itself has worked, and a lost access time is not worth failing it. */
    if (in->i_ops->store)
        in->i_ops->store(in, VFS_ATTR_ATIME);
}

/* For what depends on attributes that somebody else may have changed. */
static void vfs_refresh(struct vfs_inode *in)
{
    if (in->i_ops->refresh)
        in->i_ops->refresh(in);
}

u64 vfs_inode_size(struct vfs_inode *in)
{
    u64 size;

    vfs_lock();
    vfs_refresh(in);
    size = in->size;
    vfs_unlock();
    return size;
}

void vfs_stat_inode(struct vfs_inode *in, struct kstat *st)
{
    memset(st, 0, sizeof(*st));
    vfs_lock();
    vfs_refresh(in);
    st->size = in->size;
    st->blksize = in->i_sb->s_blocksize;
    st->blocks = in->blocks;
    st->ino = in->ino;
    st->mode = in->mode;
    st->nlink = in->nlink;
    st->uid = in->uid;
    st->gid = in->gid;
    st->rdev = in->rdev;
    st->atime_sec = (s64)(in->atime / NSEC_PER_SEC);
    st->atime_nsec = in->atime % NSEC_PER_SEC;
    st->mtime_sec = (s64)(in->mtime / NSEC_PER_SEC);
    st->mtime_nsec = in->mtime % NSEC_PER_SEC;
    st->ctime_sec = (s64)(in->ctime / NSEC_PER_SEC);
    st->ctime_nsec = in->ctime % NSEC_PER_SEC;
    vfs_unlock();
}

/* ----------------------------------------------------------------- dentries */

/* Build a dentry, taking a reference on `in` and on `parent`; the caller owns
 * the result. Drivers use it for their root dentry. */
struct vfs_dentry *vfs_dentry_create(struct vfs_inode *in, const char *name,
                                     struct vfs_dentry *parent)
{
    struct vfs_dentry *d = kmalloc_zeroed(sizeof(*d));

    if (!d)
        return NULL;
    strlcpy(d->d_name, name, sizeof(d->d_name));
    d->d_parent = vfs_dentry_get(parent);
    d->d_inode = vfs_inode_get(in);
    d->d_sb = in->i_sb;
    refcount_set(&d->d_refs, 1);
    list_init(&d->d_child);
    list_init(&d->d_subdirs);
    list_init(&d->d_mounts);
    return d;
}

struct vfs_dentry *vfs_dentry_get(struct vfs_dentry *d)
{
    if (d)
        refcount_inc(&d->d_refs);
    return d;
}

/* Whether only the cache holds `d`, and has no reason to. A new user comes from the
 * cache, which takes the lock, or from a reference that there is already. */
static bool vfs_d_unused(struct vfs_dentry *d)
{
    return (d->d_sb->s_flags & VFS_SHARED) && !list_empty(&d->d_child) &&
           refcount_read(&d->d_refs) == 1;
}

/* Freeing a dentry drops its hold on the parent, which may free that too. */
void vfs_dentry_put(struct vfs_dentry *d)
{
    if (!d)
        return;
    vfs_lock();
    while (d) {
        struct vfs_dentry *parent = d->d_parent;

        if (!refcount_dec_and_test(&d->d_refs)) {
            if (!vfs_d_unused(d))
                break;
            list_del_init(&d->d_child);
            continue;           /* with the reference of the cache */
        }
        vfs_inode_put(d->d_inode);
        kfree(d, sizeof(*d));
        d = parent;
    }
    vfs_unlock();
}

/* Take a dentry whose name is gone out of the cache. */
static void vfs_d_drop(struct vfs_dentry *d)
{
    if (list_empty(&d->d_child))
        return;
    list_del_init(&d->d_child);
    vfs_dentry_put(d);
}

/* The same with everything below it. Who has one of these dentries open keeps it. */
static void vfs_d_drop_tree(struct vfs_dentry *top)
{
    vfs_dentry_get(top);
    while (!list_empty(&top->d_subdirs)) {
        struct vfs_dentry *d = top;

        while (!list_empty(&d->d_subdirs))
            d = list_entry(d->d_subdirs.next, struct vfs_dentry, d_child);
        vfs_d_drop(d);
    }
    vfs_d_drop(top);
    vfs_dentry_put(top);
}

static struct vfs_dentry *vfs_d_cached(struct vfs_dentry *dir, const char *name)
{
    struct vfs_dentry *d;

    list_for_each_entry(d, &dir->d_subdirs, d_child)
        if (!strcmp(d->d_name, name))
            return d;
    return NULL;
}

/* The child `name` of directory `dir`, from the cache or else the driver.
 * Mounts are not crossed. Returns a new reference in *out. */
static int vfs_child(struct vfs_dentry *dir, const char *name,
                     struct vfs_dentry **out)
{
    struct vfs_dentry *d = vfs_d_cached(dir, name);
    struct vfs_inode *in = NULL;
    int rc;

    if (d && d->d_inode->nlink == 0) {
        vfs_d_drop(d);          /* the driver has removed it */
        d = NULL;
    }
    /* What is mounted somewhere stays there, even if the directory goes. */
    if (d && (!(d->d_sb->s_flags & VFS_SHARED) || (d->d_flags & DCACHE_MOUNTED))) {
        *out = vfs_dentry_get(d);
        return 0;
    }

    if (!dir->d_inode->i_ops->lookup)
        return -ENOENT;
    rc = dir->d_inode->i_ops->lookup(dir->d_inode, name, &in);
    if (d && (rc == -ENOENT || (rc == 0 && in != d->d_inode))) {
        vfs_d_drop_tree(d);     /* somebody else has removed or replaced it */
        d = NULL;
    }
    if (rc < 0)
        return rc;
    if (d) {
        vfs_inode_put(in);
        *out = vfs_dentry_get(d);
        return 0;
    }
    d = vfs_dentry_create(in, name, dir);
    vfs_inode_put(in);          /* the dentry holds the inode now */
    if (!d)
        return -ENOMEM;
    list_add_tail(&d->d_child, &dir->d_subdirs);
    *out = vfs_dentry_get(d);   /* the first reference belongs to the cache */
    return 0;
}

/* Follow a rename: `d` is now `name` in `parent`. Moving the dentry rather than
 * dropping it keeps open files and working directories under their new path. */
static void vfs_d_move(struct vfs_dentry *d, struct vfs_dentry *parent,
                       const char *name)
{
    struct vfs_dentry *old = d->d_parent;

    list_del(&d->d_child);
    strlcpy(d->d_name, name, sizeof(d->d_name));
    d->d_parent = vfs_dentry_get(parent);
    list_add_tail(&d->d_child, &parent->d_subdirs);
    vfs_dentry_put(old);
}

/* ------------------------------------------------------------------ mounts */

static bool vfs_is_dir(const struct vfs_inode *in)
{
    return (in->mode & VFS_IFMT) == VFS_IFDIR;
}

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

/* Cross from a mountpoint to the root mounted on it. Consumes the reference on
 * `d` and returns one on the result. */
static struct vfs_dentry *vfs_follow_mount(struct vfs_dentry *d)
{
    while (d->d_flags & DCACHE_MOUNTED) {
        struct vfs_mount *m = vfs_mount_at_point(d);
        struct vfs_dentry *root;

        if (!m || !m->mnt_root)
            break;
        root = vfs_dentry_get(m->mnt_root);
        vfs_dentry_put(d);
        d = root;
    }
    return d;
}

static int vfs_mount_locked(const char *fstype, const char *devname,
                            const char *target, u32 flags)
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
    if (!vfs_is_dir(mp->d_inode)) {
        vfs_dentry_put(mp);
        return -ENOTDIR;
    }
    /* Cannot mount over an existing mount (no stacking yet). The lookup has
     * crossed it already, so what it returned is that mount's root. */
    if (vfs_mount_at_root(mp)) {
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
    mnt->mnt_sb->s_flags |= flags & VFS_RDONLY;
    if (devname)
        strlcpy(mnt->mnt_devname, devname, sizeof(mnt->mnt_devname));
    list_add_tail(&mnt->mnt_child, &mp->d_mounts);
    list_add_tail(&mnt->mnt_global, &vfs_mounts_global);
    mp->d_flags |= DCACHE_MOUNTED;
    return 0;
}

int vfs_mount(const char *fstype, const char *devname, const char *target,
              u32 flags)
{
    int rc;

    vfs_lock();
    rc = vfs_mount_locked(fstype, devname, target, flags);
    vfs_unlock();
    return rc;
}

/* --------------------------------------------------------------- path walk */

/* The directory above `d`, crossing out of mounts. The root is its own parent.
 * Returns a new reference. */
static struct vfs_dentry *vfs_parent(struct vfs_dentry *d)
{
    struct vfs_dentry *cur = d;

    while (!cur->d_parent) {
        struct vfs_mount *m = vfs_mount_at_root(cur);

        if (!m || !m->mnt_mountpoint)
            return vfs_dentry_get(d);
        cur = m->mnt_mountpoint;
    }
    return vfs_follow_mount(vfs_dentry_get(cur->d_parent));
}

/* Build the path that replaces a symlink: its target, then `rest`. The result
 * is a VFS_PATH_MAX kmalloc buffer. */
static int vfs_expand_link(struct vfs_inode *link, const char *rest, char **out)
{
    size_t rest_len = strlen(rest);
    ssize_t n;
    char *buf;

    if (!link->i_ops->readlink)
        return -EACCES;
    buf = kmalloc(VFS_PATH_MAX);
    if (!buf)
        return -ENOMEM;
    n = link->i_ops->readlink(link, buf, VFS_PATH_MAX - 1);
    if (n == 0)
        n = -ENOENT;
    else if (n > 0 && (size_t)n + 1 + rest_len >= VFS_PATH_MAX)
        n = -ENAMETOOLONG;
    if (n < 0) {
        kfree(buf, VFS_PATH_MAX);
        return (int)n;
    }
    buf[n] = '/';
    memcpy(buf + n + 1, rest, rest_len + 1);
    if (!rest_len)
        buf[n] = '\0';
    *out = buf;
    return 0;
}

/*
 * Resolve `path` from `base` (or the root, if it is absolute). When follow_final
 * is false, a symlink in the last component is returned itself (readlink and
 * lstat). A symlink restarts the loop on its expanded path instead of recursing,
 * so a chain of them costs no kernel stack.
 */
static int vfs_walk(const char *path, struct vfs_dentry *base,
                    struct vfs_dentry **out, bool follow_final)
{
    struct vfs_dentry *cur, *next;
    char name[VFS_NAME_MAX + 1];
    const char *p = path;
    char *expanded = NULL;
    int hops = 0;
    int rc = 0;

    if (!path || !*path || !root_mount)
        return -ENOENT;
    cur = vfs_dentry_get(*path == '/' || !base ? root_mount->mnt_root : base);

    for (;;) {
        size_t len = 0;

        while (*p == '/')
            p++;
        if (!*p)
            break;
        while (*p && *p != '/') {
            if (len == VFS_NAME_MAX) {
                rc = -ENAMETOOLONG;
                goto out;
            }
            name[len++] = *p++;
        }
        name[len] = '\0';
        while (*p == '/')
            p++;

        if (!vfs_is_dir(cur->d_inode)) {
            rc = -ENOTDIR;
            goto out;
        }
        if (!strcmp(name, "."))
            continue;
        if (!strcmp(name, "..")) {
            next = vfs_parent(cur);
        } else {
            rc = vfs_child(cur, name, &next);
            if (rc < 0)
                goto out;
            next = vfs_follow_mount(next);
        }

        if ((next->d_inode->mode & VFS_IFMT) == VFS_IFLNK &&
            (*p || follow_final)) {
            char *buf = NULL;

            rc = ++hops > VFS_SYMLINK_MAX
                 ? -ELOOP : vfs_expand_link(next->d_inode, p, &buf);
            vfs_dentry_put(next);
            if (rc < 0)
                goto out;
            kfree(expanded, VFS_PATH_MAX);
            p = expanded = buf;
            /* A relative target starts in the link's own directory: `cur`. */
            if (*p == '/') {
                vfs_dentry_put(cur);
                cur = vfs_dentry_get(root_mount->mnt_root);
            }
            continue;
        }
        vfs_dentry_put(cur);
        cur = next;
    }

out:
    kfree(expanded, VFS_PATH_MAX);
    if (rc < 0)
        vfs_dentry_put(cur);
    else
        *out = cur;
    return rc;
}

int vfs_path_lookup(const char *path, struct vfs_dentry *base,
                    struct vfs_dentry **out)
{
    int rc;

    vfs_lock();
    rc = vfs_walk(path, base, out, true);
    vfs_unlock();
    return rc;
}

/* Like vfs_path_lookup, but the final component is not dereferenced if it is a
 * symlink: the caller gets the link's own dentry (readlink/lstat). */
int vfs_path_lookup_nofollow(const char *path, struct vfs_dentry *base,
                             struct vfs_dentry **out)
{
    int rc;

    vfs_lock();
    rc = vfs_walk(path, base, out, false);
    vfs_unlock();
    return rc;
}

/* Resolve a path against a directory file descriptor, following the
 * openat/fstatat rules: AT_FDCWD uses the task's cwd; a directory fd uses its
 * dentry. Returns a new-ref base dentry via *base (caller puts it). */
int vfs_dirfd_base(int dirfd, struct vfs_dentry **base)
{
    struct task *t = current_task();
    struct file *f;

    *base = NULL;
    if (dirfd == AT_FDCWD) {
        *base = vfs_cwd();
        return 0;
    }
    f = fd_get(t, dirfd);
    if (!f)
        return -EBADF;
    /* POSIX: the dirfd must refer to a directory. */
    if (!vfs_file_is_fs(f) || !vfs_is_dir(f->dentry->d_inode)) {
        file_put(f);
        return -ENOTDIR;
    }
    *base = vfs_dentry_get(f->dentry);
    file_put(f);
    return 0;
}

static int vfs_d_path_locked(const struct vfs_dentry *d, char *buf,
                             size_t size)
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

int vfs_d_path(const struct vfs_dentry *d, char *buf, size_t size)
{
    int rc;

    vfs_lock();
    rc = vfs_d_path_locked(d, buf, size);
    vfs_unlock();
    return rc;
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
    if (!vfs_is_dir(d->d_inode)) {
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
    if (!d || !d->d_inode || !vfs_is_dir(d->d_inode)) {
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
 * on close. A device gives a file of its own instead. */
int vfs_open_dentry(struct vfs_dentry *d, u32 flags, struct file **out)
{
    struct vfs_inode *in = d->d_inode;
    struct file *f;
    int rc;

    if (in->i_ops->open) {
        vfs_lock();
        rc = in->i_ops->open(in, flags, out);
        vfs_unlock();
        return rc;
    }
    if (!in->i_fops)
        return -ENXIO;
    if (in->i_ops->prepare) {
        vfs_lock();
        rc = in->i_ops->prepare(in, flags);
        vfs_unlock();
        if (rc < 0)
            return rc;
    }
    f = file_alloc(in->i_fops, in, flags);
    if (!f)
        return -ENOMEM;
    vfs_inode_get(in);
    f->ino = in->ino;
    f->dentry = vfs_dentry_get(d);
    *out = f;
    return 0;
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
    struct vfs_inode *in = f->private;

    vfs_dentry_put(f->dentry);
    vfs_inode_put(in);
    f->dentry = NULL;
    f->private = NULL;
    return 0;
}

/* ---------------------------------------------- generic file operations ---- */

/* The shared file layer every filesystem driver uses. An open file is served
 * entirely through the inode's i_ops, so a driver only has to fill the inode
 * operation table; the file-level read/write/stat/readdir below are the same
 * for all of them. The caller holds pos_lock, which orders before
 * vfs_lock(). */

static ssize_t vfs_file_read(struct file *f, void *buf, size_t count)
{
    struct vfs_inode *in = vfs_file_inode(f);
    ssize_t n;

    if (!in || !in->i_ops->read)
        return -EBADF;
    if (vfs_is_dir(in))
        return -EISDIR;
    vfs_lock();
    n = in->i_ops->read(in, f->f_pos, buf, count);
    if (n > 0)
        vfs_accessed(in);
    vfs_unlock();
    if (n > 0)
        f->f_pos += (u64)n;
    return n;
}

static ssize_t vfs_file_write(struct file *f, const void *buf, size_t count)
{
    struct vfs_inode *in = vfs_file_inode(f);
    ssize_t n;

    if (!in || !in->i_ops->write)
        return -EROFS;
    vfs_lock();
    /* Under the lock, so two appenders cannot pick the same offset. */
    if (__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE) & O_APPEND) {
        vfs_refresh(in);
        f->f_pos = in->size;
    }
    n = in->i_ops->write(in, f->f_pos, buf, count);
    vfs_unlock();
    if (n > 0)
        f->f_pos += (u64)n;
    return n;
}

static int vfs_file_stat(struct file *f, struct kstat *st)
{
    struct vfs_inode *in = vfs_file_inode(f);

    if (!in)
        return -EBADF;
    vfs_stat_inode(in, st);
    return 0;
}

static int vfs_file_readdir(struct file *f, struct kdirent *out, size_t cap)
{
    struct vfs_inode *in = vfs_file_inode(f);
    int rc;

    if (!in || !vfs_is_dir(in) || !in->i_ops->readdir)
        return -ENOTDIR;
    vfs_lock();
    rc = in->i_ops->readdir(in, &f->f_pos, out, cap);
    if (rc > 0)
        vfs_accessed(in);
    vfs_unlock();
    return rc;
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

/* Resolve everything before the last component of `path`, which must be a live
 * directory, and copy that component to `name`. Trailing slashes are ignored;
 * for "/" the name is empty. Returns a new reference in *parent. */
static int vfs_lookup_parent(struct vfs_dentry *base, const char *path,
                             struct vfs_dentry **parent,
                             char name[VFS_NAME_MAX + 1])
{
    struct vfs_dentry *pd = NULL;
    size_t end, start;
    int rc;

    if (!path || !*path)
        return -ENOENT;
    end = strlen(path);
    while (end && path[end - 1] == '/')
        end--;
    start = end;
    while (start && path[start - 1] != '/')
        start--;
    if (end - start > VFS_NAME_MAX)
        return -ENAMETOOLONG;

    if (start == 0) {
        rc = vfs_walk(*path == '/' ? "/" : ".", base, &pd, true);
    } else {
        char *dir = kmalloc(start + 1);

        if (!dir)
            return -ENOMEM;
        memcpy(dir, path, start);
        dir[start] = '\0';
        rc = vfs_walk(dir, base, &pd, true);
        kfree(dir, start + 1);
    }
    if (rc < 0)
        return rc;
    if (!vfs_is_dir(pd->d_inode))
        rc = -ENOTDIR;
    else if (!pd->d_inode->nlink)
        rc = -ENOENT;               /* removed, but still somebody's cwd */
    if (rc < 0) {
        vfs_dentry_put(pd);
        return rc;
    }
    memcpy(name, path + start, end - start);
    name[end - start] = '\0';
    *parent = pd;
    return 0;
}

/* "", "." and ".." name a directory that exists but is not an entry that can be
 * created, removed or renamed. */
static bool vfs_name_special(const char *name)
{
    return !*name || !strcmp(name, ".") || !strcmp(name, "..");
}

/*
 * Prepare to add `path`: *parent is its writable directory (referenced) and
 * `name` its new entry, which does not exist yet.
 */
static int vfs_prepare_new(struct vfs_dentry *base, const char *path,
                           struct vfs_dentry **parent,
                           char name[VFS_NAME_MAX + 1])
{
    struct vfs_dentry *pd, *old = NULL;
    int rc = vfs_lookup_parent(base, path, &pd, name);

    if (rc < 0)
        return rc;
    rc = vfs_name_special(name) ? -EEXIST : vfs_child(pd, name, &old);
    if (rc == 0) {
        vfs_dentry_put(old);
        rc = -EEXIST;
    } else if (rc == -ENOENT) {
        rc = vfs_may_write(pd->d_inode);
    }
    if (rc < 0) {
        vfs_dentry_put(pd);
        return rc;
    }
    *parent = pd;
    return 0;
}

int vfs_mkdir(const char *path, u32 mode)
{
    return vfs_mkdir_base(vfs_task_cwd_base(), path, mode);
}

int vfs_mkdir_base(struct vfs_dentry *base, const char *path, u32 mode)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *pd;
    int rc;

    vfs_lock();
    rc = vfs_prepare_new(base, path, &pd, name);
    if (rc == 0) {
        struct vfs_inode *dir = pd->d_inode;

        rc = dir->i_ops->mkdir ? dir->i_ops->mkdir(dir, name, mode) : -EACCES;
        vfs_dentry_put(pd);
    }
    vfs_unlock();
    return rc;
}

int vfs_creat_base(struct vfs_dentry *base, const char *path, u32 mode,
                   struct vfs_dentry **out)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *pd;
    int rc;

    if (path && *path && path[strlen(path) - 1] == '/')
        return -EISDIR;
    vfs_lock();
    rc = vfs_prepare_new(base, path, &pd, name);
    if (rc == 0) {
        struct vfs_inode *dir = pd->d_inode;
        struct vfs_inode *in = NULL;

        rc = dir->i_ops->create ? dir->i_ops->create(dir, name, mode, &in)
                                : -EACCES;
        /* While `in` is held, the driver finds it again with all that it has. */
        if (rc == 0)
            rc = vfs_child(pd, name, out);
        vfs_inode_put(in);
        vfs_dentry_put(pd);
    }
    vfs_unlock();
    return rc;
}

int vfs_symlink(const char *target, const char *linkpath)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *pd;
    int rc;

    if (!*target)
        return -ENOENT;
    vfs_lock();
    rc = vfs_prepare_new(vfs_task_cwd_base(), linkpath, &pd, name);
    if (rc == 0) {
        struct vfs_inode *dir = pd->d_inode;

        rc = dir->i_ops->symlink ? dir->i_ops->symlink(dir, name, target)
                                 : -EACCES;
        vfs_dentry_put(pd);
    }
    vfs_unlock();
    return rc;
}

/* link(2): create a new directory entry `newpath` that shares the inode of
 * `oldpath`. The old path is resolved (following symlinks, like POSIX); the
 * new entry goes through the new parent's driver. */
int vfs_link(const char *oldpath, const char *newpath)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *src = NULL, *pd = NULL;
    int rc;

    vfs_lock();
    rc = vfs_walk(oldpath, vfs_task_cwd_base(), &src, true);
    if (rc < 0)
        goto out;
    rc = vfs_prepare_new(vfs_task_cwd_base(), newpath, &pd, name);
    if (rc < 0)
        goto out;
    if (vfs_is_dir(src->d_inode))
        rc = -EPERM;
    else if (src->d_sb != pd->d_sb)
        rc = -EXDEV;
    else if (!pd->d_inode->i_ops->link)
        rc = -EACCES;
    else
        rc = pd->d_inode->i_ops->link(pd->d_inode, name, src->d_inode);
out:
    vfs_dentry_put(pd);
    vfs_dentry_put(src);
    vfs_unlock();
    return rc;
}

static int vfs_remove(struct vfs_dentry *base, const char *path, bool want_dir)
{
    char name[VFS_NAME_MAX + 1];
    struct vfs_dentry *pd = NULL, *d = NULL;
    const struct inode_ops *ops;
    int rc;

    vfs_lock();
    rc = vfs_lookup_parent(base, path, &pd, name);
    if (rc < 0)
        goto out;
    if (vfs_name_special(name)) {
        rc = !want_dir ? -EISDIR
           : !*name    ? -EBUSY
           : name[1]   ? -ENOTEMPTY    /* ".." holds at least this directory */
           : -EINVAL;
        goto out;
    }
    rc = vfs_child(pd, name, &d);
    if (rc < 0)
        goto out;
    rc = vfs_may_write(pd->d_inode);
    if (rc < 0)
        goto out;
    if (d->d_flags & DCACHE_MOUNTED) {
        rc = -EBUSY;
        goto out;
    }
    if (vfs_is_dir(d->d_inode) != want_dir) {
        rc = want_dir ? -ENOTDIR : -EISDIR;
        goto out;
    }
    ops = pd->d_inode->i_ops;
    if (want_dir)
        rc = ops->rmdir ? ops->rmdir(pd->d_inode, name) : -EACCES;
    else
        rc = ops->unlink ? ops->unlink(pd->d_inode, name) : -EACCES;
    if (rc == 0)
        vfs_d_drop(d);
out:
    vfs_dentry_put(d);
    vfs_dentry_put(pd);
    vfs_unlock();
    return rc;
}

int vfs_unlink(const char *path)
{
    return vfs_unlink_base(vfs_task_cwd_base(), path);
}

int vfs_unlink_base(struct vfs_dentry *base, const char *path)
{
    return vfs_remove(base, path, false);
}

int vfs_rmdir(const char *path)
{
    return vfs_rmdir_base(vfs_task_cwd_base(), path);
}

int vfs_rmdir_base(struct vfs_dentry *base, const char *path)
{
    return vfs_remove(base, path, true);
}

int vfs_rename(const char *oldpath, const char *newpath)
{
    return vfs_rename_base(vfs_task_cwd_base(), vfs_task_cwd_base(),
                           oldpath, newpath);
}

/* Whether renaming `src` to a name in `dir`, currently `dst` or NULL, is
 * allowed. Returns 0, or -errno. */
static int vfs_may_rename(const struct vfs_dentry *src,
                          const struct vfs_dentry *dir,
                          const struct vfs_dentry *dst)
{
    if ((src->d_flags | (dst ? dst->d_flags : 0)) & DCACHE_MOUNTED)
        return -EBUSY;
    /* A directory cannot move into itself or below. */
    for (const struct vfs_dentry *p = dir; p; p = p->d_parent)
        if (p == src)
            return -EINVAL;
    if (dst && vfs_is_dir(src->d_inode) != vfs_is_dir(dst->d_inode))
        return vfs_is_dir(dst->d_inode) ? -EISDIR : -ENOTDIR;
    return 0;
}

int vfs_rename_base(struct vfs_dentry *obase, struct vfs_dentry *nbase,
                    const char *oldpath, const char *newpath)
{
    char oname[VFS_NAME_MAX + 1], nname[VFS_NAME_MAX + 1];
    struct vfs_dentry *opd = NULL, *npd = NULL, *src = NULL, *dst = NULL;
    int rc;

    vfs_lock();
    rc = vfs_lookup_parent(obase, oldpath, &opd, oname);
    if (rc < 0)
        goto out;
    rc = vfs_lookup_parent(nbase, newpath, &npd, nname);
    if (rc < 0)
        goto out;
    if (vfs_name_special(oname) || vfs_name_special(nname)) {
        rc = -EBUSY;
        goto out;
    }
    rc = vfs_child(opd, oname, &src);
    if (rc < 0)
        goto out;
    rc = vfs_child(npd, nname, &dst);
    if (rc < 0 && rc != -ENOENT)
        goto out;
    if (opd->d_sb != npd->d_sb) {
        rc = -EXDEV;
        goto out;
    }
    rc = vfs_may_write(opd->d_inode);
    if (rc < 0)
        goto out;
    if (dst && dst->d_inode == src->d_inode)
        goto out;                   /* two names for one file: nothing to do */
    rc = vfs_may_rename(src, npd, dst);
    if (rc < 0)
        goto out;
    if (!opd->d_inode->i_ops->rename) {
        rc = -EACCES;
        goto out;
    }
    rc = opd->d_inode->i_ops->rename(opd->d_inode, oname, npd->d_inode, nname);
    if (rc == 0) {
        if (dst)
            vfs_d_drop(dst);
        vfs_d_move(src, npd, nname);
    }
out:
    vfs_dentry_put(dst);
    vfs_dentry_put(src);
    vfs_dentry_put(npd);
    vfs_dentry_put(opd);
    vfs_unlock();
    return rc;
}

int vfs_readlink(const char *path, char *buf, size_t size)
{
    struct vfs_dentry *d = NULL;
    int rc;

    vfs_lock();
    rc = vfs_walk(path, vfs_task_cwd_base(), &d, false);
    if (rc < 0)
        goto out;
    if ((d->d_inode->mode & VFS_IFMT) != VFS_IFLNK)
        rc = -EINVAL;
    else if (!d->d_inode->i_ops->readlink)
        rc = -EACCES;
    else
        rc = (int)d->d_inode->i_ops->readlink(d->d_inode, buf, size);
    vfs_dentry_put(d);
out:
    vfs_unlock();
    return rc;
}

/* A driver without fsync has no storage behind it, so there is nothing to do. */
int vfs_fsync_inode(struct vfs_inode *in)
{
    int rc;

    if (!in->i_ops->fsync)
        return 0;
    vfs_lock();
    rc = in->i_ops->fsync(in);
    vfs_unlock();
    return rc;
}

/* sync(2): flush every mounted filesystem. It has no way to report an error to
 * its caller, so a failure is logged. */
void vfs_sync(void)
{
    struct vfs_mount *m;

    vfs_lock();
    list_for_each_entry(m, &vfs_mounts_global, mnt_global) {
        int rc = vfs_fsync_inode(m->mnt_sb->s_root_inode);

        if (rc < 0)
            klog_emit(KLOG_ERROR, "vfs", "sync of %s failed: %d",
                      m->mnt_sb->s_name, rc);
    }
    vfs_unlock();
}

void vfs_stop(void)
{
    struct vfs_mount *m;

    vfs_sync();
    vfs_lock();
    list_for_each_entry(m, &vfs_mounts_global, mnt_global) {
        struct vfs_super *sb = m->mnt_sb;
        int rc = 0;

        if (sb->s_ops && sb->s_ops->stop && !(sb->s_flags & VFS_RDONLY))
            rc = sb->s_ops->stop(sb);
        if (rc < 0)
            klog_emit(KLOG_ERROR, "vfs", "could not stop %s: %d", sb->s_name, rc);
    }
    vfs_unlock();
}

/* What a program has written is on the disk after this time, even if it does not ask
 * for it. */
#define WRITEBACK_INTERVAL_NS (5ULL * NSEC_PER_SEC)

static void vfs_writeback_thread(void *arg)
{
    struct waiter w;

    (void)arg;
    waiter_init(&w);
    for (;;) {
        struct vfs_mount *m;

        waiter_reset(&w);
        waiter_sleep(&w, ktime_mono_ns() + WRITEBACK_INTERVAL_NS);
        vfs_lock();
        list_for_each_entry(m, &vfs_mounts_global, mnt_global) {
            struct vfs_super *sb = m->mnt_sb;

            /* A driver says itself what went wrong. */
            if (sb->s_ops && sb->s_ops->writeback && !(sb->s_flags & VFS_RDONLY))
                sb->s_ops->writeback(sb);
        }
        vfs_unlock();
    }
}

void vfs_start_writeback(void)
{
    struct task *t = task_create_kernel(vfs_writeback_thread, NULL, "writeback");

    if (!t) {
        klog_emit(KLOG_ERROR, "vfs", "no memory for the writeback thread");
        return;
    }
    sched_add(t);
}

int vfs_truncate_inode(struct vfs_inode *in, u64 size)
{
    int rc = vfs_may_write(in);

    if (rc < 0)
        return rc;
    if (vfs_is_dir(in))
        return -EISDIR;
    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EINVAL;
    if (!in->i_ops->truncate)
        return -EACCES;
    vfs_lock();
    rc = in->i_ops->truncate(in, size);
    vfs_unlock();
    return rc;
}

int vfs_fallocate_inode(struct vfs_inode *in, u32 mode, u64 off, u64 len)
{
    int rc = vfs_may_write(in);

    if (rc < 0)
        return rc;
    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return vfs_is_dir(in) ? -EISDIR : -ENODEV;
    if (!in->i_ops->fallocate)
        return -EOPNOTSUPP;
    vfs_lock();
    rc = in->i_ops->fallocate(in, mode, off, len);
    vfs_unlock();
    return rc;
}

int vfs_truncate_path(const char *path, u64 size)
{
    struct vfs_dentry *d = NULL;
    int rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    rc = vfs_truncate_inode(d->d_inode, size);
    vfs_dentry_put(d);
    return rc;
}

int vfs_setattr_inode(struct vfs_inode *in, const struct vfs_attr *attr)
{
    int rc = vfs_may_write(in);

    /* A request to change nothing does not even change the ctime. */
    if (rc < 0 || !attr->valid)
        return rc;
    vfs_lock();
    if (attr->valid & VFS_ATTR_MODE)
        in->mode = (in->mode & VFS_IFMT) | (attr->mode & 07777);
    if (attr->valid & VFS_ATTR_UID)
        in->uid = attr->uid;
    if (attr->valid & VFS_ATTR_GID)
        in->gid = attr->gid;
    if (attr->valid & VFS_ATTR_ATIME)
        in->atime = attr->atime;
    if (attr->valid & VFS_ATTR_MTIME)
        in->mtime = attr->mtime;
    vfs_touch_ctime(in);
    if (in->i_ops->store)
        rc = in->i_ops->store(in, attr->valid);
    vfs_unlock();
    return rc;
}

int vfs_setattr_path(const char *path, const struct vfs_attr *attr)
{
    struct vfs_dentry *d = NULL;
    int rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    rc = vfs_setattr_inode(d->d_inode, attr);
    vfs_dentry_put(d);
    return rc;
}

/* Read a whole regular file into a kmalloc buffer of max(*size, 1) bytes. The
 * lock is dropped between chunks so a large program does not hold off every
 * other task; a file that changes meanwhile fails rather than coming up short. */
#define VFS_READ_CHUNK (64u * 1024u)

int vfs_read_all_path(const char *path, void **buf, size_t *size)
{
    struct vfs_dentry *d = NULL;
    struct vfs_inode *in;
    size_t len, done = 0;
    u8 *p;
    int rc = vfs_path_lookup(path, vfs_task_cwd_base(), &d);

    if (rc < 0)
        return rc;
    in = d->d_inode;
    if ((in->mode & VFS_IFMT) != VFS_IFREG || !in->i_ops->read) {
        rc = -EISDIR;
        goto out;
    }
    len = (size_t)in->size;
    p = kmalloc(len ? len : 1);
    if (!p) {
        rc = -ENOMEM;
        goto out;
    }
    while (done < len) {
        size_t n = len - done > VFS_READ_CHUNK ? VFS_READ_CHUNK : len - done;
        ssize_t got;

        vfs_lock();
        got = in->i_ops->read(in, done, p + done, n);
        vfs_unlock();
        if (got <= 0) {
            kfree(p, len);
            rc = got < 0 ? (int)got : -EIO;
            goto out;
        }
        done += (size_t)got;
    }
    *buf = p;
    *size = len;
out:
    vfs_dentry_put(d);
    return rc;
}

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

    if (root_mount)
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
    root_mount = mnt;

    rc = vfs_mount("ramfs", "", "/tmp", 0);
    if (rc < 0)
        klog_emit(KLOG_WARN, "vfs", "could not mount ramfs at /tmp: %d", rc);
    rc = vfs_mount("devfs", "", "/dev", 0);
    if (rc < 0)
        klog_emit(KLOG_WARN, "vfs", "could not mount devfs at /dev: %d", rc);
    return 0;
}
