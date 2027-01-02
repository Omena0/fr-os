/*
 * ramfs.c - a filesystem in memory, such as /tmp.
 *
 * The contents of the files are in the page cache, and stay there because there is no
 * storage to read them from again. A directory is a list of its names, in the order in
 * which they were added. All names of a filesystem are also in one hash table.
 *
 * The VFS calls every operation under vfs_lock(), so none of this needs a lock of its own.
 */
#include <hashtable.h>
#include <kstring.h>
#include <module.h>
#include <pagecache.h>
#include <pmm.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>
#include <vfs.h>
#include <vmm.h>

#define RAMFS_MAGIC    0x53464152u      /* "RAFS" */
#define RAMFS_MAX_SIZE (1ULL << 46)
#define HASH_BUCKETS   1024u

/* A name in a directory. */
struct ramfs_entry {
    struct vfs_inode *dir;
    struct vfs_inode *inode;            /* with a reference */
    struct list_head list;              /* of the directory */
    struct list_head hash;
    u64 number;                         /* gets larger in the list, for readdir */
    u32 name_len;
    char name[];
};

struct ramfs_dir {
    struct list_head entries;
    u64 next_number;
};

struct ramfs_super {
    struct vfs_super sb;
    struct hash_table names;
    struct list_head orphans;           /* entries of directories that are gone */
    bool releasing;                     /* somebody goes through them already */
};

static const struct inode_ops ramfs_inode_ops;

static bool is_dir(const struct vfs_inode *in)
{
    return (in->mode & VFS_IFMT) == VFS_IFDIR;
}

static struct ramfs_dir *dir_of(const struct vfs_inode *in)
{
    return in->i_private;
}

static struct ramfs_super *super_of(const struct vfs_inode *in)
{
    return in->i_sb->s_private;
}

/* ---------------------------------------------------------------- names ----- */

static struct list_head *bucket_of(const struct vfs_inode *dir, const char *name)
{
    return hash_bucket(&super_of(dir)->names, hash_name(dir->ino, name));
}

static struct ramfs_entry *find(const struct vfs_inode *dir, const char *name)
{
    struct ramfs_entry *e;

    list_for_each_entry(e, bucket_of(dir, name), hash)
        if (e->dir == dir && !strcmp(e->name, name))
            return e;
    return NULL;
}

static struct ramfs_entry *entry_create(const char *name)
{
    size_t len = strlen(name);
    struct ramfs_entry *e = kmalloc(sizeof(*e) + len + 1);

    if (!e)
        return NULL;
    e->name_len = (u32)len;
    memcpy(e->name, name, len + 1);
    return e;
}

static void entry_free(struct ramfs_entry *e)
{
    kfree(e, sizeof(*e) + e->name_len + 1);
}

/* Put an entry in a directory, for an inode. */
static void entry_add(struct vfs_inode *dir, struct ramfs_entry *e, struct vfs_inode *in)
{
    e->dir = dir;
    e->inode = vfs_inode_get(in);
    e->number = ++dir_of(dir)->next_number;
    list_add_tail(&e->list, &dir_of(dir)->entries);
    list_add(&e->hash, bucket_of(dir, e->name));
    in->nlink++;
    if (is_dir(in))
        dir->nlink++;                   /* the ".." in it */
    vfs_touch(dir);
    vfs_touch_ctime(in);
}

static void entry_remove(struct ramfs_entry *e)
{
    struct vfs_inode *dir = e->dir, *in = e->inode;

    list_del(&e->list);
    list_del(&e->hash);
    in->nlink--;
    if (is_dir(in)) {
        in->nlink--;                    /* its own "." */
        dir->nlink--;
    }
    vfs_touch(dir);
    vfs_touch_ctime(in);
    vfs_inode_put(in);
    entry_free(e);
}

/* --------------------------------------------------------------- inodes ----- */

static struct vfs_inode *inode_create(struct vfs_super *sb, u32 mode, void *private)
{
    struct vfs_inode *in = vfs_inode_create(sb);

    if (!in)
        return NULL;
    in->mode = mode;
    in->nlink = is_dir(in) ? 1 : 0;     /* "."; a name adds one */
    in->i_private = private;
    in->i_ops = &ramfs_inode_ops;
    in->i_fops = &vfs_file_ops;
    return in;
}

