/*
 * fs_context.c - the working directory and umask of processes. See fs_context.h.
 */
#include <fs_context.h>
#include <mm.h>
#include <task.h>
#include <uapi/errno.h>

int fs_context_alloc(struct task *t)
{
    t->fs = kmalloc_zeroed(sizeof(*t->fs));
    if (!t->fs)
        return -ENOMEM;
    refcount_set(&t->fs->refs, 1);
    return 0;
}

void fs_context_inherit(struct task *child, struct task *parent, bool share)
{
    if (share) {
        fs_context_release(child);
        refcount_inc(&parent->fs->refs);
        child->fs = parent->fs;
        return;
    }
    vfs_lock();
    child->fs->cwd = vfs_path_get(&parent->fs->cwd);
    vfs_unlock();
    child->fs->umask = __atomic_load_n(&parent->fs->umask, __ATOMIC_RELAXED);
}

void fs_context_release(struct task *t)
{
    struct fs_context *fs;

    if (!t->fs)
        return;
    vfs_lock();                 /* procfs may be looking at it */
    fs = t->fs;
    t->fs = NULL;
    vfs_unlock();
    if (!refcount_dec_and_test(&fs->refs))
        return;
    vfs_path_put(&fs->cwd);
    kfree(fs, sizeof(*fs));
}
