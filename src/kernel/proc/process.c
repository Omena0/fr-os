/*
 * process.c — the process lifecycle: user-pointer access, exit/wait,
 * fork/clone, exec/ELF entry, init creation, and fatal-fault termination.
 * File objects and the descriptor table live in proc/file.c.
 *
 * Two things live here that a reader might not expect.
 *
 * First, the user-pointer access path. Nothing in this kernel dereferences an
 * address a user process supplied without going through user_range_ok() and a
 * page-by-page vmm_translate(). A pointer is data, and treating it as data is
 * the difference between a kernel that survives a hostile program and one that
 * does not. The page walk also materialises a page that is mapped but not
 * present, because "the user wrote to a byte in a page it has not touched yet"
 * is ordinary behaviour, not an attack.
 *
 * Second, fork is an eager page-table copy rather than copy-on-write. See
 * sys_fork() for the reasoning; the short version is that a real COW
 * implementation needs a write-fault hook in a file this subsystem does not
 * own, and a slower correct fork beats a fast one that corrupts memory.
 */
#include <stdbool.h>
#include <io.h>
#include <types.h>
#include <list.h>
#include <spinlock.h>
#include <klog.h>
#include <panic.h>
#include <kstring.h>
#include <percpu.h>
#include <pmm.h>
#include <task.h>
#include <sched.h>
#include <interrupt.h>
#include <process.h>
#include <futex.h>
#include <signals.h>
#include <vfs.h>
#include <uapi/syscall.h>
#include <uapi/errno.h>
#include <uapi/wait.h>
#include "console.h"

KLOG_SUBSYSTEM("process");

/*
 * The user half of the address space. Anything at or above this is either
 * kernel, non-canonical, or the direct map, and none of it is reachable from
 * ring 3, so an address here is a necessary (not sufficient) condition for a
 * user pointer to be plausible.
 */
#define USER_ADDRESS_MAX 0x0000800000000000ULL

/* User RFLAGS for a fresh process: IF set, bit 1 reserved, the rest clear. */
#define USER_DEFAULT_RFLAGS 0x202ULL

/*
 * Exactly those two bits, no others, and the value is asserted rather than
 * described.
 *
 * This constant became load-bearing in the exec path, and the reason is the
 * IF bit. A process's first entry to ring 3 used to happen only from
 * task_trampoline, on a kernel stack reached from the scheduler, where nothing
 * had cleared IF on the way in. execve's transfer happens *inside a syscall*,
 * and syscall_entry's SFMASK names bit 9 (see syscall.c's wrmsr of MSR_SFMASK),
 * so IF is provably clear at that point: `iretq` is the only thing that can
 * turn it back on, and the only place it can come from is this frame. A frame
 * built without IF would return the process to ring 3 with interrupts off and
 * nothing able to make progress -- no fault, no log line, no further output,
 * which is precisely the failure this project has already spent hours on
 * ("tty: about to block, rflags 2 IF=0").
 *
 * Asserted as an exact value rather than as "IF is set" so that clearing it,
 * and setting anything else -- bit 2 (PF) in particular, which the CPU
 * ignores on a privilege change but which a later frame copy would carry --
 * both fail the build instead of needing a reader to notice.
 */
STATIC_ASSERT(USER_DEFAULT_RFLAGS == ((1ULL << 1) | (1ULL << 9)),
          "the first entry to ring 3 must carry exactly bit 1 (reserved, "
          "always 1) and bit 9 (IF). execve enters ring 3 from inside a "
          "syscall, where SFMASK has cleared IF, so this frame is the only "
          "thing that re-enables it; a frame without IF is a process that "
          "runs and never makes progress again.");

/* Where the initial user stack lives, and how big it is. The top is the
 * canonical boundary minus one page so that a push that runs off the end
 * faults instead of wrapping into non-canonical space. */
#define USER_STACK_TOP    0x00007FFFFFFFF000ULL
#define USER_STACK_SIZE   (8ULL * 1024 * 1024)
#define USER_STACK_BASE   (USER_STACK_TOP - USER_STACK_SIZE)

/* Limits on what a user process can hand the kernel in one execve. */
#define MAX_EXEC_ARGS  16
#define MAX_ARG_LEN    128

/* File objects, the console file and the descriptor table now live in
 * proc/file.c; this file owns process lifecycle and address-space work. */

/* Give a task the console on 0/1/2. Every process starts with one, and a
 * forked task shares its parent's by reference. */
static int setup_console_fds(struct task *t)
{
    for (int i = 0; i < 3; i++) {
        struct file *f = console_file_create();

        if (!f)
            return -ENOMEM;
        int fd = fd_install(t, f);
        if (fd < 0) {
            file_put(f);
            return fd;
        }
        if (fd != i)
            return -EMFILE;
    }
    return 0;
}

/* -------------------------------------------------------- user memory ------- */

u64 user_range_end(u64 addr, size_t len)
{
    if (len == 0)
        return addr;
    if (len > USER_ADDRESS_MAX - addr)
        return USER_ADDRESS_MAX;
    return addr + len;
}

bool user_range_ok(struct address_space *mm, u64 addr, size_t len)
{
    if (!mm)
        return false;
    if (len == 0)
        return true;
    /*
     * Two conditions in one comparison: `addr` must be below the user
     * boundary, and the whole range must fit under it. A length that
     * overflows u64 also fails the second test, so there is no separate
     * wrap check and no way for addr+len to wrap onto a valid-looking
     * address.
     */
    if (addr >= USER_ADDRESS_MAX)
        return false;
    if (len > USER_ADDRESS_MAX - addr)
        return false;
    return true;
}

/*
 * Resolve one user page to a kernel pointer, faulting it in if it is mapped but
 * not present. Returns NULL if the page belongs to no VMA.
 *
 * `write` selects the fault error code: a copy out of user space only needs the
 * page readable, while a copy in needs it writable. Getting this wrong would
 * let a read fault pre-fault a page the process has no write permission on,
 * which is a smaller hole but still a hole.
 */
static void *user_page(struct address_space *mm, virt_addr_t vaddr, bool write)
{
    /*
     * Bound-check before translating, not after.
     *
     * A process PML4 carries the direct map at PML4[256], so the four-level
     * walk happily resolves a *user* address such as 0x800000001000: PML4 index
     * 256 lands in the direct map and the translation succeeds, returning
     * physical 0x1000. phys_to_virt() then hands the caller a kernel pointer
     * to a frame the process does not own, and every user-supplied address
     * that reaches here without a prior range check is a read or write of
     * arbitrary kernel-reachable memory.
     *
     * `vmm_translate` cannot do this check itself: it is also used to walk
     * kernel addresses, which are of course far above USER_ADDRESS_MAX. The
     * user half has to be policed where the user half is known, which is here.
     *
     * The callers that validate ranges already did, so this is a second line
     * of defence -- but it is the one that does not depend on every future
     * caller remembering. Both routes that reach user_page() with an
     * ELF-controlled or syscall-controlled address rely on some other check
     * today, and a check that depends on every caller being careful is not
     * a check.
     */
    if (vaddr >= USER_ADDRESS_MAX)
        return NULL;

    phys_addr_t phys = 0;

    /*
     * vmm_lookup_page(), not vmm_translate(). The latter returns 0 for "not
     * translated", which is indistinguishable from a legitimate mapping of
     * physical frame 0 -- and a caller testing it for non-zero is reading a
     * *physical address* as a *presence flag*. Frame 0 is not mapped today, so
     * the two have not yet collided, but this is a user-supplied address and
     * the cost of being wrong is reading a kernel frame.
     */
    if (!vmm_lookup_page(mm->pgd, vaddr, &phys, NULL)) {
        uint64_t error = PTE_PRESENT | PTE_USER;

        if (write)
            error |= PTE_WRITE;

        /* `mm`, not the current address space: this runs from the ELF loader
         * during execve, where the image is being built in a new address space
         * while the CPU is still on the old PML4. */
        if (vmm_handle_page_fault(mm, vaddr, error) != 0)
            return NULL;

        if (!vmm_lookup_page(mm->pgd, vaddr, &phys, NULL))
            return NULL;
    }

    return phys_to_virt(phys);
}

/*
 * The one copy primitive. `to_user` selects the direction; everything else —
 * range validation, page-by-page translation, the fault-in — is shared, so
 * there is no second path that could forget a check.
 */
static long user_copy(struct address_space *mm, void *kbuf, u64 user,
              const void *kother, size_t n, bool to_user)
{
    if (!user_range_ok(mm, user, n))
        return -EFAULT;
    if (n == 0)
        return 0;

    size_t done = 0;

    while (done < n) {
        u64 cur = user + done;
        virt_addr_t vaddr = (virt_addr_t)ALIGN_DOWN(cur, PAGE_SIZE);
        size_t off = (size_t)(cur & (PAGE_SIZE - 1));
        size_t chunk = PAGE_SIZE - off;

        if (chunk > n - done)
            chunk = n - done;

        u8 *page = user_page(mm, vaddr, to_user);

        if (!page) {
            /*
             * A page that will not fault in is an error in *both*
             * directions, and reading used to be treated differently:
             * this branch memset the destination and carried on, so
             * copy_from_user() returned the requested byte count and
             * the caller had no way to tell that not one of those bytes
             * came from the process.
             *
             * The stated reason -- "an untouched byte of an anonymous
             * mapping reads as zero" -- does not apply here, because
             * user_page() above has already *asked* for the page: it
             * called vmm_handle_page_fault() with a read error code, and
             * that call is what makes an untouched anonymous page
             * readable. It returns non-zero for exactly two reasons --
             * the address belongs to no VMA, or the VMA's prot denies
             * the access -- and neither of them means zero. Linux's
             * copy_from_user() reports EFAULT for both.
             *
             * What the zero-fill cost is the whole reason this is
             * changed rather than merely documented. It made a
             * *wrong address space* silent instead of loud:
             *
             *     copy_from_user dst=.. src=40d580 n=34 | t->mm->pgd=bdc56000
             *     tty_write       buf=..  count=34       | 34 zero bytes
             *
             * src 0x40d580 was the calling process's own stdio buffer,
             * which does not exist in the address space execve had just
             * installed. user_range_ok() only checks that the address
             * is below USER_ADDRESS_MAX, so it passed; the page was not
             * there; and the zeros were written to the console as if the
             * process had asked for them. 250 bytes of it, which is
             * where the NUL run in the log came from. A fabricated read
             * is the one error in this file that produces no evidence,
             * so it is made a fault.
             */
            return -EFAULT;
        }

        /*
         * Direction matters, and both halves are wrong without it.
         *
         *   to_user   : kbuf is the kernel *source*, the page is the user
         *               destination  ->  page <- kbuf
         *   !to_user  : kbuf is the kernel *destination*, the page is the
         *               user source  ->  kbuf <- page
         *
         * The !to_user branch used `memcpy(page + off, kother + done)`,
         * which copies *into* the user page from kother and never touches
         * the kernel destination at all. copy_from_user passes kother =
         * NULL, so every byte came from address `done` -- 0, 1, 2, ... --
         * and the caller's buffer was left holding whatever was already in
         * it. A read() that "succeeded" would return uninitialised stack.
         *
         * The kernel destination being untouched is why this never showed up
         * as a fault: nothing is ever read from an unmapped address except
         * the first byte or two, and the write target is always valid.
         */
        if (to_user)
            memcpy((u8 *)page + off, (const u8 *)kbuf + done, chunk);
        else
            memcpy((u8 *)kbuf + done, page + off, chunk);
        done += chunk;
    }

    /*
     * The loop's postcondition, checked rather than assumed. Every path out
     * of it is either `return -EFAULT` or `done += chunk`, so this cannot
     * fire -- which is the point. copy_from_user()'s return value is a
     * *count*, and a count is indistinguishable from "this many bytes were
     * really transferred" unless it is guaranteed to be one or the other.
     * Callers in another file (file_read, file_write) add the count to a
     * total and hand it to userspace, so a short copy here would be a
     * syscall that reports having read data it never read.
     */
    if (done != n)
        return -EFAULT;
    return (long)done;
}

