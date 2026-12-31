/*
 * syscall.c — the dispatch table and the handlers.
 *
 * Dispatch is a flat array of 288 function pointers, built once at init. The
 * number is bounds-checked before the table is indexed, and an unpopulated
 * slot returns -ENOSYS, so a caller that guesses a number gets a clean error
 * instead of an indirect call through whatever is in that slot.
 *
 * Argument discipline, which is the whole discipline:
 *
 *   - Nothing dereferences a user pointer. Every access goes through
 *     copy_from_user/copy_to_user, which validate the range and translate
 *     page by page. A handler that needs a struct copies it into a kernel
 *     local first.
 *   - Lengths come from a validated range, not from the caller, and a
 *     structure is only trusted as far as the bytes that were actually
 *     copied.
 *   - A handler that blocks (read, wait4, nanosleep) does so through the
 *     scheduler. When it is resumed it continues from exactly where it was,
 *     because the whole C frame lives on its own kernel stack.
 */
#include <stdbool.h>
#include <io.h>
#include <types.h>
#include <list.h>
#include <spinlock.h>
#include <klog.h>
#include <panic.h>
#include <kstring.h>
#include <kprintf.h>
#include <percpu.h>
#include <pmm.h>
#include <gdt.h>
#include <cpu_features.h>
#include <task.h>
#include <sched.h>
#include <process.h>
#include <vfs.h>
#include <ktime.h>
#include <syscall.h>
#include <console.h>
#include <tty.h>
#include <uapi/graphics.h>
#include <uapi/mouse.h>
#include <uapi/sysinfo.h>
#include <uapi/mman.h>
#include <signals.h>
#include <futex.h>
#include <audio.h>
#include <version.h>
#include <drivers/ps2mouse.h>
#include <drivers/ps2kbd.h>

KLOG_SUBSYSTEM("syscall");

struct syscall_cpu syscall_cpus[MAX_CPUS];

/* The table. Zero-initialised, so an unassigned number is a null pointer and
 * therefore -ENOSYS with no separate "is it implemented" table to keep in
 * sync. */
static long (*syscall_table[SYSCALL_MAX])(struct syscall_regs *);

static void fork_regs_from_frame(struct fork_regs *fr,
                                 const struct syscall_regs *r);

void syscall_set_kernel_stack(void *stack_top)
{
    syscall_cpus[this_cpu_id()].kstack_top = (u64)stack_top;
}

void syscall_abandon_frame(void)
{
    syscall_cpus[this_cpu_id()].ret_to_user = 0;
}

u64 syscall_ret_to_user_get(void)
{
    return syscall_cpus[this_cpu_id()].ret_to_user;
}

void syscall_ret_to_user_set(u64 v)
{
    syscall_cpus[this_cpu_id()].ret_to_user = v;
}

__noreturn void syscall_lost_frame(void)
{
    /*
     * Reaching here means a syscall returned to a frame that was already
     * abandoned — a handler blocked and was never supposed to come back to
     * this point, or the switch-away bookkeeping is wrong. Returning to
     * user mode would execute a user stack frame that no longer exists,
     * so the only safe answer is to stop.
     */
    panic("syscall entry returned to an abandoned frame");
    __builtin_unreachable();
}

struct address_space *syscall_user_mm(void)
{
    struct task *t = current_task();

    return t ? t->mm : NULL;
}

static inline struct task *caller(void)
{
    return current_task();
}

/* ======================================================================= */

static __noreturn long sc_exit(struct syscall_regs *r)
{
    sys_exit((int)(s32)arg0(r));
    __builtin_unreachable();
}

static __noreturn long sc_exit_group(struct syscall_regs *r)
{
    sys_exit_group((int)(s32)arg0(r));
    __builtin_unreachable();
}

static long sc_getpid(struct syscall_regs *r)
{
    struct task *t = caller();

    UNUSED(r);
    return t ? (long)t->tgid : 0;
}

static long sc_getppid(struct syscall_regs *r)
{
    struct task *t = caller();

    UNUSED(r);
    return t ? (long)t->ppid : 0;
}

static long sc_gettid(struct syscall_regs *r)
{
    struct task *t = caller();

    UNUSED(r);
    return t ? (long)t->tid : 0;
}

static long sc_set_tid_address(struct syscall_regs *r)
{
    struct task *t = caller();
    u64 address = arg0(r);

    if (!t || !t->mm)
        return -ESRCH;
    if (address && user_write_range_prepare(t->mm, address, sizeof(u32)) < 0)
        return -EFAULT;
    t->clear_child_tid = address;
    return (long)t->tid;
}

/*
 * Byte offsets of the callee-saved user registers from &struct syscall_regs
 * in the frame built by syscall_entry.S. That file documents the layout:
 * after the struct's 88-byte register area, 8 bytes of padding, then the six
 * callee-saved registers were pushed in reverse, so r15 is nearest the struct.
 * Keep these in step with the push sequence there; the return path pops them
 * in the order r15,r14,r13,r12,rbx,rbp.
 */
#define SC_FRAME_R15_OFF 104
#define SC_FRAME_R14_OFF 112
#define SC_FRAME_R13_OFF 120
#define SC_FRAME_R12_OFF 128
#define SC_FRAME_RBX_OFF 136
#define SC_FRAME_RBP_OFF 144

static void fork_regs_from_frame(struct fork_regs *fr,
                                 const struct syscall_regs *r)
{
    fr->rip = r->rip;
    fr->rsp = r->rsp;
    fr->rflags = r->rflags;
    /* Callee-saved six, saved above struct syscall_regs by the entry path. */
    fr->r15 = ((const u64 *)((const u8 *)r + SC_FRAME_R15_OFF))[0];
    fr->r14 = ((const u64 *)((const u8 *)r + SC_FRAME_R14_OFF))[0];
    fr->r13 = ((const u64 *)((const u8 *)r + SC_FRAME_R13_OFF))[0];
    fr->r12 = ((const u64 *)((const u8 *)r + SC_FRAME_R12_OFF))[0];
    fr->rbx = ((const u64 *)((const u8 *)r + SC_FRAME_RBX_OFF))[0];
    fr->rbp = ((const u64 *)((const u8 *)r + SC_FRAME_RBP_OFF))[0];
    /* The syscall ABI preserves the rest too (only rcx/r11 are clobbered). */
    fr->rdi = r->rdi;
    fr->rsi = r->rsi;
    fr->rdx = r->rdx;
    fr->r10 = r->r10;
    fr->r8 = r->r8;
    fr->r9 = r->r9;
    fr->rcx = r->rcx;
    fr->r11 = r->r11;
}

static long sc_fork(struct syscall_regs *r)
{
    /*
     * The child resumes at the instruction after the syscall, which is only
     * knowable from the register frame the entry path built. A fresh child has
     * no frame of its own, so the whole register state travels to sys_fork();
     * it must re-enter the parent's compiled code with the parent's
     * callee-saved registers intact.
     */
    struct fork_regs fr;
    fork_regs_from_frame(&fr, r);
    return sys_fork(&fr);
}

static long sc_execve(struct syscall_regs *r)
{
    return sys_execve(arg0(r), arg1(r), arg2(r));
}

static long sc_wait4(struct syscall_regs *r)
{
    return sys_wait4((s64)arg0(r), arg1(r), arg2(r), arg3(r));
}

static long sc_waitid(struct syscall_regs *r)
{
    return sys_waitid((s64)(s32)arg0(r), (s64)(s32)arg1(r), arg2(r),
                      (u64)(u32)arg3(r));
}

static long sc_sched_yield(struct syscall_regs *r)
{
    UNUSED(r);
    sched_yield();
    return 0;
}

static long sc_getcpu(struct syscall_regs *r)
{
    /* The ABI is `struct { u32 cpu; u32 node; }`, so cpu is the low
     * half. */
    u64 pair = (u64)0 << 32 | (u32)sched_task_cpu(caller());

    if (!user_range_ok(syscall_user_mm(), arg0(r), sizeof(pair)))
        return -EFAULT;
    return copy_to_user(arg0(r), &pair, sizeof(pair)) < 0 ? -EFAULT : 0;
}

static long sc_screen_claim(struct syscall_regs *r)
{
    UNUSED(r);
    return tty_screen_claim();
}

static long sc_screen_release(struct syscall_regs *r)
{
    UNUSED(r);
    tty_screen_release();
    return 0;
}

static long sc_uname(struct syscall_regs *r)
{
    struct utsname u;

    if (!arg0(r))
        return -EFAULT;

    memset(&u, 0, sizeof(u));
    strlcpy(u.sysname, FR_PROJECT_NAME, sizeof(u.sysname));
    strlcpy(u.nodename, "fr-os", sizeof(u.nodename));
    strlcpy(u.release, KERNEL_VERSION, sizeof(u.release));
    strlcpy(u.version, KERNEL_BUILD_STAMP, sizeof(u.version));
    strlcpy(u.machine, "x86_64", sizeof(u.machine));
    strlcpy(u.domainname, "", sizeof(u.domainname));

    return copy_to_user(arg0(r), &u, sizeof(u)) < 0 ? -EFAULT : 0;
}

static long sc_sysinfo(struct syscall_regs *r)
{
    struct sysinfo si;

    if (!arg0(r))
        return -EFAULT;

    memset(&si, 0, sizeof(si));
    si.uptime = ktime_mono_ns() / 1000000000ULL;
    si.totalram = (u64)pmm_total_bytes();
    si.freeram = (u64)pmm_free_bytes();
    si.mem_unit = 1;
    si.procs = 1;

    return copy_to_user(arg0(r), &si, sizeof(si)) < 0 ? -EFAULT : 0;
}

/*
 * Resource limits are stored per task and inherited across fork. They are
 * reported and validated, but nothing enforces them yet: a process can read
 * and lower its limits, which is what shells and configure scripts need.
 */
static long sc_rt_sigaction(struct syscall_regs *r)
{
    return sys_rt_sigaction((int)(s32)arg0(r), arg1(r), arg2(r), arg3(r));
}

static long sc_rt_sigprocmask(struct syscall_regs *r)
{
    return sys_rt_sigprocmask((int)(s32)arg0(r), arg1(r), arg2(r), arg3(r));
}

static long sc_rt_sigpending(struct syscall_regs *r)
{
    return sys_rt_sigpending(arg0(r), arg1(r));
}

static long sc_getrlimit(struct syscall_regs *r)
{
    struct task *t = caller();
    int resource = (int)(s32)arg0(r);

    if (arg1(r) == 0)
        return -EFAULT;
    if (resource < 0 || resource >= RLIMIT_NLIMITS)
        return -EINVAL;

    return copy_to_user(arg1(r), &t->rlim[resource], sizeof(struct rlimit)) < 0 ? -EFAULT : 0;
}

static long sc_setrlimit(struct syscall_regs *r)
{
    struct task *t = caller();
    int resource = (int)(s32)arg0(r);
    struct rlimit rl;

    if (arg1(r) == 0)
        return -EFAULT;
    if (resource < 0 || resource >= RLIMIT_NLIMITS)
        return -EINVAL;
    if (copy_from_user(&rl, arg1(r), sizeof(rl)) < 0)
        return -EFAULT;
    if (rl.rlim_cur > rl.rlim_max)
        return -EINVAL;
    /* A hard limit can only be lowered; raising it needs privilege. */
    if (rl.rlim_max > t->rlim[resource].rlim_max)
        return -EPERM;

    t->rlim[resource] = rl;
    return 0;
}

static long sc_gfx_info(struct syscall_regs *r)
{
    struct framebuffer_info fb;
    struct gfx_display_info info;

    if (!console_framebuffer_get_info(&fb))
        return -ENODEV;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    info.width = fb.width;
    info.height = fb.height;
    info.pitch = fb.pitch;
    info.bpp = fb.bpp;
    info.red_shift = fb.red_shift;
    info.green_shift = fb.green_shift;
    info.blue_shift = fb.blue_shift;
    return copy_to_user(arg0(r), &info, sizeof(info)) < 0 ? -EFAULT : 0;
}

/*
 * mouse_info(state) — copy the pointer snapshot out.
 *
 * The kernel owns the pointer position; a process only reads it. The return is
 * the number of bytes copied (the struct size) on success, so a future larger
 * struct can be negotiated by `size` without breaking old callers.
 */
/*
 * kbd_state(mask) — copy the held-scancode bitmap out. A program uses it to
 * implement its own auto-repeat: the keyboard's typematic delay cannot go
 * below 250 ms, which is too long for held movement in a game.
 */
static long sc_kbd_state(struct syscall_regs *r)
{
    u64 mask = ps2kbd_key_mask();

    if (!arg0(r))
        return -EFAULT;
    return copy_to_user(arg0(r), &mask, sizeof(mask)) < 0 ? -EFAULT : 0;
}

/*
 * kbd_typematic(value) — set, or query with a negative value, the keyboard's
 * typematic delay/rate byte. Returns the previous value (or the current one
 * for a query), so a program can restore it when it exits.
 */
static long sc_kbd_typematic(struct syscall_regs *r)
{
    long value = (long)arg0(r);

    if (value < 0)
        return ps2kbd_get_typematic();
    if (value > 0x7f)
        return -EINVAL;

    return ps2kbd_set_typematic((u8)value);
}

static long sc_mouse_info(struct syscall_regs *r)
{
    struct mouse_state state;
    u64 dst = arg0(r);

    if (!dst)
        return -EFAULT;
    if (!user_range_ok(syscall_user_mm(), dst, sizeof(state)))
        return -EFAULT;

    memset(&state, 0, sizeof(state));
    ps2mouse_get_state(&state);
    state.size = sizeof(state);

    return copy_to_user(dst, &state, sizeof(state)) < 0 ? -EFAULT
                                                        : (long)sizeof(state);
}

