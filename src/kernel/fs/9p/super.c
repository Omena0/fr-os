/*
 * super.c - mounting what a 9P server shares.
 */
#include <klog.h>
#include <kprintf.h>
#include "v9fs.h"

KLOG_SUBSYSTEM("9p");

#define V9FS_MAGIC 0x01021997u

/* `devname` is the tag of the server. */
static int v9fs_mount(struct fs_type *fs, const char *devname, struct vfs_mount **out)
{
    struct p9_channel *ch = p9_channel_find(devname);
    struct p9_client *c;
    struct vfs_super *sb;
    struct vfs_mount *mnt;
    struct vfs_inode *root = NULL;
    struct p9_qid qid;
    u32 fid;
    int rc = -ENOMEM;

    (void)fs;
    if (!ch)
        return -ENODEV;
    if (ch->used)
        return -EBUSY;
    c = kmalloc_zeroed(sizeof(*c));
    sb = kmalloc_zeroed(sizeof(*sb));
    mnt = kmalloc_zeroed(sizeof(*mnt));
    if (!c || !sb || !mnt)
        goto fail;
    sb->s_magic = V9FS_MAGIC;
    sb->s_name = "9p";
    sb->s_private = c;
    sb->s_flags = VFS_SHARED;
    sb->s_blocksize = PAGE_SIZE;
    list_init(&sb->s_inodes);

    rc = p9_connect(c, ch, &fid, &qid);
    if (rc == 0)
        rc = v9fs_iget(sb, fid, &qid, &root);
    if (rc == 0) {
        mnt->mnt_root = vfs_dentry_create(root, "/", NULL);
        rc = mnt->mnt_root ? 0 : -ENOMEM;
    }
    if (rc < 0) {
        vfs_inode_put(root);
        p9_disconnect(c);
        klog(KLOG_ERROR, "%s: could not mount: %d", ch->tag, rc);
        goto fail;
    }
    sb->s_root_inode = root;
    mnt->mnt_sb = sb;
    ch->used = true;
    *out = mnt;
    return 0;

fail:
    kfree(mnt, sizeof(*mnt));
    kfree(sb, sizeof(*sb));
    kfree(c, sizeof(*c));
    return rc;
}

void vfs_mount_shares(void)
{
    struct p9_channel *ch = NULL;

    while ((ch = p9_channel_next(ch)) != NULL) {
        char target[P9_TAG_MAX + 2];
        int rc;

        if (ch->used)
            continue;           /* it is the root */
        ksnprintf(target, sizeof(target), "/%s", ch->tag);
        rc = strchr(ch->tag, '/') || !strcmp(ch->tag, ".") || !strcmp(ch->tag, "..")
             ? -EINVAL : vfs_mkdir(target, 0755);
        if (rc == 0 || rc == -EEXIST)
            rc = vfs_mount("9p", ch->tag, target, 0);
        if (rc < 0)
            klog(KLOG_ERROR, "could not mount \"%s\" at %s: %d", ch->tag, target, rc);
    }
}

static struct fs_type v9fs_type = {
    .name = "9p",
    .mount = v9fs_mount,
};

void vfs_init_9p(void)
{
    vfs_register_type(&v9fs_type);
}
