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

#include <uapi/syscall.h>

/* errno values */
#define EPERM       1
#define EINVAL      22

static inline long syscall2(long n, long a1, long a2) {
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2) : "rcx", "r11", "memory");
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

/* ===== Test Suite Registration ===== */

struct test_suite test_security_syscalls = {
    .name = "Security Syscalls",
    .cases = (struct test_case[]) {
        { "arch_prctl_get_fs", test_arch_prctl_get_fs_basic, false },
        { "arch_prctl_get_gs", test_arch_prctl_get_gs_basic, false },
        { "arch_prctl_invalid_code", test_arch_prctl_invalid_code, false },
    },
    .num_cases = 3,
};