/*
 * gdt.c — the kernel's GDT and Task State Segment.
 *
 * The layout is normative and documented in
 * docs/src/kernel/privilege-levels.md. Two of its entries look wrong and are
 * not: index 3 is a 32-bit ring-3 descriptor that is never executed, because
 * SYSRET computes CS and SS arithmetically from STAR and the arithmetic is what
 * makes index 5 the descriptor user code actually runs on.
 *
 * The selector constants live in src/include/gdt.h so the bootloader, the
 * kernel, and syscall.c's STAR write cannot drift apart. Only the storage and
 * the three CPU-touching operations are here.
 */
#include <gdt.h>

#include <interrupt.h>
#include <klog.h>
#include <kstring.h>
#include <panic.h>
#include <percpu.h>
#include <types.h>

KLOG_SUBSYSTEM("gdt");

/* ------------------------------------------------- descriptor storage ----- */

/* The pseudo-descriptor handed to LGDT. Ten bytes; the limit is 16 bits and the
 * base is a full doubleword, which is why this cannot be a packed struct of
 * two natural-width fields without an explicit byte count. */
struct gdtr {
    uint16_t limit;
    uint64_t base;
} __attribute__((packed));

/*
 * The task state segment of long mode: stacks for the processor to switch to, and which ports
 * programs may use. The processor defines the layout.
 */
struct tss {
    u32 reserved0;
    u64 rsp[3];                 /* for an interrupt in a less privileged ring. Only rsp[0] is used */
    u64 reserved1;
    u64 ist[7];                 /* for the gates that ask for one, whatever was interrupted */
    u64 reserved2;
    u16 reserved3;
    u16 io_map;                 /* where a map of the ports starts. A 0 bit there allows one */
} __attribute__((packed));

_Static_assert(offsetof(struct tss, rsp) == 0x04, "RSP0 is at 4");
_Static_assert(offsetof(struct tss, ist) == 0x24, "IST1 is at 0x24");
_Static_assert(offsetof(struct tss, io_map) == 0x66, "the offset of the map is at 0x66");
_Static_assert(sizeof(struct tss) == 0x68, "a TSS of long mode has 104 bytes");

/* The boot CPU is the only one so far. Others will need tables of their own. */
static uint64_t gdt[GDT_ENTRIES] __attribute__((aligned(16)));
static struct tss tss __attribute__((aligned(16)));

/*
 * Stacks for what has to work when the stack of the kernel does not: a double fault, which is how
 * a full one ends, and NMIs and machine checks, which can also come in the two instructions of a
 * system call where the stack is still that of the program.
 */
#define IST_STACK_SIZE 8192

static u8 ist_stacks[IST_COUNT][IST_STACK_SIZE] __attribute__((aligned(16)));

/* ------------------------------------------------- assembly entry points -- */

/*
 * Both of these are far jumps. LGDT and LTR change the CPU's idea of what the
 * current code segment is, and only a far return reliably reloads CS — a near
 * jump leaves it pointing at a descriptor the CPU may have just invalidated.
 * interrupt_entry.S carries both, along with the segment reloads that have to
 * accompany a CS change.
 */
void gdt_flush(uint64_t gdt_pointer, uint16_t code_selector,
           uint16_t data_selector);
void tss_flush(uint16_t tss_selector);

/* ------------------------------------------------- private helpers --------- */

static void gdt_set(unsigned index, uint64_t entry)
{
    ASSERT_MSG(index < GDT_ENTRIES, "gdt: descriptor index %u out of range",
          index);
    gdt[index] = entry;
}

bool gdt_have_ist(uint8_t ist)
{
    return ist >= 1 && ist <= IST_COUNT && tss.ist[ist - 1] != 0;
}

/* ------------------------------------------------- public interface ------- */

void gdt_reload(uint32_t cpu)
{
    /*
     * Per-CPU, per the docs. With a single GDT and a single TSS there is
     * nothing to vary yet; the parameter is part of the interface so that
     * secondary-CPU startup is a local operation rather than a redesign.
     */
    (void)cpu;

    gdt_set(GDT_INDEX_NULL,    0);
    gdt_set(GDT_INDEX_KCODE,   GDT_LCODE64);
    gdt_set(GDT_INDEX_KDATA,   GDT_LDATA64);
    /* The STAR base. Never executed; see the file comment. */
    gdt_set(GDT_INDEX_UCODE32, GDT_LUSERCODE32);
    gdt_set(GDT_INDEX_UDATA,   GDT_LUSERDATA);
    gdt_set(GDT_INDEX_UCODE64, GDT_LUSER64);

    memset(&tss, 0, sizeof(tss));
    for (unsigned i = 0; i < IST_COUNT; i++)
        tss.ist[i] = (u64)(uintptr_t)ist_stacks[i] + IST_STACK_SIZE;
    /* The map would be behind the end of the segment, so programs cannot use any port. */
    tss.io_map = sizeof(tss);

    gdt_set(GDT_INDEX_TSS, GDT_TSS_DESC64_LOW((uint64_t)&tss, sizeof(tss) - 1));
    gdt_set(GDT_INDEX_TSS + 1, GDT_TSS_DESC64_HIGH((uint64_t)&tss));

    struct gdtr gdtr = {
        .limit = sizeof(gdt) - 1,
        .base  = (uint64_t)gdt,
    };

    /* CS first, then the TSS. A ring-3 interrupt before the LTR would load
     * RSP0 from a TSS the CPU is not using yet and run on a null stack. */
    gdt_flush((uint64_t)&gdtr, KERNEL_CODE_SELECTOR, KERNEL_DATA_SELECTOR);

    /*
     * Before the TSS, because it is the first thing after the reload that
     * can read a segment register, and GS.base is not what it was.
     *
     * gdt_flush reloads GS with a selector, which is the only thing that
     * refreshes its cached descriptor -- and which also replaces the hidden
     * base with the descriptor's, zero for a flat segment. The per-CPU
     * pointer is destroyed by the reload that makes the segment registers
     * correct, so it goes back here. The very next statement in this
     * function is a klog(), which reads this_cpu_id().
     */
    percpu_install_gs_base(cpu);

    tss_flush(TSS_SELECTOR);

    klog(KLOG_INFO, "cpu %u, %u entries, kcode=%#x kdata=%#x "
         "ucode32=%#x udata=%#x ucode64=%#x tss=%#x\n",
         cpu, GDT_ENTRIES, KERNEL_CODE_SELECTOR, KERNEL_DATA_SELECTOR,
         USER_CODE_SELECTOR, USER_DATA_SELECTOR, USER_CODE64_SELECTOR,
         TSS_SELECTOR);
}

void tss_set_kernel_stack(void *stack_top)
{
    tss.rsp[0] = (uint64_t)stack_top;
}
