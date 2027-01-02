/*
 * text.c - strings of bytes, strings of wide characters, and the way from one to the other.
 */
#include "common.h"
#include <limits.h>
#include <locale.h>
#include <strings.h>
#include <wchar.h>

#define BYTES(X) X(mempcpy) X(stpcpy) X(stpncpy) X(memccpy) X(memrchr) X(memmem) X(strchrnul) \
    X(strverscmp) X(ffsl)
#define WIDE(X) X(mbrtowc) X(wcrtomb) X(mbsrtowcs) X(wcsrtombs) X(mbstowcs) X(mbtowc)         \
    X(wcscmp) X(wcsncmp) X(wcschr) X(wcsrchr) X(wcsstr) X(wcsspn) X(wcscspn) X(wcspbrk)       \
    X(wcstok) X(wcsncpy) X(wcsncat) X(wcslen) X(wcstol) X(wcstod) X(wmemcmp) X(wmemchr)       \
    X(swprintf)
#define DECLARE(name) FR(name);
BYTES(DECLARE)
WIDE(DECLARE)
extern char *fr_strcasestr(const char *, const char *);

static int sign(int n)
{
    return (n > 0) - (n < 0);
}

/* Few different characters, so that much is found. */
static void any_text(char *to, const char *from, size_t max)
{
    size_t kinds = strlen(from);

    for (size_t n = random_below(max); n; n--)
        *to++ = from[random_below(kinds)];
    *to = '\0';
}

static void widen(wchar_t *to, const char *from)
{
    while ((*to++ = (unsigned char)*from++))
        ;
}

static void bytes(void)
{
    char a[40], b[40], x[64], y[64];
    size_t n = random_below(24);
    void *p, *q;

    any_text(a, "abAB", 24);
    any_text(b, "abA", 4);
    CHECK(fr_strcasestr(a, b) == strcasestr(a, b), "strcasestr(%s, %s)", a, b);
    CHECK(fr_memmem(a, strlen(a), b, strlen(b)) == memmem(a, strlen(a), b, strlen(b)),
          "memmem(%s, %s)", a, b);
    CHECK(fr_strchrnul(a, 'b') == strchrnul(a, 'b'), "strchrnul(%s)", a);
    CHECK(fr_memrchr(a, 'b', strlen(a)) == memrchr(a, 'b', strlen(a)), "memrchr(%s)", a);
    memset(x, 1, sizeof(x));
    memset(y, 1, sizeof(y));
    p = stpncpy(x, a, n);
    q = fr_stpncpy(y, a, n);
    CHECK((char *)p - x == (char *)q - y && !memcmp(x, y, sizeof(x)), "stpncpy(%s, %zu)", a, n);
    p = memccpy(x, a, 'B', strlen(a));
    q = fr_memccpy(y, a, 'B', strlen(a));
    CHECK(!p == !q && (!p || (char *)p - x == (char *)q - y) && !memcmp(x, y, sizeof(x)),
          "memccpy(%s)", a);
    CHECK(fr_stpcpy(y, a) == y + strlen(a) && !strcmp(a, y), "stpcpy(%s)", a);
    any_text(a, "0019a.", 8);
    any_text(b, "0019a.", 8);
    if (random_below(2))
        memcpy(b, a, strlen(a) < strlen(b) ? strlen(a) : strlen(b));
    CHECK(sign(fr_strverscmp(a, b)) == sign(strverscmp(a, b)), "strverscmp(%s, %s) is %d, and not %d",
          a, b, fr_strverscmp(a, b), strverscmp(a, b));
}

static void wide(void)
{
    char a[40], b[40];
    wchar_t x[40], y[40], to_x[90], to_y[90], *end_x, *end_y;
    size_t n = random_below(30);

    any_text(a, "abcd", 24);
    any_text(b, "abc", 4);
    widen(x, a);
    widen(y, b);
#define SAME(call) CHECK(fr_##call == call, #call " of %s and %s", a, b)
    SAME(wcschr(x, L'c'));
    SAME(wcsrchr(x, L'c'));
    SAME(wcsstr(x, y));
    SAME(wcsspn(x, y));
    SAME(wcscspn(x, y));
    SAME(wcspbrk(x, y));
    SAME(wcslen(x));
    SAME(wmemchr(x, L'd', wcslen(x)));
    CHECK(sign(fr_wcscmp(x, y)) == sign(wcscmp(x, y)), "wcscmp(%s, %s)", a, b);
    CHECK(sign(fr_wcsncmp(x, y, n)) == sign(wcsncmp(x, y, n)), "wcsncmp(%s, %s, %zu)", a, b, n);
    wmemset(to_x, 1, COUNT(to_x));
    wmemset(to_y, 1, COUNT(to_y));
    wcsncpy(to_x, x, n);
    fr_wcsncpy(to_y, x, n);
    CHECK(!memcmp(to_x, to_y, sizeof(to_x)), "wcsncpy(%s, %zu)", a, n);
    wcscpy(to_x, x);
    wcscpy(to_y, x);
    CHECK(!wcscmp(wcsncat(to_x, y, n), fr_wcsncat(to_y, y, n)), "wcsncat(%s, %s)", a, b);
    wcscpy(to_x, x);
    wcscpy(to_y, x);
    for (wchar_t *word_x = wcstok(to_x, L"ab", &end_x), *word_y = fr_wcstok(to_y, L"ab", &end_y);;
         word_x = wcstok(NULL, L"ab", &end_x), word_y = fr_wcstok(NULL, L"ab", &end_y)) {
        CHECK(!word_x == !word_y && (!word_x || word_x - to_x == word_y - to_y), "wcstok(%s)", a);
        if (!word_x || !word_y)
            break;
    }
    any_text(a, " -012x.e", 9);
    widen(x, a);
    CHECK(fr_wcstol(x, &end_y, 0) == wcstol(x, &end_x, 0) && end_x == end_y, "wcstol(%s)", a);
    CHECK(fr_wcstod(x, &end_y) == wcstod(x, &end_x) && end_x == end_y, "wcstod(%s)", a);
}

