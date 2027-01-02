/*
 * task.c - the directory of a process in procfs. See proc.h.
 *
 * The task can end at any time, and then its memory and its descriptors are gone. What
 * belongs to it is taken with a reference, or looked at under task_all_lock.
 */
#include <devfs.h>
#include <kprintf.h>
#include <kstring.h>
#include <ktime.h>
#include <pmm.h>
#include <process.h>
#include <sched.h>
#include <signals.h>
#include <symbols.h>
#include <tty.h>
#include <uapi/device.h>
#include <uapi/errno.h>
#include <uapi/syscall.h>
#include <vmm.h>
#include "proc.h"

/* ------------------------------------------------------------ gathering ----- */

/* What is known about a process or a thread, at one point in time. */
struct task_info {
    struct task *task;
    bool thread;                /* only about this one */
    u32 threads;
    struct usage used;
    u64 pending, shared_pending, blocked, ignored, caught;
};

static int add_thread(struct task *t, void *arg)
{
    struct task_info *info = arg;

    if (t->process != info->task->process || t->detached)
        return 0;
    info->threads++;
    return 0;
}

static struct task_info task_info(struct task *t, bool thread)
{
    struct task_info info = {
        .task = t,
        .thread = thread,
        .pending = sigqueue_pending(&t->sig_queue),
        .shared_pending = sigqueue_pending(&t->process->queue),
        .blocked = t->sig_mask,
    };

    for (int sig = 1; sig < NSIG; sig++) {
        u64 handler = t->sighand->actions[sig].sa_handler;

        if (handler == SIGACT_IGN)
            info.ignored |= SIG_BIT(sig);
        else if (handler)
            info.caught |= SIG_BIT(sig);
    }
    task_for_each(add_thread, &info);
    /* A thread that has ended is not counted, but its process is there until it is
     * waited for. */
    info.threads = MAX(info.threads, 1u);
    info.used = thread ? usage_of_thread(t) : usage_of_process(t->process);
    return info;
}

struct search {
    u32 from, tgid, found;
};

static int consider(struct task *t, void *arg)
{
    struct search *s = arg;

    if (s->tgid ? t->tgid != s->tgid || t->detached : t->pid != t->tgid)
        return 0;
    if (t->pid >= s->from && (!s->found || t->pid < s->found))
        s->found = t->pid;
    return 0;
}

u32 proc_next_task(u32 from, u32 tgid)
{
    struct search s = { from, tgid, 0 };

    task_for_each(consider, &s);
    return s.found;
}

static char state_letter(const struct task *t)
{
    switch (t->state) {
    case TASK_BLOCKED: return 'S';
    case TASK_STOPPED: return 'T';
    case TASK_ZOMBIE:  return 'Z';
    case TASK_DEAD:    return 'X';
    default:           return 'R';
    }
}

static const char *state_name(char letter)
{
    switch (letter) {
    case 'S': return "sleeping";
    case 'T': return "stopped";
    case 'Z': return "zombie";
    case 'X': return "dead";
    default:  return "running";
    }
}

/* ---------------------------------------------------------------- files ------ */

static void show_comm(struct textbuf *out, struct task *t, bool thread)
{
    (void)thread;
    text_printf(out, "%s\n", t->comm);
}

/* The name of a thread, for the others of its process. */
static int store_comm(const char *text, size_t length, struct task *t)
{
    if (t->process != current_task()->process)
        return -EINVAL;
    if (length && text[length - 1] == '\n')
        length--;
    length = MIN(length, sizeof(t->comm) - 1);
    memcpy(t->comm, text, length);
    t->comm[length] = '\0';
    return 0;
}

/* One line, in the order of proc(5). What the kernel does not count is 0. */
static unsigned long long ticks_of(u64 ns)
{
    return ns / (NSEC_PER_SEC / SCHED_HZ);
}

static unsigned long long cpu_ticks(u64 cycles)
{
    return ticks_of(ktime_cycles_to_ns(cycles));
}

