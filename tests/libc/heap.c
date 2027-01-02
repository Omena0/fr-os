/*
 * heap.c - malloc() and its family, with random arguments, and with mistakes.
 */
#include "common.h"
#include <malloc.h>
#include <signal.h>
#include <stdint.h>
#include <sys/mman.h>
#include <sys/wait.h>
#include <unistd.h>

FR(malloc);
FR(calloc);
FR(realloc);
FR(reallocarray);
FR(aligned_alloc);
FR(posix_memalign);
FR(free);
FR(malloc_usable_size);
FR(malloc_trim);

/*
 * What the heap of Fr Libc gets its memory from. There is enough, unless memory_is_full.
 * memory_used is how much of it the heap has.
 */
static bool memory_is_full;
static size_t memory_used;

void *sys_mmap(void *at, size_t size, int protection, int flags, int fd, off_t offset);
int sys_munmap(void *at, size_t size);
int sys_madvise(void *at, size_t size, int advice);
void *sys_mremap(void *at, size_t old, size_t size, int flags, void *to);
int sys_write(int fd, const void *data, size_t size);

void *sys_mmap(void *at, size_t size, int protection, int flags, int fd, off_t offset)
{
    void *new = memory_is_full ? MAP_FAILED : mmap(at, size, protection, flags, fd, offset);

    if (new != MAP_FAILED)
        memory_used += size;
    return new;
}

int sys_munmap(void *at, size_t size)
{
    memory_used -= size;
    return munmap(at, size);
}

int sys_madvise(void *at, size_t size, int advice)
{
    return madvise(at, size, advice);
}

void *sys_mremap(void *at, size_t old, size_t size, int flags, void *to)
{
    void *new = memory_is_full ? MAP_FAILED : mremap(at, old, size, flags, to);

    /* With an address, the new mapping was counted when the place for it was made. */
    if (new != MAP_FAILED)
        memory_used += (flags & MREMAP_FIXED ? 0 : size) - old;
    return new;
}

/* The heap says what is wrong before it ends the program. */
int sys_write(int fd, const void *data, size_t size)
{
    (void)fd, (void)data;
    return (int)size;
}

/* ------------------------------------------------------------------- random calls ----- */

static struct {
    unsigned char *at;
    size_t size;
    unsigned char fill;
} blocks[3000];

static size_t any_size(void)
{
    static const size_t limits[] = { 64, 64, 64, 600, 600, 5000, 17000, 200000, 5000000 };
    size_t limit = PICK(limits);

    /* The largest ones are rare, as they take long to fill. */
    return random_below(limit > 17000 && random_below(40) ? 600 : limit);
}

/* Large ones are only looked at here and there. */
static size_t step(size_t size)
{
    return size > 20000 ? 509 : 1;
}

static void fill(size_t i)
{
    blocks[i].fill = (unsigned char)random_bits();
    for (size_t k = 0; k < blocks[i].size; k += step(blocks[i].size))
        blocks[i].at[k] = blocks[i].fill;
    if (blocks[i].size)
        blocks[i].at[blocks[i].size - 1] = blocks[i].fill;
}

static bool is_filled(size_t i, size_t size)
{
    for (size_t k = 0; k < size; k += step(blocks[i].size))
        if (blocks[i].at[k] != blocks[i].fill)
            return false;
    return true;
}

static void get(size_t i)
{
    size_t size = any_size(), alignment = 16;
    void *p = NULL;

    switch (random_below(6)) {
    case 0:
        p = fr_calloc(size / 8 + 1, 8);
        size = (size / 8 + 1) * 8;
        for (size_t k = 0; k < size; k += step(size))
            if (((unsigned char *)p)[k]) {
                CHECK(false, "calloc(%zu) is not zero at %zu", size, k);
                break;
            }
        break;
    case 1:
        alignment = (size_t)8 << random_below(15);
        CHECK(!fr_posix_memalign(&p, alignment, size), "posix_memalign");
        break;
    case 2:
        alignment = (size_t)1 << random_below(18);
        p = fr_aligned_alloc(alignment, size);
        break;
    default:
        p = fr_malloc(size);
    }
    CHECK(p && !((uintptr_t)p % alignment), "%zu bytes at %p, aligned to %zu", size, p, alignment);
    CHECK(fr_malloc_usable_size(p) >= size, "usable size %zu of %zu", fr_malloc_usable_size(p),
          size);
    blocks[i].at = p;
    blocks[i].size = size;
    fill(i);
}

