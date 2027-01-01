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

/* IST indices, matching the CPU's IST1..IST7. Zero means "no dedicated stack",
 * which is the normal case: the CPU then uses TSS.RSP0 for a privilege change,
 * or leaves the interrupted stack alone if there is none. */
#define IST_NONE         0
#define IST_DOUBLE_FAULT 1
#define IST_NMI          2

/*
 * IST stacks are not installed yet — see the comment on gdt_set_ist_stack() in
 * gdt.c. The 32-bit IST field cannot address a page the high-half kernel can
 * reach, so it needs a fixed low mapping that the VMM does not expose yet.
 *
 * idt.c asks this before putting an IST index in a gate. A gate that claims an
 * IST slot with a null pointer behind it does not fall back to the normal
 * stack; it takes a #PF on entry, which is worse than having no IST.
 */
void gdt_set_ist_stack(uint8_t ist, void *stack_top);
bool gdt_have_ist(uint8_t ist);

/* ------------------------------------------------- interrupt frame -------- */

/*
 * The frame the stubs build, mirrored exactly by interrupt_entry.S.
 *
 * Only the caller-saved registers are saved. R12-R15, RBX and RBP are callee-saved,
 * so the interrupted code already holds them somewhere safe and an interrupt
 * handler that clobbers them would be a bug in the handler, not a lost value.
 * RSP and RBP are excluded for the same reason.
 *
 * RAX belongs to the first list, not the second, and leaving it out is the
 * subtlest bug in this file. The eight registers that used to be saved are the
 * System V caller-saved set *minus RAX* -- not a smaller job, the same list
 * with the one register every C function is allowed to destroy left out. The
 * CPU does not restore general-purpose registers on IRETQ, so a handler that
 * clobbers RAX silently changes the interrupted code's RAX.
 *
 * From ring 0 that is nearly invisible: the interrupted code is the kernel, and
 * a clobbered RAX is usually a return value somebody was going to check anyway.
 * From ring 3 it is fatal and it is silent -- nothing crashes at the exception,
 * and the faulting instruction is re-executed with a different RAX than it had.
 *
 * Measured: init's allocator stored through a pointer it had just been handed
 * by mmap(). The store faulted on a not-present page, the demand fill serviced
 * it correctly, and the CPU re-executed the store at the *same* address with
 * RAX now 0 rather than the mapping. The page was filled; the process had lost
 * the only pointer to it, and the next store went to address 0x10000.
 *
 * `rip` through `ss` are the CPU's own IRETQ frame. `rsp` and `ss` describe the
 * interrupted context; they are only meaningful when `cs` shows ring 3, and for
 * a kernel-origin interrupt the CPU pushes a zero SS.
 */
struct interrupt_frame {
    uint64_t rax;
    uint64_t rdi;
    uint64_t rsi;
    uint64_t rdx;
    uint64_t rcx;
    uint64_t r8;
    uint64_t r9;
    uint64_t r10;
    uint64_t r11;
    uint64_t vector;
    uint64_t error_code;
    uint64_t rip;
    uint64_t cs;
    uint64_t rflags;
    uint64_t rsp;
    uint64_t ss;
};

/*
 * The stubs live in interrupt_entry.S and cannot be given a C struct, so the
 * layout is written twice — once as push order there, once as fields here.
 * These asserts pin the C side against the documented numbers, and the
 * .set FRAME_* block in the assembly is the same list; the build fails if a
 * field is added or reordered in only one of the two.
 *
 * Frame layout at interrupt_dispatch entry (RSP == frame pointer):
 *
 *   Ring-3 (user interrupt):           Ring-0 (kernel interrupt):
 *   +0   rax                            +0   rax
 *   ...                                 ...
 *   +64  r11                            +64  r11
 *   +72  vector                          +72  vector
 *   +80  error_code                      +80  error_code
 *   +88  rip                             +88  rip
 *   +96  cs                              +96  cs
 *   +104 rflags                          +104 rflags
 *   +112 rsp (user RSP)                  +112 [interrupted kernel stack]
 *   +120 ss (user SS)                    +120 [interrupted kernel stack]
 *
 * The CPU pushes RSP/SS only on privilege change (ring-3 -> ring-0).
 * For ring-0 interrupts the frame is 112 bytes; for ring-3 it is 128 bytes.
 * The struct below uses the ring-3 layout (128 bytes) so that the common
 * prefix (up to rflags) is at fixed offsets for both rings. The rsp/ss
 * fields are only valid when frame_from_user(f) is true.
 */
