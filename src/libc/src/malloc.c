/*
 * malloc.c - malloc(3) and its family.
 *
 * Small blocks have one of 36 sizes. Blocks of one size are next to each other in a span of
 * 64 KiB, which starts with a header. The address of a block rounded down gives the header, so
 * a block itself has no overhead. Spans are parts of regions of 4 MiB. Larger blocks get a run
 * of several spans, and the largest ones a mapping of their own, which looks the same.
 *
 * Each thread keeps some free blocks of each size for itself (struct cache). Most calls only
 * take one from there or put one there, and need no lock. Everything else is under one lock.
 *
 * A span without blocks in use goes back to its region, and a region without spans in use to
 * the kernel, apart from the last one.
 *
 * A free block has the next one in its first word, and in its second one a mark that is made
 * of its address. free() of a block with such a mark looks whether it is free already.
 */
#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include "thread_impl.h"

extern void *sys_mmap(void *addr, size_t length, int prot, int flags, int fd, off_t offset);
extern int sys_munmap(void *addr, size_t length);
extern int sys_madvise(void *addr, size_t length, int advice);
extern void *sys_mremap(void *addr, size_t old_size, size_t new_size, int flags, void *to);
extern int sys_write(int fd, const void *buf, size_t count);

#define PAGE          4096u
#define SPAN          ((size_t)64 << 10)
#define REGION        ((size_t)4 << 20)
#define REGION_SPANS  (REGION / SPAN)
#define HEADER        64u
#define RUN_SPANS_MAX 32u       /* more than that is a mapping of its own */
#define ALIGNMENT     16u
#define SMALL_MAX     16368u    /* four of them in a span */

#define ALIGN_UP(n, to) (((n) + (to) - 1) & ~((uintptr_t)(to) - 1))

static const uint16_t class_sizes[] = {
    16, 32, 48, 64, 80, 96, 112, 128, 160, 192, 224, 256, 320, 384, 448, 512, 640, 768, 896,
    1024, 1280, 1536, 1792, 2048, 2560, 3072, 3584, 4096, 5120, 6144, 7168, 8192, 10240, 12288,
    14336, SMALL_MAX,
};
#define CLASSES (sizeof(class_sizes) / sizeof(class_sizes[0]))

enum span_kind { SPAN_SMALL = 0x5A11, SPAN_RUN = 0x5A22, SPAN_MAPPING = 0x5A33 };

struct block {
    struct block *next;
    uintptr_t mark;
};

/* At the start of a span, a run, or a mapping. */
struct span {
    uint32_t kind;
    uint16_t class;
    uint16_t spans;             /* of a run */
    bool has_inner;             /* aligned_alloc() gave out an address inside of a block */
    uint32_t used, capacity;    /* blocks; those in caches are used */
    uint32_t fresh;             /* this one and the blocks after it were never used */
    size_t size;                /* of the whole run or mapping */
    struct block *free;
    struct span *next, *previous;   /* on the list of its class while it has free blocks */
};
_Static_assert(sizeof(struct span) <= HEADER, "the header has room in front of the blocks");

/* In the first span of a region. */
struct region {
    uint64_t used;              /* a bit for each span */
    struct region *next, *previous;
};

struct cache {
    struct block *free[CLASSES];
    uint8_t count[CLASSES];
    bool closed;                /* the thread is about to end */
};

static __thread struct cache cache;
static struct lock lock;        /* for all of these */
static struct span *partial[CLASSES];
static struct region *regions;

static __attribute__((noreturn)) void die(const char *message)
{
    sys_write(2, message, strlen(message));
    abort();
}

static void *no_memory(void)
{
    errno = ENOMEM;
    return NULL;
}

/* -------------------------------------------------------------------- mappings ----- */

static void *map(size_t size, int protection)
{
    void *at = sys_mmap(NULL, size, protection, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);

    return at == MAP_FAILED ? NULL : at;
}

/* A mapping at a multiple of `alignment`: one that is too large, without its ends. */
static void *map_aligned(size_t size, size_t alignment, int protection)
{
    size_t extra = alignment - PAGE;
    char *all = map(size + extra, protection), *start;
    size_t before;

    if (!all)
        return NULL;
    start = (char *)ALIGN_UP((uintptr_t)all, alignment);
    before = (size_t)(start - all);
    if (before)
        sys_munmap(all, before);
    if (before < extra)
        sys_munmap(start + size, extra - before);
    return start;
}

/* --------------------------------------------------------------- spans of regions ----- */

static struct region *region_of(struct span *s)
{
    return (struct region *)((uintptr_t)s & ~(REGION - 1));
}

static uint64_t bits_of(unsigned first, unsigned count)
{
    return (count == 64 ? ~0ULL : (1ULL << count) - 1) << first;
}

