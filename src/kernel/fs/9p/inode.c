/*
 * inode.c - names and attributes of the files on a 9P server.
 */
#include "v9fs.h"

u32 v9fs_ino(u64 path)
{
    u32 ino = (u32)(path ^ (path >> 32));

    return ino ? ino : 1;
}

/* ------------------------------------------------------------- attributes -- */

static void attributes_take(struct vfs_inode *in, const struct p9_attr *attr)
{
    in->mode = attr->mode;
    in->uid = attr->uid;
    in->gid = attr->gid;
    in->nlink = (u32)MIN(attr->nlink, (u64)0xFFFFFFFFu);
    in->rdev = (u32)attr->rdev;
    in->size = attr->size;
    in->blocks = attr->blocks;
    in->atime = attr->atime;
    in->mtime = attr->mtime;
    in->ctime = attr->ctime;
}

/*
 * The fid to ask about attributes. An opened one is right even if the file has no name
 * any more, but servers that go by the name it had do not know that. So the caller
 * tries again with node->fid after ENOENT.
 */
static u32 attribute_fid(const struct v9fs_node *node)
{
    return node->io[V9FS_WRITE] != P9_NO_FID ? node->io[V9FS_WRITE]
         : node->io[V9FS_READ] != P9_NO_FID  ? node->io[V9FS_READ]
                                             : node->fid;
}

static void v9fs_refresh(struct vfs_inode *in)
{
    struct v9fs_node *node = v9fs_node(in);
    u32 fid = attribute_fid(node);
    struct p9_attr attr;
    int rc = p9_getattr(v9fs_client(in), fid, &attr);

    if (rc == -ENOENT && fid != node->fid)
        rc = p9_getattr(v9fs_client(in), node->fid, &attr);
    if (rc == 0)
        attributes_take(in, &attr);
    else if (rc == -ENOENT)
        in->nlink = 0;
}

int v9fs_setattr(struct vfs_inode *in, u32 which, const struct p9_attr *attr)
{
    struct v9fs_node *node = v9fs_node(in);
    /* A file that is only open for reading cannot be truncated. */
    u32 fid = (which & P9_SET_SIZE) && node->io[V9FS_WRITE] == P9_NO_FID
                  ? node->fid : attribute_fid(node);
    int rc = p9_setattr(v9fs_client(in), fid, which, attr);

    if (rc == -ENOENT && fid != node->fid)
        rc = p9_setattr(v9fs_client(in), node->fid, which, attr);
    v9fs_refresh(in);
    return rc;
}

static int v9fs_store(struct vfs_inode *in, u32 changed)
{
    const struct p9_attr attr = {
        .mode = in->mode & 07777, .uid = in->uid, .gid = in->gid,
        .atime = in->atime, .mtime = in->mtime,
    };
    u32 which = 0;

    if (changed & VFS_ATTR_MODE)
        which |= P9_SET_MODE;
    if (changed & VFS_ATTR_UID)
        which |= P9_SET_UID;
    if (changed & VFS_ATTR_GID)
        which |= P9_SET_GID;
    if (changed & VFS_ATTR_ATIME)
        which |= P9_SET_ATIME;
    if (changed & VFS_ATTR_MTIME)
        which |= P9_SET_MTIME;
    return v9fs_setattr(in, which, &attr);
}

/* ----------------------------------------------------------------- inodes -- */

static const struct inode_ops v9fs_inode_ops;

static struct vfs_inode *inode_find(struct vfs_super *sb, u64 path, u32 mode)
{
    struct vfs_inode *in = vfs_inode_find(sb, path);

    if (in && ((in->mode ^ mode) & VFS_IFMT)) {
        /* That one is deleted, and the host has used its number again. */
        vfs_inode_unhash(in);
        vfs_inode_put(in);
        return NULL;
    }
    return in;
}

int v9fs_iget(struct vfs_super *sb, u32 fid, const struct p9_qid *qid,
              struct vfs_inode **out)
{
    struct p9_client *c = sb->s_private;
    struct v9fs_node *node = NULL;
    struct vfs_inode *in;
    struct p9_attr attr;
    int rc = p9_getattr(c, fid, &attr);

    if (rc < 0)
        goto fail;
    in = inode_find(sb, qid->path, attr.mode);
    if (in) {
        /* Its own fid may go by a name that the file does not have any more. */
        p9_clunk(c, v9fs_node(in)->fid);
        v9fs_node(in)->fid = fid;
        attributes_take(in, &attr);
        *out = in;
        return 0;
    }

