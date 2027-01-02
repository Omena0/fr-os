/*
 * wcs.c - strings of wide characters.
 */
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

size_t wcslen(const wchar_t *s)
{
    return wcsnlen(s, (size_t)-1);
}

size_t wcsnlen(const wchar_t *s, size_t max)
{
    size_t n = 0;

    while (n < max && s[n])
        n++;
    return n;
}

wchar_t *wcpcpy(wchar_t *dst, const wchar_t *src)
{
    size_t n = wcslen(src);

    return wmemcpy(dst, src, n + 1) + n;
}

wchar_t *wcscpy(wchar_t *dst, const wchar_t *src)
{
    return wmemcpy(dst, src, wcslen(src) + 1);
}

wchar_t *wcsncpy(wchar_t *dst, const wchar_t *src, size_t n)
{
    size_t length = wcsnlen(src, n);

    wmemcpy(dst, src, length);
    wmemset(dst + length, 0, n - length);
    return dst;
}

wchar_t *wcscat(wchar_t *dst, const wchar_t *src)
{
    wcscpy(dst + wcslen(dst), src);
    return dst;
}

wchar_t *wcsncat(wchar_t *dst, const wchar_t *src, size_t n)
{
    wchar_t *end = dst + wcslen(dst);

    n = wcsnlen(src, n);
    wmemcpy(end, src, n);
    end[n] = 0;
    return dst;
}

wchar_t *wcsdup(const wchar_t *s)
{
    size_t n = wcslen(s) + 1;
    wchar_t *copy = reallocarray(NULL, n, sizeof(*copy));

    return copy ? wmemcpy(copy, s, n) : NULL;
}

/* ------------------------------------------------------------- comparing --- */

static int order(wint_t a, wint_t b)
{
    return ((int)a > (int)b) - ((int)a < (int)b);
}

int wcsncmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    for (; n; a++, b++, n--)
        if (*a != *b || !*a)
            return order((wint_t)*a, (wint_t)*b);
    return 0;
}

int wcscmp(const wchar_t *a, const wchar_t *b)
{
    return wcsncmp(a, b, (size_t)-1);
}

int wcsncasecmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    for (; n; a++, b++, n--) {
        wint_t x = towlower((wint_t)*a), y = towlower((wint_t)*b);

        if (x != y || !x)
            return order(x, y);
    }
    return 0;
}

int wcscasecmp(const wchar_t *a, const wchar_t *b)
{
    return wcsncasecmp(a, b, (size_t)-1);
}

int wcscoll(const wchar_t *a, const wchar_t *b)
{
    return wcscmp(a, b);
}

size_t wcsxfrm(wchar_t *dst, const wchar_t *src, size_t n)
{
    size_t length = wcslen(src);

    if (length < n)
        wcscpy(dst, src);
    return length;
}

/* ------------------------------------------------------------- searching --- */

wchar_t *wcschr(const wchar_t *s, wchar_t c)
{
    for (; *s != c; s++)
        if (!*s)
            return NULL;
    return (wchar_t *)s;
}

wchar_t *wcsrchr(const wchar_t *s, wchar_t c)
{
    const wchar_t *found = NULL;

    do
        if (*s == c)
            found = s;
    while (*s++);
    return (wchar_t *)found;
}

wchar_t *wcsstr(const wchar_t *haystack, const wchar_t *needle)
{
    size_t n = wcslen(needle);

    for (; wcsncmp(haystack, needle, n); haystack++)
        if (!*haystack)
            return NULL;
    return (wchar_t *)haystack;
}

size_t wcsspn(const wchar_t *s, const wchar_t *accept)
{
    size_t n = 0;

    while (s[n] && wcschr(accept, s[n]))
        n++;
    return n;
}

size_t wcscspn(const wchar_t *s, const wchar_t *reject)
{
    size_t n = 0;

    while (s[n] && !wcschr(reject, s[n]))
        n++;
    return n;
}

wchar_t *wcspbrk(const wchar_t *s, const wchar_t *accept)
{
    s += wcscspn(s, accept);
    return *s ? (wchar_t *)s : NULL;
}

wchar_t *wcstok(wchar_t *s, const wchar_t *delimiters, wchar_t **save)
{
    wchar_t *word = s ? s : *save;

    word += wcsspn(word, delimiters);
    *save = word + wcscspn(word, delimiters);
    if (word == *save)
        return NULL;
    if (**save)
        *(*save)++ = 0;
    return word;
}

/* ---------------------------------------------------------------- memory --- */

wchar_t *wmemchr(const wchar_t *s, wchar_t c, size_t n)
{
    for (; n; s++, n--)
        if (*s == c)
            return (wchar_t *)s;
    return NULL;
}

int wmemcmp(const wchar_t *a, const wchar_t *b, size_t n)
{
    for (; n; a++, b++, n--)
        if (*a != *b)
            return order((wint_t)*a, (wint_t)*b);
    return 0;
}

wchar_t *wmemcpy(wchar_t *dst, const wchar_t *src, size_t n)
{
    return memcpy(dst, src, n * sizeof(*dst));
}

wchar_t *wmemmove(wchar_t *dst, const wchar_t *src, size_t n)
{
    return memmove(dst, src, n * sizeof(*dst));
}

wchar_t *wmemset(wchar_t *dst, wchar_t c, size_t n)
{
    for (size_t i = 0; i < n; i++)
        dst[i] = c;
    return dst;
}

/* --------------------------------------------------------------- numbers --- */

/* They have only ASCII characters, so the same text in bytes has its end at the same place. */
static char *number_text(const wchar_t *s, size_t *blanks)
{
    size_t n = 0;
    char *text;

    *blanks = 0;
    while (iswspace((wint_t)s[*blanks]))
        ++*blanks;
    s += *blanks;
    while (s[n] > ' ' && s[n] < 0x7f)
        n++;
    text = malloc(n + 1);
    for (size_t i = 0; text && i < n; i++)
        text[i] = (char)s[i];
    if (text)
        text[n] = '\0';
    return text;
}

#define NUMBER(type, convert)                                                \
    {                                                                        \
        size_t blanks;                                                       \
        char *text = number_text(s, &blanks), *text_end = text;              \
        type value = text ? convert : 0;                                     \
                                                                             \
        if (end)                                                             \
            *end = (wchar_t *)s + (text_end == text ? 0 : blanks + (size_t)(text_end - text)); \
        free(text);                                                          \
        return value;                                                        \
    }

long wcstol(const wchar_t *s, wchar_t **end, int base)
NUMBER(long, strtol(text, &text_end, base))

unsigned long wcstoul(const wchar_t *s, wchar_t **end, int base)
NUMBER(unsigned long, strtoul(text, &text_end, base))

long long wcstoll(const wchar_t *s, wchar_t **end, int base)
NUMBER(long long, strtoll(text, &text_end, base))

unsigned long long wcstoull(const wchar_t *s, wchar_t **end, int base)
NUMBER(unsigned long long, strtoull(text, &text_end, base))

double wcstod(const wchar_t *s, wchar_t **end)
NUMBER(double, strtod(text, &text_end))
