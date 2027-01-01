/*
 * sync.c - getting changes to the disks.
 */
#include <klog.h>
#include <ktime.h>
#include <sched.h>
#include <waitqueue.h>
#include <uapi/errno.h>
#include "internal.h"

/* sync(2): flush every mounted filesystem. It has no way to report an error to
 * its caller, so a failure is logged. */
void vfs_sync(void)
{
    struct vfs_mount *m;

    vfs_lock();
    list_for_each_entry(m, &vfs_mounts_global, mnt_global) {
        int rc = vfs_fsync_inode(m->mnt_sb->s_root_inode);

        if (rc < 0)
            klog_emit(KLOG_ERROR, "vfs", "sync of %s failed: %d",
                      m->mnt_sb->s_name, rc);
    }
    vfs_unlock();
}

void vfs_stop(void)
{
    struct vfs_mount *m;

    vfs_sync();
    vfs_lock();
    list_for_each_entry(m, &vfs_mounts_global, mnt_global) {
        struct vfs_super *sb = m->mnt_sb;
        int rc = 0;

        if (sb->s_ops && sb->s_ops->stop && !(sb->s_flags & VFS_RDONLY))
            rc = sb->s_ops->stop(sb);
        if (rc < 0)
            klog_emit(KLOG_ERROR, "vfs", "could not stop %s: %d", sb->s_name, rc);
    }
    vfs_unlock();
}

/* What a program has written is on the disk after this time, even if it does not ask
 * for it. */
#define WRITEBACK_INTERVAL_NS (5ULL * NSEC_PER_SEC)

static void vfs_writeback_thread(void *arg)
{
    struct waiter w;

    (void)arg;
    waiter_init(&w);
    for (;;) {
        struct vfs_mount *m;

        waiter_reset(&w);
        waiter_sleep(&w, ktime_mono_ns() + WRITEBACK_INTERVAL_NS);
        vfs_lock();
        list_for_each_entry(m, &vfs_mounts_global, mnt_global) {
            struct vfs_super *sb = m->mnt_sb;

            /* A driver says itself what went wrong. */
            if (sb->s_ops && sb->s_ops->writeback && !(sb->s_flags & VFS_RDONLY))
                sb->s_ops->writeback(sb);
        }
        vfs_unlock();
    }
}

void vfs_start_writeback(void)
{
    struct task *t = task_create_kernel(vfs_writeback_thread, NULL, "writeback");

    if (!t) {
        klog_emit(KLOG_ERROR, "vfs", "no memory for the writeback thread");
        return;
    }
    sched_add(t);
}