/* ----------------------------------------------------------------- UTF-8 --- */

/* Characters, pieces of them, and bytes that are in none. Not surrogates, and not those above
 * U+10FFFF: glibc takes them for characters, or for the start of some.
 * It also finds out one byte later that E0 80 is wrong. */
static size_t any_utf8(char *to)
{
    static const char *const pieces[] = {
        "a", "\xc3\xa4", "\xe2\x82\xac", "\xf0\x9f\x98\x80", "\xc3", "\xe2\x82", "\xf0\x9f\x98",
        "\x80", "\xc0\x80", "\xff",
        "\xf4\x8f\xbf\xbf", "\xef\xbf\xbf", "\xdf\xbf",
    };
    size_t good = random_below(2) ? 4 : COUNT(pieces);

    *to = '\0';
    for (size_t n = random_below(6); n; n--)
        strcat(to, pieces[random_below(good)]);
    return strlen(to);
}

static const char *shown(const char *text)
{
    static char hex[200];
    int n = 0;

    hex[0] = '\0';
    for (; *text; text++)
        n += sprintf(hex + n, "%02x ", (unsigned char)*text);
    return hex;
}

static void utf8(void)
{
    /* The states of the two libraries have other sizes. */
    union { mbstate_t state; char room[64]; } a = { 0 }, b = { 0 };
    char text[64], back_x[64], back_y[64];
    const char *from_x = text, *from_y = text;
    wchar_t x[64], y[64];
    const wchar_t *wide_x = x, *wide_y = x;
    size_t size = any_utf8(text), max = random_below(12), at = 0, n, m;
    wchar_t c = (wchar_t)random_below(0x110000), cx = 0, cy = 0;

    /* In pieces, as they come from a file. */
    while (at < size) {
        size_t piece = 1 + random_below(4);

        if (piece > size - at)
            piece = size - at;
        n = mbrtowc(&cx, text + at, piece, &a.state);
        m = fr_mbrtowc(&cy, text + at, piece, &b.state);
        CHECK(n == m && cx == cy, "mbrtowc(%s) is %zd, and not %zd", shown(text), m, n);
        if (n != m || n == (size_t)-1)
            break;
        at += n == (size_t)-2 ? piece : n;
    }
    memset(x, 0, sizeof(x));
    memset(y, 0, sizeof(y));
    memset(&a, 0, sizeof(a));
    memset(&b, 0, sizeof(b));
    n = mbsrtowcs(x, &from_x, max, &a.state);
    m = fr_mbsrtowcs(y, &from_y, max, &b.state);
    /* After an error glibc says where it noticed, and we where the wrong character starts. */
    CHECK(n == m && (n == (size_t)-1 || (from_x == from_y && !memcmp(x, y, sizeof(x)))),
          "mbsrtowcs(%s, %zu) is %zd up to %zd, and not %zd up to %zd", shown(text), max, m,
          from_y ? from_y - text : -1, n, from_x ? from_x - text : -1);
    CHECK(mbstowcs(NULL, text, 0) == fr_mbstowcs(NULL, text, 0), "mbstowcs(%s)", shown(text));
    CHECK(mbtowc(&cx, text, max + 1) == fr_mbtowc(&cy, text, max + 1), "mbtowc(%s, %zu)",
          shown(text), max + 1);
    mbtowc(NULL, NULL, 0);

    if (n != (size_t)-1) {
        memset(back_x, 1, sizeof(back_x));
        memset(back_y, 1, sizeof(back_y));
        x[n] = 0;
        n = wcsrtombs(back_x, &wide_x, max, NULL);
        m = fr_wcsrtombs(back_y, &wide_y, max, NULL);
        CHECK(n == m && wide_x == wide_y && !memcmp(back_x, back_y, n), "wcsrtombs()");
    }
    if (c >= 0xd800 && c < 0xe000)
        c = L'x';
    n = wcrtomb(back_x, c, NULL);
    m = fr_wcrtomb(back_y, c, NULL);
    CHECK(n == m && (n == (size_t)-1 || !memcmp(back_x, back_y, n)), "wcrtomb(%#x)", (unsigned)c);
    n = (size_t)swprintf(x, max + 1, L"%d-%s-\u20ac", (int)max, "\xc3\xa4");
    m = (size_t)fr_swprintf(y, max + 1, L"%d-%s-\u20ac", (int)max, "\xc3\xa4");
    CHECK(n == m && ((int)n < 0 || !wcscmp(x, y)), "swprintf() is %zd, and not %zd", m, n);
}

int main(int argc, char **argv)
{
    long rounds = start(argc, argv);

    if (!setlocale(LC_ALL, "C.UTF-8")) {
        puts("this machine has no C.UTF-8");
        return 77;
    }
    for (long i = 0; i < rounds; i++) {
        bytes();
        wide();
        utf8();
    }
    return finish();
}
