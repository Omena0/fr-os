/*
 * tree.c - the directories and names of procfs, and reading its files. See proc.h.
 */
#include <cred.h>
#include <kprintf.h>
#include <kstring.h>
#include <module.h>
#include <panic.h>
#include <process.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>
#include <vmm.h>
#include "proc.h"

#define PROC_MAGIC 0x9FA0u      /* as on Linux */

struct proc_file {
    char name[32];
    struct proc_entry entry;
    struct list_head list;
};

static struct list_head files = LIST_HEAD_INIT(files);

static const struct inode_ops file_ops, link_ops, root_ops;
static const struct file_ops text_ops;

static const struct proc_entry root_entry = { "", VFS_IFDIR | 0555, .dir = &root_ops };

static void mounts_link(struct textbuf *out, const struct proc_node *node)
{
    (void)node;
    text_printf(out, "self/mounts");
}

static const struct proc_entry root_links[] = {
    { "self", VFS_IFLNK | 0777, .link = proc_self_link },
    { "thread-self", VFS_IFLNK | 0777, .link = proc_thread_self_link },
    { "mounts", VFS_IFLNK | 0777, .link = mounts_link },
};

/* Under vfs_lock(). */
static struct proc_file *find_file(const char *name)
{
    struct proc_file *f;

    list_for_each_entry(f, &files, list)
        if (!strcmp(f->name, name))
            return f;
    return NULL;
}

int procfs_add(const char *name, void (*show)(struct textbuf *out))
{
    struct proc_file *new = kmalloc_zeroed(sizeof(*new)), *f;
    int rc = 0;

    if (!new)
        return -ENOMEM;
    strlcpy(new->name, name, sizeof(new->name));
    new->entry = (struct proc_entry){ .name = new->name, .mode = VFS_IFREG | 0444 };
    vfs_lock();
    f = find_file(name);
    if (f && f->entry.show) {
        rc = -EEXIST;
    } else {
        if (!f) {
            list_add_tail(&new->list, &files);
            f = new;
            new = NULL;
        }
        f->entry.show = show;
    }
    vfs_unlock();
    kfree(new, sizeof(*new));
    return rc;
}
EXPORT_SYMBOL(procfs_add);

/* The entry stays, because a file that is open still refers to it. */
void procfs_remove(const char *name)
{
    struct proc_file *f;

    vfs_lock();
    f = find_file(name);
    if (f)
        f->entry.show = NULL;
    vfs_unlock();
}
EXPORT_SYMBOL(procfs_remove);

/* ---------------------------------------------------------------- inodes ----- */

const struct proc_node *proc_node(const struct vfs_inode *in)
{
    return in->i_private;
}

/* Entries stay where they are, so their address is a name for them. */
static u64 node_key(const struct proc_node *node)
{
    return ((u64)(uintptr_t)node->entry << 16) ^ ((u64)node->pid << 32) ^
           ((u64)node->thread << 15) ^ (u64)node->fd;
}

static bool same_node(const struct proc_node *a, const struct proc_node *b)
{
    return a->entry == b->entry && a->pid == b->pid && a->thread == b->thread &&
           a->fd == b->fd;
}

static u32 node_number(const struct proc_node *node)
{
    u64 key = node_key(node) * 0x9E3779B97F4A7C15ULL;

    return (u32)(key >> 32) | 1u;
}

/* What is about a process belongs to whoever it acts for. */
static void set_owner(struct vfs_inode *in, const struct proc_node *node)
{
    struct task *t = node->pid ? task_find_by_pid(node->pid) : NULL;
    struct cred cred;

    if (!t)
        return;
    cred_read(t, &cred);
    in->uid = cred.euid;
    in->gid = cred.egid;
    task_put(t);
}

int proc_iget(struct vfs_super *sb, const struct proc_node *node, struct vfs_inode **out)
{
    struct vfs_inode *in = vfs_inode_find(sb, node_key(node));
    const struct proc_entry *entry = node->entry;
    struct proc_node *copy;

    if (in && same_node(proc_node(in), node)) {
        set_owner(in, node);
        *out = in;
        return 0;
    }
    vfs_inode_put(in);
    copy = kmalloc(sizeof(*copy));
    in = copy ? vfs_inode_create(sb) : NULL;
    if (!in) {
        kfree(copy, sizeof(*copy));
        return -ENOMEM;
    }
    *copy = *node;
    in->i_private = copy;
    in->ino = node_number(node);
    in->mode = entry->mode;
    set_owner(in, node);
    in->nlink = entry->dir ? 2 : 1;
    in->i_ops = entry->dir ? entry->dir : entry->link ? &link_ops : &file_ops;
    in->i_fops = entry->dir ? &vfs_file_ops : &text_ops;
    vfs_inode_hash(in, node_key(node));
    *out = in;
    return 0;
}

