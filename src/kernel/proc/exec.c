/*
 * exec.c - replacing the program of a process: execve(2).
 *
 * The new address space is complete before anything of the old one is given up, so a failure
 * leaves the process as it was.
 */
#include <cmdline.h>
#include <cred.h>
#include <fpu.h>
#include <futex.h>
#include <initrd.h>
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <mm.h>
#include <process.h>
#include <random.h>
#include <signals.h>
#include <task.h>
#include <uapi/errno.h>
#include <vfs.h>
#include <vmm.h>

KLOG_SUBSYSTEM("exec");

/* A new program starts with interrupts on, and with bit 1, which is always set. They are off
 * in a system call, so without this nothing would interrupt the program any more. */
#define USER_RFLAGS         (1ull << 9 | 1ull << 1)

/* All of the stack is promised, as large as its limit, and a page of it is there once it is
 * used. */
#define STACK_MIN           (256ull << 10)

static u64 stack_size(void)
{
    return ALIGN_UP(MIN(MAX(limit_of(current_task(), RLIMIT_STACK), STACK_MIN), USER_STACK_MAX),
                    PAGE_SIZE);
}

/* ----------------------------------------------- arguments and environment -- */

/* What they may need together, with their pointers: a fourth of the stack, but not more than
 * with its usual size. */
static u64 strings_max(void)
{
    return MIN(stack_size() / 4, 2ull << 20);
}

/* The strings one after the other: first the arguments, and then the environment. */
struct exec_strings {
    char *data;
    size_t used, size;
    size_t arguments_size;
    unsigned argc, envc;
};

static void strings_free(struct exec_strings *s)
{
    kfree(s->data, s->size);
}

static int strings_grow(struct exec_strings *s)
{
    size_t size = s->size ? s->size * 2 : PAGE_SIZE;
    char *data;

    if (size > strings_max())
        return -E2BIG;
    data = kmalloc(size);
    if (!data)
        return -ENOMEM;
    memcpy(data, s->data, s->used);
    kfree(s->data, s->size);
    s->data = data;
    s->size = size;
    return 0;
}

static int strings_add(struct exec_strings *s, u64 user)
{
    for (;;) {
        size_t room = s->size - s->used;
        long length = room ? copy_string_from_user(s->data + s->used, user, room)
                           : -ENAMETOOLONG;
        int rc;

        if (length >= 0) {
            s->used += (size_t)length + 1;
            return 0;
        }
        if (length != -ENAMETOOLONG)
            return (int)length;
        rc = strings_grow(s);
        if (rc < 0)
            return rc;
    }
}

/* Add those of an array that ends with NULL. An array that is NULL itself is empty. */
static int strings_add_all(struct exec_strings *s, u64 array, unsigned *count)
{
    for (; array; array += sizeof(u64)) {
        u64 pointer;
        int rc;

        if (copy_from_user(&pointer, array, sizeof(pointer)) < 0)
            return -EFAULT;
        if (!pointer)
            break;
        ++*count;
        if (s->used + (s->argc + s->envc) * sizeof(u64) > strings_max())
            return -E2BIG;
        rc = strings_add(s, pointer);
        if (rc < 0)
            return rc;
    }
    return 0;
}

/* Add bytes of the kernel, with the 0 at the end of the last string. */
static int strings_add_bytes(struct exec_strings *s, const char *bytes, size_t size)
{
    while (s->size - s->used < size) {
        int rc = strings_grow(s);

        if (rc < 0)
            return rc;
    }
    memcpy(s->data + s->used, bytes, size);
    s->used += size;
    return 0;
}

static int strings_add_argument(struct exec_strings *s, const char *argument)
{
    s->argc++;
    return strings_add_bytes(s, argument, strlen(argument) + 1);
}

static int strings_from_user(struct exec_strings *s, const char *path, u64 argv, u64 envp)
{
    int rc = strings_add_all(s, argv, &s->argc);

    if (rc == 0 && !s->argc)            /* a program has at least its name */
        rc = strings_add_argument(s, path);
    s->arguments_size = s->used;
    return rc < 0 ? rc : strings_add_all(s, envp, &s->envc);
}

