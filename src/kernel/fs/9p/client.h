/*
 * client.h - the calls of 9P2000.L, the variant of 9P for Linux.
 *
 * A fid is a number of ours for a file on the server. p9_walk() makes one, and it
 * stays until p9_clunk(). One that has been opened is for reading and writing, and no
 * longer for walking or opening.
 *
 * The functions return 0 or a negative errno, unless they say something else. The
 * caller holds vfs_lock(), so there is one call at a time.
 */
#ifndef P9_CLIENT_H
#define P9_CLIENT_H

#include <p9_channel.h>
#include <types.h>

#define P9_NO_FID (~0u)

/* Flags of p9_open() and p9_create(), which are those of Linux. */
#define P9_RDONLY 0x00u
#define P9_WRONLY 0x01u
#define P9_RDWR   0x02u
#define P9_EXCL   0x80u

struct p9_client {
    struct p9_channel *channel;
    u32 size;                   /* of the largest message */
    u32 next_fid;
    u32 *free_fids;             /* given back, to be used again */
    u32 free_count, free_room;

    /* The message that is being written or read. */
    u8 *message;
    u32 at, end;
    bool broken;                /* it does not fit, or is shorter than it should be */
};

/* What identifies a file as long as it exists. */
struct p9_qid {
    u8 type;
    u32 version;
    u64 path;
};

struct p9_attr {
    u32 mode, uid, gid;
    u64 nlink, rdev, size, blocks;
    u64 atime, mtime, ctime;    /* ns since 1970 */
};

/* Which fields p9_setattr() sets. The values are those of the protocol. */
#define P9_SET_MODE  0x0001u
#define P9_SET_UID   0x0002u
#define P9_SET_GID   0x0004u
#define P9_SET_SIZE  0x0008u
#define P9_SET_ATIME 0x0090u    /* with the one that says "to this value" */
#define P9_SET_MTIME 0x0120u

/* One name in a directory. `name` is not terminated, and valid until the next call. */
struct p9_dirent {
    struct p9_qid qid;
    u64 next;                   /* the position behind it */
    u8 type;                    /* DT_* */
    u16 length;
    const char *name;
};

/* Agree on a version, and make *root the fid of the directory that is shared. */
int p9_connect(struct p9_client *c, struct p9_channel *ch, u32 *root,
               struct p9_qid *qid);
void p9_disconnect(struct p9_client *c);

/* A new fid for `name` in the directory `fid`, or with NULL for the same file. */
int p9_walk(struct p9_client *c, u32 fid, const char *name, u32 *out,
            struct p9_qid *qid);
void p9_clunk(struct p9_client *c, u32 fid);

struct statfs;

/* Fill in the numbers of blocks and files, and how large a block is. */
int p9_statfs(struct p9_client *c, u32 fid, struct statfs *out);

int p9_getattr(struct p9_client *c, u32 fid, struct p9_attr *attr);
int p9_setattr(struct p9_client *c, u32 fid, u32 which, const struct p9_attr *attr);

int p9_open(struct p9_client *c, u32 fid, u32 flags);
/* `fid` is a directory, and afterwards the new file, opened. */
int p9_create(struct p9_client *c, u32 fid, const char *name, u32 flags, u32 mode);

/* Return the number of bytes, which can be less than `len`. 0 is the end. */
ssize_t p9_read(struct p9_client *c, u32 fid, u64 off, void *buf, size_t len);
ssize_t p9_write(struct p9_client *c, u32 fid, u64 off, const void *buf, size_t len);
ssize_t p9_readdir(struct p9_client *c, u32 fid, u64 off, void *buf, size_t len);
ssize_t p9_readlink(struct p9_client *c, u32 fid, char *buf, size_t len);

/* Take the entry at *at out of what p9_readdir() has returned. */
bool p9_next_dirent(const void *buf, size_t len, size_t *at, struct p9_dirent *out);

int p9_mkdir(struct p9_client *c, u32 dir, const char *name, u32 mode);
int p9_mknod(struct p9_client *c, u32 dir, const char *name, u32 mode, u32 rdev);
int p9_symlink(struct p9_client *c, u32 dir, const char *name, const char *target);
int p9_link(struct p9_client *c, u32 dir, const char *name, u32 fid);
int p9_rename(struct p9_client *c, u32 odir, const char *oname, u32 ndir,
              const char *nname);
int p9_unlink(struct p9_client *c, u32 dir, const char *name, bool is_dir);
int p9_fsync(struct p9_client *c, u32 fid);

#endif