/* The first of `count` spans in a row that are free, or -1. */
static int find_spans(const struct region *r, unsigned count)
{
    uint64_t starts = ~r->used;

    /* A bit stays if the one above it is set too, and after n of these steps, n of them. */
    for (unsigned have = 1; have < count && starts;) {
        unsigned step = have < count - have ? have : count - have;

        starts &= starts >> step;
        have += step;
    }
    return starts ? __builtin_ctzll(starts) : -1;
}

static struct span *take_spans(unsigned count)
{
    struct region *r = regions;
    struct span *s;
    int at = -1;

    while (r && (at = find_spans(r, count)) < 0)
        r = r->next;
    if (!r) {
        r = map_aligned(REGION, REGION, PROT_READ | PROT_WRITE);
        if (!r)
            return NULL;
        r->used = 1;            /* this header */
        r->next = regions;
        if (regions)
            regions->previous = r;
        regions = r;
        at = 1;
    }
    r->used |= bits_of((unsigned)at, count);
    s = (struct span *)((char *)r + (size_t)at * SPAN);
    *s = (struct span){ .spans = (uint16_t)count, .size = count * SPAN };
    return s;
}

static void give_spans(void *start, unsigned count)
{
    struct region *r = region_of(start);
    unsigned at = (unsigned)(((uintptr_t)start - (uintptr_t)r) / SPAN);

    r->used &= ~bits_of(at, count);
    if (r->used == 1 && (r->next || r->previous)) {
        *(r->previous ? &r->previous->next : &regions) = r->next;
        if (r->next)
            r->next->previous = r->previous;
        sys_munmap(r, REGION);
        return;
    }
    ((struct span *)start)->kind = 0;
    if (count > 1)
        sys_madvise(start, count * SPAN, MADV_DONTNEED);
}

/* ---------------------------------------------------------------- small blocks ----- */

static unsigned class_of(size_t size)
{
    unsigned power;

    if (size <= 128)
        return size ? (unsigned)(size - 1) / 16 : 0;
    /* Four sizes from each power of two to the next one. */
    power = 63 - (unsigned)__builtin_clzll(size - 1);
    return 8 + (power - 7) * 4 + (unsigned)((size - 1) >> (power - 2) & 3);
}

static uintptr_t mark_of(const struct block *b)
{
    return (uintptr_t)b ^ 0xF4EEB10CF4EEB10CULL;
}

/* How many blocks of a size a thread keeps. Half of them come and go at a time. */
static unsigned cache_limit(unsigned class)
{
    unsigned n = 32768u / class_sizes[class];

    return n > 64 ? 64 : n < 4 ? 4 : n;
}

static void list_add(struct span *s)
{
    s->previous = NULL;
    s->next = partial[s->class];
    if (s->next)
        s->next->previous = s;
    partial[s->class] = s;
}

static void list_remove(struct span *s)
{
    *(s->previous ? &s->previous->next : &partial[s->class]) = s->next;
    if (s->next)
        s->next->previous = s->previous;
}

static struct block *take_block(unsigned class)
{
    struct span *s = partial[class];
    struct block *b;

    if (!s) {
        s = take_spans(1);
        if (!s)
            return NULL;
        s->kind = SPAN_SMALL;
        s->class = (uint16_t)class;
        s->capacity = (uint32_t)(SPAN - HEADER) / class_sizes[class];
        list_add(s);
    }
    b = s->free;
    if (b)
        s->free = b->next;
    else
        b = (struct block *)((char *)s + HEADER + (size_t)s->fresh++ * class_sizes[class]);
    if (++s->used == s->capacity)
        list_remove(s);
    return b;
}

static void give_block(struct block *b)
{
    struct span *s = (struct span *)((uintptr_t)b & ~(SPAN - 1));

    b->mark = mark_of(b);
    b->next = s->free;
    s->free = b;
    if (s->used-- == s->capacity)
        list_add(s);
    /* One empty span stays, or a program could get and free one again and again. */
    if (!s->used && (s->next || s->previous)) {
        list_remove(s);
        give_spans(s, 1);
    }
}

static struct block *fill_cache(unsigned class)
{
    unsigned count = cache.closed ? 1 : cache_limit(class) / 2;
    struct block *b;
    WITH_LOCK(&lock);

    b = take_block(class);
    while (b && --count) {
        struct block *more = take_block(class);

        if (!more)
            break;
        more->mark = mark_of(more);
        more->next = cache.free[class];
        cache.free[class] = more;
        cache.count[class]++;
    }
    return b;
}

static void empty_cache(unsigned class, unsigned count)
{
    WITH_LOCK(&lock);

    while (count-- && cache.free[class]) {
        struct block *b = cache.free[class];

        cache.free[class] = b->next;
        cache.count[class]--;
        give_block(b);
    }
}

