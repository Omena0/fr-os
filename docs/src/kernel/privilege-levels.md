# Privilege Levels

## Hardware Privilege Model

x86-64 provides four privilege rings (0–3). This OS uses two:

| Ring | Name | Usage |
|---|---|---|
| 0 | Kernel mode | All kernel code, interrupt handlers, kernel threads |
| 3 | User mode | All userspace code, including userspace drivers |

Rings 1 and 2 are unused. The hardware enforces ring separation: code running in ring 3 cannot execute privileged instructions or access kernel memory directly.

## Global Descriptor Table (GDT)

The GDT defines the segment descriptors used throughout the system. Each CPU has its own GDT (per-CPU, loaded in `GDTR`):

| Index | Descriptor | DPL | Description |
|---|---|---|---|
| 0 | Null | — | Required by x86 spec |
| 1 | Kernel code | 0 | 64-bit, execute-only, ring 0 |
| 2 | Kernel data | 0 | 64-bit, read/write, ring 0 |
| 3 | User code (32-bit) | 3 | 32-bit compat mode selector |
| 4 | User data | 3 | 64-bit, read/write, ring 3 |
| 5 | User code (64-bit) | 3 | 64-bit, execute-only, ring 3 |
| 6–7 | TSS | 0 | Task State Segment (128-bit entry) |

In 64-bit mode, segment base/limit values are ignored (flat model). GDT entries matter only for DPL (privilege level) enforcement.

The table above is normative, not illustrative. Two of its rows look redundant and are not:

- **Index 3 is a 32-bit descriptor that is never used to execute user code *on the SYSRET path*.** It exists because `SYSRET` derives CS and SS arithmetically from `STAR`, and the arithmetic only lands on the right pair if the ring-3 code base sits at index 3. See "Selector Arithmetic" below.
  `SYSCALL` does no such arithmetic for CS: it takes `STAR[47:32]`, which is index 1, and SS is the one after it.
- **Index 5 is the user code descriptor `SYSRET` and `IRETQ` actually execute.** `SYSRET` adds 16 to the `STAR` base, landing on index 5, which is 64-bit. `IRETQ`, which does no arithmetic and takes its selectors from the stack, is given index 5 explicitly.

### Selector Arithmetic

`STAR` bits 63:48 hold the ring-3 base selector. The CPU computes:

```
SYSRET:  CS = STAR[63:48] + 16      SS = STAR[63:48] + 8
SYSCALL: CS = STAR[47:32]           SS = STAR[47:32] + 8
```

With `STAR[63:48] = 0x1B` (index 3, RPL 3):

| Register | Value | Descriptor |
|---|---|---|
| CS | `0x1B + 16` = `0x2B` | index 5 — 64-bit user code |
| SS | `0x1B + 8` = `0x23` | index 4 — user data |

Both computed selectors carry RPL 3, because the additions do not disturb bits 0-1. There is no way to tell the CPU a different SS, so the GDT has to be arranged to make the arithmetic correct rather than choosing selectors freely. `syscall.c` owns the `STAR` write; `src/include/gdt.h` owns the selector constants, and `USER_CODE_SELECTOR` is defined as `0x1B` precisely because it is the `STAR` base, not because it is the descriptor user code runs on.

### Descriptor Encodings

Descriptors are built by `GDT_ENTRY(access, flags, base, limit)` in `src/include/gdt.h`, which packs the raw bit fields so the bootloader and the kernel cannot disagree about an encoding. **The access byte and the flags/granularity byte are separate arguments**. Folding the flags nibble into the access byte once left every kernel code segment with `L=0`, and each CS load `#GP`ed. The flags are passed in the `GDT_FLAG_*` positions of byte 6 — `GDT_FLAG_GRANULARITY` is the `G` bit (3), `GDT_FLAG_DB` the `B/DB` bit (2), `GDT_FLAG_64BIT`/`GDT_FLAG_LONG_MODE` the `L` bit (1). Two forms exist:

