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
#include <stdbool.h>
#include <sys/random.h>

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

static struct test_case cases[] = {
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