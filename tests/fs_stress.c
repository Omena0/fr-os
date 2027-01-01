/*
 * fs_stress.c - random filesystem operations, compared with a model in memory.
 *
 * Runs in the guest, started by tests/fs_stress.py:
 *
 *   fs-stress run SEED OPERATIONS    do them in /stress, check, turn off
 *   fs-stress crash SEED             do them until the machine is killed
 *   fs-stress check SEED OPERATIONS  check what an earlier `run` left
 *   fs-stress idle                   check what has to be true after a crash, turn off
 *   fs-stress share SEED OPERATIONS  like `run`, in a directory of the host
 *
 * The operations only depend on SEED, so `check` does them on the model alone.
 */
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#include <uapi/syscall.h>

#define ROOT      "/stress"
#define DIRS      12
#define FILES     90
#define SIZE_MAX_ (300 * 1024)
#define CROWD     2500          /* files in one directory, for its hash tree */

enum kind { NOTHING, FILE_, SHORT_LINK, LONG_LINK };

struct entry {
    enum kind kind;
    int dir;
    int name;                   /* changes with a rename */
    size_t size;
    unsigned char *data;
};

static struct entry files[FILES];
static bool dirs[DIRS];
static bool crowd[CROWD];
static bool real;               /* false = only the model */
static bool shared;             /* a server cannot do all that a disk can */
static uint64_t state;
static int next_name;
static int operation;
static unsigned char buf[SIZE_MAX_];

static uint32_t rnd(uint32_t below)
{
    state ^= state << 13;
    state ^= state >> 7;
    state ^= state << 17;
    return (uint32_t)((state >> 16) % below);
}

static void turn_off(void)
{
    register long a asm("rax") = SYS_shutdown;
    register long d asm("rdi") = 0;

    asm volatile("syscall" : "+r"(a) : "r"(d) : "rcx", "r11", "memory");
    for (;;)
        sleep(1);
}

static void fail(const char *what, const char *path)
{
    printf("\nfs-stress: FAIL at operation %d: %s %s: %s\n", operation, what, path,
           strerror(errno));
    fflush(stdout);
    turn_off();
}

#define NEED(ok, what, path) do { if (real && !(ok)) fail(what, path); } while (0)

static const char *dir_path(int dir)
{
    static char path[64];

    snprintf(path, sizeof(path), ROOT "/dir%d", dir);
    return path;
}

static const char *path_of(const struct entry *e)
{
    static char paths[2][320];
    static int turn;
    char *path = paths[turn ^= 1];

    /* Some names are long, so that directories need more blocks. */
    snprintf(path, sizeof(paths[0]), ROOT "/dir%d/%s%d", e->dir,
             e->name % 3 ? "f" : "a_rather_long_name_that_takes_a_lot_of_space_in_its_"
                                 "directory_so_that_there_are_more_blocks_of_them_", e->name);
    return path;
}

static void link_target(const struct entry *e, char *target, size_t size)
{
    size_t len = e->kind == SHORT_LINK ? 20 + e->size % 39 : 60 + e->size % 190;

    memset(target, 'x', len);
    target[len] = 0;
    snprintf(target, size < len ? size : len, "%zu", e->size);
}

static int pick_dir(void)
{
    int dir = (int)rnd(DIRS);

    for (int i = 0; i < DIRS; i++)
        if (dirs[(dir + i) % DIRS])
            return (dir + i) % DIRS;
    return -1;
}

static struct entry *pick(enum kind kind)
{
    int at = (int)rnd(FILES);

    for (int i = 0; i < FILES; i++)
        if (files[(at + i) % FILES].kind == kind)
            return &files[(at + i) % FILES];
    return NULL;
}

/* ------------------------------------------------------------------ checks -- */

static void check_file(const struct entry *e)
{
    const char *path = path_of(e);
    struct stat st;
    size_t done = 0;
    int fd;

    if (!real || e->kind == NOTHING)
        return;
    if (e->kind != FILE_) {
        char want[300], got[300] = "";

        link_target(e, want, sizeof(want));
        NEED(readlink(path, got, sizeof(got) - 1) == (ssize_t)strlen(want) &&
             !strcmp(want, got), "readlink", path);
        return;
    }
    fd = open(path, O_RDONLY);
    NEED(fd >= 0, "open", path);
    NEED(fstat(fd, &st) == 0 && (size_t)st.st_size == e->size, "size of", path);
    while (done < e->size) {
        ssize_t n = read(fd, buf + done, e->size - done);

        NEED(n > 0, "read", path);
        done += (size_t)n;
    }
    NEED(read(fd, buf, 1) == 0 || e->size == 0, "end of", path);
    lseek(fd, 0, SEEK_SET);
    NEED(e->size == 0 || read(fd, buf, e->size) == (ssize_t)e->size, "read again", path);
    for (size_t i = 0; i < e->size; i++) {
        if (buf[i] != e->data[i]) {
            printf("\nbyte %zu of %zu is %02x and not %02x", i, e->size, buf[i], e->data[i]);
            fail("contents of", path);
        }
    }
    close(fd);
}

