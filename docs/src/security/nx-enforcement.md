# NX / Execute-Disable Enforcement

## Overview

NX (No-eXecute) enforcement prevents data pages from being executed as code. This is the primary mitigation against classic shellcode injection attacks: even if an attacker writes malicious code into a buffer, they cannot execute it because the page is marked non-executable.

## Hardware Mechanism

On x86-64, the NX bit is bit 63 of a page table entry (PTE)[^intel-sdm-vol3a]. When set, the CPU raises a `#PF` (page fault) with error code bit 4 set (indicating an instruction fetch violation) if code attempts to execute from that page.

The NX bit requires the `NXE` bit to be set in the `EFER` MSR[^amd-apm-vol2]:

```c
void enable_nx(void) {
    uint64_t efer = rdmsr(MSR_EFER);
    efer |= EFER_NXE;
    wrmsr(MSR_EFER, efer);
}
```

This is done in early kernel initialization (immediately after entering long mode).

## Page Table Policy

| Region | NX bit | Rationale |
|---|---|---|
| Kernel text (`.text`) | Clear (executable) | Code must execute |
| Kernel data/BSS | **Clear (executable)** | **Current code does not request NX for kernel mappings** |
| Kernel heap (kmalloc) | **Clear (executable)** | **Current code does not request NX for kernel mappings** |
| User code segment | Clear | User code executes |
| User stack | Set | Stack not executable by default |
| User heap (mmap anon) | Set | Heap not executable by default |
| User `mmap(PROT_EXEC)` | Clear | Explicitly requested execute |
| User shared libraries | Clear | Library code must execute |
| VDSO | Clear | Kernel-provided code |

**Design:** The kernel's own mappings (direct map, kernel window, vmalloc, kstack) are created with `VM_READ | VM_WRITE` (no `VM_EXEC`), so they get NX set. `vmm.c:507-510` derives `PTE_NX` from `VM_EXEC` correctly; nothing in the kernel asks for `VM_EXEC` on its own mappings, so they are NX.

## `mmap` with `PROT_EXEC`

Userspace can create executable mappings explicitly:

```c
void *code = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_ANONYMOUS | MAP_PRIVATE, -1, 0);
```

Note: Simultaneous `PROT_WRITE | PROT_EXEC` (W^X violation) is allowed for JIT compilers but logged as a security event. A strict mode prohibits `W+X` simultaneously and requires the JIT to `mprotect` the region to remove write permissions before executing.

## The Image of the Kernel

`map_kernel_window()` (`mm/vmm.c`) maps the code read-only, constants read-only and not executable, and everything else not executable. Modules are mapped in the same way (`module/loader.c`), and `CR0.WP` makes read-only pages read-only for the kernel too. The direct map is not executable. It still allows writing to all memory, also that of the code, because its pages have up to 1 GiB.

## SMEP, SMAP and UMIP

`cpu_protect()` (`arch/cpu_features.c`) turns on what the processor has of these:

| | The effect |
|---|---|
| SMEP | The kernel cannot execute pages of programs[^intel-sdm-vol3a], so a wrong jump does not run what a program has prepared |
| SMAP | The kernel cannot read or write them |
| UMIP | `SGDT`, `SIDT`, `SLDT`, `STR` and `SMSW` in a program are an error. They would tell addresses of the kernel |

SMAP needs no exceptions: `copy_from_user()` and `copy_to_user()` look up each page, and use the direct map. So every page fault in ring 0 is a bug of the kernel, and panics. Programs can set the flag `AC`, which turns SMAP off, so the entry of system calls and interrupts clears it.

`tests/panic_smoke.py` tests SMAP and the read-only code, with a module that does what is not allowed.

## Page Fault Handling for NX Violations

When an NX violation occurs (instruction fetch from a non-executable page):

- The CPU delivers a `#PF` exception with error code bit 4 set.
- The page fault handler checks bit 4: this is an NX violation, not a missing page.
- **User mode NX violation**: deliver `SIGSEGV` to the process (si_code = `SEGV_ACCERR`).
- **Kernel mode NX violation**: `kpanic("kernel NX violation at 0x...")`.

## Related Documents

- [aslr.md](aslr.md)
- [stack-canaries.md](stack-canaries.md)
- [hardened-allocator.md](hardened-allocator.md)
- [memory/virtual-memory.md](../memory/virtual-memory.md)
- [kernel/privilege-levels.md](../kernel/privilege-levels.md)
- [architecture/security-model.md](../architecture/security-model.md)

[intel-sdm-vol3a]: https://www.intel.com/content/www/us/en/developer/articles/technical/intel-sdm.html#vol3a "Intel SDM Volume 3A: System Programming Guide, Part 1"
[amd-apm-vol2]: https://www.amd.com/en/developer/architecture-programmer-manuals.html "AMD64 Architecture Programmer's Manual Volume 2"
