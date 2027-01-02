/*
 * proc.h - what the files of procfs share.
 *
 *   tree.c     directories, names, and reading a file
 *   system.c   the files about the whole system
 *   task.c     the files about one process, in its directory
 *
 * Nothing is stored: a name is looked up each time (VFS_SHARED), and the inode only says
 * which entry it is and of which task. All of this runs under vfs_lock().
 */
#ifndef PROC_PROC_H
#define PROC_PROC_H

#include <procfs.h>
#include <task.h>
#include <vfs.h>

struct proc_node;

/* A file, a directory or a link of a known name. It has one of the operations. */
struct proc_entry {
    const char *name;
    u32 mode;
    /* A file about the system, or about a process. With `thread`, only about that one. */
    void (*show)(struct textbuf *out);
    void (*show_task)(struct textbuf *out, struct task *t, bool thread);
    /* What a program writes to a file about a process. Returns 0 or an error. */
    int (*store_task)(const char *text, size_t length, struct task *t);
    /* A link: what it says. */
    void (*link)(struct textbuf *out, const struct proc_node *node);
    /* Where it leads, if that is not what the text says. */
    int (*follow)(const struct proc_node *node, struct vfs_path *out);
    /* A directory. */
    const struct inode_ops *dir;
};

/* What an inode is. */
struct proc_node {
    const struct proc_entry *entry;
    u32 pid;                    /* of the task, or 0 */
    bool thread;                /* below task/ */
    int fd;                     /* of an entry in fd/ */
};

/* tree.c: get the inode for an entry. */
int proc_iget(struct vfs_super *sb, const struct proc_node *node, struct vfs_inode **out);
const struct proc_node *proc_node(const struct vfs_inode *in);
/* A number without anything else, or -1. */
int proc_number(const char *name);
/* For readdir: the next name, at *pos. It sets *pos to `next`. */
int proc_emit(struct vfs_inode *dir, const struct proc_node *node, const char *name,
              u64 next, u64 *pos, struct kdirent *out, size_t cap);
int proc_lookup_in(struct vfs_inode *dir, const struct proc_entry *entries, size_t count,
                   const char *name, struct vfs_inode **out);

/* task.c */
extern const struct proc_entry proc_task_entry;     /* the directory of a process */
/* The first process, or thread of `tgid`, with a number that is not below `from`. */
u32 proc_next_task(u32 from, u32 tgid);
void proc_self_link(struct textbuf *out, const struct proc_node *node);
void proc_thread_self_link(struct textbuf *out, const struct proc_node *node);

/* system.c */
void proc_add_system_files(void);

#endif /* PROC_PROC_H */
