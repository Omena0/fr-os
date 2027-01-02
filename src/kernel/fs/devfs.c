/*
 * devfs.c - the filesystem at /dev. See devfs.h.
 *
 * The tree exists once, apart from any mount. A node owns a reference to its inode,
 * and the inode owns the node's memory: a removed node lives on for as long as
 * somebody has the inode.
 */
#include <devfs.h>
#include <module.h>
#include <panic.h>
#include <kprintf.h>
#include <kstring.h>
#include <list.h>
#include <vfs.h>
#include <vmm.h>
#include <uapi/errno.h>

#define DEVFS_MAGIC 0x53564544u         /* "DEVS" */

/* d_type is the type in the mode, moved down. */
#define DT_SHIFT 12

struct devfs_node {
    char name[32];
    struct vfs_inode *inode;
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
        out->d_type = (u8)((node->inode->mode & VFS_IFMT) >> DT_SHIFT);
        out->d_namlen = (u8)len;
        memcpy(out->d_name, node->name, len + 1);
        *pos = index;
        return 1;
    }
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
    .iput = devfs_iput,
};

static ssize_t devfs_readlink(struct vfs_inode *in, char *buf, size_t cap)
{
    if (cap < in->size + 1)
        return -ENAMETOOLONG;
    memcpy(buf, node_of(in)->data, in->size + 1);
    return (ssize_t)in->size;
}

static const struct inode_ops devfs_link_ops = {
    .readlink = devfs_readlink,
    .iput = devfs_iput,
};

static const struct inode_ops devfs_device_ops = {
    .open = devfs_open,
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

static struct devfs_node *device_add(struct devfs_node *dir, const char *name, u32 mode,
                                     u32 rdev, devfs_open_fn open, void *data)
{
    struct devfs_node *node;

    vfs_lock();
    node = node_create(dir ? dir : devfs_root, name, mode, &devfs_device_ops);
    if (node) {
        node->inode->rdev = rdev;
        node->open = open;
        node->data = data;
    }
    vfs_unlock();
    return node;
}

struct devfs_node *devfs_add(struct devfs_node *dir, const char *name, u32 perm,
                             u32 rdev, devfs_open_fn open, void *data)
{
    return device_add(dir, name, VFS_IFCHR | perm, rdev, open, data);
}
EXPORT_SYMBOL(devfs_add);

struct devfs_node *devfs_add_block(const char *name, u32 perm, u32 rdev,
                                   devfs_open_fn open, void *data)
{
    return device_add(NULL, name, VFS_IFBLK | perm, rdev, open, data);
}

struct devfs_node *devfs_link(const char *name, const char *target)
{
    struct devfs_node *node;

    vfs_lock();
    node = node_create(devfs_root, name, VFS_IFLNK | 0777, &devfs_link_ops);
    if (node) {
        node->data = (void *)target;
        node->inode->size = strlen(target);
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
EXPORT_SYMBOL(devfs_remove);

static struct devfs_node *find_device(struct devfs_node *dir, u32 rdev, u32 mode)
{
    struct devfs_node *node;

    list_for_each_entry(node, &dir->children, sibling)
        if (node->inode->rdev == rdev && !((node->inode->mode ^ mode) & VFS_IFMT))
            return node;
    return NULL;
}

/* The device with this number, and in *dir the directory that it is in. */
static struct devfs_node *find_anywhere(u32 rdev, u32 mode, struct devfs_node **dir)
{
    struct devfs_node *node = find_device(devfs_root, rdev, mode), *sub;

    *dir = devfs_root;
    if (node)
        return node;
    list_for_each_entry(sub, &devfs_root->children, sibling) {
        *dir = sub;
        node = find_device(sub, rdev, mode);
        if (node)
            return node;
    }
    return NULL;
}

bool devfs_path_of(u32 rdev, u32 mode, char *buf, size_t size)
{
    struct devfs_node *dir, *node = find_anywhere(rdev, mode, &dir);

    if (!node)
        return false;
    ksnprintf(buf, size, "%s%s%s", dir->name, dir == devfs_root ? "" : "/", node->name);
    return true;
}

int devfs_open_number(u32 rdev, u32 mode, u32 flags, struct file **out)
{
    struct devfs_node *dir, *node = find_anywhere(rdev, mode, &dir);

    return node ? node->open(node->data, flags, out) : -ENXIO;
}

/* ------------------------------------------------------------- mounting ------ */

static int devfs_mount(const struct vfs_source *source, struct vfs_super **out)
{
    (void)source;
    *out = &devfs_super;
    return 0;
}

static struct fs_type devfs_type = {
    .name = "devfs",
    .mount = devfs_mount,
};

static int devfs_init(void)
{
    devfs_super.s_magic = DEVFS_MAGIC;
    devfs_super.s_blocksize = PAGE_SIZE;
    devfs_super.s_name = "devfs";
    devfs_super.s_flags = VFS_VOLATILE | VFS_NO_DOTS;
    vfs_super_init(&devfs_super);
    devfs_root = node_create(NULL, "", VFS_IFDIR | 0755, &devfs_dir_ops);
    if (!devfs_root)
        panic("devfs: no memory for the root");
    devfs_super.s_root_inode = devfs_root->inode;
    devfs_super.s_mounts = 1;           /* it stays when nobody has it mounted */
    /* What a program has open, for one that only takes the name of a file. */
    devfs_link("fd", "/proc/self/fd");
    devfs_link("stdin", "/proc/self/fd/0");
    devfs_link("stdout", "/proc/self/fd/1");
    devfs_link("stderr", "/proc/self/fd/2");
    return vfs_register_type(&devfs_type);
}

fs_initcall(devfs_init);
