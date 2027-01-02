/*
 * panic.c - the end, and everything that helps to find out why.
 *
 * All of it goes to the serial port and to the screen. It works when the rest of the
 * kernel does not: it takes no locks and allocates nothing, and if it fails itself, it
 * says so on the serial port only and stops.
 */
#include <console.h>
#include <drivers/serial.h>
#include <export.h>
#include <interrupt.h>
#include <io.h>
#include <klog_buffer.h>
#include <kprintf.h>
#include <kstring.h>
#include <ktime.h>
#include <panic.h>
#include <percpu.h>
#include <pmm.h>
#include <symbols.h>
#include <task.h>
#include <version.h>

#define MAX_TASKS_SHOWN 40
#define MESSAGES_SHOWN  10
#define CODE_BEFORE     16
#define CODE_BYTES      32

static volatile int depth;      /* how many panics have begun */

static void __attribute__((format(printf, 1, 2))) say(const char *fmt, ...)
{
    static char line[512];
    __builtin_va_list ap;

    __builtin_va_start(ap, fmt);
    kvsnprintf(line, sizeof(line), fmt, ap);
    __builtin_va_end(ap);
    if (depth == 1) {
        console_write(line);
        return;
    }
    for (const char *c = line; *c; c++) {
        if (*c == '\n')
            serial_putc_blocking('\r');
        serial_putc_blocking(*c);
    }
}

static __noreturn void halt(void)
{
    cli();
    for (;;)
        __asm__ volatile("hlt");
}

/* ------------------------------------------------------------- sections ----- */

/* Before percpu_setup() there is no such thing. */
static const struct percpu_data *this_cpu_or_null(void)
{
    const struct percpu_data *cpu = this_cpu();

    return cpu >= percpu_data && cpu < percpu_data + MAX_CPUS ? cpu : NULL;
}

static void show_where(u64 rip, bool is_return)
{
    const struct percpu_data *cpu = this_cpu_or_null();
    const struct task *t = cpu ? cpu->current : NULL;
    char text[SYMBOL_TEXT_MAX];
    u64 now = ktime_mono_ns() / 1000000;

    say("In:      %s\n", symbol_text(text, sizeof(text), rip, is_return));
    if (t && address_is_mapped((u64)(uintptr_t)t))
        say("Process: %s, pid %u%s\n", t->comm, t->pid,
            t->pid == t->tgid ? "" : ", a thread");
    say("Kernel:  %s %s (%s), cpu %u, up %llu.%03llu s\n", FR_CORE_NAME, KERNEL_VERSION,
        KERNEL_GIT_REV, cpu ? cpu->cpu_id : 0, (unsigned long long)now / 1000,
        (unsigned long long)now % 1000);
}

static void show_registers(const struct interrupt_frame *f)
{
    const struct {
        const char *name;
        u64 value;
    } r[] = {
        { "rip", f->rip }, { "rsp", f->rsp }, { "rbp", f->rbp },
        { "rax", f->rax }, { "rcx", f->rcx }, { "rdx", f->rdx },
        { "rsi", f->rsi }, { "rdi", f->rdi }, { "r8", f->r8 },
        { "r9", f->r9 }, { "r10", f->r10 }, { "r11", f->r11 },
        { "rbx", f->rbx }, { "r12", f->r12 }, { "r13", f->r13 },
        { "r14", f->r14 }, { "r15", f->r15 }, { "ss", f->ss },
        { "cr2", read_cr2() }, { "cr3", read_cr3() }, { "flags", f->rflags },
    };

    say("\nRegisters:\n");
    for (size_t i = 0; i < ARRAY_SIZE(r); i++)
        say("  %-5s %016llx%s", r[i].name, (unsigned long long)r[i].value,
            i % 3 == 2 ? "\n" : "");
}

/* What a disassembler wants. The instruction itself is in brackets. */
static void show_code(u64 rip)
{
    say("Code:");
    for (u64 at = rip - CODE_BEFORE; at < rip - CODE_BEFORE + CODE_BYTES; at++) {
        if (!address_is_mapped(at))
            say(" ??");
        else
            say(at == rip ? " [%02x]" : " %02x", *(const u8 *)(uintptr_t)at);
    }
    say("\n");
}

/* GCC makes no frame for a function that calls nothing, and there is none yet where a call
 * went to a bad address. Then the top of the stack still has where the call came from.
 * Otherwise it can be anything, also an old address, so it gets a question mark. */
static void show_last_call(u64 rsp, u64 next)
{
    char text[SYMBOL_TEXT_MAX];
    struct symbol s;
    u64 address;

    if (rsp & 7 || !address_is_mapped(rsp))
        return;
    address = *(const u64 *)(uintptr_t)rsp;
    if (address != next && symbol_find(address - 1, &s))
        say("? %016llx  %s\n", (unsigned long long)address,
            symbol_text(text, sizeof(text), address, true));
}

