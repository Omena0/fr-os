/*
 * apic.c - the interrupt controllers of today: the local APIC, which each processor has
 * and which also has a timer, and the I/O APIC, which has the lines of devices.
 *
 * Their addresses are those that every PC has. ACPI could tell others, and that a line is
 * connected to another pin than that of its number, which is true for the old timer alone
 * here.
 */
#include "irq_chip.h"
#include <cpu_features.h>
#include <interrupt.h>
#include <io.h>
#include <klog.h>
#include <tick.h>
#include <vmm.h>

KLOG_SUBSYSTEM("apic");

/* ---------------------------------------------------------- local APIC ----- */

#define APIC_BASE_ENABLE    (1u << 11)
#define APIC_BASE_X2        (1u << 10)
#define APIC_BASE_ADDRESS   0x000FFFFFFFFFF000ULL
#define X2APIC_MSR_BASE     0x800u

#define REG_ID              0x020
#define REG_TASK_PRIORITY   0x080
#define REG_END             0x0B0
#define REG_SPURIOUS        0x0F0
#define   SPURIOUS_ENABLE     (1u << 8)
#define REG_LVT_TIMER       0x320
#define   TIMER_ONE_SHOT      (0u << 17)
#define   TIMER_TSC_DEADLINE  (2u << 17)
#define REG_LVT_LINT0       0x350
#define REG_LVT_LINT1       0x360
#define   LVT_NMI             (4u << 8)
#define   LVT_MASKED          (1u << 16)
#define REG_TIMER_COUNT     0x380
#define REG_TIMER_CURRENT   0x390
#define REG_TIMER_DIVIDE    0x3E0
#define   DIVIDE_BY_16        0x3u

#define MSR_TSC_DEADLINE    0x6E0

/* NULL with an x2APIC, which has its registers in MSRs. */
static volatile u32 *local;

static u32 local_read(unsigned reg)
{
    return local ? local[reg / 4] : (u32)rdmsr(X2APIC_MSR_BASE + reg / 16);
}

static void local_write(unsigned reg, u32 value)
{
    if (local)
        local[reg / 4] = value;
    else
        wrmsr(X2APIC_MSR_BASE + reg / 16, value);
}

static u32 local_id(void)
{
    return local ? local_read(REG_ID) >> 24 : local_read(REG_ID);
}

static bool local_init(void)
{
    u64 base = rdmsr(MSR_APIC_BASE);
    bool x2 = base & APIC_BASE_X2 || cpu_features.basic_ecx & 1u << 21;

    if (x2) {
        /* It has to be on before it can change to the other mode. */
        wrmsr(MSR_APIC_BASE, base | APIC_BASE_ENABLE);
        wrmsr(MSR_APIC_BASE, base | APIC_BASE_ENABLE | APIC_BASE_X2);
    } else {
        local = mmio_map(base & APIC_BASE_ADDRESS, PAGE_SIZE);
        if (!local)
            return false;
        wrmsr(MSR_APIC_BASE, base | APIC_BASE_ENABLE);
    }
    local_write(REG_LVT_TIMER, LVT_MASKED);
    local_write(REG_LVT_LINT0, LVT_MASKED);     /* the PIC */
    local_write(REG_LVT_LINT1, LVT_NMI);
    local_write(REG_TASK_PRIORITY, 0);
    local_write(REG_SPURIOUS, SPURIOUS_ENABLE | VECTOR_SPURIOUS);
    klog(KLOG_INFO, "local APIC %u%s", local_id(), x2 ? ", x2APIC" : "");
    return true;
}

/* ------------------------------------------------------------ I/O APIC ----- */

#define IO_APIC_ADDRESS     0xFEC00000u
#define IO_SELECT           0           /* in words of 4 bytes */
#define IO_WINDOW           4
#define IO_VERSION          1
#define IO_PIN_LOW(pin)     (0x10 + 2 * (pin))
#define IO_PIN_HIGH(pin)    (0x11 + 2 * (pin))
#define PIN_ACTIVE_LOW      (1u << 13)
#define PIN_LEVEL           (1u << 15)
#define PIN_MASKED          (1u << 16)

static volatile u32 *io;

