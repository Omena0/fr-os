/*
 * test_signal_context.c - what a handler gets to know about an exception and about the program,
 * and what it can change.
 */
#include "test_framework.h"
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <ucontext.h>
#include <unistd.h>

static void handle(int sig, void (*handler)(int, siginfo_t *, void *), unsigned long flags)
{
    struct sigaction act = { .sa_sigaction = handler, .sa_flags = SA_SIGINFO | flags };

    sigaction(sig, &act, NULL);
}

/* ------------------------------------------------------------- registers ---- */

static ucontext_t seen;

#define REGISTERS 15

/* Loads all registers but rsp from r[], in the order of `numbers` below, has an exception, and
 * stores what they are then. */
void load_and_trap(uint64_t r[REGISTERS]);
asm(".text\n"
    "load_and_trap:\n"
    "    push %rbx; push %rbp; push %r12; push %r13; push %r14; push %r15; push %rdi\n"
    "    mov 0(%rdi), %rax;    mov 8(%rdi), %rbx;    mov 16(%rdi), %rcx;  mov 24(%rdi), %rdx\n"
    "    mov 32(%rdi), %rsi;   mov 48(%rdi), %rbp;   mov 56(%rdi), %r8;   mov 64(%rdi), %r9\n"
    "    mov 72(%rdi), %r10;   mov 80(%rdi), %r11;   mov 88(%rdi), %r12;  mov 96(%rdi), %r13\n"
    "    mov 104(%rdi), %r14;  mov 112(%rdi), %r15;  mov 40(%rdi), %rdi\n"
    "    ud2\n"
    "    xchg %rdi, (%rsp)\n"
    "    mov %rax, 0(%rdi);    mov %rbx, 8(%rdi);    mov %rcx, 16(%rdi);  mov %rdx, 24(%rdi)\n"
    "    mov %rsi, 32(%rdi);   mov %rbp, 48(%rdi);   mov %r8, 56(%rdi);   mov %r9, 64(%rdi)\n"
    "    mov %r10, 72(%rdi);   mov %r11, 80(%rdi);   mov %r12, 88(%rdi);  mov %r13, 96(%rdi)\n"
    "    mov %r14, 104(%rdi);  mov %r15, 112(%rdi);  pop %rax;            mov %rax, 40(%rdi)\n"
    "    pop %r15; pop %r14; pop %r13; pop %r12; pop %rbp; pop %rbx\n"
    "    ret\n");

static const int numbers[REGISTERS] = {
    REG_RAX, REG_RBX, REG_RCX, REG_RDX, REG_RSI, REG_RDI, REG_RBP, REG_R8,
    REG_R9, REG_R10, REG_R11, REG_R12, REG_R13, REG_R14, REG_R15,
};

static void change_all(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;

    (void)sig;
    (void)info;
    seen = *uc;
    for (int i = 0; i < REGISTERS; i++)
        uc->uc_mcontext.gregs[numbers[i]] ^= 0xFF;
    uc->uc_mcontext.gregs[REG_RIP] += 2;        /* after the UD2 */
}

static int test_registers(void)
{
    uint64_t r[REGISTERS];

    for (int i = 0; i < REGISTERS; i++)
        r[i] = 0x1122334455667700ULL + (unsigned)i;
    handle(SIGILL, change_all, 0);
    load_and_trap(r);
    signal(SIGILL, SIG_DFL);
    for (int i = 0; i < REGISTERS; i++) {
        TEST_ASSERT_EQ((uint64_t)seen.uc_mcontext.gregs[numbers[i]],
                       0x1122334455667700ULL + (unsigned)i, "the handler sees it");
        TEST_ASSERT_EQ(r[i], 0x11223344556677FFULL - (unsigned)i, "and can change it");
    }
    TEST_ASSERT_EQ(seen.uc_mcontext.gregs[REG_TRAPNO], 6, "the number of #UD");
    TEST_ASSERT_EQ(seen.uc_mcontext.gregs[REG_CSGSFS] & 3, 3, "ring 3");
    TEST_ASSERT(seen.uc_mcontext.gregs[REG_RSP] > (greg_t)(uintptr_t)r - 65536 &&
                seen.uc_mcontext.gregs[REG_RSP] < (greg_t)(uintptr_t)r, "the stack");
    return TEST_PASS;
}

static void change_rest(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;

    (void)sig;
    (void)info;
    uc->uc_mcontext.fpregs->_xmm[7].element[0] += 1;
    sigaddset(&uc->uc_sigmask, SIGUSR2);
    sigdelset(&uc->uc_sigmask, SIGWINCH);
    /* Not for a program to choose: IOPL 3, and interrupts off. */
    uc->uc_mcontext.gregs[REG_EFL] |= 0x3000;
    uc->uc_mcontext.gregs[REG_EFL] &= ~0x200LL;
}

