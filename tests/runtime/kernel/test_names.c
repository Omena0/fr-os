/*
 * test_names.c - what the cache of names must not get wrong: a name that did not exist
 * and does now, one that is gone, and directories that move or are removed.
 */
#include "test_framework.h"
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/statfs.h>
#include <unistd.h>

/* A disk and a filesystem in memory. */
static const char *const roots[] = { "/names", "/tmp/names" };
#define ROOTS 2

static int absent(const char *path)
{
    struct stat st;

    return lstat(path, &st) < 0 && errno == ENOENT;
}

static int present(const char *path)
{
    struct stat st;

    return lstat(path, &st) == 0;
}

static int touch(const char *path)
{
    int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);

    return fd < 0 ? -1 : close(fd);
}

static long free_inodes(void)
{
    struct statfs st;

    sync();
    return statfs("/", &st) < 0 ? -1 : (long)st.f_ffree;
}

/* Every way to make a name, after it was looked up in vain. */
static int test_names_appear(void)
{
    for (int i = 0; i < ROOTS; i++) {
        TEST_ASSERT_EQ(mkdir(roots[i], 0755), 0, "a directory");
        TEST_ASSERT_EQ(chdir(roots[i]), 0, "go there");
        for (int k = 0; k < 2; k++) {
            TEST_ASSERT(absent("file") && absent("dir") && absent("symlink") &&
                        absent("link") && absent("moved"), "nothing is there yet");
            TEST_ASSERT(absent("file/below"), "nor below it");
            TEST_ASSERT(touch("file") == 0 && present("file"), "created");
            TEST_ASSERT(mkdir("dir", 0755) == 0 && present("dir"), "a directory");
            TEST_ASSERT(absent("dir/file"), "an empty one");
            TEST_ASSERT(symlink("file", "symlink") == 0 && present("symlink"), "a symlink");
            TEST_ASSERT(link("file", "link") == 0 && present("link"), "a link");
            TEST_ASSERT(rename("link", "moved") == 0 && present("moved"), "renamed");
            TEST_ASSERT(absent("link"), "the old name is gone");
            TEST_ASSERT(rename("moved", "dir/file") == 0 && present("dir/file"),
                        "moved to another directory");
            TEST_ASSERT(unlink("dir/file") == 0 && absent("dir/file"), "deleted");
            TEST_ASSERT(rmdir("dir") == 0 && unlink("symlink") == 0 && unlink("file") == 0,
                        "delete the others");
        }
        TEST_ASSERT_EQ(chdir("/"), 0, "go back");
        TEST_ASSERT(rmdir(roots[i]) == 0 && absent(roots[i]), "delete it");
    }
    return TEST_PASS;
}

/* A directory takes its names along, and a new one with the old name has none of them. */
static int test_names_move(void)
{
    for (int i = 0; i < ROOTS; i++) {
        TEST_ASSERT_EQ(mkdir(roots[i], 0755), 0, "a directory");
        TEST_ASSERT_EQ(chdir(roots[i]), 0, "go there");
        TEST_ASSERT(mkdir("a", 0755) == 0 && mkdir("a/b", 0755) == 0 &&
                    touch("a/b/file") == 0, "something in it");
        TEST_ASSERT(absent("a/b/none") && absent("c/b/file"), "what is not there");
        TEST_ASSERT_EQ(rename("a", "c"), 0, "rename it");
        TEST_ASSERT(present("c/b/file") && absent("a/b/file") && absent("a"), "it moved");
        TEST_ASSERT(absent("c/b/none") && touch("c/b/none") == 0 && present("c/b/none"),
                    "a name that did not exist can be made after the move");
        TEST_ASSERT(mkdir("a", 0755) == 0 && absent("a/b"), "the new one is empty");
        TEST_ASSERT(absent("a/other"), "look for something in it");
        TEST_ASSERT_EQ(rename("c", "a"), 0, "replace the empty one");
        TEST_ASSERT(present("a/b/file") && present("a/b/none") && absent("c"), "replaced");
        TEST_ASSERT(absent("a/other") && touch("a/other") == 0 && present("a/other"),
                    "and it takes new names");
        TEST_ASSERT(unlink("a/other") == 0 && unlink("a/b/file") == 0 &&
                    unlink("a/b/none") == 0 && rmdir("a/b") == 0 && rmdir("a") == 0,
                    "delete all");
        TEST_ASSERT(chdir("/") == 0 && rmdir(roots[i]) == 0, "the directory too");
    }
    return TEST_PASS;
}

/* The storage of what was removed is free when the last user is gone, and not when the
 * cache gets around to it. */
static int test_names_release(void)
{
    long before = free_inodes();
    int fd;

    TEST_ASSERT(before >= 0, "statfs");
    if (!before)
        return TEST_SKIP;       /* a directory of the host: it does not say */
    TEST_ASSERT(mkdir("/names", 0755) == 0 && absent("/names/none"), "look in a directory");
    TEST_ASSERT_EQ(rmdir("/names"), 0, "remove it");
    TEST_ASSERT_EQ(free_inodes(), before, "its inode is free");

    TEST_ASSERT(mkdir("/names", 0755) == 0 && chdir("/names") == 0, "work in one");
    TEST_ASSERT(absent("none"), "look for something");
    TEST_ASSERT_EQ(rmdir("/names"), 0, "remove it while it is in use");
    TEST_ASSERT(absent("none") && absent("other"), "nothing is in it");
    TEST_ASSERT(touch("other") < 0 && errno == ENOENT, "and nothing can be added");
    TEST_ASSERT_EQ(free_inodes(), before - 1, "it is still there");
    TEST_ASSERT_EQ(chdir("/"), 0, "leave");
    TEST_ASSERT_EQ(free_inodes(), before, "and now it is free");

    fd = open("/names", O_CREAT | O_EXCL | O_RDWR, 0644);
    TEST_ASSERT(fd >= 0 && link("/names", "/names2") == 0, "a file with two names");
    TEST_ASSERT(unlink("/names") == 0 && unlink("/names2") == 0, "remove both");
    TEST_ASSERT_EQ(free_inodes(), before - 1, "it is open");
    close(fd);
    TEST_ASSERT_EQ(free_inodes(), before, "and now it is not");
    return TEST_PASS;
}

/* More names than one list would be good for. FrFS has 1024 inodes in all. */
static int test_names_many(void)
{
    enum { COUNT = 600 };
    char name[32];

    for (int i = 0; i < ROOTS; i++) {
        TEST_ASSERT(mkdir(roots[i], 0755) == 0 && chdir(roots[i]) == 0, "a directory");
        for (int k = 0; k < COUNT; k++) {
            snprintf(name, sizeof(name), "number_%d", k);
            TEST_ASSERT(absent(name) && touch(name) == 0, name);
        }
        for (int k = 0; k < COUNT; k++) {
            snprintf(name, sizeof(name), "number_%d", k);
            TEST_ASSERT(present(name), name);
            TEST_ASSERT(unlink(name) == 0 && absent(name), name);
        }
        TEST_ASSERT(chdir("/") == 0 && rmdir(roots[i]) == 0, "it is empty");
    }
    return TEST_PASS;
}

static struct test_case cases[] = {
    { "names_appear", test_names_appear, false },
    { "names_move", test_names_move, false },
    { "names_release", test_names_release, false },
    { "names_many", test_names_many, false },
};

struct test_suite test_names = {
    .name = "Names",
    .cases = cases,
    .num_cases = sizeof(cases) / sizeof(cases[0]),
};