static int count_names(const char *path)
{
    DIR *d = opendir(path);
    int count = 0;

    NEED(d != NULL, "opendir", path);
    while (readdir(d))
        count++;
    closedir(d);
    return count;
}

static void check_dir(int dir)
{
    int want = 2;

    if (!real)
        return;
    for (int i = 0; i < FILES; i++)
        want += files[i].kind != NOTHING && files[i].dir == dir;
    if (count_names(dir_path(dir)) != want) {
        errno = 0;
        fail("number of names in", dir_path(dir));
    }
}

static void check_crowd(void)
{
    int want = 2;
    char path[64];

    for (int i = 0; i < CROWD; i++) {
        want += crowd[i];
        snprintf(path, sizeof(path), ROOT "/crowd/member_%d", i);
        if (i % 7 == 0)
            NEED((access(path, F_OK) == 0) == crowd[i], "existence of", path);
    }
    if (real && count_names(ROOT "/crowd") != want) {
        errno = 0;
        fail("number of names in", ROOT "/crowd");
    }
}

static void check_all(void)
{
    for (int i = 0; i < FILES; i++)
        check_file(&files[i]);
    for (int i = 0; i < DIRS; i++)
        if (dirs[i])
            check_dir(i);
    check_crowd();
}

/* -------------------------------------------------------------- operations -- */

/* A file that stays mapped while everything else happens to it. */
static struct entry *mapped;
static unsigned char *map;

static void unmap(void)
{
    if (map)
        munmap(map, SIZE_MAX_);
    map = NULL;
    mapped = NULL;
}

static void forget(struct entry *e)
{
    if (e == mapped)
        unmap();
    free(e->data);
    *e = (struct entry){ 0 };
}

static void op_create(void)
{
    struct entry *e = pick(NOTHING);
    int dir = pick_dir();

    if (!e || dir < 0)
        return;
    e->dir = dir;
    e->name = next_name++;
    switch (rnd(6)) {
    case 0:
    case 1: {
        char target[300];

        e->kind = rnd(2) ? SHORT_LINK : LONG_LINK;
        e->size = rnd(1000);
        link_target(e, target, sizeof(target));
        NEED(symlink(target, path_of(e)) == 0, "symlink", path_of(e));
        break;
    }
    default:
        e->kind = FILE_;
        e->data = calloc(1, SIZE_MAX_);
        if (!e->data)
            fail("no memory for", "the model");
        if (real) {
            int fd = open(path_of(e), O_CREAT | O_EXCL | O_WRONLY, 0644);

            NEED(fd >= 0, "create", path_of(e));
            close(fd);
        }
    }
}

static void op_write(void)
{
    struct entry *e = pick(FILE_);
    size_t off, len;
    uint32_t stamp = rnd(1u << 30);
    int pieces = rnd(4) ? 1 : 5;
    int fd = -1;

    if (!e)
        return;
    off = rnd(3) ? e->size : rnd(SIZE_MAX_);
    len = rnd(3) ? rnd(6000) + 1 : rnd(120000) + 1;
    if (real) {
        fd = open(path_of(e), O_WRONLY);
        NEED(fd >= 0 && lseek(fd, (off_t)off, SEEK_SET) == (off_t)off, "open", path_of(e));
    }
    for (int i = 0; i < pieces && off < SIZE_MAX_; i++) {
        if (len > SIZE_MAX_ - off)
            len = SIZE_MAX_ - off;
        for (size_t k = 0; k < len; k++)
            e->data[off + k] = (unsigned char)((stamp + k * 7 + (k >> 9)) | 1);
        NEED(write(fd, e->data + off, len) == (ssize_t)len, "write", path_of(e));
        off += len;
        if (off > e->size)
            e->size = off;
    }
    if (real) {
        if (rnd(8) == 0)
            NEED(fsync(fd) == 0, "fsync", path_of(e));
        close(fd);
    } else {
        rnd(8);
    }
}

