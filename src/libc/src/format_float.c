/*
 * format_float.c - floating-point numbers as text, for printf().
 *
 * Every such number has an end in decimal too. All of its digits are computed, with a large
 * integer, and then rounded once, to even, so that the text is always the closest one.
 */
#include <limits.h>
#include <string.h>
#include "format_impl.h"

#define BILLION 1000000000u     /* the digits of the large integer */
#define MIN(a, b) ((a) < (b) ? (a) : (b))
#define MAX(a, b) ((a) > (b) ? (a) : (b))

/* 0.DIGITS, with the point moved right by `point`. There are no zeros at the end. */
struct decimal {
    char *digits;
    int count;
    int point;
};

struct output {
    void (*put)(void *context, const char *data, size_t size);
    void *context;
};

/* -------------------------------------------------------------- digits --- */

static int multiply(uint32_t *words, int count, uint32_t by)
{
    uint64_t carry = 0;

    for (int i = 0; i < count; i++) {
        carry += (uint64_t)words[i] * by;
        words[i] = (uint32_t)(carry % BILLION);
        carry /= BILLION;
    }
    if (carry)
        words[count++] = (uint32_t)carry;
    return count;
}

/* The exponent of two with which an odd mantissa is an integer. */
static int split(long double value, uint64_t *mantissa)
{
    union long_double_bits bits = { .value = value };
    int exponent = MAX(bits.exponent & 0x7fff, 1) - 16383 - 63, zeros;

    *mantissa = bits.mantissa;
    if (!bits.mantissa)
        return 0;
    zeros = __builtin_ctzll(bits.mantissa);
    *mantissa >>= zeros;
    return exponent + zeros;
}

/* How many words all digits of a number with this exponent can need. */
static int words_for(int exponent)
{
    /* A factor of 2 has 0.302 digits, and one of 5 has 0.7. A word has 9 of them. */
    return 5 + (exponent < 0 ? -exponent / 12 : exponent / 29);
}

/* m * 2^e is an integer for a positive e, and else m * 5^-e / 10^-e: a large integer, and a point
 * somewhere in it. */
static void expand(struct decimal *d, uint64_t mantissa, int exponent, uint32_t *words)
{
    int count = 0, left = exponent < 0 ? -exponent : exponent;
    uint32_t factor = exponent < 0 ? 244140625 : 1u << 29;
    int step = exponent < 0 ? 12 : 29;

    for (; mantissa; mantissa /= BILLION)
        words[count++] = (uint32_t)(mantissa % BILLION);
    for (; left >= step; left -= step)
        count = multiply(words, count, factor);
    for (; left; left--)
        count = multiply(words, count, exponent < 0 ? 5 : 2);

    d->count = 0;
    while (count--) {
        uint32_t word = words[count];

        for (uint32_t unit = BILLION / 10; unit; unit /= 10)
            if (d->count || word / unit % 10)
                d->digits[d->count++] = (char)('0' + word / unit % 10);
    }
    d->point = d->count ? d->count + MIN(exponent, 0) : 1;
    while (d->count && d->digits[d->count - 1] == '0')
        d->count--;
}

/* Keep this many digits. */
static void round_to(struct decimal *d, int keep)
{
    char next;

    if (keep >= d->count)
        return;
    next = keep < 0 ? '0' : d->digits[keep];
    /* What follows is not zero, or it would not be there. */
    bool up = next > '5' || (next == '5' && (keep + 1 < d->count ||
                                             (keep && (d->digits[keep - 1] & 1))));

    d->count = MAX(keep, 0);
    if (up) {
        while (d->count && d->digits[d->count - 1] == '9')
            d->count--;
        if (d->count) {
            d->digits[d->count - 1]++;
        } else {
            d->digits[d->count++] = '1';
            d->point++;
        }
    }
    while (d->count && d->digits[d->count - 1] == '0')
        d->count--;
}

/* -------------------------------------------------------------- output --- */

