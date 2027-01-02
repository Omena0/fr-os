/*
 * idt.c - the table of interrupts, what an exception means, and the way out of an interrupt,
 * where signals are delivered and the scheduler gets its turn.
 *
 * irq.c has the interrupts of devices. docs/src/kernel/interrupt-handling.md describes the
 * whole.
 */
#include <export.h>
#include <interrupt.h>
#include <irq.h>

#include <console.h>
#include <ktime.h>
#include <drivers/serial.h>
#include <gdt.h>
#include <io.h>
#include <klog.h>
#include <kprintf.h>
#include <panic.h>
#include <cpu_features.h>
#include <percpu.h>
#include <uapi/errno.h>
#include <sched.h>
#include <signals.h>
#include <types.h>
#include <vmm.h>

KLOG_SUBSYSTEM("idt");

/* ------------------------------------------------- IDT entry encoding ----- */

/*
 * A 64-bit IDT gate is a 16-byte descriptor whose offset is a full 64 bits, so
 * unlike a TSS it does not have to be split across two slots.
 *
 *   0-1   offset[15:0]
 *   2-3   segment selector (always the kernel code segment; long mode has no
 *         far call so the CPU ignores it, but it must be presentable)
 *   4     IST index in the low three bits, DPL in the next two
 *   5     type and P
 *   6-7   offset[31:16]
 *   8-15  offset[63:32]
 */
struct idt_entry {
    uint16_t offset_low;
    uint16_t selector;
    uint8_t ist_dpl;
    uint8_t type_attr;
    uint16_t offset_mid;
    uint32_t offset_high;
    uint32_t reserved;
} __attribute__((packed));

/* 0x8E: present, DPL 0, type 0b01110 — a 64-bit interrupt gate.
 *
 * In long mode the type field has exactly two valid values, 0x0E and 0x0F.
 * 0x0E is an interrupt gate (clears IF on entry), 0x0F is a trap gate (leaves
 * IF set). Every handler here wants IF clear, so this must be 0x8E: with a
 * trap gate a 100 Hz PIT line re-enters the dispatch path while the previous
 * handler is still running, against a PIC line that has not been acknowledged.
 *
 * The size of a gate is the width of the IDT entry, not a field: this
 * struct idt_entry is already the 16-byte form, so it was always 64-bit gates.
 */
#define IDT_TYPE_INTERRUPT_GATE  0x8E

static struct idt_entry idt[IDT_ENTRIES] __attribute__((aligned(16)));
static struct {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed)) idtr;

/* From interrupt_entry.S, one for each vector. */
extern void (*const interrupt_stubs[IDT_ENTRIES])(void);

/* By CPU: the timer wants the scheduler to run. Only interrupts touch it. */
static volatile u32 need_resched[MAX_CPUS];

/* ------------------------------------------------- IDT construction ------- */

static void idt_set_gate(uint8_t vector, void (*handler)(void), uint8_t ist,
             uint8_t dpl)
{
    struct idt_entry *e = &idt[vector];
    uint64_t addr = (uint64_t)handler;

    e->offset_low  = (uint16_t)(addr & 0xFFFF);
    e->selector    = KERNEL_CODE_SELECTOR;
    e->ist_dpl     = (uint8_t)((ist & 0x7) | ((dpl & 0x3) << 5));
    e->type_attr   = IDT_TYPE_INTERRUPT_GATE;
    e->offset_mid  = (uint16_t)((addr >> 16) & 0xFFFF);
    e->offset_high = (uint32_t)(addr >> 32);
    e->reserved    = 0;
}

/* A double fault comes when the stack is not usable any more, and an NMI at any time. */
static u8 stack_of(unsigned vector)
{
    u8 ist = vector == VECTOR_DOUBLE_FAULT ? IST_DOUBLE_FAULT
             : vector == VECTOR_NMI ? IST_NMI : IST_NONE;

    return ist && gdt_have_ist(ist) ? ist : IST_NONE;
}