/* A new inode with a name. Takes over `private`, which has `size` bytes, also if it
 * fails. With `out`, the caller gets a reference. */
static int make(struct vfs_inode *dir, const char *name, u32 mode, void *private,
                size_t size, struct vfs_inode **out)
{
    struct ramfs_entry *e = entry_create(name);
    struct vfs_inode *in = e ? inode_create(dir->i_sb, mode, private) : NULL;

    if (!in) {
        if (e)
            entry_free(e);
        kfree(private, size);
        return -ENOMEM;
    }
    vfs_inode_init_owner(in, dir, mode);
    entry_add(dir, e, in);
    if (out)
        *out = in;
    else
        vfs_inode_put(in);
    return 0;
}

static struct ramfs_dir *dir_create(void)
{
    struct ramfs_dir *d = kmalloc_zeroed(sizeof(*d));

    if (d)
        list_init(&d->entries);
    return d;
}

/* A directory that goes with everything in it, because the filesystem does. What is in it
 * can be directories again, and they are put in the list instead of going deeper. */
static void dir_release(struct vfs_inode *in)
{
    struct ramfs_super *rs = super_of(in);

    while (!list_empty(&dir_of(in)->entries))
        list_move(dir_of(in)->entries.next, &rs->orphans);
    kfree(in->i_private, sizeof(struct ramfs_dir));
    if (rs->releasing)
        return;
    rs->releasing = true;
    while (!list_empty(&rs->orphans)) {
        struct ramfs_entry *e = list_entry(rs->orphans.next, struct ramfs_entry, list);

        list_del(&e->list);
        list_del(&e->hash);
        vfs_inode_put(e->inode);
        entry_free(e);
    }
    rs->releasing = false;
}

static void ramfs_iput(struct vfs_inode *in)
{
    if (is_dir(in))
        dir_release(in);
    else if (in->i_private)
        kfree(in->i_private, (size_t)in->size + 1);     /* where a link leads */
}

/* ----------------------------------------------------------- directories ---- */

static int ramfs_lookup(struct vfs_inode *dir, const char *name, struct vfs_inode **out)
{
    struct ramfs_entry *e = find(dir, name);

    if (!e)
        return -ENOENT;
    *out = vfs_inode_get(e->inode);
    return 0;
}

static int ramfs_create(struct vfs_inode *dir, const char *name, u32 mode,
                        struct vfs_inode **out)
{
    return make(dir, name, mode & VFS_IFMT ? mode : mode | VFS_IFREG, NULL, 0, out);
}

static int ramfs_create_unnamed(struct vfs_inode *dir, u32 mode, struct vfs_inode **out)
{
    if (!(mode & VFS_IFMT))
        mode |= VFS_IFREG;
    *out = inode_create(dir->i_sb, mode, NULL);
    if (!*out)
        return -ENOMEM;
    vfs_inode_init_owner(*out, dir, mode);
    return 0;
}

static int ramfs_mknod(struct vfs_inode *dir, const char *name, u32 mode, u32 rdev)
{
    struct vfs_inode *in;
    int rc = make(dir, name, mode, NULL, 0, &in);

    if (rc < 0)
        return rc;
    in->rdev = rdev;
    vfs_inode_put(in);
    return 0;
}

static int ramfs_mkdir(struct vfs_inode *dir, const char *name, u32 mode)
{
    struct ramfs_dir *d = dir_create();

    return d ? make(dir, name, VFS_IFDIR | (mode & 07777), d, sizeof(*d), NULL) : -ENOMEM;
}

static int ramfs_symlink(struct vfs_inode *dir, const char *name, const char *target)
{
    size_t len = strlen(target);
    char *copy = kmalloc(len + 1);
    struct vfs_inode *in;
    int rc;

    if (!copy)
        return -ENOMEM;
    memcpy(copy, target, len + 1);
    rc = make(dir, name, VFS_IFLNK | 0777, copy, len + 1, &in);
    if (rc < 0)
        return rc;
    in->size = len;
    vfs_inode_put(in);
    return 0;
}

static int ramfs_link(struct vfs_inode *dir, const char *name, struct vfs_inode *target)
{
    struct ramfs_entry *e = entry_create(name);

    if (!e)
        return -ENOMEM;
    entry_add(dir, e, target);
    return 0;
}

static int ramfs_unlink(struct vfs_inode *dir, const char *name)
{
    struct ramfs_entry *e = find(dir, name);

    if (!e)
        return -ENOENT;
    entry_remove(e);
    return 0;
}