/* ---------------------------------------------------------------- stack ----- */

/* Write the addresses of `count` strings and a 0. Returns what comes after them. */
static u64 *put_pointers(u64 *to, const struct exec_strings *s, size_t *at, unsigned count,
                         u64 address)
{
    while (count--) {
        *to++ = address + *at;
        *at += strlen(s->data + *at) + 1;
    }
    *to++ = 0;
    return to;
}

/*
 * From the stack pointer up: the number of arguments, their pointers, those of the
 * environment, the auxiliary vector, 16 random bytes and the strings. crt1 and the loader of
 * shared libraries find everything from there.
 */
static int build_stack(struct address_space *mm, const struct exec_strings *s,
                       const struct elf_info *info, const struct cred *cred,
                       u64 *stack_pointer)
{
    const u64 strings = ALIGN_DOWN(USER_STACK_TOP - s->used, 16);
    const u64 random[2] = { random_u64(), random_u64() };
    const u64 random_at = strings - sizeof(random);
    const u64 auxiliary[][2] = {
        { AT_PHDR, info->phdr_vaddr }, { AT_PHNUM, info->phdr_count },
        { AT_PAGESZ, PAGE_SIZE }, { AT_BASE, 0 }, { AT_ENTRY, info->entry },
        { AT_UID, cred->uid }, { AT_EUID, cred->euid }, { AT_GID, cred->gid },
        { AT_EGID, cred->egid },
        { AT_SECURE, cred->uid != cred->euid || cred->gid != cred->egid },
        { AT_RANDOM, random_at },
        { AT_ABI_VERSION, KERNEL_ABI_VERSION }, { AT_NULL, 0 },
    };
    size_t size = (1 + s->argc + 1 + s->envc + 1) * sizeof(u64) + sizeof(auxiliary);
    u64 sp = ALIGN_DOWN(random_at - size, 16);
    u64 *words = kmalloc(size), *to = words;
    size_t at = 0;
    int rc = 0;

    if (!words)
        return -ENOMEM;
    *to++ = s->argc;
    to = put_pointers(to, s, &at, s->argc, strings);
    to = put_pointers(to, s, &at, s->envc, strings);
    memcpy(to, auxiliary, sizeof(auxiliary));
    if (copy_to_mm(mm, strings, s->data, s->used) < 0 ||
        copy_to_mm(mm, random_at, random, sizeof(random)) < 0 ||
        copy_to_mm(mm, sp, words, size) < 0)
        rc = -EFAULT;
    kfree(words, size);

    /* /proc/<pid>/cmdline and environ show these. */
    mm->arg_start = strings;
    mm->arg_end = mm->env_start = strings + s->arguments_size;
    mm->env_end = strings + s->used;
    *stack_pointer = sp;
    return rc;
}

/* ---------------------------------------------------------------- image ----- */

static int build_image(struct address_space *mm, const void *image, size_t size,
                       const struct exec_strings *s, struct elf_info *info,
                       const struct cred *cred, u64 *sp)
{
    s64 stack;
    int rc = elf_load(mm, image, size, 0, info);

    if (rc < 0)
        return rc;
    stack = mm_map(mm, USER_STACK_TOP - stack_size(), stack_size(), VM_READ | VM_WRITE,
                   VM_NOREPLACE | VM_STACK);
    if (stack < 0)
        return (int)stack;
    mm->stack_top = USER_STACK_TOP;
    return build_stack(mm, s, info, cred, sp);
}

/*
 * Give the task a new address space with this image, and where to start in it. `file` is where
 * it is from, or NULL. Returns the old address space, which the processor may still use, in
 * `old`.
 */
static int load(struct task *t, const void *image, size_t size, const char *name,
                const struct exec_strings *s, struct file *file, const struct cred *cred,
                struct address_space **old)
{
    struct address_space *mm = mm_create();
    const char *slash = strrchr(name, '/');
    struct elf_info info;
    u64 sp = 0;
    int rc;

