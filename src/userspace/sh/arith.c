/*
 * arith.c - whole numbers, as in $(( )).
 *
 * Everything is calculated while it is read. What && || and ?: do not need is read with
 * `skipping` set, so that it changes no variables and may divide by zero.
 */
#include <ctype.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh.h"

#define MAX_DEPTH 64            /* of variables whose value is an expression */

struct calculation {
    const char *s;
    unsigned skipping;
    bool failed;
};

static unsigned depth;

static long parse_comma(struct calculation *c);
static long parse_assignment(struct calculation *c);
static long parse_unary(struct calculation *c);

static void skip_space(struct calculation *c)
{
    while (isspace((unsigned char)*c->s))
        c->s++;
}

static void problem(struct calculation *c, const char *what)
{
    if (!c->failed)
        fail("arithmetic: %s%s%s", what, *c->s ? " at " : "", c->s);
    c->failed = true;
    c->s = "";
}

/* Take this operator, if it is the next one and not the start of a longer one. */
static bool take(struct calculation *c, const char *operator, const char *not_before)
{
    size_t length = strlen(operator);

    skip_space(c);
    if (strncmp(c->s, operator, length) ||
        (c->s[length] && strchr(not_before, c->s[length])))
        return false;
    c->s += length;
    return true;
}

static long value_of(struct calculation *c, const char *name)
{
    const char *value = var_get(name);
    char *end;
    long n;

    if (!value || !*value) {
        if (!value && shell.no_unset && !c->skipping)
            fail("%s: parameter not set", name);
        return 0;
    }
    n = strtol(value, &end, 0);
    if (!*end)
        return n;
    if (depth == MAX_DEPTH) {
        problem(c, "a variable stands for itself");
        return 0;
    }
    return c->skipping ? 0 : arithmetic(value);
}

static void store(struct calculation *c, const char *name, long value)
{
    char number[24];

    if (c->skipping || c->failed)
        return;
    snprintf(number, sizeof(number), "%ld", value);
    var_set(name, number);
}

static long divide(struct calculation *c, long a, long b, bool rest)
{
    if (!b) {
        if (!c->skipping)
            problem(c, "division by zero");
        return 0;
    }
    if (b == -1)                /* the processor cannot do this with the lowest number */
        return rest ? 0 : (long)(0 - (unsigned long)a);
    return rest ? a % b : a / b;
}

static long power(struct calculation *c, long base, long exponent)
{
    unsigned long result = 1, factor = (unsigned long)base;

    if (exponent < 0) {
        problem(c, "an exponent is negative");
        return 0;
    }
    for (; exponent; exponent >>= 1, factor *= factor)
        if (exponent & 1)
            result *= factor;
    return (long)result;
}

static char *take_name(struct calculation *c)
{
    size_t length;
    char *name;

    skip_space(c);
    length = name_length(c->s);
    if (!length)
        return NULL;
    name = xstrndup(c->s, length);
    c->s += length;
    return name;
}

static long parse_number(struct calculation *c)
{
    char *end;
    long n, digits;

    if (!isdigit((unsigned char)*c->s)) {
        problem(c, *c->s ? "syntax error" : "something is missing");
        return 0;
    }
    n = (long)strtoul(c->s, &end, 0);
    if (*end == '#' && n >= 2 && n <= 36) {             /* 2#101 */
        digits = (long)strtoul(end + 1, &end, (int)n);
        n = digits;
    }
    c->s = end;
    if (isalnum((unsigned char)*end))
        problem(c, "bad number");
    return n;
}

static long parse_primary(struct calculation *c)
{
    char *name;
    long n;

    if (take(c, "(", "")) {
        n = parse_comma(c);
        if (!take(c, ")", ""))
            problem(c, "a ) is missing");
        return n;
    }
    name = take_name(c);
    if (!name)
        return parse_number(c);
    n = value_of(c, name);
    if (take(c, "++", ""))
        store(c, name, n + 1);
    else if (take(c, "--", ""))
        store(c, name, n - 1);
    free(name);
    return n;
}

static long parse_unary(struct calculation *c)
{
    int step = take(c, "++", "") ? 1 : take(c, "--", "") ? -1 : 0;
    long n;

    if (step) {
        char *name = take_name(c);

        if (!name) {
            /* --5 is the 5 of -(-5) */
            return parse_unary(c);
        }
        n = value_of(c, name) + step;
        store(c, name, n);
        free(name);
        return n;
    }
    if (take(c, "-", ""))
        return (long)(0 - (unsigned long)parse_unary(c));
    if (take(c, "+", ""))
        return parse_unary(c);
    if (take(c, "!", "="))
        return !parse_unary(c);
    if (take(c, "~", ""))
        return ~parse_unary(c);
    n = parse_primary(c);
    if (take(c, "**", ""))
        return power(c, n, parse_unary(c));
    return n;
}

enum { OP_MULTIPLY, OP_DIVIDE, OP_REST, OP_ADD, OP_SUBTRACT, OP_LEFT, OP_RIGHT, OP_LESS_EQUAL,
       OP_GREATER_EQUAL, OP_LESS, OP_GREATER, OP_EQUAL, OP_DIFFERENT, OP_BIT_AND, OP_XOR,
       OP_BIT_OR, OP_COUNT };

