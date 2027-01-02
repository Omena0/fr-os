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

struct idt_entry {
    u16 offset_low;
    u16 selector;
    u8 ist;                     /* which stack of the TSS, or 0 */
    u8 type;                    /* and in bits 5 and 6 the ring that may use INT for it */
    u16 offset_mid;
    u32 offset_high;
    u32 reserved;
} __attribute__((packed));

_Static_assert(sizeof(struct idt_entry) == 16, "a gate of long mode has 16 bytes");

/* Present, and turns interrupts off. 0x8F would leave them on, and a handler could be interrupted
 * before the one it has is acknowledged. */
#define IDT_INTERRUPT_GATE 0x8E
#define IDT_RING(ring)     ((ring) << 5)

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
             uint8_t ring)
{
    struct idt_entry *e = &idt[vector];
    uint64_t addr = (uint64_t)handler;

    e->offset_low  = (uint16_t)(addr & 0xFFFF);
    e->selector    = KERNEL_CODE_SELECTOR;
    e->ist         = ist;
    e->type        = (u8)(IDT_INTERRUPT_GATE | IDT_RING(ring));
    e->offset_mid  = (uint16_t)((addr >> 16) & 0xFFFF);
    e->offset_high = (uint32_t)(addr >> 32);
    e->reserved    = 0;
}

/* See ist_stacks in gdt.c. */
static u8 stack_of(unsigned vector)
{
    u8 ist = vector == VECTOR_DOUBLE_FAULT ? IST_DOUBLE_FAULT
             : vector == VECTOR_NMI ? IST_NMI
             : vector == VECTOR_MACHINE_CHECK ? IST_MACHINE_CHECK : IST_NONE;

    return gdt_have_ist(ist) ? ist : IST_NONE;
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

/* An exception in a program becomes a signal. `address` is the one that a page fault was about. */
static void blame_program(const struct interrupt_frame *f, u64 address, long error)
{
    struct task *t = current_task();
    int sig;

    switch (f->vector) {
    case VECTOR_DIVIDE_ERROR:
    case VECTOR_FP_ERROR:
    case VECTOR_SIMD_FP_ERROR:
        sig = SIGFPE;
        break;
    case VECTOR_INVALID_OPCODE:
        sig = SIGILL;
        break;
    case VECTOR_DEBUG:
    case VECTOR_BREAKPOINT:
        sig = SIGTRAP;
        break;
    default:
        /* A mapping that is fine, of a file that has no such page or cannot be read, is SIGBUS. */
        sig = error == -ENXIO || error == -EIO || error == -ENOSPC ? SIGBUS : SIGSEGV;
        break;
    }
    if (signal_ends_process(t, sig)) {
        char access[48] = "";

        if (f->vector == VECTOR_PAGE_FAULT)
            ksnprintf(access, sizeof(access), ", %s of %#lx",
                      f->error_code & PF_FETCH ? "execution" :
                      f->error_code & PF_WRITE ? "write" : "read", (unsigned long)address);
        klog(KLOG_WARN, "#EXC %s in %s (pid %u) at %#lx%s: signal %d",
             exception_name(f->vector), t->comm, t->pid, (unsigned long)f->rip, access, sig);
    }
    signal_send(t, sig);
}

/* The access that led to a double fault was to the page below the stack, where nothing is. */
static bool stack_is_full(void)
{
    const struct task *t = current_task();
    u64 stack = t ? (u64)(uintptr_t)t->kernel_stack : 0, address = read_cr2();

    return stack && address < stack && address >= stack - PAGE_SIZE;
}

/*
 * An exception in a program is its own problem, and never one of the kernel. In the kernel it is a
 * bug, and nothing is certain any more, so that is the end.
 */
static void exception_handler(struct interrupt_frame *f)
{
    /* These three do not come from what a program does. */
    bool is_hardware = f->vector == VECTOR_NMI || f->vector == VECTOR_DOUBLE_FAULT ||
                       f->vector == VECTOR_MACHINE_CHECK;

    if (frame_from_user(f) && !is_hardware) {
        u64 address = read_cr2();
        long error = 0;

        if (f->vector == VECTOR_PAGE_FAULT) {
            /* Most of these only mean that the page has to be there now. */
            error = mm_handle_fault(current_mm(), address, f->error_code);
            if (!error)
                return;
        }
        blame_program(f, address, error);
        return;
    }

    if (f->vector == VECTOR_PAGE_FAULT)
        panic_exception(f, frame_interrupted_rbp(f), "page fault: %s of 0x%016lx, which %s",
                        f->error_code & 16 ? "execution" : f->error_code & 2 ? "write"
                                                                             : "read",
                        (unsigned long)read_cr2(),
                        f->error_code & 1 ? "is not allowed" : "is not mapped");
    if (f->vector == VECTOR_DOUBLE_FAULT && stack_is_full())
        panic_exception(f, frame_interrupted_rbp(f), "the stack of the kernel is full");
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