static void show_stat(struct textbuf *out, struct task *t, bool thread)
{
    struct task_info info = task_info(t, thread);
    struct address_space *mm = task_get_mm(t);
    struct tty *tty = tty_of_session(t->sid);
    struct mm_usage usage = { 0 };
    static const struct address_space none;
    const struct address_space *m = mm ? mm : &none;
    struct usage children = { 0 };
    bool rt = t->policy == SCHED_FIFO || t->policy == SCHED_RR;

    if (mm)
        mm_get_usage(mm, &usage);
    if (!thread)
        children = usage_of_children(t->process);
    text_printf(out, "%u (%s) %c %u %u %u %u %d ", t->pid, t->comm, state_letter(t),
                t->ppid, t->pgid, t->sid, tty ? tty->rdev : 0,
                tty ? (int)tty->foreground : -1);
    /* flags, page faults, CPU time, and that of the children */
    text_printf(out, "0 %llu %llu 0 0 %llu %llu %llu %llu ", (unsigned long long)info.used.faults,
                (unsigned long long)children.faults, cpu_ticks(info.used.user),
                cpu_ticks(info.used.system), cpu_ticks(children.user),
                cpu_ticks(children.system));
    text_printf(out, "%d %d %u 0 %llu ", rt ? -1 - (int)t->rt_priority : 20 + t->nice,
                t->nice, info.threads,
                ticks_of(t->start_ns));
    text_printf(out, "%llu %llu %llu ", (unsigned long long)(usage.mapped * PAGE_SIZE),
                (unsigned long long)usage.resident,
                (unsigned long long)limit_of(t, RLIMIT_RSS));
    text_printf(out, "%llu %llu %llu 0 0 ", (unsigned long long)m->start_code,
                (unsigned long long)m->end_code, (unsigned long long)m->stack_top);
    text_printf(out, "%llu %llu %llu %llu 0 0 0 ", (unsigned long long)info.pending,
                (unsigned long long)info.blocked, (unsigned long long)info.ignored,
                (unsigned long long)info.caught);
    text_printf(out, "%d %u %u %u 0 0 0 ", SIGCHLD, t->rq_cpu, t->rt_priority, t->policy);
    text_printf(out, "%llu %llu %llu %llu %llu %llu %llu %d\n",
                (unsigned long long)m->start_data, (unsigned long long)m->end_data,
                (unsigned long long)m->start_brk, (unsigned long long)m->arg_start,
                (unsigned long long)m->arg_end, (unsigned long long)m->env_start,
                (unsigned long long)m->env_end, t->exit_code);
    if (tty)
        tty_put(tty);
    mm_put(mm);
}

static void show_statm(struct textbuf *out, struct task *t, bool thread)
{
    struct address_space *mm = task_get_mm(t);
    struct mm_usage u = { 0 };

    (void)thread;
    if (mm)
        mm_get_usage(mm, &u);
    text_printf(out, "%llu %llu %llu %llu 0 %llu 0\n", (unsigned long long)u.mapped,
                (unsigned long long)u.resident, (unsigned long long)u.shared,
                (unsigned long long)u.code, (unsigned long long)(u.mapped - u.code));
    mm_put(mm);
}

/* In the order of their numbers. */
static const struct { const char *name, *unit; } limit_names[RLIMIT_NLIMITS] = {
    { "Max cpu time", "seconds" }, { "Max file size", "bytes" }, { "Max data size", "bytes" },
    { "Max stack size", "bytes" }, { "Max core file size", "bytes" },
    { "Max resident set", "bytes" }, { "Max processes", "processes" },
    { "Max open files", "files" }, { "Max locked memory", "bytes" },
    { "Max address space", "bytes" }, { "Max file locks", "locks" },
    { "Max pending signals", "signals" }, { "Max msgqueue size", "bytes" },
    { "Max nice priority", "" }, { "Max realtime priority", "" },
    { "Max realtime timeout", "us" },
};

static void limit_number(struct textbuf *out, u64 n)
{
    if (n == RLIM_INFINITY)
        text_printf(out, "%-20s ", "unlimited");
    else
        text_printf(out, "%-20llu ", (unsigned long long)n);
}

static void show_limits(struct textbuf *out, struct task *t, bool thread)
{
    (void)thread;
    text_printf(out, "%-25s %-20s %-20s %-10s\n", "Limit", "Soft Limit", "Hard Limit", "Units");
    for (int i = 0; i < RLIMIT_NLIMITS; i++) {
        struct rlimit limit = { 0 };

        limits_change(t, i, NULL, &limit);
        text_printf(out, "%-25s ", limit_names[i].name);
        limit_number(out, limit.rlim_cur);
        limit_number(out, limit.rlim_max);
        text_printf(out, "%-10s\n", limit_names[i].unit);
    }
}

static void status_size(struct textbuf *out, const char *name, u64 pages)
{
    text_printf(out, "%s\t%8llu kB\n", name, (unsigned long long)(pages * (PAGE_SIZE / 1024)));
}

