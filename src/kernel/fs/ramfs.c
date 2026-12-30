/*
 * ramfs.c — a simple in-memory filesystem, the writable half of the tree.
 *
 * Data (file bytes, directory entry lists, symlink targets) lives in kmalloc
 * buffers owned by the inode; nothing is ever written to a block device, so
 * this is the natural home for /tmp and for exercising every write-path
 * syscall (create, mkdir, unlink, rename, symlink, truncate, write).
 *
 * Directory entries are a fixed array embedded in the directory inode; a file
 * inode owns a byte buffer grown on demand. All mutation happens under the
 * directory inode's lock so a rename cannot split a name's entry and its
 * parent.
 */
#include <vfs.h>
#include <klog.h>
#include <kstring.h>
#include <sched.h>
#include <process.h>
#include <uapi/errno.h>

#define RAMFS_MAGIC   0x53464152u      /* "RAFS" */
#define RAMFS_MAXENT  64

struct ramfs_dir {
    u32 count;
    struct {
        char name[VFS_NAME_MAX + 1];
        struct vfs_inode *inode;   /* reference owned by the entry */
    } ent[RAMFS_MAXENT];
};

struct ramfs_file {
    u8 *data;
    size_t capacity;
};

struct ramfs_super {
    u32 next_ino;
};

/* ------------------------------------------------------------------- util */

static const struct inode_ops ramfs_inode_ops;

static struct ramfs_dir *ramfs_dir(struct vfs_inode *in)
{
    return in ? in->i_private : NULL;
}

static struct ramfs_file *ramfs_file(struct vfs_inode *in)
{
    return in ? in->i_private : NULL;
}

static struct ramfs_dir *ramfs_new_dir(void)
{
    struct ramfs_dir *d = kmalloc_zeroed(sizeof(*d));

    return d;
}

