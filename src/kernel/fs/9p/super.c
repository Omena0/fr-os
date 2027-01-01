/*
 * super.c - mounting what a 9P server shares.
 */
#include <klog.h>
#include <kprintf.h>
#include <module.h>
#include "v9fs.h"

KLOG_SUBSYSTEM("9p");

#define V9FS_MAGIC 0x01021997u

static int v9fs_statfs(struct vfs_super *sb, struct statfs *out)
{
    return p9_statfs(sb->s_private, v9fs_node(sb->s_root_inode)->fid, out);
}

static void v9fs_release(struct vfs_super *sb)
{
    struct p9_client *c = sb->s_private;

    c->channel->used = false;
    p9_disconnect(c);
    kfree(c, sizeof(*c));
    kfree(sb, sizeof(*sb));
}

static const struct super_ops v9fs_super_ops = {
    .statfs = v9fs_statfs,
    .release = v9fs_release,
};

/* The source is the tag of the server. */
static int v9fs_mount(const struct vfs_source *source, struct vfs_super **out)
{
    struct p9_channel *ch = p9_channel_find(source->name);
    struct p9_client *c;
    struct vfs_super *sb;
    struct vfs_inode *root = NULL;
    struct p9_qid qid;
    u32 fid;
    int rc = -ENOMEM;

    if (!ch)
        return -ENODEV;
    if (ch->used)
        return -EBUSY;
    c = kmalloc_zeroed(sizeof(*c));
    sb = kmalloc_zeroed(sizeof(*sb));
    if (!c || !sb)
        goto fail;
    sb->s_magic = V9FS_MAGIC;
    sb->s_name = "9p";
    sb->s_private = c;
    sb->s_ops = &v9fs_super_ops;
    sb->s_flags = VFS_SHARED;
    sb->s_blocksize = PAGE_SIZE;
    vfs_super_init(sb);

    rc = p9_connect(c, ch, &fid, &qid);
    if (rc == 0)
        rc = v9fs_iget(sb, fid, &qid, &root);
    if (rc < 0) {
        p9_disconnect(c);
        klog(KLOG_ERROR, "%s: could not mount: %d", ch->tag, rc);
        goto fail;
    }
    sb->s_root_inode = root;
    ch->used = true;
    *out = sb;
    return 0;

fail:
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
             ? -EINVAL : vfs_mkdir(NULL, target, 0755);
        if (rc == 0 || rc == -EEXIST)
            rc = vfs_mount(ch->tag, target, "9p", 0, "");
        if (rc < 0)
            klog(KLOG_ERROR, "could not mount \"%s\" at %s: %d", ch->tag, target, rc);
    }
}

static struct fs_type v9fs_type = {
    .name = "9p",
    .mount = v9fs_mount,
};

static int v9fs_init(void)
{
    return vfs_register_type(&v9fs_type);
}

fs_initcall(v9fs_init);
