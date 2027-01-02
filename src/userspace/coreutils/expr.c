/*
 * expr.c - calculate and compare. Every operand and operator is an argument of its own.
 */
#include "util.h"
#include <args.h>
#include <errno.h>
#include <regex.h>
#include <stdarg.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum { IS_TRUE, IS_FALSE, IS_WRONG, IS_BROKEN };    /* exit statuses */

/* All values are text. What was calculated is a number that became text again. */
struct value {
    char *text;
};

static char **words;            /* those that are left, up to a NULL */

static const struct arg_program program = {
    .name = "expr", .operands = "expression...",
    .summary = "Calculate and compare. From the loosest to the tightest:\n"
               "  a | b           a if that is not empty or 0, or else b\n"
               "  a & b           a if neither is empty or 0, or else 0\n"
               "  a < b           also <= = != >= >, by number if both are one\n"
               "  a + b  a - b\n"
               "  a * b  a / b  a % b\n"
               "  text : pattern  what the group in the pattern matches, or how much it matches\n"
               "  match text pattern, substr text start length, index text letters, length text\n"
               "  + word          the word, also if it is an operator\n"
               "  (a)",
    .command = true, .negative = true, .failure = IS_WRONG,
};

static struct value parse_or(bool counts);

static _Noreturn void wrong(const char *format, ...)
{
    va_list args;

    fputs("expr: ", stderr);
    va_start(args, format);
    vfprintf(stderr, format, args);
    va_end(args);
    fputc('\n', stderr);
    exit(IS_WRONG);
}

static struct value from_text(const char *text, size_t length)
{
    struct value v = { cu_allocate(length + 1) };

    memcpy(v.text, text, length);
    v.text[length] = '\0';
    return v;
}

static struct value from_number(intmax_t n)
{
    char text[32];

    return from_text(text, (size_t)snprintf(text, sizeof(text), "%jd", n));
}

static bool is_number(const char *text, intmax_t *n)
{
    const char *digits = text + (*text == '-');

    if (!*digits || digits[strspn(digits, "0123456789")])
        return false;
    errno = 0;
    *n = strtoimax(text, NULL, 10);
    if (errno)
        wrong("%s is too large", text);
    return true;
}

static bool is_empty(struct value v)
{
    const char *digits = v.text + (*v.text == '-');

    return !*v.text || (*digits && !digits[strspn(digits, "0")]);
}

static bool take(const char *word)
{
    if (!*words || strcmp(*words, word))
        return false;
    words++;
    return true;
}

static const char *next_word(void)
{
    if (!*words)
        wrong("something is missing after '%s'", words[-1]);
    return *words++;
}

/* -------------------------------------------------------------- functions ---- */

/* How many characters the first `length` bytes are. */
static size_t characters(const char *text, size_t length)
{
    size_t n = 0;

    while (length) {
        int size = mblen(text, length);

        size = size > 0 ? size : 1;
        text += size;
        length -= (size_t)size;
        n++;
    }
    return n;
}

/* Where the character with this number starts, or the end. */
static const char *character_at(const char *text, intmax_t number)
{
    while (number-- > 0 && *text) {
        int size = mblen(text, MB_CUR_MAX);

        text += size > 0 ? size : 1;
    }
    return text;
}

static struct value match(const char *text, const char *pattern)
{
    char *anchored = cu_allocate(strlen(pattern) + 2), message[128];
    regmatch_t found[2] = { { -1, -1 }, { -1, -1 } };
    struct value result;
    regex_t regex;
    int error;

    /* It has to match from the start. A ^ that is there already does no harm. */
    sprintf(anchored, "%s%s", *pattern == '^' ? "" : "^", pattern);
    error = regcomp(&regex, anchored, 0);
    free(anchored);
    if (error) {
        regerror(error, &regex, message, sizeof(message));
        wrong("%s: %s", pattern, message);
    }
    error = regexec(&regex, text, 2, found, 0);
    if (regex.re_nsub)
        result = !error && found[1].rm_so >= 0
                     ? from_text(text + found[1].rm_so, (size_t)(found[1].rm_eo - found[1].rm_so))
                     : from_text("", 0);
    else
        result = from_number(error ? 0 : (intmax_t)characters(text, (size_t)found[0].rm_eo));
    regfree(&regex);
    return result;
}

static struct value substring(const char *text, const char *start, const char *length)
{
    intmax_t first, count;
    const char *from;

    if (!is_number(start, &first) || !is_number(length, &count) || first <= 0 || count <= 0)
        return from_text("", 0);
    from = character_at(text, first - 1);
    return from_text(from, (size_t)(character_at(from, count) - from));
}

/* Where the first of these letters is, counted from 1, or 0. */
static struct value first_of(const char *text, const char *letters)
{
    intmax_t place = 0;

    while (*text) {
        const char *next = character_at(text, 1);

        place++;
        for (const char *l = letters; *l; l = character_at(l, 1))
            if (character_at(l, 1) - l == next - text && !memcmp(l, text, (size_t)(next - text)))
                return from_number(place);
        text = next;
    }
    return from_number(0);
}

/* ------------------------------------------------------------ the grammar ---- */

/* In all of these, `counts` is false for what is read but has no effect, because of | or &. */

static struct value parse_simple(bool counts)
{
    struct value a, b, c, result;

