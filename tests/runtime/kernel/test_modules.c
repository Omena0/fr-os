/*
 * test_modules.c - loading modules and removing them.
 */
#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/module.h>
#include <unistd.h>

/* The files, from tests/runtime/modules/. */
#define EMBED(name) \
    asm(".section .rodata\n" #name "_start: .incbin \"build/test-modules/" #name ".ko\"\n" \
        #name "_end:\n.previous"); \
    extern const char name##_start[], name##_end[]
#define LOAD(name, params) init_module(name##_start, (size_t)(name##_end - name##_start), params)

EMBED(test_alpha);
EMBED(test_loop);
EMBED(test_stuck);
EMBED(test_beta);

static char text[4096];

static int read_text(const char *path)
{
    int fd = open(path, O_RDONLY);
    ssize_t n;

    if (fd < 0)
        return -1;
    n = read(fd, text, sizeof(text) - 1);
    close(fd);
    text[n > 0 ? n : 0] = '\0';
    return n < 0 ? -1 : 0;
}

static int test_module_load(void)
{
    int fd;

    TEST_ASSERT(LOAD(test_alpha, "") == 0, "load");
    TEST_ASSERT(read_text("/proc/test_alpha") == 0 && !strcmp(text, "0 -1 7 none\n"),
                "it runs, with data and constants");
    TEST_ASSERT(read_text("/proc/modules") == 0 && strstr(text, "test_alpha ") &&
                strstr(text, " 0 - Live 0xffffffffc"), "it is listed");
    TEST_ASSERT(LOAD(test_alpha, "") < 0 && errno == EEXIST, "only once");
    fd = open("/proc/test_alpha", O_RDONLY);
    TEST_ASSERT(delete_module("test_alpha", 0) == 0, "remove");
    TEST_ASSERT(read(fd, text, 1) < 0 && errno == ENXIO, "a file that is open has ended");
    close(fd);
    TEST_ASSERT(access("/proc/test_alpha", F_OK) < 0 && errno == ENOENT, "nothing is left");
    TEST_ASSERT(read_text("/proc/modules") == 0 && !strstr(text, "test_alpha"), "at all");
    TEST_ASSERT(delete_module("test_alpha", 0) < 0 && errno == ENOENT, "it is gone");
    return TEST_PASS;
}

static int alpha_with(const char *params, const char *want)
{
    int ok = LOAD(test_alpha, params) == 0 && read_text("/proc/test_alpha") == 0 &&
             !strcmp(text, want);

    return delete_module("test_alpha", 0) == 0 && ok;
}

static int test_module_params(void)
{
    static const char *const bad[] = {
        "flag=maybe", "number=", "number=12x", "number=2147483648", "size=-1",
        "size=4294967296", "text=eightlet", "text",
    };

    TEST_ASSERT(alpha_with("flag number=-2147483648 size=0xff text=\"a b\"",
                           "1 -2147483648 255 a b\n"), "every type");
    TEST_ASSERT(alpha_with("flag=yes flag=off size=4294967295 number=2147483647 text=sevenle",
                           "0 2147483647 4294967295 sevenle\n"), "the limits, and the last one");
    for (size_t i = 0; i < sizeof(bad) / sizeof(*bad); i++)
        TEST_ASSERT(LOAD(test_alpha, bad[i]) < 0 && errno == EINVAL, bad[i]);
    TEST_ASSERT(LOAD(test_alpha, "other=1") < 0 && errno == ENOENT, "there is no such one");
    TEST_ASSERT(LOAD(test_alpha, "fail=1") < 0 && errno == ENODEV, "it does not want to");
    TEST_ASSERT(alpha_with("", "0 -1 7 none\n"), "nothing is left from before");
    return TEST_PASS;
}

static int test_module_needs(void)
{
    char c = 0;
    int fd;

    TEST_ASSERT(LOAD(test_beta, "") == 0, "load, with what it needs");
    TEST_ASSERT(read_text("/proc/modules") == 0 && strstr(text, "test_beta,"), "both are there");
    TEST_ASSERT(delete_module("test_alpha", 0) < 0 && errno == EBUSY, "it is needed");
    fd = open("/dev/test_beta", O_RDONLY);
    TEST_ASSERT(fd >= 0 && read(fd, &c, 1) == 1 && c == '1' && read(fd, &c, 1) == 1 &&
                c == '2', "one calls the other");
    TEST_ASSERT(delete_module("test_beta", 0) < 0 && errno == EBUSY, "a file is open");
    close(fd);
    TEST_ASSERT(delete_module("test_beta", 0) == 0, "now it is not");
    TEST_ASSERT(open("/dev/test_beta", O_RDONLY) < 0 && errno == ENOENT, "no device");
    TEST_ASSERT(delete_module("test_alpha", 0) == 0, "and the other one");
    TEST_ASSERT(LOAD(test_loop, "") < 0 && errno == ELOOP, "one that needs itself");
    TEST_ASSERT(LOAD(test_stuck, "") < 0 && errno == ENOENT, "a symbol that is not exported");
    return TEST_PASS;
}

/* Whatever is in the file, the kernel has to survive it. */
static int test_module_bad_files(void)
{
    size_t size = (size_t)(test_alpha_end - test_alpha_start), at;
    char *copy = malloc(size), *abi;
    unsigned long table;
    unsigned short count;

    TEST_ASSERT(copy != NULL, "memory");
    TEST_ASSERT(init_module(test_alpha_start, 0, "") < 0 && errno == ENOEXEC, "nothing");
    TEST_ASSERT(init_module((void *)16, 4096, "") < 0 && errno == EFAULT, "no memory there");
    TEST_ASSERT(LOAD(test_alpha, (char *)16) < 0 && errno == EFAULT, "no parameters there");
    for (at = 1; at < size; at += size / 50)
        TEST_ASSERT(init_module(test_alpha_start, at, "") < 0, "only a part");
    memcpy(copy, test_alpha_start, size);
    abi = NULL;
    for (at = 0; at + 4 < size && !abi; at++)
        if (!memcmp(copy + at, "abi=", 4))
            abi = copy + at + 4;
    TEST_ASSERT(abi != NULL, "it says which kernel it is for");
    *abi = *abi == '0' ? '1' : '0';
    TEST_ASSERT(init_module(copy, size, "") < 0 && errno == ENOEXEC, "another kernel");

    /* Something impossible in each field of each section, other than the type and the
     * flags. The module would not start anyway. */
    memcpy(&table, copy + 40, sizeof(table));
    memcpy(&count, copy + 60, sizeof(count));
    for (at = 0; at < count * 64u; at += 4)
        for (size_t width = 4; width <= 8; width += 4) {
            if (at % 64 >= 4 && at % 64 < 16)
                continue;
            if (at % 64 == 0 && width == 8)
                continue;
            memcpy(copy, test_alpha_start, size);
            memset(copy + table + at, 0xFF, width <= size - table - at ? width : 4);
            TEST_ASSERT(init_module(copy, size, "fail=1") < 0, "a bad section");
        }
    free(copy);
    return TEST_PASS;
}

static int test_module_files(void)
{
    int fd = open("/tmp/alpha.ko", O_CREAT | O_RDWR | O_TRUNC, 0644);
    size_t size = (size_t)(test_alpha_end - test_alpha_start);

    TEST_ASSERT(fd >= 0 && write(fd, test_alpha_start, size) == (ssize_t)size, "a file");
    TEST_ASSERT(finit_module(fd, "number=3", 1) < 0 && errno == EINVAL, "no flags");
    TEST_ASSERT(finit_module(fd, "number=3", 0) == 0, "load it");
    TEST_ASSERT(read_text("/proc/test_alpha") == 0 && !strcmp(text, "0 3 7 none\n"), "it runs");
    TEST_ASSERT(delete_module("test_alpha", O_NONBLOCK) == 0, "remove");
    close(fd);
    fd = open("/dev/null", O_RDONLY);
    TEST_ASSERT(finit_module(fd, "", 0) < 0 && errno == ENOEXEC, "a device");
    close(fd);
    TEST_ASSERT(finit_module(fd, "", 0) < 0 && errno == EBADF, "no file");
    unlink("/tmp/alpha.ko");
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "module_load", test_module_load, false },
    { "module_params", test_module_params, false },
    { "module_needs", test_module_needs, false },
    { "module_bad_files", test_module_bad_files, false },
    { "module_files", test_module_files, false },
};

struct test_suite test_modules = {
    .name = "Kernel Modules",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