static int test_mask_and_sse(void)
{
    sigset_t before, now;
    unsigned value = 41;
    uint64_t flags;
    long rc;

    sigprocmask(SIG_SETMASK, NULL, &before);
    now = before;
    sigaddset(&now, SIGWINCH);
    sigprocmask(SIG_SETMASK, &now, NULL);
    handle(SIGUSR1, change_rest, 0);
    asm volatile("movd %2, %%xmm7\n syscall\n movd %%xmm7, %2\n pushfq\n pop %1"
                 : "=a"(rc), "=&r"(flags), "+r"(value)
                 : "0"((long)SYS_tkill), "D"((long)gettid()), "S"((long)SIGUSR1)
                 : "rcx", "r11", "xmm7", "memory", "cc");
    signal(SIGUSR1, SIG_DFL);
    sigprocmask(SIG_SETMASK, &before, &now);
    TEST_ASSERT_EQ(rc, 0, "the result of the call is kept");
    TEST_ASSERT_EQ(value, 42, "an SSE register");
    TEST_ASSERT_EQ(flags & 0x3200, 0x200, "the flags that are not for programs");
    TEST_ASSERT_EQ(sigismember(&now, SIGUSR2), 1, "a signal that is blocked now");
    TEST_ASSERT_EQ(sigismember(&now, SIGWINCH), 0, "and one that is not any more");
    return TEST_PASS;
}

/* ------------------------------------------------------------ exceptions ---- */

static sigjmp_buf back;
static siginfo_t got;

static void on_exception(int sig, siginfo_t *info, void *context)
{
    seen = *(ucontext_t *)context;
    got = *info;
    siglongjmp(back, sig);
}

/* The signal that `statement` causes. */
#define SIGNAL_OF(statement) ({                                         \
    int sig_ = sigsetjmp(back, 1);                                      \
    if (!sig_) { statement; }                                           \
    sig_; })

static void divide_floats(void)
{
    unsigned control = 0x1F80 & ~0x200u;        /* #XM for a division by 0 */

    asm volatile("ldmxcsr %0\n divss %1, %2" :: "m"(control), "x"(0.0f), "x"(1.0f));
}

static void divide_x87(void)
{
    unsigned short control = 0x037F & ~0x4u;

    asm volatile("fldcw %0\n fld1\n fldz\n fdivrp\n fwait" :: "m"(control) : "st", "st(1)");
}

/* The processor that QEMU emulates without KVM has no exceptions of SSE. */
static bool is_emulated(void)
{
    uint32_t a = 0x40000000, b, c, d;

    asm volatile("cpuid" : "+a"(a), "=b"(b), "=c"(c), "=d"(d));
    return b == 0x54474354;     /* "TCGT" */
}