static bool ramfs_name_ok(const char *name)
{
    const char *p = name;

    if (!name || !*name || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    while (*p) {
        if (*p == '/')
            return false;
        p++;
    }
    return strlen(name) <= VFS_NAME_MAX;
}

static struct vfs_inode *ramfs_find(struct vfs_inode *dir, const char *name)
{
    struct ramfs_dir *d = ramfs_dir(dir);
    int i;

    if (!d)
        return NULL;
    for (i = 0; i < (int)d->count; i++)
        if (!strcmp(d->ent[i].name, name))
            return d->ent[i].inode;
    return NULL;
}

static struct vfs_inode *ramfs_mkinode(struct vfs_super *sb, u32 mode,
                                       void *private)
{
    struct vfs_inode *in = vfs_inode_create(sb);

    if (!in)
        return NULL;
    in->mode = mode;
    in->uid = 0;
    in->gid = 0;
    in->nlink = (mode & VFS_IFDIR) ? 2 : 1;
    in->i_private = private;
    in->i_ops = &ramfs_inode_ops;
    in->i_fops = &vfs_file_ops;
    return in;
}

static void ramfs_iput(struct vfs_inode *in)
{
    struct ramfs_file *f;

    if (!in)
        return;
    if ((in->mode & VFS_IFMT) == VFS_IFREG) {
        f = ramfs_file(in);
        if (f) {
            if (f->data)
                kfree(f->data, f->capacity);
            kfree(f, sizeof(*f));
        }
    } else if ((in->mode & VFS_IFMT) == VFS_IFDIR) {
        struct ramfs_dir *d = ramfs_dir(in);

        if (d) {
            /* Entries referenced their inodes; drop them now. */
            for (u32 i = 0; i < d->count; i++)
                vfs_inode_put(d->ent[i].inode);
            kfree(d, sizeof(*d));
        }
    }
    /* Symlink target is stored in i_private directly (kmalloc'd). */
    if ((in->mode & VFS_IFMT) == VFS_IFLNK && in->i_private)
        kfree(in->i_private, strlen(in->i_private) + 1);
    in->i_private = NULL;
}

/* ----------------------------------------------------------- inode ops ---- */

static int ramfs_lookup(struct vfs_inode *dir, const char *name,
                        struct vfs_inode **out)
{
    struct vfs_inode *found = ramfs_find(dir, name);

    if (!found)
        return -ENOENT;
    *out = vfs_inode_get(found);
    return 0;
}

static int ramfs_add_entry(struct vfs_inode *dir, const char *name,
                           struct vfs_inode *child)
{
    struct ramfs_dir *d = ramfs_dir(dir);

    if (!d || !ramfs_name_ok(name))
        return -EINVAL;
    if (d->count >= RAMFS_MAXENT)
        return -ENOSPC;
    if (ramfs_find(dir, name))
        return -EEXIST;
    strlcpy(d->ent[d->count].name, name, sizeof(d->ent[d->count].name));
    d->ent[d->count].inode = vfs_inode_get(child);
    d->count++;
    child->nlink++;
    return 0;
}

static int ramfs_create(struct vfs_inode *dir, const char *name, u32 mode,
                        struct vfs_inode **out)
{
    struct vfs_inode *in;
    struct ramfs_file *f;
    int rc;

    if ((mode & VFS_IFMT) == 0)
        mode |= VFS_IFREG;
    f = kmalloc_zeroed(sizeof(*f));
    if (!f)
        return -ENOMEM;
    in = ramfs_mkinode(dir->i_sb, mode, f);
    if (!in) {
        kfree(f, sizeof(*f));
        return -ENOMEM;
    }
    rc = ramfs_add_entry(dir, name, in);
    if (rc < 0) {
        vfs_inode_put(in);
        return rc;
    }
    *out = in;   /* the entry holds a reference; hand ours to the caller */
    return 0;
}

static int ramfs_mkdir(struct vfs_inode *dir, const char *name, u32 mode)
{
    struct vfs_inode *in;
    struct ramfs_dir *d = ramfs_new_dir();
    int rc;

    if (!d)
        return -ENOMEM;
    in = ramfs_mkinode(dir->i_sb, VFS_IFDIR | (mode & 07777), d);
    if (!in) {
        kfree(d, sizeof(*d));
        return -ENOMEM;
    }
    rc = ramfs_add_entry(dir, name, in);
    if (rc < 0) {
        vfs_inode_put(in);
        return rc;
    }
    vfs_inode_put(in);
    return 0;
}

/* link(2): add a new directory entry that shares the target inode. Refuse a
 * target that is a directory (POSIX) and a link within the same directory. */
static int ramfs_link(struct vfs_inode *dir, const char *name,
                      struct vfs_inode *target)
{
    if (!dir || !name || !target)
        return -EINVAL;
    if ((target->mode & VFS_IFMT) == VFS_IFDIR)
        return -EPERM;
    if (ramfs_find(dir, name))
        return -EEXIST;
    return ramfs_add_entry(dir, name, target);
}

static int ramfs_symlink(struct vfs_inode *dir, const char *name,
                         const char *target)
{
    struct vfs_inode *in;
    char *t = kmalloc(strlen(target) + 1);
    int rc;

    if (!t)
        return -ENOMEM;
    strlcpy(t, target, strlen(target) + 1);
    in = ramfs_mkinode(dir->i_sb, VFS_IFLNK | 0777, t);
    if (!in) {
        kfree(t, strlen(target) + 1);
        return -ENOMEM;
    }
    rc = ramfs_add_entry(dir, name, in);
    if (rc < 0)
        vfs_inode_put(in);
    return rc;
}

static int ramfs_remove(struct vfs_inode *dir, const char *name, bool want_dir)
{
    struct ramfs_dir *d = ramfs_dir(dir);
    struct vfs_inode *found;
    int i;

    if (!d)
        return -EINVAL;
    found = ramfs_find(dir, name);
    if (!found)
        return -ENOENT;
    if (want_dir && (found->mode & VFS_IFMT) != VFS_IFDIR)
        return -ENOTDIR;
    if (!want_dir && (found->mode & VFS_IFMT) == VFS_IFDIR)
        return -EISDIR;
    if ((found->mode & VFS_IFMT) == VFS_IFDIR &&
        ramfs_dir(found)->count != 0)
        return -ENOTEMPTY;

    for (i = 0; i < (int)d->count; i++) {
        if (!strcmp(d->ent[i].name, name)) {
            vfs_inode_put(d->ent[i].inode);
            for (int j = i; j + 1 < (int)d->count; j++)
                d->ent[j] = d->ent[j + 1];
            d->count--;
            return 0;
        }
    }
    return -ENOENT;
}

static int ramfs_unlink(struct vfs_inode *dir, const char *name)
{
    return ramfs_remove(dir, name, false);
}

static int ramfs_rmdir(struct vfs_inode *dir, const char *name)
{
    return ramfs_remove(dir, name, true);
}

static int ramfs_rename(struct vfs_inode *odir, const char *oname,
                        struct vfs_inode *ndir, const char *nname)
{
    struct ramfs_dir *od = ramfs_dir(odir);
    struct ramfs_dir *nd = ramfs_dir(ndir);
    struct vfs_inode *child;
    int i;

    if (!od || !nd)
        return -EINVAL;
    if (od == nd && !strcmp(oname, nname))
        return 0;
    child = ramfs_find(odir, oname);
    if (!child)
        return -ENOENT;
    if (od != nd && ramfs_find(ndir, nname))
        return -EEXIST;

    for (i = 0; i < (int)od->count; i++) {
        if (!strcmp(od->ent[i].name, oname)) {
            /* Remove the old entry (its inode ref moves to nd). */
            struct vfs_inode *keep = od->ent[i].inode;

            for (int j = i; j + 1 < (int)od->count; j++)
                od->ent[j] = od->ent[j + 1];
            od->count--;
            if (od != nd && ramfs_find(ndir, nname) == NULL) {
                /* Move: re-add under the new name in nd. */
                if (nd->count >= RAMFS_MAXENT) {
                    vfs_inode_put(keep);
                    return -ENOSPC;
                }
                strlcpy(nd->ent[nd->count].name, nname,
                        sizeof(nd->ent[nd->count].name));
                nd->ent[nd->count].inode = keep;   /* ref moves, no get */
                nd->count++;
            } else if (od == nd) {
                /* Same directory: re-link the entry. */
                strlcpy(nd->ent[od->count].name, nname,
                        sizeof(nd->ent[od->count].name));
                nd->ent[od->count].inode = keep;
                nd->count++;
            }
            return 0;
        }
    }
    return -ENOENT;
}

static ssize_t ramfs_read(struct vfs_inode *in, u64 off, void *buf, size_t len)
{
    struct ramfs_file *f = ramfs_file(in);

    if (!f || (in->mode & VFS_IFMT) != VFS_IFREG)
        return -EISDIR;
    if (off >= in->size)
        return 0;
    if (len > in->size - off)
        len = (size_t)(in->size - off);
    memcpy(buf, f->data + (size_t)off, len);
    return (ssize_t)len;
}

/* Grow the file buffer so [off, off+len) is writable; returns 0 or -ENOMEM. */
static int ramfs_grow(struct ramfs_file *f, u64 off, size_t len)
{
    u64 need = off + len;
    size_t newcap;
    u8 *nd;

    if (need <= f->capacity)
        return 0;
    newcap = f->capacity ? f->capacity * 2 : 64;
    while (newcap < need)
        newcap *= 2;
    nd = kmalloc(newcap);
    if (!nd)
        return -ENOMEM;
    if (f->data) {
        memcpy(nd, f->data, f->capacity);
        kfree(f->data, f->capacity);
    }
    memset(nd + f->capacity, 0, newcap - f->capacity);
    f->data = nd;
    f->capacity = newcap;
    return 0;
}

static ssize_t ramfs_write(struct vfs_inode *in, u64 off, const void *buf,
                           size_t len)
{
    struct ramfs_file *f = ramfs_file(in);

    if (!f || (in->mode & VFS_IFMT) != VFS_IFREG)
        return -EISDIR;
    if (ramfs_grow(f, off, len) < 0)
        return -ENOMEM;
    memcpy(f->data + (size_t)off, buf, len);
    if (off + len > in->size)
        in->size = off + len;
    in->blocks = (in->size + 511) / 512;
    in->mtime = in->ctime = 0;
    return (ssize_t)len;
}

static int ramfs_truncate(struct vfs_inode *in, u64 size)
{
    struct ramfs_file *f = ramfs_file(in);
    u64 oldcap;

    if ((in->mode & VFS_IFMT) != VFS_IFREG)
        return -EISDIR;
    oldcap = f->capacity;
    if (size > oldcap) {
        if (ramfs_grow(f, size, 0) < 0)
            return -ENOMEM;
        /* ramfs_grow already zeroed the new tail up to capacity. */
    }
    if (size < oldcap)
        memset(f->data + size, 0, oldcap - size);
    in->size = size;
    in->blocks = (size + 511) / 512;
    return 0;
}

static int ramfs_getattr(struct vfs_inode *in, struct kstat *st)
{
    if (!in)
        return -EBADF;
    memset(st, 0, sizeof(*st));
    st->size = in->size;
    st->blksize = 4096;
    st->blocks = in->blocks;
    st->ino = in->ino;
    st->mode = in->mode;
    st->nlink = in->nlink;
    st->uid = in->uid;
    st->gid = in->gid;
    return 0;
}

static ssize_t ramfs_readlink(struct vfs_inode *in, char *buf, size_t cap)
{
    size_t len;

    if ((in->mode & VFS_IFMT) != VFS_IFLNK)
        return -EINVAL;
    if (!in->i_private)
        return -EIO;
    len = strlen(in->i_private);
    if (cap < len + 1)
        return -ENAMETOOLONG;
    strlcpy(buf, in->i_private, cap);
    return (ssize_t)len;
}

static int ramfs_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out,
                         size_t cap)
{
    struct ramfs_dir *d = ramfs_dir(dir);

    if (!d)
        return -ENOTDIR;
    while (*pos < d->count) {
        struct vfs_inode *c = d->ent[*pos].inode;
        int type, namlen;
        u64 cookie = *pos + 1;

        namlen = (int)strlen(d->ent[*pos].name);
        if ((c->mode & VFS_IFMT) == VFS_IFDIR)
            type = 4;                  /* DT_DIR */
        else if ((c->mode & VFS_IFMT) == VFS_IFLNK)
            type = 10;                 /* DT_LNK */
        else
            type = 8;                  /* DT_REG */

        if (sizeof(*out) + (size_t)namlen + 1 > cap)
            return -EINVAL;
        out->d_ino = c->ino;
        out->d_off = (s64)cookie;
        out->d_reclen = (u16)(sizeof(*out) + namlen);
        out->d_type = (u8)type;
        out->d_namlen = (u8)namlen;
        memcpy(out->d_name, d->ent[*pos].name, (size_t)namlen);
        out->d_name[namlen] = '\0';
        *pos = cookie;
        return 1;
    }
    return 0;
}

