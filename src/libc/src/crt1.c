/*
 * crt1.c — ELF entry point and libc initialization.
 *
 * _start is the global entry symbol. The kernel enters a process through
 * iretq (process.c's process_enter_user -> ret_to_user), so the only state it
 * can hand over is the stack pointer. At the first instruction of _start the
 * stack holds the standard process vector, exactly as Linux builds it:
 *
 *   sp + 0            argc
 *   sp + 8            argv[0] .. argv[argc-1], then NULL
 *                     envp[0] .. , then NULL
 *                     auxv key/value pairs, terminated by AT_NULL
 *
 * The register-only SysV entry ABI (argc in RDI, argv in RSI, envp in RDX,
 * auxv in RCX) is a *glibc* convention, adopted here by an earlier version of
 * this file. iretq restores only RIP, CS, RFLAGS, RSP and SS, so RDI/RSI/RDX/RCX
 * hold whatever the kernel's last C statement left in them and every one of
 * them is garbage from the process's point of view.
 *
 * _start reads the vector off the stack, publishes it, establishes the thread
 * pointer, runs the .init_array constructors, calls __libc_init(), then
 * main(argc, argv, envp), then exit(ret). Never returns.
 *
 * The thread pointer comes first, because errno is a thread-local variable, and so nothing
 * that could fail works without it. See tls.c.
 */
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <unistd.h>
#include <sys/auxv.h>
#include <stdlib.h>
#include "thread_impl.h"

extern void __libc_init(void);
extern int main(int argc, char **argv, char **envp);
extern void exit(int status) __attribute__((noreturn));

/* Raw syscall trampolines, for the paths that must not touch errno. */
extern long __syscall1(long number, long a1);
extern long __syscall3(long number, long a1, long a2, long a3);


int __libc_argc;
char **__libc_argv;
char **__libc_envp;
unsigned long *__libc_auxv;
uintptr_t __stack_chk_guard;

char **environ;
extern char **__environ __attribute__((alias("environ")));
char *program_invocation_name = "", *program_invocation_short_name = "";

/*
 * The constructor table. GNU ld emits both of these for the .init_array output
 * section, but only when something references them, which is why they are named
 * here rather than left to the linker: without a reference the section still
 * exists and still holds every __attribute__((constructor)) in the program, and
 * nothing would ever call it. When the program has no constructors at all the
 * two symbols are equal and the loop below does nothing.
 */
extern void (*__init_array_start[])(void);
extern void (*__init_array_end[])(void);

static unsigned long rdtsc(void)
{
    unsigned int lo, hi;

    __asm__ __volatile__("rdtsc" : "=a"(lo), "=d"(hi));
    return ((unsigned long)hi << 32) | lo;
}

static unsigned long get_random_seed(void)
{
    /* AT_RANDOM's value is the *address* of 16 kernel-supplied random
     * bytes, not the bytes themselves. */
    if (__libc_auxv) {
        unsigned long *auxv = __libc_auxv;

        while (auxv[0] != AT_NULL) {
            if (auxv[0] == AT_RANDOM) {
                unsigned long seed;

                /* Use memcpy instead of a pointer cast:
                 * auxv[1] is a kernel-supplied address
                 * whose alignment isn't guaranteed for
                 * unsigned long access. */
                __builtin_memcpy(&seed, (void *)(uintptr_t)auxv[1], sizeof(seed));
                return seed;
            }
            auxv += 2;
        }
    }
    /* Fallback: TSC */
    return rdtsc();
}

/*
 * On Linux the same numbers are other system calls, and a program would do who knows what.
 * It happens: configure scripts like to run what they have compiled. Only Linux says how many
 * clock ticks a second has.
 */
static void refuse_linux(const unsigned long *auxv)
{
    enum { LINUX_AT_CLKTCK = 17, LINUX_WRITE = 1, LINUX_EXIT_GROUP = 231 };
    static const char message[] = "This is a program for Fr OS, and not for Linux.\n";

    for (; auxv[0] != AT_NULL; auxv += 2)
        if (auxv[0] == LINUX_AT_CLKTCK) {
            __syscall3(LINUX_WRITE, 2, (long)message, sizeof(message) - 1);
            __syscall1(LINUX_EXIT_GROUP, 126);
        }
}

