/*
 * system.c - the files of procfs about the whole system. See proc.h.
 *
 * The formats are those of Linux, so that programs can read them.
 */
#include <cmdline.h>
#include <cpu_features.h>
#include <irq.h>
#include <ktime.h>
#include <load.h>
#include <pagecache.h>
#include <pmm.h>
#include <sched.h>
#include <version.h>
#include <vmm.h>
#include "proc.h"

static void show_version(struct textbuf *out)
{
    text_printf(out, "%s version %s (%s) %s\n", FR_CORE_NAME, KERNEL_VERSION,
                KERNEL_GIT_REV, KERNEL_BUILD_STAMP);
}

static void show_cmdline(struct textbuf *out)
{
    text_printf(out, "%s\n", boot_cmdline());
}

/* Time that is not idle is not told apart into user and system. */
static u64 idle_ns(u32 cpu)
{
    const struct task *idle = sched_runqueues[cpu]->idle;

    return idle ? ktime_cycles_to_ns(usage_of_thread(idle).system) : 0;
}

static void show_seconds(struct textbuf *out, u64 ns, char end)
{
    text_printf(out, "%llu.%02llu%c", (unsigned long long)(ns / NSEC_PER_SEC),
                (unsigned long long)(ns / (NSEC_PER_SEC / 100) % 100), end);
}

static void show_uptime(struct textbuf *out)
{
    u64 idle = 0;

    for (u32 cpu = 0; cpu < MAX_CPUS; cpu++)
        if (sched_runqueues[cpu])
            idle += idle_ns(cpu);
    show_seconds(out, ktime_mono_ns(), ' ');
    show_seconds(out, idle, '\n');
}

static void meminfo_row(struct textbuf *out, const char *name, u64 bytes)
{
    text_printf(out, "%-15s %8llu kB\n", name, (unsigned long long)(bytes / 1024));
}

static void show_meminfo(struct textbuf *out)
{
    struct pagecache_stats cache;
    u64 allocs, frees, in_use;

    pagecache_get_stats(&cache);
    kmalloc_stats(&allocs, &frees, &in_use);
    meminfo_row(out, "MemTotal:", pmm_total_bytes());
    meminfo_row(out, "MemFree:", pmm_free_bytes());
    meminfo_row(out, "MemAvailable:",
                pmm_free_bytes() + (cache.pages - cache.pinned) * PAGE_SIZE);
    meminfo_row(out, "Cached:", cache.pages * PAGE_SIZE);
    meminfo_row(out, "SwapTotal:", 0);
    meminfo_row(out, "SwapFree:", 0);
    meminfo_row(out, "Dirty:", cache.dirty * PAGE_SIZE);
    meminfo_row(out, "Shmem:", cache.pinned * PAGE_SIZE);
    meminfo_row(out, "Slab:", in_use);
}

/* Names of the bits that CPUID has, with the word of struct cpu_features they are in. */
static const struct {
    const uint32_t *word;
    u8 bit;
    const char *name;
} flag_names[] = {
#define EDX &cpu_features.basic_edx
#define ECX &cpu_features.basic_ecx
#define XDX &cpu_features.extended_edx
#define XCX &cpu_features.extended_ecx
#define B7  &cpu_features.leaf7_ebx
#define C7  &cpu_features.leaf7_ecx
#define D7  &cpu_features.leaf7_edx
    { EDX, 0, "fpu" },      { EDX, 1, "vme" },      { EDX, 2, "de" },
    { EDX, 3, "pse" },      { EDX, 4, "tsc" },      { EDX, 5, "msr" },
    { EDX, 6, "pae" },      { EDX, 7, "mce" },      { EDX, 8, "cx8" },
    { EDX, 9, "apic" },     { EDX, 11, "sep" },     { EDX, 12, "mtrr" },
    { EDX, 13, "pge" },     { EDX, 14, "mca" },     { EDX, 15, "cmov" },
    { EDX, 16, "pat" },     { EDX, 17, "pse36" },   { EDX, 19, "clflush" },
    { EDX, 23, "mmx" },     { EDX, 24, "fxsr" },    { EDX, 25, "sse" },
    { EDX, 26, "sse2" },    { EDX, 27, "ss" },      { EDX, 28, "ht" },
    { XDX, 11, "syscall" }, { XDX, 20, "nx" },      { XDX, 22, "mmxext" },
    { XDX, 25, "fxsr_opt" }, { XDX, 26, "pdpe1gb" }, { XDX, 27, "rdtscp" },
    { XDX, 29, "lm" },
    { ECX, 0, "pni" },      { ECX, 1, "pclmulqdq" }, { ECX, 9, "ssse3" },
    { ECX, 12, "fma" },     { ECX, 13, "cx16" },    { ECX, 17, "pcid" },
    { ECX, 19, "sse4_1" },  { ECX, 20, "sse4_2" },  { ECX, 21, "x2apic" },
    { ECX, 22, "movbe" },   { ECX, 23, "popcnt" },  { ECX, 24, "tsc_deadline_timer" },
    { ECX, 25, "aes" },     { ECX, 26, "xsave" },   { ECX, 28, "avx" },
    { ECX, 29, "f16c" },    { ECX, 30, "rdrand" },  { ECX, 31, "hypervisor" },
    { XCX, 0, "lahf_lm" },  { XCX, 2, "svm" },      { XCX, 5, "abm" },
    { XCX, 6, "sse4a" },    { XCX, 7, "misalignsse" }, { XCX, 8, "3dnowprefetch" },
    { XCX, 9, "osvw" },
    { B7, 0, "fsgsbase" },  { B7, 3, "bmi1" },      { B7, 5, "avx2" },
    { B7, 7, "smep" },      { B7, 8, "bmi2" },      { B7, 9, "erms" },
    { B7, 10, "invpcid" },  { B7, 16, "avx512f" },  { B7, 17, "avx512dq" },
    { B7, 18, "rdseed" },   { B7, 19, "adx" },      { B7, 20, "smap" },
    { B7, 23, "clflushopt" }, { B7, 24, "clwb" },   { B7, 29, "sha_ni" },
    { B7, 30, "avx512bw" }, { B7, 31, "avx512vl" },
    { C7, 2, "umip" },      { C7, 3, "pku" },       { C7, 9, "vaes" },
    { C7, 10, "vpclmulqdq" }, { C7, 16, "la57" },   { C7, 22, "rdpid" },
    { D7, 4, "fsrm" },      { D7, 14, "serialize" },
#undef EDX
#undef ECX
#undef XDX
#undef XCX
#undef B7
#undef C7
#undef D7
};