    rc = -ENOMEM;
    node = kmalloc_zeroed(sizeof(*node));
    in = node ? vfs_inode_create(sb) : NULL;
    if (!in)
        goto fail;
    *node = (struct v9fs_node){
        .fid = fid, .io = { P9_NO_FID, P9_NO_FID },
    };
    in->i_private = node;
    in->i_ops = &v9fs_inode_ops;
    attributes_take(in, &attr);
    in->ino = v9fs_ino(qid->path);
    vfs_inode_hash(in, qid->path);
    in->i_fops = &vfs_file_ops;
    *out = in;
    return 0;

fail:
    kfree(node, sizeof(*node));
    p9_clunk(c, fid);
    return rc;
}

static void v9fs_iput(struct vfs_inode *in)
{
    struct v9fs_node *node = v9fs_node(in);

    v9fs_close(in);
    p9_clunk(v9fs_client(in), node->fid);
    kfree(node, sizeof(*node));
}

/* ------------------------------------------------------------------ names -- */

static int v9fs_lookup(struct vfs_inode *dir, const char *name, struct vfs_inode **out)
{
    struct p9_qid qid;
    u32 fid;
    int rc = p9_walk(v9fs_client(dir), v9fs_node(dir)->fid, name, &fid, &qid);

    return rc < 0 ? rc : v9fs_iget(dir->i_sb, fid, &qid, out);
}

/* The new file stays open for both reading and writing, which its mode may forbid. */
static int v9fs_create(struct vfs_inode *dir, const char *name, u32 mode,
                       struct vfs_inode **out)
{
    struct p9_client *c = v9fs_client(dir);
    struct v9fs_node *node;
    u32 fid;
    int rc = p9_walk(c, v9fs_node(dir)->fid, NULL, &fid, NULL);

    if (rc < 0)
        return rc;
    rc = p9_create(c, fid, name, P9_RDWR | P9_EXCL, mode & 07777);
    if (rc == 0)
        rc = v9fs_lookup(dir, name, out);
    if (rc < 0) {
        p9_clunk(c, fid);
        return rc;
    }
    node = v9fs_node(*out);
    v9fs_close(*out);           /* what a file with the same number has left */
    node->io[V9FS_READ] = node->io[V9FS_WRITE] = fid;
    return 0;
}

static int v9fs_mkdir(struct vfs_inode *dir, const char *name, u32 mode)
{
    return p9_mkdir(v9fs_client(dir), v9fs_node(dir)->fid, name, mode & 07777);
}

static int v9fs_mknod(struct vfs_inode *dir, const char *name, u32 mode, u32 rdev)
{
    return p9_mknod(v9fs_client(dir), v9fs_node(dir)->fid, name, mode, rdev);
}

static int v9fs_rmdir(struct vfs_inode *dir, const char *name)
{
    return p9_unlink(v9fs_client(dir), v9fs_node(dir)->fid, name, true);
}

static int v9fs_unlink(struct vfs_inode *dir, const char *name)
{
    return p9_unlink(v9fs_client(dir), v9fs_node(dir)->fid, name, false);
}

static int v9fs_rename(struct vfs_inode *odir, const char *oname,
                       struct vfs_inode *ndir, const char *nname)
{
    return p9_rename(v9fs_client(odir), v9fs_node(odir)->fid, oname,
                     v9fs_node(ndir)->fid, nname);
}

static int v9fs_symlink(struct vfs_inode *dir, const char *name, const char *target)
{
    return p9_symlink(v9fs_client(dir), v9fs_node(dir)->fid, name, target);
}

static int v9fs_link(struct vfs_inode *dir, const char *name, struct vfs_inode *target)
{
    return p9_link(v9fs_client(dir), v9fs_node(dir)->fid, name, v9fs_node(target)->fid);
}

static ssize_t v9fs_readlink(struct vfs_inode *in, char *buf, size_t cap)
{
    return p9_readlink(v9fs_client(in), v9fs_node(in)->fid, buf, cap);
}

static const struct inode_ops v9fs_inode_ops = {
    .prepare  = v9fs_prepare,
    .refresh  = v9fs_refresh,
    .lookup   = v9fs_lookup,
    .create   = v9fs_create,
    .mkdir    = v9fs_mkdir,
    .mknod    = v9fs_mknod,
    .rmdir    = v9fs_rmdir,
    .unlink   = v9fs_unlink,
    .rename   = v9fs_rename,
    .symlink  = v9fs_symlink,
    .link     = v9fs_link,
    .readlink = v9fs_readlink,
    .read     = v9fs_read,
    .write    = v9fs_write,
    .read_pages = v9fs_read_pages,
    .truncate = v9fs_truncate,
    .store    = v9fs_store,
    .readdir  = v9fs_readdir,
    .fsync    = v9fs_fsync,
    .iput     = v9fs_iput,
};