static void change(size_t i)
{
    size_t size = any_size() + 1, old = blocks[i].size;
    unsigned char *p = fr_realloc(blocks[i].at, size);

    CHECK(p && !((uintptr_t)p % 16), "realloc(%zu to %zu) is %p", old, size, (void *)p);
    blocks[i].at = p;
    CHECK(is_filled(i, old < size ? old : size), "realloc(%zu to %zu) lost something", old, size);
    blocks[i].size = size;
    fill(i);
}

static void drop(size_t i)
{
    CHECK(is_filled(i, blocks[i].size), "a block of %zu bytes was changed", blocks[i].size);
    fr_free(blocks[i].at);
    blocks[i].at = NULL;
}

/* ------------------------------------------------------------------------ errors ----- */

static void twice(void)      { char *p = fr_malloc(40); fr_free(p); fr_free(p); }
static void not_last(void)   { char *p = fr_malloc(40), *q = fr_malloc(40); fr_free(p); fr_free(q);
                               fr_free(p); }
static void odd(void)        { fr_free((char *)fr_malloc(40) + 8); }
static void large_part(void) { fr_free((char *)fr_malloc(200000) + 65536 + 16); }

static bool aborts(void (*function)(void))
{
    int status;
    pid_t pid = fork();

    if (!pid) {
        function();
        _exit(0);
    }
    waitpid(pid, &status, 0);
    return WIFSIGNALED(status) && WTERMSIG(status) == SIGABRT;
}

static void errors(void)
{
    static const size_t too_large[] = { SIZE_MAX, SIZE_MAX - 15, SIZE_MAX / 2, (size_t)1 << 62 };
    volatile size_t half = SIZE_MAX / 2;
    void *p = fr_malloc(100), *q;

    for (size_t i = 0; i < COUNT(too_large); i++) {
        fr___errno = 0;
        CHECK(!fr_malloc(too_large[i]) && fr___errno == ENOMEM, "malloc(%zx)", too_large[i]);
        CHECK(!fr_realloc(p, too_large[i]), "realloc(%zx)", too_large[i]);
        CHECK(!fr_aligned_alloc(4096, too_large[i]), "aligned_alloc(%zx)", too_large[i]);
    }
    fr___errno = 0;
    CHECK(!fr_calloc(half, 3) && fr___errno == ENOMEM, "calloc() of too much");
    CHECK(!fr_reallocarray(p, half, 3), "reallocarray() of too much");
    CHECK(!fr_aligned_alloc(24, 10) && fr___errno == EINVAL, "an alignment of 24");
    CHECK(fr_posix_memalign(&q, 4, 10) == EINVAL, "an alignment of 4");
    memory_is_full = true;
    CHECK(!fr_malloc(8000000) && fr___errno == ENOMEM, "malloc() without memory");
    memory_is_full = false;
    fr_free(p);
    fr_free(NULL);
    CHECK(aborts(twice), "free() twice");
    CHECK(aborts(not_last), "free() twice, and of another one in between");
    CHECK(aborts(odd), "free() of an odd address");
    CHECK(aborts(large_part), "free() of a part of a large block");
}

int main(int argc, char **argv)
{
    long rounds = start(argc, argv);

    setvbuf(stdout, NULL, _IOLBF, 0);      /* an error can end this program */
    errors();
    for (long n = 0; n < rounds; n++) {
        size_t i = random_below(COUNT(blocks));

        if (!blocks[i].at)
            get(i);
        else if (random_below(3))
            drop(i);
        else
            change(i);
    }
    for (size_t i = 0; i < COUNT(blocks); i++)
        if (blocks[i].at)
            drop(i);
    fr_malloc_trim(0);
    CHECK(memory_used == (size_t)4 << 20, "%zu bytes are left after everything was freed", memory_used);
    return finish();
}
