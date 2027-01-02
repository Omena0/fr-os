/*
 * math.c - the functions of math.h. The long double functions of this machine say what is
 * right. The results have to be the closest number, or nearly so where two are equally close.
 */
#include "common.h"
#include <math.h>

#define ALLOWED 0.52        /* in units of the last place; 0.5 is the best there is */

#define ONE(X) X(acos) X(asin) X(atan) X(cos) X(sin) X(tan) X(acosh) X(asinh) X(atanh) X(cosh)   \
    X(sinh) X(tanh) X(exp) X(exp2) X(expm1) X(log) X(log10) X(log1p) X(log2) X(logb) X(cbrt)     \
    X(sqrt) X(ceil) X(floor) X(nearbyint) X(rint) X(round) X(trunc)
#define TWO(X) X(atan2) X(copysign) X(fdim) X(fmod) X(hypot) X(pow) X(remainder)

#define CHOICE(X) X(fmax) X(fmin)

#define DECLARE(name) FR(name); FR(name##f); FR(name##l);
ONE(DECLARE)
TWO(DECLARE)
CHOICE(DECLARE)
FR(fma);
FR(frexp);
FR(ilogb);
FR(ldexp);
FR(lrint);
FR(lround);
FR(modf);
FR(nextafter);
FR(nextafterl);

static double any_double(void)
{
    static const double special[] = {
        0.0, -0.0, 1, -1, INFINITY, -INFINITY, NAN, 0.5, -0.5, 2, 1.5, 2.5, -2.5, 5e-324,
        1.7976931348623157e308, 1e22, M_PI, M_PI_2, 709.78, -745.1, 10, 3,
    };
    union { uint64_t bits; double value; } u;
    double fraction = ldexp((double)(int64_t)random_bits(), -63);

    switch (random_below(8)) {
    case 0:  u.bits = random_bits(); return u.value;
    case 1:  return (double)((int64_t)random_below(2001) - 1000);
    case 2:  return (double)((int64_t)random_below(2000001) - 1000000) / 1000;
    case 3:  return fraction;
    case 4:  return ldexp(fraction, (int)random_below(12));
    case 5:  return ldexp(fraction, -(int)random_below(40));
    case 6:  return PICK(special);
    default: return (double)random_below(100000) / (double)(1 + random_below(1000));
    }
}

/* How far `value` is from `exact`, in units of the last of its `bits` bits. */
static double distance(double value, long double exact, double rounded, int bits, int smallest)
{
    int exponent;

    if (isnan(value) || isnan(rounded) || isinf(value) || isinf(rounded))
        return (isnan(value) && isnan(rounded)) || value == rounded ? 0 : INFINITY;
    if (value == 0 && rounded == 0)
        return signbit(value) == signbit(rounded) ? 0 : INFINITY;
    frexp(rounded, &exponent);
    if (exponent < smallest)
        exponent = smallest;
    return (double)fabsl((value - exact) / ldexpl(1, exponent - bits));
}

static void same(const char *name, double x, double y, double value, long double exact)
{
    double far = distance(value, exact, (double)exact, 53, -1021);

    CHECK(far <= ALLOWED, "%s(%a, %a) is %a, and not %La: %.3g", name, x, y, value, exact, far);
}

static void same_float(const char *name, double x, double y, float value, long double exact)
{
    double far = distance(value, exact, (float)exact, 24, -125);

    CHECK(far <= ALLOWED, "%sf(%a, %a) is %a, and not %La: %.3g", name, x, y, value, exact, far);
}

static void one_argument(double x)
{
    float f = (float)x;

#define COMPARE(name)                                     \
    same(#name, x, 0, fr_##name(x), name##l(x));          \
    same_float(#name, f, 0, fr_##name##f(f), name##l(f));
    ONE(COMPARE)
#undef COMPARE
}

static void two_arguments(double x, double y)
{
    float f = (float)x, g = (float)y;

#define COMPARE(name)                                        \
    same(#name, x, y, fr_##name(x, y), name##l(x, y));       \
    same_float(#name, f, g, fr_##name##f(f, g), name##l(f, g));
    TWO(COMPARE)
    /* C does not say which of 0 and -0 is larger. A small double is 0 as a float. */
    if (f != 0 || g != 0) {
        CHOICE(COMPARE)
    }
#undef COMPARE
}

static bool equal(double a, double b)
{
    return (isnan(a) && isnan(b)) || !memcmp(&a, &b, sizeof(a));
}

/* Those that are exact. */
static void parts(double x, double y)
{
    long double wide = ldexpl((long double)random_bits(), (int)random_below(32000) - 16500);
    double z = random_below(2) ? any_double()
                               : -x * y * (1 + ldexp((double)random_below(5), -52));
    int by = (int)random_below(2200) - 1100, e = 0, f = 0;
    double whole_a, whole_b;

    CHECK(equal(fr_fma(x, y, z), fma(x, y, z)), "fma(%a, %a, %a)", x, y, z);
    CHECK(equal(fr_ldexp(x, by), ldexp(x, by)), "ldexp(%a, %d)", x, by);
    CHECK(equal(fr_nextafter(x, y), nextafter(x, y)), "nextafter(%a, %a)", x, y);
    CHECK(equal(fr_frexp(x, &e), frexp(x, &f)) && (!isfinite(x) || e == f), "frexp(%a)", x);
    CHECK(equal(fr_modf(x, &whole_a), modf(x, &whole_b)) && equal(whole_a, whole_b), "modf(%a)", x);
    if (!isnan(x))
        CHECK(fr_ilogb(x) == ilogb(x), "ilogb(%a)", x);
    if (fabs(x) < 9e18)
        CHECK(fr_lrint(x) == lrint(x) && fr_lround(x) == lround(x), "lrint or lround(%a)", x);
    if (!isnan(y))
        CHECK(fr_nextafterl(wide, y) == nextafterl(wide, y), "nextafterl(%La, %a)", wide, y);
}

int main(int argc, char **argv)
{
    for (long rounds = start(argc, argv); rounds > 0; rounds--) {
        double x = any_double(), y = any_double();

        one_argument(x);
        two_arguments(x, y);
        parts(x, y);
    }
    return finish();
}