    if (!mm)
        return -ENOMEM;
    rc = build_image(mm, image, size, s, &info, cred, &sp);
    if (rc < 0) {
        klog(KLOG_WARN, "\"%s\" cannot be loaded: error %d", name, -rc);
        mm_put(mm);
        return rc;
    }
    mm->exe = file;
    if (file)
        file_get(file);
    futex_release(t);
    *old = task_swap_mm(t, mm);
    t->user_rip = info.entry;
    t->user_rsp = sp;
    t->user_rflags = USER_RFLAGS;
    t->fs_base = 0;
    strlcpy(t->comm, slash ? slash + 1 : name, sizeof(t->comm));
    klog(KLOG_DEBUG, "\"%s\" starts at %#lx", name, (unsigned long)info.entry);
    return 0;
}

/* Words of the command line such as PS1="$ " are variables for init, and with it for all
 * programs. What the kernel itself understands never is in capitals. */
static int add_boot_variables(struct exec_strings *s)
{
    const char *text = boot_cmdline();
    char key[32], value[128];
    bool has_value;

    while (cmdline_next(&text, key, sizeof(key), value, sizeof(value), &has_value)) {
        size_t n = 0;
        int rc;

        while ((key[n] >= 'A' && key[n] <= 'Z') || (n && key[n] >= '0' && key[n] <= '9') ||
               key[n] == '_')
            n++;
        if (!n || key[n] || !has_value)
            continue;
        key[n] = '=';           /* the 0 at the end comes with the value */
        rc = strings_add_bytes(s, key, n + 1);
        if (rc == 0)
            rc = strings_add_bytes(s, value, strlen(value) + 1);
        if (rc < 0)
            return rc;
        s->envc++;
    }
    return 0;
}

int process_load_init(struct task *t, const void *image, size_t size)
{
    struct exec_strings s = { 0 };
    struct address_space *old = NULL;
    struct cred root = { 0 };
    int rc = strings_add_argument(&s, "init");

    s.arguments_size = s.used;
    if (rc == 0)
        rc = add_boot_variables(&s);
    if (rc == 0)
        rc = load(t, image, size, "init", &s, NULL, &root, &old);
    strings_free(&s);
    return rc;
}

/* --------------------------------------------------------------- execve ----- */

/* Where a program is. */
struct program {
    const void *image;
    size_t size;
    void *buffer;               /* the image, if it was read from a file */
    struct file *file;
};

static void program_put(struct program *p)
{
    if (p->buffer)
        kfree(p->buffer, p->size ? p->size : 1);
    file_put(p->file);
}

static long program_open(struct vfs_path *path, struct program *p)
{
    struct vfs_inode *inode = path->dentry->d_inode;
    long rc;

    if ((inode->mode & VFS_IFMT) != VFS_IFREG || path->mnt->mnt_flags & MS_NOEXEC)
        return -EACCES;
    rc = vfs_permission(inode, X_OK);
    if (rc < 0)
        return rc;
    rc = vfs_open_path(path, O_RDONLY, &p->file);
    if (rc == 0)
        rc = vfs_read_all(inode, &p->buffer, &p->size);
    p->image = p->buffer;
    return rc;
}

/* A file, or a program of the initrd with the same name. The kernel can run without any
 * other filesystem. */
static long program_find(const char *path, struct program *p)
{
    const char *slash = strrchr(path, '/');
    struct vfs_path file;
    long rc = vfs_lookup(NULL, path, true, &file);

    if (rc == 0) {
        rc = program_open(&file, p);
        vfs_path_put(&file);
        return rc;
    }
    p->image = initrd_find(slash ? slash + 1 : path, &p->size);
    return p->image ? 0 : rc;
}

/* --------------------------------------------------------------- scripts ---- */

#define SCRIPT_LINE_MAX     256
#define SCRIPT_DEPTH_MAX    4   /* of scripts that run with other scripts */

static bool is_script(const struct program *p)
{
    return p->size > 2 && !memcmp(p->image, "#!", 2);
}