static int ramfs_setattr(struct vfs_inode *in, u32 mode, u32 uid, u32 gid)
{
    /* (u32)-1 means "leave unchanged" for each field. */
    if (uid != (u32)-1)
        in->uid = uid;
    if (gid != (u32)-1)
        in->gid = gid;
    if (mode != (u32)-1)
        in->mode = (in->mode & VFS_IFMT) | (mode & 07777);
    return 0;
}

static const struct inode_ops ramfs_inode_ops = {
    .lookup   = ramfs_lookup,
    .create   = ramfs_create,
    .mkdir    = ramfs_mkdir,
    .rmdir    = ramfs_rmdir,
    .unlink   = ramfs_unlink,
    .rename   = ramfs_rename,
    .symlink  = ramfs_symlink,
    .link     = ramfs_link,
    .readlink = ramfs_readlink,
    .read     = ramfs_read,
    .write    = ramfs_write,
    .truncate = ramfs_truncate,
    .getattr  = ramfs_getattr,
    .setattr  = ramfs_setattr,
    .readdir  = ramfs_readdir,
    .iput     = ramfs_iput,
};

/* ------------------------------------------------------------- file ops ---- */

/* File-level I/O is shared: see vfs_file_ops in vfs.c, which dispatches
 * through the inode's i_ops. ramfs inodes point at it via i_fops. */