/* `f` is NULL if this is not about an exception. */
static void show_calls(const struct interrupt_frame *f, u64 frame_pointer)
{
    u64 calls[STACK_DEPTH_MAX];
    char text[SYMBOL_TEXT_MAX];
    size_t n = stack_walk(frame_pointer, calls, ARRAY_SIZE(calls));

    say("\nCalled from:\n");
    if (f)
        show_last_call(f->rsp, n ? calls[0] : 0);
    for (size_t i = 0; i < n; i++)
        say("  %016llx  %s\n", (unsigned long long)calls[i],
            symbol_text(text, sizeof(text), calls[i], true));
}

/* The function that waits, and not those of the scheduler that it waits with. */
static u64 waits_in(const struct task *t)
{
    u64 calls[8];
    size_t n = stack_walk_task(t, calls, ARRAY_SIZE(calls));
    struct symbol s;

    for (size_t i = 0; i < n; i++)
        if (symbol_find(calls[i] - 1, &s) && (s.module || strncmp(s.file, "sched/", 6)))
            return calls[i];
    return n ? calls[0] : 0;
}

static void show_tasks(void)
{
    static const char *const states[] = {
        [TASK_NEW] = "new", [TASK_RUNNABLE] = "ready", [TASK_RUNNING] = "running",
        [TASK_BLOCKED] = "sleeps", [TASK_STOPPED] = "stopped", [TASK_ZOMBIE] = "zombie",
        [TASK_DEAD] = "dead",
    };
    const struct list_head *pos = task_all_list.next;
    char text[SYMBOL_TEXT_MAX];

    say("\nTasks:\n");
    for (int i = 0; pos && pos != &task_all_list; pos = pos->next, i++) {
        const struct task *t = list_entry(pos, const struct task, all_node);
        bool waits;

        if (!address_is_mapped((u64)(uintptr_t)t) || i == MAX_TASKS_SHOWN) {
            say("  ...\n");
            break;
        }
        waits = t->state == TASK_BLOCKED || t->state == TASK_STOPPED;
        say("  %5u %-15s %-8s %s\n", t->pid, t->comm,
            (size_t)t->state < ARRAY_SIZE(states) ? states[t->state] : "?",
            waits ? symbol_text(text, sizeof(text), waits_in(t), true) : "");
    }
    say("Memory: %llu of %llu KiB are free\n", (unsigned long long)pmm_free_bytes() / 1024,
        (unsigned long long)pmm_total_bytes() / 1024);
}

static void show_messages(void)
{
    static struct klog_entry entry;
    u64 next = klog_next_number();

    klog_break_lock();
    say("\nLast messages:\n");
    for (u64 i = next > MESSAGES_SHOWN ? next - MESSAGES_SHOWN : 0;
         i < next && klog_fetch(i, &entry); i = entry.number + 1)
        say("  [%5llu.%06llu] %s: %s\n", (unsigned long long)entry.time / 1000000,
            (unsigned long long)entry.time % 1000000, entry.subsystem, entry.text);
}

/* --------------------------------------------------------------- panics ----- */

static __noreturn void panic_common(const char *fmt, __builtin_va_list ap,
                                    const struct interrupt_frame *f, u64 frame_pointer)
{
    static char message[256];
    int nth;

    cli();
    nth = __atomic_add_fetch(&depth, 1, __ATOMIC_ACQ_REL);
    if (nth > 2)
        halt();
    if (nth == 1)
        console_begin_panic();
    kvsnprintf(message, sizeof(message), fmt, ap);
    if (nth == 2) {
        say("\n*** and another one while it was reported: %s\n", message);
        if (f)
            show_where(f->rip, false);
        halt();
    }

    say("\n\033[0;97;41m KERNEL PANIC \033[0;1m %s\033[0m\n\n", message);
    show_where(f ? f->rip : ((const u64 *)(uintptr_t)frame_pointer)[1], !f);
    if (f) {
        show_registers(f);
        show_code(f->rip);
    }
    show_calls(f, frame_pointer);
    show_tasks();
    show_messages();
    say("\nThe system has stopped.\n");
    console_sync();
    halt();
}

void panic(const char *fmt, ...)
{
    __builtin_va_list ap;

    __builtin_va_start(ap, fmt);
    panic_common(fmt, ap, NULL, (u64)(uintptr_t)__builtin_frame_address(0));
}
EXPORT_SYMBOL(panic);

void panic_exception(const struct interrupt_frame *f, const char *fmt, ...)
{
    __builtin_va_list ap;

    __builtin_va_start(ap, fmt);
    panic_common(fmt, ap, f, f->rbp);
}