/* Change a file through a mapping, and look at all of it there. */
static void op_map(void)
{
    uint32_t stamp = rnd(1u << 30);
    int pieces = (int)rnd(12);

    if (!mapped || rnd(4) == 0) {
        unmap();
        mapped = pick(FILE_);
        if (!mapped)
            return;
        if (real) {
            int fd = open(path_of(mapped), shared ? O_RDONLY : O_RDWR);

            NEED(fd >= 0, "open", path_of(mapped));
            map = mmap(NULL, SIZE_MAX_, shared ? PROT_READ : PROT_READ | PROT_WRITE,
                       MAP_SHARED, fd, 0);
            NEED(map != MAP_FAILED, "mmap", path_of(mapped));
            close(fd);
        }
    }
    for (int i = 0; i < pieces && mapped->size && !shared; i++) {
        size_t off = rnd((uint32_t)mapped->size), len = rnd(6000) + 1;

        for (size_t k = off; k < off + len && k < mapped->size; k++) {
            mapped->data[k] = (unsigned char)((stamp + k) | 1);
            if (real)
                map[k] = mapped->data[k];
        }
    }
    for (size_t i = 0; real && i < mapped->size; i++) {
        if (map[i] != mapped->data[i]) {
            printf("\nbyte %zu of %zu is %02x and not %02x", i, mapped->size, map[i],
                   mapped->data[i]);
            fail("contents of the mapping of", path_of(mapped));
        }
    }
    if (rnd(6) == 0 && real)
        NEED(msync(map, SIZE_MAX_, MS_SYNC) == 0, "msync", path_of(mapped));
}

static void op_truncate(void)
{
    struct entry *e = pick(FILE_);
    size_t size = rnd(SIZE_MAX_);

    if (!e)
        return;
    if (rnd(4) == 0)
        size = 0;
    NEED(truncate(path_of(e), (off_t)size) == 0, "truncate", path_of(e));
    if (size < e->size)
        memset(e->data + size, 0, e->size - size);
    e->size = size;
}

static void op_fallocate(void)
{
    static const int modes[] = {
        0, FALLOC_FL_KEEP_SIZE, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
        FALLOC_FL_ZERO_RANGE, FALLOC_FL_ZERO_RANGE | FALLOC_FL_KEEP_SIZE,
    };
    struct entry *e = pick(FILE_);
    int mode = modes[rnd(5)];
    size_t off = rnd(SIZE_MAX_ - 1), len = rnd((uint32_t)(SIZE_MAX_ - off)) + 1;
    int fd;

    if (!e || shared)
        return;
    if (rnd(2))
        len = len % 5000 + 1;
    if (len > SIZE_MAX_ - off)
        len = SIZE_MAX_ - off;
    if (real) {
        fd = open(path_of(e), O_RDWR);
        NEED(fd >= 0 && fallocate(fd, mode, (off_t)off, (off_t)len) == 0, "fallocate",
             path_of(e));
        close(fd);
    }
    if (mode & (FALLOC_FL_PUNCH_HOLE | FALLOC_FL_ZERO_RANGE))
        for (size_t i = off; i < off + len && i < e->size; i++)
            e->data[i] = 0;
    if (!(mode & FALLOC_FL_KEEP_SIZE) && off + len > e->size)
        e->size = off + len;
}

static void op_rename(void)
{
    struct entry *e = pick(rnd(4) ? FILE_ : SHORT_LINK);
    struct entry *onto = rnd(3) ? NULL : pick(FILE_);
    struct entry moved;
    int dir = pick_dir();
    char from[320];

    if (!e || dir < 0 || e == onto)
        return;
    strcpy(from, path_of(e));
    moved = *e;
    moved.dir = onto ? onto->dir : dir;
    moved.name = onto ? onto->name : next_name++;
    NEED(rename(from, path_of(&moved)) == 0, "rename", from);
    if (onto)
        forget(onto);
    *e = moved;
}

static void op_unlink(void)
{
    struct entry *e = pick((enum kind)(1 + rnd(3)));
    int fd = -1;

    if (!e)
        return;
    if (real && e->kind == FILE_)
        fd = open(path_of(e), O_RDWR);
    NEED(unlink(path_of(e)) == 0, "unlink", path_of(e));
    if (fd >= 0) {
        /* It still works without a name. */
        NEED(pwrite(fd, "abc", 3, 70000) == 3 && ftruncate(fd, 5) == 0 &&
             pwrite(fd, "def", 3, 9000) == 3 && pread(fd, buf, 3, 9000) == 3 &&
             !memcmp(buf, "def", 3), "use without a name of", path_of(e));
        close(fd);
    }
    forget(e);
}

