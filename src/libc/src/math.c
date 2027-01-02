/*
 * math.c - functions on floating-point numbers, with the instructions of the x87 unit.
 *
 * Each is written for a long double, and the others round its result. Where the instructions are
 * not good enough on their own, which is for large angles and for powers, more bits are used.
 */
#include <limits.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include "format_impl.h"

#define LN2     0.693147180559945309417232121458176568L
#define LOG2E   1.44269504088896340735992468100189214L
#define LOG2E_REST -2.7727101796451307580492017e-20L    /* what that lacks */
#define LOG2_10 3.32192809488736234787031942948939018L
#define PI_2    1.57079632679489661923132169163975144L

/* A function for a double and a float from that for a long double. */
#define NARROW_1(name)                                           \
    double name(double x) { return (double)name##l(x); }         \
    float name##f(float x) { return (float)name##l(x); }
#define NARROW_2(name)                                                 \
    double name(double x, double y) { return (double)name##l(x, y); }  \
    float name##f(float x, float y) { return (float)name##l(x, y); }

static int exponent_of(long double x)
{
    return ((union long_double_bits){ .value = x }).exponent & 0x7fff;
}

/* ------------------------------------------------------------- rounding --- */

enum rounding { NEAREST = 0x000, DOWN = 0x400, UP = 0x800, TO_ZERO = 0xc00 };

static long double to_integer(long double x, enum rounding how)
{
    uint16_t before, now;

    __asm__ volatile("fnstcw %0" : "=m"(before));
    now = (uint16_t)((before & ~TO_ZERO) | how);
    __asm__ volatile("fldcw %1\n\tfrndint\n\tfldcw %2" : "+t"(x) : "m"(now), "m"(before));
    return x;
}

long double floorl(long double x) { return to_integer(x, DOWN); }
long double ceill(long double x)  { return to_integer(x, UP); }
long double truncl(long double x) { return to_integer(x, TO_ZERO); }

long double rintl(long double x)
{
    __asm__("frndint" : "+t"(x));
    return x;
}

long double nearbyintl(long double x)
{
    return rintl(x);
}

/* A half goes away from zero. */
long double roundl(long double x)
{
    long double whole = truncl(x);

    if (fabsl(x - whole) >= 0.5L)
        whole += copysignl(1, x);
    return copysignl(whole, x);
}

NARROW_1(floor) NARROW_1(ceil) NARROW_1(trunc) NARROW_1(rint) NARROW_1(nearbyint) NARROW_1(round)

long lrintl(long double x)       { return (long)rintl(x); }
long lrint(double x)             { return (long)rintl(x); }
long lrintf(float x)             { return (long)rintl(x); }
long lroundl(long double x)      { return (long)roundl(x); }
long lround(double x)            { return (long)roundl(x); }
long lroundf(float x)            { return (long)roundl(x); }
long long llrint(double x)       { return (long long)rintl(x); }
long long llround(double x)      { return (long long)roundl(x); }

/* -------------------------------------------------------- parts of numbers --- */

double fabs(double x)            { return __builtin_fabs(x); }
float fabsf(float x)             { return __builtin_fabsf(x); }
long double fabsl(long double x) { return __builtin_fabsl(x); }

double copysign(double x, double y) { return __builtin_copysign(x, y); }
float copysignf(float x, float y)   { return __builtin_copysignf(x, y); }

long double copysignl(long double x, long double y)
{
    union long_double_bits a = { .value = x }, b = { .value = y };

    a.exponent = (uint16_t)((a.exponent & 0x7fff) | (b.exponent & 0x8000));
    return a.value;
}

double nan(const char *text)       { (void)text; return __builtin_nan(""); }
float nanf(const char *text)       { (void)text; return __builtin_nanf(""); }
long double nanl(const char *text) { (void)text; return __builtin_nanl(""); }

/* x * 2^exponent, rounded once. */
long double scalbnl(long double x, int exponent)
{
    long double n = exponent;

    __asm__("fscale" : "+t"(x) : "u"(n));
    return x;
}

double scalbn(double x, int exponent)            { return (double)scalbnl(x, exponent); }
float scalbnf(float x, int exponent)             { return (float)scalbnl(x, exponent); }
double ldexp(double x, int exponent)             { return (double)scalbnl(x, exponent); }
float ldexpf(float x, int exponent)              { return (float)scalbnl(x, exponent); }
long double ldexpl(long double x, int exponent)  { return scalbnl(x, exponent); }

double scalbln(double x, long exponent)
{
    return scalbn(x, exponent > INT_MAX ? INT_MAX : exponent < INT_MIN ? INT_MIN : (int)exponent);
}

long double frexpl(long double x, int *exponent)
{
    union long_double_bits bits = { .value = x };
    int shift = 0;

    *exponent = 0;
    if (x == 0 || !isfinite(x))
        return x;
    if (!(bits.exponent & 0x7fff)) {
        bits.value = x * 0x1p64L;
        shift = -64;
    }
    *exponent = (bits.exponent & 0x7fff) - 16382 + shift;
    bits.exponent = (uint16_t)((bits.exponent & 0x8000) | 16382);
    return bits.value;
}

double frexp(double x, int *exponent) { return (double)frexpl(x, exponent); }
float frexpf(float x, int *exponent)  { return (float)frexpl(x, exponent); }

int ilogbl(long double x)
{
    int exponent;

    if (x == 0)
        return FP_ILOGB0;
    if (!isfinite(x))
        return isnan(x) ? FP_ILOGBNAN : INT_MAX;
    frexpl(x, &exponent);
    return exponent - 1;
}

int ilogb(double x) { return ilogbl(x); }
int ilogbf(float x) { return ilogbl(x); }

long double logbl(long double x)
{
    if (x == 0)
        return -HUGE_VALL;
    return isfinite(x) ? ilogbl(x) : x * x;
}

NARROW_1(logb)

long double modfl(long double x, long double *whole)
{
    *whole = truncl(x);
    return copysignl(isinf(x) ? 0 : x - *whole, x);
}

double modf(double x, double *whole)
{
    long double w, rest = modfl(x, &w);

    *whole = (double)w;
    return (double)rest;
}

float modff(float x, float *whole)
{
    long double w, rest = modfl(x, &w);

    *whole = (float)w;
    return (float)rest;
}

/* The next number in the direction of y. As integers, numbers of one sign are in order. */
double nextafter(double x, double y)
{
    union { double value; uint64_t bits; } u = { x };

    if (isnan(x) || isnan(y))
        return x + y;
    if (x == y)
        return y;
    if (x == 0)
        return copysign(0x1p-1074, y);
    u.bits += (x < y) == (x > 0) ? 1 : -1ull;
    return u.value;
}

float nextafterf(float x, float y)
{
    union { float value; uint32_t bits; } u = { x };

    if (isnan(x) || isnan(y))
        return x + y;
    if (x == y)
        return y;
    if (x == 0)
        return copysignf(0x1p-149f, y);
    u.bits += (x < y) == (x > 0) ? 1 : -1u;
    return u.value;
}

long double nextafterl(long double x, long double y)
{
    union long_double_bits u = { .value = x };

    if (isnan(x) || isnan(y))
        return x + y;
    if (x == y)
        return y;
    if (x == 0)
        return copysignl(0x1p-16445L, y);
    if ((x < y) == (x > 0)) {
        if (!(++u.mantissa << 1)) {         /* the whole part is a bit of its own */
            u.mantissa = 1ull << 63;
            u.exponent++;
        }
    } else {
        if (!(u.mantissa << 1) && (u.exponent & 0x7fff)) {
            u.exponent--;
            u.mantissa = (u.exponent & 0x7fff) ? 0 : 1ull << 63;
        }
        u.mantissa--;
    }
    return u.value;
}

/* ------------------------------------------------------- simple functions --- */

#define CHOOSE(name, type, compare)                                                   \
    type name(type x, type y)                                                         \
    {                                                                                 \
        if (isnan(x) || isnan(y))                                                     \
            return isnan(x) ? y : x;                                                  \
        if (x == y)                 /* the zeros have a sign */                       \
            return (signbit(x) != 0) == (1 compare 0) ? y : x;                        \
        return x compare y ? x : y;                                                   \
    }
CHOOSE(fmax, double, >) CHOOSE(fmaxf, float, >) CHOOSE(fmaxl, long double, >)
CHOOSE(fmin, double, <) CHOOSE(fminf, float, <) CHOOSE(fminl, long double, <)

double fdim(double x, double y)                  { return x <= y ? 0 : x - y; }
float fdimf(float x, float y)                    { return x <= y ? 0 : x - y; }
long double fdiml(long double x, long double y)  { return x <= y ? 0 : x - y; }

double sqrt(double x)
{
    __asm__("sqrtsd %0, %0" : "+x"(x));
    return x;
}

float sqrtf(float x)
{
    __asm__("sqrtss %0, %0" : "+x"(x));
    return x;
}

long double sqrtl(long double x)
{
    __asm__("fsqrt" : "+t"(x));
    return x;
}

/* The instructions do a part of the division each time, and say when they are done. */
long double fmodl(long double x, long double y)
{
    uint16_t status;

    do
        __asm__("fprem\n\tfnstsw %1" : "+t"(x), "=a"(status) : "u"(y));
    while (status & 0x400);
    return x;
}

long double remainderl(long double x, long double y)
{
    uint16_t status;

    do
        __asm__("fprem1\n\tfnstsw %1" : "+t"(x), "=a"(status) : "u"(y));
    while (status & 0x400);
    return x;
}

NARROW_2(fmod) NARROW_2(remainder)

long double hypotl(long double x, long double y)
{
    int exponent;
    long double larger, smaller;

    x = fabsl(x);
    y = fabsl(y);
    if (isinf(x) || isinf(y))
        return HUGE_VALL;
    larger = x > y ? x : y;
    smaller = x > y ? y : x;
    if (larger == 0 || isnan(x) || isnan(y))
        return x + y;
    /* The squares of large and of small numbers would not fit. */
    frexpl(larger, &exponent);
    larger = scalbnl(larger, -exponent);
    smaller = scalbnl(smaller, -exponent);
    return scalbnl(sqrtl(larger * larger + smaller * smaller), exponent);
}

NARROW_2(hypot)

/* x * y + z with one rounding: the sum is made exact in two parts, and the lower one only decides
 * how the upper one is rounded. */
double fma(double x, double y, double z)
{
    unsigned __int128 a, b;
    uint64_t mantissa_x, mantissa_y, mantissa_z;
    int ex, ey, ez, exponent, shift, top;
    bool negative = (signbit(x) != 0) != (signbit(y) != 0), negative_z = signbit(z), rest = false;
    union long_double_bits result = { .value = 0 };

    if (!isfinite(x) || !isfinite(y) || x == 0 || y == 0)
        return x * y + z;
    if (!isfinite(z))
        return z;
    if (z == 0)
        return x * y;
    mantissa_x = (uint64_t)(fabsl(frexpl(x, &ex)) * 0x1p53L);
    mantissa_y = (uint64_t)(fabsl(frexpl(y, &ey)) * 0x1p53L);
    mantissa_z = (uint64_t)(fabsl(frexpl(z, &ez)) * 0x1p53L);
    a = (unsigned __int128)mantissa_x * mantissa_y << 20;
    b = (unsigned __int128)mantissa_z << 73;
    exponent = ex + ey - 126;
    shift = exponent - (ez - 126);
    /* Both are below 2^126. The smaller one moves, and leaves behind whether bits were lost. */
    if (shift < 0) {
        unsigned __int128 lost = a;

        a = -shift > 127 ? 0 : a >> -shift;
        rest = -shift > 127 || a << -shift != lost;
        a |= rest;
        exponent = ez - 126;
    } else if (shift) {
        unsigned __int128 lost = b;

        b = shift > 127 ? 0 : b >> shift;
        rest = shift > 127 || b << shift != lost;
        b |= rest;
    }
    if (negative == negative_z) {
        a += b;
    } else if (a >= b) {
        a -= b;
    } else {
        a = b - a;
        negative = negative_z;
    }
    if (!a)
        return 0;
    top = a >> 64 ? 127 - __builtin_clzll((uint64_t)(a >> 64)) : 63 - __builtin_clzll((uint64_t)a);
    exponent += top - 63;
    if (top > 63) {
        uint64_t lost = (uint64_t)(a << (127 - top));

        result.mantissa = (uint64_t)(a >> (top - 63)) | (lost != 0);
    } else {
        result.mantissa = (uint64_t)a << (63 - top);
    }
    result.exponent = 16383 + 63;
    result.value = scalbnl(result.value, exponent);
    return (double)(negative ? -result.value : result.value);
}

/* ------------------------------------------------------------- logarithms --- */

/* y * log2(x) */
static long double y_log2(long double x, long double y)
{
    __asm__("fyl2x" : "+t"(x) : "u"(y) : "st(1)");
    return x;
}

long double logl(long double x)   { return y_log2(x, LN2); }
long double log2l(long double x)  { return y_log2(x, 1); }
long double log10l(long double x) { return y_log2(x, 1 / LOG2_10); }

long double log1pl(long double x)
{
    /* The range of the instruction, which is right where x + 1 would lose bits. */
    if (fabsl(x) < 0.29L) {
        long double y = LN2;

        __asm__("fyl2xp1" : "+t"(x) : "u"(y) : "st(1)");
        return x;
    }
    return logl(1 + x);
}

NARROW_1(log) NARROW_1(log2) NARROW_1(log10) NARROW_1(log1p)

/* ----------------------------------------------------------------- powers --- */

/* 2^x - 1 for -1 <= x <= 1 */
static long double two_to_minus_1(long double x)
{
    __asm__("f2xm1" : "+t"(x));
    return x;
}

/* 2^(x + rest), for a small rest. */
static long double two_to(long double x, long double rest)
{
    long double whole;

    if (x >= 16384)
        return HUGE_VALL;
    if (x <= -16500)
        return 0;
    whole = rintl(x);
    return scalbnl(two_to_minus_1(x - whole + rest) + 1, (int)whole);
}

/* The product of two numbers in two parts. */
static long double multiply(long double a, long double b, long double *rest)
{
    const long double split = 0x1p32L + 1;
    long double t = a * split, a1 = t - (t - a), a2 = a - a1, product = a * b, b1, b2;

    t = b * split;
    b1 = t - (t - b);
    b2 = b - b1;
    *rest = ((a1 * b1 - product) + a1 * b2 + a2 * b1) + a2 * b2;
    return product;
}

long double expl(long double x)
{
    long double product, rest;

    if (!isfinite(x))
        return x < 0 ? 0 : x;
    if (fabsl(x) > 20000)
        return x > 0 ? HUGE_VALL : 0;
    product = multiply(x, LOG2E, &rest);
    return two_to(product, rest + x * LOG2E_REST);
}

long double exp2l(long double x)
{
    if (isnan(x))
        return x;
    return two_to(x, 0);
}

long double expm1l(long double x)
{
    if (fabsl(x) < 0.5L)
        return x == 0 ? x : two_to_minus_1(x * LOG2E);
    return expl(x) - 1;
}

NARROW_1(exp) NARROW_1(exp2) NARROW_1(expm1)

/* x^n by squaring, which is exact as long as the result has 64 bits or less. */
static long double power_of_integer(long double x, unsigned n)
{
    long double result = 1;

    for (;; x *= x) {
        if (n & 1)
            result *= x;
        n >>= 1;
        if (!n)
            return result;
    }
}

/* log2(n / 64), in two parts. */
#define NEAR_MIN 45
static const struct {
    long double value, rest;
} logarithms[] = {
    { -0x8215ea5cd3e4c4c8p-64L, 2.13396056605578945811e-20L },
    { -0xf3efaff29c559a78p-65L, 3.96598483547296530641e-21L },
    { -0xe40cee16a2ff21c5p-65L, 8.60045176865025092452e-21L },
    { -0xd47fcb8c0852f0c1p-65L, 6.78542085244977515583e-21L },
    { -0xc544c055fde99333p-65L, -8.98481228460134427334e-21L },
    { -0xb6587b432e47501bp-65L, -1.15675264008209208066e-20L },
    { -0xa7b7dd96762cc3c7p-65L, -4.15693019067780806917e-21L },
    { -0x995ff71b8773432dp-65L, -1.93716481573339086023e-21L },
    { -0x8b4e029b1f8ac392p-65L, 9.26607250789611199023e-21L },
    { -0xfafec54831f1a484p-66L, -6.74879175478828613502e-21L },
    { -0xdfe33d3fffa66038p-66L, 6.70368573108786402194e-21L },
    { -0xc544c055fde99333p-66L, -4.49240614230067213667e-21L },
    { -0xab1ee14ffd659064p-66L, -3.01899162299538541915e-21L },
    { -0x916d6e1559a4b697p-66L, 5.83170634168244713075e-21L },
    { -0xf058d74797eab326p-67L, 2.61591443197919724839e-21L },
    { -0xbeb024b67dda633ap-67L, 1.00165765203931475254e-21L },
    { -0x8dd9953002a4e866p-67L, -1.30542466997899480416e-21L },
    { -0xbb9ca64ecac6aaefp-68L, -6.10254100084533274774e-22L },
    { -0xba1f7430f9aab1b3p-69L, 6.08106090055874690260e-22L },
    { 0, 0 },
    { 0xb73cb42e16914c53p-69L, 7.49401456399152409286e-22L },
    { 0xb5d69bac77ec398ap-68L, -1.05592095015510893275e-21L },
    { 0x8759c4fd14fcd59ep-67L, 3.27292984425178760574e-21L },
    { 0xb31fb7d64898b3e6p-67L, 2.61017611294122220009e-21L },
    { 0xde4212056d5dd31ep-67L, -2.80112146814606533902e-21L },
    { 0x8462c466d3cf1cb1p-66L, 3.27635781335767326130e-21L },
    { 0x99574f13c570d0fbp-66L, -5.95114794702091759238e-21L },
    { 0xae00d1cfdeb43cfdp-66L, 1.83145488307446103181e-23L },
    { 0xc2615e81781d97efp-66L, -5.86875013209704093481e-21L },
    { 0xd67af16da7649f7fp-66L, 4.74464016281916359653e-22L },
    { 0xea4f726192cb7e48p-66L, -4.78210554837114565074e-21L },
    { 0xfde0b5c81340511dp-66L, 3.74811468062364522628e-21L },
    { 0x88983ed6985bae58p-65L, 7.99504278919765304086e-21L },
    { 0x92203d587039cc12p-65L, 4.84825603671638429559e-21L },
    { 0x9b892675266f66cdp-65L, -1.25353459219412483210e-20L },
    { 0xa4d3c25e68dc57f2p-65L, 7.76876395565834577413e-21L },
    { 0xae00d1cfdeb43cfdp-65L, 3.66290976614892206362e-23L },
    { 0xb7110e6ce866f2bcp-65L, 1.12828892087288028927e-20L },
    { 0xc0052b18b0e2a195p-65L, 1.24607774326979293002e-20L },
    { 0xc8ddd448f8b845a6p-65L, -1.12595124459197024059e-20L },
    { 0xd19bb053fb0284ecp-65L, -3.17358708746923820319e-21L },
    { 0xda3f5fb9c4150521p-65L, -9.79721777217267701342e-21L },
    { 0xe2c97d694adab3f4p-65L, -9.35399961936583138517e-22L },
    { 0xeb3a9f01975077f2p-65L, -1.06507822457048118795e-21L },
    { 0xf393550f3aa69063p-65L, -1.21824710759817025079e-20L },
    { 0xfbd42b4658367671p-65L, -5.76544865157971551672e-21L },
    { 0x81fed45cbccbf99dp-64L, -1.99820981141028691743e-20L },
};

static long double add_exactly(long double a, long double b, long double *rest)
{
    long double sum = a + b, part = sum - a;

    *rest = (a - (sum - part)) + (b - part);
    return sum;
}

long double powl(long double x, long double y)
{
    bool whole = rintl(y) == y, odd = whole && fabsl(y) < 0x1p64L && fmodl(y, 2) != 0;
    bool negative;
    long double mantissa, small, a, a_rest, b, b_rest, product, rest, result;
    int exponent, near;

    if (y == 0 || x == 1 || (x == -1 && whole && !odd))
        return 1;
    if (isnan(x) || isnan(y))
        return x + y;
    if (isinf(y)) {
        if (fabsl(x) == 1)
            return 1;
        return (fabsl(x) > 1) == (y > 0) ? HUGE_VALL : 0;
    }
    negative = odd && signbit(x);
    if (x == 0 || isinf(x)) {
        result = (x == 0) == (y > 0) ? 0 : HUGE_VALL;
        return negative ? -result : result;
    }
    if (x < 0 && !whole)
        return __builtin_nanl("");
    if (whole && fabsl(y) <= 64) {
        result = power_of_integer(x, (unsigned)fabsl(y));
        if (y > 0)
            return result;
        /* One that is not exact, too large or too small is better done the other way. */
        if (isfinite(result) && exponent_of(result) > 1)
            return 1 / result;
    }
    if (fabsl(y) > 0x1p80L) {
        result = (fabsl(x) > 1) == (y > 0) ? HUGE_VALL : 0;
        return negative ? -result : result;
    }
    /* x = 2^exponent * near * (1 + small), so the logarithm of x has three parts. The first two
     * times y are in two numbers each, and the last one is so small that one is enough. */
    mantissa = frexpl(fabsl(x), &exponent);
    if (mantissa < 0.70710678118654752440L) {
        mantissa *= 2;
        exponent--;
    }
    near = (int)(mantissa * 64 + 0.5L);
    small = (mantissa - near / 64.0L) / (near / 64.0L);
    a = multiply(y, exponent, &a_rest);
    b = multiply(y, logarithms[near - NEAR_MIN].value, &b_rest);
    __asm__("fyl2xp1" : "+t"(small) : "u"(y) : "st(1)");
    rest = a_rest + b_rest + y * logarithms[near - NEAR_MIN].rest;
    product = add_exactly(a, b, &a_rest);
    product = add_exactly(product, small, &b_rest);
    result = two_to(product, rest + a_rest + b_rest);
    return negative ? -result : result;
}

double pow(double x, double y) { return (double)powl(x, y); }
float powf(float x, float y)   { return (float)powl(x, y); }

long double cbrtl(long double x)
{
    long double root;

    if (x == 0 || !isfinite(x))
        return x;
    root = two_to(y_log2(fabsl(x), 1.0L / 3), 0);
    root -= (root - fabsl(x) / (root * root)) / 3;
    return copysignl(root, x);
}

NARROW_1(cbrt)

/* ----------------------------------------------------------------- angles --- */

/* The first bits of 2/pi. */
static const uint64_t two_over_pi[] = {
    0xa2f9836e4e441529, 0xfc2757d1f534ddc0, 0xdb6295993c439041, 0xfe5163abdebbc561,
    0xb7246e3a424dd2e0, 0x06492eea09d1921c, 0xfe1deb1cb129a73e, 0xe88235f52ebb4484,
    0xe99c7026b45f7e41, 0x3991d639835339f4, 0x9c845f8bbdf9283b, 0x1ff897ffde05980f,
    0xef2f118b5a0a6d1f, 0x6d367ecf27cb09b7, 0x4f463f669e5fea2d, 0x7527bac7ebe5f17b,
    0x3d0739f78a5292ea, 0x6bfb5fb11f8d5d08, 0x56033046fc7b6bab, 0xf0cfbc209af4361d,
};

/* 64 bits of it from a bit on. */
static uint64_t bits_of_two_over_pi(int from)
{
    size_t word = (size_t)from / 64;
    int shift = from % 64;

    return two_over_pi[word] << shift | (shift ? two_over_pi[word + 1] >> (64 - shift) : 0);
}

/*
 * The angle without its quarter turns, of which the number is returned. It is at most an eighth of
 * a turn, in either direction.
 *
 * The quarter turns are x * 2/pi. All bits of 2/pi that make four of them or more can be left
 * out, and with the 192 bits after that, 64 or more are right even if nearly all are 0.
 */
static unsigned reduce(long double *x)
{
    union long_double_bits bits = { .value = *x };
    int exponent = (bits.exponent & 0x7fff) - 16383 - 63, from = exponent > 2 ? exponent - 2 : 0;
    unsigned __int128 low, middle, high;
    uint64_t words[4], top;
    unsigned quarters;
    bool negative = bits.exponent & 0x8000, below;
    int shift = 62 + exponent - from;       /* so that two bits are ahead of the point */
    long double angle;

    low = (unsigned __int128)bits.mantissa * bits_of_two_over_pi(from + 128);
    middle = (unsigned __int128)bits.mantissa * bits_of_two_over_pi(from + 64) + (low >> 64);
    high = (unsigned __int128)bits.mantissa * bits_of_two_over_pi(from) + (middle >> 64);
    words[0] = (uint64_t)(high >> 64);
    words[1] = (uint64_t)high;
    words[2] = (uint64_t)middle;
    words[3] = (uint64_t)low;
    if (shift == 64) {
        for (int i = 0; i < 4; i++)
            words[i] = i < 3 ? words[i + 1] : 0;
    } else if (shift < 0) {                 /* for less than one */
        for (int i = 3; i >= 0; i--)
            words[i] = words[i] >> -shift | (i ? words[i - 1] << (64 + shift) : 0);
    } else if (shift) {
        for (int i = 0; i < 4; i++)
            words[i] = words[i] << shift | (i < 3 ? words[i + 1] >> (64 - shift) : 0);
    }

    quarters = (unsigned)(words[0] >> 62);
    words[0] = words[0] << 2 | words[1] >> 62;
    words[1] = words[1] << 2 | words[2] >> 62;
    words[2] = words[2] << 2 | words[3] >> 62;
    /* More than half a quarter: it is what is missing to the next one. */
    below = words[0] >> 63;
    if (below) {
        quarters++;
        words[0] = ~words[0];
        words[1] = ~words[1];
        words[2] = ~words[2];
    }
    for (top = 0; top < 128 && !(words[0] >> 63); top++) {
        words[0] = words[0] << 1 | words[1] >> 63;
        words[1] = words[1] << 1 | words[2] >> 63;
        words[2] <<= 1;
    }
    angle = (long double)words[0] + (long double)words[1] * 0x1p-64L;
    angle = scalbnl(angle * PI_2, -64 - (int)top);
    *x = negative != below ? -angle : angle;
    return negative ? -quarters : quarters;
}

/* Both for an angle that is at most an eighth of a turn. */
static void small_sine_cosine(long double x, long double *sine, long double *cosine)
{
    __asm__("fsincos" : "=t"(*cosine), "=u"(*sine) : "0"(x));
}

static void sine_cosine(long double x, long double *sine, long double *cosine)
{
    long double s, c;
    unsigned quarters = 0;

    /* The table ends with the largest double. */
    if (!isfinite(x) || fabsl(x) >= 0x1p1024L) {
        *sine = *cosine = x - x + (isfinite(x) ? __builtin_nanl("") : 0);
        return;
    }
    if (fabsl(x) > PI_2 / 2)
        quarters = reduce(&x);
    small_sine_cosine(x, &s, &c);
    *sine = quarters & 1 ? c : s;
    *cosine = quarters & 1 ? s : c;
    if (quarters & 2)
        *sine = -*sine;
    if ((quarters + 1) & 2)
        *cosine = -*cosine;
}

long double sinl(long double x)
{
    long double s, c;

    sine_cosine(x, &s, &c);
    return s;
}

long double cosl(long double x)
{
    long double s, c;

    sine_cosine(x, &s, &c);
    return c;
}

long double tanl(long double x)
{
    long double s, c;

    sine_cosine(x, &s, &c);
    return s / c;
}

void sincos(double x, double *sine, double *cosine)
{
    long double s, c;

    sine_cosine(x, &s, &c);
    *sine = (double)s;
    *cosine = (double)c;
}

long double atan2l(long double y, long double x)
{
    __asm__("fpatan" : "+t"(x) : "u"(y) : "st(1)");
    return x;
}

long double atanl(long double x) { return atan2l(x, 1); }
long double asinl(long double x) { return atan2l(x, sqrtl((1 - x) * (1 + x))); }
long double acosl(long double x) { return atan2l(sqrtl((1 - x) * (1 + x)), x); }

NARROW_1(sin) NARROW_1(cos) NARROW_1(tan) NARROW_1(asin) NARROW_1(acos) NARROW_1(atan)
NARROW_2(atan2)

/* ------------------------------------------------------------- hyperbolic --- */

long double sinhl(long double x)
{
    long double e = expm1l(fabsl(x)), half = copysignl(0.5L, x);

    if (x == 0 || !isfinite(x))
        return x;
    if (fabsl(x) > 11000) {         /* e^x can be infinite, and its half is not */
        e = expl(fabsl(x) / 2);
        return half * e * e;
    }
    return half * (e + e / (e + 1));
}

long double coshl(long double x)
{
    long double e;

    if (!isfinite(x))
        return x * x;
    if (fabsl(x) > 11000) {
        e = expl(fabsl(x) / 2);
        return 0.5L * e * e;
    }
    e = expl(fabsl(x));
    return (e + 1 / e) / 2;
}

long double tanhl(long double x)
{
    long double e;

    if (x == 0 || isnan(x))
        return x;
    if (fabsl(x) > 40)
        return copysignl(1, x);
    e = expm1l(2 * fabsl(x));
    return copysignl(e / (e + 2), x);
}

long double asinhl(long double x)
{
    long double a = fabsl(x);

    if (x == 0 || !isfinite(x))
        return x;
    if (a > 0x1p40L)
        return copysignl(logl(a) + LN2, x);
    return copysignl(log1pl(a + a * a / (1 + sqrtl(a * a + 1))), x);
}

long double acoshl(long double x)
{
    long double t = x - 1;

    if (!(x >= 1))
        return __builtin_nanl("");
    if (x > 0x1p40L)
        return logl(x) + LN2;
    return log1pl(t + sqrtl(2 * t + t * t));
}

long double atanhl(long double x)
{
    long double a = fabsl(x);

    return x == 0 ? x : copysignl(log1pl(2 * a / (1 - a)) / 2, x);
}

NARROW_1(sinh) NARROW_1(cosh) NARROW_1(tanh) NARROW_1(asinh) NARROW_1(acosh) NARROW_1(atanh)