static void show_status(struct textbuf *out, struct task *t, bool thread)
{
    struct task_info info = task_info(t, thread);
    struct address_space *mm = task_get_mm(t);
    char state = state_letter(t);
    struct cred cred;

    cred_read(t, &cred);
    text_printf(out, "Name:\t%s\nState:\t%c (%s)\n", t->comm, state, state_name(state));
    text_printf(out, "Tgid:\t%u\nPid:\t%u\nPPid:\t%u\nTracerPid:\t0\n", t->tgid, t->pid,
                t->ppid);
    /* The last one is for access to files. There is no way to make it another one. */
    text_printf(out, "Uid:\t%u\t%u\t%u\t%u\n", cred.uid, cred.euid, cred.suid, cred.euid);
    text_printf(out, "Gid:\t%u\t%u\t%u\t%u\n", cred.gid, cred.egid, cred.sgid, cred.egid);
    text_printf(out, "FDSize:\t%u\nGroups:\t", TASK_MAX_FDS);
    for (u32 i = 0; i < cred.group_count; i++)
        text_printf(out, "%u ", cred.groups[i]);
    text_printf(out, "\n");
    if (mm) {
        struct mm_usage usage;

        mm_get_usage(mm, &usage);
        status_size(out, "VmSize:", usage.mapped);
        status_size(out, "VmLck:", usage.locked);
        status_size(out, "VmHWM:", usage.resident_peak);
        status_size(out, "VmRSS:", usage.resident);
        status_size(out, "RssShmem:", usage.shared);
        status_size(out, "VmData:", usage.data);
        status_size(out, "VmExe:", usage.code);
    }
    text_printf(out, "Threads:\t%u\n", info.threads);
    text_printf(out, "SigPnd:\t%016llx\nShdPnd:\t%016llx\n",
                (unsigned long long)info.pending, (unsigned long long)info.shared_pending);
    text_printf(out, "SigBlk:\t%016llx\nSigIgn:\t%016llx\nSigCgt:\t%016llx\n",
                (unsigned long long)info.blocked, (unsigned long long)info.ignored,
                (unsigned long long)info.caught);
    text_printf(out, "NoNewPrivs:\t%u\n", t->no_new_privs);
    mm_put(mm);
}

/* A part of the memory of the process, as it is. The program can have changed it. */
/* In which functions of the kernel it waits. */
static void show_stack(struct textbuf *out, struct task *t, bool thread)
{
    u64 calls[STACK_DEPTH_MAX];
    size_t n = t == current_task()
                   ? stack_walk((u64)(uintptr_t)__builtin_frame_address(0), calls,
                                ARRAY_SIZE(calls))
                   : stack_walk_task(t, calls, ARRAY_SIZE(calls));

    (void)thread;
    for (size_t i = 0; i < n; i++) {
        struct symbol s;

        if (symbol_find(calls[i] - 1, &s))
            text_printf(out, "[<0>] %s+0x%llx/0x%llx%s%s%s\n", s.name,
                        (unsigned long long)(calls[i] - s.start), (unsigned long long)s.size,
                        s.module ? " [" : "", s.module ? s.module : "", s.module ? "]" : "");
    }
}

static void show_memory(struct textbuf *out, struct address_space *mm, u64 start, u64 end)
{
    char *to = end > start ? text_reserve(out, end - start) : NULL;

    if (to && copy_from_mm(mm, to, start, end - start) >= 0)
        out->len += end - start;
}

static void show_cmdline(struct textbuf *out, struct task *t, bool thread)
{
    struct address_space *mm = task_get_mm(t);

    (void)thread;
    if (mm)
        show_memory(out, mm, mm->arg_start, mm->arg_end);
    mm_put(mm);
}

static void show_environ(struct textbuf *out, struct task *t, bool thread)
{
    struct address_space *mm = task_get_mm(t);

    (void)thread;
    if (mm)
        show_memory(out, mm, mm->env_start, mm->env_end);
    mm_put(mm);
}

static void add_path(struct textbuf *out, const struct vfs_path *path)
{
    char *text = text_reserve(out, VFS_PATH_MAX);
    int len = text ? vfs_d_path(path, text, VFS_PATH_MAX) : 0;

    if (len > 0)
        out->len += (size_t)len;
    if (!path->dentry->d_inode->nlink)
        text_printf(out, " (deleted)");
}