long copy_from_user(void *dst, u64 src, size_t n)
{
    struct task *t = current_task();

    if (!t || !t->mm)
        return -EFAULT;
    return user_copy(t->mm, dst, src, NULL, n, false);
}

long copy_to_user(u64 dst, const void *src, size_t n)
{
    struct task *t = current_task();

    if (!t || !t->mm)
        return -EFAULT;
    return user_copy(t->mm, (void *)src, dst, src, n, true);
}

/* Validate and fault in a writable user range before an operation that may
 * block. Reading from a console before discovering an invalid destination
 * would otherwise sleep forever instead of returning EFAULT. */
long user_write_range_prepare(struct address_space *mm, u64 addr, size_t len)
{
    size_t done = 0;

    if (!user_range_ok(mm, addr, len))
        return -EFAULT;
    while (done < len) {
        virt_addr_t page_addr = ALIGN_DOWN(addr + done, PAGE_SIZE);
        size_t offset = (size_t)((addr + done) & (PAGE_SIZE - 1));
        size_t chunk = PAGE_SIZE - offset;

        if (chunk > len - done)
            chunk = len - done;
        if (!user_page(mm, page_addr, true))
            return -EFAULT;
        done += chunk;
    }
    return 0;
}

long copy_string_from_user(char *dst, u64 src, size_t max)
{
    if (max == 0)
        return -EFAULT;
    struct task *t = current_task();

    if (!t || !t->mm)
        return -EFAULT;
    /* Check the full range up to max bytes, not just the start address.
     * The loop walks up to max-1 bytes, so we must ensure src+max does
     * not wrap or exceed USER_ADDRESS_MAX. */
    if (src >= USER_ADDRESS_MAX || max > USER_ADDRESS_MAX - src)
        return -EFAULT;

    size_t i = 0;

    while (i < max - 1) {
        u64 page = ALIGN_DOWN(src + i, PAGE_SIZE);
        size_t off = (size_t)((src + i) & (PAGE_SIZE - 1));
        u8 *kp = user_page(t->mm, (virt_addr_t)page, false);

        if (!kp)
            return -EFAULT;
        char c = (char)kp[off];

        dst[i] = c;
        if (c == '\0')
            return (long)i;
        i++;
    }
    /* Ran out of room without finding a terminator: the caller's buffer is
     * too small for the string, which is a bounds failure, not a fault. */
    dst[i] = '\0';
    return -ENAMETOOLONG;
}

long user_map_zero_page(struct address_space *mm, virt_addr_t addr, uint32_t prot)
{
    struct page *p = pmm_alloc_page(GFP_KERNEL);

    if (!p)
        return -ENOMEM;

    phys_addr_t phys = page_to_phys(p);

    /* Zeroed here rather than trusting GFP_ZERO: the loader and the stack
     * builder both write a whole page and then partially overwrite it, and a
     * page that leaked the previous tenant's data is a real information
     * leak even if nothing reads the tail today. */
    memset(phys_to_virt(phys), 0, PAGE_SIZE);

    int r = vmm_map_page(mm->pgd, addr, phys, prot | VM_USER);

    if (r < 0) {
        pmm_free_pages(p, 0);
        return r;
    }
    return 0;
}

long user_memory_write(struct address_space *mm, virt_addr_t addr,
               const void *src, size_t len, uint32_t prot)
{
    size_t done = 0;

    /*
     * The whole range must be in the user half before a single byte moves.
     *
     * This is called from the ELF loader with a `p_vaddr` straight out of the
     * image, so the address is exactly as trustworthy as the file. Without
     * this, a segment with a p_vaddr of 0x800000000000 reaches user_page(),
     * lands on PML4[256], and is written through a direct-map pointer.
     *
     * Checking the whole range up front rather than per page is deliberate:
     * a partial write that faults halfway leaves the process with some of an
     * image mapped and some not, which is worse than refusing.
     */
    if (!user_range_ok(mm, addr, len))
        return -EFAULT;

    while (done < len) {
        virt_addr_t vaddr = (virt_addr_t)ALIGN_DOWN(addr + done, PAGE_SIZE);
        size_t off = (size_t)((addr + done) & (PAGE_SIZE - 1));
        size_t chunk = PAGE_SIZE - off;

        if (chunk > len - done)
            chunk = len - done;

        u8 *page = user_page(mm, vaddr, true);

        if (!page) {
            long r = user_map_zero_page(mm, vaddr, prot);

            if (r < 0)
                return r;
            page = user_page(mm, vaddr, true);
            if (!page)
                return -EFAULT;
        }
        memcpy(page + off, (const u8 *)src + done, chunk);
        done += chunk;
    }
    return (long)done;
}

/* ----------------------------------------------------------------- exit ----- */

__noreturn void sys_exit(int code)
{
    task_exit_current(code);
    __builtin_unreachable();
}

/*
 * End every other thread of the calling process. They are taken off the CPU and
 * out of whatever they wait for, and their children move to the caller.
 *
 * This is scoped to the thread group, not to every task that shares the address
 * space: CLONE_VM without CLONE_THREAD creates a process of its own.
 *
 * Marking them happens in one go under task_all_lock. Releasing what they own is
 * deferred: closing files can wake other tasks, and futex cleanup takes locks too,
 * so neither belongs under that lock.
 */
static void process_end_other_threads(struct task *me, int code, int term_signal)
{
    struct task *t;
    u64 flags = spinlock_irqsave(&task_all_lock);

    list_for_each_entry(t, &task_all_list, all_node) {
        if (t == me || t->process != me->process || t->detached)
            continue;
        t->exit_code = code;
        t->term_signal = term_signal;
        __atomic_store_n(&t->state, TASK_ZOMBIE, __ATOMIC_RELEASE);
        __atomic_store_n(&t->detached, true, __ATOMIC_RELEASE);
        t->group_exit_pending = true;
        t->process->live--;
        sched_remove(t);
        task_reparent_children_locked(t, me);
    }
    spinlock_unlock_irqrestore(&task_all_lock, flags);

    for (;;) {
        struct task *pending = NULL;
        bool listed = false;

        flags = spinlock_irqsave(&task_all_lock);
        list_for_each_entry(t, &task_all_list, all_node) {
            if (t->process != me->process || !t->group_exit_pending)
                continue;
            t->group_exit_pending = false;
            task_get(t);
            pending = t;
            /* Nobody is left to join it. The parent still waits for the main
             * thread, which stands for the process. */
            if (t->pid != t->tgid && !list_empty(&t->sibling)) {
                list_del_init(&t->sibling);
                t->reaped = true;
                listed = true;
            }
            break;
        }
        spinlock_unlock_irqrestore(&task_all_lock, flags);
        if (!pending)
            return;

        futex_cancel_task(pending);
        futex_clear_child_tid(pending);
        task_release_resources(pending);
        if (listed)
            task_put(pending);  /* the child list's reference */
        task_put(pending);      /* the task's own */
        task_put(pending);      /* the one taken above */
    }
}

__noreturn void process_exit_group(int code, int term_signal)
{
    struct task *me = current_task();

    if (!me)
        panic("process_exit_group with no current task");

    me->process->exit_code = code;
    me->process->term_signal = term_signal;
    me->process->group_exit = true;
    process_end_other_threads(me, code, term_signal);

    me->term_signal = term_signal;
    task_exit_current(code);
    __builtin_unreachable();
}

__noreturn void sys_exit_group(int code)
{
    process_exit_group(code, 0);
}

/* ---------------------------------------------------------------- wait ------ */

/* Which children a wait is for: a waitid(2) idtype and id. */
struct wait_selector {
    s64 idtype;
    s64 id;
};

/* What a wait found. `child` is NULL if nothing happened (WNOHANG). */
struct wait_event {
    struct task *child;     /* referenced; released by wait_event_done() */
    int code;               /* CLD_* */
    int status;             /* exit code or signal, by `code` */
    bool consumed;          /* the event will not be reported again */
};

/* A thread can be waited for by its id, as pthread_join() does. Otherwise it is
 * not a child of its own process; it is one of init, which inherits it when its
 * process ends. */
static bool wait_selects(const struct wait_selector *sel,
                         const struct task *me, const struct task *child)
{
    if (child->pid != child->tgid && child->tgid == me->tgid)
        return sel->idtype == P_PID && (s64)child->pid == sel->id;
    switch (sel->idtype) {
    case P_PID:  return (s64)child->pid == sel->id;
    case P_PGID: return (s64)child->pgid == sel->id;
    default:     return true;
    }
}

/* Whether a child has ended. The main thread stands for the process, which goes
 * on until its last thread has exited. */
static bool wait_child_ended(const struct task *c)
{
    return c->state == TASK_ZOMBIE &&
           (c->pid != c->tgid || c->process->live == 0);
}