static int check_codes(void)
{
    volatile char *file, *fixed;
    int fd;

    TEST_ASSERT_EQ(SIGNAL_OF(*(volatile char *)0x1234 = 1), SIGSEGV, "no such page");
    TEST_ASSERT_EQ(got.si_code, SEGV_MAPERR, "which is not mapped");
    TEST_ASSERT_EQ((long)got.si_addr, 0x1234, "its address");
    TEST_ASSERT_EQ(seen.uc_mcontext.gregs[REG_CR2], 0x1234, "also in the context");
    TEST_ASSERT_EQ(seen.uc_mcontext.gregs[REG_ERR] & 2, 2, "a write");
    TEST_ASSERT_EQ(seen.uc_mcontext.gregs[REG_TRAPNO], 14, "a page fault");

    fixed = mmap(NULL, 4096, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT_EQ(SIGNAL_OF(fixed[5] = 1), SIGSEGV, "only for reading");
    TEST_ASSERT_EQ(got.si_code, SEGV_ACCERR, "not allowed");
    TEST_ASSERT(got.si_addr == fixed + 5, "its address");
    munmap((void *)fixed, 4096);

    TEST_ASSERT_EQ(SIGNAL_OF(asm volatile("hlt")), SIGSEGV, "not for programs");
    TEST_ASSERT_EQ(got.si_code, SI_KERNEL, "the CPU gives no address");

    fd = open("/tmp/signal-context", O_RDWR | O_CREAT | O_TRUNC, 0600);
    file = mmap(NULL, 4096, PROT_READ, MAP_SHARED, fd, 0);
    TEST_ASSERT_EQ(SIGNAL_OF((void)file[7]), SIGBUS, "after the end of the file");
    TEST_ASSERT_EQ(got.si_code, BUS_ADRERR, "no such address");
    TEST_ASSERT(got.si_addr == file + 7, "its address");
    munmap((void *)file, 4096);
    close(fd);
    unlink("/tmp/signal-context");

    TEST_ASSERT_EQ(SIGNAL_OF(asm volatile("divl %0" :: "r"(0) : "eax", "edx", "cc")), SIGFPE,
                   "an integer");
    TEST_ASSERT_EQ(got.si_code, FPE_INTDIV, "divided by 0");
    TEST_ASSERT_EQ((greg_t)(uintptr_t)got.si_addr, seen.uc_mcontext.gregs[REG_RIP], "where");
    if (!is_emulated()) {
        TEST_ASSERT_EQ(SIGNAL_OF(divide_floats()), SIGFPE, "a float");
        TEST_ASSERT_EQ(got.si_code, FPE_FLTDIV, "divided by 0");
    }
    TEST_ASSERT_EQ(SIGNAL_OF(divide_x87()), SIGFPE, "and with the x87");
    TEST_ASSERT_EQ(got.si_code, FPE_FLTDIV, "divided by 0");

    TEST_ASSERT_EQ(SIGNAL_OF(asm volatile("ud2")), SIGILL, "no instruction");
    TEST_ASSERT_EQ(got.si_code, ILL_ILLOPN, "its code");
    TEST_ASSERT_EQ(SIGNAL_OF(asm volatile("int3")), SIGTRAP, "a breakpoint");
    TEST_ASSERT_EQ(got.si_code, SI_KERNEL, "as Linux has it");
    return TEST_PASS;
}

static int test_codes(void)
{
    static const int signals[] = { SIGSEGV, SIGBUS, SIGFPE, SIGILL, SIGTRAP };
    int result;

    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
        handle(signals[i], on_exception, 0);
    result = check_codes();
    for (size_t i = 0; i < sizeof(signals) / sizeof(signals[0]); i++)
        signal(signals[i], SIG_DFL);
    asm volatile("fninit\n ldmxcsr %0" :: "m"(*&(const unsigned){ 0x1F80 }));
    return result;
}

/* ------------------------------------------------------- alternate stack ---- */

static char alternate[16384];
static int flags_after_inner, inner_ran;

static bool is_on_alternate(const void *p)
{
    return (const char *)p >= alternate && (const char *)p < alternate + sizeof(alternate);
}

static void inner(int sig, siginfo_t *info, void *context)
{
    ucontext_t *uc = context;

    (void)sig;
    inner_ran = is_on_alternate(info) && (uc->uc_stack.ss_flags & SS_ONSTACK);
}

static void outer(int sig, siginfo_t *info, void *context)
{
    stack_t now;

    (void)sig;
    (void)info;
    seen = *(ucontext_t *)context;
    raise(SIGUSR2);
    sigaltstack(NULL, &now);
    flags_after_inner = now.ss_flags;
}

static int test_nested_on_alternate_stack(void)
{
    stack_t stack = { .ss_sp = alternate, .ss_size = sizeof(alternate) }, now;

    TEST_ASSERT_EQ(sigaltstack(&stack, NULL), 0, "set it");
    handle(SIGUSR1, outer, SA_ONSTACK);
    handle(SIGUSR2, inner, SA_ONSTACK);
    raise(SIGUSR1);
    TEST_ASSERT(seen.uc_stack.ss_sp == alternate && !seen.uc_stack.ss_flags,
                "the program was not on it");
    TEST_ASSERT_EQ(inner_ran, 1, "the second handler is below the first");
    TEST_ASSERT_EQ(flags_after_inner, SS_ONSTACK, "after it, the first is still on it");

    /* Leave a handler without returning. */
    handle(SIGUSR1, on_exception, SA_ONSTACK);
    TEST_ASSERT_EQ(SIGNAL_OF(raise(SIGUSR1)), SIGUSR1, "a jump out of a handler");
    sigaltstack(NULL, &now);
    TEST_ASSERT_EQ(now.ss_flags, 0, "leaves the stack");

    stack.ss_flags = SS_DISABLE;
    TEST_ASSERT_EQ(sigaltstack(&stack, NULL), 0, "remove it");
    signal(SIGUSR1, SIG_DFL);
    signal(SIGUSR2, SIG_DFL);
    return TEST_PASS;
}

/* A program that has no stack left can only handle that on another one. */
static int overflow(int depth)
{
    volatile char here[4096];

    here[0] = (char)depth;
    return depth < 0 ? 0 : overflow(depth + 1) + here[0];
}

static int test_stack_overflow(void)
{
    stack_t stack = { .ss_sp = alternate, .ss_size = sizeof(alternate) };
    int status = 0;
    pid_t pid = fork();

    if (!pid) {
        sigaltstack(&stack, NULL);
        handle(SIGSEGV, on_exception, SA_ONSTACK);
        _exit(SIGNAL_OF(overflow(1)) == SIGSEGV ? 7 : 1);
    }
    waitpid(pid, &status, 0);
    TEST_ASSERT(WIFEXITED(status) && WEXITSTATUS(status) == 7, "the handler runs");
    pid = fork();
    if (!pid) {
        handle(SIGSEGV, on_exception, 0);
        _exit(SIGNAL_OF(overflow(1)));
    }
    waitpid(pid, &status, 0);
    TEST_ASSERT(WIFSIGNALED(status) && WTERMSIG(status) == SIGSEGV, "there is no place for it");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "registers", test_registers, false },
    { "mask_and_sse", test_mask_and_sse, false },
    { "codes", test_codes, false },
    { "nested_on_alternate_stack", test_nested_on_alternate_stack, false },
    { "stack_overflow", test_stack_overflow, false },
};

struct test_suite test_signal_context = {
    .name = "Signal Context",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