- **Code/data segments** are one 8-byte entry; the macro already accounts for the base being split across the low 24 bits and the high byte of the last qword.
- **The TSS is a system descriptor spanning two GDT slots.** In long mode the TSS base is 64 bits, which does not fit in the 24-bit base field, so the high 32 bits live in the second slot. There is no single 16-byte-producing macro: `GDT_TSS_DESC64_LOW(base, limit)` and `GDT_TSS_DESC64_HIGH(base)` build the two halves separately (`gdt.c:175` and `gdt.c:177`) and each is written as one 8-byte store, which is also how they appear in the GDT. `_LOW` carries `base[31:0]`; `_HIGH` carries **`base[63:32]` and nothing else**. Both mistakes here have been made in this tree: byte 7 built as an eight-bit `(base >> 24) & 0xFF` instead of four bits of `base[31:28]`, which double-counts `base[27:24]` and made the reconstructed TSS base non-canonical (0.16); and a `_HIGH` that also carried `base[24:55]`. The round-trip `_Static_assert`s at the bottom of `gdt.h` decode the encoders back into their fields, so a wrong shift is a build failure now — and that is the only reason the second of those was caught in seconds rather than days.

### The Reload Itself

`LGDT` does not take effect on its own. CS keeps its cached descriptor until something reloads it, and a near jump does not do that — the hardware's answer is a far return, which is what `gdt_flush` uses. The frame for a 64-bit far return is **two words**:

```
    pushq $KERNEL_CODE_SELECTOR     /* CS */
    pushq $.Lgdt_flush_resume       /* RIP */
    lretq
```

`LRETQ` pops RIP and CS and **nothing else**. It does not restore RFLAGS; only `IRET` pops flags. The 32-bit idiom — EFLAGS, CS, EIP, three dwords for a three-dword `LRET` — does not survive the widening, and the surplus word is not inert. It stays on the stack, and the `ret` at the resume label pops it as a return address, so control transfers to whatever was pushed there. With the frame this code was originally written against that is linear `0x202`, and the instruction fetch faults: `#PF`, error code `0x0010` (instruction fetch, protection violation), CR2 = `0x202`.

Measured, not derived: at the resume label the guest printed its own RSP rather than trusting a debugger, and RSP had advanced **16** while the word at RSP was still the `0x202` that had been pushed — one slot *below* the real return address. Identical under TCG and under KVM. The built artefact agrees from the other side: `objdump -d build/kernel.elf` shows `push $0x8` / `push $0xffffffff80010ccb` / `lretq` / `ret` in `gdt_flush`, and that binary boots past the reload into `sched_init`, PID 1 and the scheduler — which a three-word frame cannot do, because the third pop would land in `gdt_reload`'s own frame (`push %rbx; sub $0x10,%rsp`) and the following `ret` would jump to a saved `%rbx`.

**One trap for the next person, because the published pseudocode says otherwise.** The SDM's `LRET` description, in its IA-32e-mode section, shows a third pop — `RIP := Pop(); CS := Pop(); tempRFLAGS := Pop();` for the 64-bit operand size. That does not match the machine, and the machine is what this document is for. Do not read that pseudocode and "restore" the third push; the two measurements above are what the hardware does, and the standard stack-switching idiom agrees (it pushes two words and uses `lretq $8` to discard the old return address, which would be `lretq $16` if a third word were popped). If someone re-derives this from the manual alone, they will produce a confidently wrong three-word frame — which is the defect this section exists to describe.

`interrupt_entry.S:242-255` says all of this in the source, and the reason is worth the comment: the frame is not wrong-looking, the comment above it explained the far return correctly, and the extra word does nothing at all until the following `ret` consumes it.

Two more rules, both properties of the encoding rather than of the source, and both of which have cost real time here:

