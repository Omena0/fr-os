/*
 * strtod.c - floating-point numbers from text.
 *
 * The result is the closest number there is, and of two the even one. The text is a fraction of
 * two large integers, of which as many bits are computed as the number can have, and then it is
 * known what is left. Short numbers, which are most of them, take a faster way.
 */
#include <ctype.h>
#include <errno.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "format_impl.h"

#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

/* A kind of number. */
struct format {
    int bits;                   /* of the mantissa, all of them */
    int min, max;               /* exponents of two, of numbers with all bits */
    int digits;                 /* those after these cannot change the result */
    int decimal_max;            /* larger powers of ten are infinite, or 0 */
};

static const struct format float_format = { 24, -126, 127, 130, 60 };
static const struct format double_format = { 53, -1022, 1023, 780, 345 };
static const struct format long_format = { 64, -16382, 16383, 11600, 4990 };

/* A number before rounding: 1.xxx * 2^exponent, and what follows the 64 bits. */
struct exact {
    uint64_t mantissa;          /* the highest bit is set, or it is zero */
    int exponent;
    enum { NOTHING, LESS, HALF, MORE } rest;
};

/* ------------------------------------------------------------ rounding --- */

/* Whether it is below the numbers with all bits. One that only rounding with all of its bits
 * brings up there is not. */
static bool is_tiny(const struct format *f, const struct exact *x)
{
    bool rounds_up = f->bits == 64 ? x->mantissa == ~0ull && x->rest >= HALF
                                   : x->mantissa >> (63 - f->bits) == (2ull << f->bits) - 1;

    return x->exponent < f->min - rounds_up;
}

/* Returns the mantissa, as an integer that has up to all bits of the format. A smaller one
 * belongs to a number that is smaller than the format has in full precision. */
static uint64_t round_mantissa(const struct format *f, struct exact *x)
{
    int drop = 64 - f->bits + MAX(f->min - x->exponent, 0);
    uint64_t kept, cut, half;
    bool up, inexact;

    if (drop > 64) {
        kept = 0;
        up = false;
        inexact = x->mantissa || x->rest;
    } else if (!drop) {
        kept = x->mantissa;
        up = x->rest == MORE || (x->rest == HALF && (kept & 1));
        inexact = x->rest;
    } else {
        kept = drop == 64 ? 0 : x->mantissa >> drop;
        cut = drop == 64 ? x->mantissa : x->mantissa & ((1ull << drop) - 1);
        half = 1ull << (drop - 1);
        up = cut > half || (cut == half && (x->rest || (kept & 1)));
        inexact = cut || x->rest;
    }
    if (inexact && is_tiny(f, x))
        errno = ERANGE;
    return kept + up;
}

static long double make_long(struct exact *x)
{
    union long_double_bits bits = { .value = 0 };
    uint64_t mantissa = round_mantissa(&long_format, x);

    if (x->exponent >= long_format.min && !mantissa) {
        mantissa = 1ull << 63;      /* rounding went over the last bit */
        x->exponent++;
    }
    bits.mantissa = mantissa;
    if (x->exponent >= long_format.min)
        bits.exponent = (uint16_t)(x->exponent + 16383);
    else
        bits.exponent = mantissa >> 63;
    return bits.value;
}

static long double make(const struct format *f, struct exact *x)
{
    uint64_t mantissa, exponent;

    if (!x->mantissa)
        return 0;
    if (x->exponent > f->max)
        goto overflow;
    if (f == &long_format) {
        long double value = make_long(x);

        if (x->exponent > f->max)
            goto overflow;
        return value;
    }
    mantissa = round_mantissa(f, x);
    /* The highest bit is added to the exponent, which then is right in every case. */
    exponent = x->exponent < f->min ? 0 : (uint64_t)(x->exponent + f->max - 1);
    mantissa += exponent << (f->bits - 1);
    if (mantissa >> (f->bits - 1) > (uint64_t)(2 * f->max))
        goto overflow;
    if (f == &double_format) {
        union { uint64_t bits; double value; } u = { mantissa };

        return u.value;
    } else {
        union { uint32_t bits; float value; } u = { (uint32_t)mantissa };

        return u.value;
    }

overflow:
    errno = ERANGE;
    return __builtin_infl();
}

/* ------------------------------------------------------ large integers --- */

struct big {
    uint32_t *words;            /* the lowest first */
    int count;
};