/* The event `c` has to report, or 0. Called with task_all_lock held. */
static int wait_child_event(const struct task *c, u32 options, int *status)
{
    const struct sig_process *p = c->process;
    bool is_process = c->pid == c->tgid;

    if (wait_child_ended(c)) {
        bool whole = is_process && p->group_exit;
        int sig = whole ? p->term_signal : c->term_signal;

        if (!(options & WEXITED))
            return 0;
        *status = sig ? sig : ((whole ? p->exit_code : c->exit_code) & 0xff);
        return sig ? CLD_KILLED : CLD_EXITED;
    }
    if (is_process && p->stop_unreported && (options & WSTOPPED)) {
        *status = p->stop_signal;
        return CLD_STOPPED;
    }
    if (is_process && p->continue_unreported && (options & WCONTINUED)) {
        *status = SIGCONT;
        return CLD_CONTINUED;
    }
    return 0;
}

static bool is_exit_event(const struct wait_event *ev)
{
    return ev->code == CLD_EXITED || ev->code == CLD_KILLED;
}

/*
 * Look for an event among the children of the process, whichever thread created
 * them, and unless WNOWAIT is given consume it: a zombie leaves the child list, a
 * stop or a continue is reported once. An exit beats a stop or a continue.
 * Returns -ECHILD when no selected child could ever report one. Called with
 * task_all_lock held.
 */
static long wait_scan(struct task *me, const struct wait_selector *sel,
                      u32 options, struct wait_event *ev)
{
    struct task *parent, *c;
    bool eligible = false;

    ev->child = NULL;
    list_for_each_entry(parent, &task_all_list, all_node) {
        if (parent->process != me->process)
            continue;
        list_for_each_entry(c, &parent->children, sibling) {
            int code, status;

            if (!wait_selects(sel, me, c))
                continue;
            if (!wait_child_ended(c) || (options & WEXITED))
                eligible = true;
            code = wait_child_event(c, options, &status);
            if (!code || (ev->child && !wait_child_ended(c)))
                continue;
            ev->child = c;
            ev->code = code;
            ev->status = status;
            if (is_exit_event(ev))
                goto found;
        }
    }
    if (!ev->child)
        return eligible ? 0 : -ECHILD;

found:
    task_get(ev->child);
    ev->consumed = !(options & WNOWAIT);
    if (!ev->consumed)
        return 0;
    if (is_exit_event(ev)) {
        list_del_init(&ev->child->sibling);
        ev->child->reaped = true;
    } else if (ev->code == CLD_STOPPED) {
        ev->child->process->stop_unreported = false;
    } else {
        ev->child->process->continue_unreported = false;
    }
    return 0;
}

/*
 * Finish with an event. If it was `delivered`, a consumed zombie is freed;
 * otherwise the event goes back, so a caller whose buffer turned bad does not
 * lose the child's status.
 */
static void wait_event_done(struct task *me, struct wait_event *ev,
                            bool delivered)
{
    bool exited = is_exit_event(ev);

    if (ev->consumed && !delivered) {
        u64 flags = spinlock_irqsave(&task_all_lock);

        if (exited) {
            ev->child->reaped = false;
            ev->child->parent = me;
            list_add_tail(&ev->child->sibling, &me->children);
        } else if (ev->code == CLD_STOPPED) {
            ev->child->process->stop_unreported = true;
        } else {
            ev->child->process->continue_unreported = true;
        }
        spinlock_unlock_irqrestore(&task_all_lock, flags);
    }
    if (ev->consumed && delivered && exited)
        task_put(ev->child);        /* the reference the child list held */
    task_put(ev->child);
}

/* The body of wait4 and waitid: block until a selected child has an event. */
static long wait_for_event(struct task *me, const struct wait_selector *sel,
                           u32 options, struct wait_event *ev)
{
    for (;;) {
        u64 flags = spinlock_irqsave(&task_all_lock);
        long rc = wait_scan(me, sel, options, ev);

        if (rc < 0 || ev->child || (options & WNOHANG)) {
            spinlock_unlock_irqrestore(&task_all_lock, flags);
            return rc;
        }

        /*
         * Stay under task_all_lock until the task is off the run queue. A
         * child that becomes a zombie between the scan and the block would
         * wake a task that is still runnable (a no-op), and the parent would
         * then block with nothing left to wake it. task_exit_current() takes
         * the same lock before walking the children, so this closes the
         * window.
         *
         * A pending, unblocked signal with an action interrupts the wait,
         * exactly as it interrupts a nanosleep. Check after publishing the
         * block: signal_send() wakes a TASK_BLOCKED task, so a signal that
         * arrives in the window is either seen here or ends the sleep.
         */
        me->state = TASK_BLOCKED;
        sched_remove(me);
        if (signal_has_unblocked_action(me)) {
            me->state = TASK_RUNNING;
            spinlock_unlock_irqrestore(&task_all_lock, flags);
            if (signal_interrupted())
                return -ERESTARTSYS;
            continue;
        }
        spinlock_unlock_irqrestore(&task_all_lock, flags);
        /* Look at the children first when woken: SIGCHLD comes with the event
         * that this call waits for, and must not interrupt it. */
        schedule();
    }
}

/* The status word wait4 stores, which the W* macros take apart. */
static int wait_status_word(const struct wait_event *ev)
{
    switch (ev->code) {
    case CLD_EXITED:  return ev->status << 8;
    case CLD_KILLED:  return ev->status;
    case CLD_STOPPED: return (ev->status << 8) | 0x7f;
    default:          return 0xffff;            /* continued */
    }
}

/* Fault a result buffer in before consuming an event for it. */
static bool wait_buffer_ok(struct task *me, u64 user, size_t size)
{
    return !user ||
           (me->mm && user_write_range_prepare(me->mm, user, size) == 0);
}

/*
 * wait4's pid: > 0 names one child, 0 any child in the caller's process group,
 * -1 any child, and < -1 any child in the group -pid.
 */
long sys_wait4(s64 pid, u64 wstatus, u64 options, u64 rusage)
{
    struct task *me = current_task();
    struct wait_selector sel = { P_ALL, 0 };
    struct wait_event ev;
    long rc;

    if (!me)
        return -ESRCH;
    if (options & ~(u64)(WNOHANG | WUNTRACED | WCONTINUED))
        return -EINVAL;
    if (rusage != 0)
        /* No accounting subsystem yet; claiming success would make a
         * caller believe it got zeros it never received. */
        return -ENOSYS;
    if (!wait_buffer_ok(me, wstatus, sizeof(int)))
        return -EFAULT;

    if (pid > 0)
        sel = (struct wait_selector){ P_PID, pid };
    else if (pid != -1)
        sel = (struct wait_selector){ P_PGID, pid ? -pid : (s64)me->pgid };

    rc = wait_for_event(me, &sel, (u32)options | WEXITED, &ev);
    if (rc < 0 || !ev.child)
        return rc;

    int status = wait_status_word(&ev);

    if (wstatus)
        rc = copy_to_user(wstatus, &status, sizeof(status));
    if (rc >= 0)
        rc = (long)ev.child->pid;
    klog_emit(KLOG_DEBUG, "process", "wait4: pid=%u status=%#x",
              (unsigned)ev.child->pid, status);
    wait_event_done(me, &ev, rc >= 0);
    return rc;
}

/* waitid(2). With WNOHANG and nothing to report, the information is all zero,
 * so si_pid tells the two outcomes apart. */
long sys_waitid(s64 idtype, s64 id, u64 infop, u64 options)
{
    const u32 events = WEXITED | WSTOPPED | WCONTINUED;
    struct task *me = current_task();
    struct wait_selector sel = { idtype, id };
    struct wait_event ev;
    struct siginfo_t info;
    long rc;

    if (!me)
        return -ESRCH;
    if ((options & ~(u64)(events | WNOHANG | WNOWAIT)) || !(options & events))
        return -EINVAL;
    if (idtype != P_ALL && idtype != P_PID && idtype != P_PGID)
        return -EINVAL;
    if (idtype != P_ALL && (id < 0 || (id == 0 && idtype == P_PID)))
        return -EINVAL;
    if (idtype == P_PGID && id == 0)
        sel.id = (s64)me->pgid;
    if (!wait_buffer_ok(me, infop, sizeof(info)))
        return -EFAULT;

    rc = wait_for_event(me, &sel, (u32)options, &ev);
    if (rc < 0)
        return rc;

    memset(&info, 0, sizeof(info));
    if (ev.child) {
        info.si_signo = SIGCHLD;
        info.si_code = ev.code;
        info.si_pid = (int)ev.child->pid;
        info.si_uid = (int)ev.child->cred.uid;
        info.si_status = ev.status;
    }
    if (infop)
        rc = copy_to_user(infop, &info, sizeof(info));
    if (ev.child)
        wait_event_done(me, &ev, rc >= 0);
    return rc < 0 ? rc : 0;
}

/* ---------------------------------------------------------------- fork ------ */

/*
 * Page-table cloning, used by fork.
 *
 * Trade-off, stated plainly: this copies every writable user page immediately
 * rather than marking it read-only and copying on the first write fault. The
 * eager version needs no cooperation from the page-fault path, which is owned
 * by the VMM subsystem and has no notion of which pages are shared, so it is
 * correct on its own. The cost is that a fork of a 2 GiB process copies 2 GiB
 * of page tables and page contents at the moment of the call, where COW would
 * have copied only the tables.
 *
 * The change that would fix it is small and localised: mark the PTEs
 * read-only in both address spaces and have a hook at the top of the #PF
 * handler do the copy when the write bit is clear. That hook is a single
 * function this file would export; it is deliberately absent rather than
 * present-and-wrong, because a COW marker that no fault handler honours
 * corrupts memory silently.
 */
static phys_addr_t clone_table(phys_addr_t src, unsigned level)
{
    struct page *np = pmm_alloc_page(GFP_KERNEL | GFP_ZERO);

    if (!np)
        return 0;

    phys_addr_t nphys = page_to_phys(np);
    u64 *dst = (u64 *)phys_to_virt(nphys);
    u64 *src_tbl = (u64 *)phys_to_virt(src);
    klog_emit(KLOG_DEBUG, "process",
          "clone_table: level=%u src=%p dst=%p",
          level, (void *)(intptr_t)src, (void *)(intptr_t)nphys);

    for (unsigned i = 0; i < 512; i++) {
        u64 e = src_tbl[i];

        if (!(e & PTE_PRESENT))
            continue;

        u64 child;

        if (level == 1 && !(e & PTE_PS)) {
            /* Leaf: a fresh frame with the same contents. */
            struct page *cp = pmm_alloc_page(GFP_KERNEL);

            if (!cp)
                return 0;
            child = page_to_phys(cp);
            memcpy(phys_to_virt(child), phys_to_virt(e & PTE_ADDR_MASK),
                   PAGE_SIZE);
        } else if (level == 3 && (e & PTE_PS)) {
            /* 1 GiB leaf: cannot be copied eagerly (order 18 exceeds
             * BUDDY_MAX_ORDER), so share the page. */
            child = e & PTE_ADDR_MASK;
        } else if (level == 2 && (e & PTE_PS)) {
            /* 2 MiB leaf: share the page instead of copying 2 MiB. */
            child = e & PTE_ADDR_MASK;
        } else {
            child = clone_table(e & PTE_ADDR_MASK, level - 1);
            if (!child)
                return 0;
        }

        /*
         * The copied entry keeps the parent's protection bits, with
         * PTE_USER forced on: every entry below the PML4's upper half
         * is a user mapping by construction, and losing the bit here
         * would make the child fault on its own text.
         */
        dst[i] = (e & ~(PTE_ADDR_MASK | PTE_PRESENT)) | child |
             PTE_PRESENT | PTE_USER;
    }
    return nphys;
}