void idt_init(void)
{
    /* Programs can only raise a breakpoint by themselves. */
    for (unsigned v = 0; v < IDT_ENTRIES; v++)
        idt_set_gate((u8)v, interrupt_stubs[v], stack_of(v), v == VECTOR_BREAKPOINT ? 3 : 0);
    idtr.limit = sizeof(idt) - 1;
    idtr.base = (u64)(uintptr_t)idt;
    __asm__ volatile("lidt %0" :: "m"(idtr) : "memory");
}

/* ------------------------------------------------- exception policy ------- */

static const char *const exception_names[VECTOR_EXCEPTIONS_MAX] = {
    [VECTOR_DIVIDE_ERROR]         = "#DE divide error",
    [VECTOR_DEBUG]                = "#DB debug",
    [VECTOR_NMI]                  = "NMI",
    [VECTOR_BREAKPOINT]           = "#BP breakpoint",
    [VECTOR_OVERFLOW]             = "#OF overflow",
    [VECTOR_BOUND_RANGE]          = "#BR bound range exceeded",
    [VECTOR_INVALID_OPCODE]       = "#UD invalid opcode",
    [VECTOR_DEVICE_NOT_AVAILABLE] = "#NM device not available",
    [VECTOR_DOUBLE_FAULT]         = "#DF double fault",
    [9]                           = "#Cop coprocessor overrun",
    [VECTOR_INVALID_TSS]          = "#TS invalid TSS",
    [VECTOR_SEGMENT_NOT_PRESENT]  = "#NP segment not present",
    [VECTOR_STACK_FAULT]          = "#SS stack fault",
    [VECTOR_GENERAL_PROTECTION]   = "#GP general protection",
    [VECTOR_PAGE_FAULT]           = "#PF page fault",
    [15]                          = "reserved",
    [VECTOR_FP_ERROR]             = "#MF x87 FP error",
    [VECTOR_ALIGNMENT_CHECK]      = "#AC alignment check",
    [VECTOR_MACHINE_CHECK]        = "#MC machine check",
    [VECTOR_SIMD_FP_ERROR]        = "#XM SIMD FP error",
    [20]                          = "#VE virtualization",
    [VECTOR_CONTROL_PROTECTION]   = "#CP control protection",
    [22]                          = "reserved",
    [23]                          = "reserved",
    [24]                          = "reserved",
    [25]                          = "reserved",
    [26]                          = "reserved",
    [27]                          = "reserved",
    [28]                          = "hypervisor injection",
    [29]                          = "VMM communication",
    [30]                          = "security exception",
    [31]                          = "reserved",
};

static const char *exception_name(uint64_t vector)
{
    if (vector >= VECTOR_EXCEPTIONS_MAX)
        return "unknown vector";
    return exception_names[vector] ? exception_names[vector]
                       : "unnamed vector";
}

/*
 * One reporting path for every exception. The vector, the faulting RIP, the
 * ring, and the error code identify nearly every exception, and a single fixed
 * format means the line is recognisable in a serial log with no debugger
 * attached — which is the only place it will usually be read.
 */
static void report_exception(struct interrupt_frame *f, const char *action)
{
    const struct task *t = this_cpu()->current;

    kprintf("#EXC %s, rpl=%lu, in %s (pid %u) at 0x%lx, rsp 0x%lx",
            exception_name(f->vector), (unsigned long)(f->cs & 3),
            t ? t->comm : "?", t ? t->pid : 0, (unsigned long)f->rip,
            (unsigned long)frame_user_rsp(f));
    if (f->vector == VECTOR_PAGE_FAULT)
        kprintf(": %s of 0x%lx", f->error_code & 16 ? "execution" :
                f->error_code & 2 ? "write" : "read", (unsigned long)read_cr2());
    kprintf(" -> %s\n", action);
}

/*
 * Terminate the current process from exception context, balancing the
 * preemption depth. interrupt_dispatch() raises preempt_count before it calls
 * this handler and only lowers it if the handler returns. A task kill switches
 * this CPU to the idle task and never returns, so the depth must be dropped
 * here — otherwise the idle task inherits a phantom preemption and this CPU can
 * never be rescheduled again.
 */