static void run_init_array(void)
{
    void (**ctor)(void);

    for (ctor = __init_array_start; ctor < __init_array_end; ctor++)
        (*ctor)();
}

void __libc_init(void)
{
    /* Initialize stack guard */
    __stack_chk_guard = get_random_seed();
    /* Initialize allocator (creates initial arena if needed) */
    /* malloc(1) will trigger arena creation */
    void *p = malloc(1);

    if (p)
        free(p);
}

void __stack_chk_fail(void)
{
    /* Stack smashing detected */
    __asm__ __volatile__("int3" ::: "memory");
    /* If we somehow continue, abort */
    for (;;)
        __asm__ __volatile__("hlt");
}

/*
 * The kernel's half of the entry contract: read the process vector off the
 * stack, publish it, and hand over to main. Kept out of _start so that the
 * only code between the iretq target and the first ordinary C function is the
 * register shuffle below.
 *
 * `used` because the only reference to it is the `call` inside _start's
 * assembly template, which the C front end cannot see: without it GCC treats
 * the static function as unreferenced, does not emit its body, and the link
 * fails on an undefined symbol that the source plainly defines.
 */
static __attribute__((used, noreturn)) void
__libc_start_c(unsigned long *sp)
{
    char **argv;

    __libc_argc = (int)sp[0];
    argv = (char **)&sp[1];
    __libc_argv = argv;
    __libc_envp = argv + __libc_argc + 1;

    /* envp[] is NULL-terminated; the auxv pairs start one word later. */
    {
        unsigned long *scan = (unsigned long *)__libc_envp;

        while (*scan)
            scan++;
        __libc_auxv = scan + 1;
        refuse_linux(__libc_auxv);
    }

    environ = __libc_envp;
    if (__libc_argc) {
        char *slash = strrchr(argv[0], '/');

        program_invocation_name = argv[0];
        program_invocation_short_name = slash ? slash + 1 : argv[0];
    }

    /*
     * Before the constructors, and before __libc_init. Both can reach
     * thread-local storage -- a constructor that calls into stdio touches
     * errno, and __libc_init() calls malloc() -- and neither can be trusted
     * to do so before the thread pointer exists.
     */
    __tls_start();

    /*
     * Constructors run before __libc_init and before main. A constructor
     * that calls into stdio or the allocator therefore sees a libc whose
     * globals are published but whose arena does not exist yet; that is the
     * same guarantee main() gets, and __libc_init is deliberately not made
     * to run first because a constructor may legitimately be what decides
     * the process is worth starting at all.
     */
    run_init_array();

    __libc_init();

    int ret = main(__libc_argc, __libc_argv, __libc_envp);

    exit(ret);
}

__attribute__((noreturn, naked))
void _start(void)
{
    /*
     * Written in the no-operand asm form on purpose. Inside a naked
     * function GCC hands the template straight to the assembler without
     * substituting operands, so an operand list here would make it try to
     * read %ebp and %rsp as operand references and fail to parse. There is
     * nothing to pass anyway: the stack pointer is the argument.
     *
     * RSP is already 16-byte aligned: ret_to_user pads the iretq frame so
     * that its padding pop lands the user on the boundary. The AND is belt
     * and braces -- a misaligned first call would misalign every stack the
     * program ever has, and nothing later could recover it.
     *
     * __libc_start_c is called rather than jumped to, so that RSP is 8 mod
     * 16 at the top of its own frame, per the SysV call convention, which
     * is what lets it be an ordinary C function.
     */
    __asm__(
        "xorl %ebp, %ebp\n\t"        /* terminate the backtrace chain */
        "movq %rsp, %rdi\n\t"
        "andq $-16, %rsp\n\t"
        "call __libc_start_c\n\t"
        "hlt\n\t");
}
