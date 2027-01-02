# Interrupt Handling

## Vectors

Every interrupt has a vector, a number from 0 to 255, and the interrupt descriptor table (IDT) says what runs for it[^intel-sdm-interrupts]. `src/kernel/arch/idt.c` makes the table.

| Vectors | |
|---|---|
| 0–31 | Exceptions of the processor |
| 32–47 | The 16 lines of the old PC |
| 48–223 | Messages of PCI devices |
| 238 | The timer of the local APIC |
| 240–254 | Kept for interrupts between processors |
| 255 | Spurious interrupts: the APIC has nothing to report after all |

## Interrupts of Devices

`irq.h` is the interface for drivers, and `arch/irq.c` keeps who wants which interrupt.

```c
int irq_request(unsigned line, enum irq_trigger trigger, irq_fn fn, void *arg, const char *name);
void irq_free(unsigned line, void *arg);
```

The function runs with interrupts off and must not sleep. Several devices can share a line; each of their functions is called then and has to ask its device. `irq_vector_request()` and `irq_message()` are for devices that send messages (MSI).

`/proc/interrupts` shows how often each one came, and for whom.

## Controllers

| File | Controller | Used |
|---|---|---|
| `arch/apic.c` | The local APIC in the processor, as x2APIC if it can, and the I/O APIC for the lines[^acpi-apic] | Normally |
| `arch/pic.c` | The two 8259 PICs | Without an APIC, or with `noapic` on the command line of the kernel |

Each is a `struct irq_chip` (`arch/irq_chip.h`) that can let a line through, stop it, and be told that an interrupt is over. Nothing else knows which one it is.

The addresses of the APICs are those that every PC has. Without the tables of ACPI, the kernel does not know of machines where a line is connected differently.

## The Tick

`time/tick.c` interrupts 100 times a second, for the scheduler and the timers. It uses the timer of the local APIC, which is set again each time: with a deadline in the time of the TSC if the processor knows those, and otherwise with a counter. `arch/pit.c` has the old 8254 timer for machines without an APIC.

`make machine-smoke` boots machines with each of these and counts the ticks.

## Interrupt Entry and Exit

**Entry** (assembly stub, one per vector):

1. Push error code (synthetic zero if not present).
2. Push vector number.
3. `SWAPGS` if it came from ring 3 ([privilege-levels.md](privilege-levels.md)).
4. Save `rax, rdi, rsi, rdx, rcx, r8, r9, r10, r11`.
5. Call `interrupt_dispatch(regs)`.
6. Restore, discard the vector and error code, `SWAPGS` for ring 3, `iretq`.

**The stub does not switch stacks.** By the time the first stub instruction runs, the CPU has already chosen the stack:

| Condition | Stack the CPU selected |
|---|---|
| `IST != 0` | the dedicated IST stack for that vector |
| `IST == 0`, CPL changed | `TSS.RSP0` — the current task's kernel stack |
| `IST == 0`, CPL unchanged | the interrupted stack, already a kernel stack |

This is worth stating because doing it anyway is a real bug rather than a harmless redundancy. A stub that loaded `RSP0` itself would overwrite the IST stack for double fault, which is the one case the IST exists for: double fault fires precisely when the previous handler's stack is already unusable. Overwriting it converts a recoverable panic into an unbounded recursion.

It also means the kernel never runs C on a user stack. That guarantee comes from the CPU, not from the stub, which is why removing the switch does not weaken it.

Step 1 always pushes a word, even for the 25 vectors that do not fault with an error code. The alternative — a variable-size frame — means every C handler has to know which of seven entry points it is, and the one that gets it wrong reads a garbage error code. A synthetic zero costs one word of stack and makes the frame a fixed size.

## Interrupt Frame

The stub builds this layout, which `struct interrupt_frame` in `interrupt.h` mirrors field for field. Offsets are from the stack pointer at the moment `interrupt_dispatch` is entered:

| Offset | Field | Source |
|---|---|---|
| 0x00 | `rax` | stub |
| 0x08 | `rdi` | stub |
| 0x10 | `rsi` | stub |
| 0x18 | `rdx` | stub |
| 0x20 | `rcx` | stub |
| 0x28 | `r8` | stub |
| 0x30 | `r9` | stub |
| 0x38 | `r10` | stub |
| 0x40 | `r11` | stub |
| 0x48 | `vector` | stub |
| 0x50 | `error_code` | CPU, or synthetic 0 |
| 0x58 | `rip` | CPU |
| 0x60 | `cs` | CPU |
| 0x68 | `rflags` | CPU |
| 0x70 | `rsp` | CPU |
| 0x78 | `ss` | CPU |