static const struct operator {
    const char *text;
    const char *not_before;
    int priority;
} operators[OP_COUNT] = {
    [OP_MULTIPLY] = { "*", "=", 8 }, [OP_DIVIDE] = { "/", "=", 8 }, [OP_REST] = { "%", "=", 8 },
    [OP_ADD] = { "+", "=", 7 }, [OP_SUBTRACT] = { "-", "=", 7 },
    [OP_LEFT] = { "<<", "=", 6 }, [OP_RIGHT] = { ">>", "=", 6 },
    [OP_LESS_EQUAL] = { "<=", "", 5 }, [OP_GREATER_EQUAL] = { ">=", "", 5 },
    [OP_LESS] = { "<", "<", 5 }, [OP_GREATER] = { ">", ">", 5 },
    [OP_EQUAL] = { "==", "", 4 }, [OP_DIFFERENT] = { "!=", "", 4 },
    [OP_BIT_AND] = { "&", "&=", 3 }, [OP_XOR] = { "^", "=", 2 }, [OP_BIT_OR] = { "|", "|=", 1 },
};

static long calculate(struct calculation *c, int operator, long a, long b)
{
    switch (operator) {
    case OP_MULTIPLY:       return (long)((unsigned long)a * (unsigned long)b);
    case OP_DIVIDE:         return divide(c, a, b, false);
    case OP_REST:           return divide(c, a, b, true);
    case OP_ADD:            return (long)((unsigned long)a + (unsigned long)b);
    case OP_SUBTRACT:       return (long)((unsigned long)a - (unsigned long)b);
    case OP_LEFT:           return (long)((unsigned long)a << (b & 63));
    case OP_RIGHT:          return a >> (b & 63);
    case OP_LESS_EQUAL:     return a <= b;
    case OP_GREATER_EQUAL:  return a >= b;
    case OP_LESS:           return a < b;
    case OP_GREATER:        return a > b;
    case OP_EQUAL:          return a == b;
    case OP_DIFFERENT:      return a != b;
    case OP_BIT_AND:        return a & b;
    case OP_XOR:            return a ^ b;
    default:                return a | b;
    }
}

/* Operators with two sides, of at least this priority. */
static long parse_binary(struct calculation *c, int priority)
{
    long left = parse_unary(c);
    int i;

    do {
        for (i = 0; i < OP_COUNT; i++) {
            if (operators[i].priority < priority ||
                !take(c, operators[i].text, operators[i].not_before))
                continue;
            left = calculate(c, i, left, parse_binary(c, operators[i].priority + 1));
            break;
        }
    } while (i < OP_COUNT && !c->failed);
    return left;
}

static long parse_and(struct calculation *c)
{
    long left = parse_binary(c, 1);

    while (take(c, "&&", "")) {
        long right;

        c->skipping += !left;
        right = parse_binary(c, 1);
        c->skipping -= !left;
        left = left && right;
    }
    return left;
}

static long parse_or(struct calculation *c)
{
    long left = parse_and(c);

    while (take(c, "||", "")) {
        long right;

        c->skipping += left != 0;
        right = parse_and(c);
        c->skipping -= left != 0;
        left = left || right;
    }
    return left;
}

static long parse_choice(struct calculation *c)
{
    long condition = parse_or(c), yes, no;

    if (!take(c, "?", ""))
        return condition;
    c->skipping += !condition;
    yes = parse_assignment(c);
    c->skipping -= !condition;
    if (!take(c, ":", ""))
        problem(c, "a : is missing");
    c->skipping += condition != 0;
    no = parse_assignment(c);
    c->skipping -= condition != 0;
    return condition ? yes : no;
}

static long parse_assignment(struct calculation *c)
{
    const char *start = c->s;
    char *name = take_name(c);
    long value = 0;
    bool found = false;

    if (name && take(c, "=", "=")) {
        value = parse_assignment(c);
        found = true;
    }
    for (int i = 0; name && !found && i < OP_COUNT; i++) {
        size_t length = strlen(operators[i].text);

        /* These already have a = in them. */
        if (operators[i].priority == 5 || operators[i].priority == 4)
            continue;
        skip_space(c);
        if (strncmp(c->s, operators[i].text, length) || c->s[length] != '=')
            continue;
        c->s += length + 1;
        value = value_of(c, name);
        value = calculate(c, i, value, parse_assignment(c));
        found = true;
    }
    if (found) {
        store(c, name, value);
    } else {
        c->s = start;
        value = parse_choice(c);
    }
    free(name);
    return value;
}

static long parse_comma(struct calculation *c)
{
    long value = parse_assignment(c);

    while (take(c, ",", ""))
        value = parse_assignment(c);
    return value;
}

long arithmetic(const char *expression)
{
    struct calculation c = { .s = expression };
    char *copy;
    long value;

    skip_space(&c);
    if (!*c.s)
        return 0;
    /* It can be the value of a variable, which changes here. */
    c.s = copy = xstrdup(c.s);
    depth++;
    value = parse_comma(&c);
    depth--;
    skip_space(&c);
    if (*c.s)
        problem(&c, "syntax error");
    free(copy);
    return c.failed ? 0 : value;
}
