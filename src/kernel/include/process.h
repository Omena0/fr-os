/*
 * process.h — processes, file descriptors, and the user memory interface.
 *
 * A process is a group of tasks that share an address space and a file
 * descriptor table. Both are refcounted and hung off struct task, so a
 * CLONE_VM thread is just a second task pointing at the same mm with an extra
 * reference — there is no separate "process" object whose fields can disagree
 * with the tasks' idea of the world.
 */
#ifndef PROCESS_H
#define PROCESS_H

#include <types.h>
#include <stdbool.h>
#include <io.h>
#include <spinlock.h>
#include <list.h>
#include <task.h>
#include <vmm.h>
#include <uapi/syscall.h>
#include <uapi/errno.h>
#include <vfs_path.h>

/* --------------------------------------------------------------- files ------ */

struct task;
struct poll_table;

struct file_ops {
    ssize_t (*read)(struct file *f, void *buf, size_t count);
    ssize_t (*write)(struct file *f, const void *buf, size_t count);
    long (*ioctl)(struct file *f, unsigned long request, void *arg);
    /* What the file is ready for now, as POLL* bits. Calls poll_wait() (poll.h)
     * with the queue that is woken when that may change. NULL means the file is
     * always readable and writable. */
    u32 (*poll)(struct file *f, struct poll_table *table);
    int (*stat)(struct file *f, struct kstat *st);
    /* Files with a size can be read and written at any position; NULL means ESPIPE. */
    u64 (*size)(struct file *f);
    int (*fsync)(struct file *f);       /* NULL means EINVAL */
    /* One directory entry per call; NULL means ENOTDIR. */
    int (*readdir)(struct file *f, struct kdirent *out, size_t cap);
    int (*release)(struct file *f);
};

struct file {
    u64 f_pos;
    spinlock_t pos_lock;   /* serializes shared open-file-description offsets */
    u32 f_flags;
    refcount_t refs;
    const struct file_ops *ops;
    void *private;        /* the backing object: console, pipe, inode */
    struct vfs_path path;  /* of a file in a filesystem: how it was opened */
    struct list_head all_node;   /* on the global open-file list */
    struct list_head watchers;   /* epoll instances that watch it (epoll.c) */
    u32 ino;
};

/* The most that read(2) and write(2) ask of a file at once. */
#define IO_CHUNK PAGE_SIZE

static inline bool file_seekable(const struct file *f)
{
    return f->ops && f->ops->size;
}

struct file *file_alloc(const struct file_ops *ops, void *private, u32 flags);
void file_get(struct file *f);
void file_put(struct file *f);

/* Descriptor table. fd_install() consumes the caller's file reference on
 * success; fd_get() returns a new reference that must be released with
 * file_put(). CLONE_FILES shares the table object, not just its file entries. */
struct fd_table *fd_table_create(void);
void fd_table_get(struct fd_table *table);
void fd_table_put(struct fd_table *table);
int fd_table_inherit(struct task *child, struct task *parent, bool share);
int fd_install(struct task *t, struct file *f, u8 fd_flags);
/* Open a descriptor of the current task on a new file. `flags` are the file's, and
 * O_CLOEXEC. Takes over `private`: ops->release gets it if this fails. */
long fd_create(const struct file_ops *ops, void *private, u32 flags);
struct file *fd_get(struct task *t, int fd);
int fd_close(struct task *t, int fd);
int fd_get_flags(struct task *t, int fd, u8 *flags);
int fd_set_flags(struct task *t, int fd, u8 flags);
int fd_dup_min(struct task *t, int oldfd, int minfd, bool cloexec);
int fd_dup_to(struct task *t, int oldfd, int newfd, bool cloexec);
void fd_table_close_all(struct task *t);
void fd_close_on_exec(struct task *t);

/* --------------------------------------------------------------- fds -------- */

/* ------------------------------------------------------------- process ------ */

/*
 * Build the first user process: a fresh address space, a kernel stack, a
 * console on fds 0/1/2, and the embedded init image loaded by elf.c.
 *
 * The image is linked into the kernel by the build; process.c only refers to
 * the two symbols below and never touches their contents directly.
 */