static void multiply_add(struct big *b, uint32_t by, uint32_t plus)
{
    uint64_t carry = plus;

    for (int i = 0; i < b->count; i++) {
        carry += (uint64_t)b->words[i] * by;
        b->words[i] = (uint32_t)carry;
        carry >>= 32;
    }
    if (carry)
        b->words[b->count++] = (uint32_t)carry;
}

static void multiply_power_of_ten(struct big *b, int power)
{
    for (; power >= 9; power -= 9)
        multiply_add(b, 1000000000, 0);
    for (; power > 0; power--)
        multiply_add(b, 10, 0);
}

static int bit_length(const struct big *b)
{
    return 32 * b->count - __builtin_clz(b->words[b->count - 1]);
}

static void shift_left(struct big *b, int bits)
{
    int words = bits / 32;

    bits %= 32;
    if (bits)
        multiply_add(b, 1u << bits, 0);
    if (words) {
        memmove(b->words + words, b->words, (size_t)b->count * sizeof(*b->words));
        memset(b->words, 0, (size_t)words * sizeof(*b->words));
        b->count += words;
    }
}

static int compare(const struct big *a, const struct big *b)
{
    if (a->count != b->count)
        return a->count < b->count ? -1 : 1;
    for (int i = a->count - 1; i >= 0; i--)
        if (a->words[i] != b->words[i])
            return a->words[i] < b->words[i] ? -1 : 1;
    return 0;
}

static void subtract(struct big *a, const struct big *b)
{
    uint64_t borrow = 0;

    for (int i = 0; i < a->count; i++) {
        uint64_t n = (uint64_t)a->words[i] - (i < b->count ? b->words[i] : 0) - borrow;

        a->words[i] = (uint32_t)n;
        borrow = n >> 63;
    }
    while (a->count && !a->words[a->count - 1])
        a->count--;
}

/* a / b, of which neither is zero. Changes both. */
static struct exact divide(struct big *a, struct big *b)
{
    struct exact x = { 0, bit_length(a) - bit_length(b), NOTHING };
    int order;

    if (x.exponent > 0)
        shift_left(b, x.exponent);
    else if (x.exponent < 0)
        shift_left(a, -x.exponent);
    if (compare(a, b) < 0) {
        shift_left(a, 1);
        x.exponent--;
    }
    for (int i = 0; i < 64; i++) {
        x.mantissa <<= 1;
        if (compare(a, b) >= 0) {
            subtract(a, b);
            x.mantissa |= 1;
        }
        if (!a->count) {
            x.mantissa <<= 63 - i;
            return x;
        }
        shift_left(a, 1);
    }
    /* `a` was shifted once more, and so it is the next bit that is compared. */
    order = compare(a, b);
    x.rest = order < 0 ? LESS : order ? MORE : HALF;
    return x;
}

/* ------------------------------------------------------------- reading --- */

/* The exponent after e or p, if there is one. It is limited, and not an error, if it is large. */
static long read_exponent(const char **s)
{
    const char *p = *s + 1;
    bool negative = *p == '-';
    long value = 0;

    p += *p == '-' || *p == '+';
    if (!isdigit((unsigned char)*p))
        return 0;
    for (; isdigit((unsigned char)*p); p++)
        value = MIN(value * 10 + *p - '0', 100000000);
    *s = p;
    return negative ? -value : value;
}

static long double read_hexadecimal(const char **s, const struct format *f)
{
    unsigned __int128 digits = 0;
    struct exact x = { 0, 0, NOTHING };
    long exponent = 0;
    bool point = false, any = false, more = false;
    const char *p = *s + 2;
    uint64_t low;

    for (;; p++) {
        int digit;

        if (*p == '.' && !point) {
            point = true;
            continue;
        }
        if (!isxdigit((unsigned char)*p))
            break;
        any = true;
        digit = isdigit((unsigned char)*p) ? *p - '0' : (*p | 0x20) - 'a' + 10;
        if (digits >> 124) {
            more |= digit != 0;
            exponent += point ? 0 : 4;
        } else {
            digits = digits << 4 | (unsigned)digit;
            exponent -= point ? 4 : 0;
        }
    }
    if (!any) {
        ++*s;                   /* only the 0 is a number */
        return 0;
    }
    if ((*p | 0x20) == 'p')
        exponent += read_exponent(&p);
    *s = p;
    if (!digits)
        return 0;
    for (exponent += 127; !(digits >> 127); exponent--)
        digits <<= 1;
    x.mantissa = (uint64_t)(digits >> 64);
    x.exponent = (int)MAX(MIN(exponent, 1000000), -1000000);
    low = (uint64_t)digits;
    if (low || more)
        x.rest = low < 1ull << 63 ? LESS : low == 1ull << 63 && !more ? HALF : MORE;
    return make(f, &x);
}

