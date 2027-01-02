/*
 * kstring.c - strings and blocks of memory for the kernel.
 *
 * The compiler calls memcpy, memmove, memset and memcmp for its own purposes too, such as the
 * assignment of a struct. The kernel does not use the SSE registers, which belong to programs.
 * So blocks are copied in words, and longer ones with the string instructions, which the
 * processor does a cache line at a time. The libc has the same with SSE, in memory.c.
 */

#include <export.h>
#include <kstring.h>

/* From here on the string instructions are faster than a loop, although they start slowly. */
#define LONG 128

/* Without this the compiler makes calls of memcpy and memset from loops, which are in them. */
#define NO_CALLS __attribute__((optimize("no-tree-loop-distribute-patterns")))

/* At any address, and of any type. */
typedef uint64_t word __attribute__((aligned(1), may_alias));

/*
 * The last word of a block overlaps the one before it, if the size is no multiple of eight. It
 * is read first, so that this also works if the target overlaps the source and is before it.
 */
static inline NO_CALLS void copy_up(uint8_t *d, const uint8_t *s, size_t n)
{
    if (n >= 8) {
        uint64_t last = *(const word *)(s + n - 8);
        uint8_t *end = d + n;

        for (; n > 8; d += 8, s += 8, n -= 8)
            *(word *)d = *(const word *)s;
        *(word *)(end - 8) = last;
        return;
    }
    while (n--)
        *d++ = *s++;
}

static inline NO_CALLS void copy_down(uint8_t *d, const uint8_t *s, size_t n)
{
    for (; n >= 8; n -= 8)
        *(word *)(d + n - 8) = *(const word *)(s + n - 8);
    while (n--)
        d[n] = s[n];
}

static inline void copy_long(uint8_t *d, const uint8_t *s, size_t n)
{
    uint64_t last = *(const word *)(s + n - 8);
    uint8_t *end = d + n;
    size_t words = n / 8;

    __asm__ volatile("rep movsq" : "+D"(d), "+S"(s), "+c"(words) :: "memory");
    *(word *)(end - 8) = last;
}

void *memcpy(void *dst, const void *src, size_t n)
{
    if (n < LONG)
        copy_up(dst, src, n);
    else
        copy_long(dst, src, n);
    return dst;
}
EXPORT_SYMBOL(memcpy);

void *memmove(void *dst, const void *src, size_t n)
{
    size_t distance = (uintptr_t)dst - (uintptr_t)src;      /* large if dst is before src */

    if (distance < n)
        copy_down(dst, src, n);
    else if (n < LONG || -distance < n)
        copy_up(dst, src, n);
    else
        copy_long(dst, src, n);
    return dst;
}
EXPORT_SYMBOL(memmove);

NO_CALLS void *memset(void *dst, int c, size_t n)
{
    uint64_t pattern = (uint8_t)c * 0x0101010101010101ULL;
    uint8_t *d = dst, *end = d + n;

    if (n >= LONG) {
        size_t words = n / 8;

        __asm__ volatile("rep stosq" : "+D"(d), "+c"(words) : "a"(pattern) : "memory");
        *(word *)(end - 8) = pattern;
    } else if (n >= 8) {
        for (; d + 8 < end; d += 8)
            *(word *)d = pattern;
        *(word *)(end - 8) = pattern;
    } else {
        while (d < end)
            *d++ = (uint8_t)c;
    }
    return dst;
}
EXPORT_SYMBOL(memset);

int memcmp(const void *a, const void *b, size_t n)
{
    const uint8_t *p = a, *q = b;

    for (size_t i = 0; i < n; i++) {
        if (p[i] != q[i])
            return (int)p[i] - (int)q[i];
    }
    return 0;
}
EXPORT_SYMBOL(memcmp);

void *memchr(const void *s, int c, size_t n)
{
    const uint8_t *p = s;
    uint8_t v = (uint8_t)c;

    for (size_t i = 0; i < n; i++) {
        if (p[i] == v)
            return (void *)(p + i);
    }
    return NULL;
}

size_t strlen(const char *s)
{
    const char *p = s;

    while (*p)
        p++;
    return (size_t)(p - s);
}
EXPORT_SYMBOL(strlen);

size_t strnlen(const char *s, size_t max)
{
    size_t n = 0;

    while (n < max && s[n])
        n++;
    return n;
}

