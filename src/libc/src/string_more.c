/*
 * string_more.c - functions on strings that are needed less often.
 */
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>

void *mempcpy(void *dst, const void *src, size_t n)
{
    return (char *)memcpy(dst, src, n) + n;
}

char *stpcpy(char *dst, const char *src)
{
    size_t n = strlen(src);

    return (char *)memcpy(dst, src, n + 1) + n;
}

char *stpncpy(char *dst, const char *src, size_t n)
{
    size_t length = strnlen(src, n);

    memcpy(dst, src, length);
    memset(dst + length, 0, n - length);
    return dst + length;
}

void *memccpy(void *dst, const void *src, int c, size_t n)
{
    const char *end = memchr(src, c, n);

    if (!end) {
        memcpy(dst, src, n);
        return NULL;
    }
    return mempcpy(dst, src, (size_t)(end + 1 - (const char *)src));
}

void *memrchr(const void *s, int c, size_t n)
{
    const unsigned char *p = s;

    while (n--)
        if (p[n] == (unsigned char)c)
            return (void *)(p + n);
    return NULL;
}

void *memmem(const void *haystack, size_t size, const void *needle, size_t length)
{
    const char *at = haystack, *end = at + size;

    if (!length)
        return (void *)haystack;
    while ((size_t)(end - at) >= length &&
           (at = memchr(at, *(const char *)needle, (size_t)(end - at) - length + 1)) != NULL) {
        if (!memcmp(at, needle, length))
            return (void *)at;
        at++;
    }
    return NULL;
}

char *strchrnul(const char *s, int c)
{
    while (*s && *s != (char)c)
        s++;
    return (char *)s;
}

char *strcasestr(const char *haystack, const char *needle)
{
    size_t length = strlen(needle);

    for (; strncasecmp(haystack, needle, length); haystack++)
        if (!*haystack)
            return NULL;
    return (char *)haystack;
}

int strcoll(const char *a, const char *b)
{
    return strcmp(a, b);
}

size_t strxfrm(char *dst, const char *src, size_t n)
{
    return strlcpy(dst, src, n);
}

/* Digits are a number, unless zeros are ahead of them: then they are a fraction, and the one with
 * more zeros is smaller. */
int strverscmp(const char *a, const char *b)
{
    const unsigned char *x = (const unsigned char *)a, *y = (const unsigned char *)b;
    size_t at = 0, digits;
    bool zeros = true;

    for (digits = 0; x[at] == y[at]; at++) {
        if (!x[at])
            return 0;
        if (!isdigit(x[at])) {
            digits = at + 1;
            zeros = true;
        } else if (x[at] != '0') {
            zeros = false;
        }
    }
    if (isdigit(x[digits]) && x[digits] != '0' && isdigit(y[digits]) && y[digits] != '0') {
        /* The longer number is the larger one. */
        size_t n = at;

        for (; isdigit(x[n]); n++)
            if (!isdigit(y[n]))
                return 1;
        if (isdigit(y[n]))
            return -1;
    } else if (zeros && digits < at && (isdigit(x[at]) || isdigit(y[at]))) {
        return (unsigned char)(x[at] - '0') - (unsigned char)(y[at] - '0');
    }
    return x[at] - y[at];
}

int strerror_r(int errnum, char *buf, size_t size)
{
    return strlcpy(buf, strerror(errnum), size) >= size ? ERANGE : 0;
}

/* ------------------------------------------------------------- strings.h --- */

int ffs(int n)        { return __builtin_ffs(n); }
int ffsl(long n)      { return __builtin_ffsl(n); }
int ffsll(long long n) { return __builtin_ffsll(n); }

int bcmp(const void *a, const void *b, size_t n)
{
    return memcmp(a, b, n);
}

void bcopy(const void *from, void *to, size_t n)
{
    memmove(to, from, n);
}

void bzero(void *to, size_t n)
{
    memset(to, 0, n);
}

char *index(const char *s, int c)
{
    return strchr(s, c);
}

char *rindex(const char *s, int c)
{
    return strrchr(s, c);
}
