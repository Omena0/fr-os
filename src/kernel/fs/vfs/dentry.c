/*
 * dentry.c - the cache of names.
 *
 * A name that was looked up stays in memory, with its inode and the pages of that, until
 * there are too many of them or memory runs out. Then those that were not used for the
 * longest time go. That a name does not exist is remembered too, as a dentry without an
 * inode, which nothing outside of this file gets to see.
 */
#include <hashtable.h>
#include <kstring.h>
#include <panic.h>
#include <pmm.h>
#include <uapi/errno.h>
#include "internal.h"

/* Names to keep: one for this many pages of memory. With its inode, a name takes about
 * 1 KiB, so this is less than a hundredth of the memory. */
#define PAGES_PER_NAME 32
#define NAMES_MIN      256u
#define NAMES_MAX      65536u

/* How many to drop at once when memory runs out. */
#define SHRINK_BATCH 64

static struct hash_table names;
static u32 name_count, name_limit;

/* Names that only the cache holds, the one that was used last at the end. A name that is
 * in use again stays here until somebody looks at it. */
static struct list_head unused = LIST_HEAD_INIT(unused);

void vfs_d_init(void)
{
    name_limit = (u32)MIN(MAX(pmm_total() / PAGES_PER_NAME, (u64)NAMES_MIN), (u64)NAMES_MAX);
    if (hash_init(&names, name_limit) < 0)
        panic("vfs: no memory for the cache of names");
}

static struct list_head *bucket_of(const struct vfs_dentry *dir, const char *name)
{
    return hash_bucket(&names, hash_name((u64)(uintptr_t)dir, name));
}

static struct vfs_dentry *dentry_new(struct vfs_super *sb, struct vfs_inode *in,
                                     const char *name, struct vfs_dentry *parent)
{
    struct vfs_dentry *d = kmalloc_zeroed(sizeof(*d));

    if (!d)
        return NULL;
    strlcpy(d->d_name, name, sizeof(d->d_name));
    d->d_parent = vfs_dentry_get(parent);
    d->d_inode = vfs_inode_get(in);
    d->d_sb = sb;
    refcount_set(&d->d_refs, 1);
    list_init(&d->d_child);
    list_init(&d->d_subdirs);
    list_init(&d->d_mounts);
    list_init(&d->d_hash);
    list_init(&d->d_lru);
    return d;
}

/* Build a dentry, taking a reference on `in` and on `parent`; the caller owns
 * the result. Drivers use it for their root dentry. */
struct vfs_dentry *vfs_dentry_create(struct vfs_inode *in, const char *name,
                                     struct vfs_dentry *parent)
{
    return dentry_new(in->i_sb, in, name, parent);
}

struct vfs_dentry *vfs_dentry_get(struct vfs_dentry *d)
{
    if (d)
        refcount_inc(&d->d_refs);
    return d;
}

static bool is_cached(const struct vfs_dentry *d)
{
    return !list_empty(&d->d_child);
}

/* Whether only the cache holds `d`. A new user comes from the cache, which takes the
 * lock, or from a reference that there is already. */
static bool is_unused(struct vfs_dentry *d)
{
    return is_cached(d) && refcount_read(&d->d_refs) == 1;
}

/* Whether the cache has a reason to keep an unused name. Without a link, the file is to
 * be deleted now. */
static bool is_worth_keeping(const struct vfs_dentry *d)
{
    return !(d->d_sb->s_flags & VFS_SHARED) && (!d->d_inode || d->d_inode->nlink);
}

/* Put a dentry in the cache, with the reference of the caller. */
static void cache_add(struct vfs_dentry *d)
{
    list_add_tail(&d->d_child, &d->d_parent->d_subdirs);
    list_add(&d->d_hash, bucket_of(d->d_parent, d->d_name));
    name_count++;
}

/* Take it out again. The reference is the caller's now. */
static void cache_remove(struct vfs_dentry *d)
{
    list_del_init(&d->d_child);
    list_del_init(&d->d_hash);
    list_del_init(&d->d_lru);
    name_count--;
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
            if (!is_unused(d))
                break;
            if (is_worth_keeping(d)) {
                list_move(&d->d_lru, &unused);
                break;
            }
            cache_remove(d);
            continue;           /* with the reference of the cache */
        }
        vfs_inode_put(d->d_inode);
        kfree(d, sizeof(*d));
        d = parent;
    }
    vfs_unlock();
}

