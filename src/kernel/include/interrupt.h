/*
 * interrupt.h — the vector table, the entry frame, and the exception policy.
 *
 * The design this implements is written down in
 * docs/src/kernel/interrupt-handling.md; the frame layout below is the part
 * that assembly depends on, so it is duplicated here in the same order and
 * asserted against the stubs at compile time.
 */
#ifndef INTERRUPT_H
#define INTERRUPT_H

#include <types.h>

/* ------------------------------------------------------------- vectors ----- */

/* The first 32 are the architectural exceptions; the CPU defines these numbers
 * and nothing may renumber them. */
#define VECTOR_DIVIDE_ERROR            0
#define VECTOR_DEBUG                   1
#define VECTOR_NMI                     2
#define VECTOR_BREAKPOINT              3
#define VECTOR_OVERFLOW                4
#define VECTOR_BOUND_RANGE             5
#define VECTOR_INVALID_OPCODE          6
#define VECTOR_DEVICE_NOT_AVAILABLE    7
#define VECTOR_DOUBLE_FAULT            8
#define VECTOR_INVALID_TSS            10
#define VECTOR_SEGMENT_NOT_PRESENT    11
#define VECTOR_STACK_FAULT            12
#define VECTOR_GENERAL_PROTECTION     13
#define VECTOR_PAGE_FAULT             14
#define VECTOR_FP_ERROR               16
#define VECTOR_ALIGNMENT_CHECK        17
#define VECTOR_MACHINE_CHECK          18
#define VECTOR_SIMD_FP_ERROR          19
#define VECTOR_CONTROL_PROTECTION     21

#define VECTOR_EXCEPTIONS_MAX         32

/* The other vectors, see irq.h. A higher one comes first if several wait. */
#define VECTOR_LINE_BASE              32    /* the 16 lines of the old PC */
#define VECTOR_MESSAGE_BASE           48    /* messages of PCI devices */
#define VECTOR_MESSAGE_END           224
#define VECTOR_TIMER                 238    /* of the local APIC */
#define VECTOR_SPURIOUS              255

#define IDT_ENTRIES                   256

/* ------------------------------------------------------------- IST --------- */

/* Which stack of its own a gate gets, from the TSS (gdt.c). Without one, the processor stays on
 * the stack of the kernel, or goes to the one of the task when it was in a program. */
#define IST_NONE          0
#define IST_DOUBLE_FAULT  1
#define IST_NMI           2
#define IST_MACHINE_CHECK 3
#define IST_COUNT         3

/* Whether the stack is there. A gate must not ask for one before that. */
bool gdt_have_ist(uint8_t ist);

/* ------------------------------------------------- interrupt frame -------- */

/*
 * All registers of the code that was interrupted, a program or the kernel. The stubs in
 * interrupt_entry.S push what the CPU has not, and load it again at the end, so what a handler
 * changes here is what the code goes on with. In long mode the CPU always pushes all five of its
 * own, also if it stays in the same ring.
 */
struct interrupt_frame {
    u64 r15, r14, r13, r12, rbp, rbx;
    u64 rax, rdi, rsi, rdx, rcx, r8, r9, r10, r11;
    u64 vector;
    u64 error_code;             /* 0 if the exception has none */
    u64 rip, cs, rflags, rsp, ss;
};

/* The same as the FRAME_* in interrupt_entry.S. */
_Static_assert(offsetof(struct interrupt_frame, rax) == 48, "FRAME_RAX");
_Static_assert(offsetof(struct interrupt_frame, vector) == 120, "FRAME_VECTOR");
_Static_assert(offsetof(struct interrupt_frame, rip) == 136, "FRAME_RIP");
_Static_assert(offsetof(struct interrupt_frame, cs) == 144, "FRAME_CS");
_Static_assert(sizeof(struct interrupt_frame) == 176, "a multiple of 16, for the stack");

/* Page-fault error-code bits, per the SDM's table "Error code" in §14.5. */
#define PF_PRESENT        (1ULL << 0)
#define PF_WRITE          (1ULL << 1)
#define PF_USER           (1ULL << 2)
#define PF_RESERVED       (1ULL << 3)
#define PF_FETCH          (1ULL << 4)
#define PF_PROTECTION_KEY (1ULL << 5)

static inline bool frame_from_user(const struct interrupt_frame *f)
{
    return (f->cs & 3) == 3;
}

/* ------------------------------------------------------------- API --------- */

/* Build the table and use it. Again after gdt_reload() and the TSS, so that the vectors
 * that need a stack of their own get it. */
void idt_init(void);

/* What all stubs call, with interrupts off and on a kernel stack. */
void interrupt_dispatch(struct interrupt_frame *frame);

/* Such as "#PF page fault". */
const char *exception_name(u64 vector);

/* What to do when the outermost interrupt is over, because it can switch to another task. */
#define IDT_RUN_TIMERS 1u       /* timer_run() */
#define IDT_TICK       2u       /* sched_tick() */
void idt_request(u32 work);

#endif /* INTERRUPT_H */
