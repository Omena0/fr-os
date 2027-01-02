/*
 * wide_stdio.c - wide characters to and from streams, which have UTF-8.
 */
#include <errno.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>
#include "stdio_impl.h"

wint_t fgetwc(FILE *stream)
{
    mbstate_t state = { 0 };
    wchar_t wide;

    for (;;) {
        int c = fgetc(stream);
        char byte = (char)c;
        size_t n;

        if (c == EOF) {
            if (state.count) {
                errno = EILSEQ;
                stream->err = 1;
            }
            return WEOF;
        }
        n = mbrtowc(&wide, &byte, 1, &state);
        if (n == (size_t)-1) {
            stream->err = 1;
            return WEOF;
        }
        if (n != (size_t)-2)
            return (wint_t)wide;
    }
}

wint_t getwc(FILE *stream)
{
    return fgetwc(stream);
}

wint_t getwchar(void)
{
    return fgetwc(stdin);
}

/* The bytes go back to where they were read from, if they are still in the buffer. */
wint_t ungetwc(wint_t c, FILE *stream)
{
    char bytes[MB_LEN_MAX];
    size_t n = c == WEOF ? (size_t)-1 : wcrtomb(bytes, (wchar_t)c, NULL);

    if (n == (size_t)-1)
        return WEOF;
    if (n == 1)
        return ungetc(bytes[0], stream) == EOF ? WEOF : c;
    if (stream->ungot >= 0 || stream->rpos < n)
        return WEOF;
    stream->rpos -= n;
    memcpy(stream->buf + stream->rpos, bytes, n);
    stream->eof = 0;
    return c;
}

wint_t fputwc(wchar_t c, FILE *stream)
{
    char bytes[MB_LEN_MAX];
    size_t n = wcrtomb(bytes, c, NULL);

    return n == (size_t)-1 || fwrite(bytes, 1, n, stream) != n ? WEOF : (wint_t)c;
}

wint_t putwc(wchar_t c, FILE *stream)
{
    return fputwc(c, stream);
}

wint_t putwchar(wchar_t c)
{
    return fputwc(c, stdout);
}

wchar_t *fgetws(wchar_t *s, int n, FILE *stream)
{
    int count = 0;
    wint_t c = 0;

    while (count < n - 1 && c != '\n' && (c = fgetwc(stream)) != WEOF)
        s[count++] = (wchar_t)c;
    if (!count)
        return NULL;
    s[count] = 0;
    return s;
}

int fputws(const wchar_t *s, FILE *stream)
{
    for (; *s; s++)
        if (fputwc(*s, stream) == WEOF)
            return -1;
    return 0;
}

int fwide(FILE *stream, int mode)
{
    (void)stream;
    return mode;
}

/* ---------------------------------------------------------------- printf --- */

static char *to_bytes(const wchar_t *s)
{
    size_t n = wcstombs(NULL, s, 0);
    char *text = n == (size_t)-1 ? NULL : malloc(n + 1);

    if (text)
        wcstombs(text, s, n + 1);
    return text;
}

int vswprintf(wchar_t *s, size_t n, const wchar_t *format, va_list ap)
{
    char *bytes = to_bytes(format), *text = NULL;
    size_t length = (size_t)-1;

    if (bytes && vasprintf(&text, bytes, ap) >= 0)
        length = mbstowcs(NULL, text, 0);
    if (length != (size_t)-1 && length < n) {
        mbstowcs(s, text, n);
    } else {
        if (n)
            s[0] = 0;
        if (length != (size_t)-1)
            errno = EOVERFLOW;
        length = (size_t)-1;
    }
    free(text);
    free(bytes);
    return (int)length;
}

int vfwprintf(FILE *stream, const wchar_t *format, va_list ap)
{
    char *bytes = to_bytes(format);
    int n = bytes ? vfprintf(stream, bytes, ap) : -1;

    free(bytes);
    return n;
}

int vwprintf(const wchar_t *format, va_list ap)
{
    return vfwprintf(stdout, format, ap);
}

int swprintf(wchar_t *s, size_t n, const wchar_t *format, ...)
{
    va_list ap;
    int count;

    va_start(ap, format);
    count = vswprintf(s, n, format, ap);
    va_end(ap);
    return count;
}

int fwprintf(FILE *stream, const wchar_t *format, ...)
{
    va_list ap;
    int count;

    va_start(ap, format);
    count = vfwprintf(stream, format, ap);
    va_end(ap);
    return count;
}

int wprintf(const wchar_t *format, ...)
{
    va_list ap;
    int count;

    va_start(ap, format);
    count = vfwprintf(stdout, format, ap);
    va_end(ap);
    return count;
}

size_t wcsftime(wchar_t *s, size_t max, const wchar_t *format, const struct tm *tm)
{
    char *bytes = to_bytes(format), *text = malloc(max * MB_LEN_MAX);
    size_t n = 0;

    if (bytes && text && strftime(text, max * MB_LEN_MAX, bytes, tm))
        n = mbstowcs(s, text, max);
    free(text);
    free(bytes);
    return n < max ? n : 0;
}
