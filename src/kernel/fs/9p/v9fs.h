/*
 * v9fs.h - directories of another system, such as the host of a virtual machine.
 *
 *   client.c   the messages to the server
 *   super.c    mounting
 *   inode.c    names and attributes
 *   file.c     opening, reading and writing, and listing directories
 *
 * Others change the files too, and the server does not tell. So the superblock has
 * VFS_SHARED: the VFS asks for every name again, and forgets what nobody uses. An inode
 * here is a file that is in use, and its attributes are those of the last time it was
 * asked about. Contents are never kept.
 *
 * If the file of an inode is deleted on the server while it is open here, and its number
 * is given to a new file, the two cannot be told apart. 9P has no generation that all
 * filesystems of a host support.
 */
#ifndef V9FS_H
#define V9FS_H

#include <kstring.h>
#include <uapi/errno.h>
#include <vfs.h>
#include <vmm.h>
#include "client.h"

enum v9fs_access { V9FS_READ, V9FS_WRITE, V9FS_ACCESSES };

struct v9fs_node {
    u64 path;                   /* of the qid */
    u32 fid;                    /* for names and attributes, never opened */
    /* Opened, or P9_NO_FID. Both can be the same one. They keep working after the last
     * name is gone. */
    u32 io[V9FS_ACCESSES];

    /* Of a directory: the part that was read last, which begins at `position`. */
    u8 *listing;
    size_t listing_len, listing_at;
    u64 position;
};

static inline struct p9_client *v9fs_client(const struct vfs_inode *in)
{
    return in->i_sb->s_private;
}

static inline struct v9fs_node *v9fs_node(const struct vfs_inode *in)
{
    return in->i_private;
}

/* The inode of a fid that p9_walk() has made, which now belongs to it. There is only one
 * for each file. Returns a new reference in *out. */
int v9fs_iget(struct vfs_super *sb, u32 fid, const struct p9_qid *qid,
              struct vfs_inode **out);
u32 v9fs_ino(u64 path);

/* Set what `which` says (P9_SET_*), and read all of the attributes again. */
int v9fs_setattr(struct vfs_inode *in, u32 which, const struct p9_attr *attr);

int v9fs_prepare(struct vfs_inode *in, u32 flags);
ssize_t v9fs_read(struct vfs_inode *in, u64 off, void *buf, size_t len);
ssize_t v9fs_write(struct vfs_inode *in, u64 off, const void *buf, size_t len);
int v9fs_read_pages(struct vfs_inode *in, struct cached_page **pages, u32 count);
int v9fs_truncate(struct vfs_inode *in, u64 size);
int v9fs_fsync(struct vfs_inode *in);
int v9fs_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out, size_t cap);
void v9fs_close(struct vfs_inode *in);          /* the fids in io, and the listing */

#endif