/* Forget a name and everything below it. Who has one of these dentries open keeps it. */
void vfs_d_drop(struct vfs_dentry *top)
{
    vfs_dentry_get(top);
    while (!list_empty(&top->d_subdirs)) {
        struct vfs_dentry *d = top;

        while (!list_empty(&d->d_subdirs))
            d = list_entry(d->d_subdirs.next, struct vfs_dentry, d_child);
        cache_remove(d);
        vfs_dentry_put(d);
    }
    if (is_cached(top)) {
        cache_remove(top);
        vfs_dentry_put(top);
    }
    vfs_dentry_put(top);
}

/* Drop the name that was not used for the longest time. False if all are in use. */
static bool drop_oldest(void)
{
    while (!list_empty(&unused)) {
        struct vfs_dentry *d = list_entry(unused.next, struct vfs_dentry, d_lru);

        list_del_init(&d->d_lru);
        if (is_unused(d)) {
            vfs_d_drop(d);
            return true;
        }
    }
    return false;
}

/* Free some memory, by dropping names with their inodes. Returns how many. */
size_t vfs_d_shrink(void)
{
    size_t count = 0;

    while (count < SHRINK_BATCH && drop_oldest())
        count++;
    return count;
}

/* Forget all names of a filesystem that nobody uses any more, also those below a
 * directory that was removed or replaced while it was in use. */
void vfs_d_drop_super(struct vfs_super *sb)
{
    struct vfs_dentry *d;

    vfs_d_drop(sb->s_root);
again:
    list_for_each_entry(d, &unused, d_lru) {
        if (d->d_sb == sb) {
            vfs_d_drop(d);
            goto again;         /* its parent can be gone too */
        }
    }
}

static struct vfs_dentry *find_cached(struct vfs_dentry *dir, const char *name)
{
    struct vfs_dentry *d;

    list_for_each_entry(d, bucket_of(dir, name), d_hash)
        if (d->d_parent == dir && !strcmp(d->d_name, name))
            return d;
    return NULL;
}

/* Cache what the driver said about a name: its inode, or NULL if there is none. */
static struct vfs_dentry *remember(struct vfs_dentry *dir, const char *name,
                                   struct vfs_inode *in)
{
    struct vfs_dentry *d = dentry_new(dir->d_sb, in, name, dir);

    if (!d)
        return NULL;
    cache_add(d);
    vfs_dentry_get(d);          /* the first reference belongs to the cache */
    while (name_count > name_limit && drop_oldest())
        ;
    return d;
}

static void remember_absent(struct vfs_dentry *dir, const char *name)
{
    /* A directory that was removed has to go with its last user. */
    if (!(dir->d_sb->s_flags & (VFS_SHARED | VFS_VOLATILE)) && dir->d_inode->nlink)
        vfs_dentry_put(remember(dir, name, NULL));
}

/* The driver is about to add this name, which does not exist. */
void vfs_d_expect(struct vfs_dentry *dir, const char *name)
{
    struct vfs_dentry *d = find_cached(dir, name);

    if (d && !d->d_inode)
        vfs_d_drop(d);
}

/* The child `name` of directory `dir`, from the cache or else the driver.
 * Mounts are not crossed. Returns a new reference in *out. */
int vfs_child(struct vfs_dentry *dir, const char *name, struct vfs_dentry **out)
{
    struct vfs_dentry *d = find_cached(dir, name);
    struct vfs_inode *in = NULL;
    int rc;

    if (d && !d->d_inode) {
        list_move(&d->d_lru, &unused);
        return -ENOENT;
    }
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
        vfs_d_drop(d);          /* somebody else has removed or replaced it */
        d = NULL;
    }
    if (rc == -ENOENT)
        remember_absent(dir, name);
    if (rc < 0)
        return rc;
    *out = d ? vfs_dentry_get(d) : remember(dir, name, in);
    vfs_inode_put(in);          /* the dentry holds the inode now */
    return *out ? 0 : -ENOMEM;
}

/* Follow a rename: `d` is now `name` in `parent`. Moving the dentry rather than
 * dropping it keeps open files and working directories under their new path. */
void vfs_d_move(struct vfs_dentry *d, struct vfs_dentry *parent, const char *name)
{
    struct vfs_dentry *old = d->d_parent;

    cache_remove(d);
    strlcpy(d->d_name, name, sizeof(d->d_name));
    d->d_parent = vfs_dentry_get(parent);
    cache_add(d);
    vfs_dentry_put(old);
}