static u32 io_read(unsigned reg)
{
    io[IO_SELECT] = reg;
    return io[IO_WINDOW];
}

static void io_write(unsigned reg, u32 value)
{
    io[IO_SELECT] = reg;
    io[IO_WINDOW] = value;
}

static bool io_init(void)
{
    u32 version;
    unsigned pins;

    io = mmio_map(IO_APIC_ADDRESS, PAGE_SIZE);
    if (!io)
        return false;
    version = io_read(IO_VERSION);
    pins = (version >> 16 & 0xFF) + 1;
    if (version == ~0u || pins < IRQ_LINES) {
        mmio_unmap(io, PAGE_SIZE);
        return false;
    }
    for (unsigned pin = 0; pin < pins; pin++)
        io_write(IO_PIN_LOW(pin), PIN_MASKED);
    klog(KLOG_INFO, "I/O APIC with %u pins", pins);
    return true;
}

static unsigned pin_of(unsigned line)
{
    return line == IRQ_LINE_TIMER ? 2 : line;
}

static void io_enable(unsigned line, unsigned vector, enum irq_trigger trigger)
{
    u64 flags = irq_save();

    io_write(IO_PIN_HIGH(pin_of(line)), local_id() << 24);
    io_write(IO_PIN_LOW(pin_of(line)),
             vector | (trigger == IRQ_LEVEL ? PIN_LEVEL | PIN_ACTIVE_LOW : 0));
    irq_restore(flags);
}

static void io_disable(unsigned line)
{
    u64 flags = irq_save();

    io_write(IO_PIN_LOW(pin_of(line)), PIN_MASKED);
    irq_restore(flags);
}

static void apic_end(unsigned vector)
{
    (void)vector;
    local_write(REG_END, 0);
}

static const struct irq_chip apic_chip = {
    .name = "IO-APIC", .enable = io_enable, .disable = io_disable, .end = apic_end,
};

static bool ready;

const struct irq_chip *apic_init(void)
{
    ready = cpu_features.apic && io_init() && local_init();
    return ready ? &apic_chip : NULL;
}

/* A write to this address never gets to the memory: the local APICs take it. */
void irq_message(unsigned vector, u64 *address, u32 *data)
{
    *address = 0xFEE00000u | local_id() << 12;
    *data = vector;
}

/* --------------------------------------------------------------- timer ----- */

static bool has_deadline;
static u64 count_khz;           /* of the timer, without TSC deadlines */

/* Count for 10 ms of the TSC. */
static void calibrate(void)
{
    u64 end = rdtsc() + cpu_features.tsc_khz * 10;

    local_write(REG_TIMER_COUNT, ~0u);
    while (rdtsc() < end)
        pause_cpu();
    count_khz = (~0u - local_read(REG_TIMER_CURRENT)) / 10;
    local_write(REG_TIMER_COUNT, 0);
}

bool apic_timer_init(irq_fn fn)
{
    if (!ready || !cpu_features.tsc_khz)
        return false;
    has_deadline = cpu_features.tsc_deadline_timer;
    if (!has_deadline) {
        local_write(REG_TIMER_DIVIDE, DIVIDE_BY_16);
        calibrate();
        if (!count_khz)
            return false;
    }
    irq_vector_claim(VECTOR_TIMER, fn, "timer");
    local_write(REG_LVT_TIMER,
                VECTOR_TIMER | (has_deadline ? TIMER_TSC_DEADLINE : TIMER_ONE_SHOT));
    /* The mode has to be set before the deadline is, and only one of them is an MSR. */
    __asm__ volatile("mfence" ::: "memory");
    klog(KLOG_INFO, "timer with %s", has_deadline ? "TSC deadlines" : "a counter");
    return true;
}

void apic_timer_set(u64 tsc)
{
    u64 now;

    if (has_deadline) {
        wrmsr(MSR_TSC_DEADLINE, tsc);
        return;
    }
    now = rdtsc();
    local_write(REG_TIMER_COUNT,
                tsc <= now ? 1
                           : (u32)MIN((tsc - now) * count_khz / cpu_features.tsc_khz + 1,
                                      (u64)~0u));
}
