/*
 * symbols.c - names for addresses, and walking the stack. See symbols.h.
 */
#include <cred.h>
#include <interrupt.h>
#include <kprintf.h>
#include <kstring.h>
#include <module.h>
#include <procfs.h>
#include <symbols.h>
#include <symbol_table.h>
#include <task.h>
#include <vmm.h>

/* From link.ld. */
extern const char _stext[], _etext[];

/* -------------------------------------------------------------- symbols ----- */

static u64 text_start(u32 i)
{
    return (u64)(uintptr_t)_stext + symbol_starts[i];
}

static void describe(u32 i, struct symbol *out)
{
    u64 end = i + 1 < symbol_count ? text_start(i + 1) : (u64)(uintptr_t)_etext;

    *out = (struct symbol){
        .name = symbol_names + symbol_name_offsets[i],
        .file = symbol_files[symbol_file_of[i]],
        .start = text_start(i), .size = end - text_start(i),
    };
}

bool symbol_find(u64 address, struct symbol *out)
{
    u32 low = 0, high = symbol_count;

    if (address < (u64)(uintptr_t)_stext || address >= (u64)(uintptr_t)_etext)
        return module_find_function(address, out);
    /* The last one that does not start after it. */
    while (low < high) {
        u32 middle = (low + high) / 2;

        if (text_start(middle) <= address)
            low = middle + 1;
        else
            high = middle;
    }
    if (!low)
        return false;
    describe(low - 1, out);
    return true;
}

const char *symbol_text(char *buf, size_t size, u64 address, bool is_return)
{
    struct symbol s;

    if (!symbol_find(address - is_return, &s))
        ksnprintf(buf, size, "0x%016llx", (unsigned long long)address);
    else
        ksnprintf(buf, size, "%s+0x%llx/0x%llx (%s%s)", s.name,
                  (unsigned long long)(address - s.start), (unsigned long long)s.size,
                  s.module ? "module " : "", s.module ? s.module : s.file);
    return buf;
}

/* ---------------------------------------------------------------- stack ----- */

bool address_is_mapped(u64 address)
{
    u64 entry = read_cr3();

    if (address < PHYS_DIRECT_MAP)
        return false;
    for (int shift = 39; shift >= 12; shift -= 9) {
        const u64 *table = phys_to_virt(entry & 0x000FFFFFFFFFF000ULL);

        entry = table[(address >> shift) & 511];
        if (!(entry & 1))
            return false;
        if (shift < 39 && entry & 0x80)         /* a large page */
            return true;
    }
    return true;
}

/* What the compiler puts at the start of each function (-fno-omit-frame-pointer). */
struct stack_frame {
    u64 next;
    u64 returns_to;
};

static const struct stack_frame *frame_at(u64 address)
{
    if (address & 7 || !address_is_mapped(address) ||
        !address_is_mapped(address + sizeof(struct stack_frame) - 1))
        return NULL;
    return (const struct stack_frame *)(uintptr_t)address;
}

size_t stack_walk(u64 frame_pointer, u64 *out, size_t max)
{
    const struct stack_frame *frame;
    struct symbol s;
    size_t n = 0;

    while (n < max && (frame = frame_at(frame_pointer)) != NULL &&
           symbol_find(frame->returns_to - 1, &s)) {
        out[n++] = frame->returns_to;
        /* An interrupt: what it interrupted has not been called, so it has no frame. Its
         * registers are where the call of interrupt_dispatch() has left them. */
        if (!strcmp(s.name, "interrupt_common")) {
            const struct interrupt_frame *f = (const void *)(frame + 1);

            if (!address_is_mapped((u64)(uintptr_t)f + sizeof(*f) - 1) || frame_from_user(f))
                break;
            if (n < max)
                out[n++] = f->rip;
        }
        if (frame->next <= frame_pointer)
            break;
        frame_pointer = frame->next;
    }
    return n;
}

size_t stack_walk_task(const struct task *t, u64 *out, size_t max)
{
    const struct context *saved = (const void *)(uintptr_t)t->context_rsp;
    u64 stack = (u64)(uintptr_t)t->kernel_stack;

    if (!max || !stack || t->context_rsp < stack ||
        t->context_rsp + sizeof(*saved) > stack + TASK_KERNEL_STACK_SIZE)
        return 0;
    out[0] = saved->rip;
    return 1 + stack_walk(saved->rbp, out + 1, max - 1);
}

/* ------------------------------------------------------- /proc/kallsyms ----- */

/* Nothing for users, because the addresses help to attack the kernel. */
static void show_kallsyms(struct textbuf *out)
{
    if (!capable(CAP_SYS_ADMIN))
        return;
    for (u32 i = 0; i < symbol_count; i++) {
        struct symbol s;

        describe(i, &s);
        text_printf(out, "%016llx t %s\n", (unsigned long long)s.start, s.name);
    }
    modules_show_functions(out);
}

static int symbols_init(void)
{
    return procfs_add("kallsyms", show_kallsyms);
}

module_init(symbols_init);
