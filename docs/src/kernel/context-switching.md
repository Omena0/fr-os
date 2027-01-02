# Context Switching

## Scope

A context switch saves the full execution state of the current thread and restores the state of the next thread. Context switches occur:

- On a scheduler tick (preemptive switch).
- When a thread blocks (voluntary switch via mutex, IPC wait, I/O wait).
- On `sched_yield()`.
- After interrupt return when a higher-priority thread is runnable.

## Thread State

The complete thread state consists of:

### General-Purpose Registers

Saved on the kernel stack in a `struct context` layout:

```c
struct context {
    // Callee-saved (ABI: must preserve across calls)
    uint64_t rbx, rbp, r12, r13, r14, r15;
    // Caller-saved (saved on interrupt/syscall entry)
    uint64_t rax, rcx, rdx, rsi, rdi, r8, r9, r10, r11;
    // Control
    uint64_t rip, cs, rflags, rsp, ss;
};
```

### SIMD / FPU State

`context.S` saves and restores the FPU state eagerly on every switch, with
`fxsave`/`fxrstor`, into a per-task `fpu_state` buffer. `TS` is never set to
trigger a #NM, and there is no FPU exception handler.

The buffer has the 512 bytes of `fxsave`: x87 and XMM0-15, but not the upper halves of the YMM
registers. The kernel uses none of them, and programs are built without AVX (`USER_CFLAGS` in
`src/config.mk`), which `tools/verify_isa.py` checks. A program from elsewhere that uses AVX would
lose those halves when another one does too. For that, this has to use `xsave` and `xrstor`.

### Scheduling Metadata

Saved in the thread's `struct task` (not on the stack):

- Virtual runtime (`vruntime`) for MLFQ accounting
- Current MLFQ queue level
- CPU affinity mask
- Preemption counter
- Signal pending mask

### Kernel Stack Pointer

Each thread has its own kernel stack. On switch, the kernel stack pointer (`rsp`) of the outgoing thread is saved in its `struct task`. The incoming thread's `rsp` is loaded.

## Context Switch Assembly

The core switch is a single assembly function:

```asm
; switch_context(struct context **old_ctx, struct context *new_ctx)
switch_context:
    ; Save callee-saved registers of current thread
    push rbp
    push rbx
    push r12
    push r13
    push r14
    push r15
    ; Save current RSP into *old_ctx
    mov [rdi], rsp
    ; Load new RSP from new_ctx
    mov rsp, rsi
    ; Restore callee-saved registers of new thread
    pop r15
    pop r14
    pop r13
    pop r12
    pop rbx
    pop rbp
    ret   ; RIP is on the new thread's stack
```

The `rip` of the new thread is the top of its kernel stack — either a return address into the scheduler (for a thread that was previously preempted) or `thread_entry` (for a newly created thread).

## User/Kernel Transition

On entry from userspace (syscall or interrupt):

- `SYSCALL` puts the user `rip` in `rcx` and `rflags` in `r11`, and does not change `rsp`. After `SWAPGS`, the entry code loads `kstack_top` from the data of this CPU.
- An interrupt makes the CPU load the kernel stack from the TSS `RSP0` field. The scheduler keeps both the same.
- User context is pushed onto the kernel stack.

On return to userspace (`SYSRET` or `IRETQ`):

- User context is restored from the kernel stack.
- Control returns to user `rip` at privilege level 3.

## Multiprocessor Considerations

- Each CPU has its own kernel stack per thread (one kernel stack per thread, not per CPU).
- A thread's kernel stack is only ever used by the CPU currently running that thread.
- TSS `RSP0` is updated to the current thread's kernel stack top on every context switch (per-CPU TSS).
- CR3 (page table base) is switched only when the new thread belongs to a different address space (different process). Threads within the same process share a CR3 and do not cause a TLB flush.

## Fast Path

- Switch between threads in the same process: no CR3 change, no TLB flush.
- **Eager FPU**: `fxsave64`/`fxrstor64` on every context switch (see FPU State section above).
- Callee-saved register save/restore: 6 pushes + 6 pops = 12 instructions on the critical path.

## Related Documents

- [interrupt-handling.md](interrupt-handling.md)
- [privilege-levels.md](privilege-levels.md)
- [scheduling/overview.md](../scheduling/overview.md)
- [scheduling/per-core-runqueues.md](../scheduling/per-core-runqueues.md)