_Static_assert(offsetof(struct interrupt_frame, vector) == 72,
           "interrupt_entry.S pushes the vector at offset 72");
_Static_assert(offsetof(struct interrupt_frame, error_code) == 80,
           "interrupt_entry.S pushes the error code at offset 80");
_Static_assert(offsetof(struct interrupt_frame, rip) == 88,
           "interrupt_entry.S starts the CPU frame at offset 88");
_Static_assert(offsetof(struct interrupt_frame, cs) == 96, "bad cs offset");
_Static_assert(offsetof(struct interrupt_frame, rflags) == 104,
           "bad rflags offset");
_Static_assert(offsetof(struct interrupt_frame, rsp) == 112, "bad rsp offset");
_Static_assert(offsetof(struct interrupt_frame, ss) == 120, "bad ss offset");
_Static_assert(sizeof(struct interrupt_frame) == 128,
           "struct uses ring-3 layout (128 bytes); ring-0 frame is 112 bytes "
           "and only the prefix up to rflags is valid");

/* Raised on ring 3 by a POP SS or interrupt, to prevent an attacker from
 * slipping a second stack frame in between the two CPU pushes. */
#define ERROR_CODE_INJECTED  (1ULL << 31)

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

/* The rbp of the interrupted code, which is not in the frame: interrupt_dispatch(), which
 * was called right below it, has pushed it first of all. */
static inline uint64_t frame_interrupted_rbp(const struct interrupt_frame *f)
{
    return ((const uint64_t *)f)[-2];
}

/* Return the interrupted context's RSP. For ring-3 this is the saved user RSP;
 * for ring-0 it is the kernel RSP at the point of interrupt, which equals the
 * frame pointer plus the ring-0 frame size (112). */
static inline uint64_t frame_user_rsp(const struct interrupt_frame *f)
{
    return frame_from_user(f) ? f->rsp : (uint64_t)f + 112;
}

/* ------------------------------------------------------------- API --------- */

/* Build the table and use it. Again after gdt_reload() and the TSS, so that the vectors
 * that need a stack of their own get it. */
void idt_init(void);

/* What all stubs call, with interrupts off and on a kernel stack. */
void interrupt_dispatch(struct interrupt_frame *frame);

/* Call sched_tick() when the outermost interrupt is over. */
void idt_request_reschedule(void);

/* ---------------------------------------------------------- signal hook ---- */

/*
 * Deliver a signal to the task described by `frame`. See "Exception Handling"
 * in docs/src/kernel/interrupt-handling.md.
 *
 * Weak: the signal subsystem is specified but not yet implemented, and the
 * kernel has to link without it. Until it exists the exception layer falls back
 * to terminating the task. When it is implemented this call site picks it up
 * with no change, which is the whole point of routing through one function.
 */
void process_deliver_signal(int signo, struct interrupt_frame *frame)
    __attribute__((weak));

/*
 * Terminate the task described by `frame`. Used for exceptions that are fatal to
 * the process when no signal machinery exists to report them more gracefully. `error` is
 * what mm_handle_fault() returned for a page fault, and 0 for the others.
 *
 * Also weak, for the same reason. If neither hook is present the exception layer
 * panics rather than continuing; see "Exception Handling" in
 * docs/src/kernel/interrupt-handling.md.
 */
void process_terminate_from_fault(struct interrupt_frame *frame, long error)
    __attribute__((weak));

#endif /* INTERRUPT_H */
