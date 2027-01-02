/*
 * math.h - functions on floating-point numbers.
 *
 * They are computed with the 64 bits that the processor has for a long double, so the error of a
 * double is hardly more than that of rounding it. For a long double it can be some of the last
 * bits. Errors are seen in the result (NaN or infinity), and errno stays as it is.
 */
#ifndef MATH_H
#define MATH_H

#ifdef __cplusplus
extern "C" {
#endif

typedef double double_t;
typedef float float_t;

#define HUGE_VAL  __builtin_huge_val()
#define HUGE_VALF __builtin_huge_valf()
#define HUGE_VALL __builtin_huge_vall()
#define INFINITY  __builtin_inff()
#define NAN       __builtin_nanf("")

#define M_E        2.7182818284590452354
#define M_LOG2E    1.4426950408889634074
#define M_LOG10E   0.43429448190325182765
#define M_LN2      0.69314718055994530942
#define M_LN10     2.30258509299404568402
#define M_PI       3.14159265358979323846
#define M_PI_2     1.57079632679489661923
#define M_PI_4     0.78539816339744830962
#define M_1_PI     0.31830988618379067154
#define M_2_PI     0.63661977236758134308
#define M_2_SQRTPI 1.12837916709551257390
#define M_SQRT2    1.41421356237309504880
#define M_SQRT1_2  0.70710678118654752440

#define FP_NAN       0
#define FP_INFINITE  1
#define FP_ZERO      2
#define FP_SUBNORMAL 3
#define FP_NORMAL    4

#define MATH_ERRNO     1
#define MATH_ERREXCEPT 2
#define math_errhandling 0

#define FP_ILOGB0   (-2147483647 - 1)
#define FP_ILOGBNAN (-2147483647 - 1)

#define fpclassify(x) \
    __builtin_fpclassify(FP_NAN, FP_INFINITE, FP_NORMAL, FP_SUBNORMAL, FP_ZERO, x)
#define isfinite(x) __builtin_isfinite(x)
#define isinf(x)    __builtin_isinf_sign(x)
#define isnan(x)    __builtin_isnan(x)
#define isnormal(x) __builtin_isnormal(x)
#define signbit(x)  __builtin_signbit(x)
#define isgreater(x, y)      __builtin_isgreater(x, y)
#define isgreaterequal(x, y) __builtin_isgreaterequal(x, y)
#define isless(x, y)         __builtin_isless(x, y)
#define islessequal(x, y)    __builtin_islessequal(x, y)
#define islessgreater(x, y)  __builtin_islessgreater(x, y)
#define isunordered(x, y)    __builtin_isunordered(x, y)

/* Each for a double, a float (sinf) and a long double (sinl). */
#define __MATH_1(name) double name(double); float name##f(float); long double name##l(long double);
#define __MATH_2(name)            \
    double name(double, double);  \
    float name##f(float, float);  \
    long double name##l(long double, long double);

__MATH_1(acos) __MATH_1(asin) __MATH_1(atan) __MATH_1(cos) __MATH_1(sin) __MATH_1(tan)
__MATH_1(acosh) __MATH_1(asinh) __MATH_1(atanh) __MATH_1(cosh) __MATH_1(sinh) __MATH_1(tanh)
__MATH_1(exp) __MATH_1(exp2) __MATH_1(expm1)
__MATH_1(log) __MATH_1(log10) __MATH_1(log1p) __MATH_1(log2) __MATH_1(logb)
__MATH_1(cbrt) __MATH_1(fabs) __MATH_1(sqrt)
__MATH_1(ceil) __MATH_1(floor) __MATH_1(nearbyint) __MATH_1(rint) __MATH_1(round) __MATH_1(trunc)
__MATH_2(atan2) __MATH_2(copysign) __MATH_2(fdim) __MATH_2(fmax) __MATH_2(fmin) __MATH_2(fmod)
__MATH_2(hypot) __MATH_2(nextafter) __MATH_2(pow) __MATH_2(remainder)

#undef __MATH_1
#undef __MATH_2

double frexp(double x, int *exponent);
float frexpf(float x, int *exponent);
long double frexpl(long double x, int *exponent);
double ldexp(double x, int exponent);
float ldexpf(float x, int exponent);
long double ldexpl(long double x, int exponent);
double scalbn(double x, int exponent);
float scalbnf(float x, int exponent);
long double scalbnl(long double x, int exponent);
double scalbln(double x, long exponent);
int ilogb(double x);
int ilogbf(float x);
int ilogbl(long double x);
double modf(double x, double *whole);
float modff(float x, float *whole);
long double modfl(long double x, long double *whole);
double fma(double x, double y, double z);
double nan(const char *text);
float nanf(const char *text);
long double nanl(const char *text);

long lrint(double x);
long lrintf(float x);
long lrintl(long double x);
long lround(double x);
long lroundf(float x);
long lroundl(long double x);
long long llrint(double x);
long long llround(double x);

/* Both at once. */
void sincos(double x, double *sine, double *cosine);

#ifdef __cplusplus
}
#endif

#endif /* MATH_H */