    if (take("+")) {
        const char *word = next_word();

        return from_text(word, strlen(word));
    }
    if (take("(")) {
        result = parse_or(counts);
        if (!take(")"))
            wrong("a ')' is missing after '%s'", words[-1]);
        return result;
    }
    if (*words && !strcmp(*words, ")"))
        wrong("there is a ')' too much");
    if (take("length")) {
        a = parse_simple(counts);
        result = from_number((intmax_t)characters(a.text, strlen(a.text)));
        free(a.text);
        return result;
    }
    if (*words && (!strcmp(*words, "match") || !strcmp(*words, "index"))) {
        bool is_match = **words++ == 'm';

        a = parse_simple(counts);
        b = parse_simple(counts);
        result = !counts ? from_number(0)
                         : is_match ? match(a.text, b.text) : first_of(a.text, b.text);
        free(a.text);
        free(b.text);
        return result;
    }
    if (take("substr")) {
        a = parse_simple(counts);
        b = parse_simple(counts);
        c = parse_simple(counts);
        result = substring(a.text, b.text, c.text);
        free(a.text);
        free(b.text);
        free(c.text);
        return result;
    }
    {
        const char *word = next_word();

        return from_text(word, strlen(word));
    }
}

static struct value parse_match(bool counts)
{
    struct value a = parse_simple(counts);

    while (take(":")) {
        struct value b = parse_simple(counts), result;

        result = counts ? match(a.text, b.text) : from_number(0);
        free(a.text);
        free(b.text);
        a = result;
    }
    return a;
}

static intmax_t calculate(intmax_t a, char operator, intmax_t b)
{
    intmax_t result;
    bool overflow = false;

    switch (operator) {
    case '+': overflow = __builtin_add_overflow(a, b, &result); break;
    case '-': overflow = __builtin_sub_overflow(a, b, &result); break;
    case '*': overflow = __builtin_mul_overflow(a, b, &result); break;
    default:
        if (!b)
            wrong("division by zero");
        /* The one case that does not fit, which the processor does not survive. */
        if (b == -1 && operator == '%')
            return 0;
        if (b == -1)
            return calculate(0, '-', a);
        result = operator == '/' ? a / b : a % b;
    }
    if (overflow)
        wrong("the result is too large");
    return result;
}

static bool is_one_of(const char *word, const char *letters)
{
    return word && word[0] && !word[1] && strchr(letters, *word);
}

static struct value parse_numbers(bool counts, const char *operators,
                                  struct value (*parse_operand)(bool counts))
{
    struct value a = parse_operand(counts);

    while (is_one_of(*words, operators)) {
        char operator = **words++;
        struct value b = parse_operand(counts);
        intmax_t x = 0, y = 1;

        if (counts && (!is_number(a.text, &x) || !is_number(b.text, &y)))
            wrong("'%s' is not a number", is_number(a.text, &x) ? b.text : a.text);
        free(a.text);
        free(b.text);
        a = from_number(counts ? calculate(x, operator, y) : 0);
    }
    return a;
}

static struct value parse_product(bool counts)
{
    return parse_numbers(counts, "*/%", parse_match);
}

static struct value parse_sum(bool counts)
{
    return parse_numbers(counts, "+-", parse_product);
}

static struct value parse_comparison(bool counts)
{
    static const struct {
        const char *word;
        bool less, equal, more;
    } operators[] = {
        { "<", true, false, false }, { "<=", true, true, false }, { "=", false, true, false },
        { "==", false, true, false }, { "!=", true, false, true }, { ">=", false, true, true },
        { ">", false, false, true },
    };
    struct value a = parse_sum(counts);

    for (size_t i = 0; i < sizeof(operators) / sizeof(operators[0]); i++) {
        struct value b;
        intmax_t x, y;
        int order;

        if (!take(operators[i].word))
            continue;
        b = parse_sum(counts);
        order = is_number(a.text, &x) && is_number(b.text, &y) ? (x > y) - (x < y)
                                                                : strcoll(a.text, b.text);
        free(a.text);
        free(b.text);
        a = from_number(order < 0 ? operators[i].less
                                  : order ? operators[i].more : operators[i].equal);
        i = (size_t)-1;             /* there can be another one */
    }
    return a;
}

static struct value parse_and(bool counts)
{
    struct value a = parse_comparison(counts);

    while (take("&")) {
        struct value b = parse_comparison(counts && !is_empty(a));

        if (is_empty(a) || is_empty(b)) {
            free(a.text);
            a = from_number(0);
        }
        free(b.text);
    }
    return a;
}

static struct value parse_or(bool counts)
{
    struct value a = parse_and(counts);

    while (take("|")) {
        struct value b = parse_and(counts && is_empty(a));

        if (is_empty(a)) {
            free(a.text);
            a = is_empty(b) ? from_number(0) : from_text(b.text, strlen(b.text));
        }
        free(b.text);
    }
    return a;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    struct value result;
    bool empty;

    if (!count)
        args_fail(&program, "there is nothing to calculate");
    words = argv;
    result = parse_or(true);
    if (*words)
        wrong("there is something after the end: '%s'", *words);
    puts(result.text);
    empty = is_empty(result);
    free(result.text);
    return cu_finish("expr", empty ? IS_FALSE : IS_TRUE, IS_BROKEN);
}