static long sc_gfx_present(struct syscall_regs *r)
{
    u64 src = arg0(r);
    u64 len = arg1(r);
    struct framebuffer_info fb;
    uint8_t chunk[4096];
    uint64_t total, off = 0;

    if (!console_framebuffer_get_info(&fb) || fb.bpp != 32)
        return -ENODEV;
    if (!tty_screen_owned() || tty_screen_owner_pid() != current_task()->pid)
        return -EPERM;
    total = (uint64_t)fb.width * fb.height * 4;
    if (len != total || !user_range_ok(syscall_user_mm(), src, len))
        return -EINVAL;
    while (off < total) {
        size_t n = (size_t)(total - off);
        if (n > sizeof(chunk))
            n = sizeof(chunk);
        if (copy_from_user(chunk, src + off, n) < 0)
            return -EFAULT;
        if (console_framebuffer_write(off, chunk, n) < 0)
            return -EIO;
        off += n;
    }
    return 0;
}

static long sc_nanosleep(struct syscall_regs *r)
{
    struct timespec req;
    u64 ns;
    u64 start;

    if (copy_from_user(&req, arg0(r), sizeof(req)) < 0)
        return -EFAULT;
    if (req.tv_sec < 0 || req.tv_nsec < 0 || req.tv_nsec >= 1000000000LL)
        return -EINVAL;

    ns = (u64)req.tv_sec * 1000000000ULL + (u64)req.tv_nsec;
    start = sched_now_ns();
    if (sched_sleep_interruptible_ns(ns)) {
        u64 elapsed = sched_now_ns() - start;
        u64 left = elapsed < ns ? ns - elapsed : 0;

        if (arg1(r)) {
            struct timespec rem = {
                .tv_sec = (s64)(left / 1000000000ULL),
                .tv_nsec = (s64)(left % 1000000000ULL),
            };

            if (copy_to_user(arg1(r), &rem, sizeof(rem)) < 0)
                return -EFAULT;
        }
        return -EINTR;
    }

    /* A completed sleep has no remaining interval. */
    if (arg1(r)) {
        struct timespec rem = { 0, 0 };

        if (copy_to_user(arg1(r), &rem, sizeof(rem)) < 0)
            return -EFAULT;
    }
    return 0;
}

static long sc_clock_gettime(struct syscall_regs *r)
{
    struct timespec ts;
    int clock = (int)(s32)arg0(r);

    /* Only CLOCK_REALTIME (0) and CLOCK_MONOTONIC (1) are valid. */
    if (clock != 0 && clock != 1)
        return -EINVAL;

    /*
     * CLOCK_REALTIME is the RTC-derived Unix clock; CLOCK_MONOTONIC is the
     * TSC-based counter since ktime_init(). Both are read once so the pair
     * cannot straddle an update and step backwards.
     */
    {
        uint64_t now = (clock == 0) ? ktime_realtime_ns() : ktime_mono_ns();

        ts.tv_sec = (s64)(now / 1000000000ULL);
        ts.tv_nsec = (s64)(now % 1000000000ULL);
    }
    long rc = copy_to_user(arg1(r), &ts, sizeof(ts));
    if (rc < 0)
        return -EFAULT;
    return 0;
}

static long sc_shutdown(struct syscall_regs *r)
{
    uint16_t fn = (uint16_t)(s16)arg0(r);

    switch (fn) {
    case 0: /* Shutdown: pulse the reset register; QEMU exits with -no-reboot. */
        outb(0xCF9, 0x06);
        break;
    case 1: /* Halt: HLT loop forever. */
        for (;;)
            __asm__ __volatile__("hlt" ::: "memory");
        break;
    default:
        return -EINVAL;
    }
    return 0;
}

/* ------------------------------------------------------------- files ------- */

/* The shared open core: resolve `path` against `base` (a ref the caller
 * must free) and return a descriptor. Used by open(2) with the cwd and by
 * openat(2) with a directory fd. */
static long open_at_base(struct vfs_dentry *base, char *path, u32 flags,
                         u32 mode)
{
    const u32 supported = O_ACCMODE | O_CREAT | O_EXCL | O_TRUNC |
                          O_APPEND | O_NONBLOCK | O_DIRECTORY | O_CLOEXEC;
    struct vfs_dentry *d = NULL;
    struct vfs_inode *in;
    struct file *f;
    long rc;
    int fd;

    if (flags & ~supported || (flags & O_ACCMODE) == O_ACCMODE) {
        vfs_dentry_put(base);
        return -EINVAL;
    }

    rc = vfs_path_lookup(path, base, &d);
    if (rc == 0) {
        /* The name exists. O_EXCL...O_CREAT must not clobber it. */
        if ((flags & O_EXCL) && (flags & O_CREAT)) {
            vfs_dentry_put(d);
            vfs_dentry_put(base);
            return -EEXIST;
        }
    } else if (rc == -ENOENT && (flags & O_CREAT)) {
        /* O_CREAT creates the file in its parent when the name is absent.
         * A read-only mount refuses it, like writing an existing file does
         * below. */
        rc = vfs_creat_base(base, path, (mode & 07777) | VFS_IFREG);
        if (rc == 0)
            rc = vfs_path_lookup(path, base, &d);
        if (rc < 0 || !d) {
            vfs_dentry_put(d);
            vfs_dentry_put(base);
            return rc;
        }
    } else {
        vfs_dentry_put(base);
        return rc;
    }
    in = d->d_inode;
    if ((flags & O_DIRECTORY) && !(in->mode & VFS_IFDIR)) {
        vfs_dentry_put(d);
        vfs_dentry_put(base);
        return -ENOTDIR;
    }
    if ((in->mode & VFS_IFDIR) &&
        ((flags & O_ACCMODE) != O_RDONLY || (flags & (O_CREAT | O_TRUNC)))) {
        vfs_dentry_put(d);
        vfs_dentry_put(base);
        return -EISDIR;
    }
    /* A read-only mount refuses every write-bearing open here, where the
     * caller can see why, rather than at the first write. O_CREAT without a write flag is still a
     * write: it mutates the directory. */
    if ((flags & O_ACCMODE) != O_RDONLY || (flags & O_CREAT))
        if (in->i_sb && (in->i_sb->s_flags & VFS_RDONLY)) {
            vfs_dentry_put(d);
            vfs_dentry_put(base);
            return -EROFS;
        }
    if (flags & O_TRUNC) {
        long trc = vfs_truncate_inode(in, 0);

        if (trc < 0) {
            vfs_dentry_put(d);
            vfs_dentry_put(base);
            return trc;
        }
    }

    /*
     * Creation, directory selection and close-on-exec are open-time
     * controls, not file status flags. Keep only status flags in the
     * shared open-file description and store CLOEXEC on the descriptor.
     */
    f = vfs_open_dentry(d, flags & ~(O_CLOEXEC | O_DIRECTORY |
                                     O_CREAT | O_EXCL | O_TRUNC));
    vfs_dentry_put(d);
    vfs_dentry_put(base);
    if (!f)
        return -ENOMEM;
    fd = fd_install(caller(), f);
    if (fd < 0) {
        file_put(f);
        return fd;
    }
    if (flags & O_CLOEXEC) {
        long rc = fd_set_flags(caller(), fd, FD_CLOEXEC);
        if (rc < 0) {
            fd_close(caller(), fd);
            return rc;
        }
    }
    return fd;
}

/* open(2): resolve against the cwd. */
static long sc_open(struct syscall_regs *r)
{
    char path[256];
    u32 flags = (u32)arg1(r);
    u32 mode = (u32)arg2(r);
    struct vfs_dentry *base;
    long rc;

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    base = vfs_cwd();
    rc = open_at_base(base, path, flags, mode);
    return rc;
}

/* openat(2): resolve against a directory fd (AT_FDCWD = the cwd). */
static long sc_openat(struct syscall_regs *r)
{
    char path[256];
    int dirfd = (int)(s32)arg0(r);
    u32 flags = (u32)arg2(r);
    u32 mode = (u32)arg3(r);
    struct vfs_dentry *base;
    long rc;

    if (copy_string_from_user(path, arg1(r), sizeof(path)) < 0)
        return -EFAULT;
    rc = vfs_dirfd_base(dirfd, &base);
    if (rc < 0)
        return rc;
    return open_at_base(base, path, flags, mode);
}

static long sc_close(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);

    return fd_close(t, fd);
}

/*
 * Shared read/write body. Bounce buffer on the kernel stack rather than a
 * per-CPU static: a single shared object would tear data between two CPUs
 * servicing a read and a write at the same time, and a per-CPU array of
 * 256 pages would not fit in the kernel image budget.
 */
#define IO_CHUNK PAGE_SIZE

/*
 * Common bounce-buffer IO loop for file_read and file_write.
 *
 * The two paths are mirror images -- read copies file->bounce->user,
 * write copies user->bounce->file -- and shared the same loop,
 * bounds checks and short-count handling. is_write selects the
 * direction; the per-op validation (mode bits, f_ops presence) is
 * the caller's responsibility.
 *
 * A read from anything but a regular file ends after one chunk. Asking such a
 * file again could block, or fail and lose the bytes it already gave. A write
 * that fails part of the way reports what it wrote.
 *
 * Returns the number of bytes transferred, or a negative errno.
 */
static long file_io(struct task *t, struct file *f, u64 buf,
            size_t count, bool is_write)
{
    ssize_t total = 0;
    u8 bounce[IO_CHUNK];

    (void)t;
    while (count) {
        size_t chunk = count > IO_CHUNK ? IO_CHUNK : count;
        long rc;
        ssize_t n;

        if (is_write) {
            rc = copy_from_user(bounce, buf + (u64)total, chunk);
            if (rc < 0)
                return rc;
            n = f->ops->write(f, bounce, chunk);
            if (n < 0)
                return total ? total : (long)n;
        } else {
            n = f->ops->read(f, bounce, chunk);
            if (n < 0)
                return (long)n;
            /* Read into the bounce buffer first and only
             * then into the user page, so a short tty read
             * cannot leave a partial, unvalidated copy behind.
             */
            rc = copy_to_user(buf + (u64)total, bounce,
                      (size_t)n);
            if (rc < 0)
                return rc;
        }

        if (n == 0)
            break;
        total += n;
        count -= (size_t)n;
        if ((size_t)n < chunk || (!is_write && !vfs_file_is_fs(f)))
            break;
    }
    return total;
}

static long file_read(struct task *t, int fd, u64 buf, size_t count)
{
    struct file *f = fd_get(t, fd);
    long rc;

    if (!f)
        return -EBADF;
    if (!f->ops || !f->ops->read)
        rc = -EBADF;
    else if ((__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE) & O_ACCMODE) == O_WRONLY)
        rc = -EBADF;
    else if (count == 0)
        rc = 0;
    else if (user_write_range_prepare(t->mm, buf, count) < 0)
        rc = -EFAULT;
    else if (vfs_file_is_fs(f)) {
        spinlock_acquire(&f->pos_lock);
        rc = file_io(t, f, buf, count, false);
        spinlock_release(&f->pos_lock);
    } else {
        rc = file_io(t, f, buf, count, false);
    }

    file_put(f);
    return rc;
}

static long file_write(struct task *t, int fd, u64 buf, size_t count)
{
    struct file *f = fd_get(t, fd);
    long rc;

    if (!f)
        return -EBADF;
    if (!f->ops || !f->ops->write)
        rc = -EBADF;
    else if ((__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE) & O_ACCMODE) == O_RDONLY)
        rc = -EBADF;
    else if (count == 0)
        rc = 0;
    else if (!user_range_ok(t->mm, buf, count))
        rc = -EFAULT;
    else if (vfs_file_is_fs(f)) {
        spinlock_acquire(&f->pos_lock);
        rc = file_io(t, f, buf, count, true);
        spinlock_release(&f->pos_lock);
    } else {
        rc = file_io(t, f, buf, count, true);
    }

    file_put(f);
    return rc;
}

static long sc_read(struct syscall_regs *r)
{
    return file_read(caller(), (int)(s32)arg0(r), arg1(r), (size_t)arg2(r));
}

static long sc_write(struct syscall_regs *r)
{
    return file_write(caller(), (int)(s32)arg0(r), arg1(r), (size_t)arg2(r));
}

/* readv(2)/writev(2) and preadv(2)/pwritev(2): gather/scatter through the same
 * buffered file_io, one iovec at a time. When `base_off` is >= 0 the transfer
 * uses that fixed file offset (preadv/pwritev, POSIX-contiguous across
 * segments) and the descriptor's f_pos is borrowed under one pos_lock
 * acquisition; otherwise each segment uses the descriptor's position like a
 * plain read/write (readv/writev). A short read stops without touching the
 * rest. */
static long do_readv_at(struct task *t, int fd, u64 uvec, size_t iovcnt,
                        bool is_write, long base_off)
{
    struct file *f;
    u64 total = 0;

    if (iovcnt == 0)
        return 0;
    if (iovcnt > IOV_MAX)
        return -EINVAL;

    if (base_off < 0) {
        for (size_t i = 0; i < iovcnt; i++) {
            struct iovec seg;
            long n;

            if (copy_from_user(&seg, uvec + (u64)i * sizeof(seg),
                               sizeof(seg)) < 0)
                return -EFAULT;
            if (is_write) {
                if (!user_range_ok(t->mm, (u64)seg.iov_base, seg.iov_len))
                    return -EFAULT;
                n = file_write(t, fd, (u64)seg.iov_base, seg.iov_len);
            } else {
                if (user_write_range_prepare(t->mm, (u64)seg.iov_base,
                                             seg.iov_len) < 0)
                    return -EFAULT;
                n = file_read(t, fd, (u64)seg.iov_base, seg.iov_len);
            }
            if (n < 0)
                return total ? (long)total : n;
            total += (u64)n;
            if ((size_t)n < seg.iov_len)
                break;   /* short read: POSIX stops for readv */
        }
        return (long)total;
    }

    /* Fixed offset: hold the file across all segments under one lock. */
    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    spinlock_acquire(&f->pos_lock);
    u64 saved = f->f_pos;

    f->f_pos = (u64)base_off;
    for (size_t i = 0; i < iovcnt; i++) {
        struct iovec seg;
        long n;

        if (copy_from_user(&seg, uvec + (u64)i * sizeof(seg), sizeof(seg)) < 0) {
            f->f_pos = saved;
            spinlock_release(&f->pos_lock);
            file_put(f);
            return total ? (long)total : -EFAULT;
        }
        if (is_write) {
            if (!user_range_ok(t->mm, (u64)seg.iov_base, seg.iov_len)) {
                f->f_pos = saved;
                spinlock_release(&f->pos_lock);
                file_put(f);
                return total ? (long)total : -EFAULT;
            }
            n = file_io(t, f, (u64)seg.iov_base, seg.iov_len, true);
        } else {
            if (user_write_range_prepare(t->mm, (u64)seg.iov_base,
                                         seg.iov_len) < 0) {
                f->f_pos = saved;
                spinlock_release(&f->pos_lock);
                file_put(f);
                return total ? (long)total : -EFAULT;
            }
            n = file_io(t, f, (u64)seg.iov_base, seg.iov_len, false);
        }
        if (n < 0) {
            f->f_pos = saved;
            spinlock_release(&f->pos_lock);
            file_put(f);
            return total ? (long)total : n;
        }
        total += (u64)n;
        if ((size_t)n < seg.iov_len)
            break;
    }
    f->f_pos = saved;
    spinlock_release(&f->pos_lock);
    file_put(f);
    return (long)total;
}