static void show_maps(struct textbuf *out, struct task *t, bool thread)
{
    struct address_space *mm = task_get_mm(t);
    struct vma *v;
    u64 flags;

    (void)thread;
    if (!mm)
        return;
    flags = spinlock_irqsave(&mm->lock);
    list_for_each_entry(v, &mm->vma_list, list) {
        const struct vfs_inode *in = vfs_file_inode(v->file);
        u32 dev = in ? in->i_sb->s_dev_id : 0;

        text_printf(out, "%08llx-%08llx %c%c%c%c %08llx %02x:%02x %u",
                    (unsigned long long)v->start, (unsigned long long)v->end,
                    v->prot & VM_READ ? 'r' : '-', v->prot & VM_WRITE ? 'w' : '-',
                    v->prot & VM_EXEC ? 'x' : '-', v->flags & VM_SHARED ? 's' : 'p',
                    (unsigned long long)v->offset, DEV_MAJOR(dev), DEV_MINOR(dev),
                    in ? in->ino : 0);
        if (in || v->end == mm->stack_top || v->start == mm->start_brk)
            text_printf(out, "\t\t");
        if (in)
            add_path(out, &v->file->path);
        else if (v->end == mm->stack_top)
            text_printf(out, "[stack]");
        else if (v->start == mm->start_brk)
            text_printf(out, "[heap]");
        text_printf(out, "\n");
    }
    spinlock_unlock_irqrestore(&mm->lock, flags);
    mm_put(mm);
}

static void show_mounts(struct textbuf *out, struct task *t, bool thread)
{
    (void)t, (void)thread;      /* all see the same */
    vfs_show_mounts(out);
}

/* ---------------------------------------------------------------- links ------ */

void proc_self_link(struct textbuf *out, const struct proc_node *node)
{
    (void)node;
    text_printf(out, "%u", current_task()->tgid);
}

void proc_thread_self_link(struct textbuf *out, const struct proc_node *node)
{
    (void)node;
    text_printf(out, "%u/task/%u", current_task()->tgid, current_task()->pid);
}

static int cwd_follow(const struct proc_node *node, struct vfs_path *out)
{
    struct task *t = task_find_by_pid(node->pid);

    if (!t)
        return -ENOENT;
    *out = vfs_path_get(&t->cwd);
    task_put(t);
    return out->dentry ? 0 : vfs_lookup(NULL, "/", true, out);
}

static int root_follow(const struct proc_node *node, struct vfs_path *out)
{
    (void)node;
    return vfs_lookup(NULL, "/", true, out);
}

static int exe_follow(const struct proc_node *node, struct vfs_path *out)
{
    struct task *t = task_find_by_pid(node->pid);
    struct address_space *mm = t ? task_get_mm(t) : NULL;
    int rc = -ENOENT;

    if (mm && mm->exe) {
        *out = vfs_path_get(&mm->exe->path);
        rc = 0;
    }
    mm_put(mm);
    task_put(t);
    return rc;
}

static struct file *node_file(const struct proc_node *node)
{
    struct task *t = task_find_by_pid(node->pid);
    struct file *f = t ? fd_get_of(t, node->fd) : NULL;

    task_put(t);
    return f;
}

/* Only a file with a path can be opened like this. For a device, the text is enough. */
static int fd_follow(const struct proc_node *node, struct vfs_path *out)
{
    struct file *f = node_file(node);
    int rc = -EOPNOTSUPP;

    if (!f)
        return -ENOENT;
    if (vfs_file_is_fs(f)) {
        *out = vfs_path_get(&f->path);
        rc = 0;
    }
    file_put(f);
    return rc;
}

static void fd_link(struct textbuf *out, const struct proc_node *node)
{
    struct file *f = node_file(node);
    struct kstat st = { 0 };
    char name[64];

    if (!f)
        return;
    if (f->ops->stat)
        f->ops->stat(f, &st);
    if ((st.mode & VFS_IFMT) == VFS_IFIFO && !st.nlink) {
        text_printf(out, "pipe:[%llu]", (unsigned long long)st.ino);
    } else if (vfs_file_is_fs(f)) {
        add_path(out, &f->path);
    } else {
        if (st.rdev && devfs_path_of(st.rdev, st.mode, name, sizeof(name)))
            text_printf(out, "/dev/%s", name);
        else
            text_printf(out, "anon_inode:[%s]", f->ops->name ? f->ops->name : "unknown");
    }
    file_put(f);
}

static void path_link(struct textbuf *out, const struct proc_node *node)
{
    struct vfs_path path;

    if (node->entry->follow(node, &path) < 0)
        return;
    add_path(out, &path);
    vfs_path_put(&path);
}

/* ---------------------------------------------------------- directories ------ */

static void proc_iput(struct vfs_inode *in)
{
    kfree(in->i_private, sizeof(struct proc_node));
}

static const struct proc_entry fd_entry = {
    "", VFS_IFLNK | 0700, .link = fd_link, .follow = fd_follow,
};