static void proc_iput(struct vfs_inode *in)
{
    kfree(in->i_private, sizeof(struct proc_node));
}

/* ----------------------------------------------------------------- names ----- */

int proc_number(const char *name)
{
    u32 n = 0;

    if (!*name || (name[0] == '0' && name[1]))
        return -1;
    for (; *name; name++) {
        if (*name < '0' || *name > '9' || n > 200000000u)
            return -1;
        n = n * 10 + (u32)(*name - '0');
    }
    return (int)n;
}

int proc_lookup_in(struct vfs_inode *dir, const struct proc_entry *entries, size_t count,
                   const char *name, struct vfs_inode **out)
{
    struct proc_node node = *proc_node(dir);

    for (size_t i = 0; i < count; i++) {
        if (!strcmp(entries[i].name, name)) {
            node.entry = &entries[i];
            return proc_iget(dir->i_sb, &node, out);
        }
    }
    return -ENOENT;
}

int proc_emit(struct vfs_inode *dir, const struct proc_node *node, const char *name,
              u64 next, u64 *pos, struct kdirent *out, size_t cap)
{
    size_t len = strlen(name);

    (void)dir;
    if (sizeof(*out) + len + 1 > cap)
        return -EINVAL;
    *out = (struct kdirent){
        .d_ino = node_number(node),
        .d_off = (s64)next,
        .d_reclen = (u16)(sizeof(*out) + len),
        .d_type = (u8)((node->entry->mode & VFS_IFMT) >> 12),
        .d_namlen = (u8)len,
    };
    memcpy(out->d_name, name, len + 1);
    *pos = next;
    return 1;
}

static int root_lookup(struct vfs_inode *dir, const char *name, struct vfs_inode **out)
{
    struct proc_node node = { .entry = &proc_task_entry };
    struct proc_file *f;
    struct task *t;
    int pid = proc_number(name);

    if (pid < 0) {
        f = find_file(name);
        if (f && f->entry.show)
            return proc_lookup_in(dir, &f->entry, 1, name, out);
        return proc_lookup_in(dir, root_links, ARRAY_SIZE(root_links), name, out);
    }
    /* A thread has a directory too, but is not listed. */
    t = task_find_by_pid((u32)pid);
    if (!t)
        return -ENOENT;
    task_put(t);
    node.pid = (u32)pid;
    return proc_iget(dir->i_sb, &node, out);
}

/* The position is that of a file, and for a process its number, behind all of those. */
#define FIRST_PROCESS 4096u

static int root_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out, size_t cap)
{
    struct proc_node node = { 0 };
    struct proc_file *f;
    char name[12];
    u64 at = 0;

    for (size_t i = 0; i < ARRAY_SIZE(root_links); i++) {
        node.entry = &root_links[i];
        if (at++ == *pos)
            return proc_emit(dir, &node, root_links[i].name, at, pos, out, cap);
    }
    list_for_each_entry(f, &files, list) {
        node.entry = &f->entry;
        if (at++ < *pos || !f->entry.show)
            continue;
        return proc_emit(dir, &node, f->name, at, pos, out, cap);
    }
    node.entry = &proc_task_entry;
    node.pid = proc_next_task(*pos > FIRST_PROCESS ? (u32)(*pos - FIRST_PROCESS) : 1, 0);
    if (!node.pid)
        return 0;
    ksnprintf(name, sizeof(name), "%u", node.pid);
    return proc_emit(dir, &node, name, FIRST_PROCESS + (u64)node.pid + 1, pos, out, cap);
}

static const struct inode_ops root_ops = {
    .lookup = root_lookup, .readdir = root_readdir, .iput = proc_iput,
};

/* ----------------------------------------------------------------- links ----- */

static bool may_follow(const struct proc_node *node)
{
    struct task *t = node->entry->follow ? task_find_by_pid(node->pid) : NULL;
    bool may = !t || cred_may_inspect(t);

    task_put(t);
    return may;
}

static ssize_t link_read(struct vfs_inode *in, char *buf, size_t cap)
{
    const struct proc_node *node = proc_node(in);
    struct textbuf text = { 0 };
    size_t len;

    if (!may_follow(node))
        return -EACCES;
    node->entry->link(&text, node);
    len = MIN(text.len, cap);
    if (len)
        memcpy(buf, text.data, len);
    text_free(&text);
    return len ? (ssize_t)len : -ENOENT;
}