static void show_cpuinfo(struct textbuf *out)
{
    const struct cpu_features *c = &cpu_features;

    for (u32 cpu = 0; cpu < MAX_CPUS; cpu++) {
        if (!sched_runqueues[cpu])
            continue;
        text_printf(out, "processor\t: %u\n", cpu);
        text_printf(out, "vendor_id\t: %s\n", c->vendor);
        text_printf(out, "cpu family\t: %u\nmodel\t\t: %u\n", c->family, c->model);
        text_printf(out, "model name\t: %s\n", c->brand[0] ? c->brand : "unknown");
        text_printf(out, "stepping\t: %u\n", c->stepping);
        text_printf(out, "cpu MHz\t\t: %llu.%03llu\n",
                    (unsigned long long)(c->tsc_khz / 1000),
                    (unsigned long long)(c->tsc_khz % 1000));
        text_printf(out, "flags\t\t:");
        for (size_t i = 0; i < ARRAY_SIZE(flag_names); i++)
            if (*flag_names[i].word & (1u << flag_names[i].bit))
                text_printf(out, " %s", flag_names[i].name);
        text_printf(out, "\n\n");
    }
}

static int count_running(struct task *t, void *arg)
{
    *(u32 *)arg += t->mm && (t->state == TASK_RUNNING || t->state == TASK_RUNNABLE);
    return 0;
}

static int count_threads(struct task *t, void *arg)
{
    *(u32 *)arg += t->mm != NULL;
    return 0;
}

static void show_loadavg(struct textbuf *out)
{
    u32 running = 0, threads = 0;

    for (unsigned int i = 0; i < LOAD_AVERAGES; i++) {
        u32 hundredths = (u32)(((u64)load_average(i) * 100) >> LOAD_SHIFT);

        text_printf(out, "%u.%02u ", hundredths / 100, hundredths % 100);
    }
    task_for_each(count_running, &running);
    task_for_each(count_threads, &threads);
    text_printf(out, "%u/%u %u\n", running, threads, task_last_pid());
}

static void show_stat(struct textbuf *out)
{
    u64 now = ktime_mono_ns(), tick = NSEC_PER_SEC / SCHED_HZ;
    u64 busy = 0, idle = 0, switches = 0;
    u32 running = 0;

    for (u32 cpu = 0; cpu < MAX_CPUS; cpu++) {
        const struct runqueue *rq = sched_runqueues[cpu];

        if (!rq)
            continue;
        idle += idle_ns(cpu);
        busy += now - MIN(now, idle_ns(cpu));
        switches += rq->nr_switches;
    }
    text_printf(out, "cpu  %llu 0 0 %llu 0 0 0 0 0 0\n", (unsigned long long)(busy / tick),
                (unsigned long long)(idle / tick));
    for (u32 cpu = 0; cpu < MAX_CPUS; cpu++) {
        const struct runqueue *rq = sched_runqueues[cpu];

        if (rq)
            text_printf(out, "cpu%u %llu 0 0 %llu 0 0 0 0 0 0\n", cpu,
                        (unsigned long long)((now - MIN(now, idle_ns(cpu))) / tick),
                        (unsigned long long)(idle_ns(cpu) / tick));
    }
    task_for_each(count_running, &running);
    text_printf(out, "ctxt %llu\nbtime %llu\nprocs_running %u\n",
                (unsigned long long)switches,
                (unsigned long long)((ktime_realtime_ns() - ktime_mono_ns()) /
                                     NSEC_PER_SEC), running);
}

void proc_add_system_files(void)
{
    static const struct {
        const char *name;
        void (*show)(struct textbuf *out);
    } files[] = {
        { "cmdline", show_cmdline }, { "cpuinfo", show_cpuinfo },
        { "filesystems", vfs_show_types }, { "interrupts", irq_show },
        { "loadavg", show_loadavg },
        { "meminfo", show_meminfo },
        { "stat", show_stat }, { "uptime", show_uptime }, { "version", show_version },
    };

    for (size_t i = 0; i < ARRAY_SIZE(files); i++)
        procfs_add(files[i].name, files[i].show);
}