static int clone_vmas(struct address_space *dst, struct address_space *src)
{
    /*
     * Refused rather than handled. mm_add_vma() takes dst->lock while this
     * holds src->lock, which is a self-deadlock when the two are the same
     * object -- and spinlocks in this kernel are not recursive. Fork always
     * builds a fresh address space today, so this is unreachable, but a
     * future in-place reuse would hang the machine with interrupts off rather
     * than fail, and a hang is much more expensive to diagnose than an error.
     */
    if (dst == src)
        return -EINVAL;

    u64 flags = spinlock_irqsave(&src->lock);
    struct list_head *pos;
    int r = 0;

    list_for_each(pos, &src->vma_list) {
        struct vma *v = list_entry(pos, struct vma, list);

        r = mm_add_vma(dst, v->start, v->end, v->prot, v->flags);
        if (r < 0)
            break;
    }
    spinlock_unlock_irqrestore(&src->lock, flags);
    return r;
}

/*
 * The child's entry point. It does not run the parent's code path from the top;
 * it iretq's straight back to the user's syscall return site with RAX = 0.
 */
static __noreturn void fork_child_start(void *arg)
{
    struct task *t = arg;

    klog_emit(KLOG_DEBUG, "process", "fork_child_start: pid=%u rip=%p rsp=%p",
          t->pid, (void *)(intptr_t)t->user_rip, (void *)(intptr_t)t->user_rsp);

    /*
     * RAX = 0 is the entire contract of fork's return value in the child.
     * Every other register is caller-saved across the syscall, so the
     * parent's own code has already promised not to rely on them.
     */
    t->thread_fn = NULL;
    t->thread_arg = NULL;
    /*
     * Restore the parent's callee-saved registers as well as the resume
     * point. ret_to_user() deliberately zeroes only the caller-saved set, so
     * rbx/rbp/r12-r15 would otherwise carry whatever the kernel call chain
     * left in them -- values the parent's compiled code still owns.
     */
    ret_to_user_regs(&t->user_fork_regs);
    __builtin_unreachable();
}

long sys_fork(const struct fork_regs *fr)
{
    struct task *me = current_task();
    struct address_space *child_mm;
    struct address_space *parent_mm;
    struct task *child;

    klog_emit(KLOG_DEBUG, "process", "sys_fork: called, current pid=%u", (int)me->pid);

    if (!me || !me->mm)
        return -EFAULT;

    parent_mm = me->mm;
    child_mm = mm_create();
    if (!child_mm)
        return -ENOMEM;

    /* Copy the user half of the page tables. The upper half is already
     * correct: mm_create() seeded it with the kernel's own mappings. */
    {
        u64 *src = (u64 *)phys_to_virt(parent_mm->pgd);
        u64 *dst = (u64 *)phys_to_virt(child_mm->pgd);

        for (unsigned i = 0; i < 256; i++) {
            if (!(src[i] & PTE_PRESENT))
                continue;
            phys_addr_t p = clone_table(src[i] & PTE_ADDR_MASK, 3);

            if (!p) {
                mm_put(child_mm);
                return -ENOMEM;
            }
            dst[i] = (src[i] & ~(PTE_ADDR_MASK | PTE_PRESENT)) | p |
                 PTE_PRESENT | PTE_USER;
        }
    }

    if (clone_vmas(child_mm, parent_mm) < 0) {
        mm_put(child_mm);
        return -ENOMEM;
    }

    /* The bookkeeping fields the VMA list does not carry. */
    child_mm->start_brk = parent_mm->start_brk;
    child_mm->brk = parent_mm->brk;
    child_mm->stack_top = parent_mm->stack_top;
    child_mm->mmap_base = parent_mm->mmap_base;
    child_mm->mmap_next = parent_mm->mmap_next;
    child_mm->start_code = parent_mm->start_code;
    child_mm->end_code = parent_mm->end_code;
    child_mm->start_data = parent_mm->start_data;
    child_mm->end_data = parent_mm->end_data;
    child_mm->tls_ptr = parent_mm->tls_ptr;
    child_mm->tls_size = parent_mm->tls_size;

    child = task_alloc(me->comm, child_mm);
    if (!child) {
        mm_put(child_mm);
        return -ENOMEM;
    }

    /*
     * task_alloc() takes its own reference on the address space, so the
     * mm_create() reference is spent here. Skipping this left the child's
     * mm at refcount 2, and exit drops only one: every fork leaked the whole
     * copied address space (page tables and all eagerly copied frames), which
     * is why long-running shells that fork per command exhausted memory.
     */
    mm_put(child_mm);

    if (fd_table_inherit(child, me, false) < 0) {
        task_put(child);
        return -ENOMEM;
    }

    task_inherit(child, me);
    child->ppid = me->tgid;
    child->pgid = me->pgid;
    child->sid = me->sid;
    child->parent = me;

    /* Resume where the parent was suspended. */
    child->user_fork_regs = *fr;
    child->user_rip = child->user_fork_regs.rip;
    child->user_rsp = child->user_fork_regs.rsp;
    child->user_rflags = child->user_fork_regs.rflags;
    /*
     * The user RFLAGS the parent's SYSCALL frame carries has IF clear:
     * SFMASK clears it on entry, and nothing re-sets it. A forked child
     * resumes through ret_to_user(), which does not run the user's
     * instructions first, so the bit stays clear and the child enters
     * ring 3 with interrupts off. The timer cannot fire, nothing can
     * preempt it, and the child never returns from its own syscall --
     * the parent blocks in wait4 forever.
     *
     * The bit is restored by iretq on every normal return to user space,
     * which is why the parent is fine: it runs its own instructions,
     * hits its own SYSCALL, and the entry path re-clears IF from the
     * RFLAGS the CPU itself loads. The child has no such trip.
     */
    child->user_rflags |= (1ULL << 9);
    child->thread_fn = fork_child_start;
    child->thread_arg = child;

    signal_inherit(child, me, false, false);
    u64 flags = spinlock_irqsave(&task_all_lock);

    list_add_tail(&child->sibling, &me->children);
    /* Take a reference for the parent's children list. */
    refcount_inc(&child->refs);
    spinlock_unlock_irqrestore(&task_all_lock, flags);

    /* The child does not run until the parent blocks or is preempted, so
     * the parent's return value is not yet at risk. */
    sched_add(child);
    return (long)child->pid;
}

/* ----------------------------------------------------------------- clone ----- */

static long clone_task(u64 flags, u64 child_stack, u64 parent_tid, u64 child_tid,
                       u64 tls, u64 caller_rip, u64 caller_rsp,
                       u64 caller_rflags, const struct fork_regs *fr,
                       u64 start, u64 start_arg)
{
    const u64 supported = CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND |
                          CLONE_THREAD | CLONE_SETTLS | CLONE_PARENT_SETTID |
                          CLONE_CHILD_CLEARTID | CLONE_CHILD_SETTID;
    struct task *me = current_task();
    struct address_space *new_mm;
    struct task *child;
    bool do_copy = !(flags & CLONE_VM);

    if (!me || !me->mm)
        return -EFAULT;
    if (!fr || (flags & ~supported))
        return -EINVAL;
    if ((flags & CLONE_SIGHAND) && !(flags & CLONE_VM))
        return -EINVAL;
    if ((flags & CLONE_THREAD) &&
        (flags & (CLONE_VM | CLONE_SIGHAND)) != (CLONE_VM | CLONE_SIGHAND))
        return -EINVAL;
    if ((flags & CLONE_PARENT_SETTID) && !parent_tid)
        return -EFAULT;
    if ((flags & (CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID)) && !child_tid)
        return -EFAULT;
    if ((flags & CLONE_PARENT_SETTID) &&
        user_write_range_prepare(me->mm, parent_tid, sizeof(u32)) < 0)
        return -EFAULT;
    if (start && (!child_stack || !user_range_ok(me->mm, start, 1)))
        return -EFAULT;

    if (do_copy) {
        new_mm = mm_create();
        if (!new_mm)
            return -ENOMEM;

        u64 *src = (u64 *)phys_to_virt(me->mm->pgd);
        u64 *dst = (u64 *)phys_to_virt(new_mm->pgd);
        for (unsigned i = 0; i < 256; i++) {
            if (!(src[i] & PTE_PRESENT))
                continue;
            phys_addr_t p = clone_table(src[i] & PTE_ADDR_MASK, 3);
            if (!p) {
                mm_put(new_mm);
                return -ENOMEM;
            }
            dst[i] = (src[i] & ~(PTE_ADDR_MASK | PTE_PRESENT)) | p |
                     PTE_PRESENT | PTE_USER;
        }
        if (clone_vmas(new_mm, me->mm) < 0) {
            mm_put(new_mm);
            return -ENOMEM;
        }
        new_mm->start_brk = me->mm->start_brk;
        new_mm->brk = me->mm->brk;
        new_mm->stack_top = me->mm->stack_top;
        new_mm->mmap_base = me->mm->mmap_base;
        new_mm->mmap_next = me->mm->mmap_next;
        new_mm->start_code = me->mm->start_code;
        new_mm->end_code = me->mm->end_code;
        new_mm->start_data = me->mm->start_data;
        new_mm->end_data = me->mm->end_data;
        new_mm->tls_ptr = me->mm->tls_ptr;
        new_mm->tls_size = me->mm->tls_size;
    } else {
        new_mm = me->mm;
    }

    child = task_alloc(me->comm, new_mm);
    if (!child) {
        if (do_copy)
            mm_put(new_mm);
        return -ENOMEM;
    }
    if (do_copy)
        mm_put(new_mm);

    if ((flags & (CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID)) &&
        user_write_range_prepare(new_mm, child_tid, sizeof(u32)) < 0) {
        task_put(child);
        return -EFAULT;
    }

    u64 user_stack = child_stack;
    if (start) {
        u64 return_address = 0;
        user_stack = ALIGN_DOWN(child_stack, 16) - sizeof(u64);
        if (user_memory_write(new_mm, user_stack, &return_address,
                              sizeof(return_address),
                              VM_READ | VM_WRITE | VM_USER) < 0) {
            task_put(child);
            return -EFAULT;
        }
    }

    if (fd_table_inherit(child, me, (flags & CLONE_FILES) != 0) < 0) {
        task_put(child);
        return -ENOMEM;
    }

    task_inherit(child, me);
    child->tgid = (flags & CLONE_THREAD) ? me->tgid : child->pid;
    child->ppid = (flags & CLONE_THREAD) ? me->ppid : me->tgid;
    child->pgid = me->pgid;
    child->sid = me->sid;
    child->parent = me;
    if (flags & CLONE_SETTLS)
        child->fs_base = tls;

    child->user_fork_regs = *fr;
    child->user_rip = start ? start : caller_rip;
    child->user_rsp = start ? user_stack : (child_stack ? child_stack : caller_rsp);
    child->user_rflags = caller_rflags | (1ULL << 9);
    child->user_fork_regs.rip = child->user_rip;
    child->user_fork_regs.rsp = child->user_rsp;
    child->user_fork_regs.rflags = child->user_rflags;
    if (start)
        child->user_fork_regs.rdi = start_arg;
    if (flags & CLONE_CHILD_CLEARTID)
        child->clear_child_tid = child_tid;

    if (flags & CLONE_CHILD_SETTID) {
        u32 tid = child->tid;
        if (user_memory_write(new_mm, child_tid, &tid, sizeof(tid),
                              VM_READ | VM_WRITE | VM_USER) < 0) {
            task_put(child);
            return -EFAULT;
        }
    }
    if ((flags & CLONE_PARENT_SETTID) &&
        copy_to_user(parent_tid, &child->tid, sizeof(child->tid)) < 0) {
        task_put(child);
        return -EFAULT;
    }

    child->thread_fn = fork_child_start;
    child->thread_arg = child;
    signal_inherit(child, me, (flags & CLONE_SIGHAND) != 0,
                   (flags & CLONE_THREAD) != 0);
    u64 child_flags = spinlock_irqsave(&task_all_lock);
    list_add_tail(&child->sibling, &me->children);
    refcount_inc(&child->refs);
    spinlock_unlock_irqrestore(&task_all_lock, child_flags);
    sched_add(child);
    return (long)child->tid;
}