/* Cut off the word at *at, and go to the next one. */
static char *cut_word(char **at)
{
    char *word = *at, *end = word;

    while (*end && *end != ' ' && *end != '\t')
        end++;
    while (*end == ' ' || *end == '\t')
        *end++ = '\0';
    *at = end;
    return word;
}

/*
 * A script starts with "#!", a program, and maybe one argument. Put the program in its place:
 * that gets this argument, the path of the script, and the arguments of the script without the
 * first one.
 */
static long script_replace(struct program *p, struct exec_strings *s, const char *path)
{
    struct exec_strings new = { .envc = s->envc };
    char line[SCRIPT_LINE_MAX], *at = line, *interpreter;
    size_t length = 0, name_size = strlen(s->data) + 1, last;
    const char *text = (const char *)p->image + 2;
    long rc;

    while (length < p->size - 2 && text[length] != '\n')
        if (++length == sizeof(line))
            return -ENOEXEC;
    memcpy(line, text, length);
    while (length && (line[length - 1] == ' ' || line[length - 1] == '\t' ||
                      line[length - 1] == '\r'))
        length--;
    line[length] = '\0';
    while (*at == ' ' || *at == '\t')
        at++;
    interpreter = cut_word(&at);
    if (!*interpreter)
        return -ENOEXEC;

    rc = strings_add_argument(&new, interpreter);
    if (rc == 0 && *at)
        rc = strings_add_argument(&new, at);
    if (rc == 0)
        rc = strings_add_argument(&new, path);
    last = new.used;
    if (rc == 0)
        rc = strings_add_bytes(&new, s->data + name_size, s->used - name_size);
    if (rc < 0) {
        strings_free(&new);
        return rc;
    }
    new.argc += s->argc - 1;
    new.arguments_size = last + s->arguments_size - name_size;
    strings_free(s);
    *s = new;
    program_put(p);
    *p = (struct program){ 0 };
    return program_find(interpreter, p);
}

/* Who the program acts for: whoever starts it, or with the set-user-ID or set-group-ID bit,
 * its owner or group. What counts for a script is the program that runs it. */
static struct cred program_cred(const struct program *p)
{
    const struct vfs_path *path = p->file ? &p->file->path : NULL;
    struct cred cred;

    cred_read(current_task(), &cred);
    if (path && vfs_has_privileges(path->dentry->d_inode) &&
        !(path->mnt->mnt_flags & MS_NOSUID) && !current_task()->no_new_privs) {
        if (path->dentry->d_inode->mode & VFS_SET_UID)
            cred.euid = path->dentry->d_inode->uid;
        if (path->dentry->d_inode->mode & VFS_SET_GID)
            cred.egid = path->dentry->d_inode->gid;
    }
    cred.suid = cred.fsuid = cred.euid;
    cred.sgid = cred.fsgid = cred.egid;
    return cred;
}

long process_exec(const char *path, u64 argv, u64 envp)
{
    struct task *t = current_task();
    struct address_space *old = NULL;
    struct exec_strings s = { 0 };
    struct program p = { 0 };
    struct cred cred;
    long rc = strings_from_user(&s, path, argv, envp);

    if (rc == 0)
        rc = program_find(path, &p);
    for (int depth = 0; rc == 0 && is_script(&p); depth++)
        rc = depth < SCRIPT_DEPTH_MAX ? script_replace(&p, &s, path) : -ELOOP;
    cred = program_cred(&p);
    if (rc == 0)
        rc = load(t, p.image, p.size, path, &s, p.file, &cred, &old);
    program_put(&p);
    strings_free(&s);
    if (rc < 0)
        return rc;

    /* The old tables can only go when the processor does not use them any more. */
    write_cr3(t->mm->pgd);
    mm_put(old);
    process_vfork_done(t);
    signal_end_other_threads(t);
    cred_write(&cred);
    fd_close_on_exec(t);
    signal_exec_reset(t);
    fpu_reset();
    process_timers_exec(&t->process->timers);
    return 0;
}

__noreturn void process_enter_image(void)
{
    struct task *t = current_task();

    ret_to_user(t->user_rip, t->user_rsp, t->user_rflags, 0, 0);
    __builtin_unreachable();
}