- **`pushq $sym` and `pushq sym` are different instructions.** With the `$`, GAS emits `68 <imm32>` (PUSH imm). Without it, `pushq .Llabel` is a memory dereference and GAS emits `ff 34 25 <disp32>` (PUSH r/m), which pushes the *contents* at that address — here, the label's own instruction bytes. objdump prints `push 0xffffffff80010aa2` for `ff 34 25 a2 0a 01 80`: it prints the memory operand's **target**, which is exactly the address a push-immediate would have named, and it prints no `$` to tell the two apart. A listing line that looks right is not a check of the encoding — read the opcode and the ModRM byte.
- **A 64-bit far jump cannot reach the kernel.** The far-jump opcode `EA` carries a 16-bit IP offset, so `ljmp $cs, $label` only works when the target is in the low 64 KiB. That is why the bootloader's far jumps are legal — stage2 runs at `0x8000` — and why the same instruction is unusable for a kernel at `0xffffffff8...`. The mode switch in `stage2_long.S` gets away with it because the jump is *executed* in 32-bit mode and lands low. The hand-built far-return frame above is the mechanism that works at any address, which is the other reason it exists.

### A Segment Reload Destroys That Register's Hidden Base

`gdt_flush` reloads GS with a selector (`interrupt_entry.S:222`). That is not optional: a MOV to a segment **selector** is the only thing that refreshes a segment register's cached descriptor after `LGDT`, and it is exactly what makes the reload real rather than decorative. It also has a side effect that nothing in the source mentions and nothing in the sequence undoes — **loading a selector replaces the hidden base with the one from the descriptor**, which for a flat segment is zero.

For GS that base is how the kernel finds the data of its CPU, so `gdt_reload()` calls `percpu_install_gs_base(cpu)` right after `gdt_flush()`. The number of the CPU is an argument, because `this_cpu()` does not work at that moment.

## Data of Each CPU, and `SWAPGS`

While the kernel runs, the base of GS is the address of `percpu_data[cpu]`, and `this_cpu()` reads it with one instruction (`src/kernel/include/percpu.h`). Programs can change this register: loading a selector into GS sets its base to zero. So each way from ring 3 into the kernel starts with `SWAPGS`, and each way back ends with it:

| | `IA32_GS_BASE` | `IA32_KERNEL_GS_BASE` |
|---|---|---|
| In the kernel | `&percpu_data[cpu]` | that of the program |
| In a program | its own | `&percpu_data[cpu]` |

- System calls always come from ring 3. Interrupts and exceptions look at the saved CS.
- Interrupts are off between the last `SWAPGS` and ring 3.
- An NMI, a double fault and a machine check can come at any instruction, so `interrupt_paranoid` looks at the base itself: that of the kernel is in the upper half.
- `CR4.FSGSBASE` is clear, so `WRGSBASE` in a program is `SIGILL`. Otherwise programs could choose the address, and the kernel would have to save both bases for each thread. `arch_prctl` sets that of FS, and refuses to set that of GS.

The suite `Thread-Local Storage` tests that a program with another GS does no harm.

## Task State Segment (TSS)

Each CPU has a TSS. The TSS in 64-bit mode is used exclusively for:

- **RSP0**: the stack of the kernel for an interrupt or an exception in a program. A context switch sets it to that of the next task. A system call does not use it.
- **IST1–IST7**: stacks for gates that ask for one, whatever was interrupted.
- **The map of the I/O ports**, which says what programs may use.

### TSS Layout

It has 104 bytes, which the processor defines, and `gdt.c` checks the offsets when it is compiled:

| Offset | Size | Field |
|---|---|---|
| 0x00 | 4 | reserved |
| 0x04 | 8×3 | `RSP0` to `RSP2`. Rings 1 and 2 are not used |
| 0x1C | 8 | reserved |
| 0x24 | 8×7 | `IST1` to `IST7` |
| 0x5C | 10 | reserved |
| 0x66 | 2 | Where the map of the ports starts |

