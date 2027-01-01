/*
 * seq.c - print numbers.
 */
#include "util.h"
#include <args.h>
#include <stdlib.h>
#include <string.h>

static const char *separator = "\n";
static bool same_width;

static const struct arg_option options[] = {
    ARG_STRING('s', "separator", &separator, "TEXT", "what is between them, not a newline"),
    ARG_FLAG('w', "equal-width", &same_width, "zeros ahead, so that all are as long"),
    ARG_END
};

static const struct arg_program program = {
    .name = "seq", .operands = "[first [step]] last",
    .summary = "Print the numbers from the first one, or 1, up to the last one.",
    .options = options, .min = 1, .max = 3, .negative = true,
    .failure = 1,
};

/* With decimal places it counts in units of the last one, so that nothing is rounded. */
static int places(const char *text)
{
    const char *point = strchr(text, '.');

    return point ? (int)strlen(point + 1) : 0;
}

static long long parse(const char *text, int decimals)
{
    const char *s = text + (*text == '-' || *text == '+');
    long long n = 0;
    int after = -1;

    if (!*s)
        args_fail(&program, "%s is not a number", text);
    for (; *s; s++) {
        if (*s == '.' && after < 0) {
            after = 0;
            continue;
        }
        if (*s < '0' || *s > '9' || __builtin_mul_overflow(n, 10, &n) ||
            __builtin_add_overflow(n, *s - '0', &n))
            args_fail(&program, "%s is not a number", text);
        after += after >= 0;
    }
    for (int i = after > 0 ? after : 0; i < decimals; i++)
        if (__builtin_mul_overflow(n, 10, &n))
            args_fail(&program, "%s is too large", text);
    return *text == '-' ? -n : n;
}

static int format(char *out, size_t size, long long n, int decimals, int width)
{
    unsigned long long value = n < 0 ? -(unsigned long long)n : (unsigned long long)n, unit = 1;
    int whole = width - (n < 0) - (decimals ? decimals + 1 : 0);

    for (int i = 0; i < decimals; i++)
        unit *= 10;
    if (!decimals)
        return snprintf(out, size, "%s%0*llu", n < 0 ? "-" : "", whole > 0 ? whole : 1, value);
    return snprintf(out, size, "%s%0*llu.%0*llu", n < 0 ? "-" : "", whole > 0 ? whole : 1,
                    value / unit, decimals, value % unit);
}

static int larger(int a, int b)
{
    return a > b ? a : b;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), decimals = 0, scale, width = 0;
    long long first, step, last, unit = 1;
    bool any = false;
    char text[64];

    /* All of them in the smallest unit, of which the last one does not decide what is printed. */
    for (int i = 0; i < count - 1; i++)
        decimals = larger(decimals, places(argv[i]));
    scale = larger(decimals, places(argv[count - 1]));
    for (int i = decimals; i < scale; i++)
        unit *= 10;
    first = parse(count > 1 ? argv[0] : "1", scale);
    step = parse(count > 2 ? argv[1] : "1", scale);
    last = parse(argv[count - 1], scale);
    if (!step)
        args_fail(&program, "the step cannot be 0");
    if (same_width)
        width = larger(format(text, sizeof(text), first / unit, decimals, 0),
                       format(text, sizeof(text), last / unit, decimals, 0));
    for (long long n = first; step > 0 ? n <= last : n >= last;) {
        if (any)
            fputs(separator, stdout);
        format(text, sizeof(text), n / unit, decimals, width);
        fputs(text, stdout);
        any = true;
        if (__builtin_add_overflow(n, step, &n))
            break;
    }
    if (any)
        putchar('\n');
    return cu_finish("seq", 0, 1);
}
