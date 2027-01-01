/*
 * file.c - the contents of files and directories on a 9P server.
 */
#include <uapi/dirent.h>
#include "v9fs.h"

/* As much of a directory as is read at once. */
#define LISTING_BYTES 16384u

/* Open the file for this kind of access, unless it is. */
static int file_open(struct vfs_inode *in, enum v9fs_access access)
{
    struct p9_client *c = v9fs_client(in);
    struct v9fs_node *node = v9fs_node(in);
    u32 fid;
    int rc;

    if (node->io[access] != P9_NO_FID)
        return 0;
    rc = p9_walk(c, node->fid, NULL, &fid, NULL);
    if (rc < 0)
        return rc;
    rc = p9_open(c, fid, access == V9FS_WRITE ? P9_WRONLY : P9_RDONLY);
    if (rc < 0) {
        p9_clunk(c, fid);
        return rc;
    }
    node->io[access] = fid;
    return 0;
}

void v9fs_close(struct vfs_inode *in)
{
    struct p9_client *c = v9fs_client(in);
    struct v9fs_node *node = v9fs_node(in);

    if (node->io[V9FS_WRITE] != node->io[V9FS_READ])
        p9_clunk(c, node->io[V9FS_WRITE]);
    p9_clunk(c, node->io[V9FS_READ]);
    node->io[V9FS_READ] = node->io[V9FS_WRITE] = P9_NO_FID;
    kfree(node->listing, LISTING_BYTES);
    node->listing = NULL;
    node->listing_len = node->listing_at = 0;
}

/* Opening it on the server now and not at the first read has two reasons: the file may
 * lose its name until then, and open(2) is where programs expect an error. */
int v9fs_prepare(struct vfs_inode *in, u32 flags)
{
    u32 mode = flags & O_ACCMODE;
    int rc = 0;

    if (!in->i_fops)
        return 0;
    if (mode != O_WRONLY)
        rc = file_open(in, V9FS_READ);
    if (rc == 0 && mode != O_RDONLY)
        rc = file_open(in, V9FS_WRITE);
    return rc;
}

ssize_t v9fs_read(struct vfs_inode *in, u64 off, void *buf, size_t len)
{
    size_t done = 0;
    ssize_t n = file_open(in, V9FS_READ);

    while (n >= 0 && done < len) {
        n = p9_read(v9fs_client(in), v9fs_node(in)->io[V9FS_READ], off + done,
                    (u8 *)buf + done, len - done);
        if (n <= 0)
            break;
        done += (size_t)n;
    }
    return done ? (ssize_t)done : n;
}

/* For mappings. read(2) asks the server each time, because the file can have changed. */
int v9fs_read_pages(struct vfs_inode *in, struct cached_page **pages, u32 count)
{
    for (u32 i = 0; i < count; i++) {
        ssize_t n = v9fs_read(in, pages[i]->index << PAGE_SHIFT, pages[i]->data, PAGE_SIZE);

        if (n < 0)
            return (int)n;
        memset(pages[i]->data + n, 0, PAGE_SIZE - (size_t)n);
    }
    return 0;
}

ssize_t v9fs_write(struct vfs_inode *in, u64 off, const void *buf, size_t len)
{
    size_t done = 0;
    ssize_t n = file_open(in, V9FS_WRITE);

    while (n >= 0 && done < len) {
        n = p9_write(v9fs_client(in), v9fs_node(in)->io[V9FS_WRITE], off + done,
                     (const u8 *)buf + done, len - done);
        if (n <= 0)
            break;
        done += (size_t)n;
    }
    pagecache_update(in, off, buf, done);
    return done ? (ssize_t)done : n;
}

int v9fs_truncate(struct vfs_inode *in, u64 size)
{
    int rc = pagecache_resize(in, size);

    /* If it does not work, this gets the old size back. */
    return rc < 0 ? rc : v9fs_setattr(in, P9_SET_SIZE, &(struct p9_attr){ .size = size });
}

/* What was written is with the server, which outlives us. This gets it to the disk. */
int v9fs_fsync(struct vfs_inode *in)
{
    const struct v9fs_node *node = v9fs_node(in);
    u32 fid = node->io[V9FS_WRITE] != P9_NO_FID ? node->io[V9FS_WRITE]
                                                : node->io[V9FS_READ];

    return fid == P9_NO_FID ? 0 : p9_fsync(v9fs_client(in), fid);
}

/* ------------------------------------------------------------ directories -- */

/* Read the part of the directory from `pos` on. Returns the number of bytes. */
static ssize_t listing_read(struct vfs_inode *dir, u64 pos)
{
    struct v9fs_node *node = v9fs_node(dir);
    ssize_t n = file_open(dir, V9FS_READ);

    if (n < 0)
        return n;
    if (!node->listing)
        node->listing = kmalloc(LISTING_BYTES);
    if (!node->listing)
        return -ENOMEM;
    n = p9_readdir(v9fs_client(dir), node->io[V9FS_READ], pos, node->listing,
                   LISTING_BYTES);
    node->position = pos;
    node->listing_at = 0;
    node->listing_len = n > 0 ? (size_t)n : 0;
    return n;
}

int v9fs_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out, size_t cap)
{
    struct v9fs_node *node = v9fs_node(dir);
    struct p9_dirent entry;

    for (;;) {
        /* From the start means from what there is now. */
        if (!*pos || node->position != *pos || node->listing_at == node->listing_len) {
            ssize_t n = listing_read(dir, *pos);

            if (n <= 0)
                return (int)n;
        }
        if (!p9_next_dirent(node->listing, node->listing_len, &node->listing_at,
                            &entry)) {
            node->listing_at = node->listing_len;
            return -EIO;
        }
        if (entry.length && entry.length <= VFS_NAME_MAX)
            break;
        *pos = node->position = entry.next;     /* no program could use it */
    }
    if (sizeof(*out) + entry.length + 1 > cap) {
        node->listing_at = node->listing_len;
        return -EINVAL;
    }
    *out = (struct kdirent){
        .d_ino = v9fs_ino(entry.qid.path),
        .d_off = (s64)entry.next,
        .d_reclen = (u16)(sizeof(*out) + entry.length),
        .d_type = entry.type,
        .d_namlen = (u8)entry.length,
    };
    memcpy(out->d_name, entry.name, entry.length);
    out->d_name[entry.length] = '\0';
    *pos = node->position = entry.next;
    return 1;
}