A 0 in the map allows a port, and what is behind the end of the segment counts as 1. The offset is the size of the TSS, so the map is empty and every port is forbidden. An offset that is wrong is a hole: with 0, the zeros in the TSS itself would be the map.

### IST Stacks

| Exception | Stack | Reason |
|---|---|---|
| Double fault | IST1 | That is how a full stack ends: the page below it is not mapped, so the page fault has no place for its frame. Without another stack the machine resets, and nobody knows why |
| NMI | IST2 | It can come between `SYSCALL` and the instruction that loads the stack of the kernel, when `RSP` is that of the program |
| Machine check | IST3 | The same |

Each has 8 KiB. All three end in a [panic](panic-system.md), which says so if the stack was full.

### Kernel Interfaces

```c
void gdt_reload(uint32_t cpu);      /* build and load the GDT, then LTR the TSS */
void percpu_install_gs_base(uint32_t cpu);  /* re-install GS.base after a segment reload */
void tss_set_kernel_stack(void *stack_top);  /* set RSP0 */
```

`gdt_reload` is called during boot before the IDT exists, because the TSS supplies `RSP0` for every ring-3 transition: a CPU taking an interrupt with `RSP0` unset loads a null stack and faults inside the fault handler, before it can report anything.

`gdt_reload` also calls `percpu_install_gs_base` immediately after `gdt_flush` and before the `klog()` that follows, because the segment reload destroys `GS.base` — see "A Segment Reload Destroys That Register's Hidden Base" above. Any future code that reloads a segment register has the same obligation, and it is not optional.

`tss_set_kernel_stack` is called again on every context switch, so an interrupt always lands on the stack of the task currently running on that CPU.

## Syscall Mechanism

The SYSCALL/SYSRET instruction pair is the primary fast-path ring transition:

- `SYSCALL`: Transitions ring 3 → ring 0. Saves `rip` (into `rcx`) and `rflags` (into `r11`). Sets `CS` and `SS` from `STAR` MSR. Jumps to the kernel entry point in `LSTAR` MSR.
- `SYSRET`: Transitions ring 0 → ring 3. Restores `rip` from `rcx`, `rflags` from `r11`. Sets `CS` and `SS` back to user segments from `STAR`.

MSR configuration (set during CPU initialization):

```
LSTAR  = address of kernel syscall entry stub
STAR   = (kernel_cs << 32) | (user_cs << 48)
SFMASK = RFLAGS bits to clear on SYSCALL entry (IF, DF, AC)
```

## Interrupt Ring Transitions

Interrupts and exceptions always transition to ring 0, regardless of the current CPL. The IDT entry specifies the handler's DPL:

- Hardware interrupts: DPL=0 (not callable from user mode via `INT n`).
- Software breakpoint (vector 3): DPL=3 (callable from user mode for debug purposes).

### The Gate Type Byte: Interrupt Gate vs Trap Gate

Every vector has an interrupt gate (type `0x8E`), which turns interrupts off on entry, and `IRETQ` brings the old flags back. A trap gate (`0x8F`) would leave them on, so an interrupt could come before the one at hand is acknowledged.

Bits 5 and 6 of the same byte say which ring may raise the vector with an instruction. That is 3 for the breakpoint (`INT3`) and 0 for all others, where `INT n` in a program is `SIGSEGV`.

## User/Kernel Memory Separation

Page table entries carry a `U/S` (User/Supervisor) bit:

- **U=0 (Supervisor)**: Page accessible only in ring 0. All kernel memory uses this.
- **U=1 (User)**: Page accessible from ring 3.

SMEP and SMAP keep the kernel from using pages of programs: see [nx-enforcement.md](../security/nx-enforcement.md).

## Related Documents

- [interrupt-handling.md](interrupt-handling.md)
- [context-switching.md](context-switching.md)
- [syscall-abi.md](syscall-abi.md)
- [security/overview.md](../security/overview.md)
