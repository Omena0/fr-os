/*
 * devfs.c - the filesystem at /dev. See devfs.h.
 *
 * The tree exists once, apart from any mount. A node owns a reference to its inode,
 * and the inode owns the node's memory: a removed node lives on for as long as
 * somebody has the inode.
 */
#include <devfs.h>
#include <panic.h>
#include <kstring.h>
#include <list.h>
#include <vfs.h>
#include <vmm.h>
#include <uapi/errno.h>

#define DEVFS_MAGIC 0x53564544u         /* "DEVS" */

enum { DT_CHR = 2, DT_DIR = 4 };

struct devfs_node {
    char name[32];
    struct vfs_inode *inode;
    u32 rdev;
    devfs_open_fn open;
    void *data;
    struct list_head sibling;
    struct list_head children;          /* of a directory */
};

static struct vfs_super devfs_super;
static struct devfs_node *devfs_root;

static struct devfs_node *node_of(const struct vfs_inode *in)
{
    return in->i_private;
}

static int devfs_lookup(struct vfs_inode *dir, const char *name,
                        struct vfs_inode **out)
{
    struct devfs_node *node;

    list_for_each_entry(node, &node_of(dir)->children, sibling) {
        if (!strcmp(node->name, name)) {
            *out = vfs_inode_get(node->inode);
            return 0;
        }
    }
    return -ENOENT;
}

static int devfs_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out,
                         size_t cap)
{
    struct devfs_node *node;
    u64 index = 0;

    list_for_each_entry(node, &node_of(dir)->children, sibling) {
        size_t len = strlen(node->name);

        if (index++ < *pos)
            continue;
        if (sizeof(*out) + len + 1 > cap)
            return -EINVAL;
        out->d_ino = node->inode->ino;
        out->d_off = (s64)index;
        out->d_reclen = (u16)(sizeof(*out) + len);
        out->d_type = node->open ? DT_CHR : DT_DIR;
        out->d_namlen = (u8)len;
        memcpy(out->d_name, node->name, len + 1);
        *pos = index;
        return 1;
    }
    return 0;
}

static int devfs_getattr(struct vfs_inode *in, struct kstat *st)
{
    memset(st, 0, sizeof(*st));
    st->blksize = PAGE_SIZE;
    st->ino = in->ino;
    st->mode = in->mode;
    st->nlink = in->nlink;
    st->uid = in->uid;
    st->gid = in->gid;
    st->rdev = node_of(in)->rdev;
    return 0;
}

static int devfs_setattr(struct vfs_inode *in, u32 mode, u32 uid, u32 gid)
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

static int devfs_open(struct vfs_inode *in, u32 flags, struct file **out)
{
    struct devfs_node *node = node_of(in);

    return in->nlink ? node->open(node->data, flags, out) : -ENXIO;
}

static void devfs_iput(struct vfs_inode *in)
{
    kfree(in->i_private, sizeof(struct devfs_node));
}

static const struct inode_ops devfs_dir_ops = {
    .lookup = devfs_lookup,
    .readdir = devfs_readdir,
    .getattr = devfs_getattr,
    .setattr = devfs_setattr,
    .iput = devfs_iput,
};

static const struct inode_ops devfs_device_ops = {
    .open = devfs_open,
    .getattr = devfs_getattr,
    .setattr = devfs_setattr,
    .iput = devfs_iput,
};

/* ------------------------------------------------------------- the tree ------ */

static struct devfs_node *node_create(struct devfs_node *dir, const char *name,
                                      u32 mode, const struct inode_ops *ops)
{
    struct devfs_node *node = kmalloc_zeroed(sizeof(*node));

    if (!node)
        return NULL;
    node->inode = vfs_inode_create(&devfs_super);
    if (!node->inode) {
        kfree(node, sizeof(*node));
        return NULL;
    }
    strlcpy(node->name, name, sizeof(node->name));
    list_init(&node->children);
    list_init(&node->sibling);
    node->inode->mode = mode;
    node->inode->nlink = 1;
    node->inode->i_ops = ops;
    node->inode->i_fops = &vfs_file_ops;
    node->inode->i_private = node;
    if (dir) {
        vfs_lock();
        list_add_tail(&node->sibling, &dir->children);
        vfs_unlock();
    }
    return node;
}

struct devfs_node *devfs_mkdir(const char *name)
{
    return node_create(devfs_root, name, VFS_IFDIR | 0755, &devfs_dir_ops);
}

struct devfs_node *devfs_add(struct devfs_node *dir, const char *name, u32 perm,
                             u32 rdev, devfs_open_fn open, void *data)
{
    struct devfs_node *node;

    vfs_lock();
    node = node_create(dir ? dir : devfs_root, name, VFS_IFCHR | perm,
                       &devfs_device_ops);
    if (node) {
        node->rdev = rdev;
        node->open = open;
        node->data = data;
    }
    vfs_unlock();
    return node;
}

void devfs_remove(struct devfs_node *node)
{
    if (!node)
        return;
    vfs_lock();
    list_del_init(&node->sibling);
    node->inode->nlink = 0;             /* the dentry cache looks at this */
    vfs_inode_put(node->inode);
    vfs_unlock();
}

/* ------------------------------------------------------------- mounting ------ */

static int devfs_mount(struct fs_type *fs, const char *devname,
                       struct vfs_mount **out)
{
    struct vfs_mount *mnt = kmalloc_zeroed(sizeof(*mnt));

    (void)fs;
    (void)devname;
    if (!mnt)
        return -ENOMEM;
    mnt->mnt_sb = &devfs_super;
    mnt->mnt_root = vfs_dentry_create(devfs_root->inode, "/", NULL);
    if (!mnt->mnt_root) {
        kfree(mnt, sizeof(*mnt));
        return -ENOMEM;
    }
    *out = mnt;
    return 0;
}

static struct fs_type devfs_type = {
    .name = "devfs",
    .mount = devfs_mount,
};

void vfs_init_devfs(void)
{
    devfs_super.s_magic = DEVFS_MAGIC;
    devfs_super.s_blocksize = PAGE_SIZE;
    devfs_super.s_name = "devfs";
    list_init(&devfs_super.s_inodes);
    devfs_root = node_create(NULL, "", VFS_IFDIR | 0755, &devfs_dir_ops);
    if (!devfs_root)
        panic("devfs: no memory for the root");
    devfs_super.s_root_inode = devfs_root->inode;
    vfs_register_type(&devfs_type);
}
