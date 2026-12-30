/*
 * frfs.c - the FrFS on-disk filesystem.
 *
 * Layout (tools/mkfs.py writes it):
 *   block 0            superblock
 *   block 1            inode bitmap
 *   block 2            block bitmap
 *   block 3..          inode table, 128 bytes per inode
 *   data_block_start.. data blocks, 12 direct per inode plus one single
 *                      indirect block
 *
 * This file is both the volume scanner (fs_mount_root, which identifies a
 * device carrying an FrFS superblock) and the VFS driver (vfs_init_frfs +
 * frfs_mount), which publishes the same tree as vfs_inodes. The mount is
 * read-only: the inode op table has no create/mkdir/write, so write(2) and
 * open-for-write return EROFS. The VFS layer (vfs.h) is what the syscalls talk
 * to; this driver is how FrFS fills it in. An ext4 driver or a page cache
 * plugs into the same interface and none of them has to know this layout.
 */
#include <block.h>
#include <fs.h>
#include <vfs.h>
#include <klog.h>
#include <kstring.h>
#include <sched.h>
#include <process.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>

#define FRFS_MAGIC 0x53465246u

struct frfs_superblock {
    u32 magic;
    u32 version;
    u32 block_size;
    u32 total_blocks;
    u32 inode_count;
    u32 inode_size;
    u32 inode_table_block;
    u32 inode_bitmap_block;
    u32 block_bitmap_block;
    u32 data_block_start;
    u32 root_inode;
    u32 flags;
    u64 created;
} __attribute__((packed));

struct frfs_disk_inode {
    u16 mode;
    u16 nlink;
    u32 uid;
    u32 gid;
    u64 size;
    u64 blocks;
    u32 mtime;
    u32 flags;
    u32 direct[12];
    u32 indirect;
    u32 reserved[10];
} __attribute__((packed));

struct frfs_dirent {
    u32 ino;
    u16 rec_len;
    u8 name_len;
    u8 type;
    char name[];
} __attribute__((packed));

static struct fs_super frfs;
static bool frfs_mounted;

static int frfs_read_block(u32 block, void *buf)
{
    if (!frfs.dev || block >= frfs.total_blocks)
        return -EIO;
    return block_read(frfs.dev,
                      (u64)block * (frfs.block_size / BLOCK_SECTOR_SIZE),
                      frfs.block_size / BLOCK_SECTOR_SIZE, buf) < 0 ? -EIO : 0;
}

static int frfs_read_inode(u32 ino, struct fs_inode *out)
{
    u8 block[4096];
    u64 byte_off;
    u32 blk;
    size_t within;
    struct frfs_disk_inode di;
    int r;

    if (!frfs_mounted)
        return -EIO;
    if (ino == 0 || ino > frfs.inode_count)
        return -EINVAL;

    byte_off = (u64)(ino - 1) * frfs.inode_size;
    blk = frfs.inode_table_block + (u32)(byte_off / frfs.block_size);
    within = (size_t)(byte_off % frfs.block_size);
    if (within + sizeof(di) > frfs.block_size)
        return -EIO;

    r = frfs_read_block(blk, block);
    if (r < 0)
        return r;
    memcpy(&di, block + within, sizeof(di));

    out->ino = ino;
    out->mode = di.mode;
    out->nlink = di.nlink;
    out->size = di.size;
    out->blocks = di.blocks;
    memcpy(out->direct, di.direct, sizeof(out->direct));
    out->indirect = di.indirect;
    return 0;
}

static u32 inode_block_at(const struct fs_inode *in, u32 index, u8 *scratch)
{
    u32 *ptrs;

    if (index < 12)
        return in->direct[index];

    if (!in->indirect)
        return 0;
    if (frfs_read_block(in->indirect, scratch) < 0)
        return 0;

    ptrs = (u32 *)scratch;
    index -= 12;
    if (index >= 4096 / sizeof(u32))
        return 0;
    return ptrs[index];
}

