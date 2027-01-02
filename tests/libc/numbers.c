/*
 * numbers.c - floating-point numbers to text and back: every digit, and errno.
 */
#include "common.h"
#include <math.h>

FR(snprintf);
FR(strtof);
FR(strtod);
FR(strtold);

static double any_double(void)
{
    union { uint64_t bits; double value; } u;

    switch (random_below(5)) {
    case 0:  u.bits = random_bits(); return u.value;
    case 1:  return (double)((int64_t)random_below(2000001) - 1000000) / 1000;
    case 2:  return ldexp((double)random_below(4096), (int)random_below(40) - 20);
    case 3:  u.bits = random_bits() >> random_below(64); return u.value;
    default: return (double)random_below(100000) / (double)(1 + random_below(1000));
    }
}

/* Only such that the processor knows: the highest bit says whether it is a small number. */
static long double any_long_double(void)
{
    uint64_t mantissa = random_bits();
    uint16_t exponent = (uint16_t)random_bits();
    long double value = 0;

    if (random_below(2))
        exponent = (uint16_t)(16283 + random_below(200));
    if (exponent & 0x7fff)
        mantissa |= 1ull << 63;
    else
        mantissa &= ~(1ull << 63);
    memcpy(&value, &mantissa, 8);
    memcpy((char *)&value + 8, &exponent, 2);
    return value;
}

/* ----------------------------------------------------------------- print --- */

static char theirs[20000], ours[20000];

#define PRINT(format, value)                                                        \
    do {                                                                            \
        __typeof__(value) value_ = value;                                           \
        int a_ = snprintf(theirs, sizeof(theirs), format, value_);                  \
        int b_ = fr_snprintf(ours, sizeof(ours), format, value_);                   \
        CHECK(a_ == b_ && !strcmp(theirs, ours), "%s: %.200s, and not %.200s", format, ours, \
              theirs);                                                              \
    } while (0)

static const char *const flags[] = { "", "-", "0", "+", " ", "#", "-+", "+0", "#0" };
static const char conversions[] = "aefgAEFG";

/* Some versions of glibc round %#g in a wrong way. */
static bool is_compared(const char *flag, char conversion)
{
    return !strchr(flag, '#') || (conversion | 32) != 'g';
}

static void print_special(void)
{
    static const double values[] = {
        0.0, -0.0, INFINITY, -INFINITY, 0.5, 1.5, 2.5, 9.5, 0.05, 99.95, 999999.5, 0.0001,
        0.00001, 1e5, 1e6, 1e15, 123456789, 5e-324, 1.7976931348623157e308, 1,
    };
    char format[40];

    for (size_t v = 0; v < COUNT(values); v++)
        for (const char *c = conversions; *c; c++)
            for (size_t f = 0; f < COUNT(flags); f++)
                for (int width = 0; width < 30 && is_compared(flags[f], *c); width += 12)
                    for (int precision = -1; precision < 22; precision++) {
                        if (precision < 0)
                            sprintf(format, "%%%s%d%c", flags[f], width, *c);
                        else
                            sprintf(format, "%%%s%d.%d%c", flags[f], width, precision, *c);
                        PRINT(format, values[v]);
                    }
}

static void print_random(void)
{
    const char *flag = PICK(flags), *size = random_below(3) ? "" : "L";
    char conversion = conversions[random_below(8)], format[40];
    int width = (int)random_below(40);
    int precision = (int)random_below(random_below(50) ? 25 : 1200);

    if (!is_compared(flag, conversion))
        flag = "";
    if (random_below(4))
        sprintf(format, "%%%s%d.%d%s%c", flag, width, precision, size, conversion);
    else
        sprintf(format, "%%%s%s%c", flag, size, conversion);
    if (*size)
        PRINT(format, any_long_double());
    else
        PRINT(format, any_double());
}

/* ------------------------------------------------------------------ read --- */