long sys_clone(u64 flags, u64 child_stack, u64 parent_tid, u64 child_tid, u64 tls,
               u64 caller_rip, u64 caller_rsp, u64 caller_rflags,
               const struct fork_regs *fr)
{
    return clone_task(flags, child_stack, parent_tid, child_tid, tls,
                      caller_rip, caller_rsp, caller_rflags, fr, 0, 0);
}

long sys_thread_create(u64 start, u64 arg, u64 child_stack, u64 tls,
               u64 parent_tid, u64 child_tid, const struct fork_regs *fr)
{
    if (!fr)
        return -EINVAL;
    return clone_task(CLONE_VM | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
                      CLONE_SETTLS | CLONE_PARENT_SETTID |
                      CLONE_CHILD_SETTID | CLONE_CHILD_CLEARTID,
                      child_stack, parent_tid, child_tid, tls,
                      fr->rip, fr->rsp, fr->rflags, fr, start, arg);
}

/* ----------------------------------------------------------------- exec ------ */

/*
 * Build the initial user stack.
 *
 * From the top down: the string area, then the vector (argc, argv pointers, a
 * NULL, envp pointers, a NULL, and the auxiliary vector). The auxiliary vector
 * is not optional decoration — a dynamic loader reads AT_PHDR from it to find
 * the program headers, and libc reads AT_PAGESZ, so a process whose auxv is
 * empty cannot start even with a correct entry point.
 */
static __noreturn void process_user_start(void *arg);

static int count_user_strings(u64 array, char *buf, char **out, u64 max,
                  size_t bufbytes, size_t *used)
{
    u64 i = 0;
    size_t off = 0;

    if (!array) {
        out[0] = NULL;
        return 0;
    }

    for (;;) {
        if (i >= max)
            return -E2BIG;
        u64 ptr = 0;

        if (copy_from_user(&ptr, array + i * 8, 8) < 0)
            return -EFAULT;
        if (ptr == 0)
            break;
        if (off + MAX_ARG_LEN + 1 > bufbytes)
            return -E2BIG;
        long n = copy_string_from_user(buf + off, ptr, MAX_ARG_LEN);

        if (n < 0)
            return (int)n;
        out[i] = buf + off;
        off += (size_t)n + 1;
        i++;
    }
    out[i] = NULL;
    *used = off;
    return (int)i;
}

static int build_user_stack(struct address_space *mm, char *const argv[],
                char *const envp[], const struct elf_info *info,
                u64 *out_sp)
{
    u64 argc = 0, envc = 0;
    /* The relocated addresses of the strings, kept in kernel arrays: the
     * caller's argv is `char *const` and must not be written back to. */
    u64 argv_at[MAX_EXEC_ARGS + 1];
    u64 envp_at[MAX_EXEC_ARGS + 1];
    size_t strbytes = 0;
    u64 abi_version = KERNEL_ABI_VERSION;

    while (argv && argv[argc]) {
        strbytes += strlen(argv[argc]) + 1;
        argc++;
    }
    while (envp && envp[envc]) {
        strbytes += strlen(envp[envc]) + 1;
        envc++;
    }

    /* Eleven auxiliary entries, each a key/value pair. */
    const u32 aux_count = 11;
    u64 vec_words = 1 + (argc + 1) + envc + 1 + 2 * aux_count;
    u64 str_area = ALIGN_UP(strbytes ? strbytes : 1, 16);
    u64 vec_bytes = ALIGN_UP(vec_words * 8, 16);
    u64 sp = ALIGN_DOWN(USER_STACK_TOP - str_area - vec_bytes, 16);

    /* Copy the strings to the top of the stack first, so the pointers the
     * vector holds are known before the vector is written. */
    u64 str_top = sp + vec_bytes + str_area;
    u64 cursor = str_top;

    for (u64 i = 0; i < argc; i++) {
        size_t n = strlen(argv[i]) + 1;

        cursor -= n;
        if (user_memory_write(mm, (virt_addr_t)cursor, argv[i], n,
                      VM_READ | VM_WRITE) < 0)
            return -EFAULT;
        argv_at[i] = cursor;
    }
    for (u64 i = 0; i < envc; i++) {
        size_t n = strlen(envp[i]) + 1;

        cursor -= n;
        if (user_memory_write(mm, (virt_addr_t)cursor, envp[i], n,
                      VM_READ | VM_WRITE) < 0)
            return -EFAULT;
        envp_at[i] = cursor;
    }

    /* AT_RANDOM points at 16 bytes of kernel-supplied entropy. It has to
     * live in the process's own address space, so it is written to the
     * stack rather than to some shared page. */
    u64 random_addr = ALIGN_DOWN(sp - 16, 16);
    u64 random_val = tsc_read() ^ ((u64)(uintptr_t)mm << 12);

    if (user_memory_write(mm, (virt_addr_t)random_addr, &random_val,
                  sizeof(random_val), VM_READ | VM_WRITE) < 0)
        return -EFAULT;

    u64 p = sp;
    int rc = 0;

#define STACK_PUT(word)                                                     \
    do {                                                               \
        if (rc == 0 &&                                            \
            user_memory_write(mm, (virt_addr_t)p, &(word), 8,      \
                      VM_READ | VM_WRITE) < 0)            \
            rc = -EFAULT;                                    \
        p += 8;                                                   \
    } while (0)

    STACK_PUT(argc);
    for (u64 i = 0; i < argc; i++)
        STACK_PUT(argv_at[i]);
    {
        u64 zero = 0;

        STACK_PUT(zero);
    }
    for (u64 i = 0; i < envc; i++)
        STACK_PUT(envp_at[i]);
    {
        u64 zero = 0;

        STACK_PUT(zero);
    }

    {
        struct {
            u32 key;
            u64 val;
        } aux[aux_count];
        u32 n = 0;

        aux[n].key = AT_PHDR;   aux[n++].val = info->phdr_vaddr;
        aux[n].key = AT_PHNUM;  aux[n++].val = info->phdr_count;
        aux[n].key = AT_PAGESZ; aux[n++].val = PAGE_SIZE;
        aux[n].key = AT_BASE;   aux[n++].val = 0;  /* no interpreter */
        aux[n].key = AT_ENTRY;  aux[n++].val = info->entry;
        aux[n].key = AT_UID;    aux[n++].val = 0;
        aux[n].key = AT_EUID;   aux[n++].val = 0;
        aux[n].key = AT_GID;    aux[n++].val = 0;
        aux[n].key = AT_RANDOM; aux[n++].val = random_addr;
        aux[n].key = AT_ABI_VERSION; aux[n++].val = abi_version;
        aux[n].key = AT_NULL;   aux[n++].val = 0;

        for (u32 i = 0; i < n && rc == 0; i++) {
            u32 key = aux[i].key;
            u64 val = aux[i].val;

            if (user_memory_write(mm, (virt_addr_t)p, &key, 4,
                          VM_READ | VM_WRITE) < 0) {
                rc = -EFAULT;
                break;
            }
            p += 8;
            if (user_memory_write(mm, (virt_addr_t)p, &val, 8,
                          VM_READ | VM_WRITE) < 0) {
                rc = -EFAULT;
                break;
            }
            p += 8;
        }
    }
#undef STACK_PUT

    if (rc < 0)
        return rc;

    *out_sp = sp;
    return 0;
}

/*
 * Reject a thread pointer this kernel is not willing to install.
 *
 * The value checked here is elf.c's, and elf.c is where the arithmetic lives:
 * mm->tls_ptr is ALIGN_UP(p_vaddr + p_memsz, p_align), *not* the unaligned
 * end of the block. That distinction is the one in §3 of STATE.md and it
 * cannot be re-checked from this side, because neither `mm` nor `elf_info`
 * carries p_align -- a p_align of 1 is legal for a block of chars, so the
 * kernel genuinely cannot tell an aligned thread pointer from an unaligned one
 * by looking at the number. What it *can* do is refuse the states that are
 * wrong regardless of alignment, so they fail here where there is a log line
 * rather than in ring 3 where there is none:
 *
 *   - a block with bytes in it and no thread pointer. libc's crt1 asks the
 *     kernel for the pointer and refuses to start when the answer is 0, so
 *     this is caught with a diagnosis instead of by a #PF on the first
 *     `%fs:-16` access;
 *   - a thread pointer with no block behind it, which is a loader that
 *     computed one and forgot to store it;
 *   - a thread pointer at or below the block's own size, so `tp - tls_size`
 *     -- the first byte of the block, which is what the negative-displacement
 *     addressing is measured against -- would underflow into the top of the
 *     address space;
 *   - a thread pointer outside the user half. MSR_FS_BASE is per-CPU and
 *     shared with whatever runs next, so a base that #GPs every access through
 *     it leaves the machine unable to run any process until something else
 *     writes it. syscall.c's fs_base_acceptable() enforces the same rule on
 *     the arch_prctl path; this is the exec path's copy of it.
 *
 * Not checked, and deliberately so: that the pointer is p_align-aligned. See
 * above -- it is not derivable here, and inventing a fixed alignment
 * requirement would be a false invariant rather than a check.
 */
