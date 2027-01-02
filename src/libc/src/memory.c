/*
 * memory.c - memcpy, memmove, memset and memcmp.
 *
 * The compiler calls these for its own purposes too, such as the assignment of a struct. Short
 * blocks are the most common ones, and are done with two accesses that overlap in the middle
 * instead of a loop for the rest. Everything is read before anything is written there, so that
 * it does not matter how the two blocks overlap. Long ones are left to the string instructions,
 * which the processor does a cache line at a time.
 */
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

/* From here on the string instructions are faster than a loop, although they start slowly. */
#define LONG 768

/* Without this the compiler makes calls of memcpy and memset from loops, which are in them. */
#define NO_CALLS __attribute__((optimize("no-tree-loop-distribute-patterns")))

/* At any address, and of any type. */
typedef long long v16 __attribute__((vector_size(16), aligned(1), may_alias));
typedef uint64_t u64 __attribute__((aligned(1), may_alias));
typedef uint32_t u32 __attribute__((aligned(1), may_alias));
typedef uint16_t u16 __attribute__((aligned(1), may_alias));

/* Copy `n` bytes, which are at least one and at most two of `type`. */
#define COPY_ENDS(type) do {                                        \
        type first = *(const type *)s;                              \
        type last = *(const type *)(s + n - sizeof(type));          \
        *(type *)d = first;                                         \
        *(type *)(d + n - sizeof(type)) = last;                     \
    } while (0)

static inline void copy_short(unsigned char *d, const unsigned char *s, size_t n)
{
    if (n >= 16)
        COPY_ENDS(v16);
    else if (n >= 8)
        COPY_ENDS(u64);
    else if (n >= 4)
        COPY_ENDS(u32);
    else if (n >= 2)
        COPY_ENDS(u16);
    else if (n)
        *d = *s;
}

/* For more than 16 bytes. The target can overlap the source if it starts before it. */
static inline NO_CALLS void copy_up(unsigned char *d, const unsigned char *s, size_t n)
{
    v16 last = *(const v16 *)(s + n - 16);
    size_t i = 0;

    for (; i + 64 < n; i += 64) {
        v16 a = *(const v16 *)(s + i), b = *(const v16 *)(s + i + 16);
        v16 c = *(const v16 *)(s + i + 32), e = *(const v16 *)(s + i + 48);

        *(v16 *)(d + i) = a;
        *(v16 *)(d + i + 16) = b;
        *(v16 *)(d + i + 32) = c;
        *(v16 *)(d + i + 48) = e;
    }
    for (; i + 16 < n; i += 16)
        *(v16 *)(d + i) = *(const v16 *)(s + i);
    *(v16 *)(d + n - 16) = last;
}

/* The same if it starts after it. */
static inline NO_CALLS void copy_down(unsigned char *d, const unsigned char *s, size_t n)
{
    v16 first = *(const v16 *)s;

    for (; n > 16; n -= 16)
        *(v16 *)(d + n - 16) = *(const v16 *)(s + n - 16);
    *(v16 *)d = first;
}

static inline void copy_long(unsigned char *d, const unsigned char *s, size_t n)
{
    v16 last = *(const v16 *)(s + n - 16);
    unsigned char *end = d + n;
    size_t words = n / 8;

    __asm__ volatile("rep movsq" : "+D"(d), "+S"(s), "+c"(words) :: "memory");
    *(v16 *)(end - 16) = last;
}

void *memcpy(void *restrict dst, const void *restrict src, size_t n)
{
    if (n <= 32)
        copy_short(dst, src, n);
    else if (n < LONG)
        copy_up(dst, src, n);
    else
        copy_long(dst, src, n);
    return dst;
}

void *memmove(void *dst, const void *src, size_t n)
{
    size_t distance = (uintptr_t)dst - (uintptr_t)src;      /* large if dst is before src */

    if (n <= 32)
        copy_short(dst, src, n);
    else if (distance < n)
        copy_down(dst, src, n);
    else if (n < LONG || -distance < n)
        copy_up(dst, src, n);
    else
        copy_long(dst, src, n);
    return dst;
}

NO_CALLS void *memset(void *dst, int c, size_t n)
{
    uint64_t word = (unsigned char)c * 0x0101010101010101u;
    v16 pattern = { (long long)word, (long long)word };
    unsigned char *d = dst, *end = d + n;

    if (n >= LONG) {
        size_t words = n / 8;

        __asm__ volatile("rep stosq" : "+D"(d), "+c"(words) : "a"(word) : "memory");
        *(v16 *)(end - 16) = pattern;
    } else if (n >= 16) {
        for (; d + 16 < end; d += 16)
            *(v16 *)d = pattern;
        *(v16 *)(end - 16) = pattern;
    } else if (n >= 8) {
        *(u64 *)d = word;
        *(u64 *)(end - 8) = word;
    } else if (n >= 4) {
        *(u32 *)d = (uint32_t)word;
        *(u32 *)(end - 4) = (uint32_t)word;
    } else {
        while (d < end)
            *d++ = (unsigned char)c;
    }
    return dst;
}

/* Memory has the lowest byte first, and that is the one that decides. */
static inline int compare_words(uint64_t a, uint64_t b)
{
    a = __builtin_bswap64(a);
    b = __builtin_bswap64(b);
    return a < b ? -1 : a > b;
}

int memcmp(const void *a, const void *b, size_t n)
{
    const unsigned char *p = a, *q = b;

    for (; n >= 8; p += 8, q += 8, n -= 8)
        if (*(const u64 *)p != *(const u64 *)q)
            return compare_words(*(const u64 *)p, *(const u64 *)q);
    for (; n; p++, q++, n--)
        if (*p != *q)
            return *p - *q;
    return 0;
}