static long do_readv(struct task *t, int fd, u64 uvec, size_t iovcnt,
                     bool is_write)
{
    return do_readv_at(t, fd, uvec, iovcnt, is_write, -1);
}

static long sc_readv(struct syscall_regs *r)
{
    return do_readv(caller(), (int)(s32)arg0(r), arg1(r), (size_t)arg2(r),
                    false);
}

static long sc_writev(struct syscall_regs *r)
{
    return do_readv(caller(), (int)(s32)arg0(r), arg1(r), (size_t)arg2(r),
                    true);
}

static long sc_preadv(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u64 uvec = arg1(r);
    size_t iovcnt = (size_t)arg2(r);
    long off = (long)arg3(r);

    if (off < 0)
        return -EINVAL;
    return do_readv_at(t, fd, uvec, iovcnt, false, off);
}

static long sc_pwritev(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u64 uvec = arg1(r);
    size_t iovcnt = (size_t)arg2(r);
    long off = (long)arg3(r);

    if (off < 0)
        return -EINVAL;
    return do_readv_at(t, fd, uvec, iovcnt, true, off);
}

/* pread(2)/pwrite(2): I/O at an explicit offset without disturbing the
 * descriptor's file position. We save f_pos under the same lock as read and
 * write, do the transfer, and restore it, so a concurrent read/write/lseek
 * still serialises on pos_lock. */
static long do_pos_io(struct task *t, struct file *f, u64 buf,
                      size_t count, u64 offset, bool is_write)
{
    u64 saved;
    long rc;

    spinlock_acquire(&f->pos_lock);
    saved = f->f_pos;
    f->f_pos = offset;
    rc = file_io(t, f, buf, count, is_write);
    f->f_pos = saved;
    spinlock_release(&f->pos_lock);
    return rc;
}

static long sc_pread(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u64 buf = arg1(r);
    size_t count = (size_t)arg2(r);
    u64 offset = arg3(r);
    struct file *f;
    long rc;

    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    if (offset > (u64)SIZE_MAX / 2 ||
        !f->ops || !f->ops->read ||
        (__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE) & O_ACCMODE) == O_WRONLY)
        rc = -EBADF;
    else if (count == 0)
        rc = 0;
    else if (user_write_range_prepare(t->mm, buf, count) < 0)
        rc = -EFAULT;
    else
        rc = do_pos_io(t, f, buf, count, offset, false);
    file_put(f);
    return rc;
}

static long sc_pwrite(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u64 buf = arg1(r);
    size_t count = (size_t)arg2(r);
    u64 offset = arg3(r);
    struct file *f;
    long rc;

    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    if (offset > (u64)SIZE_MAX / 2 ||
        !f->ops || !f->ops->write ||
        (__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE) & O_ACCMODE) == O_RDONLY)
        rc = -EBADF;
    else if (count == 0)
        rc = 0;
    else if (!user_range_ok(t->mm, buf, count))
        rc = -EFAULT;
    else
        rc = do_pos_io(t, f, buf, count, offset, true);
    file_put(f);
    return rc;
}

static long sc_lseek(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    s64 offset = (s64)arg1(r);
    u64 base, target;
    u32 whence = (u32)arg2(r);
    long rc;

    if (!f)
        return -EBADF;
    if (whence > 2) {
        rc = -EINVAL;
        goto out;
    }
    if (!vfs_file_is_fs(f)) {
        rc = -ESPIPE;
        goto out;
    }

    spinlock_acquire(&f->pos_lock);
    if (whence == 0)
        base = 0;
    else if (whence == 1)
        base = f->f_pos;
    else
        base = vfs_file_inode(f)->size;

    if (offset < 0) {
        u64 magnitude = (u64)(-(offset + 1)) + 1;
        if (magnitude > base) {
            spinlock_release(&f->pos_lock);
            rc = -EINVAL;
            goto out;
        }
        target = base - magnitude;
    } else {
        if ((u64)offset > 0x7fffffffffffffffULL - base) {
            spinlock_release(&f->pos_lock);
            rc = -EOVERFLOW;
            goto out;
        }
        target = base + (u64)offset;
    }

    f->f_pos = target;
    spinlock_release(&f->pos_lock);
    rc = (long)target;
out:
    file_put(f);
    return rc;
}

static long sc_fstat(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    struct kstat st;
    long rc;

    if (!f)
        return -EBADF;

    if (f->ops && f->ops->stat) {
        rc = f->ops->stat(f, &st);
    } else {
        memset(&st, 0, sizeof(st));
        st.mode = 0020000u | 0666u;
        st.nlink = 1;
        st.blksize = PAGE_SIZE;
        st.ino = f->ino;
        rc = 0;
    }
    if (rc == 0 && copy_to_user(arg1(r), &st, sizeof(st)) < 0)
        rc = -EFAULT;
    file_put(f);
    return rc;
}

