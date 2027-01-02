/*
 * fs_context.h - how a process sees the files: the directory where relative paths begin, and
 * the permissions that its new files do not get. Its threads share one.
 */
#ifndef FS_CONTEXT_H
#define FS_CONTEXT_H

#include <task.h>
#include <types.h>
#include <vfs.h>

struct task;

struct fs_context {
    refcount_t refs;            /* one for each task */
    struct vfs_path cwd;        /* or none, for the root; guarded by vfs_lock() */
    u32 umask;                  /* atomic */
};

/* A new task gets its own one, and then that of its parent, or a copy of it. */
int fs_context_alloc(struct task *t);
void fs_context_inherit(struct task *child, struct task *parent, bool share);
/* At the end of a task. Does nothing the second time. */
void fs_context_release(struct task *t);

#endif /* FS_CONTEXT_H */