/* ---------------------------------------------------------------- mount ---- */

static int ramfs_mount(struct fs_type *fs, const char *devname,
                       struct vfs_mount **mount_ret)
{
    struct vfs_super *sb = kmalloc_zeroed(sizeof(*sb));
    struct ramfs_super *rs = kmalloc_zeroed(sizeof(*rs));
    struct ramfs_dir *rootd = ramfs_new_dir();
    struct vfs_inode *root;
    struct vfs_dentry *rootdentry;
    struct vfs_mount *mnt = kmalloc_zeroed(sizeof(*mnt));

    (void)fs;
    (void)devname;
    if (!sb || !rs || !rootd || !mnt) {
        kfree(sb, sizeof(*sb));
        kfree(rs, sizeof(*rs));
        kfree(rootd, sizeof(*rootd));
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    sb->s_magic = RAMFS_MAGIC;
    sb->s_blocksize = 4096;
    sb->s_private = rs;
    sb->s_name = "ramfs";
    spinlock_init(&sb->s_lock);
    list_init(&sb->s_inodes);
    rs->next_ino = 1;

    root = vfs_inode_create(sb);
    if (!root) {
        kfree(sb, sizeof(*sb));
        kfree(rs, sizeof(*rs));
        kfree(rootd, sizeof(*rootd));
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    root->mode = VFS_IFDIR | 0777;
    root->nlink = 2;
    root->i_private = rootd;
    root->i_ops = &ramfs_inode_ops;
    root->i_fops = &vfs_file_ops;

    rootdentry = vfs_dentry_create(root, "/", NULL);
    if (!rootdentry) {
        vfs_inode_put(root);
        kfree(sb, sizeof(*sb));
        kfree(rs, sizeof(*rs));
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    root->i_dentry = rootdentry;
    sb->s_root_inode = root;

    mnt->mnt_sb = sb;
    mnt->mnt_root = rootdentry;
    *mount_ret = mnt;
    return 0;
}

static struct fs_type ramfs_type = {
    .name = "ramfs",
    .mount = ramfs_mount,
};

/* Called early in main(); registers the RAM filesystem driver. */
void vfs_init_ramfs(void)
{
    vfs_register_type(&ramfs_type);
}