static int exec_thread_pointer_ok(const struct address_space *mm)
{
    if (mm->tls_size == 0)
        /* No PT_TLS. 0 is the honest answer and is what libc treats as
         * "this image has no __thread storage", not a missing value. */
        return mm->tls_ptr == 0 ? 0 : -EINVAL;

    if (mm->tls_ptr == 0)
        return -EINVAL;
    if (mm->tls_ptr < mm->tls_size)
        return -EINVAL;
    if (mm->tls_ptr >= USER_ADDRESS_MAX)
        return -EINVAL;
    return 0;
}

/*
 * The thread pointer must survive the trip from `mm` to the per-task field
 * unchanged. These are widths, not values, which is the only part of the
 * contract a _Static_assert can express -- but it is the part that fails
 * silently: a narrowed field would still compile, still assign, and would
 * truncate a 64-bit thread pointer to 32 bits, and every access through it
 * would land somewhere in the middle of nowhere rather than faulting at the
 * assignment.
 */
STATIC_ASSERT(sizeof(virt_addr_t) == sizeof(u64),
          "the thread pointer is a 64-bit address; virt_addr_t must be too");
STATIC_ASSERT(sizeof(((struct address_space *)0)->tls_ptr) ==
          sizeof(((struct task *)0)->fs_base),
          "mm->tls_ptr and task::fs_base must be the same width, or the "
          "thread pointer is truncated on its way to MSR_FS_BASE");

/*
 * The PGD has to reach CR3 whole.
 *
 * write_cr3() takes a u64 and phys_addr_t is a uint64_t, so the store itself
 * cannot truncate; what a narrower field *can* do is be a 32-bit number that
 * happens to hold the low half of a PML4 allocated above 4 GiB, which on this
 * machine means 0 for every one of them -- a PML4 at physical 0, which is not
 * mapped as a PML4 by anything, so every subsequent access through the
 * recursive map lands on the first byte of physical memory. The width is the
 * whole of the difference between "the address space is published" and "the
 * address space is published as zero", and it is invisible in the source: the
 * assignment and the load are both correct at whatever width they are.
 */
STATIC_ASSERT(sizeof(((struct address_space *)0)->pgd) == sizeof(u64),
          "mm->pgd must be 64 bits: a 32-bit PML4 physical address silently "
          "becomes 0 above the 4 GiB mark, and CR3 = 0 publishes no address "
          "space at all");
STATIC_ASSERT(sizeof(((struct task *)0)->mm) == sizeof(void *),
          "task::mm must hold a pointer, so t->mm->pgd reads the live PML4 "
          "rather than a copy that can go stale");

int exec_load_and_run(struct task *t, const void *image, size_t size,
              const char *name, char *const argv[], char *const envp[])
{
    struct address_space *new_mm;
    struct elf_info info;
    u64 sp = 0;
    int r;

    if (!t)
        return -EINVAL;
    if (!name)
        return -EINVAL;

    new_mm = mm_create();
    if (!new_mm)
        return -ENOMEM;

    r = elf_load(new_mm, image, size, 0, &info);
    if (r < 0) {
        /* Say what failed *before* releasing the address space.
         *
         * mm_put() tears down the page tables, and a fault inside that
         * teardown takes the machine down before anything gets here. The
         * error being returned is the entire diagnosis of why init does not
         * start, so it is written first, where it survives whatever the
         * teardown does next.
         */
        klog(KLOG_ERROR, "exec: elf_load failed: %d", r);
        mm_put(new_mm);
        return r;
    }

    /*
     * The stack is one VMA covering the whole region, with nothing mapped
     * inside it. The pages the initial frame occupies are faulted in by
     * user_memory_write below, and the rest of the stack is populated
     * lazily by the fault handler, which is both cheaper and what makes a
     * large stack cost nothing until it is used.
     */
    r = mm_add_vma(new_mm, (virt_addr_t)USER_STACK_BASE,
               (virt_addr_t)USER_STACK_TOP,
               VM_READ | VM_WRITE | VM_USER, VM_ANON);
    if (r < 0) {
        klog(KLOG_ERROR, "exec: stack VMA failed: %d", r);
        mm_put(new_mm);
        return r;
    }
    new_mm->stack_top = USER_STACK_TOP;

    r = build_user_stack(new_mm, argv, envp, &info, &sp);
    if (r < 0) {
        klog(KLOG_ERROR, "exec: user stack failed: %d", r);
        mm_put(new_mm);
        return r;
    }

    /* Checked before the old address space goes, so that a thread pointer
     * this kernel will not install fails with the process still exactly as
     * it was -- the same property every other failure above preserves. */
    r = exec_thread_pointer_ok(new_mm);
    if (r < 0) {
        klog(KLOG_ERROR,
             "exec: refusing thread pointer %#lx for a %lu-byte "
             "TLS block: %d", (unsigned long)new_mm->tls_ptr,
             (unsigned long)new_mm->tls_size, r);
        mm_put(new_mm);
        return r;
    }

    /*
     * The old address space is only dropped once the new one is complete,
     * so a failure above leaves the process exactly as it was.
     *
     * Note what this does *not* do: it does not put the old address space in
     * CR3, and it cannot. CR3 names whatever this CPU is running on, which at
     * this point is the old one, and exec_load_and_run() has no way to know
     * whether its caller is the scheduler starting a brand-new task (where
     * CR3 is the kernel's, and the task's PML4 is published by
     * context_switch) or a syscall on a running one (where CR3 is the old
     * process's, and nobody has published anything). It also must not switch
     * CR3 itself: on the scheduler's path there is nothing to switch *from*,
     * and switching there would unload the kernel's own address space while
     * the kernel is still running on it.
     *
     * So the old address space is simply released here and the caller is
     * responsible for having arranged CR3. The caller's half of that contract
     * is exec_enter_image() below.
     */
    /*
     * The task takes over the mm_create() reference directly rather than
     * mm_get()ing on top of it: 1 (create) + 1 (get) would leave two
     * references, and exit drops only one. Every exec leaked the freshly
     * loaded address space that way, which showed up in long-running
     * shells as a 256 KiB-per-command decay.
     */
    if (t->mm) {
        mm_put(t->mm);
        t->mm = NULL;
    }
    t->mm = new_mm;

    t->user_rip = info.entry;
    t->user_rsp = sp;
    t->user_rflags = USER_DEFAULT_RFLAGS;

    /*
     * The task's thread pointer comes from the image that was just loaded,
     * not from whatever the process had before: exec replaces the address
     * space, and the new image's PT_TLS block is somewhere else. Leaving
     * `fs_base` alone here would carry the *old* process's thread pointer
     * into the new address space, which for an exec of a fresh image is a
     * pointer into pages that no longer exist -- and for the very first
     * exec, when there was no old process, it would leave it at the zero
     * task_alloc() gave it.
     *
     * The value is elf.c's ALIGN_UP(p_vaddr + p_memsz, p_align), already
     * checked by exec_thread_pointer_ok() above. It is *not* loaded into
     * MSR_FS_BASE here: exec runs on the old CR3 with the new mm merely
     * built, and the register is written by the ring-3 return path
     * (`call task_load_fs_current` in ret_to_user) or by the process's own
     * arch_prctl once crt1 runs. Writing it here would put a user-space
     * address in a per-CPU register belonging to a process that is not
     * about to run.
     */
    t->fs_base = new_mm->tls_ptr;

    /*
     * The program name is `name`, the resolved one, and not `t->comm`.
     * comm is the *task* name, and an exec does not rename the task: PID 1
     * exec'ing `hello` is still the task called "init", so every execve of
     * every program from the same PID logged
     *
     *     exec: "init" entry 4013e0 sp 7fffffffef10 ...
     *
     * for an image that is not init. That is the line an executor reads to
     * find out which image was loaded, so it has to name the image. It is
     * `name` here rather than the caller's argv[0] because the container
     * lookup has already reduced the path to the one name that identifies
     * the entry, and that is the name that was actually matched.
     */
    klog(KLOG_INFO,
         "exec: \"%s\" for \"%s\" entry %#lx sp %#lx, thread pointer "
         "%#lx for a %lu-byte TLS block",
         name, t->comm, (unsigned long)t->user_rip,
         (unsigned long)t->user_rsp, (unsigned long)t->fs_base,
         (unsigned long)new_mm->tls_size);

    /*
     * thread_fn is *not* set here.
     *
     * It used to be, and it is the mechanism for a task's first entry into
     * user mode: task_trampoline reads it off the task and calls it, so a
     * task the scheduler has not run yet gets process_user_start, which
     * iretq's to user_rip. Only process_create_init() needs that, because it
     * is the only caller whose task has never been scheduled.
     *
     * execve's transfer does not go through the trampoline -- see
     * exec_enter_image() -- so for an execve the field is read by nobody.
     * Leaving it set is not merely dead weight: it is a second, unused way
     * for a task to reach ring 3, pointing at an entry point chosen by
     * whichever function last ran. The one caller that needs it sets it.
     */
    return 0;
}

static __noreturn void process_user_start(void *arg)
{
    struct task *t = arg;

    process_enter_user(t, t->user_rip, t->user_rsp);
}

__noreturn void process_enter_user(struct task *t, u64 entry, u64 sp)
{
    UNUSED(t);
    /*
     * iretq rather than sysretq: this is the first entry into ring 3 for
     * the process, and sysretq would require RFLAGS to have been built
     * with the reserved bit already in the right place and the frame
     * arranged for a return rather than an interrupt. The interrupt agent
     * owns that stub.
     */
    ret_to_user(entry, sp, USER_DEFAULT_RFLAGS, 0, 0);
    __builtin_unreachable();
}