/* stat(2) / lstat(2): fill a kstat by resolving a path against the cwd. */
static long sc_stat(struct syscall_regs *r)
{
    char path[256];
    struct vfs_dentry *base;
    struct vfs_dentry *d = NULL;
    struct kstat st;
    long rc;

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    base = vfs_cwd();
    rc = vfs_path_lookup(path, base, &d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    rc = d->d_inode->i_ops->getattr(d->d_inode, &st);
    vfs_dentry_put(d);
    if (rc < 0)
        return rc;
    if (copy_to_user(arg1(r), &st, sizeof(st)) < 0)
        return -EFAULT;
    return 0;
}

/* lstat(2): like stat, but the final component is not dereferenced when it is
 * a symlink — the caller sees the link's own metadata. */
static long sc_lstat(struct syscall_regs *r)
{
    char path[256];
    struct vfs_dentry *base;
    struct vfs_dentry *d = NULL;
    struct kstat st;
    long rc;

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    base = vfs_cwd();
    rc = vfs_path_lookup_nofollow(path, base, &d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    rc = d->d_inode->i_ops->getattr(d->d_inode, &st);
    vfs_dentry_put(d);
    if (rc < 0)
        return rc;
    if (copy_to_user(arg1(r), &st, sizeof(st)) < 0)
        return -EFAULT;
    return 0;
}

/* fstatat(2): stat relative to a directory fd (or the cwd for AT_FDCWD). With
 * AT_SYMLINK_NOFOLLOW, a trailing symlink reports its own metadata. */
static long sc_fstatat(struct syscall_regs *r)
{
    char path[256];
    int dirfd = (int)(s32)arg0(r);
    u32 flags = (u32)arg3(r);
    struct vfs_dentry *base;
    struct vfs_dentry *d = NULL;
    struct kstat st;
    long rc;

    if (flags & ~AT_SYMLINK_NOFOLLOW)
        return -EINVAL;
    if (copy_string_from_user(path, arg1(r), sizeof(path)) < 0)
        return -EFAULT;
    if (path[0] == '\0')
        return -ENOENT;
    rc = vfs_dirfd_base(dirfd, &base);
    if (rc < 0)
        return rc;
    rc = (flags & AT_SYMLINK_NOFOLLOW)
             ? vfs_path_lookup_nofollow(path, base, &d)
             : vfs_path_lookup(path, base, &d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    rc = d->d_inode->i_ops->getattr(d->d_inode, &st);
    vfs_dentry_put(d);
    if (rc < 0)
        return rc;
    if (copy_to_user(arg2(r), &st, sizeof(st)) < 0)
        return -EFAULT;
    return 0;
}

/* access(2): check whether the file exists and the requested access bits.
 * Everything is a single root user, so only existence (F_OK) is meaningful
 * today; a read-only mount refuses W_OK. */
static long sc_access(struct syscall_regs *r)
{
    char path[256];
    int mode = (int)(s32)arg1(r);
    struct vfs_dentry *base;
    struct vfs_dentry *d = NULL;
    long rc;

    if (mode & ~(R_OK | W_OK | X_OK))
        return -EINVAL;
    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    base = vfs_cwd();
    rc = vfs_path_lookup(path, base, &d);
    vfs_dentry_put(base);
    if (rc < 0)
        return rc;
    if (mode & W_OK && d->d_inode->i_sb &&
        (d->d_inode->i_sb->s_flags & VFS_RDONLY))
        rc = -EROFS;
    else
        rc = 0;
    vfs_dentry_put(d);
    return rc;
}

/* chdir(2): resolve a path against the current directory, require a
 * directory, and record it as the task's cwd. */
static long sc_chdir(struct syscall_regs *r)
{
    char user[256];
    long rc;

    if (copy_string_from_user(user, arg0(r), sizeof(user)) < 0)
        return -EFAULT;
    rc = vfs_set_cwd(user);
    if (rc < 0)
        return rc;
    return 0;
}

static long sc_getcwd(struct syscall_regs *r)
{
    size_t size = (size_t)arg1(r);
    char buf[VFS_PATH_MAX];
    int rc;

    rc = vfs_getcwd(buf, sizeof(buf));
    if (rc < 0)
        return rc;
    if (strlen(buf) + 1 > size)
        return -ERANGE;
    return copy_to_user(arg0(r), buf, strlen(buf) + 1) < 0 ? -EFAULT : 0;
}

/* --------------- mutating path operations (VFS inode_ops) --------------- */

static long sc_mkdir(struct syscall_regs *r)
{
    char path[256];
    u32 mode = (u32)arg1(r);

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    return vfs_mkdir(path, mode & 07777);
}

static long sc_rmdir(struct syscall_regs *r)
{
    char path[256];

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    return vfs_rmdir(path);
}

static long sc_unlink(struct syscall_regs *r)
{
    char path[256];

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    return vfs_unlink(path);
}

static long sc_rename(struct syscall_regs *r)
{
    char oldpath[256];
    char newpath[256];

    if (copy_string_from_user(oldpath, arg0(r), sizeof(oldpath)) < 0)
        return -EFAULT;
    if (copy_string_from_user(newpath, arg1(r), sizeof(newpath)) < 0)
        return -EFAULT;
    return vfs_rename(oldpath, newpath);
}

/* mkdirat(2)/unlinkat(2)/renameat(2): the dirfd-relative mutating forms.
 * unlinkat honours AT_REMOVEDIR (rmdir) when set. */
static long sc_mkdirat(struct syscall_regs *r)
{
    char path[256];
    int dirfd = (int)(s32)arg0(r);
    u32 mode = (u32)arg2(r);
    struct vfs_dentry *base;
    long rc;

    if (copy_string_from_user(path, arg1(r), sizeof(path)) < 0)
        return -EFAULT;
    rc = vfs_dirfd_base(dirfd, &base);
    if (rc < 0)
        return rc;
    rc = vfs_mkdir_base(base, path, mode & 07777);
    vfs_dentry_put(base);
    return rc;
}

static long sc_unlinkat(struct syscall_regs *r)
{
    char path[256];
    int dirfd = (int)(s32)arg0(r);
    u32 flags = (u32)arg2(r);
    struct vfs_dentry *base;
    long rc;

    if (flags & ~AT_REMOVEDIR)
        return -EINVAL;
    if (copy_string_from_user(path, arg1(r), sizeof(path)) < 0)
        return -EFAULT;
    rc = vfs_dirfd_base(dirfd, &base);
    if (rc < 0)
        return rc;
    rc = (flags & AT_REMOVEDIR) ? vfs_rmdir_base(base, path)
                                : vfs_unlink_base(base, path);
    vfs_dentry_put(base);
    return rc;
}

static long sc_renameat(struct syscall_regs *r)
{
    char oldpath[256];
    char newpath[256];
    int odirfd = (int)(s32)arg0(r);
    int ndirfd = (int)(s32)arg2(r);
    struct vfs_dentry *obase, *nbase;
    long rc;

    if (copy_string_from_user(oldpath, arg1(r), sizeof(oldpath)) < 0)
        return -EFAULT;
    if (copy_string_from_user(newpath, arg3(r), sizeof(newpath)) < 0)
        return -EFAULT;
    rc = vfs_dirfd_base(odirfd, &obase);
    if (rc < 0)
        return rc;
    rc = vfs_dirfd_base(ndirfd, &nbase);
    if (rc < 0) {
        vfs_dentry_put(obase);
        return rc;
    }
    rc = vfs_rename_base(obase, nbase, oldpath, newpath);
    vfs_dentry_put(nbase);
    vfs_dentry_put(obase);
    return rc;
}

static long sc_symlink(struct syscall_regs *r)
{
    char target[VFS_PATH_MAX];
    char linkpath[256];

    if (copy_string_from_user(target, arg0(r), sizeof(target)) < 0)
        return -EFAULT;
    if (copy_string_from_user(linkpath, arg1(r), sizeof(linkpath)) < 0)
        return -EFAULT;
    return vfs_symlink(target, linkpath);
}

static long sc_link(struct syscall_regs *r)
{
    char oldpath[256];
    char newpath[256];

    if (copy_string_from_user(oldpath, arg0(r), sizeof(oldpath)) < 0)
        return -EFAULT;
    if (copy_string_from_user(newpath, arg1(r), sizeof(newpath)) < 0)
        return -EFAULT;
    return vfs_link(oldpath, newpath);
}

static long sc_readlink(struct syscall_regs *r)
{
    char path[256];
    size_t size = (size_t)arg2(r);
    char buf[VFS_PATH_MAX];
    int rc;

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    if (size > sizeof(buf))
        return -EINVAL;
    rc = vfs_readlink(path, buf, size);
    if (rc < 0)
        return rc;
    /* readlink returns the byte count written into the user buffer: the
     * link contents without a terminator. */
    if (copy_to_user(arg1(r), buf, (size_t)rc) < 0)
        return -EFAULT;
    return rc;
}

static long sc_chmod(struct syscall_regs *r)
{
    char path[256];
    u32 mode = (u32)arg1(r);

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    return vfs_setattr_path(path, mode & 07777, 0xffffffffu, 0xffffffffu);
}

static long sc_chown(struct syscall_regs *r)
{
    char path[256];
    u32 uid = (u32)arg1(r);
    u32 gid = (u32)arg2(r);

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    return vfs_setattr_path(path, 0xffffffffu, uid, gid);
}

static long sc_truncate(struct syscall_regs *r)
{
    char path[256];
    s64 len = (s64)arg1(r);

    if (copy_string_from_user(path, arg0(r), sizeof(path)) < 0)
        return -EFAULT;
    if (len < 0)
        return -EINVAL;
    return vfs_truncate_path(path, (u64)len);
}

static long sc_ftruncate(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    s64 len = (s64)arg1(r);
    struct file *f;
    struct vfs_inode *in;
    long rc;

    if (len < 0)
        return -EINVAL;
    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    in = vfs_file_inode(f);
    if (!vfs_file_is_fs(f) || (in->mode & VFS_IFMT) != VFS_IFREG ||
        (f->f_flags & O_ACCMODE) == O_RDONLY)
        rc = -EINVAL;
    else
        rc = vfs_truncate_inode(in, (u64)len);
    file_put(f);
    return rc;
}

/* fsync(2) and fdatasync(2). FrFS writes through to the drive, so both come down
 * to flushing the drive's cache and there is no metadata to leave out. */
static long sc_fsync(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    long rc;

    if (!f)
        return -EBADF;
    rc = vfs_file_is_fs(f) ? vfs_fsync_inode(vfs_file_inode(f)) : -EINVAL;
    file_put(f);
    return rc;
}

static long sc_sync(struct syscall_regs *r)
{
    (void)r;
    vfs_sync();
    return 0;
}

/* fchmod(2)/fchown(2): setattr on an open descriptor's inode. The (u32)-1
 * sentinel means "leave unchanged", matching vfs_setattr_path. */
static long sc_fchmod(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u32 mode = (u32)arg1(r);
    struct file *f;
    struct vfs_inode *in;
    long rc;

    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    in = vfs_file_inode(f);
    if (!vfs_file_is_fs(f))
        rc = -EINVAL;
    else
        rc = vfs_setattr_inode(in, mode & 07777, (u32)-1, (u32)-1);
    file_put(f);
    return rc;
}

static long sc_fchown(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    u32 uid = (u32)arg1(r);
    u32 gid = (u32)arg2(r);
    struct file *f;
    struct vfs_inode *in;
    long rc;

    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    in = vfs_file_inode(f);
    if (!vfs_file_is_fs(f))
        rc = -EINVAL;
    else
        rc = vfs_setattr_inode(in, (u32)-1, uid, gid);
    file_put(f);
    return rc;
}

/* fchdir(2): change the working directory to the directory an open fd refers
 * to. */
static long sc_fchdir(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    struct file *f;
    struct vfs_dentry *d;
    long rc;

    if (!t)
        return -ESRCH;
    f = fd_get(t, fd);
    if (!f)
        return -EBADF;
    if (!vfs_file_is_fs(f) || !f->dentry) {
        file_put(f);
        return -EBADF;
    }
    d = vfs_dentry_get(f->dentry);
    file_put(f);
    rc = vfs_set_cwd_dentry(d);
    return rc;
}

static long sc_fcntl(struct syscall_regs *r)
{
    struct task *t = caller();
    int fd = (int)(s32)arg0(r);
    int cmd = (int)(s32)arg1(r);
    long arg = (long)(s32)arg2(r);
    struct file *f;
    long rc;

    if (cmd == F_DUPFD || cmd == F_DUPFD_CLOEXEC) {
        if (arg < 0 || arg >= TASK_MAX_FDS)
            return -EINVAL;
        return fd_dup_min(t, fd, (int)arg, cmd == F_DUPFD_CLOEXEC);
    }

    if (cmd == F_GETFD || cmd == F_SETFD) {
        u8 flags;
        if (cmd == F_GETFD) {
            rc = fd_get_flags(t, fd, &flags);
            return rc < 0 ? rc : (flags & FD_CLOEXEC);
        }
        rc = fd_get_flags(t, fd, &flags);
        if (rc < 0)
            return rc;
        flags = (u8)((flags & ~FD_CLOEXEC) | ((u8)arg & FD_CLOEXEC));
        return fd_set_flags(t, fd, flags);
    }

    f = fd_get(t, fd);
    if (!f)
        return -EBADF;

    switch (cmd) {
    case F_GETFL:
        rc = (long)__atomic_load_n(&f->f_flags, __ATOMIC_ACQUIRE);
        break;
    case F_SETFL: {
        u32 old_flags = __atomic_load_n(&f->f_flags, __ATOMIC_RELAXED);
        u32 new_flags;

        do {
            new_flags = (old_flags & ~O_NONBLOCK) | ((u32)arg & O_NONBLOCK);
        } while (!__atomic_compare_exchange_n(&f->f_flags, &old_flags,
                         new_flags, false, __ATOMIC_RELEASE,
                         __ATOMIC_RELAXED));
        rc = 0;
        break;
    }
    default:
        rc = -EINVAL;
        break;
    }

    file_put(f);
    return rc;
}

static long sc_dup3(struct syscall_regs *r)
{
    struct task *t = caller();
    int oldfd = (int)(s32)arg0(r);
    int newfd = (int)(s32)arg1(r);
    u64 flags = arg2(r);

    if (flags & ~(u64)O_CLOEXEC)
        return -EINVAL;
    return fd_dup_to(t, oldfd, newfd, (flags & O_CLOEXEC) != 0);
}

static long sc_ioctl(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    long rc;

    if (!f)
        return -EBADF;
    if (!f->ops || !f->ops->ioctl)
        rc = -ENOTTY;
    else
        rc = f->ops->ioctl(f, (unsigned long)arg1(r), (void *)arg2(r));
    file_put(f);
    return rc;
}

static long sc_getdents(struct syscall_regs *r)
{
    struct file *f = fd_get(caller(), (int)(s32)arg0(r));
    u64 user = arg1(r);
    size_t count = (size_t)arg2(r);
    u8 buf[512];
    long total = 0;

    if (!f)
        return -EBADF;
    if (!f->ops || !f->ops->readdir) {
        file_put(f);
        return -ENOTDIR;
    }

    spinlock_acquire(&f->pos_lock);
    while ((size_t)total < count) {
        struct kdirent *de = (struct kdirent *)buf;
        u64 saved = f->f_pos;
        int ret = f->ops->readdir(f, de, sizeof(buf));

        if (ret < 0) {
            f->f_pos = saved;
            total = total ? total : ret;
            break;
        }
        if (ret == 0)
            break;
        if (de->d_reclen == 0 || de->d_reclen > sizeof(buf)) {
            total = total ? total : -EIO;
            break;
        }
        if ((size_t)total + de->d_reclen > count) {
            f->f_pos = saved;
            break;
        }
        if (copy_to_user(user + (u64)total, buf, de->d_reclen) < 0) {
            f->f_pos = saved;
            total = total ? total : -EFAULT;
            break;
        }
        total += de->d_reclen;
    }

    spinlock_release(&f->pos_lock);
    file_put(f);
    return total;
}

static long sc_dup(struct syscall_regs *r)
{
    struct task *t = caller();

    return fd_dup_min(t, (int)(s32)arg0(r), 0, false);
}

/* ------------------------------------------------------------- pipes ------- */

#define PIPE_CAPACITY 65536

/* A write of up to this many bytes is not mixed with another writer's. */
#define PIPE_BUF 4096

/*
 * An anonymous pipe. One ring buffer, one lock, and at most one waiter per
 * direction.
 *
 * The single-waiter limit is a real deviation from POSIX, which allows any
 * number of blocked readers. It is a deviation in the safe direction: with
 * several writers the second and subsequent wakeups come from the writer that
 * filled the buffer rather than from a waiter list, so nothing is lost but
 * fairness between equally-blocked readers. A general waiter queue is a
 * change confined to this file.
 */
struct pipe {
    spinlock_t lock;
    u8 *buf;
    u32 head;
    u32 tail;
    u32 count;
    refcount_t refs;
    struct list_head read_waiters;
    struct list_head write_waiters;
    bool read_closed;
    bool write_closed;
};

#define PIPE_WAIT_READ  1
#define PIPE_WAIT_WRITE 2

static struct pipe *pipe_alloc(void)
{
    struct pipe *p = kmalloc_zeroed(sizeof(*p));

    if (!p)
        return NULL;
    p->buf = kmalloc(PIPE_CAPACITY);
    if (!p->buf) {
        kfree(p, sizeof(*p));
        return NULL;
    }
    spinlock_init(&p->lock);
    list_init(&p->read_waiters);
    list_init(&p->write_waiters);
    refcount_set(&p->refs, 2);    /* two ends */
    return p;
}

static void pipe_get(struct pipe *p)
{
    refcount_inc(&p->refs);
}

static void pipe_put(struct pipe *p)
{
    if (!refcount_dec_and_test(&p->refs))
        return;
    kfree(p->buf, PIPE_CAPACITY);
    kfree(p, sizeof(*p));
}

static void pipe_cancel_task(struct task *task);

/*
 * Sleep until the pipe can be read, or has room for `need` bytes, or the other
 * end closes, or a signal arrives. Returns early for any wakeup: the caller
 * checks for signals and looks at the pipe again.
 *
 * The condition is rechecked under pipe->lock, which closes the window between
 * noticing an empty or full pipe and joining its wait queue. Lock order is
 * task->pipe_wait_lock -> pipe->lock.
 */
static void pipe_wait_current(struct pipe *p, struct task *task, bool reader,
                              size_t need)
{
    bool blocked;

    spinlock_acquire(&task->pipe_wait_lock);
    spinlock_acquire(&p->lock);
    blocked = reader ? (p->count == 0 && !p->write_closed)
                     : (PIPE_CAPACITY - p->count < need && !p->read_closed);

    if (blocked && !signal_has_unblocked_action(task)) {
        pipe_get(p);
        task_get(task);
        task->pipe_wait_pipe = p;
        task->pipe_wait_kind = reader ? PIPE_WAIT_READ : PIPE_WAIT_WRITE;
        list_add_tail(&task->pipe_wait_node,
                      reader ? &p->read_waiters : &p->write_waiters);
        sched_prepare_block_current();
    } else {
        blocked = false;
    }

    spinlock_release(&p->lock);
    spinlock_release(&task->pipe_wait_lock);

    if (blocked) {
        schedule();
        /* Something other than the pipe may have woken the task. */
        pipe_cancel_task(task);
    }
}

/*
 * Wake every registered waiter after dropping pipe->lock before taking a
 * task's wait lock. The temporary task reference is acquired while the node
 * is still protected by pipe->lock; cancellation can then safely race with
 * this hand-off without freeing the task out from under the waker.
 */
static void pipe_wake_waiters(struct pipe *p, bool readers)
{
    struct list_head *head = readers ? &p->read_waiters : &p->write_waiters;
    u8 kind = readers ? PIPE_WAIT_READ : PIPE_WAIT_WRITE;

    for (;;) {
        struct task *task;

        spinlock_acquire(&p->lock);
        if (list_empty(head)) {
            spinlock_release(&p->lock);
            return;
        }

        task = list_entry(head->next, struct task, pipe_wait_node);
        task_get(task);             /* temporary reference for this hand-off */
        list_del_init(&task->pipe_wait_node);
        spinlock_release(&p->lock);

        spinlock_acquire(&task->pipe_wait_lock);
        if (task->pipe_wait_pipe == p && task->pipe_wait_kind == kind) {
            bool wake = !__atomic_load_n(&task->detached, __ATOMIC_ACQUIRE);

            task->pipe_wait_pipe = NULL;
            task->pipe_wait_kind = 0;
            spinlock_release(&task->pipe_wait_lock);

            pipe_put(p);            /* release the queue's pipe reference */
            task_put(task);         /* release the queue's task reference */
            if (wake)
                sched_wake(task);
        } else {
            spinlock_release(&task->pipe_wait_lock);
        }

        task_put(task);             /* release the temporary hand-off ref */
    }
}

/* Take a task that something else woke off a pipe's queue. The queue's references are
 * owned by whichever side clears pipe_wait_pipe first: wake or cancellation. */
static void pipe_cancel_task(struct task *task)
{
    struct pipe *p;

    if (!task)
        return;

    spinlock_acquire(&task->pipe_wait_lock);
    p = task->pipe_wait_pipe;
    if (!p) {
        spinlock_release(&task->pipe_wait_lock);
        return;
    }

    spinlock_acquire(&p->lock);
    if (task->pipe_wait_node.next != &task->pipe_wait_node)
        list_del_init(&task->pipe_wait_node);
    task->pipe_wait_pipe = NULL;
    task->pipe_wait_kind = 0;
    spinlock_release(&p->lock);
    spinlock_release(&task->pipe_wait_lock);

    pipe_put(p);                    /* release queue's pipe reference */
    task_put(task);                 /* release queue's task reference */
}

static ssize_t pipe_read_op(struct file *f, void *buf, size_t count)
{
    struct pipe *p = f->private;
    struct task *self = caller();
    bool nonblock = (f->f_flags & O_NONBLOCK) != 0;

    if (count == 0)
        return 0;

    for (;;) {
        size_t avail;

        spinlock_acquire(&p->lock);
        if (p->count) {
            avail = p->count;
            if (avail > count)
                avail = count;
            for (size_t i = 0; i < avail; i++) {
                ((u8 *)buf)[i] = p->buf[p->head];
                p->head = (p->head + 1) % PIPE_CAPACITY;
            }
            p->count -= (u32)avail;
            spinlock_release(&p->lock);
            pipe_wake_waiters(p, false);
            return (ssize_t)avail;
        }
        if (p->write_closed) {
            spinlock_release(&p->lock);
            return 0;
        }
        if (nonblock) {
            spinlock_release(&p->lock);
            return -EAGAIN;
        }
        spinlock_release(&p->lock);
        if (signal_interrupted())
            return -ERESTARTSYS;
        pipe_wait_current(p, self, true, 0);
    }
}

/* file_io() passes at most PIPE_BUF bytes at a time, and each such piece is
 * written whole or not at all. */
_Static_assert(IO_CHUNK <= PIPE_BUF, "a write chunk must fit in PIPE_BUF");

static ssize_t pipe_write_op(struct file *f, const void *buf, size_t count)
{
    struct pipe *p = f->private;
    struct task *self = caller();
    bool nonblock = (f->f_flags & O_NONBLOCK) != 0;

    if (count == 0)
        return 0;

    for (;;) {
        spinlock_acquire(&p->lock);
        if (p->read_closed) {
            spinlock_release(&p->lock);
            signal_send(self, SIGPIPE);
            return -EPIPE;
        }
        if (PIPE_CAPACITY - p->count >= count) {
            for (size_t i = 0; i < count; i++) {
                p->buf[p->tail] = ((const u8 *)buf)[i];
                p->tail = (p->tail + 1) % PIPE_CAPACITY;
            }
            p->count += (u32)count;
            spinlock_release(&p->lock);
            pipe_wake_waiters(p, true);
            return (ssize_t)count;
        }
        spinlock_release(&p->lock);
        if (nonblock)
            return -EAGAIN;
        if (signal_interrupted())
            return -ERESTARTSYS;
        pipe_wait_current(p, self, false, count);
    }
}

static u16 pipe_poll_op(struct file *f, u16 events)
{
    struct pipe *p = f->private;
    u16 revents = 0;

    spinlock_acquire(&p->lock);
    if (f->f_flags & O_WRONLY) {
        if ((events & POLLOUT) && PIPE_CAPACITY - p->count >= PIPE_BUF)
            revents |= POLLOUT;
        if (p->read_closed)
            revents |= POLLERR | POLLHUP;
    } else {
        if ((events & POLLIN) && p->count > 0)
            revents |= POLLIN;
        if (p->write_closed)
            revents |= POLLHUP;
    }
    spinlock_release(&p->lock);
    return revents;
}

static int pipe_release(struct file *f)
{
    struct pipe *p = f->private;

    if (!p)
        return 0;

    spinlock_acquire(&p->lock);
    if (f->f_flags & O_WRONLY)
        p->write_closed = true;
    else
        p->read_closed = true;
    spinlock_release(&p->lock);

    pipe_wake_waiters(p, true);
    pipe_wake_waiters(p, false);

    pipe_put(p);
    f->private = NULL;
    return 0;
}

static const struct file_ops pipe_ops = {
    .read = pipe_read_op,
    .write = pipe_write_op,
    .ioctl = NULL,
    .poll = pipe_poll_op,
    .release = pipe_release,
};

/* ------------------------------------------------------------ eventfd ------ */

/* eventfd(2): a u64 counter exposed as a file. Reading drains it (all of it,
 * or one in EFD_SEMAPHORE mode); writing adds to it. It exists to be polled
 * and epoll-ed like a pipe, without the pipe's byte semantics. */

#define EVENTFD_MAX (0xFFFFFFFFFFFFFFFEULL)

struct eventfd {
    spinlock_t lock;
    u64 count;
    bool semaphore;
};

static struct eventfd *eventfd_alloc(bool semaphore)
{
    struct eventfd *ef = kmalloc_zeroed(sizeof(*ef));

    if (!ef)
        return NULL;
    spinlock_init(&ef->lock);
    ef->semaphore = semaphore;
    return ef;
}

static ssize_t eventfd_read_op(struct file *f, void *buf, size_t count)
{
    struct eventfd *ef = f->private;
    bool nonblock = (f->f_flags & O_NONBLOCK) != 0;
    u64 out;

    if (count < sizeof(out))
        return -EINVAL;

    for (;;) {
        spinlock_acquire(&ef->lock);
        if (ef->count) {
            if (ef->semaphore) {
                ef->count--;
                out = 1;
            } else {
                out = ef->count;
                ef->count = 0;
            }
            spinlock_release(&ef->lock);
            /* file_io passes a kernel bounce buffer; the user copy happens
             * above in the dispatcher. */
            memcpy(buf, &out, sizeof(out));
            return (ssize_t)sizeof(out);
        }
        spinlock_release(&ef->lock);
        if (nonblock)
            return -EAGAIN;
        if (signal_interrupted())
            return -ERESTARTSYS;
        sched_sleep_ns(5000000ULL);
    }
}

static ssize_t eventfd_write_op(struct file *f, const void *buf, size_t count)
{
    struct eventfd *ef = f->private;
    bool nonblock = (f->f_flags & O_NONBLOCK) != 0;
    u64 in;

    if (count < sizeof(in))
        return -EINVAL;
    memcpy(&in, buf, sizeof(in));   /* kernel bounce buffer, not user memory */
    if (in == EVENTFD_MAX)
        return -EINVAL;

    for (;;) {
        spinlock_acquire(&ef->lock);
        if (ef->count <= EVENTFD_MAX - in) {
            ef->count += in;
            spinlock_release(&ef->lock);
            return (ssize_t)sizeof(in);
        }
        spinlock_release(&ef->lock);
        if (nonblock)
            return -EAGAIN;
        if (signal_interrupted())
            return -ERESTARTSYS;
        sched_sleep_ns(5000000ULL);
    }
}

static u16 eventfd_poll_op(struct file *f, u16 events)
{
    struct eventfd *ef = f->private;
    u16 revents = 0;

    spinlock_acquire(&ef->lock);
    if ((events & POLLIN) && ef->count > 0)
        revents |= POLLIN;
    if ((events & POLLOUT) && ef->count < EVENTFD_MAX)
        revents |= POLLOUT;
    spinlock_release(&ef->lock);
    return revents;
}

static int eventfd_release(struct file *f)
{
    struct eventfd *ef = f->private;

    f->private = NULL;
    if (ef)
        kfree(ef, sizeof(*ef));
    return 0;
}

static const struct file_ops eventfd_ops = {
    .read = eventfd_read_op,
    .write = eventfd_write_op,
    .poll = eventfd_poll_op,
    .release = eventfd_release,
};

static long sc_eventfd2(struct syscall_regs *r)
{
    u32 flags = (u32)arg0(r);
    struct eventfd *ef;
    struct file *f;
    int fd;

    if (flags & ~(EFD_SEMAPHORE | EFD_CLOEXEC | EFD_NONBLOCK))
        return -EINVAL;
    ef = eventfd_alloc((flags & EFD_SEMAPHORE) != 0);
    if (!ef)
        return -ENOMEM;
    /* eventfd is a read-write object: give the file O_RDWR so file_read and
     * file_write both accept it (a plain 0 flag would read as O_RDONLY and
     * write would be rejected as EBADF). */
    f = file_alloc(&eventfd_ops, ef,
                   O_RDWR | (flags & (EFD_CLOEXEC | EFD_NONBLOCK)));
    if (!f) {
        kfree(ef, sizeof(*ef));
        return -ENOMEM;
    }
    fd = fd_install(caller(), f);
    if (fd < 0) {
        file_put(f);
        return fd;
    }
    return fd;
}

/* -------------------------------------------------------------- poll -------- */

#define POLL_MAX_FDS 1024

/* The readiness of one descriptor, shared by poll/select/ppoll/epoll_wait.
 * Returns the interesting POLL* revents for `events`. A descriptor that does
 * not exist is reported through POLLNVAL. */
static u16 poll_fd_revents(struct task *t, int fd, u16 events)
{
    struct file *f;
    u16 revents;

    if (fd < 0)
        return 0;
    f = fd_get(t, fd);
    if (!f)
        return POLLNVAL;
    if (f->ops && f->ops->poll)
        revents = f->ops->poll(f, events);
    else
        revents = events & (POLLIN | POLLOUT);
    file_put(f);
    return revents & (events | POLLERR | POLLHUP | POLLNVAL);
}

/* Sleep in 5 ms slices. Returns 1 once `deadline` (0 means forever) is
 * reached; -EINTR if a signal needs handling; 0 after sleeping a slice so
 * the caller re-checks readiness. */
static int poll_maybe_sleep(u64 deadline, u64 *now_out)
{
    u64 now = ktime_mono_ns();
    u64 slice = 5000000ULL;                 /* 5 ms */

    if (signal_interrupted())
        return -EINTR;
    if (deadline && now >= deadline)
        return 1;
    if (deadline && now + slice > deadline)
        slice = deadline - now;
    sched_sleep_ns(slice);
    if (now_out)
        *now_out = ktime_mono_ns();
    return 0;
}

/*
 * poll(2). Readiness is asked of each file's ops->poll hook; a file without
 * one is always ready in both directions, which is the right answer for a
 * plain file and the only honest one for a descriptor this kernel cannot
 * inspect.
 *
 * With no descriptor ready the caller sleeps in short slices and rechecks.
 * A wakeup on readiness would need every driver to signal a poll waiter; the
 * slice costs a little latency and no correctness, and the timeout is honoured
 * on a monotonic deadline either way.
 */
static long sc_poll(struct syscall_regs *r)
{
    struct task *t = caller();
    struct pollfd *fds;
    u64 ufds = arg0(r);
    s64 nfds = (s64)arg1(r);
    s64 timeout = (s64)arg2(r);
    u64 bytes;
    u64 deadline = 0;

    if (!t)
        return -ESRCH;
    if (nfds < 0 || nfds > POLL_MAX_FDS)
        return -EINVAL;
    if (nfds == 0)
        return 0;

    bytes = (u64)nfds * sizeof(struct pollfd);
    fds = kmalloc(bytes);
    if (!fds)
        return -ENOMEM;
    if (copy_from_user(fds, ufds, bytes) < 0) {
        kfree(fds, bytes);
        return -EFAULT;
    }

    if (timeout > 0)
        deadline = ktime_mono_ns() + (u64)timeout * 1000000ULL;

    for (;;) {
        long ready = 0;
        int waitrc;

        for (s64 i = 0; i < nfds; i++) {
            fds[i].revents = poll_fd_revents(t, fds[i].fd, fds[i].events);
            if (fds[i].revents)
                ready++;
        }

        if (ready || timeout == 0) {
            if (copy_to_user(ufds, fds, bytes) < 0) {
                kfree(fds, bytes);
                return -EFAULT;
            }
            kfree(fds, bytes);
            return ready;
        }
        waitrc = poll_maybe_sleep(deadline, NULL);
        if (waitrc == 1) {
            if (copy_to_user(ufds, fds, bytes) < 0) {
                kfree(fds, bytes);
                return -EFAULT;
            }
            kfree(fds, bytes);
            return 0;
        }
        if (waitrc < 0) {
            if (copy_to_user(ufds, fds, bytes) < 0) {
                kfree(fds, bytes);
                return -EFAULT;
            }
            kfree(fds, bytes);
            return -EINTR;
        }
    }
}

/* select(2): nfds is the highest fd to consider + 1. The three sets are
 * in/out: on return only the descriptors that were ready stay set. A null
 * timeout blocks forever, a zero one probes. */
static long sc_select(struct syscall_regs *r)
{
    struct task *t = caller();
    s64 nfds = (s64)arg0(r);
    u64 u_rfds = arg1(r);
    u64 u_wfds = arg2(r);
    u64 u_xfds = arg3(r);
    u64 u_timeout = arg4(r);
    fd_set rfds, wfds, xfds;
    struct pollfd *fds;
    s64 timeout = -1;
    u64 deadline = 0;
    long rc = 0;
    bool have_r = false, have_w = false, have_x = false;

    if (!t)
        return -ESRCH;
    if (nfds < 0 || nfds > POLL_MAX_FDS)
        return -EINVAL;
    if (nfds == 0)
        return 0;

    if (u_timeout) {
        struct timeval tv;

        if (copy_from_user(&tv, u_timeout, sizeof(tv)) < 0)
            return -EFAULT;
        if (tv.tv_sec < 0 || tv.tv_usec < 0)
            return -EINVAL;
        timeout = tv.tv_sec * 1000LL + (tv.tv_usec + 999) / 1000;
        if (timeout < 0)
            return -EINVAL;
    }
    if (timeout >= 0)
        deadline = ktime_mono_ns() + (u64)timeout * 1000000ULL;

    if (u_rfds) {
        if (copy_from_user(&rfds, u_rfds, sizeof(fd_set)) < 0)
            return -EFAULT;
        have_r = true;
    }
    if (u_wfds) {
        if (copy_from_user(&wfds, u_wfds, sizeof(fd_set)) < 0)
            return -EFAULT;
        have_w = true;
    }
    if (u_xfds) {
        if (copy_from_user(&xfds, u_xfds, sizeof(fd_set)) < 0)
            return -EFAULT;
        have_x = true;
    }

    /* Materialise the bitmap sets as pollfds. */
    fds = kmalloc((size_t)nfds * sizeof(*fds));
    if (!fds)
        return -ENOMEM;
    for (s64 i = 0; i < nfds; i++) {
        u16 events = 0;

        if (have_r && FD_ISSET(i, &rfds))
            events |= POLLIN;
        if (have_w && FD_ISSET(i, &wfds))
            events |= POLLOUT;
        if (have_x && FD_ISSET(i, &xfds))
            events |= POLLPRI;
        fds[i].fd = events ? (int)i : -1;
        fds[i].events = events;
        fds[i].revents = 0;
    }

    for (;;) {
        long ready = 0;
        int waitrc;

        for (s64 i = 0; i < nfds; i++) {
            if (fds[i].fd < 0)
                continue;
            fds[i].revents = poll_fd_revents(t, fds[i].fd, fds[i].events);
            if (fds[i].revents)
                ready++;
        }

        if (ready || timeout == 0) {
            rc = ready;
            break;
        }
        waitrc = poll_maybe_sleep(deadline, NULL);
        if (waitrc == 1) {
            rc = 0;
            break;
        }
        if (waitrc < 0) {
            rc = -EINTR;
            break;
        }
    }

    /* Fold revents back into the bitsets, clearing the unready bits. */
    if (have_r)
        FD_ZERO(&rfds);
    if (have_w)
        FD_ZERO(&wfds);
    if (have_x)
        FD_ZERO(&xfds);
    for (s64 i = 0; i < nfds; i++) {
        long fd = fds[i].fd;

        if (fd < 0)
            continue;
        if (have_r && (fds[i].revents & (POLLIN | POLLERR | POLLHUP | POLLNVAL)))
            FD_SET(fd, &rfds);
        if (have_w && (fds[i].revents & (POLLOUT | POLLERR | POLLHUP | POLLNVAL)))
            FD_SET(fd, &wfds);
        if (have_x && (fds[i].revents & POLLPRI))
            FD_SET(fd, &xfds);
    }
    kfree(fds, (size_t)nfds * sizeof(struct pollfd));

    if (rc >= 0) {
        if (have_r && copy_to_user(u_rfds, &rfds, sizeof(fd_set)) < 0)
            return -EFAULT;
        if (have_w && copy_to_user(u_wfds, &wfds, sizeof(fd_set)) < 0)
            return -EFAULT;
        if (have_x && copy_to_user(u_xfds, &xfds, sizeof(fd_set)) < 0)
            return -EFAULT;
    }
    return rc;
}

/* ppoll(2): like poll, but with a signal mask applied during the wait and a
 * timespec timeout. SIG_SETMASK semantics: the waiting mask is the given one;
 * the previous mask is restored before returning. */
static long sc_ppoll(struct syscall_regs *r)
{
    struct task *t = caller();
    struct pollfd *fds;
    u64 ufds = arg0(r);
    s64 nfds = (s64)arg1(r);
    u64 u_timespec = arg2(r);
    u64 u_sigmask = arg3(r);
    u64 sigsetsize = arg4(r);
    u64 saved_mask = 0;
    bool mask_set = false;
    u64 deadline = 0;
    u64 bytes;
    long rc = 0;

    if (!t)
        return -ESRCH;
    if (nfds < 0 || nfds > POLL_MAX_FDS)
        return -EINVAL;
    if (nfds == 0)
        return 0;
    if (u_timespec) {
        struct timespec ts;

        if (copy_from_user(&ts, u_timespec, sizeof(ts)) < 0)
            return -EFAULT;
        if (ts.tv_sec < 0 || ts.tv_nsec < 0 || ts.tv_nsec > 999999999LL)
            return -EINVAL;
        deadline = ktime_mono_ns() + (u64)ts.tv_sec * 1000000000ULL +
                   (u64)ts.tv_nsec;
    }

    bytes = (u64)nfds * sizeof(struct pollfd);
    fds = kmalloc(bytes);
    if (!fds)
        return -ENOMEM;
    if (copy_from_user(fds, ufds, bytes) < 0) {
        kfree(fds, bytes);
        return -EFAULT;
    }

    if (u_sigmask) {
        u64 new_mask;

        if (sigsetsize != sizeof(sigset_t)) {
            kfree(fds, bytes);
            return -EINVAL;
        }
        if (copy_from_user(&new_mask, u_sigmask, sizeof(new_mask)) < 0) {
            kfree(fds, bytes);
            return -EFAULT;
        }
        saved_mask = t->sig_mask;
        t->sig_mask = new_mask & ~SIG_UNBLOCKABLE;
        mask_set = true;
    }

    for (;;) {
        long ready = 0;
        int waitrc;

        for (s64 i = 0; i < nfds; i++) {
            fds[i].revents = poll_fd_revents(t, fds[i].fd, fds[i].events);
            if (fds[i].revents)
                ready++;
        }

        if (ready || (u_timespec && deadline <= ktime_mono_ns())) {
            rc = ready;
            break;
        }
        waitrc = poll_maybe_sleep(deadline, NULL);
        if (waitrc == 1) {
            rc = 0;
            break;
        }
        if (waitrc < 0) {
            rc = -EINTR;
            break;
        }
    }

    if (mask_set)
        t->sig_mask = saved_mask;

    if (rc >= 0) {
        if (copy_to_user(ufds, fds, bytes) < 0)
            rc = -EFAULT;
    }
    kfree(fds, bytes);
    return rc;
}

/* -------------------------------------------------------------- epoll -------- */

#define EPOLL_MAX 1024

/* A persistent interest entry on one descriptor. */
struct epoll_item {
    struct list_head list;
    int fd;
    u32 events;      /* requested POLL* bits */
    u64 data;        /* the caller's opaque value */
};

/* One epoll instance, owned by the descriptor epoll_create1 returns. */
struct epoll_inst {
    spinlock_t lock;
    struct list_head items;
    u32 num_items;
};

static int epoll_release(struct file *f)
{
    struct epoll_inst *ep = f->private;
    struct epoll_item *it, *tmp;

    f->private = NULL;
    if (!ep)
        return 0;
    list_for_each_entry_safe(it, tmp, &ep->items, list) {
        list_del_init(&it->list);
        kfree(it, sizeof(*it));
    }
    kfree(ep, sizeof(*ep));
    return 0;
}

static const struct file_ops epoll_file_ops = {
    .release = epoll_release,
};

static struct epoll_inst *epoll_find(struct file *f)
{
    return f && f->ops == &epoll_file_ops ? f->private : NULL;
}

static struct epoll_item *epoll_find_fd(struct epoll_inst *ep, int fd)
{
    struct epoll_item *it;

    list_for_each_entry(it, &ep->items, list)
        if (it->fd == fd)
            return it;
    return NULL;
}

static long sc_epoll_create1(struct syscall_regs *r)
{
    struct epoll_inst *ep;
    struct file *f;
    u32 flags = (u32)arg0(r);
    int fd;

    if (flags & ~(u32)O_CLOEXEC)
        return -EINVAL;
    ep = kmalloc_zeroed(sizeof(*ep));
    if (!ep)
        return -ENOMEM;
    spinlock_init(&ep->lock);
    list_init(&ep->items);

    f = file_alloc(&epoll_file_ops, ep, flags & O_CLOEXEC);
    if (!f) {
        kfree(ep, sizeof(*ep));
        return -ENOMEM;
    }
    fd = fd_install(caller(), f);
    if (fd < 0) {
        file_put(f);
        return fd;
    }
    return fd;
}

static long sc_epoll_ctl(struct syscall_regs *r)
{
    struct task *t = caller();
    int epfd = (int)(s32)arg0(r);
    int op = (int)(s32)arg1(r);
    int fd = (int)(s32)arg2(r);
    u64 u_event = arg3(r);
    struct file *ef;
    struct epoll_inst *ep;
    struct epoll_event ev;
    struct epoll_item *it, *n;
    u64 flags;
    long rc = 0;

    if (op < EPOLL_CTL_ADD || op > EPOLL_CTL_DEL)
        return -EINVAL;
    if (op != EPOLL_CTL_DEL &&
        copy_from_user(&ev, u_event, sizeof(ev)) < 0)
        return -EFAULT;

    ef = fd_get(t, epfd);
    if (!ef)
        return -EBADF;
    ep = epoll_find(ef);
    if (!ep) {
        file_put(ef);
        return -EINVAL;
    }
    if (fd < 0) {
        file_put(ef);
        return -EBADF;
    }

    flags = spinlock_irqsave(&ep->lock);
    it = epoll_find_fd(ep, fd);

    switch (op) {
    case EPOLL_CTL_ADD:
        if (it) {
            rc = -EEXIST;
            break;
        }
        n = kmalloc(sizeof(*n));
        if (!n) {
            rc = -ENOMEM;
            break;
        }
        n->fd = fd;
        n->events = ev.events & (POLLIN | POLLOUT | POLLPRI);
        n->data = ev.data;
        list_add_tail(&n->list, &ep->items);
        ep->num_items++;
        break;
    case EPOLL_CTL_MOD:
        if (!it) {
            rc = -ENOENT;
            break;
        }
        it->events = ev.events & (POLLIN | POLLOUT | POLLPRI);
        it->data = ev.data;
        break;
    case EPOLL_CTL_DEL:
        if (!it) {
            rc = -ENOENT;
            break;
        }
        list_del_init(&it->list);
        ep->num_items--;
        break;
    }
    spinlock_unlock_irqrestore(&ep->lock, flags);

    if (op == EPOLL_CTL_DEL && !rc && it)
        kfree(it, sizeof(*it));
    file_put(ef);
    return rc;
}

static long sc_epoll_wait(struct syscall_regs *r)
{
    struct task *t = caller();
    int epfd = (int)(s32)arg0(r);
    u64 u_events = arg1(r);
    int maxevents = (int)(s32)arg2(r);
    s64 timeout = (s64)arg3(r);
    struct file *ef;
    struct epoll_inst *ep;
    struct epoll_event *out;
    u64 deadline = 0;
    long rc;

    if (!t)
        return -ESRCH;
    if (maxevents <= 0 || maxevents > EPOLL_MAX)
        return -EINVAL;

    ef = fd_get(t, epfd);
    if (!ef)
        return -EBADF;
    ep = epoll_find(ef);
    if (!ep) {
        file_put(ef);
        return -EINVAL;
    }

    out = kmalloc((size_t)maxevents * sizeof(*out));
    if (!out) {
        file_put(ef);
        return -ENOMEM;
    }
    if (timeout > 0)
        deadline = ktime_mono_ns() + (u64)timeout * 1000000ULL;

    for (;;) {
        struct epoll_item *it;
        long nready = 0;
        int waitrc;

        if (!(timeout == 0 || (deadline && ktime_mono_ns() >= deadline))) {
            spinlock_acquire(&ep->lock);
            list_for_each_entry(it, &ep->items, list) {
                u16 rev;

                rev = poll_fd_revents(t, it->fd, (u16)it->events);
                if (rev) {
                    if (nready >= maxevents)
                        break;
                    out[nready].events = rev;
                    out[nready].data = it->data;
                    nready++;
                }
            }
            spinlock_release(&ep->lock);
        }

        if (nready || timeout == 0 ||
            (deadline && ktime_mono_ns() >= deadline)) {
            rc = nready;
            break;
        }
        waitrc = poll_maybe_sleep(deadline, NULL);
        if (waitrc == 1) {
            rc = 0;
            break;
        }
        if (waitrc < 0) {
            rc = -EINTR;
            break;
        }
    }

    if (rc >= 0) {
        if (rc > 0 &&
            copy_to_user(u_events, out, (size_t)rc * sizeof(*out)) < 0)
            rc = -EFAULT;
    }
    kfree(out, (size_t)maxevents * sizeof(*out));
    file_put(ef);
    return rc;
}

static long sc_pipe(struct syscall_regs *r)
{
    struct task *t = caller();
    struct pipe *p;
    struct file *rf, *wf;
    int rfd, wfd;
    u64 pair;

    if (!t || !t->mm)
        return -ESRCH;
    if (!user_range_ok(t->mm, arg0(r), sizeof(pair)))
        return -EFAULT;

    p = pipe_alloc();
    if (!p)
        return -ENOMEM;

    /*
     * The pipe starts with two references, one per end. A file that was
     * never created still has to give its reference back, and a file that
     * was created gives it back through its release operation, so the
     * two cases are spelled out rather than balanced by an extra
     * pipe_put() that would free the object twice.
     */
    rf = file_alloc(&pipe_ops, p, O_RDONLY);
    wf = file_alloc(&pipe_ops, p, O_WRONLY);
    if (!rf || !wf) {
        if (rf)
            file_put(rf);
        else
            pipe_put(p);
        if (wf)
            file_put(wf);
        else
            pipe_put(p);
        return -ENOMEM;
    }

    rfd = fd_install(t, rf);
    if (rfd < 0) {
        file_put(rf);
        file_put(wf);
        return rfd;
    }
    wfd = fd_install(t, wf);
    if (wfd < 0) {
        fd_close(t, rfd);
        file_put(wf);
        return wfd;
    }

    pair = ((u64)(u32)wfd << 32) | (u32)rfd;
    if (copy_to_user(arg0(r), &pair, sizeof(pair)) < 0) {
        /*
         * Neither descriptor was successfully returned to the caller.
         * Close both ends so a failed pipe()/pipe2() cannot leak pipe
         * references or leave unreachable descriptors in a shared table.
         */
        fd_close(t, rfd);
        fd_close(t, wfd);
        return -EFAULT;
    }
    return 0;
}

static long sc_futex(struct syscall_regs *r)
{
    u64 raw_op = arg1(r);
    u64 op = raw_op & 0x7f;

    if (raw_op & ~(0x7fULL | FUTEX_PRIVATE_FLAG))
        return -ENOSYS;
    if (arg3(r))
        return -ENOSYS;
    if (op == FUTEX_WAIT)
        return futex_wait_user(arg0(r), (u32)arg2(r));
    if (op == FUTEX_WAKE)
        return futex_wake_user(arg0(r), (u32)arg2(r));
    return -ENOSYS;
}

/* --------------------------------------------------------------- audio ----- */

static long sc_audio_write(struct syscall_regs *r)
{
    u64 buf = arg0(r);
    size_t count = (size_t)arg1(r);

    if (!user_range_ok(syscall_user_mm(), buf, count))
        return -EFAULT;
    return audio_write((const void *)buf, count);
}

static long sc_audio_stop(struct syscall_regs *r)
{
    audio_stop();
    return 0;
}

static long sc_audio_set_format(struct syscall_regs *r)
{
    uint32_t rate = (uint32_t)arg0(r);

    if (rate < 4000u || rate > 44100u)
        return -EINVAL;
    audio_set_rate(rate);
    return 0;
}

/* ------------------------------------------------------------ memory ------- */

static long sc_brk(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 want = arg0(r);
    u64 flags;
    long result;

    if (!mm)
        return -ENOMEM;

    flags = spinlock_irqsave(&mm->brk_lock);
    if (want == 0) {
        result = (long)mm->brk;
        goto out;
    }
    if (want > ~(u64)0 - (PAGE_SIZE - 1)) {
        result = (long)mm->brk;
        goto out;
    }

    want = ALIGN_UP(want, PAGE_SIZE);
    if (want < mm->start_brk) {
        result = (long)mm->brk;
        goto out;
    }

    if (want < mm->brk) {
        int rc = mm_remove_vma(mm, (virt_addr_t)want,
                               (virt_addr_t)mm->brk);
        if (rc < 0) {
            result = (long)mm->brk;
            goto out;
        }
        mm->brk = want;
        result = (long)mm->brk;
        goto out;
    }

    if (want - mm->brk > (512ULL << 20)) {
        result = -ENOMEM;
        goto out;
    }

    {
        int rc = mm_add_vma(mm, (virt_addr_t)mm->brk, (virt_addr_t)want,
                            VM_READ | VM_WRITE | VM_USER, VM_ANON);
        if (rc < 0) {
            result = rc;
            goto out;
        }
    }

    mm->brk = want;
    result = (long)mm->brk;

out:
    spinlock_unlock_irqrestore(&mm->brk_lock, flags);
    return result;
}

static long sc_mmap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    /* mmap(addr, len, prot, flags, fd, offset) */
    u64 addr = arg0(r);
    u64 len = arg1(r);
    u64 prot = arg2(r);
    u64 flags = arg3(r);
    virt_addr_t vaddr;
    uint32_t vmprot = VM_USER;
    int rc;

    if (!mm)
        return -ENOMEM;
    if (len == 0 || len > (1ULL << 40))
        return -EINVAL;
    if (prot & ~(u64)(PROT_READ | PROT_WRITE | PROT_EXEC))
        return -EINVAL;
    /* W^X enforcement: reject simultaneous write + execute.
     * JITs must use mprotect to toggle between writable and executable. */
    if ((prot & PROT_WRITE) && (prot & PROT_EXEC))
        return -EINVAL;
    if ((flags & MAP_SHARED) && (flags & MAP_PRIVATE))
        return -EINVAL;
    /* No file descriptor, so only an anonymous mapping is meaningful. A
     * file-backed one would need a filesystem and an offset convention
     * that does not exist yet. */
    if (!(flags & MAP_ANONYMOUS))
        return -ENOSYS;
    UNUSED(arg4(r));

    len = ALIGN_UP(len, PAGE_SIZE);

    if (prot & PROT_READ)
        vmprot |= VM_READ;
    if (prot & PROT_WRITE)
        vmprot |= VM_WRITE;
    if (prot & PROT_EXEC)
        vmprot |= VM_EXEC;

    if (flags & MAP_FIXED) {
        if (addr & (PAGE_SIZE - 1))
            return -EINVAL;
        if (addr + len < addr)
            return -EINVAL;
        vaddr = (virt_addr_t)addr;
        /* MAP_FIXED replaces whatever is there, which is the whole
         * point and also the whole danger. */
        rc = mm_remove_vma(mm, vaddr, vaddr + len);
        if (rc < 0)
            return rc;
    } else {
        vaddr = mm_find_free(mm, len, PAGE_SIZE);
        if (!vaddr)
            return -ENOMEM;
    }

    rc = mm_add_vma(mm, vaddr, vaddr + len, vmprot, VM_ANON);
    if (rc < 0)
        return rc;
    {
        u64 flags = spinlock_irqsave(&mm->lock);
        if (vaddr + len > mm->mmap_next)
            mm->mmap_next = vaddr + len;
        spinlock_unlock_irqrestore(&mm->lock, flags);
    }
    return (long)vaddr;
}

static long sc_munmap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 addr = arg0(r);
    u64 len = arg1(r);
    u64 end;

    if (!mm)
        return -EINVAL;
    if (len == 0 || (addr & (PAGE_SIZE - 1)) ||
        len > ~(u64)0 - (PAGE_SIZE - 1))
        return -EINVAL;
    len = ALIGN_UP(len, PAGE_SIZE);
    if (addr + len < addr)
        return -EINVAL;
    end = addr + len;
    {
        u64 flags = spinlock_irqsave(&mm->lock);
        bool valid = mm_find_vma(mm, (virt_addr_t)addr) != NULL;
        spinlock_unlock_irqrestore(&mm->lock, flags);
        if (!valid)
            return -EINVAL;
    }
    return mm_remove_vma(mm, (virt_addr_t)addr, (virt_addr_t)end);
}

static long sc_mprotect(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 addr = arg0(r);
    u64 len = arg1(r);
    u64 prot = arg2(r);
    uint32_t vmprot = VM_USER;

    if (!mm)
        return -EINVAL;
    if (len == 0 || (addr & (PAGE_SIZE - 1)))
        return -EINVAL;
    if (prot & ~(u64)(PROT_READ | PROT_WRITE | PROT_EXEC))
        return -EINVAL;
    if ((prot & PROT_WRITE) && (prot & PROT_EXEC))
        return -EINVAL;
    if (len > ~(u64)0 - (PAGE_SIZE - 1))
        return -EINVAL;
    len = ALIGN_UP(len, PAGE_SIZE);
    if (addr + len < addr)
        return -EINVAL;

    if (prot & PROT_READ)
        vmprot |= VM_READ;
    if (prot & PROT_WRITE)
        vmprot |= VM_WRITE;
    if (prot & PROT_EXEC)
        vmprot |= VM_EXEC;

    return mm_protect_vma(mm, (virt_addr_t)addr,
                          (virt_addr_t)(addr + len), vmprot);
}

/* ----------------------------------------------------- thread-local storage -- */

/*
 * arch_prctl(ARCH_SET_FS, addr) is how a process installs a thread pointer,
 * and it is the whole mechanism: without it a `__thread` access is a load from
 * MSR_FS_BASE + a constant, and nothing in ring 3 can move that register.
 *
 * Nothing is validated about the block `addr` describes, deliberately. Every
 * access through it goes through the MMU like any other access from the
 * process, with the same permissions, so setting the base grants no authority
 * the process did not already have -- and this kernel's own use of %gs (the
 * per-CPU area) is nowhere near %fs. What *is* checked is that the base is a
 * user address, because that is the one mistake with no recovery: FS is a
 * per-CPU register, so a base that faults leaves the process unable to run at
 * all until something else sets it, and the something else is a libc that has
 * already faulted.
 */
static bool fs_base_acceptable(u64 addr)
{
    /* The user half. A thread pointer names memory the process can name. */
    if (addr >= VMM_KERNEL_BASE)
        return false;
    /*
     * Canonical, in the four-level sense this kernel builds page tables in:
     * bit 47 has to be a copy of bits 63:48. A non-canonical base is not a
     * wrong address, it is a class of address for which the CPU raises #GP
     * on every access, so accepting one turns a rejected call into a dead
     * process.
     */
    if ((addr >> 47) != 0 && (addr >> 47) != 0x1FFFFULL)
        return false;
    return true;
}

static long sc_arch_prctl(struct syscall_regs *r)
{
    struct task *t = caller();
    u64 code = arg0(r);
    u64 addr = arg1(r);

    if (!t)
        return -ESRCH;

    switch (code) {
    case ARCH_SET_FS: {
        if (!fs_base_acceptable(addr))
            return -EPERM;
        wrmsr(MSR_FS_BASE, addr);
        /*
         * Recorded as well as written, because the register is per-CPU and
         * this value is per-task. The scheduler moves it across a switch
         * (see task_load_fs_base); a task whose thread pointer is only in
         * the register loses it the moment another task runs.
         */
        t->fs_base = addr;
        return 0;
    }
    case ARCH_GET_FS: {
        u64 val = rdmsr(MSR_FS_BASE);

        long rc = copy_to_user(addr, &val, sizeof(val));
        if (rc < 0)
            return -EINVAL;
        return 0;
    }
    default:
        /*
         * ARCH_SET_GS and ARCH_GET_GS are refused on purpose, and the
         * number is Linux's so the refusal is visible to anything ported.
         * %gs is where this kernel keeps its per-CPU area, read through
         * the hidden GS base by every this_cpu(); a process that wrote
         * the visible one would not break its own access to the register
         * so much as make every per-CPU read in ring 0 -- this_cpu_id(),
         * the scheduler's run queues, the syscall entry path's own
         * kstack lookup -- resolve to whatever the process chose.
         * Linux disables ARCH_SET_GS for a related reason on newer
         * kernels.
         */
        return -EINVAL;
    }
}

/*
 * The thread pointer this process's image was loaded with, or 0 if the image
 * has no PT_TLS.
 *
 * A query rather than an accessor for a struct field because the answer belongs
 * to the address space, and the address space is what the ELF loader was
 * handed: exec builds a new mm and a task can outlive several of them, so
 * anything cached on the task would be describing an image that is no longer
 * mapped. See the SYS_get_tls_base comment in uapi/syscall.h for the
 * arithmetic libc does with the answer.
 */
static long sc_get_tls_base(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();

    UNUSED(r);
    if (!mm)
        return -ENOSYS;
    return (long)mm->tls_ptr;
}

static long sc_get_tls_size(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();

    UNUSED(r);
    return mm ? (long)mm->tls_size : -ESRCH;
}

static long sc_get_init_cmd(struct syscall_regs *r)
{
    u64 buf = arg0(r);
    u64 len = arg1(r);
    extern const char *get_init_cmdline(void);
    const char *cmdline = get_init_cmdline();
    size_t cmd_len = strlen(cmdline);

    if (!buf || !len)
        return -EINVAL;

    if (cmd_len == 0)
        return 0;

    if (cmd_len >= len)
        cmd_len = len - 1;

    if (copy_to_user(buf, cmdline, cmd_len) < 0)
        return -EFAULT;

    if (copy_to_user(buf + cmd_len, "\0", 1) < 0)
        return -EFAULT;

    return (long)cmd_len;
}

/* ----------------------------------------------------------------- mremap -- */

static long sc_mremap(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 old_addr = arg0(r);
    u64 old_size = arg1(r);
    u64 new_size = arg2(r);
    u64 flags = arg3(r);
    int rc;

    if (!mm)
        return -EFAULT;
    if (!old_size || !new_size || (old_addr & (PAGE_SIZE - 1)) ||
        old_addr + old_size < old_addr)
        return -EINVAL;
    if (flags & ~(u64)0x0FU)
        return -EINVAL;

    old_size = ALIGN_UP(old_size, PAGE_SIZE);
    new_size = ALIGN_UP(new_size, PAGE_SIZE);
    if (old_addr + old_size < old_addr || old_addr + new_size < old_addr)
        return -EINVAL;

    u64 irqflags = spinlock_irqsave(&mm->lock);
    struct vma *v = mm_find_vma(mm, (virt_addr_t)old_addr);
    bool valid = v && old_addr >= v->start && old_addr + old_size <= v->end;
    u32 prot = valid ? v->prot : 0;
    u32 vflags = valid ? v->flags : 0;
    spinlock_unlock_irqrestore(&mm->lock, irqflags);
    if (!valid)
        return -EINVAL;

    /* Keep the mapping in place. Shrinking drops only the tail; growing adds
     * an adjacent anonymous range, preserving all existing mapped pages. */
    if (new_size < old_size) {
        rc = mm_remove_vma(mm, (virt_addr_t)(old_addr + new_size),
                           (virt_addr_t)(old_addr + old_size));
        return rc < 0 ? rc : (long)old_addr;
    }
    if (new_size > old_size) {
        rc = mm_add_vma(mm, (virt_addr_t)(old_addr + old_size),
                        (virt_addr_t)(old_addr + new_size), prot, vflags);
        if (rc < 0)
            return rc;
    }
    return (long)old_addr;
}

/* ---------------------------------------------------------------- mlock -- */

static long sc_mlock(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    u64 addr = arg0(r);
    u64 len = arg1(r);

    if (!mm)
        return -EFAULT;
    if (!len || !user_range_ok(mm, addr, len))
        return -EINVAL;
    u64 irqflags = spinlock_irqsave(&mm->lock);
    struct vma *v = mm_find_vma(mm, (virt_addr_t)addr);
    bool valid = v && addr + len >= addr && addr + len <= v->end;
    spinlock_unlock_irqrestore(&mm->lock, irqflags);
    if (!valid)
        return -EINVAL;
    /* mlock is a no-op in this kernel; accept valid user ranges. */
    return 0;
}

/* ---------------------------------------------------------------- clone -- */

static long sc_clone(struct syscall_regs *r)
{
    struct fork_regs fr;
    fork_regs_from_frame(&fr, r);
    return sys_clone(arg0(r), arg1(r), arg2(r), arg3(r), arg4(r),
                     r->rip, r->rsp, r->rflags, &fr);
}

static long sc_thread_create(struct syscall_regs *r)
{
    struct fork_regs fr;

    fork_regs_from_frame(&fr, r);
    return sys_thread_create(arg0(r), arg1(r), arg2(r), arg3(r),
                             arg4(r), arg5(r), &fr);
}

/* ------------------------------------------------------------------- getpgid --- */

static long sc_getpgid(struct syscall_regs *r)
{
    struct task *t = caller();
    s64 pid = (s64)arg0(r);

    UNUSED(r);
    if (pid == 0)
        return t ? (long)t->pgid : 0;
    struct task *o = task_find_by_pid((u32)pid);

    if (!o)
        return -ESRCH;

    u64 flags = spinlock_irqsave(&task_all_lock);
    long pgid = (long)o->pgid;
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    task_put(o);
    return pgid;
}

static long sc_setpgid(struct syscall_regs *r)
{
    struct task *t = caller();
    s64 pid = (s64)arg0(r);
    s64 pgid = (s64)arg1(r);
    struct task *target;

    UNUSED(r);
    if (!t)
        return -ESRCH;
    if (pid == 0)
        pid = (s64)t->pid;
    target = task_find_by_pid((u32)pid);
    if (!target)
        return -ESRCH;
    if (pgid == 0)
        pgid = pid;

    /*
     * The lookup reference keeps the object alive; the list lock also
     * serializes parent/session checks and the group-id update with exit and
     * reaping.
     */
    u64 flags = spinlock_irqsave(&task_all_lock);
    long rc = 0;
    if (target->reaped) {
        rc = -ESRCH;
    } else if (target != t && target->parent != t && target->sid != t->sid) {
        rc = -EPERM;
    } else {
        target->pgid = (u32)pgid;
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);
    task_put(target);
    return rc;
}

static long sc_setsid(struct syscall_regs *r)
{
    struct task *t = caller();

    UNUSED(r);
    if (!t)
        return -EPERM;
    /* A process group leader (pgid == pid) may not start a new session. */
    if (t->pgid == t->pid)
        return -EPERM;
    t->pgid = t->pid;
    t->sid = t->pid;
    return (long)t->sid;
}

static long sc_kill(struct syscall_regs *r)
{
    return sys_kill((s64)arg0(r), (s64)arg1(r));
}

static long sc_tkill(struct syscall_regs *r)
{
    return sys_tkill((s64)arg0(r), (s64)arg1(r));
}

static long sc_rt_sigqueueinfo(struct syscall_regs *r)
{
    return sys_rt_sigqueueinfo((s64)arg0(r), (s64)arg1(r),
                               (const struct siginfo_t *)arg2(r));
}

static long sc_sigaltstack(struct syscall_regs *r)
{
    return sys_sigaltstack((const struct sigaltstack *)arg0(r),
                           (const struct sigaltstack *)arg1(r));
}

static long sc_rt_sigreturn(struct syscall_regs *r)
{
    return sys_rt_sigreturn(r);
}

static long sc_getuid(struct syscall_regs *r)
{
    struct task *t = caller();

    UNUSED(r);
    return t ? (long)t->cred.uid : 0;
}

static long sc_getgid(struct syscall_regs *r)
{
    struct task *t = caller();

    UNUSED(r);
    return t ? (long)t->cred.gid : 0;
}

static long sc_madvise(struct syscall_regs *r)
{
    struct address_space *mm = syscall_user_mm();
    virt_addr_t addr = arg0(r);
    u64 len = arg1(r);
    u64 advice = arg2(r);
    virt_addr_t end;

    if (!mm)
        return -EINVAL;
    if (advice != MADV_NORMAL && advice != MADV_DONTNEED)
        return -EINVAL;
    if (!len || (addr & (PAGE_SIZE - 1)) ||
        len > ~(u64)0 - (PAGE_SIZE - 1))
        return -EINVAL;

    len = ALIGN_UP(len, PAGE_SIZE);
    if (addr + len < addr)
        return -EINVAL;
    end = addr + len;

    if (advice == MADV_DONTNEED)
        return mm_discard_pages(mm, addr, end);

    {
        u64 flags = spinlock_irqsave(&mm->lock);
        struct vma *v = mm_find_vma(mm, addr);
        bool valid = v && end <= v->end;
        spinlock_unlock_irqrestore(&mm->lock, flags);
        return valid ? 0 : -EINVAL;
    }
}

/* ======================================================================= */

long syscall_dispatch(struct syscall_regs *regs)
{
    /*
     * The bound is checked here rather than in the assembly, which keeps
     * the entry path to a straight line and puts the check next to the
     * table it protects. A garbage RAX lands here and leaves as -ENOSYS
     * without ever indexing the table.
     */
    if (!regs)
        return -ENOSYS;

    if (regs->rax >= SYSCALL_MAX) {
        struct task *t = current_task();
        klog(KLOG_WARN, "unknown syscall %llu from pid %u (%s): out of range, returning ENOSYS",
                    (unsigned long long)regs->rax, t ? t->pid : 0, t ? t->comm : "?");
        return -ENOSYS;
    }

    long (*fn)(struct syscall_regs *) = syscall_table[regs->rax];

    if (!fn) {
        struct task *t = current_task();
        klog(KLOG_WARN, "NOT IMPLEMENTED: syscall %llu requested by pid %u (%s), returning ENOSYS",
                    (unsigned long long)regs->rax, t ? t->pid : 0, t ? t->comm : "?");
        return -ENOSYS;
    }

    /*
     * Set ret_to_user = 1 before any early returns. This ensures the
     * invariant that the syscall entry path can rely on ret_to_user being
     * set for any syscall that reaches a handler, rather than depending
     * on the historical absence of early returns.
     */
    syscall_cpus[this_cpu_id()].ret_to_user = 1;

    struct task *t = current_task();

    if (t) {
        /*
         * Mirror the same fact on the task. The per-CPU slot is what the
         * entry path reads, but it is this task's attribute, and a context
         * switch has to be able to give it back after some other task has
         * used the CPU in between.
         */
        t->in_syscall_frame = true;

        /*
         * Mark the task as FPU-dirty when it is about to go back to
         * user mode with CR0.TS clear, which is exactly the condition
         * under which the next context switch has to save its x87/SSE
         * image. Doing it here rather than in the switch keeps the
         * save off the common path for kernel threads, which never
         * touch the FPU.
         */
        t->fpu_dirty = (read_cr0() & CR0_TS) == 0;
    }
    /*
     * The return value goes into the register frame first, so that a signal
     * frame built from it saves the value the caller is going to see.
     * rt_sigreturn is the one handler whose return value is not its own: it
     * returns the rax the interrupted code had, and that is what gets stored.
     */
    {
        u64 number = regs->rax;

        regs->rax = (u64)fn(regs);
        signal_deliver_syscall(regs, number);
        return (long)regs->rax;
    }
}

void syscall_init(void)
{
    for (u32 i = 0; i < SYSCALL_MAX; i++)
        syscall_table[i] = NULL;

    syscall_table[SYS_fork] = sc_fork;
    syscall_table[SYS_execve] = sc_execve;
    syscall_table[SYS_exit] = sc_exit;
    syscall_table[SYS_exit_group] = sc_exit_group;
    syscall_table[SYS_wait4] = sc_wait4;
    syscall_table[SYS_waitid] = sc_waitid;
    syscall_table[SYS_getpid] = sc_getpid;
    syscall_table[SYS_getppid] = sc_getppid;
    syscall_table[SYS_gettid] = sc_gettid;
    syscall_table[SYS_set_tid_address] = sc_set_tid_address;
    syscall_table[SYS_getpgid] = sc_getpgid;
    syscall_table[SYS_clone] = sc_clone;
    syscall_table[SYS_thread_create] = sc_thread_create;
    syscall_table[SYS_kill] = sc_kill;
    syscall_table[SYS_tkill] = sc_tkill;
    syscall_table[SYS_rt_sigqueueinfo] = sc_rt_sigqueueinfo;
    syscall_table[SYS_sigaltstack] = sc_sigaltstack;
    syscall_table[SYS_setpgid] = sc_setpgid;
    syscall_table[SYS_setsid] = sc_setsid;
    syscall_table[SYS_getuid] = sc_getuid;
    syscall_table[SYS_getgid] = sc_getgid;
    syscall_table[SYS_arch_prctl] = sc_arch_prctl;
    syscall_table[SYS_nanosleep] = sc_nanosleep;
    syscall_table[SYS_clock_gettime] = sc_clock_gettime;
    syscall_table[SYS_open] = sc_open;
    syscall_table[SYS_openat] = sc_openat;
    syscall_table[SYS_close] = sc_close;
    syscall_table[SYS_read] = sc_read;
    syscall_table[SYS_write] = sc_write;
    syscall_table[SYS_pread] = sc_pread;
    syscall_table[SYS_pwrite] = sc_pwrite;
    syscall_table[SYS_readv] = sc_readv;
    syscall_table[SYS_writev] = sc_writev;
    syscall_table[SYS_preadv] = sc_preadv;
    syscall_table[SYS_pwritev] = sc_pwritev;
    syscall_table[SYS_lseek] = sc_lseek;
    syscall_table[SYS_fstat] = sc_fstat;
    syscall_table[SYS_stat] = sc_stat;
    syscall_table[SYS_lstat] = sc_lstat;
    syscall_table[SYS_fstatat] = sc_fstatat;
    syscall_table[SYS_access] = sc_access;
    syscall_table[SYS_chdir] = sc_chdir;
    syscall_table[SYS_getcwd] = sc_getcwd;
    syscall_table[SYS_mkdir] = sc_mkdir;
    syscall_table[SYS_mkdirat] = sc_mkdirat;
    syscall_table[SYS_rmdir] = sc_rmdir;
    syscall_table[SYS_unlink] = sc_unlink;
    syscall_table[SYS_unlinkat] = sc_unlinkat;
    syscall_table[SYS_rename] = sc_rename;
    syscall_table[SYS_renameat] = sc_renameat;
    syscall_table[SYS_symlink] = sc_symlink;
    syscall_table[SYS_link] = sc_link;
    syscall_table[SYS_readlink] = sc_readlink;
    syscall_table[SYS_chmod] = sc_chmod;
    syscall_table[SYS_chown] = sc_chown;
    syscall_table[SYS_truncate] = sc_truncate;
    syscall_table[SYS_ftruncate] = sc_ftruncate;
    syscall_table[SYS_fsync] = sc_fsync;
    syscall_table[SYS_fdatasync] = sc_fsync;
    syscall_table[SYS_sync] = sc_sync;
    syscall_table[SYS_fchmod] = sc_fchmod;
    syscall_table[SYS_fchown] = sc_fchown;
    syscall_table[SYS_fchdir] = sc_fchdir;
    syscall_table[SYS_ioctl] = sc_ioctl;
    syscall_table[SYS_fcntl] = sc_fcntl;
    syscall_table[SYS_getdents] = sc_getdents;
    syscall_table[SYS_dup] = sc_dup;
    syscall_table[SYS_dup3] = sc_dup3;
    syscall_table[SYS_poll] = sc_poll;
    syscall_table[SYS_select] = sc_select;
    syscall_table[SYS_ppoll] = sc_ppoll;
    syscall_table[SYS_epoll_create1] = sc_epoll_create1;
    syscall_table[SYS_epoll_ctl] = sc_epoll_ctl;
    syscall_table[SYS_epoll_wait] = sc_epoll_wait;
    syscall_table[SYS_mmap] = sc_mmap;
    syscall_table[SYS_munmap] = sc_munmap;
    syscall_table[SYS_mprotect] = sc_mprotect;
    syscall_table[SYS_brk] = sc_brk;
    syscall_table[SYS_madvise] = sc_madvise;
    syscall_table[SYS_get_tls_base] = sc_get_tls_base;
    syscall_table[SYS_get_tls_size] = sc_get_tls_size;
    syscall_table[SYS_get_init_cmd] = sc_get_init_cmd;
    syscall_table[SYS_pipe] = sc_pipe;
    syscall_table[SYS_eventfd2] = sc_eventfd2;
    syscall_table[SYS_futex] = sc_futex;
    syscall_table[SYS_audio_write] = sc_audio_write;
    syscall_table[SYS_audio_stop] = sc_audio_stop;
    syscall_table[SYS_audio_set_format] = sc_audio_set_format;
    syscall_table[SYS_sched_yield] = sc_sched_yield;
    syscall_table[SYS_getcpu] = sc_getcpu;
    syscall_table[SYS_screen_claim] = sc_screen_claim;
    syscall_table[SYS_screen_release] = sc_screen_release;
    syscall_table[SYS_gfx_info] = sc_gfx_info;
    syscall_table[SYS_gfx_present] = sc_gfx_present;
    syscall_table[SYS_mremap] = sc_mremap;
    syscall_table[SYS_mlock] = sc_mlock;
    syscall_table[SYS_shutdown] = sc_shutdown;
    syscall_table[SYS_mouse_info] = sc_mouse_info;
    syscall_table[SYS_kbd_typematic] = sc_kbd_typematic;
    syscall_table[SYS_kbd_state] = sc_kbd_state;
    syscall_table[SYS_uname] = sc_uname;
    syscall_table[SYS_sysinfo] = sc_sysinfo;
    syscall_table[SYS_getrlimit] = sc_getrlimit;
    syscall_table[SYS_setrlimit] = sc_setrlimit;
    syscall_table[SYS_rt_sigaction] = sc_rt_sigaction;
    syscall_table[SYS_rt_sigprocmask] = sc_rt_sigprocmask;
    syscall_table[SYS_rt_sigpending] = sc_rt_sigpending;
    syscall_table[SYS_rt_sigreturn] = sc_rt_sigreturn;

    /*
     * STAR carries both selector bases. SYSCALL loads CS from bits 47:32
     * and SS from that plus 8; SYSRET loads CS from bits 63:48 and SS
     * from that plus 8. The +8 and +16 in the SYSRET case are why the
     * user selectors are chosen so that USER_CODE_SELECTOR + 8 is the
     * user data descriptor: the CPU computes the SS selector arithmetically
     * and there is no way to tell it otherwise.
     */
    u64 star = ((u64)USER_CODE_SELECTOR << 48) |
           ((u64)KERNEL_CODE_SELECTOR << 32) | 2ULL;

    /* Bits 0 and 1 of SYSRET are reserved and must read as 1. */
    wrmsr(MSR_EFER, rdmsr(MSR_EFER) | EFER_SCE);
    wrmsr(MSR_STAR, star);
    wrmsr(MSR_LSTAR, (u64)syscall_entry);
    /*
     * SFMASK clears interrupt flag, direction flag, alignment check and
     * trap flag on entry. IF because the handler runs with interrupts off
     * and re-enables them deliberately; DF because the ABI does not
     * define the direction on entry and a kernel that assumed one would
     * corrupt its own string operations; AC because an unaligned user
     * access must fault, not be silently fixed up; TF because a stray
     * single-step trap out of a syscall is never what anyone wanted.
     */
    wrmsr(MSR_SFMASK, (1ULL << 9) | (1ULL << 10) | (1ULL << 16) |
                    (1ULL << 8));

    /* A stack to land on before any task exists. */
    syscall_cpus[this_cpu_id()].ret_to_user = 1;
    syscall_set_kernel_stack(task_bootstrap_stack_top());

    klog(KLOG_INFO, "syscall entry installed at %#lx",
            (u64)syscall_entry);
}