The last five words are the `IRETQ` frame the CPU pushed[^intel-sdm-interrupts], and they are the interrupted context. The `ss` field is only meaningful when `cs` shows ring 3; for a kernel-origin interrupt the CPU pushes a zero there, and a handler must not use it.

`interrupt_dispatch` must not modify the CPU-saved half of the frame (`rip` through `ss`) in place. A handler that wants to change where the interrupted code resumes — delivering a signal, for instance — records the new values in the task structure; rewriting the frame here would be invisible to the scheduler, which reloads the frame from that structure on the next switch.

The static assertions in `interrupt.h` pin these offsets at compile time against the assembly stubs in `interrupt_entry.S`.

**`interrupt_dispatch`** (C):

1. Increment the preemption depth of the processor.
2. Call `exception_handler()`, or `irq_handle()`, which calls the functions for the vector and then tells the controller that it is over.
3. Decrement the preemption depth.
4. Deliver signals, if the interrupt came from a program.
5. If this is the outermost interrupt and the tick asked for it, call the scheduler. It may switch to another task, which is why the controller is told before.

**Exit**: `iretq` restores the registers and returns to the interrupted code, user or kernel. Nothing is popped in C; the whole frame is consumed by the instruction that ends the stub, which is why the stub restores the stack pointer it saved before switching rather than relying on anything the C code left behind.

Between `interrupt_dispatch` and the restore, the stub calls `signal_apply_resume(frame)`. That is the only place a redirect recorded during dispatch (a signal handler being entered, for example) is written into the CPU-saved frame. It copies the record from `struct task` and does nothing when no record is pending, so ordinary interrupts pay one comparison.

## Setting Up

`main.c` calls `idt_init()` first, so that a mistake in what follows is reported, and once more when the TSS has the stacks for the vectors below. `irq_init()` then finds the controller, and `tick_init()` starts the timer.

Programs can only raise vector 3 (`int3`) by themselves.

### Stacks of Their Own

A double fault, an NMI and a machine check each have a stack from the [TSS](privilege-levels.md#ist-stacks), because the one in use may be full, or that of a program. All other vectors use the stack that the processor would use anyway.

A gate must not ask for a stack that is not there, so `idt_init()` leaves it out before `gdt_reload()` has run.

## Exception Handling

CPU exceptions are handled according to their type[^intel-sdm-interrupts]:

| Exception | Type | Handler |
|---|---|---|
| Page fault (#PF) | Fault | `mm_handle_fault` — gives the page, or the process gets a signal |
| General protection fault (#GP) | Fault | Kill faulting process (user) or kernel panic |
| Double fault (#DF) | Abort | Kernel panic, always; uses IST stack |
| Division by zero (#DE) | Fault | Send SIGFPE to process |
| Breakpoint (#BP) | Trap | Deliver to process or kernel debugger |
| Invalid opcode (#UD) | Fault | Send SIGILL to process |

The #PF case delegates to `mm_handle_fault(mm, addr, error_code)`, which distinguishes a genuine bug from demand paging and from copy-on-write.

Any other exception in a program becomes a signal: `SIGFPE` for #DE, #MF and #XM, `SIGILL` for #UD, `SIGTRAP` for #BP and #DB, `SIGBUS` for a page of a file that cannot be had, and `SIGSEGV` for everything else. If that ends the program, because it has no handler for it, there is a message that starts with `#EXC`. **Nothing that a program does may stop the kernel**, so the only exceptions with another way out are the three that come from the hardware: NMI, double fault and machine check.

See [ipc/signals.md](../ipc/signals.md) for how the signal is delivered.

## Related Documents

- [context-switching.md](context-switching.md)
- [scheduling/overview.md](../scheduling/overview.md)
- [kernel/early-boot.md](early-boot.md)

[intel-sdm-interrupts]: https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html#vol3a "Intel SDM Volume 3A: Interrupts and Exceptions"
[amd-apm-interrupts]: https://www.amd.com/en/developer/architecture-programmer-manuals.html "AMD64 Architecture Programmer's Manual Volume 2: Interrupts and Exceptions"
[acpi-apic]: https://uefi.org/specs/ACPI/6.5/05_ACPI_Software_Programming_Model/ACPI_Software_Programming_Model.html#advanced-programmable-interrupt-controller-apic "ACPI 6.5 - Advanced Programmable Interrupt Controller (APIC)"
[intel-mps]: https://www.intel.com/content/dam/www/public/us/en/documents/technical-specifications/multiprocessor-specification.pdf "Intel MultiProcessor Specification 1.4"
[sysv-abi-interrupts]: https://gitlab.com/x86-psABIs/x86-64-ABI/-/blob/master/abi.md#interrupt-handling "System V AMD64 ABI - Interrupt Handling"