/*
 * Publish the address space exec just built, then enter it. execve does not
 * return, and the two halves of "does not return" are separate and both are
 * load-bearing.
 *
 * ---------------------------------------------------------------- what was wrong
 *
 * exec_load_and_run() used to end at `return 0`. On success it had already
 * replaced t->mm with the new image's address space, and the syscall then
 * returned 0 to *the caller* -- the old program, resuming at the instruction
 * after its own SYSCALL. Two things were true at once and neither was a fault:
 *
 *   - CR3 still named the *old* address space. Nothing on the exec path wrote
 *     it. The scheduler writes CR3 in context_switch, and no context switch
 *     happens between execve's return and the caller resuming.
 *   - every user-address translation the kernel performs goes through
 *     t->mm -- copy_from_user(), user_range_ok(), and current_mm() in the
 *     fault handler, which *refuses* to act unless CR3 agrees with t->mm.
 *
 * So the old program kept executing, in the old address space, while the
 * kernel resolved its pointers in the new one. Measured on a KVM run of the
 * unfixed tree, at the first write(2) after the exec:
 *
 *     copy_from_user dst=.. src=40d580 n=34 | t->mm->pgd=bdc56000 CR3=bdc10000
 *     tty_write       buf=..  count=34      | t->mm->pgd=bdc56000 CR3=bdc10000
 *     (buffer: 34 zero bytes)
 *
 * src 0x40d580 is the caller's own stdio buffer, inside the *old* image's
 * [0x400000, 0x40e000). The new image is [0x400000, 0x40a000), so the page is
 * not there at all, user_copy() took its "page will not fault in" branch and
 * memset the destination -- and reported success. That is where the 250 NUL
 * bytes on the console came from: init's five banner writes (34+65+62+34+55)
 * each fetched through the wrong address space and each came back as zeroes.
 * No #PF, because the address is below USER_ADDRESS_MAX and the range check
 * never looks at a VMA; no panic, because nothing was actually broken as far
 * as the CPU was concerned. And the exec'd image was never entered at all: the
 * transfer existed only as t->thread_fn, which is read by task_trampoline --
 * a task's *first* entry -- and PID 1 was already past its own.
 *
 * ---------------------------------------------------------------- what this does
 *
 * In order, and the order is the whole point:
 *
 *   1. write_cr3(t->mm->pgd). Until this the CPU is running on the old PML4
 *      and every instruction above it -- including this function, and
 *      ret_to_user's frame construction -- resolves through the old tables.
 *      The new PML4 shares PML4 entries 256, 384 and 511 with the old one
 *      (mm_shared_pml4 in mm.c), so the kernel keeps running after the switch:
 *      direct map, vmalloc and the kernel window are the same physical tables.
 *
 *   2. Drop the reference the caller took on the old address space, which is
 *      the point at which it becomes safe to release: it is no longer named by
 *      CR3 and no longer reachable from t->mm. Releasing it before step 1
 *      would free the page tables the CPU is walking.
 *
 *   3. Check the invariant that the whole bug was a violation of, and stop
 *      the machine if it does not hold.
 *
 *   4. iretq into the new image, via the same ret_to_user the scheduler's
 *      first-entry path uses, so the thread pointer, the register clearing and
 *      the IRETQ frame are built in exactly one place.
 *
 * The kernel stack and the abandoned syscall frame are deliberately not
 * cleaned up. They are the same task's, at the same place, and the next entry
 * from ring 3 starts again at TSS.RSP0 and overwrites them; that is also what
 * Linux does, and the alternative -- unwinding a syscall frame that is about
 * to be abandoned -- has no way to know what the caller had open.
 */
static __noreturn void exec_enter_image(struct task *t,
                     struct address_space *old_mm)
{
    u64 want = t->mm->pgd;

    /*
     * The whole failure mode of the bug this replaces is "t->mm and CR3
     * disagree and the machine carries on". Checked *after* the write, so
     * that a store that did not land (a wrong field width, a macro that
     * compiled to something else) is caught here rather than as a fault
     * inside ret_to_user with a CR2 that says nothing about the cause.
     */
    write_cr3(want);
    if ((read_cr3() & ~0xFFFULL) != want)
        panic("exec: CR3 %#lx is not the address space just built, %#lx",
              (unsigned long)(read_cr3() & ~0xFFFULL), (unsigned long)want);

    /*
     * Safe now, and not one instruction earlier. mm_put() takes the
     * address space's own spinlock and walks the page tables through the
     * direct map, which is shared, so it works on either CR3 -- but the old
     * tables must not be *recycled* while they are still the ones the CPU is
     * translating with.
     */
    if (old_mm)
        mm_put(old_mm);

    process_enter_user(t, t->user_rip, t->user_rsp);
}

/* ---------------------------------------------------------------- init ------ */

/*
 * The linked-in blob is an *initrd container*, not a bare ELF.
 *
 * Passing it straight to the ELF loader hands elf_validate() the container's
 * four magic bytes where it expects 0x7f "ELF", so the load fails with
 * -ENOEXEC. A bare ELF is returned unchanged, so a caller holding one does not
 * have to know which form it has.
 *
 * This was inline in process_create_init() only. sys_execve() passed the raw
 * container to exec_load_and_run() and could therefore never succeed -- not on
 * a corrupt image, not on an unknown path, on any input at all. The failure was
 * silent until the execve error logging landed, which is the better order: the
 * bug was invisible while the code around it was also silent.
 */
/*
 * Find `name` in the initrd container and return its payload.
 *
 * Generalised from a lookup that only ever matched the literal "init", which is
 * what made `/init` the only program this kernel could ever run: `hello` is
 * built and placed in the same container by the same rule, and there was no way
 * to name it. The container already carries a name per entry and an entry
 * count; nothing about it was init-specific.
 *
 * `name` is matched whole against the entry name, with no path stripping done
 * here -- callers pass a bare program name. Deciding what a path means belongs
 * to whoever has a filesystem, and there is not one.
 */
static const unsigned char *initrd_find_program(const void *blob,
                        unsigned long blob_size,
                        const char *name,
                        unsigned long name_len,
                        unsigned long *out_size)
{
    const unsigned char *img = blob;
    unsigned long elf_size = blob_size;

    *out_size = 0;

    if (blob_size >= INITRD_HEADER_SIZE &&
        initrd_le64((const uint8_t *)img) == INITRD_MAGIC) {
        unsigned long total = initrd_le64((const uint8_t *)img + 16);
        unsigned int entries;
        unsigned long pos = INITRD_HEADER_SIZE;
        unsigned long payload;
        unsigned long off = 0, size = 0;
        int found = 0;

        if (total > blob_size || total < INITRD_HEADER_SIZE) {
            klog(KLOG_FATAL,
                 "initrd total_len %lu exceeds blob %lu",
                 total, blob_size);
            return NULL;
        }

        /*
         * The header records an entry count, and it has to: every entry's
         * offset is relative to the payload, while the payload follows the
         * index, so without a count the payload base is uncomputable. Walking
         * until a zero name_len -- the first guess at this -- reads the first
         * bytes of an ELF header as a 20-byte index entry and treats them as
         * one, which puts the payload base inside the file and yields a
         * garbage ELF that happens to pass the magic check some of the time.
         *
         * Entry names are not padded or aligned; the bytes follow the fixed
         * part immediately, so `pos` advances by exactly name_len.
         */
        entries = initrd_le32((const uint8_t *)img + 12);
        for (unsigned int e = 0; e < entries && pos + INITRD_ENTRY_SIZE <= total; e++) {
            unsigned int entry_name_len =
                initrd_le16((const uint8_t *)img + pos);
            unsigned long esz = initrd_le64((const uint8_t *)img + pos + 4);
            unsigned long eoff = initrd_le64((const uint8_t *)img + pos + 12);

            pos += INITRD_ENTRY_SIZE;
            if (entry_name_len == 0 || pos + entry_name_len > total)
                break;

            if (!found && entry_name_len == name_len &&
                !memcmp(img + pos, name, name_len)) {
                off = eoff;
                size = esz;
                found = 1;
            }
            pos += entry_name_len;
        }
        payload = pos;

        if (!found) {
            klog(KLOG_DEBUG,
                 "initrd has no entry named \"%.*s\" (%lu bytes)",
                 (int)name_len, name, blob_size);
            return NULL;
        }
        if (off + size > total) {
            klog(KLOG_FATAL,
                 "initrd \"init\" payload out of range: off %lu size %lu",
                 off, size);
            return NULL;
        }

        img = img + payload + off;
        elf_size = size;
    }

    *out_size = elf_size;
    return img;
}

struct task *process_create_init(void)
{
    static char arg0_init[] = "init";
    static char arg0_sh[] = "/bin/sh";
    char *argv[] = { arg0_init, NULL };
    char *envp[] = { NULL };
    struct task *t;

    UNUSED(arg0_sh);

    t = task_alloc("init", NULL);
    if (!t) {
        klog(KLOG_FATAL, "cannot allocate the init task");
        return NULL;
    }

    if (setup_console_fds(t) < 0) {
        task_put(t);
        return NULL;
    }

    /*
     * The image is linked into the kernel by the build. If it is missing
     * the link fails rather than producing a kernel that boots to a panic.
     */
    if (init_image_size == 0) {
        klog(KLOG_FATAL, "no init image linked into the kernel");
        task_put(t);
        return NULL;
    }

    unsigned long elf_size = 0;
    const unsigned char *elf = initrd_find_program(init_image,
                           init_image_size,
                           "init", 4,
                           &elf_size);

    if (!elf) {
        task_put(t);
        return NULL;
    }

    if (exec_load_and_run(t, elf, elf_size, "init", argv, envp) < 0) {
        klog(KLOG_FATAL, "cannot load the init image");
        task_put(t);
        return NULL;
    }

    /*
     * The one caller that needs the trampoline. This task has never been
     * scheduled, so task_trampoline() is what will reach ring 3 for it:
     * context_switch() publishes the PML4, the trampoline calls this, and
     * process_enter_user() iretq's to the entry. exec_load_and_run() does not
     * set it -- see the note there -- because for an execve the control
     * transfer is exec_enter_image()'s and this field would be read by nobody.
     */
    t->thread_fn = process_user_start;
    t->thread_arg = t;

    /* PID 1 by definition; task_alloc() handed out something else. */
    t->pid = 1;
    t->tid = 1;
    t->tgid = 1;
    t->pgid = 1;
    t->sid = 1;
    t->ppid = 0;
    t->parent = t;  /* init is its own parent */
    t->state = TASK_NEW;

    sched_add(t);
    klog(KLOG_INFO, "init task created, entry %#lx", t->user_rip);
    return t;
}

