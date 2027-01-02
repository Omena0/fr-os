/*
 * scanf.c - formatted input.
 *
 * A text is read as a stream too. Input is looked at one byte ahead, and no more, so what does
 * not belong to a value is still there for the next call.
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "stdio_impl.h"

enum size { CHAR, SHORT, INT, LONG, LONG_DOUBLE };

struct scan {
    FILE *from;
    size_t count;               /* bytes that were taken */
    size_t width;               /* of the field: how many bytes it can still have */
};

/* The text of a value, in `small` as long as it fits. */
struct token {
    char *text;
    size_t length, room;
    char small[128];
};

/* The next byte of the field, or EOF at its end. */
static int next(struct scan *s)
{
    int c = s->width ? fgetc(s->from) : EOF;

    if (c != EOF) {
        s->width--;
        s->count++;
    }
    return c;
}

static void back(struct scan *s, int c)
{
    if (c == EOF)
        return;
    ungetc(c, s->from);
    s->count--;
    s->width++;
}

static void skip_blanks(struct scan *s)
{
    int c;

    s->width = SIZE_MAX;
    while (isspace(c = next(s)))
        ;
    back(s, c);
}

static bool add(struct token *t, int c)
{
    if (t->length + 1 >= t->room) {
        char *more = realloc(t->text == t->small ? NULL : t->text, 2 * t->room);

        if (!more)
            return false;
        if (t->text == t->small)
            memcpy(more, t->small, t->length);
        t->text = more;
        t->room *= 2;
    }
    t->text[t->length++] = (char)c;
    t->text[t->length] = '\0';
    return true;
}

/* Take the next byte if it is one of these. */
static bool take(struct scan *s, struct token *t, const char *any_of)
{
    int c = next(s);

    if (c != EOF && c && strchr(any_of, c))
        return add(t, c);
    back(s, c);
    return false;
}

static const char digits[] = "0123456789abcdefABCDEF";

/* The longest text that can be an integer. */
static void take_integer(struct scan *s, struct token *t, int *base)
{
    char allowed[sizeof(digits)];

    take(s, t, "+-");
    if ((*base == 0 || *base == 16) && take(s, t, "0")) {
        if (take(s, t, "xX"))
            *base = 16;
        else if (!*base)
            *base = 8;
    }
    if (!*base)
        *base = 10;
    strlcpy(allowed, digits, *base == 16 ? sizeof(digits) : (size_t)*base + 1);
    while (take(s, t, allowed))
        ;
}

static bool take_word(struct scan *s, struct token *t, const char *word)
{
    for (; *word; word++) {
        char both[] = { *word, (char)toupper((unsigned char)*word), '\0' };

        if (!take(s, t, both))
            return false;
    }
    return true;
}

static bool take_float(struct scan *s, struct token *t)
{
    bool hexadecimal = false;
    size_t start, digits_at;

    take(s, t, "+-");
    start = t->length;
    if (take_word(s, t, "inf")) {
        size_t length = t->length;

        return take_word(s, t, "inity") || t->length == length;
    }
    if (t->length > start)
        return false;
    if (take_word(s, t, "nan"))
        return true;
    if (t->length > start)
        return false;
    if (take(s, t, "0"))
        hexadecimal = take(s, t, "xX");
    digits_at = hexadecimal ? t->length : start;
    while (take(s, t, hexadecimal ? digits : "0123456789"))
        ;
    if (take(s, t, "."))
        digits_at++;
    while (take(s, t, hexadecimal ? digits : "0123456789"))
        ;
    if (t->length <= digits_at)
        return false;
    if (take(s, t, hexadecimal ? "pP" : "eE")) {
        size_t at;

        take(s, t, "+-");
        for (at = t->length; take(s, t, "0123456789");)
            ;
        return t->length > at;
    }
    return true;
}

static void store_integer(void *to, enum size size, uint64_t value)
{
    switch (size) {
    case CHAR:  *(uint8_t *)to = (uint8_t)value; break;
    case SHORT: *(uint16_t *)to = (uint16_t)value; break;
    case INT:   *(uint32_t *)to = (uint32_t)value; break;
    default:    *(uint64_t *)to = value; break;
    }
}

/* The characters of %[...]. Returns what follows it, or NULL if it has no end. */
static const char *read_set(const char *f, bool set[256])
{
    bool inverted = *f == '^', value = !inverted;

    memset(set, inverted, 256);
    f += inverted;
    for (const char *start = f; *f && (*f != ']' || f == start); f++) {
        unsigned char c = (unsigned char)*f;

        if (*f == '-' && f > start && f[1] && f[1] != ']') {
            for (int i = (unsigned char)f[-1]; i <= (unsigned char)f[1]; i++)
                set[i] = value;
            f++;
        } else {
            set[c] = value;
        }
    }
    return *f ? f + 1 : NULL;
}

static enum size read_size(const char **f)
{
    enum size size = INT;

    for (;; ++*f) {
        switch (**f) {
        case 'h': size = size == SHORT ? CHAR : SHORT; break;
        case 'l':
        case 'q':
        case 'j':
        case 'z':
        case 't': size = LONG; break;
        case 'L': size = LONG_DOUBLE; break;
        default:  return size;
        }
    }
}

/* Text into memory of the caller, or with `allocate` into new memory. Returns false if it has no
 * characters, or there is no memory. */