static void terminate_current_user(struct interrupt_frame *f, long error)
{
    struct percpu_data *cpu_data = this_cpu();

    if (__atomic_load_n(&cpu_data->preempt_count, __ATOMIC_ACQUIRE) > 0)
        __atomic_sub_fetch(&cpu_data->preempt_count, 1, __ATOMIC_RELEASE);
    process_terminate_from_fault(f, error);
    __atomic_add_fetch(&cpu_data->preempt_count, 1, __ATOMIC_ACQ_REL);
}

/*
 * The generic exception handler, installed on all 32 vectors so none can reach
 * an empty gate. The decision it makes is: is this the process's problem or the
 * kernel's?
 *
 * A ring-3 exception is the process's, and the kernel survives it. A ring-0
 * exception is a kernel bug, and there is no safe way to continue — the state
 * that would let the kernel keep running is the state that just proved wrong.
 * Guessing wrong in the ring-0 case means running on corrupted state; guessing
 * wrong in the ring-3 case means killing a process that did nothing.
 */
static void exception_handler(struct interrupt_frame *f){
    bool from_user = frame_from_user(f);

    /*
     * #PF first, and before the ring check: it is the one exception that is
     * usually not a fault at all. Demand paging and stack growth both land
     * here, and the VMM owns the decision about whether the access was
     * legitimate, because only it can tell a mapping from a bug. The kernel
     * never uses the addresses of a process itself (mm/user.c), so a fault
     * in ring 0 is always a bug.
     */
    if (f->vector == VECTOR_PAGE_FAULT) {
        /* CR2, not RIP: CR2 holds the address that was being accessed,
         * which is what the VMM has to look up. */
        long r = from_user ? mm_handle_fault(current_mm(), read_cr2(), f->error_code)
                           : -EFAULT;
        if (r == 0)
            return;
        /*
         * The VMM refused the access. When the fault came from ring 3 that is
         * the process's address-space bug (an unmapped access, a write to a
         * read-only VMA, a reserved-bit PTE it walked into): it must kill the
         * process, not the kernel. Only a ring-0 #PF that the VMM cannot
         * satisfy is a kernel bug worth panicking on.
         */
        if (from_user && process_terminate_from_fault) {
            report_exception(f, "unrecoverable page fault; raising its fatal signal");
            terminate_current_user(f, r);
            return;
        }
        goto fatal;
    }

    /* SIGFPE, SIGILL and SIGTRAP describe a process's own execution and have
     * no meaning in the kernel, so they are only ever raised against one. */
    if (from_user && (f->vector == VECTOR_DIVIDE_ERROR ||
              f->vector == VECTOR_INVALID_OPCODE ||
              f->vector == VECTOR_BREAKPOINT)) {
        int signo = f->vector == VECTOR_DIVIDE_ERROR  ? 8 /* SIGFPE */
                : f->vector == VECTOR_BREAKPOINT ? 5 /* SIGTRAP */
                                 : 4; /* SIGILL */

        if (process_deliver_signal) {
            report_exception(f, "delivering signal");
            process_deliver_signal(signo, f);
            return;
        }
        /* Without signal delivery the only correct action is to stop the
         * process: resuming it would re-execute the faulting
         * instruction and take the same exception forever. */
        if (process_terminate_from_fault) {
            report_exception(f, "no signal subsystem; killing process");
            terminate_current_user(f, 0);
            return;
        }
        goto fatal;
    }

    /*
     * A user process can legitimately take the exceptions that describe its
     * own execution, and the segment/stack faults that mean it referenced
     * something it was not allowed to. Anything outside that list arriving
     * from ring 3 — an invalid TSS, a machine check, a double fault — is not
     * something a ring-3 instruction can cause, so it is a kernel fault no
     * matter which ring we were in when it landed.
     */
    if (from_user) {
        switch (f->vector) {
        case VECTOR_GENERAL_PROTECTION:
        case VECTOR_INVALID_TSS:
        case VECTOR_SEGMENT_NOT_PRESENT:
        case VECTOR_STACK_FAULT:
        case VECTOR_OVERFLOW:
        case VECTOR_BOUND_RANGE:
        case VECTOR_CONTROL_PROTECTION:
        case VECTOR_SIMD_FP_ERROR:
        case VECTOR_DEVICE_NOT_AVAILABLE:
            if (process_terminate_from_fault) {
                report_exception(f, "killing process");
                terminate_current_user(f, 0);
                return;
            }
            goto fatal;
        default:
            break;
        }
    }

fatal:
    if (f->vector == VECTOR_PAGE_FAULT)
        panic_exception(f, frame_interrupted_rbp(f), "page fault: %s of 0x%016lx, which %s",
                        f->error_code & 16 ? "execution" : f->error_code & 2 ? "write"
                                                                             : "read",
                        (unsigned long)read_cr2(),
                        f->error_code & 1 ? "is not allowed" : "is not mapped");
    panic_exception(f, frame_interrupted_rbp(f), "%s (vector %lu, error 0x%lx) in ring %lu",
                    exception_name(f->vector), (unsigned long)f->vector,
                    (unsigned long)f->error_code, (unsigned long)(f->cs & 3));
}