static int ramfs_rmdir(struct vfs_inode *dir, const char *name)
{
    struct ramfs_entry *e = find(dir, name);

    if (!e)
        return -ENOENT;
    if (!list_empty(&dir_of(e->inode)->entries))
        return -ENOTEMPTY;
    entry_remove(e);
    return 0;
}

/* The VFS has checked that a target, if there is one, is of the same kind. */
static int ramfs_rename(struct vfs_inode *odir, const char *oname, struct vfs_inode *ndir,
                        const char *nname)
{
    struct ramfs_entry *from = find(odir, oname), *to = find(ndir, nname), *moved;
    struct vfs_inode *in;

    if (!from)
        return -ENOENT;
    if (to && is_dir(to->inode) && !list_empty(&dir_of(to->inode)->entries))
        return -ENOTEMPTY;
    moved = entry_create(nname);
    if (!moved)
        return -ENOMEM;
    if (to)
        entry_remove(to);
    in = vfs_inode_get(from->inode);
    entry_remove(from);
    if (is_dir(in))
        in->nlink++;                    /* it keeps its "." */
    entry_add(ndir, moved, in);
    vfs_inode_put(in);
    return 0;
}

static int ramfs_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out, size_t cap)
{
    struct ramfs_entry *e;

    if (!is_dir(dir))
        return -ENOTDIR;
    list_for_each_entry(e, &dir_of(dir)->entries, list) {
        if (e->number <= *pos)
            continue;
        if (sizeof(*out) + e->name_len + 1 > cap)
            return -EINVAL;
        *out = (struct kdirent){
            .d_ino = e->inode->ino,
            .d_off = (s64)e->number,
            .d_reclen = (u16)(sizeof(*out) + e->name_len),
            .d_type = (u8)((e->inode->mode & VFS_IFMT) >> 12),
            .d_namlen = (u8)e->name_len,
        };
        memcpy(out->d_name, e->name, e->name_len + 1);
        *pos = e->number;
        return 1;
    }
    return 0;
}

/* ---------------------------------------------------------------- files ----- */

static bool is_file(const struct vfs_inode *in)
{
    return (in->mode & VFS_IFMT) == VFS_IFREG;
}

static void count_blocks(struct vfs_inode *in)
{
    in->blocks = (u64)in->pages.count * (PAGE_SIZE / 512);
}

static ssize_t ramfs_read(struct vfs_inode *in, u64 off, void *buf, size_t len)
{
    return is_file(in) ? pagecache_read(in, off, buf, len) : -EISDIR;
}

static ssize_t ramfs_write(struct vfs_inode *in, u64 off, const void *buf, size_t len)
{
    size_t done = 0;
    int rc = 0;

    if (!is_file(in))
        return -EISDIR;
    if (len && off >= RAMFS_MAX_SIZE)
        return -EFBIG;
    len = (size_t)MIN((u64)len, RAMFS_MAX_SIZE - off);
    while (done < len) {
        size_t n = MIN(len - done, PAGE_SIZE - ((off + done) & (PAGE_SIZE - 1)));
        struct cached_page *p;

        rc = pagecache_get(in, (off + done) >> PAGE_SHIFT, &p);
        if (rc < 0)
            break;
        pagecache_copy_in(in, &p, off + done, (const u8 *)buf + done, n);
        pagecache_put(p);
        done += n;
    }
    count_blocks(in);
    if (done)
        vfs_touch(in);
    return done ? (ssize_t)done : rc;
}

/* The page is its own storage. */
static int ramfs_make_writable(struct vfs_inode *in, struct cached_page *page)
{
    (void)page;
    count_blocks(in);
    vfs_touch(in);
    return 0;
}

static int ramfs_truncate(struct vfs_inode *in, u64 size)
{
    int rc;

    if (!is_file(in))
        return -EISDIR;
    if (size > RAMFS_MAX_SIZE)
        return -EFBIG;
    rc = pagecache_resize(in, size);
    if (rc < 0)
        return rc;
    count_blocks(in);
    vfs_touch(in);
    return 0;
}