static void op_dir(void)
{
    int dir = (int)rnd(DIRS);
    bool empty = true;

    for (int i = 0; i < FILES; i++)
        empty = empty && !(files[i].kind != NOTHING && files[i].dir == dir);
    if (!dirs[dir]) {
        NEED(mkdir(dir_path(dir), 0755) == 0, "mkdir", dir_path(dir));
        dirs[dir] = true;
    } else if (empty) {
        NEED(rmdir(dir_path(dir)) == 0, "rmdir", dir_path(dir));
        dirs[dir] = false;
    } else {
        NEED(rmdir(dir_path(dir)) < 0 && errno == ENOTEMPTY, "rmdir", dir_path(dir));
    }
}

/* Add or remove many names at once. */
static void op_crowd(void)
{
    int from = (int)rnd(CROWD), count = (int)rnd(200);
    bool add = rnd(5) < 3;
    char path[64];

    for (int i = from; i < from + count && i < CROWD; i++) {
        if (crowd[i] == add)
            continue;
        snprintf(path, sizeof(path), ROOT "/crowd/member_%d", i);
        if (real && add) {
            int fd = open(path, O_CREAT | O_EXCL | O_WRONLY, 0644);

            NEED(fd >= 0, "create", path);
            close(fd);
        } else {
            NEED(unlink(path) == 0, "unlink", path);
        }
        crowd[i] = add;
    }
}

/*
 * What fsync promises. Two files are replaced in turn by newer ones, each written and
 * synced under another name first. So after a crash both are whole, and the first is
 * never older than the second.
 */
#define PAIR_BLOCKS 5

static void replace_synced(const char *path, int number)
{
    static const char temporary[] = ROOT "/new";
    int fd = open(temporary, O_CREAT | O_TRUNC | O_WRONLY, 0644);
    static int block[1024];

    NEED(fd >= 0, "create", temporary);
    for (int i = 0; i < 1024; i++)
        block[i] = number;
    for (int i = 0; i < PAIR_BLOCKS; i++)
        NEED(write(fd, block, sizeof(block)) == sizeof(block), "write", temporary);
    NEED(fsync(fd) == 0, "fsync", temporary);
    close(fd);
    NEED(rename(temporary, path) == 0, "rename to", path);
    fd = open(ROOT, O_RDONLY | O_DIRECTORY);
    NEED(fd >= 0 && fsync(fd) == 0, "fsync", ROOT);
    close(fd);
}

static void op_pair(void)
{
    if (real) {
        replace_synced(ROOT "/first", operation + 1);
        replace_synced(ROOT "/second", operation + 1);
    }
}

static int check_synced(const char *path)
{
    static int contents[1024 * PAIR_BLOCKS];
    int fd = open(path, O_RDONLY);
    struct stat st;

    if (fd < 0 && errno == ENOENT)
        return 0;
    NEED(fd >= 0 && fstat(fd, &st) == 0 && st.st_size == sizeof(contents) &&
         read(fd, contents, sizeof(contents)) == sizeof(contents), "read", path);
    close(fd);
    errno = 0;
    for (int i = 1; i < 1024 * PAIR_BLOCKS; i++)
        NEED(contents[i] == contents[0], "parts of two versions in", path);
    NEED(contents[0] > 0, "nothing written in", path);
    return contents[0];
}

static void check_pair(void)
{
    int first = check_synced(ROOT "/first"), second = check_synced(ROOT "/second");

    printf("fs-stress: synced %d and %d\n", first, second);
    NEED(first >= second, "lost what was synced in", ROOT "/first");
}

static void step(void)
{
    uint32_t what = rnd(100);

    if (what < 20)
        op_create();
    else if (what < 43)
        op_write();
    else if (what < 50)
        op_map();
    else if (what < 58)
        op_truncate();
    else if (what < 68)
        op_fallocate();
    else if (what < 76)
        op_rename();
    else if (what < 86)
        op_unlink();
    else if (what < 90)
        op_dir();
    else if (what < 95)
        op_crowd();
    else if (what < 97)
        op_pair();
    else if (what < 99)
        check_file(&files[rnd(FILES)]);
    else if (real)
        sync();
}

/* Delete everything while listing it, as rm -r does. */
static void remove_crowd(void)
{
    DIR *d = opendir(ROOT "/crowd");
    struct dirent *entry;
    char path[300];

    NEED(d != NULL, "opendir", ROOT "/crowd");
    while ((entry = readdir(d))) {
        if (entry->d_name[0] == '.')
            continue;
        snprintf(path, sizeof(path), ROOT "/crowd/%s", entry->d_name);
        NEED(unlink(path) == 0, "unlink", path);
    }
    closedir(d);
    NEED(rmdir(ROOT "/crowd") == 0, "rmdir", ROOT "/crowd");
}