static bool take_text(struct scan *s, struct token *t, char conversion, const bool set[256],
                      bool allocate, void *to)
{
    size_t length = 0;
    char *out = to;
    int c;

    while ((c = next(s)) != EOF) {
        if (conversion == 's' ? isspace(c) : conversion == '[' && !set[c]) {
            back(s, c);
            break;
        }
        if (allocate) {
            if (!add(t, c))
                return false;
        } else if (out) {
            out[length] = (char)c;
        }
        length++;
    }
    if (!length || (conversion == 'c' && s->width))
        return false;
    if (allocate) {
        out = malloc(length + 1);
        if (!out)
            return false;
        memcpy(out, t->text, length);
        *(char **)to = out;
    }
    if (out && (conversion != 'c' || allocate))
        out[length] = '\0';
    return true;
}

int vfscanf(FILE *stream, const char *format, va_list ap)
{
    WITH_LOCK(&stream->lock);
    struct scan s = { .from = stream };
    int stored = 0;

    for (const char *f = format; *f;) {
        bool suppress, allocate, ok = false, set[256], is_signed = false;
        struct token t = { .text = t.small, .room = sizeof(t.small) };
        enum size size;
        size_t width = 0;
        char conversion;
        void *to = NULL;
        int base = 10, c;

        if (isspace((unsigned char)*f)) {
            skip_blanks(&s);
            f++;
            continue;
        }
        if (*f != '%' || f[1] == '%') {
            if (*f == '%') {
                skip_blanks(&s);
                f++;
            }
            s.width = 1;
            c = next(&s);
            if (c != (unsigned char)*f++) {
                back(&s, c);
                return c == EOF && !stored ? EOF : stored;
            }
            continue;
        }
        f++;
        suppress = *f == '*';
        f += suppress;
        while (isdigit((unsigned char)*f))
            width = width * 10 + (size_t)(*f++ - '0');
        allocate = *f == 'm';
        f += allocate;
        size = read_size(&f);
        conversion = *f ? *f++ : '\0';
        if (conversion == '[') {
            f = read_set(f, set);
            if (!f)
                return stored;
        }
        if (!suppress && conversion && strchr("diouxXpaefgAEFGsc[n", conversion))
            to = va_arg(ap, void *);
        if (conversion == 'n') {
            if (to)
                store_integer(to, size, s.count);
            continue;
        }
        if (!strchr("c[", conversion))
            skip_blanks(&s);
        /* Nothing more at all is another failure than something that does not fit. */
        s.width = 1;
        c = next(&s);
        if (c == EOF)
            return stored ? stored : EOF;
        back(&s, c);
        s.width = width ? width : conversion == 'c' ? 1 : SIZE_MAX;

        switch (conversion) {
        case 'd': is_signed = true; break;
        case 'i': is_signed = true; base = 0; break;
        case 'u': break;
        case 'o': base = 8; break;
        case 'p': size = LONG; base = 16; break;
        case 'x':
        case 'X': base = 16; break;
        case 'a': case 'e': case 'f': case 'g':
        case 'A': case 'E': case 'F': case 'G':
            ok = take_float(&s, &t);
            if (!ok || !to)
                break;
            if (size == LONG_DOUBLE)
                *(long double *)to = strtold(t.text, NULL);
            else if (size == LONG)
                *(double *)to = strtod(t.text, NULL);
            else
                *(float *)to = strtof(t.text, NULL);
            break;
        case 's':
        case 'c':
        case '[':
            ok = take_text(&s, &t, conversion, set, allocate && to, to);
            break;
        default:
            return stored;
        }
        if (strchr("diouxXp", conversion)) {
            char *end;
            uint64_t value;

            take_integer(&s, &t, &base);
            value = is_signed ? (uint64_t)strtoll(t.length ? t.text : "", &end, base)
                              : strtoull(t.length ? t.text : "", &end, base);
            /* All of it has to be a number: after 0x at least one digit is needed. */
            ok = t.length && !*end;
            if (ok && to)
                store_integer(to, size, value);
        }
        if (t.text != t.small)
            free(t.text);
        if (!ok)            /* %3c without three of them is the end of the input */
            return stored || conversion != 'c' ? stored : EOF;
        stored += !suppress;
    }
    return stored;
}

int vsscanf(const char *text, const char *format, va_list ap)
{
    /* All of it is in the buffer already, and the file behind that is empty. */
    struct _IO_FILE stream = {
        .fd = -1, .flags = FREAD, .mode = _IOFBF, .ungot = -1,
        .buf = (unsigned char *)text, .rend = strlen(text), .bufsize = 1,
    };

    return vfscanf(&stream, format, ap);
}

int vscanf(const char *format, va_list ap)
{
    return vfscanf(stdin, format, ap);
}

int sscanf(const char *text, const char *format, ...)
{
    va_list ap;
    int n;

    va_start(ap, format);
    n = vsscanf(text, format, ap);
    va_end(ap);
    return n;
}

int fscanf(FILE *stream, const char *format, ...)
{
    va_list ap;
    int n;

    va_start(ap, format);
    n = vfscanf(stream, format, ap);
    va_end(ap);
    return n;
}

int scanf(const char *format, ...)
{
    va_list ap;
    int n;

    va_start(ap, format);
    n = vfscanf(stdin, format, ap);
    va_end(ap);
    return n;
}