ssize_t fs_read_inode_data(const struct fs_inode *in, u64 off, void *buf,
                           size_t len)
{
    u8 block[4096];
    u8 indirect[4096];
    size_t done = 0;

    if (!in || off >= in->size)
        return 0;
    if (len > in->size - off)
        len = (size_t)(in->size - off);

    while (done < len) {
        u64 pos = off + done;
        u32 index = (u32)(pos / frfs.block_size);
        size_t within = (size_t)(pos % frfs.block_size);
        size_t n = frfs.block_size - within;
        u32 b;

        if (n > len - done)
            n = len - done;

        b = inode_block_at(in, index, indirect);
        if (b == 0) {
            /* A hole reads as zeroes, the same as an unwritten tail. */
            memset((u8 *)buf + done, 0, n);
            done += n;
            continue;
        }
        if (frfs_read_block(b, block) < 0)
            return done ? (ssize_t)done : -EIO;
        memcpy((u8 *)buf + done, block + within, n);
        done += n;
    }
    return (ssize_t)done;
}

int fs_read_all(const struct fs_inode *in, void **buf, size_t *size)
{
    void *p;
    size_t bytes;
    ssize_t n;

    if (!in)
        return -EINVAL;
    if (!(in->mode & FS_IFREG))
        return -EISDIR;
    if (in->size > (u64)SIZE_MAX)
        return -EFBIG;

    bytes = (size_t)in->size;
    p = kmalloc(bytes ? bytes : 1);
    if (!p)
        return -ENOMEM;
    n = bytes ? fs_read_inode_data(in, 0, p, bytes) : 0;
    if (n < 0) {
        kfree(p, bytes ? bytes : 1);
        return (int)n;
    }
    *buf = p;
    *size = (size_t)n;
    return 0;
}

/* Look up one name in a directory inode. */
static int frfs_lookup(const struct fs_inode *dir, const char *name,
                       size_t name_len, struct fs_inode *out)
{
    u8 block[4096];
    u8 indirect[4096];
    u64 pos = 0;

    while (pos < dir->size) {
        u32 index = (u32)(pos / frfs.block_size);
        size_t within = (size_t)(pos % frfs.block_size);
        u32 b = inode_block_at(dir, index, indirect);
        struct frfs_dirent *de;
        int r;

        if (b == 0) {
            pos = (u64)(index + 1) * frfs.block_size;
            continue;
        }
        r = frfs_read_block(b, block);
        if (r < 0)
            return r;
        if (within > frfs.block_size - sizeof(*de))
            return -EIO;
        de = (struct frfs_dirent *)(block + within);
        if (de->rec_len < sizeof(*de) ||
            de->rec_len > frfs.block_size - within ||
            de->name_len > de->rec_len - sizeof(*de))
            return -EIO;
        if (de->ino && de->name_len == name_len &&
            memcmp(de->name, name, name_len) == 0)
            return frfs_read_inode(de->ino, out);
        pos += de->rec_len;
    }
    return -ENOENT;
}

int fs_path_lookup(const char *path, struct fs_inode *out)
{
    struct fs_inode cur;
    char name[256];
    const char *p = path;
    int r;

    if (!frfs_mounted)
        return -ENOENT;
    if (!path || !*path)
        return -ENOENT;

    r = frfs_read_inode(frfs.root_ino, &cur);
    if (r < 0)
        return r;

    while (*p) {
        size_t len = 0;

        while (*p == '/')
            p++;
        if (!*p)
            break;
        while (*p && *p != '/') {
            if (len + 1 >= sizeof(name))
                return -ENAMETOOLONG;
            name[len++] = *p++;
        }
        name[len] = '\0';

        if (!(cur.mode & FS_IFDIR))
            return -ENOTDIR;
        r = frfs_lookup(&cur, name, len, out);
        if (r < 0)
            return r;
        cur = *out;
    }
    *out = cur;
    return 0;
}

int fs_read_inode(u32 ino, struct fs_inode *out)
{
    return frfs_read_inode(ino, out);
}

bool fs_mounted(void)
{
    return frfs_mounted;
}

/* Scan the block devices for one carrying an FrFS superblock and fill the
 * `frfs` geometry globals. Returns 0 and sets frfs_mounted, or -errno. */
