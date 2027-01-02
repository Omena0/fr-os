/*
 * multibyte.c - between UTF-8 and wide characters. See wchar.h.
 */
#include <errno.h>
#include <limits.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <utf8.h>
#include <wchar.h>

#define INVALID    ((size_t)-1)
#define INCOMPLETE ((size_t)-2)

/* Whether the bytes can become a character when more of them come. */
static bool can_go_on(const unsigned char *bytes, unsigned count)
{
    unsigned char first = bytes[0], second = bytes[1];

    if (first < 0xC2 || first > 0xF4 || count >= (unsigned)utf8_seqlen(first))
        return false;
    for (unsigned i = 1; i < count; i++)
        if ((bytes[i] & 0xC0) != 0x80)
            return false;
    /* These would be too small, a surrogate, or too large. */
    return count < 2 || !((first == 0xE0 && second < 0xA0) || (first == 0xED && second > 0x9F) ||
                          (first == 0xF0 && second < 0x90) || (first == 0xF4 && second > 0x8F));
}

size_t mbrtowc(wchar_t *to, const char *s, size_t n, mbstate_t *state)
{
    static __thread mbstate_t own;
    size_t used = 0;

    if (!state)
        state = &own;
    if (!s)
        return mbrtowc(NULL, "", 1, state);
    while (used < n) {
        const uint8_t *from = state->bytes;
        size_t left;
        uint32_t c;

        state->bytes[state->count++] = (unsigned char)s[used++];
        left = state->count;
        c = utf8_decode(&from, &left);
        if (c != (uint32_t)-1) {
            state->count = 0;
            if (to)
                *to = (wchar_t)c;
            return c ? used : 0;
        }
        if (!can_go_on(state->bytes, state->count)) {
            state->count = 0;
            errno = EILSEQ;
            return INVALID;
        }
    }
    return INCOMPLETE;
}

size_t wcrtomb(char *to, wchar_t c, mbstate_t *state)
{
    size_t n;

    if (state)
        state->count = 0;
    if (!to)
        return 1;
    n = (c & ~0x7ff) == 0xD800 ? 0 : utf8_encode((uint32_t)c, (uint8_t *)to);
    if (n)
        return n;
    errno = EILSEQ;
    return INVALID;
}

size_t mbrlen(const char *s, size_t n, mbstate_t *state)
{
    static __thread mbstate_t own;

    return mbrtowc(NULL, s, n, state ? state : &own);
}

int mbsinit(const mbstate_t *state)
{
    return !state || !state->count;
}

wint_t btowc(int c)
{
    return c >= 0 && c < 0x80 ? (wint_t)c : WEOF;
}

int wctob(wint_t c)
{
    return c < 0x80 ? (int)c : EOF;
}

size_t mbsnrtowcs(wchar_t *to, const char **from, size_t bytes, size_t n, mbstate_t *state)
{
    static __thread mbstate_t own;
    const char *s = *from;
    size_t count = 0;

    if (!state)
        state = &own;
    while ((!to || count < n) && bytes) {
        wchar_t c;
        size_t used = mbrtowc(&c, s, bytes, state);

        if (used == INVALID) {
            if (to)
                *from = s;
            return INVALID;
        }
        if (used == INCOMPLETE) {
            s += bytes;
            break;
        }
        if (to)
            to[count] = c;
        if (!c) {
            if (to)
                *from = NULL;
            return count;
        }
        s += used;
        bytes -= used;
        count++;
    }
    if (to)
        *from = s;
    return count;
}

size_t mbsrtowcs(wchar_t *to, const char **from, size_t n, mbstate_t *state)
{
    return mbsnrtowcs(to, from, SIZE_MAX, n, state);
}

size_t wcsnrtombs(char *to, const wchar_t **from, size_t count, size_t n, mbstate_t *state)
{
    const wchar_t *s = *from;
    size_t written = 0;

    for (; count; s++, count--) {
        char bytes[MB_LEN_MAX];
        size_t length = wcrtomb(bytes, *s, state);

        if (length == INVALID) {
            if (to)
                *from = s;
            return INVALID;
        }
        if (to && written + length > n)
            break;
        if (to)
            memcpy(to + written, bytes, length);
        if (!*s) {
            if (to)
                *from = NULL;
            return written;
        }
        written += length;
    }
    if (to)
        *from = s;
    return written;
}

size_t wcsrtombs(char *to, const wchar_t **from, size_t n, mbstate_t *state)
{
    return wcsnrtombs(to, from, SIZE_MAX, n, state);
}

/* ------------------------------------------------- without a state: stdlib.h --- */

int mbtowc(wchar_t *to, const char *s, size_t n)
{
    mbstate_t state = { 0 };
    size_t used;

    if (!s)
        return 0;               /* there is no state to go back from */
    used = mbrtowc(to, s, n, &state);
    return used == INCOMPLETE ? -1 : (int)used;
}

int mblen(const char *s, size_t n)
{
    return mbtowc(NULL, s, n);
}

int wctomb(char *to, wchar_t c)
{
    return to ? (int)wcrtomb(to, c, NULL) : 0;
}

size_t mbstowcs(wchar_t *to, const char *from, size_t n)
{
    mbstate_t state = { 0 };

    return mbsrtowcs(to, &from, n, &state);
}

size_t wcstombs(char *to, const wchar_t *from, size_t n)
{
    return wcsrtombs(to, &from, n, NULL);
}