/* Far into a file, and a file in very many pieces. */
static void check_extremes(void)
{
    static const char path[] = ROOT "/pieces";
    int fd = open(path, O_CREAT | O_EXCL | O_RDWR, 0644);
    struct stat st;
    int got;

    NEED(fd >= 0, "create", path);
    for (int i = 0; i < 1500; i++) {
        int at = i * 7 % 1500;

        NEED(pwrite(fd, &at, sizeof(at), (off_t)at * 2 * 4096) == sizeof(at), "write", path);
    }
    for (int i = 0; i < 1500; i++) {
        NEED(pread(fd, &got, sizeof(got), (off_t)i * 2 * 4096) == sizeof(got) && got == i,
             "read", path);
        NEED(i == 1499 || (pread(fd, &got, sizeof(got), (off_t)i * 2 * 4096 + 4096) ==
                           sizeof(got) && got == 0), "read the hole in", path);
    }
    /* Remove every third piece, and then the rest from the middle. */
    for (int i = 0; i < 1500; i += 3)
        NEED(fallocate(fd, FALLOC_FL_PUNCH_HOLE | FALLOC_FL_KEEP_SIZE,
                       (off_t)i * 2 * 4096, 4096) == 0, "punch", path);
    for (int i = 0; i < 1500; i++)
        NEED(pread(fd, &got, sizeof(got), (off_t)i * 2 * 4096) == sizeof(got) &&
             got == (i % 3 ? i : 0), "read after punching", path);
    NEED(ftruncate(fd, 800 * 4096) == 0, "truncate", path);
    NEED(fsync(fd) == 0, "fsync", path);
    got = 77;
    if (pwrite(fd, &got, sizeof(got), 6LL << 30) == sizeof(got)) {
        got = 0;
        NEED(pread(fd, &got, sizeof(got), 6LL << 30) == sizeof(got) && got == 77 &&
             fstat(fd, &st) == 0 && st.st_size == (6LL << 30) + 4, "large", path);
    } else {
        NEED(errno == EFBIG, "write far into", path);       /* FrFS */
    }
    close(fd);
    NEED(unlink(path) == 0, "unlink", path);
}

/* Write until the volume is full, and give everything back. */
static void check_full(void)
{
    static const char path[] = ROOT "/filler";
    size_t total = 0;
    char name[64];
    ssize_t n = 0;
    int count = 0;

    memset(buf, 0x5a, sizeof(buf));
    do {
        int fd;

        snprintf(name, sizeof(name), "%s%d", path, count++);
        fd = open(name, O_CREAT | O_EXCL | O_WRONLY, 0644);
        NEED(fd >= 0 || errno == ENOSPC, "create", name);
        if (fd < 0)
            break;
        for (size_t size = 0; size < 3 << 20; size += (size_t)n) {
            n = write(fd, buf, sizeof(buf));
            if (n <= 0)
                break;
            total += (size_t)n;
        }
        NEED(n > 0 || errno == ENOSPC, "fill", name);
        close(fd);
    } while (n > 0);
    printf("fs-stress: full after %zu KiB\n", total / 1024);
    while (count-- > 0) {
        snprintf(name, sizeof(name), "%s%d", path, count);
        NEED(unlink(name) == 0 || errno == ENOENT, "unlink", name);
    }
}

int main(int argc, char **argv)
{
    const char *mode = argc > 1 ? argv[1] : "";
    bool crash = !strcmp(mode, "crash"), check = !strcmp(mode, "check");
    int operations = argc > 3 ? atoi(argv[3]) : 0;

    if (!strcmp(mode, "idle")) {
        real = true;
        check_pair();
        printf("fs-stress: PASS\n");
        fflush(stdout);
        turn_off();
    }
    if (argc < 3) {
        fprintf(stderr, "fs-stress: see tests/fs_stress.c\n");
        return 2;
    }
    state = strtoul(argv[2], NULL, 10) * 0x9E3779B97F4A7C15ULL + 1;
    real = !check;
    shared = !strcmp(mode, "share");
    NEED(mkdir(ROOT, 0755) == 0 && mkdir(ROOT "/crowd", 0755) == 0, "mkdir", ROOT);
    if (crash) {
        printf("fs-stress: started\n");
        fflush(stdout);
    }
    for (operation = 0; crash || operation < operations; operation++)
        step();
    real = true;
    check_all();
    if (check) {
        check_extremes();
        check_full();
        check_all();
    }
    if (check || shared)
        remove_crowd();
    printf("fs-stress: PASS\n");
    fflush(stdout);
    turn_off();
}
