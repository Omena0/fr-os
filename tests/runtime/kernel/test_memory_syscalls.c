/*
 * test_memory_syscalls.c - mmap(2) and its relatives, brk(2), and what fork(2) does with
 * memory.
 */
#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

/* The system calls themselves return an error as a negative number. */
#define CHECK_MMAP(addr, msg) \
    do { \
        if ((long)(addr) < 0) { \
            test_fail(__FILE__, __LINE__, #addr " >= 0", msg); \
            return TEST_FAIL; \
        } \
    } while (0)

static inline long syscall1(long n, long a1) {
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall2(long n, long a1, long a2) {
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall3(long n, long a1, long a2, long a3) {
    long ret;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall4(long n, long a1, long a2, long a3, long a4) {
    long ret;
    register long r10 asm("r10") = a4;
    asm volatile("syscall" : "=a"(ret) : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10) : "rcx", "r11", "memory");
    return ret;
}

static inline long syscall6(long n, long a1, long a2, long a3, long a4, long a5, long a6) {
    long ret;
    register long r10 asm("r10") = a4;
    register long r8 asm("r8") = a5;
    register long r9 asm("r9") = a6;
    asm volatile("syscall"
                 : "=a"(ret)
                 : "a"(n), "D"(a1), "S"(a2), "d"(a3), "r"(r10), "r"(r8), "r"(r9)
                 : "rcx", "r11", "memory");
    return ret;
}

#define PAGE_SIZE 4096

/* ===== helpers ===== */

static volatile char *map_pages(size_t n)
{
    void *p = mmap(NULL, n * PAGE_SIZE, PROT_READ | PROT_WRITE,
                   MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    return p == MAP_FAILED ? NULL : p;
}

static void peek(volatile char *p)
{
    (void)*p;
}

static void poke(volatile char *p)
{
    *p = 1;
}

/* Whether a process gets SIGSEGV for it. */
static bool dies(void (*what)(volatile char *), void *addr)
{
    int status = 0;
    pid_t pid = fork();

    if (pid == 0) {
        signal(SIGSEGV, SIG_DFL);
        what(addr);
        _exit(0);
    }
    return pid > 0 && waitpid(pid, &status, 0) == pid && WIFSIGNALED(status) &&
           WTERMSIG(status) == SIGSEGV;
}

/* Run `body` in a child, and return what it returns. */
static int in_child(int (*body)(volatile char *), volatile char *p)
{
    int status = -1;
    pid_t pid = fork();

    if (pid == 0)
        _exit(body(p));
    if (pid < 0 || waitpid(pid, &status, 0) != pid || !WIFEXITED(status))
        return -1;
    return WEXITSTATUS(status);
}

/* ===== mmap / munmap ===== */

static int test_mmap_anonymous_basic(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap anonymous should succeed");
    TEST_ASSERT(((uintptr_t)addr % PAGE_SIZE) == 0, "mmap should return page-aligned address");
    CHECK_MMAP(addr, "mmap returned error, cannot dereference");

    /* Write to it */
    *(volatile char*)addr = 42;
    TEST_ASSERT_EQ(*(volatile char*)addr, 42, "should be able to write to mmap'd memory");

    long ret = syscall2(SYS_munmap, (long)addr, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

static int test_mmap_multiple_pages(void) {
    size_t size = 10 * PAGE_SIZE;
    void *addr = (void*)syscall6(SYS_mmap, 0, size, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap multiple pages should succeed");
    CHECK_MMAP(addr, "mmap returned error, cannot dereference");

    /* Write to first and last page */
    *(volatile char*)addr = 1;
    *(volatile char*)((char*)addr + size - 1) = 2;

    long ret = syscall2(SYS_munmap, (long)addr, size);
    TEST_ASSERT_EQ(ret, 0, "munmap multiple pages should succeed");
    return TEST_PASS;
}

static int test_mmap_prot_none(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_NONE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap PROT_NONE should succeed");

    TEST_ASSERT(dies(peek, addr), "a read should fault");
    long ret = syscall2(SYS_munmap, (long)addr, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

static int test_mmap_invalid_flags(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_READ,
                                 MAP_PRIVATE | MAP_SHARED, -1, 0);
    TEST_ASSERT_EQ((long)addr, -EINVAL, "mmap with both PRIVATE and SHARED should fail");
    return TEST_PASS;
}

static int test_mmap_zero_size(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, 0, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT_EQ((long)addr, -EINVAL, "mmap zero size should fail");
    return TEST_PASS;
}

static int test_munmap_invalid_address(void) {
    long ret = syscall2(SYS_munmap, 0x1000, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap where nothing is mapped");
    TEST_ASSERT_EQ(syscall2(SYS_munmap, 0x1001, PAGE_SIZE), -EINVAL, "inside of a page");
    return TEST_PASS;
}

static int test_munmap_partial(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, 4 * PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");
    CHECK_MMAP(addr, "mmap returned error, cannot dereference");

    long ret = syscall2(SYS_munmap, (long)addr, 2 * PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap partial should succeed");

    /* Remaining should still be accessible */
    *(volatile char*)((char*)addr + 3 * PAGE_SIZE) = 42;

    ret = syscall2(SYS_munmap, (long)((char*)addr + 2 * PAGE_SIZE), 2 * PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap remaining should succeed");
    return TEST_PASS;
}

static int test_munmap_remap_is_zeroed(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE,
                                 PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "initial mmap should succeed");
    *(volatile unsigned char*)addr = 0x5a;
    TEST_ASSERT_EQ(syscall2(SYS_munmap, (long)addr, PAGE_SIZE), 0,
                   "munmap should remove the mapping");
    void *again = (void*)syscall6(SYS_mmap, (long)addr, PAGE_SIZE,
                                  PROT_READ | PROT_WRITE,
                                  MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED,
                                  -1, 0);
    TEST_ASSERT_EQ((long)again, (long)addr, "MAP_FIXED should reuse the address");
    TEST_ASSERT_EQ(*(volatile unsigned char*)again, 0,
                   "fresh anonymous mapping must not expose old frame contents");
    TEST_ASSERT_EQ(syscall2(SYS_munmap, (long)again, PAGE_SIZE), 0,
                   "cleanup munmap should succeed");
    return TEST_PASS;
}

/* ===== mprotect ===== */

static int test_mprotect_readonly(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");
    CHECK_MMAP(addr, "mmap returned error, cannot dereference");

    long ret = syscall3(SYS_mprotect, (long)addr, PAGE_SIZE, PROT_READ);
    TEST_ASSERT_EQ(ret, 0, "mprotect to READ should succeed");

    TEST_ASSERT(dies(poke, addr), "a write should fault");
    TEST_ASSERT(!dies(peek, addr), "a read should not");

    ret = syscall2(SYS_munmap, (long)addr, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

static int test_mprotect_none_restores_contents(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE,
                                 PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");
    *(volatile unsigned char*)addr = 0x6b;
    TEST_ASSERT_EQ(syscall3(SYS_mprotect, (long)addr, PAGE_SIZE, PROT_NONE), 0,
                   "PROT_NONE should succeed");
    TEST_ASSERT_EQ(syscall3(SYS_mprotect, (long)addr, PAGE_SIZE,
                            PROT_READ | PROT_WRITE), 0,
                   "restoring read/write should succeed");
    TEST_ASSERT_EQ(*(volatile unsigned char*)addr, 0x6b,
                   "mprotect should retain the page's contents");
    TEST_ASSERT_EQ(syscall2(SYS_munmap, (long)addr, PAGE_SIZE), 0,
                   "cleanup munmap should succeed");
    return TEST_PASS;
}

static int test_mprotect_noaccess(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");
    CHECK_MMAP(addr, "mmap returned error, cannot dereference");

    long ret = syscall3(SYS_mprotect, (long)addr, PAGE_SIZE, PROT_NONE);
    TEST_ASSERT_EQ(ret, 0, "mprotect to NONE should succeed");

    TEST_ASSERT(dies(peek, addr), "a read should fault");

    ret = syscall2(SYS_munmap, (long)addr, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

static int test_mprotect_invalid_addr(void) {
    long ret = syscall3(SYS_mprotect, 0x1000, PAGE_SIZE, PROT_READ);
    TEST_ASSERT_EQ(ret, -ENOMEM, "mprotect where nothing is mapped");
    return TEST_PASS;
}

/* ===== mremap ===== */

static int test_mremap_expand(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");
    CHECK_MMAP(addr, "mmap returned error, cannot dereference");

    *(volatile char*)addr = 42;

    void *new_addr = (void*)syscall4(SYS_mremap, (long)addr, PAGE_SIZE, 2 * PAGE_SIZE, 0);
    TEST_ASSERT(new_addr != MAP_FAILED, "mremap expand should succeed");
    CHECK_MMAP(new_addr, "mremap returned error, cannot dereference");

    TEST_ASSERT_EQ(*(volatile char*)new_addr, 42, "data should be preserved after mremap");

    long ret = syscall2(SYS_munmap, (long)new_addr, 2 * PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

static int test_mremap_shrink(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, 4 * PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");

    *(volatile char*)addr = 1;
    *(volatile char*)((char*)addr + 3 * PAGE_SIZE) = 2;

    void *new_addr = (void*)syscall4(SYS_mremap, (long)addr, 4 * PAGE_SIZE, 2 * PAGE_SIZE, 0);
    TEST_ASSERT(new_addr != MAP_FAILED, "mremap shrink should succeed");

    TEST_ASSERT_EQ(*(volatile char*)new_addr, 1, "first byte preserved");

    long ret = syscall2(SYS_munmap, (long)new_addr, 2 * PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

static int test_mremap_invalid(void) {
    long ret = (long)syscall4(SYS_mremap, 0x1000, PAGE_SIZE, 2 * PAGE_SIZE, 0);
    TEST_ASSERT_EQ(ret, -EFAULT, "mremap where nothing is mapped");
    return TEST_PASS;
}

/* ===== madvise ===== */

static int test_madvise_normal(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");

    long ret = syscall3(SYS_madvise, (long)addr, PAGE_SIZE, MADV_NORMAL);
    TEST_ASSERT_EQ(ret, 0, "madvise NORMAL should succeed");
    TEST_ASSERT(madvise(addr, PAGE_SIZE, MADV_RANDOM) == 0 &&
                madvise(addr, PAGE_SIZE, MADV_SEQUENTIAL) == 0 &&
                madvise(addr, PAGE_SIZE, MADV_WILLNEED) == 0, "and the other hints");

    ret = syscall2(SYS_munmap, (long)addr, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

static int test_madvise_dontneed(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");

    *(volatile char*)addr = 42;

    long ret = syscall3(SYS_madvise, (long)addr, PAGE_SIZE, MADV_DONTNEED);
    TEST_ASSERT_EQ(ret, 0, "madvise DONTNEED should succeed");

    /* The mapping remains, but its old contents must not survive. */
    TEST_ASSERT_EQ(*(volatile char*)addr, 0,
                   "MADV_DONTNEED should discard the page and zero it on refault");

    ret = syscall2(SYS_munmap, (long)addr, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

static int test_madvise_invalid(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");

    long ret = syscall3(SYS_madvise, (long)addr, PAGE_SIZE, 999);
    TEST_ASSERT_EQ(ret, -EINVAL, "madvise invalid advice should fail");

    ret = syscall2(SYS_munmap, (long)addr, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

/* ===== brk ===== */

static int test_brk_get_current(void) {
    void *cur = (void*)syscall1(SYS_brk, 0);
    TEST_ASSERT(cur != NULL, "brk(0) should return current brk");
    TEST_ASSERT(((uintptr_t)cur % PAGE_SIZE) == 0, "brk should be page-aligned");
    return TEST_PASS;
}

static int test_brk_expand(void) {
    void *cur = (void*)syscall1(SYS_brk, 0);
    void *new_brk = (void*)syscall1(SYS_brk, (long)cur + PAGE_SIZE);
    TEST_ASSERT(new_brk == cur + PAGE_SIZE, "brk expand should return new brk");

    /* Write to new memory */
    *(volatile char*)cur = 42;
    TEST_ASSERT_EQ(*(volatile char*)cur, 42, "should be able to write to expanded heap");

    /* Shrink back */
    void *shrunk = (void*)syscall1(SYS_brk, (long)cur);
    TEST_ASSERT(shrunk == cur, "brk shrink should return old brk");
    return TEST_PASS;
}

static int test_brk_shrink_below_start(void) {
    void *cur = (void*)syscall1(SYS_brk, 0);
    void *new_brk = (void*)syscall1(SYS_brk, (long)cur - PAGE_SIZE);
    /* Should return current brk (can't shrink below start) */
    TEST_ASSERT(new_brk == cur, "brk shrink below start should not change brk");
    return TEST_PASS;
}

/* ===== mlock ===== */

static int test_mlock_basic(void) {
    void *addr = (void*)syscall6(SYS_mmap, 0, PAGE_SIZE, PROT_READ | PROT_WRITE,
                                 MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    TEST_ASSERT(addr != MAP_FAILED, "mmap should succeed");

    long ret = syscall2(SYS_mlock, (long)addr, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "mlock should succeed");
    TEST_ASSERT_EQ(munlock(addr, PAGE_SIZE), 0, "munlock should succeed");

    ret = syscall2(SYS_munmap, (long)addr, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, 0, "munmap should succeed");
    return TEST_PASS;
}

static int test_mlock_invalid_addr(void) {
    long ret = syscall2(SYS_mlock, 0x1000, PAGE_SIZE);
    TEST_ASSERT_EQ(ret, -ENOMEM, "mlock where nothing is mapped");
    return TEST_PASS;
}

/* ===== areas ===== */

static int test_areas_split_and_join(void)
{
    volatile char *p = map_pages(6);

    TEST_ASSERT(p != NULL, "mmap");
    for (int i = 0; i < 6; i++)
        p[i * PAGE_SIZE] = (char)(i + 1);
    TEST_ASSERT_EQ(mprotect((void *)(p + PAGE_SIZE), PAGE_SIZE, PROT_READ), 0, "one page");
    TEST_ASSERT_EQ(mprotect((void *)(p + 3 * PAGE_SIZE), PAGE_SIZE, PROT_NONE), 0, "another");
    TEST_ASSERT(!dies(poke, (void *)p) && dies(poke, (void *)(p + PAGE_SIZE)) &&
                !dies(poke, (void *)(p + 2 * PAGE_SIZE)) &&
                dies(peek, (void *)(p + 3 * PAGE_SIZE)), "each has its own protection");
    TEST_ASSERT_EQ(mprotect((void *)p, 6 * PAGE_SIZE, PROT_READ | PROT_WRITE), 0,
                   "a range with several areas");
    for (int i = 0; i < 6; i++) {
        TEST_ASSERT_EQ(p[i * PAGE_SIZE], i + 1, "the contents are still there");
        p[i * PAGE_SIZE] = 0;
    }
    /* This needs one area, so it says whether they were joined. */
    TEST_ASSERT(mremap((void *)p, 6 * PAGE_SIZE, 5 * PAGE_SIZE, 0) == (void *)p, "mremap");

    TEST_ASSERT_EQ(munmap((void *)(p + 2 * PAGE_SIZE), PAGE_SIZE), 0, "a hole");
    TEST_ASSERT(dies(peek, (void *)(p + 2 * PAGE_SIZE)), "nothing is there");
    TEST_ASSERT(mprotect((void *)p, 5 * PAGE_SIZE, PROT_READ) < 0 && errno == ENOMEM,
                "mprotect with a hole");
    TEST_ASSERT(!dies(poke, (void *)p), "which changed nothing");
    TEST_ASSERT_EQ(munmap((void *)p, 5 * PAGE_SIZE), 0, "munmap with a hole");
    TEST_ASSERT(dies(peek, (void *)p) && dies(peek, (void *)(p + 4 * PAGE_SIZE)), "all gone");
    return TEST_PASS;
}

static int test_mmap_address(void)
{
    const int flags = MAP_PRIVATE | MAP_ANONYMOUS;
    char *p = (char *)map_pages(3), *q;

    TEST_ASSERT(p != NULL, "mmap");
    memset(p, 'x', 3 * PAGE_SIZE);
    TEST_ASSERT(mmap(p + PAGE_SIZE, PAGE_SIZE, PROT_READ, flags | MAP_FIXED_NOREPLACE, -1,
                     0) == MAP_FAILED && errno == EEXIST, "NOREPLACE where something is");
    q = mmap(p + PAGE_SIZE, PAGE_SIZE, PROT_READ, flags, -1, 0);
    TEST_ASSERT(q != MAP_FAILED && (q < p || q >= p + 3 * PAGE_SIZE),
                "without FIXED it is a hint");
    TEST_ASSERT_EQ(munmap(q, PAGE_SIZE), 0, "munmap");
    TEST_ASSERT(mmap(p + PAGE_SIZE, PAGE_SIZE, PROT_READ, flags | MAP_FIXED, -1, 0) ==
                p + PAGE_SIZE, "FIXED replaces");
    TEST_ASSERT(p[0] == 'x' && p[PAGE_SIZE] == 0 && p[2 * PAGE_SIZE] == 'x', "only that page");
    TEST_ASSERT_EQ(munmap(p, 3 * PAGE_SIZE), 0, "munmap");
    TEST_ASSERT(mmap(p, PAGE_SIZE, PROT_READ, flags | MAP_FIXED_NOREPLACE, -1, 0) == p,
                "NOREPLACE where nothing is");
    TEST_ASSERT_EQ(munmap(p, PAGE_SIZE), 0, "munmap");
    TEST_ASSERT(mmap(p, PAGE_SIZE, PROT_READ, flags, -1, 0) == p, "a hint that is free");
    TEST_ASSERT_EQ(munmap(p, PAGE_SIZE), 0, "munmap");
    TEST_ASSERT(mmap(p + 1, PAGE_SIZE, PROT_READ, flags | MAP_FIXED, -1, 0) == MAP_FAILED &&
                errno == EINVAL, "FIXED inside of a page");
    return TEST_PASS;
}

static int test_mremap_move(void)
{
    char *p = (char *)map_pages(4), *q, *to;

    TEST_ASSERT(p != NULL, "mmap");
    memset(p, 'a', PAGE_SIZE);
    memset(p + PAGE_SIZE, 'b', PAGE_SIZE);
    /* The third page is in the way. */
    TEST_ASSERT(mprotect(p + 2 * PAGE_SIZE, PAGE_SIZE, PROT_READ) == 0, "mprotect");
    TEST_ASSERT(mremap(p, 2 * PAGE_SIZE, 8 * PAGE_SIZE, 0) == MAP_FAILED && errno == ENOMEM,
                "no room, and not allowed to move");
    q = mremap(p, 2 * PAGE_SIZE, 8 * PAGE_SIZE, MREMAP_MAYMOVE);
    TEST_ASSERT(q != MAP_FAILED && q != p, "it moves");
    TEST_ASSERT(q[0] == 'a' && q[2 * PAGE_SIZE - 1] == 'b' && q[2 * PAGE_SIZE] == 0,
                "with the contents, and zeroes after them");
    q[8 * PAGE_SIZE - 1] = 1;
    TEST_ASSERT(dies(peek, p) && !dies(peek, p + 2 * PAGE_SIZE), "the old place is free");

    to = (char *)map_pages(2);
    TEST_ASSERT(to != NULL, "mmap");
    to[0] = 'z';
    TEST_ASSERT(mremap(q, PAGE_SIZE, 2 * PAGE_SIZE, MREMAP_MAYMOVE | MREMAP_FIXED, to) == to,
                "to an address");
    TEST_ASSERT(to[0] == 'a' && to[PAGE_SIZE] == 0 && q[PAGE_SIZE] == 'b', "one page of it");
    TEST_ASSERT(mremap(to, 2 * PAGE_SIZE, 2 * PAGE_SIZE, MREMAP_MAYMOVE | MREMAP_FIXED,
                       to + PAGE_SIZE) == MAP_FAILED && errno == EINVAL, "onto itself");
    TEST_ASSERT(mremap(to, PAGE_SIZE, PAGE_SIZE, MREMAP_FIXED, q) == MAP_FAILED &&
                errno == EINVAL, "FIXED without MAYMOVE");
    TEST_ASSERT(munmap(to, 2 * PAGE_SIZE) == 0 && munmap(q, 8 * PAGE_SIZE) == 0 &&
                munmap(p, 4 * PAGE_SIZE) == 0, "munmap");
    return TEST_PASS;
}

static int test_brk_refused(void)
{
    char *now = (char *)syscall1(SYS_brk, 0);
    char *wall = mmap(now + PAGE_SIZE, PAGE_SIZE, PROT_READ,
                      MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);

    TEST_ASSERT(wall == now + PAGE_SIZE, "mmap behind the heap");
    TEST_ASSERT(syscall1(SYS_brk, (long)(now + 3 * PAGE_SIZE)) == (long)now,
                "the heap does not grow over it");
    TEST_ASSERT(!dies(peek, wall), "which is still there");
    TEST_ASSERT_EQ(munmap(wall, PAGE_SIZE), 0, "munmap");
    return TEST_PASS;
}

/* ===== fork ===== */

static int child_writes(volatile char *p)
{
    if (p[0] != 'p' || p[PAGE_SIZE] != 'q')
        return 1;
    p[0] = 'c';
    return p[0] == 'c' && p[PAGE_SIZE] == 'q' ? 0 : 2;
}

static int test_fork_memory_is_private(void)
{
    volatile char *p = map_pages(3);
    int go[2], status;
    char byte = 0;
    pid_t pid;

    TEST_ASSERT(p != NULL && pipe(go) == 0, "setup");
    p[0] = 'p';
    p[PAGE_SIZE] = 'q';
    TEST_ASSERT_EQ(in_child(child_writes, p), 0, "the child has a copy");
    TEST_ASSERT_EQ(p[0], 'p', "its write is not seen here");

    pid = fork();
    if (pid == 0) {
        /* The parent has written by then. */
        bool ok = read(go[0], &byte, 1) == 1 && p[0] == 'p' && p[2 * PAGE_SIZE] == 0;

        _exit(ok ? 0 : 1);
    }
    p[0] = 'P';
    p[2 * PAGE_SIZE] = 'n';
    TEST_ASSERT_EQ(write(go[1], "x", 1), 1, "write");
    TEST_ASSERT(waitpid(pid, &status, 0) == pid && status == 0,
                "and the child does not see what is written here");
    close(go[0]);
    close(go[1]);
    TEST_ASSERT_EQ(munmap((void *)p, 3 * PAGE_SIZE), 0, "munmap");
    return TEST_PASS;
}

/* The kernel writes to the page here, and has to make the copy itself. */
static int child_reads_into(volatile char *p)
{
    int fds[2];

    if (pipe(fds) < 0 || write(fds[1], "kernel", 6) != 6)
        return 1;
    return read(fds[0], (char *)p, 6) == 6 && !memcmp((char *)p, "kernel", 6) ? 0 : 2;
}

static int test_fork_kernel_writes(void)
{
    volatile char *p = map_pages(1);

    TEST_ASSERT(p != NULL, "mmap");
    strcpy((char *)p, "before");
    TEST_ASSERT_EQ(in_child(child_reads_into, p), 0, "read() in the child");
    TEST_ASSERT_STR_EQ((char *)p, "before", "the page of the parent is as it was");
    TEST_ASSERT_EQ(munmap((void *)p, PAGE_SIZE), 0, "munmap");
    return TEST_PASS;
}

/* A page that becomes writable again is still shared. */
static int child_reprotects(volatile char *p)
{
    if (mprotect((void *)p, PAGE_SIZE, PROT_READ | PROT_WRITE) < 0)
        return 1;
    p[0] = 'c';
    return 0;
}

static int child_moves(volatile char *p)
{
    char *q = mremap((void *)p, PAGE_SIZE, PAGE_SIZE, MREMAP_MAYMOVE | MREMAP_FIXED,
                     (void *)(p + PAGE_SIZE));

    if (q != p + PAGE_SIZE || q[0] != 'p')
        return 1;
    q[0] = 'c';
    return 0;
}

static int test_fork_then_change(void)
{
    volatile char *p = map_pages(2);

    TEST_ASSERT(p != NULL, "mmap");
    p[0] = 'p';
    TEST_ASSERT_EQ(mprotect((void *)p, PAGE_SIZE, PROT_READ), 0, "mprotect");
    TEST_ASSERT_EQ(in_child(child_reprotects, p), 0, "mprotect in the child");
    TEST_ASSERT_EQ(p[0], 'p', "the page here is as it was");
    TEST_ASSERT_EQ(mprotect((void *)p, PAGE_SIZE, PROT_READ | PROT_WRITE), 0, "mprotect");
    TEST_ASSERT_EQ(in_child(child_moves, p), 0, "mremap in the child");
    TEST_ASSERT_EQ(p[0], 'p', "the page here is as it was");
    TEST_ASSERT_EQ(munmap((void *)p, 2 * PAGE_SIZE), 0, "munmap");
    return TEST_PASS;
}

static int child_forks(volatile char *p)
{
    p[0]++;
    if (p[0] < 5 && in_child(child_forks, p) != 0)
        return 1;
    /* Each has its own number, whatever the ones below did. */
    return p[1] == 'x' ? 0 : 2;
}

static int test_fork_nested(void)
{
    volatile char *p = map_pages(1);

    TEST_ASSERT(p != NULL, "mmap");
    p[1] = 'x';
    TEST_ASSERT_EQ(in_child(child_forks, p), 0, "children of children");
    TEST_ASSERT_EQ(p[0], 0, "nothing of it is seen here");
    TEST_ASSERT_EQ(munmap((void *)p, PAGE_SIZE), 0, "munmap");
    return TEST_PASS;
}

/* ===== Test Suite Registration ===== */

struct test_suite test_memory_syscalls = {
    .name = "Memory Syscalls",
    .cases = (struct test_case[]) {
        { "mmap_anonymous_basic", test_mmap_anonymous_basic, false },
        { "mmap_multiple_pages", test_mmap_multiple_pages, false },
        { "mmap_prot_none", test_mmap_prot_none, false },
        { "mmap_invalid_flags", test_mmap_invalid_flags, false },
        { "mmap_zero_size", test_mmap_zero_size, false },
        { "munmap_invalid_address", test_munmap_invalid_address, false },
        { "munmap_partial", test_munmap_partial, false },
        { "munmap_remap_is_zeroed", test_munmap_remap_is_zeroed, false },
        { "mprotect_readonly", test_mprotect_readonly, false },
        { "mprotect_noaccess", test_mprotect_noaccess, false },
        { "mprotect_none_restores_contents", test_mprotect_none_restores_contents, false },
        { "mprotect_invalid_addr", test_mprotect_invalid_addr, false },
        { "mremap_expand", test_mremap_expand, false },
        { "mremap_shrink", test_mremap_shrink, false },
        { "mremap_invalid", test_mremap_invalid, false },
        { "madvise_normal", test_madvise_normal, false },
        { "madvise_dontneed", test_madvise_dontneed, false },
        { "madvise_invalid", test_madvise_invalid, false },
        { "brk_get_current", test_brk_get_current, false },
        { "brk_expand", test_brk_expand, false },
        { "brk_shrink_below_start", test_brk_shrink_below_start, false },
        { "mlock_basic", test_mlock_basic, false },
        { "mlock_invalid_addr", test_mlock_invalid_addr, false },
        { "areas_split_and_join", test_areas_split_and_join, false },
        { "mmap_address", test_mmap_address, false },
        { "mremap_move", test_mremap_move, false },
        { "brk_refused", test_brk_refused, false },
        { "fork_memory_is_private", test_fork_memory_is_private, false },
        { "fork_kernel_writes", test_fork_kernel_writes, false },
        { "fork_then_change", test_fork_then_change, false },
        { "fork_nested", test_fork_nested, false },
    },
    .num_cases = 31,
};
