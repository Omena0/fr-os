/*
 * test_security_syscalls.c - Security syscall tests
 *
 * arch_prctl. Users and groups are in test_users.c.
 */

#include "test_framework.h"
#include <unistd.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdbool.h>
#include <sys/random.h>
#include <sys/wait.h>

#include <uapi/syscall.h>

/* errno values */
#define EPERM       1
#define EINVAL      22

static inline long syscall2(long n, long a1, long a2) {
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall3(long n, long a1, long a2, long a3) {
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3)
                 : "rcx", "r11", "memory");
    return ret;
}

/* ===== arch_prctl ===== */

static int test_arch_prctl_get_fs_basic(void) {
    uint64_t addr = 0;
    long ret = syscall2(SYS_arch_prctl, ARCH_GET_FS, (long)&addr);
    /* ARCH_GET_FS should return current FS base or -EINVAL */
    TEST_ASSERT(ret == 0 || ret == -EINVAL, "ARCH_GET_FS should work or return -EINVAL");
    return TEST_PASS;
}

static int test_arch_prctl_get_gs_basic(void) {
    uint64_t addr = 0;
    long ret = syscall2(SYS_arch_prctl, ARCH_GET_GS, (long)&addr);
    TEST_ASSERT(ret == 0 || ret == -EINVAL, "ARCH_GET_GS should work or return -EINVAL");
    return TEST_PASS;
}

static int test_arch_prctl_invalid_code(void) {
    uint64_t addr = 0;
    long ret = syscall2(SYS_arch_prctl, 999 /* invalid code */, (long)&addr);
    TEST_ASSERT(ret == -EINVAL, "invalid arch_prctl code should return -EINVAL");
    return TEST_PASS;
}

/* ===== random numbers ===== */

/* With 4096 random bytes, each value comes 16 times on average, and hardly ever 60. */
static bool looks_random(const unsigned char *bytes, size_t size)
{
    unsigned count[256] = { 0 };

    for (size_t i = 0; i < size; i++)
        if (++count[bytes[i]] > 60)
            return false;
    return true;
}

static int test_getrandom(void) {
    static unsigned char a[4096], b[4096];
    int fd = open("/dev/urandom", O_RDWR);

    TEST_ASSERT_EQ(getrandom(a, sizeof(a), 0), sizeof(a), "as many as were asked for");
    TEST_ASSERT(looks_random(a, sizeof(a)), "random bytes");
    TEST_ASSERT_EQ(read(fd, b, sizeof(b)), sizeof(b), "the device gives them too");
    TEST_ASSERT(looks_random(b, sizeof(b)) && memcmp(a, b, sizeof(a)), "and others each time");
    TEST_ASSERT_EQ(write(fd, a, 13), 13, "anybody can add to them");
    close(fd);
    TEST_ASSERT_EQ(getentropy(a, 257), -1, "getentropy has a limit");
    TEST_ASSERT_EQ(getentropy(a, 256), 0, "and works up to it");
    TEST_ASSERT_EQ(syscall3(SYS_getrandom, (long)a, 1, 64), -EINVAL, "an unknown flag");
    TEST_ASSERT_EQ(syscall3(SYS_getrandom, 8, 1, 0), -EFAULT, "a bad address");
    return TEST_PASS;
}

/* ===== Test Suite Registration ===== */

static sigjmp_buf denied;

static void on_denied(int number)
{
    siglongjmp(denied, number);
}

/* Programs cannot use hardware: a map in the TSS that is wrong would let them. */
static int test_no_ports(void)
{
    volatile int allowed = 0;
    volatile unsigned port;

    signal(SIGSEGV, on_denied);
    /* All of the map that could overlap the TSS, and after that one in each 256. */
    for (port = 0; port < 0x10000; port += port < 0x400 ? 1 : 0x100)
        if (!sigsetjmp(denied, 1)) {
            unsigned char value;

            asm volatile("inb %w1, %b0" : "=a"(value) : "d"(port));
            allowed++;
        }
    signal(SIGSEGV, SIG_DFL);
    TEST_ASSERT_EQ(allowed, 0, "no port can be read");
    return TEST_PASS;
}

/* Every exception that a program can cause is a signal, and nothing for the kernel. */
static int test_exceptions(void)
{
    static const int wanted[] = { SIGTRAP, SIGTRAP, SIGTRAP, SIGILL, SIGFPE, SIGSEGV, SIGSEGV };

    for (int i = 0; i < (int)(sizeof(wanted) / sizeof(wanted[0])); i++) {
        int status = 0;
        pid_t pid = fork();

        if (!pid) {
            switch (i) {
            case 0: asm volatile("pushfq; orq $0x100, (%%rsp); popfq; nop" ::: "cc", "memory"); break;
            case 1: asm volatile(".byte 0xf1"); break;      /* int1 */
            case 2: asm volatile("int3"); break;
            case 3: asm volatile("ud2"); break;
            case 4: asm volatile("divl %0" :: "r"(0) : "eax", "edx"); break;
            case 5: asm volatile("hlt"); break;
            case 6: asm volatile("int $8"); break;          /* looks like a double fault */
            }
            _exit(0);
        }
        waitpid(pid, &status, 0);
        TEST_ASSERT(WIFSIGNALED(status), "it ends");
        TEST_ASSERT_EQ(WTERMSIG(status), wanted[i], "with the right signal");
    }
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "exceptions", test_exceptions, false },
    { "no_ports", test_no_ports, false },
    { "arch_prctl_get_fs", test_arch_prctl_get_fs_basic, false },
    { "arch_prctl_get_gs", test_arch_prctl_get_gs_basic, false },
    { "arch_prctl_invalid_code", test_arch_prctl_invalid_code, false },
    { "getrandom", test_getrandom, false },
};

struct test_suite test_security_syscalls = {
    .name = "Security Syscalls",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};