static void *small_alloc(size_t size)
{
    unsigned class = class_of(size);
    struct block *b = cache.free[class];

    if (b) {
        cache.free[class] = b->next;
        cache.count[class]--;
    } else {
        b = fill_cache(class);
        if (!b)
            return no_memory();
    }
    b->mark = 0;
    return b;
}

static bool is_on(const struct block *list, const struct block *b)
{
    while (list && list != b)
        list = list->next;
    return list;
}

static void small_free(struct span *s, struct block *b)
{
    unsigned class = s->class;

    /* The program may have written the same by chance, so this is not enough. */
    if (b->mark == mark_of(b)) {
        WITH_LOCK(&lock);
        if (is_on(cache.free[class], b) || is_on(s->free, b))
            die("free: this block is free already\n");
    }
    if (cache.closed) {
        WITH_LOCK(&lock);
        give_block(b);
        return;
    }
    b->mark = mark_of(b);
    b->next = cache.free[class];
    cache.free[class] = b;
    if (++cache.count[class] > cache_limit(class))
        empty_cache(class, cache_limit(class) / 2);
}

/* ---------------------------------------------------------------- large blocks ----- */

static void *large_alloc(size_t size)
{
    struct span *s;

    if (size > PTRDIFF_MAX - REGION)
        return no_memory();
    size += HEADER;
    if (size <= RUN_SPANS_MAX * SPAN) {
        WITH_LOCK(&lock);
        s = take_spans((unsigned)((size + SPAN - 1) / SPAN));
        if (s)
            s->kind = SPAN_RUN;
    } else {
        size = ALIGN_UP(size, PAGE);
        s = map_aligned(size, SPAN, PROT_READ | PROT_WRITE);
        if (s)
            *s = (struct span){ .kind = SPAN_MAPPING, .size = size };
    }
    return s ? (char *)s + HEADER : no_memory();
}

/* Change the size without a copy of the contents. Returns the header, or NULL. */
static struct span *run_resize(struct span *s, size_t size)
{
    unsigned count = (unsigned)((size + SPAN - 1) / SPAN), old = s->spans;
    struct region *r = region_of(s);
    unsigned end = (unsigned)(((uintptr_t)s - (uintptr_t)r) / SPAN) + old;
    WITH_LOCK(&lock);

    if (count > RUN_SPANS_MAX)
        return NULL;
    if (count > old) {
        uint64_t more;

        if (end + count - old > REGION_SPANS)
            return NULL;
        more = bits_of(end, count - old);
        if (r->used & more)
            return NULL;
        r->used |= more;
    } else if (count < old) {
        give_spans((char *)s + count * SPAN, old - count);
    }
    s->spans = (uint16_t)count;
    s->size = count * SPAN;
    return s;
}

static struct span *mapping_resize(struct span *s, size_t size)
{
    void *to;

    size = ALIGN_UP(size, PAGE);
    if (sys_mremap(s, s->size, size, 0, NULL) == MAP_FAILED) {
        /* The pages can go to another place, which also has to be aligned. */
        to = map_aligned(size, SPAN, PROT_NONE);
        if (!to)
            return NULL;
        if (sys_mremap(s, s->size, size, MREMAP_MAYMOVE | MREMAP_FIXED, to) == MAP_FAILED) {
            sys_munmap(to, size);
            return NULL;
        }
        s = to;
    }
    s->size = size;
    return s;
}

/* -------------------------------------------------------------- what programs call ----- */

/*
 * The header for an address that a program got here. Only aligned_alloc() gives out the start
 * of a span, and the address of the header is in front of that.
 */
static struct span *span_of(void *p)
{
    uintptr_t address = (uintptr_t)p;
    struct span *s = address % SPAN ? (struct span *)(address & ~(SPAN - 1))
                                    : ((struct span **)p)[-1];

    if (address % ALIGNMENT || (s->kind != SPAN_SMALL && s->kind != SPAN_RUN &&
                                s->kind != SPAN_MAPPING))
        die("free: this address is not from malloc\n");
    return s;
}

/* The block that an address is in. */
static char *block_of(struct span *s, void *p)
{
    char *first = (char *)s + HEADER;
    size_t size;

    if (s->kind != SPAN_SMALL)
        return first;
    if (!__atomic_load_n(&s->has_inner, __ATOMIC_RELAXED))
        return p;
    size = class_sizes[s->class];
    return first + (size_t)((char *)p - first) / size * size;
}

/* The bytes from `p` to the end of its block. */
static size_t room_at(struct span *s, void *p)
{
    char *end = s->kind == SPAN_SMALL ? block_of(s, p) + class_sizes[s->class]
                                      : (char *)s + s->size;

    return (size_t)(end - (char *)p);
}