extern unsigned char init_image[];
extern unsigned long init_image_size;

/*
 * Initrd container, as produced by tools/initrd.py.
 *
 *   header  24 bytes: magic u64, version u32, entry_count u32, total_len u64
 *
 * `entry_count` is load-bearing, not decoration. Every entry's offset is
 * relative to the payload and the payload follows the index, so the payload
 * base cannot be found without knowing where the index stops. Deriving it by
 * walking until a zero name length parses the first bytes of an ELF header as
 * an index entry.
 *   index   repeated: name_len u16, mode u16, size u64, offset u64,
 *                     then name_len bytes of name -- no padding, no alignment
 *   payload the files, concatenated; every entry's `offset` is relative to
 *           the *start of this section*, which the header does not record.
 *           The only way to find it is to walk the index to its end, so a
 *           consumer cannot resolve an offset without doing so first.
 *
 * Little-endian throughout, matching every x86 ABI we run on.
 */
#define INITRD_MAGIC       0x4F53425255444E44ULL  /* "OSRBUNDND" */
#define INITRD_HEADER_SIZE 24u
#define INITRD_ENTRY_SIZE  20u

/* Unaligned little-endian loads. The container is byte-packed, so casting a
 * pointer to a struct would silently depend on the kernel's alignment. */
static inline uint16_t initrd_le16(const uint8_t *p)
{
    return (uint16_t)(p[0] | ((uint16_t)p[1] << 8));
}

static inline uint32_t initrd_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static inline uint64_t initrd_le64(const uint8_t *p)
{
    uint64_t v = 0;
    int i;

    for (i = 7; i >= 0; i--)
        v = (v << 8) | p[i];
    return v;
}

struct task *process_create_init(void);

/* Terminate the calling task. Never returns. */
__noreturn void sys_exit(int code);

/* End every thread of the calling process. wait4 reports `term_signal`, or
 * `code` if that is 0. */
__noreturn void process_exit_group(int code, int term_signal);

/* exit_group(2): process_exit_group() without a signal. */
__noreturn void sys_exit_group(int code);

/* wait4(2). Returns the reaped pid, or a negative errno. */
long sys_wait4(s64 pid, u64 wstatus, u64 options, u64 rusage);

/* waitid(2). Returns 0, or a negative errno. `infop` may be 0. */
long sys_waitid(s64 idtype, s64 id, u64 infop, u64 options);

/*
 * fork(2): a full page-table copy (see the trade-off note in process.c).
 *
 * `fr` is the parent's saved user register state, borrowed from the syscall
 * frame: the fresh child has no frame of its own and must resume at the
 * parent's syscall return site with the parent's registers.
 */
long sys_fork(const struct fork_regs *fr);

/* clone(2): create a child task. flags use the Linux CLONE_* bitmask. */
long sys_clone(u64 flags, u64 child_stack, u64 parent_tid, u64 child_tid, u64 tls, u64 caller_rip, u64 caller_rsp, u64 caller_rflags, const struct fork_regs *fr);
long sys_thread_create(u64 start, u64 arg, u64 child_stack, u64 tls,
               u64 parent_tid, u64 child_tid, const struct fork_regs *fr);

/* execve(2) over the embedded init image. */
long sys_execve(u64 path, u64 argv, u64 envp);

/* ------------------------------------------------------------- user mem ----- */

/* True when [addr, addr+len) lies entirely in the lower half and does not
 * overflow. This is the gate every user pointer passes before it is
 * dereferenced; nothing in this kernel reads a user address without it. */
bool user_range_ok(struct address_space *mm, u64 addr, size_t len);

long copy_from_user(void *dst, u64 src, size_t n);
long copy_to_user(u64 dst, const void *src, size_t n);
long user_write_range_prepare(struct address_space *mm, u64 addr, size_t len);

/* Copy a NUL-terminated user string into a kernel buffer, bounded. */
long copy_string_from_user(char *dst, u64 src, size_t max);

/*
 * Make `len` bytes at `addr` present in `mm` and copy `src` there, allocating
 * and faulting pages as needed. This is the only way user memory is written by
 * the kernel: there is no window in which a partially valid user address is
 * dereferenced, because every page is translated before it is touched.
 */