static int frfs_scan(void)
{
    u8 sb[BLOCK_SECTOR_SIZE];
    struct frfs_superblock s;
    int count;

    if (frfs_mounted)
        return 0;

    count = block_init();

    for (int i = 0; i < count; i++) {
        struct block_device *dev = block_device_at(i);

        if (!dev || block_read(dev, 0, 1, sb) < 0)
            continue;
        memcpy(&s, sb, sizeof(s));
        if (s.magic != FRFS_MAGIC)
            continue;
        if (s.version != 1 || s.block_size != 4096 ||
            s.inode_size != 128 || s.root_inode == 0) {
            klog_emit(KLOG_WARN, "frfs", "%s: unsupported FrFS image "
                      "(version %u, block %u, inode %u)",
                      dev->name, s.version, s.block_size, s.inode_size);
            continue;
        }
        frfs.dev = dev;
        frfs.block_size = s.block_size;
        frfs.total_blocks = s.total_blocks;
        frfs.inode_count = s.inode_count;
        frfs.inode_size = s.inode_size;
        frfs.inode_table_block = s.inode_table_block;
        frfs.data_block_start = s.data_block_start;
        frfs.root_ino = s.root_inode;
        frfs_mounted = true;
        klog_emit(KLOG_INFO, "frfs",
                  "mounted %s: %u blocks of %u bytes, %u inodes, root %u",
                  dev->name, s.total_blocks, s.block_size,
                  s.inode_count, s.root_inode);
        return 0;
    }

    klog_emit(KLOG_WARN, "frfs", "no FrFS volume found");
    return -ENOENT;
}

int fs_mount_root(void)
{
    return frfs_scan();
}

/* Fill a kstat from an inode's metadata (stat, lstat, fstat). */
int fs_inode_stat(const struct fs_inode *in, struct kstat *st)
{
    if (!in)
        return -EBADF;
    memset(st, 0, sizeof(*st));
    st->size = in->size;
    st->blksize = frfs.block_size;
    st->blocks = in->blocks;
    st->ino = in->ino;
    st->mode = in->mode;
    st->nlink = in->nlink;
    return 0;
}

/* =============================================== VFS driver (frfs) ==========
 *
 * The syscalls and exec speak to the VFS (vfs.h); this is that driver. It
 * keeps the block-level reading primitives above and re-publishes each on-disk
 * inode as a vfs_inode whose i_private is a copy of the on-disk metadata.
 * Read-only: the inode op table has no create/mkdir/write, so write attempts
 * fail with EROFS from the shared vfs_file_ops.
 */

static struct vfs_super *frfs_vfs_sb;
static const struct inode_ops frfs_inode_ops;

/* Build a vfs_inode wrapping on-disk metadata `src` on superblock `sb`.
 * Returns a new-ref inode or NULL. */
static struct vfs_inode *frfs_vfs_mkinode(struct vfs_super *sb,
                                          const struct fs_inode *src)
{
    struct fs_inode *copy = kmalloc(sizeof(*copy));
    struct vfs_inode *in;

    if (!copy)
        return NULL;
    *copy = *src;
    in = vfs_inode_create(sb);
    if (!in) {
        kfree(copy, sizeof(*copy));
        return NULL;
    }
    in->mode = src->mode;
    in->nlink = src->nlink;
    in->size = src->size;
    in->blocks = src->blocks;
    in->ino = src->ino;
    in->i_private = copy;
    in->i_ops = &frfs_inode_ops;
    in->i_fops = &vfs_file_ops;
    return in;
}

static int frfs_vfs_lookup(struct vfs_inode *dir, const char *name,
                           struct vfs_inode **out)
{
    struct fs_inode child;

    if (!dir || !(dir->mode & VFS_IFDIR))
        return -ENOTDIR;
    if (!dir->i_private)
        return -ENOENT;
    if (frfs_lookup(dir->i_private, name, strlen(name), &child) < 0)
        return -ENOENT;
    *out = frfs_vfs_mkinode(dir->i_sb, &child);
    return *out ? 0 : -ENOMEM;
}

static ssize_t frfs_vfs_read(struct vfs_inode *in, u64 off, void *buf,
                             size_t len)
{
    if (!in || (in->mode & VFS_IFMT) != VFS_IFREG)
        return -EISDIR;
    return fs_read_inode_data(in->i_private, off, buf, len);
}

static int frfs_vfs_getattr(struct vfs_inode *in, struct kstat *st)
{
    return fs_inode_stat(in->i_private, st);
}

