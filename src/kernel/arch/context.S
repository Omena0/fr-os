/*
 * context.S — the context switch.
 *
 * Two jobs live here, which are impossible or unsafe to express in C under the kernel's build
 * flags:
 *
 *   1. context_switch(), the callee-saved half of a switch. The caller-saved
 *      half is saved by whoever owns the larger frame (an interrupt stub or the
 *      syscall entry), which is why this function only touches rbp/rbx and
 *      r12-r15.
 *   2. tsc_read(), which the scheduler uses for sub-tick accounting.
 *
 * Frame contract (repeated here because it is the one thing that has to be
 * exactly right on both sides):
 *
 *   context_switch(save_rsp, new_rsp) stores the post-push RSP at *save_rsp.
 *   That address is where a task's suspended frame begins, and it points at the
 *   r15 slot. From low to high the words are
 *
 *       +0   r15
 *       +8   r14
 *       +16  r13
 *       +24  r12
 *       +32  rbx
 *       +40  rbp
 *       +48  return address (consumed by `ret`)
 *
 *   so the saved return address is at offset 48 from the frame base, the frame
 *   is 56 bytes, and the frame base must be 16-byte aligned for the callee to
 *   see the 8 mod 16 the SysV ABI requires at function entry.
 */
    .text

/* void context_switch(u64 *save_rsp, u64 new_rsp) */
    .globl    context_switch
    .type    context_switch, @function
context_switch:
    /* Push order is the reverse of the pop order below, which leaves r15 at
     * the lowest address of the frame. */
    pushq    %rbp
    pushq    %rbx
    pushq    %r12
    pushq    %r13
    pushq    %r14
    pushq    %r15

    /* Publish the outgoing frame. */
    movq    %rsp, (%rdi)

    /* Adopt the incoming frame. Everything below this point runs on the new
     * task's kernel stack; nothing may touch the old one. */
    movq    %rsi, %rsp
    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %rbx
    popq    %rbp

    /* Control transfers to the address the frame was built with. stack_walk_task()
     * starts from it and from rbp. */
    ret
    .size    context_switch, .-context_switch

/* void context_restore(u64 rsp) — the restore half on its own. */
    .globl    context_restore
    .type    context_restore, @function
context_restore:
    movq    %rdi, %rsp
    popq    %r15
    popq    %r14
    popq    %r13
    popq    %r12
    popq    %rbx
    popq    %rbp
    ret
    .size    context_restore, .-context_restore

/*
 * u64 tsc_read(void)
 *
 * RDTSC is not serialising: a load that precedes it can still be in flight, so
 * the value read can be older than the instruction that requested it. LFENCE
 * before RDTSC is the cheapest way to keep the read from being hoisted above
 * earlier loads, which is the direction that matters for interval accounting.
 * Callers that need a globally ordered timestamp use cpu_serialize() around
 * this instead.
 */
    .globl    tsc_read
    .type    tsc_read, @function
tsc_read:
    lfence
    rdtsc
    /* RDTSC writes EDX:EAX. Shifting the high half down by 32 turns the pair
     * into the single 64-bit value the SysV return register pair would have
     * produced, so the caller can treat it like any other integer. */
    shlq    $32, %rdx
    orq    %rdx, %rax
    ret
    .size    tsc_read, .-tsc_read

/* Mark the stack non-executable. */
    .section .note.GNU-stack,"",@progbits