static int link_follow(struct vfs_inode *in, struct vfs_path *out)
{
    const struct proc_node *node = proc_node(in);

    if (!node->entry->follow)
        return -EOPNOTSUPP;
    return may_follow(node) ? node->entry->follow(node, out) : -EACCES;
}

static const struct inode_ops link_ops = {
    .readlink = link_read, .follow = link_follow, .iput = proc_iput,
};

/* ----------------------------------------------------------------- files ----- */

/* The contents are made when somebody reads the start, and stay the same for the rest of
 * that reading. */
static int make_text(const struct proc_node *node, struct textbuf *text)
{
    const struct proc_entry *entry = node->entry;
    struct task *t;

    if (entry->show) {
        entry->show(text);
        return text->failed ? -ENOMEM : 0;
    }
    if (!entry->show_task)
        return -ENXIO;                  /* procfs_remove() */
    t = task_find_by_pid(node->pid);
    if (!t)
        return -ESRCH;
    entry->show_task(text, t, node->thread);
    task_put(t);
    return text->failed ? -ENOMEM : 0;
}

static ssize_t text_read(struct file *f, void *buf, size_t count)
{
    struct textbuf *text = f->private;
    size_t len;
    int rc = 0;

    if (!text) {
        text = f->private = kmalloc_zeroed(sizeof(*text));
        if (!text)
            return -ENOMEM;
    }
    vfs_lock();
    if (f->f_pos == 0 || !text->data) {
        text_free(text);
        rc = make_text(proc_node(vfs_file_inode(f)), text);
    }
    vfs_unlock();
    if (rc < 0) {
        text_free(text);
        return rc;
    }
    if (f->f_pos >= text->len)
        return 0;
    len = MIN(count, text->len - (size_t)f->f_pos);
    memcpy(buf, text->data + f->f_pos, len);
    f->f_pos += len;
    return (ssize_t)len;
}

static ssize_t text_write(struct file *f, const void *buf, size_t count)
{
    const struct proc_node *node = proc_node(vfs_file_inode(f));
    struct task *t;
    int rc;

    if (!node->entry->store_task)
        return -EINVAL;
    vfs_lock();
    t = task_find_by_pid(node->pid);
    rc = t ? node->entry->store_task(buf, count, t) : -ESRCH;
    task_put(t);
    vfs_unlock();
    return rc < 0 ? rc : (ssize_t)count;
}

static int text_stat(struct file *f, struct kstat *st)
{
    return vfs_file_ops.stat(f, st);
}

/* As on Linux, the size is 0: it is not known before somebody reads. */
static u64 text_size(struct file *f)
{
    (void)f;
    return 0;
}

static int text_release(struct file *f)
{
    struct textbuf *text = f->private;

    if (text) {
        text_free(text);
        kfree(text, sizeof(*text));
    }
    return vfs_file_ops.release(f);
}

static const struct file_ops text_ops = {
    .read = text_read, .write = text_write, .stat = text_stat, .size = text_size,
    .release = text_release,
};

static int file_prepare(struct vfs_inode *in, u32 flags)
{
    return (flags & O_ACCMODE) == O_RDONLY || proc_node(in)->entry->store_task ? 0 : -EACCES;
}

/* There is nothing to remove, but `echo x > file` asks for it. */
static int file_truncate(struct vfs_inode *in, u64 size)
{
    (void)size;
    return proc_node(in)->entry->store_task ? 0 : -EACCES;
}

static const struct inode_ops file_ops = {
    .prepare = file_prepare, .truncate = file_truncate, .iput = proc_iput,
};

/* ----------------------------------------------------------------- mount ----- */

static struct vfs_super proc_super;

static int proc_mount(const struct vfs_source *source, struct vfs_super **out)
{
    (void)source;
    *out = &proc_super;
    return 0;
}

static struct fs_type proc_type = { .name = "proc", .mount = proc_mount };

static int proc_init(void)
{
    const struct proc_node root = { .entry = &root_entry };

    proc_super.s_magic = PROC_MAGIC;
    proc_super.s_blocksize = PAGE_SIZE;
    proc_super.s_name = "proc";
    proc_super.s_flags = VFS_SHARED | VFS_NO_DOTS;
    vfs_super_init(&proc_super);
    vfs_lock();
    if (proc_iget(&proc_super, &root, &proc_super.s_root_inode) < 0)
        panic("procfs: no memory for the root");
    vfs_unlock();
    proc_super.s_mounts = 1;            /* it stays when nobody has it mounted */
    proc_add_system_files();
    return vfs_register_type(&proc_type);
}

fs_initcall(proc_init);