static int frfs_vfs_readdir(struct vfs_inode *dir, u64 *pos,
                            struct kdirent *out, size_t cap)
{
    struct fs_inode *in = dir ? dir->i_private : NULL;
    u8 block[4096];
    u8 indirect[4096];
    u64 p = *pos;

    if (!in || !(in->mode & FS_IFDIR))
        return -ENOTDIR;

    while (p < in->size) {
        u32 index = (u32)(p / frfs.block_size);
        size_t within = (size_t)(p % frfs.block_size);
        u32 b = inode_block_at(in, index, indirect);
        struct frfs_dirent *de;
        int r;

        if (b == 0) {
            p = (u64)(index + 1) * frfs.block_size;
            continue;
        }
        r = frfs_read_block(b, block);
        if (r < 0)
            return r;
        if (within > frfs.block_size - sizeof(*de))
            return -EIO;
        de = (struct frfs_dirent *)(block + within);
        if (de->rec_len < sizeof(*de) ||
            de->rec_len > frfs.block_size - within ||
            de->name_len > de->rec_len - sizeof(*de))
            return -EIO;
        if (de->ino == 0) {
            p += de->rec_len;
            continue;
        }
        if (sizeof(*out) + (size_t)de->name_len + 1 > cap)
            return -EINVAL;
        out->d_ino = de->ino;
        out->d_off = (s64)(p + de->rec_len);
        out->d_reclen = (u16)(sizeof(*out) + de->name_len);
        out->d_type = de->type == 2 ? 4 : 8;   /* DT_DIR : DT_REG */
        out->d_namlen = de->name_len;
        memcpy(out->d_name, de->name, de->name_len);
        out->d_name[de->name_len] = '\0';
        *pos = p + de->rec_len;
        return 1;
    }
    return 0;
}

static void frfs_vfs_iput(struct vfs_inode *in)
{
    if (in && in->i_private)
        kfree(in->i_private, sizeof(struct fs_inode));
    in->i_private = NULL;
}

static const struct inode_ops frfs_inode_ops = {
    .lookup  = frfs_vfs_lookup,
    .read    = frfs_vfs_read,
    .getattr = frfs_vfs_getattr,
    .readdir = frfs_vfs_readdir,
    .iput    = frfs_vfs_iput,
};

static int frfs_mount(struct fs_type *fs, const char *devname,
                      struct vfs_mount **mount_ret)
{
    struct vfs_super *sb;
    struct fs_inode root_disk;
    struct vfs_inode *root;
    struct vfs_dentry *rootd;
    struct vfs_mount *mnt;

    (void)fs;
    (void)devname;
    if (frfs_scan() < 0)
        return -ENODEV;

    sb = kmalloc_zeroed(sizeof(*sb));
    mnt = kmalloc_zeroed(sizeof(*mnt));
    if (!sb || !mnt) {
        kfree(sb, sizeof(*sb));
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    sb->s_magic = FRFS_MAGIC;
    sb->s_flags = VFS_RDONLY;
    sb->s_blocksize = frfs.block_size;
    sb->s_name = "frfs";
    spinlock_init(&sb->s_lock);
    list_init(&sb->s_inodes);

    if (frfs_read_inode(frfs.root_ino, &root_disk) < 0) {
        kfree(sb, sizeof(*sb));
        kfree(mnt, sizeof(*mnt));
        return -EIO;
    }
    root = frfs_vfs_mkinode(sb, &root_disk);
    if (!root) {
        kfree(sb, sizeof(*sb));
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    rootd = vfs_dentry_create(root, "/", NULL);
    if (!rootd) {
        vfs_inode_put(root);
        kfree(sb, sizeof(*sb));
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    root->i_dentry = rootd;
    sb->s_root_inode = root;
    frfs_vfs_sb = sb;

    mnt->mnt_sb = sb;
    mnt->mnt_root = rootd;
    *mount_ret = mnt;
    return 0;
}

static struct fs_type frfs_type = {
    .name  = "frfs",
    .mount = frfs_mount,
};

/* Called early in main(); registers the root filesystem driver and mounts the
 * read-only volume. */
void vfs_init_frfs(void)
{
    vfs_register_type(&frfs_type);
}