void *malloc(size_t size)
{
    return size <= SMALL_MAX ? small_alloc(size) : large_alloc(size);
}

void free(void *p)
{
    struct span *s;

    if (!p)
        return;
    s = span_of(p);
    if (s->kind == SPAN_SMALL) {
        small_free(s, (struct block *)block_of(s, p));
    } else {
        int err = errno;        /* programs call free() while they handle an error */

        if (s->kind == SPAN_RUN) {
            WITH_LOCK(&lock);
            give_spans(s, s->spans);
        } else {
            sys_munmap(s, s->size);
        }
        errno = err;
    }
}

void *calloc(size_t count, size_t size)
{
    size_t total;
    void *p;

    if (__builtin_mul_overflow(count, size, &total))
        return no_memory();
    p = malloc(total);
    /* A mapping of its own is new, and all zero. */
    if (p && (total <= SMALL_MAX || span_of(p)->kind != SPAN_MAPPING))
        memset(p, 0, total);
    return p;
}

void *realloc(void *p, size_t size)
{
    struct span *s;
    size_t room;
    void *new;

    if (!p)
        return malloc(size);
    if (size > PTRDIFF_MAX - REGION)
        return no_memory();
    s = span_of(p);
    room = room_at(s, p);
    /* A block that is not much too large stays. */
    if (size <= room && (size >= room / 2 || room <= 64))
        return p;
    if (s->kind != SPAN_SMALL && size > SMALL_MAX && p == (char *)s + HEADER) {
        int err = errno;
        struct span *other = s->kind == SPAN_RUN ? run_resize(s, size + HEADER)
                                                 : mapping_resize(s, size + HEADER);

        errno = err;
        if (other)
            return (char *)other + HEADER;
    }
    new = malloc(size);
    if (!new)
        return NULL;
    memcpy(new, p, size < room ? size : room);
    free(p);
    return new;
}

void *reallocarray(void *p, size_t count, size_t size)
{
    size_t total;

    return __builtin_mul_overflow(count, size, &total) ? no_memory() : realloc(p, total);
}

void *aligned_alloc(size_t alignment, size_t size)
{
    char *block, *p;
    struct span *s;

    if (!alignment || alignment & (alignment - 1)) {
        errno = EINVAL;
        return NULL;
    }
    if (alignment <= ALIGNMENT)
        return malloc(size);
    if (alignment > PTRDIFF_MAX / 2 || size > PTRDIFF_MAX - REGION - alignment)
        return no_memory();
    /* At least a byte, or the address could be that of the next block. */
    block = malloc((size ? size : 1) + alignment - ALIGNMENT);
    if (!block)
        return NULL;
    p = (char *)ALIGN_UP((uintptr_t)block, alignment);
    if (p != block) {
        s = span_of(block);
        __atomic_store_n(&s->has_inner, true, __ATOMIC_RELAXED);
        if ((uintptr_t)p % SPAN == 0)
            ((struct span **)p)[-1] = s;
    }
    return p;
}

int posix_memalign(void **to, size_t alignment, size_t size)
{
    int err = errno;
    void *p;

    if (alignment < sizeof(void *) || alignment & (alignment - 1))
        return EINVAL;
    p = aligned_alloc(alignment, size);
    errno = err;
    if (!p)
        return ENOMEM;
    *to = p;
    return 0;
}

size_t malloc_usable_size(void *p)
{
    return p ? room_at(span_of(p), p) : 0;
}

/* Give everything back that is not in use. Returns 1 if that was something. */
int malloc_trim(size_t keep)
{
    int any = 0;

    (void)keep;
    for (unsigned class = 0; class < CLASSES; class++)
        empty_cache(class, cache.count[class]);
    WITH_LOCK(&lock);
    for (unsigned class = 0; class < CLASSES; class++) {
        struct span *s = partial[class];

        if (s && !s->used && !s->next) {
            list_remove(s);
            give_spans(s, 1);
        }
    }
    for (struct region *r = regions; r; r = r->next)
        for (unsigned i = 1; i < REGION_SPANS; i++)
            if (!(r->used >> i & 1)) {
                sys_madvise((char *)r + i * SPAN, SPAN, MADV_DONTNEED);
                any = 1;
            }
    return any;
}

/* ------------------------------------------------------------------ for other files ----- */

/* The thread ends: what it kept is for the others. It may still call free(). */
void __malloc_thread_end(void)
{
    cache.closed = true;
    for (unsigned class = 0; class < CLASSES; class++)
        empty_cache(class, cache.count[class]);
}

/* No other thread may be at work here during a fork, or the child gets half of it. */
void __malloc_fork_begin(void)
{
    if (__threads_exist)
        __lock_take(&lock);
}

void __malloc_fork_end(void)
{
    if (lock.depth)
        __lock_drop(&lock);
}