static long double read_decimal(const char **s, const struct format *f)
{
    static const double powers[] = {
        1e0, 1e1, 1e2, 1e3, 1e4, 1e5, 1e6, 1e7, 1e8, 1e9, 1e10, 1e11, 1e12, 1e13, 1e14, 1e15, 1e16,
        1e17, 1e18, 1e19, 1e20, 1e21, 1e22,
    };
    const char *p = *s, *first = NULL;
    long exponent = 0;          /* of the last digit that is used */
    uint64_t small = 0;
    int count = 0;              /* digits without zeros ahead of them */
    bool point = false, more = false;

    for (;; p++) {
        if (*p == '.' && !point) {
            point = true;
            continue;
        }
        if (!isdigit((unsigned char)*p))
            break;
        if (!count && *p == '0') {
            exponent -= point;
            continue;
        }
        if (!count)
            first = p;
        if (count < f->digits) {
            count++;
            exponent -= point;
            if (count <= 19)
                small = small * 10 + (uint64_t)(*p - '0');
        } else {
            more |= *p != '0';
            exponent += !point;
        }
    }
    if ((*p | 0x20) == 'e')
        exponent += read_exponent(&p);
    *s = p;
    if (!count)
        return 0;
    if (count + exponent > f->decimal_max) {
        errno = ERANGE;
        return __builtin_infl();
    }
    if (count + exponent < -f->decimal_max) {
        errno = ERANGE;
        return 0;
    }
    /* Both are exact, so the result is rounded only once. */
    if (f == &double_format && count <= 15 && exponent >= -22 && exponent <= 22)
        return exponent < 0 ? (double)small / powers[-exponent] : (double)small * powers[exponent];

    /* Digits and powers of ten that can come together, in words, and a few for shifting. */
    int room = (f->digits + f->decimal_max) * 10 / 96 + 8;
    uint32_t above[room], below[room];
    struct big a = { above, 1 }, b = { below, 1 };
    struct exact x;

    above[0] = 0;
    below[0] = 1;
    for (int i = 0; i < count; first++)
        if (*first != '.') {
            multiply_add(&a, 10, (uint32_t)(*first - '0'));
            i++;
        }
    /* What was left out is less than one of the last digit, and never makes a half. */
    if (more) {
        multiply_add(&a, 10, 1);
        exponent--;
    }
    multiply_power_of_ten(&a, (int)exponent);
    multiply_power_of_ten(&b, (int)-exponent);
    x = divide(&a, &b);
    return make(f, &x);
}

static bool skip_word(const char **s, const char *word)
{
    size_t length = strlen(word);

    if (strncasecmp(*s, word, length))
        return false;
    *s += length;
    return true;
}

static long double read_number(const char *text, char **end, const struct format *f)
{
    const char *s = text;
    bool negative;
    long double value;

    while (isspace((unsigned char)*s))
        s++;
    negative = *s == '-';
    s += *s == '-' || *s == '+';
    if (skip_word(&s, "infinity") || skip_word(&s, "inf")) {
        value = __builtin_infl();
    } else if (skip_word(&s, "nan")) {
        const char *p = s + 1;

        value = __builtin_nanl("");
        if (*s == '(') {
            while (isalnum((unsigned char)*p) || *p == '_')
                p++;
            s = *p == ')' ? p + 1 : s;
        }
    } else if (isdigit((unsigned char)*s) || (*s == '.' && isdigit((unsigned char)s[1]))) {
        bool hexadecimal = *s == '0' && (s[1] | 0x20) == 'x';

        value = hexadecimal ? read_hexadecimal(&s, f) : read_decimal(&s, f);
    } else {
        value = negative = 0;
        s = text;
    }
    if (end)
        *end = (char *)s;
    return negative ? -value : value;
}

float strtof(const char *text, char **end)
{
    return (float)read_number(text, end, &float_format);
}

double strtod(const char *text, char **end)
{
    return (double)read_number(text, end, &double_format);
}

long double strtold(const char *text, char **end)
{
    return read_number(text, end, &long_format);
}

double atof(const char *text)
{
    return strtod(text, NULL);
}