static void repeat(const struct output *out, char c, int count)
{
    char block[32];

    memset(block, c, sizeof(block));
    for (; count > 0; count -= (int)sizeof(block))
        out->put(out->context, block, (size_t)MIN(count, (int)sizeof(block)));
}

/* Digits from `from` on, which can be ahead of the first one or behind the last. */
static void put_digits(const struct output *out, const struct decimal *d, int from, int count)
{
    int zeros = MIN(MAX(-from, 0), count), there;

    repeat(out, '0', zeros);
    from += zeros;
    count -= zeros;
    there = MIN(MAX(d->count - from, 0), count);
    if (there)
        out->put(out->context, d->digits + from, (size_t)there);
    repeat(out, '0', count - there);
}

/* Put the field around a text of `length`: returns how many blanks are due behind it. */
static int begin(const struct output *out, const struct format_spec *spec, const char *prefix,
                 long length)
{
    int prefixed = (int)strlen(prefix), pad;

    length += prefixed;
    pad = spec->width > length ? (int)(spec->width - length) : 0;
    if (!spec->left && !spec->zeros)
        repeat(out, ' ', pad);
    out->put(out->context, prefix, (size_t)prefixed);
    if (!spec->left && spec->zeros)
        repeat(out, '0', pad);
    return spec->left ? pad : 0;
}

/* The exponent, such as e+05. Returns the length. */
static int write_exponent(char *text, char letter, int exponent, int digits_min)
{
    char reversed[8];
    unsigned left = (unsigned)(exponent < 0 ? -exponent : exponent);
    int count = 0, length = 0;

    for (; left || count < digits_min; left /= 10)
        reversed[count++] = (char)('0' + left % 10);
    text[length++] = letter;
    text[length++] = exponent < 0 ? '-' : '+';
    while (count)
        text[length++] = reversed[--count];
    return length;
}

static void write_fixed(const struct output *out, const struct format_spec *spec,
                        const char *prefix, const struct decimal *d, int precision)
{
    int whole = MAX(d->point, 1);
    bool has_point = precision || spec->alternate;
    int pad = begin(out, spec, prefix, (long)whole + has_point + precision);

    put_digits(out, d, d->point - whole, whole);
    if (has_point)
        out->put(out->context, ".", 1);
    put_digits(out, d, d->point, precision);
    repeat(out, ' ', pad);
}

static void write_scientific(const struct output *out, const struct format_spec *spec,
                             const char *prefix, const struct decimal *d, int precision,
                             char letter)
{
    bool has_point = precision || spec->alternate;
    char exponent[12];
    int length = write_exponent(exponent, letter, d->point - 1, 2);
    int pad = begin(out, spec, prefix, 1L + has_point + precision + length);

    put_digits(out, d, 0, 1);
    if (has_point)
        out->put(out->context, ".", 1);
    put_digits(out, d, 1, precision);
    out->put(out->context, exponent, (size_t)length);
    repeat(out, ' ', pad);
}

/* 0x1.8p+1: the mantissa is as it is in memory, so a double starts with 1, and a long double with
 * its first four bits. */