long user_memory_write(struct address_space *mm, virt_addr_t addr,
               const void *src, size_t len, uint32_t prot);

/* Map one anonymous zeroed page into a user address space. */
long user_map_zero_page(struct address_space *mm, virt_addr_t addr, uint32_t prot);

/* The address of the first byte past a user range, saturating at 0. */
u64 user_range_end(u64 addr, size_t len);

/* ---------------------------------------------------------------- ELF ------- */

#define ELF_MAX_PHDRS 64

struct elf_info {
    u64 entry;          /* e_entry + load_bias */
    u64 phdr_vaddr;     /* where the program headers live in the new mm */
    u32 phdr_count;
    u64 min_vaddr;      /* lowest and highest byte any PT_LOAD claims */
    u64 max_vaddr;
    u64 tls_ptr;        /* initial thread pointer: PT_TLS end, 0 if none */
    u64 tls_size;       /* PT_TLS p_memsz, 0 if the image has no PT_TLS */
    bool is_dyn;        /* ET_DYN: `entry` is relative to the load bias */
};

/*
 * Validate and map an ELF64 image into `mm`. Returns 0 or a negative errno.
 * Nothing is mapped unless the whole header and every program header entry
 * has already passed validation, so a malformed image cannot leave a
 * half-constructed address space behind.
 *
 * A PT_TLS segment is mapped like any other, and additionally recorded in both
 * `mm->tls_ptr` and `out->tls_ptr`: the process's initial thread pointer is the
 * *end* of the block, and it is the one number a libc needs before it can
 * execute an instruction compiled against `__thread`. See SYS_get_tls_base in
 * uapi/syscall.h for why that is asked for rather than derived, and elf.c for
 * why the end and not the start.
 */
int elf_load(struct address_space *mm, const void *image, size_t size,
         uint64_t load_bias, struct elf_info *out);

/*
 * Load `image` into a brand-new address space and build the initial user stack
 * (argc/argv/envp/auxv and the strings they point at) for `t`. `name` is the
 * resolved program name, and is only used to make the load log say which image
 * was loaded rather than which task asked.
 *
 * On success `t->mm` is the new address space and the task's user context is
 * primed. It does NOT enter user mode, and it does NOT write CR3: entering is
 * the caller's business, and the two callers differ.
 *
 *   - process_create_init() hands the task to the scheduler, which publishes
 *     the PML4 in context_switch() and reaches ring 3 through task_trampoline.
 *   - execve() calls exec_enter_image(), which publishes the PML4 and iretq's
 *     into the new image. execve does not return to its caller on success.
 *
 * A caller that has replaced a running process's address space and then
 * returns to that process is not calling this correctly: CR3 still names the
 * old one and every user pointer the kernel resolves afterwards goes through
 * t->mm, which is now a different address space.
 */
int exec_load_and_run(struct task *t, const void *image, size_t size,
              const char *name, char *const argv[], char *const envp[]);

/* Set up the user-context registers for the first entry into ring 3. */
__noreturn void process_enter_user(struct task *t, u64 entry, u64 sp);

/* ------------------------------------------------- external dependencies ----- */

/* Console agent. The declarations live in <tty.h>, which now exists; they were
 * repeated here while it did not, and the copy is exactly how tty_init() ended
 * up invisible to kmain and never called. */
#include <tty.h>

/* Interrupt/GDT agent. These now live in <gdt.h> and <interrupt.h>; the
 * declarations are repeated here only so process.c does not need the interrupt
 * header for three prototypes. */
extern void gdt_reload(uint32_t cpu);
extern void tss_set_kernel_stack(void *stack_top);
extern void ret_to_user(uint64_t rip, uint64_t rsp, uint64_t rflags,
            uint64_t rcx, uint64_t r11);
/* Resume a forked child: like ret_to_user(), but also restores the parent's
 * callee-saved registers from the struct fork_regs it points at (task.h). */
extern void ret_to_user_regs(const struct fork_regs *regs);

#endif /* PROCESS_H */
