/*
 * percpu.c - sets up the data that each CPU has for itself. percpu.h says how it is found.
 */

#include <percpu.h>
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <panic.h>

KLOG_SUBSYSTEM("percpu");

struct percpu_data percpu_data[MAX_CPUS] __aligned(64);
static uint32_t num_cpus;

_Static_assert(offsetof(struct percpu_data, self) == PERCPU_SELF, "percpu_offsets.h");
_Static_assert(offsetof(struct percpu_data, kstack_top) == PERCPU_KSTACK_TOP,
               "percpu_offsets.h");
_Static_assert(offsetof(struct percpu_data, user_rsp) == PERCPU_USER_RSP, "percpu_offsets.h");
_Static_assert(offsetof(struct percpu_data, ret_to_user) == PERCPU_RET_TO_USER,
               "percpu_offsets.h");

void percpu_setup(uint32_t cpu_id)
{
    if (cpu_id >= MAX_CPUS)
        panic("percpu: cpu %u is out of range, MAX_CPUS is %d",
              cpu_id, MAX_CPUS);

    struct percpu_data *p = &percpu_data[cpu_id];

    memset(p, 0, sizeof(*p));
    p->cpu_id = cpu_id;
    p->self = p;

    percpu_install_gs_base(cpu_id);

    p->online = true;
    if (cpu_id + 1 > num_cpus)
        num_cpus = cpu_id + 1;
}

void percpu_install_gs_base(uint32_t cpu_id)
{
    if (cpu_id >= MAX_CPUS)
        panic("percpu: gs base for cpu %u, MAX_CPUS is %d",
              cpu_id, MAX_CPUS);

    struct percpu_data *want = &percpu_data[cpu_id];

    wrmsr(MSR_GS_BASE, (uint64_t)(uintptr_t)want);
    wrmsr(MSR_KERNEL_GS_BASE, 0);

    /* With another base everything would read and write some other memory, without a fault. */
    if (this_cpu() != want || this_cpu_id() != cpu_id)
        panic("percpu: the base of GS is %#lx, and not %#lx", rdmsr(MSR_GS_BASE),
              (uint64_t)(uintptr_t)want);
}

uint32_t percpu_num_cpus(void)
{
    return num_cpus;
}
