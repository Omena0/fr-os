/* format_impl.h - what printf() and the conversion of floating-point numbers share. */
#ifndef FORMAT_IMPL_H
#define FORMAT_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* What stands between the % and the letter. */
struct format_spec {
    int width;
    int precision;              /* or -1 */
    bool left, zeros, plus, blank, alternate;
};

/* The 80 bits of the processor: the whole part of the mantissa is a bit of its own. */
union long_double_bits {
    long double value;
    struct {
        uint64_t mantissa;
        uint16_t exponent;      /* with the sign on top */
    };
};

/* Write a number as `letter` says, which is one of aefgAEFG. `is_long` only matters for a. */
void __format_float(const struct format_spec *spec, char letter, long double value, bool is_long,
                    void (*put)(void *context, const char *data, size_t size), void *context);

#endif /* FORMAT_IMPL_H */