int strcmp(const char *a, const char *b)
{
    while (*a && *a == *b) {
        a++;
        b++;
    }
    return (int)(uint8_t)*a - (int)(uint8_t)*b;
}
EXPORT_SYMBOL(strcmp);

int strncmp(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        if (a[i] != b[i])
            return (int)(uint8_t)a[i] - (int)(uint8_t)b[i];
        if (a[i] == '\0')
            return 0;
    }
    return 0;
}
EXPORT_SYMBOL(strncmp);

char *strchr(const char *s, int c)
{
    char v = (char)c;

    for (;; s++) {
        if (*s == v)
            return (char *)s;
        if (*s == '\0')
            return NULL;
    }
}
EXPORT_SYMBOL(strchr);

size_t strcspn(const char *s, const char *reject)
{
    size_t n = 0;

    while (s[n] && !strchr(reject, s[n]))
        n++;
    return n;
}

char *strrchr(const char *s, int c)
{
    char v = (char)c;
    const char *last = NULL;

    for (;; s++) {
        if (*s == v)
            last = s;
        if (*s == '\0')
            break;
    }
    return (char *)last;
}

char *strstr(const char *haystack, const char *needle)
{
    size_t nlen;

    if (*needle == '\0')
        return (char *)haystack;
    nlen = strlen(needle);

    for (; *haystack; haystack++) {
        if (*haystack == *needle && strncmp(haystack, needle, nlen) == 0)
            return (char *)haystack;
    }
    return NULL;
}

ksize_t strlcpy(char *dst, const char *src, size_t size)
{
    size_t len = strlen(src);

    if (size > 0) {
        size_t copy = len < size - 1 ? len : size - 1;

        memcpy(dst, src, copy);
        dst[copy] = '\0';
    }
    return len;
}
EXPORT_SYMBOL(strlcpy);

ksize_t strlcat(char *dst, const char *src, size_t size)
{
    size_t dlen = strnlen(dst, size);
    size_t slen = strlen(src);

    if (dlen == size)
        return size + slen;
    if (slen < size - dlen) {
        memcpy(dst + dlen, src, slen + 1);
    } else {
        memcpy(dst + dlen, src, size - dlen - 1);
        dst[size - 1] = '\0';
    }
    return dlen + slen;
}

static inline int lower(int c)
{
    return (c >= 'A' && c <= 'Z') ? c + ('a' - 'A') : c;
}

int strcasecmp(const char *a, const char *b)
{
    int ca, cb;

    do {
        ca = lower((uint8_t)*a++);
        cb = lower((uint8_t)*b++);
    } while (ca && ca == cb);
    return ca - cb;
}

int strncasecmp(const char *a, const char *b, size_t n)
{
    int ca = 0, cb = 0;

    for (size_t i = 0; i < n; i++) {
        ca = lower((uint8_t)a[i]);
        cb = lower((uint8_t)b[i]);
        if (ca != cb)
            return ca - cb;
        if (ca == 0)
            return 0;
    }
    return ca - cb;
}

ksize_t kstrtoull(const char *s, unsigned long long *out, int base)
{
    const char *start = s;
    unsigned long long v = 0;
    int digits = 0;
    int neg = 0;

    if (base != 0 && (base < 2 || base > 36))
        return 0;
    while (*s == ' ' || *s == '\t')
        s++;
    if (*s == '-') {
        neg = 1;
        s++;
    } else if (*s == '+') {
        s++;
    }
    if ((base == 0 || base == 16) && s[0] == '0' &&
        (s[1] == 'x' || s[1] == 'X')) {
        s += 2;
        base = 16;
    } else if (base == 0) {
        base = (s[0] == '0') ? 8 : 10;
    }

    for (;;) {
        int c = (uint8_t)*s;
        int d;

        if (c >= '0' && c <= '9')
            d = c - '0';
        else if (c >= 'a' && c <= 'z')
            d = c - 'a' + 10;
        else if (c >= 'A' && c <= 'Z')
            d = c - 'A' + 10;
        else
            break;
        if (d >= base)
            break;
        v = v * (unsigned)base + (unsigned)d;
        digits++;
        s++;
    }

    if (digits == 0)
        return 0;
    *out = neg ? (unsigned long long)-(long long)v : v;
    return (ksize_t)(s - start);
}

ksize_t kstrtoul(const char *s, unsigned long *out, int base)
{
    unsigned long long v;
    ksize_t n = kstrtoull(s, &v, base);

    if (n == 0)
        return 0;
    *out = (unsigned long)v;
    return n;
}
