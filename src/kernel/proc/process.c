/*
 * process.c - the first process, and how processes end. The rest of their life is in fork.c,
 * exec.c and wait.c, open files and descriptors are in file.c, and memory is in mm/.
 */
#include <initrd.h>
#include <interrupt.h>
#include <klog.h>
#include <panic.h>
#include <process.h>
#include <sched.h>
#include <signals.h>
#include <task.h>
#include <tty.h>
#include <uapi/errno.h>

KLOG_SUBSYSTEM("process");

/* ---------------------------------------------------------------- init ------ */

/* Give the first process the console on 0/1/2. Every other one gets its
 * descriptors from its parent. */
static int setup_console_fds(struct task *t)
{
    for (int i = 0; i < 3; i++) {
        struct file *f;
        int fd = tty_open_file(&console_tty, O_RDWR | O_NOCTTY, &f);

        if (fd < 0)
            return fd;
        fd = fd_install(t, f, 0);
        if (fd < 0) {
            file_put(f);
            return fd;
        }
        if (fd != i)
            return -EMFILE;
    }
    return 0;
}

/* A task that runs for the first time comes here from task_trampoline(). */
static __noreturn void init_start(void *arg)
{
    (void)arg;
    process_enter_image();
}

struct task *process_create_init(void)
{
    struct task *t = task_alloc("init", NULL);
    const void *image;
    size_t size = 0;

    if (!t) {
        klog(KLOG_FATAL, "cannot allocate the init task");
        return NULL;
    }
    image = initrd_find("init", &size);
    if (!image) {
        klog(KLOG_FATAL, "there is no init in the initrd");
    } else if (setup_console_fds(t) == 0 && process_load_init(t, image, size) == 0) {
        t->thread_fn = init_start;
        /* PID 1 by definition; task_alloc() gave it another one. It leads a session, whose
         * terminal is the console, and is its own parent. */
        t->pid = t->tid = t->tgid = t->pgid = t->sid = 1;
        t->ppid = 0;
        t->parent = t;
        t->state = TASK_NEW;
        console_tty.session = t->sid;
        console_tty.foreground = t->pgid;
        sched_add(t);
        klog(KLOG_INFO, "init task created, entry %#lx", t->user_rip);
        return t;
    } else {
        klog(KLOG_FATAL, "cannot start init");
    }
    task_put(t);
    return NULL;
}

/* ----------------------------------------------------------------- exit ----- */

__noreturn void sys_exit(int code)
{
    task_exit_current(code);
    __builtin_unreachable();
}

__noreturn void process_exit_group(int code, int term_signal)
{
    struct task *me = current_task();

    if (!me)
        panic("process_exit_group with no current task");
    signal_end_group(me, code, term_signal);
    task_exit_current(me->process->exit_code);
    __builtin_unreachable();
}

__noreturn void sys_exit_group(int code)
{
    process_exit_group(code, 0);
}

/*
 * An exception in a program that is fatal to it, as its signal. It is only marked as pending:
 * the interrupt returns to the program through signal delivery, which runs a handler or ends
 * the process. Called on the kernel stack of the thread that faulted.
 */
void process_terminate_from_fault(struct interrupt_frame *frame, long error)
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
        /* #GP, #SS, #NP, #AC, and anything else a ring-3 access can raise. A mapping that
         * is fine, of a file that has no such page or gives an error, is SIGBUS. */
        signo = error == -ENXIO || error == -EIO || error == -ENOSPC ? SIGBUS : SIGSEGV;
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