static int ramfs_fallocate(struct vfs_inode *in, u32 mode, u64 off, u64 len)
{
    u64 end = off + len;
    int rc = 0;

    if (end > RAMFS_MAX_SIZE) {
        if (!(mode & FALLOC_FL_PUNCH_HOLE))
            return -EFBIG;
        end = RAMFS_MAX_SIZE;
    }
    if (mode & (FALLOC_FL_PUNCH_HOLE | FALLOC_FL_ZERO_RANGE))
        rc = pagecache_zero(in, off, MIN(end, in->size));
    if (!(mode & FALLOC_FL_PUNCH_HOLE)) {
        for (u64 i = off >> PAGE_SHIFT; rc == 0 && i << PAGE_SHIFT < end; i++) {
            struct cached_page *p;

            rc = pagecache_get(in, i, &p);
            if (rc == 0)
                pagecache_put(p);
        }
    }
    if (rc == 0 && !(mode & FALLOC_FL_KEEP_SIZE) && end > in->size)
        pagecache_resize(in, end);
    count_blocks(in);
    vfs_touch(in);
    return rc;
}

static ssize_t ramfs_readlink(struct vfs_inode *in, char *buf, size_t cap)
{
    if ((in->mode & VFS_IFMT) != VFS_IFLNK)
        return -EINVAL;
    if (cap < in->size + 1)
        return -ENAMETOOLONG;
    memcpy(buf, in->i_private, (size_t)in->size + 1);
    return (ssize_t)in->size;
}

static const struct inode_ops ramfs_inode_ops = {
    .lookup    = ramfs_lookup,
    .create    = ramfs_create,
    .create_unnamed = ramfs_create_unnamed,
    .mkdir     = ramfs_mkdir,
    .mknod     = ramfs_mknod,
    .rmdir     = ramfs_rmdir,
    .unlink    = ramfs_unlink,
    .rename    = ramfs_rename,
    .symlink   = ramfs_symlink,
    .link      = ramfs_link,
    .readlink  = ramfs_readlink,
    .read      = ramfs_read,
    .write     = ramfs_write,
    .make_writable = ramfs_make_writable,
    .truncate  = ramfs_truncate,
    .fallocate = ramfs_fallocate,
    .readdir   = ramfs_readdir,
    .iput      = ramfs_iput,
};

/* ---------------------------------------------------------------- mount ----- */

static void ramfs_release(struct vfs_super *sb)
{
    struct ramfs_super *rs = sb->s_private;

    hash_destroy(&rs->names);
    kfree(rs, sizeof(*rs));
}

/* Every filesystem in memory can use all that there is for them. */
static int ramfs_statfs(struct vfs_super *sb, struct statfs *out)
{
    struct pagecache_stats stats;

    (void)sb;
    pagecache_get_stats(&stats);
    out->f_bfree = out->f_bavail = pagecache_room();
    out->f_blocks = stats.pinned + out->f_bfree;
    return 0;
}

static const struct super_ops ramfs_super_ops = {
    .release = ramfs_release,
    .statfs  = ramfs_statfs,
};

static int ramfs_mount(const struct vfs_source *source, struct vfs_super **out)
{
    struct ramfs_super *rs = kmalloc_zeroed(sizeof(*rs));
    struct ramfs_dir *dir = dir_create();
    struct vfs_inode *root = NULL;

    (void)source;
    if (rs && dir && hash_init(&rs->names, HASH_BUCKETS) == 0) {
        list_init(&rs->orphans);
        rs->sb.s_magic = RAMFS_MAGIC;
        rs->sb.s_flags = VFS_NO_DOTS;
        rs->sb.s_blocksize = PAGE_SIZE;
        rs->sb.s_name = "ramfs";
        rs->sb.s_ops = &ramfs_super_ops;
        rs->sb.s_private = rs;
        vfs_super_init(&rs->sb);
        root = inode_create(&rs->sb, VFS_IFDIR | VFS_STICKY | 0777, dir);
    }
    if (!root) {
        kfree(dir, sizeof(*dir));
        if (rs && rs->names.buckets)
            hash_destroy(&rs->names);
        kfree(rs, sizeof(*rs));
        return -ENOMEM;
    }
    root->nlink = 2;
    rs->sb.s_root_inode = root;
    *out = &rs->sb;
    return 0;
}

static struct fs_type ramfs_type = {
    .name = "ramfs",
    .mount = ramfs_mount,
};

static int ramfs_init(void)
{
    return vfs_register_type(&ramfs_type);
}

fs_initcall(ramfs_init);