static void write_hexadecimal(const struct output *out, const struct format_spec *spec,
                              const char *prefix, long double value, bool is_long, bool upper)
{
    const char *letters = upper ? "0123456789ABCDEF" : "0123456789abcdef";
    union long_double_bits bits = { .value = value };
    uint64_t rest = bits.mantissa;
    int exponent = rest ? MAX(bits.exponent & 0x7fff, 1) - 16383 : 0;
    int places = 15, precision = spec->precision, length, pad;
    unsigned first;
    char text[16], number[12];

    if (is_long) {
        exponent -= rest ? 3 : 0;
        first = (unsigned)(rest >> 60);
        rest <<= 4;
    } else {
        /* One that is too small for a double of full precision starts with 0. */
        if (rest && exponent < -1022) {
            rest >>= -1022 - exponent;
            exponent = -1022;
        }
        first = (unsigned)(rest >> 63);
        rest <<= 1;
    }
    if (precision >= 0 && precision < places) {
        uint64_t unit = precision ? 1ull << (64 - 4 * precision) : 0;
        uint64_t cut = rest & (unit - 1), half = precision ? unit / 2 : 1ull << 63;
        bool odd = precision ? rest & unit : first & 1;

        rest -= cut;
        if (cut > half || (cut == half && odd)) {
            rest += unit;
            first += !rest || !precision;
            if (first == 16) {
                first = 1;
                exponent += 4;
            }
        }
    }
    for (int i = 0; i < places; i++, rest <<= 4)
        text[i] = letters[rest >> 60];
    if (precision < 0)
        for (precision = places; precision && text[precision - 1] == '0'; precision--)
            ;
    length = write_exponent(number, upper ? 'P' : 'p', exponent, 1);
    pad = begin(out, spec, prefix, 1L + (precision || spec->alternate) + precision + length);
    out->put(out->context, &letters[first], 1);
    if (precision || spec->alternate)
        out->put(out->context, ".", 1);
    out->put(out->context, text, (size_t)MIN(precision, places));
    repeat(out, '0', precision - places);
    out->put(out->context, number, (size_t)length);
    repeat(out, ' ', pad);
}

static void write_decimal(const struct output *out, const struct format_spec *spec, char letter,
                          const char *prefix, long double value)
{
    int precision = spec->precision < 0 ? 6 : MIN(spec->precision, INT_MAX / 2);
    uint64_t mantissa;
    int exponent = split(value, &mantissa), room = words_for(exponent);
    uint32_t words[room];
    char digits[9 * room];
    struct decimal d = { .digits = digits };
    bool upper = letter < 'a';

    expand(&d, mantissa, exponent, words);
    letter |= 0x20;
    if (letter == 'f') {
        round_to(&d, d.point + precision);
        write_fixed(out, spec, prefix, &d, precision);
        return;
    }
    if (letter == 'e') {
        round_to(&d, precision + 1);
        write_scientific(out, spec, prefix, &d, precision, upper ? 'E' : 'e');
        return;
    }
    /* g: `precision` digits in all, without the zeros at the end. */
    precision = MAX(precision, 1);
    round_to(&d, precision);
    if (d.point >= -3 && d.point <= precision) {
        precision -= d.point;
        if (!spec->alternate)
            precision = MIN(precision, MAX(d.count - d.point, 0));
        write_fixed(out, spec, prefix, &d, precision);
    } else {
        precision--;
        if (!spec->alternate)
            precision = MIN(precision, MAX(d.count - 1, 0));
        write_scientific(out, spec, prefix, &d, precision, upper ? 'E' : 'e');
    }
}

void __format_float(const struct format_spec *spec, char letter, long double value, bool is_long,
                    void (*put)(void *context, const char *data, size_t size), void *context)
{
    struct output out = { put, context };
    union long_double_bits bits = { .value = value };
    bool upper = letter < 'a';
    char prefix[4] = { 0 };
    int length = 0;

    if (bits.exponent & 0x8000)
        prefix[length++] = '-';
    else if (spec->plus || spec->blank)
        prefix[length++] = spec->plus ? '+' : ' ';

    if ((bits.exponent & 0x7fff) == 0x7fff) {
        const char *name = bits.mantissa << 1 ? (upper ? "NAN" : "nan") : (upper ? "INF" : "inf");
        struct format_spec plain = *spec;

        plain.zeros = false;
        length = begin(&out, &plain, prefix, 3);
        put(context, name, 3);
        repeat(&out, ' ', length);
    } else if ((letter | 0x20) == 'a') {
        prefix[length++] = '0';
        prefix[length] = upper ? 'X' : 'x';
        write_hexadecimal(&out, spec, prefix, value, is_long, upper);
    } else {
        write_decimal(&out, spec, letter, prefix, value);
    }
}
