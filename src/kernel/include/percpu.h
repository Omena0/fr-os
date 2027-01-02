/*
 * percpu.h - data that each CPU has for itself.
 *
 * While the kernel runs, the base of GS is the address of this CPU's entry in percpu_data[], so
 * reading a field takes one instruction, and no lock. A CPU may only touch its own entry.
 *
 * Programs can change the base of GS: loading a selector sets it to zero. So the kernel never
 * uses what they leave there. Every way in from ring 3 starts with SWAPGS, which exchanges it with
 * IA32_KERNEL_GS_BASE, where the address of the entry is meanwhile, and every way out ends with
 * another one:
 *
 *                            IA32_GS_BASE       IA32_KERNEL_GS_BASE
 *     in the kernel          &percpu_data[n]    that of the program
 *     in a program           its own            &percpu_data[n]
 *
 * From SWAPGS on the way out until ring 3, interrupts are off. Only an NMI and a double fault can
 * come between, or before the first instruction of a system call; see interrupt_paranoid in
 * interrupt_entry.S.
 *
 * CR4.FSGSBASE stays clear. With it, programs could write any address to the base of FS and GS,
 * and both would have to be saved for each thread.
 */
#ifndef PERCPU_H
#define PERCPU_H

#include <io.h>
#include <percpu_offsets.h>
#include <stddef.h>
#include <types.h>

/*
 * Maximum CPUs. The per-CPU area is a statically reserved array so the GS base
 * can point at it before the allocator exists. 256 CPUs is far beyond what
 * QEMU will configure on the reference machine, but the array costs almost
 * nothing and a build-time bound is far better than a runtime allocation on the
 * boot path.
 */
#define MAX_CPUS 256

/*
 * The per-CPU area. Everything that must be reachable without a lock or an
 * array index lives here.
 */
struct percpu_data {
    volatile u32 cpu_id;          /* identity of this CPU, 0-based */
    volatile bool online;         /* registered with the scheduler */
    volatile bool in_scheduler;
    struct percpu_data *self;     /* the address of this, which GS cannot tell */

    /* For syscall_entry.S. The scheduler sets the first and the last for each task. */
    void *kstack_top;             /* of the kernel stack of the current task */
    u64 user_rsp;                 /* of the program, until it is on that stack */
    u64 ret_to_user;              /* zero if the frame on it must not be returned to */

    /* Scheduler. */
    void *current;                /* struct task * */
    void *idle_task;

    /* Interrupt bookkeeping: the flags word saved by every
     * spinlock_irqsave() on this CPU. */
    u64 saved_irq_flags;

    /* Preemption depth. Non-zero means preemption is disabled, either by an
     * explicit disable or by holding a lock. */
    u32 preempt_count;

    /* Scratch for the console lock, which has to be released with the exact
     * interrupt state it was acquired under. */
    u64 console_irq_flags;

    /* Per-CPU idle statistics, for the scheduler's load balancer. */
    u64 idle_ticks;
    u64 ctx_switches;
};

/* The array itself. */
extern struct percpu_data percpu_data[MAX_CPUS];

static inline struct percpu_data *this_cpu(void)
{
    struct percpu_data *self;

    __asm__ volatile("movq %%gs:%c1, %0" : "=r"(self) : "i"(PERCPU_SELF));
    return self;
}

#define this_cpu_id()      (this_cpu()->cpu_id)
#define per_cpu(var)       (this_cpu()->var)
#define per_cpu_read(var)  (this_cpu()->var)
#define per_cpu_write(var, value) (this_cpu()->var = (value))

/* Per-CPU storage for a variable declared with DEFINE_PER_CPU. */
#define DEFINE_PER_CPU(type, name) \
    __attribute__((section(".per_cpu"))) type per_cpu_##name

/* Access a DEFINE_PER_CPU variable on this CPU. */
#define get_var(var) (per_cpu_##var)

/*
 * Set the GS base so this_cpu() resolves to `cpu`. Called exactly once per CPU
 * before any subsystem is initialised. Panics if the base cannot be installed
 * or does not read back: there is no correct way to continue, because every
 * per-CPU access would resolve to whatever happened to be mapped at the
 * address this_cpu() returned.
 */
void percpu_setup(uint32_t cpu_id);

/*
 * Set the base of GS again, after gdt_flush() has loaded a selector, which makes it zero. The
 * number of the CPU is an argument because this_cpu() does not work before this.
 */
void percpu_install_gs_base(uint32_t cpu_id);

/* Total number of CPUs the kernel is managing. */
uint32_t percpu_num_cpus(void);

#endif /* PERCPU_H */