static int fd_lookup(struct vfs_inode *dir, const char *name, struct vfs_inode **out)
{
    struct proc_node node = *proc_node(dir);
    struct file *f;

    node.entry = &fd_entry;
    node.fd = proc_number(name);
    f = node.fd < 0 ? NULL : node_file(&node);
    if (!f)
        return -ENOENT;
    file_put(f);
    return proc_iget(dir->i_sb, &node, out);
}

static int fd_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out, size_t cap)
{
    struct proc_node node = *proc_node(dir);
    char name[12];

    node.entry = &fd_entry;
    for (u64 fd = *pos; fd < TASK_MAX_FDS; fd++) {
        struct file *f;

        node.fd = (int)fd;
        f = node_file(&node);
        if (!f)
            continue;
        file_put(f);
        ksnprintf(name, sizeof(name), "%d", node.fd);
        return proc_emit(dir, &node, name, fd + 1, pos, out, cap);
    }
    return 0;
}

static const struct inode_ops fd_dir_ops = {
    .lookup = fd_lookup, .readdir = fd_readdir, .iput = proc_iput,
};

static const struct inode_ops task_dir_ops, threads_dir_ops;

const struct proc_entry proc_task_entry = { "", VFS_IFDIR | 0555, .dir = &task_dir_ops };

/* `task` comes last: the directory of a thread has all but that. */
static const struct proc_entry task_entries[] = {
    { "cmdline", VFS_IFREG | 0444, .show_task = show_cmdline },
    { "comm", VFS_IFREG | 0644, .show_task = show_comm, .store_task = store_comm },
    { "cwd", VFS_IFLNK | 0777, .link = path_link, .follow = cwd_follow },
    { "environ", VFS_IFREG | 0400, .show_task = show_environ },
    { "exe", VFS_IFLNK | 0777, .link = path_link, .follow = exe_follow },
    { "fd", VFS_IFDIR | 0500, .dir = &fd_dir_ops },
    { "limits", VFS_IFREG | 0444, .show_task = show_limits },
    { "maps", VFS_IFREG | 0400, .show_task = show_maps },
    { "mounts", VFS_IFREG | 0444, .show_task = show_mounts },
    { "root", VFS_IFLNK | 0777, .link = path_link, .follow = root_follow },
    { "stack", VFS_IFREG | 0400, .show_task = show_stack },
    { "stat", VFS_IFREG | 0444, .show_task = show_stat },
    { "statm", VFS_IFREG | 0444, .show_task = show_statm },
    { "status", VFS_IFREG | 0444, .show_task = show_status },
    { "task", VFS_IFDIR | 0555, .dir = &threads_dir_ops },
};

static size_t entries_of(const struct proc_node *node)
{
    return ARRAY_SIZE(task_entries) - (node->thread ? 1 : 0);
}

static int task_lookup(struct vfs_inode *dir, const char *name, struct vfs_inode **out)
{
    struct task *t = task_find_by_pid(proc_node(dir)->pid);

    if (!t)
        return -ENOENT;
    task_put(t);
    return proc_lookup_in(dir, task_entries, entries_of(proc_node(dir)), name, out);
}

static int task_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out, size_t cap)
{
    struct proc_node node = *proc_node(dir);

    if (*pos >= entries_of(&node))
        return 0;
    node.entry = &task_entries[*pos];
    return proc_emit(dir, &node, node.entry->name, *pos + 1, pos, out, cap);
}

static const struct inode_ops task_dir_ops = {
    .lookup = task_lookup, .readdir = task_readdir, .iput = proc_iput,
};

static int threads_lookup(struct vfs_inode *dir, const char *name, struct vfs_inode **out)
{
    struct proc_node node = { .entry = &proc_task_entry, .thread = true };
    int tid = proc_number(name);
    u32 tgid = proc_node(dir)->pid;

    if (tid < 0 || proc_next_task((u32)tid, tgid) != (u32)tid)
        return -ENOENT;
    node.pid = (u32)tid;
    return proc_iget(dir->i_sb, &node, out);
}

static int threads_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out, size_t cap)
{
    struct proc_node node = { .entry = &proc_task_entry, .thread = true };
    char name[12];

    node.pid = proc_next_task((u32)*pos, proc_node(dir)->pid);
    if (!node.pid)
        return 0;
    ksnprintf(name, sizeof(name), "%u", node.pid);
    return proc_emit(dir, &node, name, (u64)node.pid + 1, pos, out, cap);
}

static const struct inode_ops threads_dir_ops = {
    .lookup = threads_lookup, .readdir = threads_readdir, .iput = proc_iput,
};