#define READ(type, function, bytes, text)                                               \
    do {                                                                                \
        char *end_a, *end_b;                                                            \
        type a_, b_;                                                                    \
        int error;                                                                      \
                                                                                        \
        errno = fr___errno = 0;                                                         \
        a_ = function(text, &end_a);                                                    \
        error = errno;                                                                  \
        b_ = fr_##function(text, &end_b);                                               \
        CHECK(((isnan(a_) && isnan(b_)) || !memcmp(&a_, &b_, bytes)) && end_a == end_b && \
                  error == fr___errno,                                                  \
              #function " %.80s: %La, errno %d, and not %La, errno %d", text,           \
              (long double)b_, fr___errno, (long double)a_, error);                     \
    } while (0)

static void read_number(const char *text)
{
    READ(float, strtof, 4, text);
    READ(double, strtod, 8, text);
    READ(long double, strtold, 10, text);
}

static void read_special(void)
{
    static const char *const texts[] = {
        "0", "-0", "0x", "0x.p1", "0x1p", "1e", "1e+", ".", "+.5", "-.e1", "inf", "-INFINITY",
        "infin", "nan", "nan(12)", "nan(", "0x1.8p3", "0x.8", "1e400", "-1e400", "1e-400",
        "4.9e-324", "2.4703282292062327e-324", "2.4703282292062328e-324",
        "1.7976931348623157e308", "1.7976931348623159e308", "2.2250738585072011e-308",
        "0x1.fffffffffffff8p1023", "0x1.00000000000008p0", "0x1.00000000000008001p0",
        "0x1.00000000000018p0", "0x0.00000000000001p-1022", "0x1p-1075", "0x1.8p-1075",
        "  12abc", "1.17549435e-38", "3.4028236e38", "0x1.ffffffffffffffffp0",
        "0x123456789abcdef0123456789.8p-3", "9007199254740993", "1e22", "1e23",
        "0000000000000000000000000000000.00000000000000000000001", "0x1.fffffep127",
        "0x1.ffffffp127", "1e5000", "1e-5000", "1e-4950", "3.6e-4951", "1.8e-4951", "1.9e-4951",
    };

    for (size_t i = 0; i < COUNT(texts); i++)
        read_number(texts[i]);
}

/* Right between two numbers, where a single digit at the end decides. */
static void halfway(char *text, size_t size)
{
    union { double value; uint64_t bits; } a = { any_double() }, b = a;
    int n;

    b.bits++;
    if (!isfinite(a.value) || !isfinite(b.value))
        a.value = b.value = 1;
    n = snprintf(text, size, "%.1100Lg", ((long double)a.value + b.value) / 2);
    if (!random_below(3) && strchr(text, '.') && !strchr(text, 'e'))
        strcpy(text + n, "0000001");
}

static void digits(char *text)
{
    for (size_t n = 1 + random_below(50); n; n--)
        *text++ = (char)('0' + random_below(10));
    *text++ = '.';
    for (size_t n = random_below(30); n; n--)
        *text++ = (char)('0' + random_below(10));
    sprintf(text, "e%d", (int)random_below(700) - 350);
}

static void read_random(void)
{
    static char text[2000];

    switch (random_below(6)) {
    case 0:  snprintf(text, sizeof(text), "%.17g", any_double()); break;
    case 1:  snprintf(text, sizeof(text), "%.*e", (int)random_below(40), any_double()); break;
    case 2:  snprintf(text, sizeof(text), "%a", any_double()); break;
    case 3:  snprintf(text, sizeof(text), "%.*Lg", (int)random_below(30), any_long_double()); break;
    case 4:  halfway(text, sizeof(text) - 8); break;
    default: digits(text); break;
    }
    read_number(text);
}

int main(int argc, char **argv)
{
    static char text[16000];
    long rounds = start(argc, argv);

    print_special();
    read_special();
    for (long i = 0; i < rounds; i++) {
        print_random();
        read_random();
    }
    /* Numbers with all the digits that there can be. */
    for (int i = 0; i < 40; i++) {
        long double value = any_long_double();

        if (isfinite(value)) {
            snprintf(text, sizeof(text), "%.12000Le", value);
            read_number(text);
        }
    }
    return finish();
}