/*
 * execve(2), minus the "which task" question.
 *
 * The only reason this is not the syscall body itself is that taking the task
 * as a parameter makes the failure paths inspectable without a live userspace
 * process: each of them returns an errno and nothing else, so a path taken only
 * by a failing execve produces no evidence at all until something is already
 * broken. Every one below writes a line before it returns, which is what makes
 * "init got -ENOEXEC" distinguishable from "init never called execve".
 *
 * Safety of the logging itself, since it runs on the failure path and a
 * diagnostic that takes the machine down destroys the diagnosis:
 *
 *   - klog_emit() allocates nothing. It formats into two fixed stack buffers
 *     (512 and 640 bytes) and truncates rather than overflowing, so it is safe
 *     where an allocator failure is the reason for the error being reported.
 *   - console_write() takes its own lock internally, and no lock is held at
 *     any point below: the spinlock scopes in copy_string_from_user() and
 *     exec_load_and_run() have all been released by the time any of these
 *     lines runs.
 *   - nothing here calls back into the process, exec or syscall layers, so
 *     there is no path from a log line back to execve.
 *   - the only string printed is `kpath`, and only after copy_string_from_user()
 *     has returned non-negative, which is the only outcome that guarantees it
 *     is NUL-terminated. copy_string_from_user() leaves the buffer untouched
 *     when it fails with -EFAULT, so printing it there would read uninitialised
 *     stack -- not a fault, but garbage in the one line that has to be right.
 */
static long execve_common(struct task *t, u64 path, u64 argv, u64 envp)
{
    /* Two staging buffers: argv strings and envp strings, so the two
     * copies of a long argument cannot run into each other. */
    char argv_buf[MAX_EXEC_ARGS][MAX_ARG_LEN];
    char envp_buf[MAX_EXEC_ARGS][MAX_ARG_LEN];
    char kpath[MAX_ARG_LEN];
    char *kargv[MAX_EXEC_ARGS + 1];
    char *kenvp[MAX_EXEC_ARGS + 1];
    const char *prog;
    size_t prog_len;
    size_t used = 0;
    long n;

    if (!t || !t->mm) {
        klog(KLOG_ERROR,
             "execve: called by a task with no address space");
        return -ESRCH;
    }

    n = copy_string_from_user(kpath, path, sizeof(kpath));
    if (n < 0) {
        /* No path in the message: see the note above. */
        klog(KLOG_ERROR,
             "execve: pid %u path is not a readable user string: %ld",
             t->pid, n);
        return (int)n;
    }

    /*
     * There is no filesystem, so the set of executables is exactly what the
     * initrd container carries. Resolve the path to the bare program name in
     * it, and let the container decide whether that name exists.
     *
     * This used to accept only "/init", "/bin/init" and "/sbin/init", on the
     * stated grounds that "there is exactly one executable: the image linked
     * into the kernel". That was true of the *old* lookup, which matched the
     * literal name "init" while walking the container and so could not find
     * anything else -- `hello` is built by the same Makefile rule and placed in
     * the same container, and there was no way to name it. The container has
     * always carried a name per entry; only the comparison was init-specific.
     *
     * Only the final component is significant. There is no filesystem to give
     * a leading "/" or a directory any meaning, so "/hello", "hello" and
     * "/bin/hello" all name the same program, which is the convention every
     * libc's exec of its own init already assumes.
     */
    prog = kpath;
    for (char *slash = strrchr(kpath, '/'); slash; slash = strrchr(slash + 1, '/')) {
        prog = slash + 1;
        break;
    }
    prog_len = strlen(prog);

    if (prog_len == 0) {
        klog(KLOG_ERROR,
             "execve: pid %u asked for \"%s\", which names no program",
             t->pid, kpath);
        return -ENOENT;
    }

    memset(kargv, 0, sizeof(kargv));
    memset(kenvp, 0, sizeof(kenvp));

    /*
     * execve(2) passes argv through exactly as the caller supplied it. The
     * kernel does not rewrite argv[0] to the path: a shell or init sets
     * argv[0] itself, and execve must not shift the vector. The old code
     * prefixed the path and copied the caller's vector beneath it, so
     * `run snake 10 8 5` arrived as
     *   {path, "snake", "10", "8", "5"}
     * and the program's first argument was its own name.
     */
    n = count_user_strings(argv, &argv_buf[0][0], kargv, MAX_EXEC_ARGS,
                   MAX_EXEC_ARGS * MAX_ARG_LEN, &used);
    if (n < 0) {
        klog(KLOG_ERROR,
             "execve: pid %u \"%s\" argv is unreadable or too long: "
             "%ld", t->pid, kpath, n);
        return n;
    }
    if (n == 0) {
        /* An empty vector is not a useful argv; at least name the program. */
        strlcpy(argv_buf[0], kpath, MAX_ARG_LEN);
        kargv[0] = argv_buf[0];
        kargv[1] = NULL;
    }

    n = count_user_strings(envp, &envp_buf[0][0], kenvp, MAX_EXEC_ARGS,
                   MAX_EXEC_ARGS * MAX_ARG_LEN, &used);
    if (n < 0) {
        klog(KLOG_ERROR,
             "execve: pid %u \"%s\" envp is unreadable or too long: "
             "%ld", t->pid, kpath, n);
        return n;
    }

    struct address_space *old_mm = NULL;

    /* Unwrap the container here too. This used to pass init_image straight
     * through, so elf_validate() saw the container's magic instead of
     * 0x7f "ELF" and every execve returned -ENOEXEC -- on every input, not
     * just a bad one. Nothing below this point can succeed without it. */
    unsigned long elf_size = 0;
    const unsigned char *elf = NULL;
    void *fs_image = NULL;
    size_t fs_image_size = 0;

    /*
     * The root filesystem is authoritative when it is mounted: execve("/bin/hello")
     * names a file there, and that file is the program. The embedded initrd is
     * still the bootstrap (it carries init before any filesystem is available)
     * and remains the fallback for a bare name, which is what the runtime test
     * image relies on when it boots without a filesystem drive.
     */
    if (vfs_mounted()) {
        struct vfs_dentry *base = vfs_cwd();
        struct vfs_dentry *d = NULL;
        bool is_reg = false;

        if (vfs_path_lookup(kpath, base, &d) == 0)
            is_reg = (d->d_inode->mode & VFS_IFMT) == VFS_IFREG;
        if (d)
            vfs_dentry_put(d);
        vfs_dentry_put(base);

        if (is_reg) {
            void *buf = NULL;
            size_t size = 0;

            if (vfs_read_all_path(kpath, &buf, &size) == 0) {
                elf = buf;
                elf_size = size;
                fs_image = buf;
                fs_image_size = size;
            }
        }
    }

    if (!elf) {
        elf = initrd_find_program(init_image,
                                  init_image_size,
                                  prog, prog_len,
                                  &elf_size);
    }

    if (!elf)
        return -ENOENT;

    old_mm = t->mm;
    /*
     * `old_mm` is the address space this process is running on, and it has to
     * outlive exec_load_and_run() by exactly as long as it takes to switch
     * CR3 away from it -- which is not this function's job, because this
     * function also serves process_create_init(), where the caller is the
     * scheduler, CR3 is the kernel's, and switching it here would unload the
     * kernel's own address space out from under the kernel.
     *
     * Taken before the call and released in exec_enter_image() after the
     * write_cr3(), so the old tables are never recyclable while CR3 still
     * names them. That ordering is the invariant; the reference count is only
     * how it is kept.
     */
    if (t->mm)
        mm_get(t->mm);

    n = exec_load_and_run(t, elf, elf_size, prog, kargv, kenvp);

    /*
     * exec_load_and_run() copies the segments and the initial stack into the
     * new address space before it returns, so the image read from the
     * filesystem is no longer needed on either path.
     */
    if (fs_image)
        kfree(fs_image, fs_image_size ? fs_image_size : 1);

    if (n < 0) {
        /* exec_load_and_run() logs the stage that failed; this line adds
         * the two things it has no way to know -- who asked, and for
         * what -- so the pair reads as a cause rather than a symptom. */
        klog(KLOG_ERROR,
             "execve: pid %u \"%s\" failed to load: %ld",
             t->pid, kpath, n);
        if (t->mm == old_mm)
            mm_put(old_mm);
        return n;
    }

    /*
     * Success, and from here execve does not return to its caller: the old
     * image is gone and its return address is meaningless. exec_enter_image()
     * publishes the new PML4, releases old_mm, and iretq's into the new
     * entry.
     *
     * There is deliberately no `return 0` on this path, and that is the fix:
     * returning 0 was what resumed the *old* program with the kernel now
     * resolving its pointers in the new address space. See exec_enter_image()
     * for the measurement that pinned it.
     */
    process_end_other_threads(t, 0, 0);
    fd_close_on_exec(t);
    signal_exec_reset(t);
    exec_enter_image(t, old_mm);
}

long sys_execve(u64 path, u64 argv, u64 envp)
{
    return execve_common(current_task(), path, argv, envp);
}

/* ------------------------------------------------- fatal-fault termination -- */

/*
 * process_terminate_from_fault - the process half of the exception layer.
 *
 * A ring-3 exception that is fatal to the process is raised as its signal.
 * Until signals existed this killed the process here, so *any* such fault — a
 * bad userspace instruction, a wild pointer dereference — had no way to reach a
 * handler. The signal is only marked pending: the exception layer returns, and
 * the interrupt exit delivers it, which runs the default action (terminate, with
 * the signal recorded for wait4) or a handler the process installed.
 *
 * Called from the exception handler, i.e. from interrupt context, on the
 * faulting task's own kernel stack.
 */
void process_terminate_from_fault(struct interrupt_frame *frame)
{
    struct task *t = current_task();
    int signo;

    switch (frame->vector) {
    case VECTOR_DIVIDE_ERROR:
    case VECTOR_SIMD_FP_ERROR:
        signo = SIGFPE;
        break;
    case VECTOR_INVALID_OPCODE:
        signo = SIGILL;
        break;
    case VECTOR_BREAKPOINT:
        signo = SIGTRAP;
        break;
    default:
        /* #GP, #SS, #NP, #AC, and anything else a ring-3 access can raise. */
        signo = SIGSEGV;
        break;
    }

    if (!t) {
        /*
         * No current task means the fault arrived before the scheduler had
         * one, which a ring-3 fault cannot do. Treat it as a kernel fault.
         */
        panic("user fault with no current task: vector %lu rip 0x%lx",
              (unsigned long)frame->vector, (unsigned long)frame->rip);
    }

    klog_emit(KLOG_WARN, "process",
              "pid %u fatal exception vector %lu raises sig %d at rip 0x%lx",
              t->pid, (unsigned long)frame->vector, signo,
              (unsigned long)frame->rip);

    signal_send(t, signo);
}