/* ------------------------------------------------- dispatch --------------- */

void idt_request_reschedule(void)
{
    need_resched[this_cpu_id() & (MAX_CPUS - 1)] = 1;
}

static void dispatch(struct interrupt_frame *f)
{
    unsigned vector = (u8)f->vector;

    /*
     * Preemption depth rises before anything else so that an interrupt taken
     * inside a handler nests correctly, and falls on the way out. The
     * decrement has to happen for the panicking paths too, or panic() would
     * believe it is nested in an interrupt and skip its final diagnostics.
     */
    struct percpu_data *cpu_data = this_cpu();

    __atomic_add_fetch(&cpu_data->preempt_count, 1, __ATOMIC_ACQ_REL);

    /* A device is told that its interrupt is over before the scheduler can switch to
     * another task, which would leave it waiting. */
    if (vector < VECTOR_EXCEPTIONS_MAX)
        exception_handler(f);
    else
        irq_handle(vector);

    __atomic_sub_fetch(&cpu_data->preempt_count, 1, __ATOMIC_RELEASE);

    /*
     * Signals are delivered only when the interrupted code was ring 3. A kernel
     * frame has no handler to enter, and a signal raised in kernel context waits
     * for the next return to user mode.
     */
    if ((f->cs & 3) == 3)
        signal_deliver_interrupt(f);

    /*
     * Reschedule only at the outermost level: a timer that fires inside a
     * handler has interrupted work that is not finished.
     *
     * The run-queue check is not a workaround, it is the contract sched.h
     * states for itself: "One run queue per CPU, allocated by that CPU in
     * sched_init(). Indexed by this_cpu_id(); NULL before sched_init() has
     * run on that CPU." sched_tick() dereferences it on its second
     * statement (`rq->clock = now`), so calling it before then is a NULL
     * dereference — and a timer turns "the scheduler was not started yet"
     * from a silent non-event into a #PF on the first tick, 10 ms into the
     * boot, on whatever code happened to be running.
     *
     * sched_init() runs before the first user task is created, so by the
     * time a tick can arrive this branch reaches the scheduler. A tick that
     * lands before sched_init() (during early boot) still only counts, which
     * is why the run-queue check above is load-bearing rather than defensive.
     *
     * The request is cleared whether or not the tick runs. Leaving it set
     * would be a latch with no reader, and a latch whose only effect is to
     * surprise whoever reads it next.
     */
    unsigned cpu = this_cpu_id();

    if (__atomic_load_n(&cpu_data->preempt_count, __ATOMIC_ACQUIRE) != 0 ||
        !need_resched[cpu & (MAX_CPUS - 1)])
        return;

    need_resched[cpu & (MAX_CPUS - 1)] = 0;

    if (sched_runqueues[cpu])
        sched_tick();
}

void interrupt_dispatch(struct interrupt_frame *f)
{
    bool from_user = frame_from_user(f);

    if (from_user) {
        cpu_forbid_user_access();
        usage_enter_kernel(current_task());
    }
    dispatch(f);
    if (from_user)
        usage_leave_kernel(current_task());
}
