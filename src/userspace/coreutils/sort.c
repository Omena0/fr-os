/*
 * sort.c - put lines in order.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

/* How to compare, for all of the line or for one key. */
struct rule {
    bool numbers, sizes, any_case, reverse, skip_blanks, only_text, versions;
};

struct key {
    struct key *next;
    long first_field, first_char;       /* from 1 */
    long last_field, last_char;         /* 0: up to the end */
    struct rule rule;
    bool has_rule;
};

struct line {
    const char *text;
    size_t length;
};

static struct rule rule;
static struct key *keys, **last_key = &keys;
static bool unique, stable, check, zero_ends;
static const char *output, *separator;
static struct line *lines;
static size_t line_count, line_room;

static void add_key(const char *text);

static const struct arg_option options[] = {
    ARG_FLAG('n', "numeric-sort", &rule.numbers, "by the number at the start"),
    ARG_FLAG('h', "human-numeric-sort", &rule.sizes, "by sizes such as 2K and 1.5G"),
    ARG_FLAG('V', "version-sort", &rule.versions, "numbers inside of text as numbers"),
    ARG_FLAG('f', "ignore-case", &rule.any_case, "small and capital letters are the same"),
    ARG_FLAG('b', "ignore-leading-blanks", &rule.skip_blanks, "without the blanks ahead"),
    ARG_FLAG('d', "dictionary-order", &rule.only_text, "only letters, digits and blanks count"),
    ARG_FLAG('r', "reverse", &rule.reverse, "the other way round"),
    ARG_CALL('k', "key", add_key, "KEY", "by fields: 2, 2,3 or 2.1n,2.4. There can be several"),
    ARG_STRING('t', "field-separator", &separator, "C", "the character between fields"),
    ARG_FLAG('u', "unique", &unique, "only the first of lines that are the same"),
    ARG_FLAG('s', "stable", &stable, "keep the order of those that are the same"),
    ARG_FLAG('c', "check", &check, "only look whether they are in order"),
    ARG_STRING('o', "output", &output, "FILE", "write there, which can be a file that is read"),
    ARG_FLAG('z', "zero-terminated", &zero_ends, "lines end with a 0 and not a newline"),
    ARG_END
};

static const struct arg_program program = {
    .name = "sort", .operands = "[file...]", .summary = "Put lines in order.",
    .options = options,
};

/* ------------------------------------------------------------------ keys --- */

/* A field and what may follow it. `s` moves on. */
static void parse_position(const char **s, long *field, long *character, struct key *key)
{
    char *end;

    *field = strtol(*s, &end, 10);
    if (end == *s || *field < 1)
        args_fail(&program, "%s is not a field", *s);
    if (*end == '.')
        *character = strtol(end + 1, &end, 10);
    for (; *end && *end != ','; end++) {
        key->has_rule = true;
        switch (*end) {
        case 'n': key->rule.numbers = true; break;
        case 'h': key->rule.sizes = true; break;
        case 'V': key->rule.versions = true; break;
        case 'f': key->rule.any_case = true; break;
        case 'b': key->rule.skip_blanks = true; break;
        case 'd': key->rule.only_text = true; break;
        case 'r': key->rule.reverse = true; break;
        default: args_fail(&program, "%c is no way to sort", *end);
        }
    }
    *s = end;
}

static void add_key(const char *text)
{
    struct key *key = cu_allocate(sizeof(*key));

    memset(key, 0, sizeof(*key));
    key->first_char = 1;
    parse_position(&text, &key->first_field, &key->first_char, key);
    if (*text == ',') {
        text++;
        parse_position(&text, &key->last_field, &key->last_char, key);
    }
    *last_key = key;
    last_key = &key->next;
}

static bool is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\n';
}

/* Where a field starts. Blanks ahead of one are part of it, unless there is a separator. */
static const char *find_field(const char *s, const char *end, long field)
{
    while (--field > 0 && s < end) {
        if (separator) {
            while (s < end && *s != *separator)
                s++;
            s += s < end;
        } else {
            while (s < end && is_blank(*s))
                s++;
            while (s < end && !is_blank(*s))
                s++;
        }
    }
    return s;
}

static const char *end_of_field(const char *s, const char *end)
{
    while (!separator && s < end && is_blank(*s))
        s++;
    while (s < end && (separator ? *s != *separator : !is_blank(*s)))
        s++;
    return s;
}

static struct line find_key(const struct key *key, const struct rule *how, struct line line)
{
    const char *end = line.text + line.length, *from, *to = end;

    from = find_field(line.text, end, key->first_field);
    while (how->skip_blanks && from < end && is_blank(*from))
        from++;
    from += key->first_char - 1 < end - from ? key->first_char - 1 : end - from;
    if (key->last_field) {
        to = find_field(line.text, end, key->last_field);
        if (!key->last_char) {
            to = end_of_field(to, end);
        } else {
            while (how->skip_blanks && to < end && is_blank(*to))
                to++;
            to += key->last_char < end - to ? key->last_char : end - to;
        }
    }
    return (struct line){ from, to > from ? (size_t)(to - from) : 0 };
}

/* ------------------------------------------------------------- comparing --- */

/* A number of any length, in pieces. */
struct number {
    bool negative;
    const char *digits, *fraction;
    size_t count, fraction_count;       /* without zeros at the outer ends */
    int unit;
};

static struct number read_number(struct line line)
{
    static const char units[] = "KMGTPEZY";
    const char *s = line.text, *end = s + line.length, *unit;
    struct number n = { 0 };

    while (s < end && is_blank(*s))
        s++;
    if (s < end && *s == '-') {
        n.negative = true;
        s++;
    }
    while (s < end && *s == '0')
        s++;
    for (n.digits = s; s < end && isdigit((unsigned char)*s); s++)
        n.count++;
    if (s < end && *s == '.') {
        n.fraction = ++s;
        for (; s < end && isdigit((unsigned char)*s); s++)
            if (*s != '0')
                n.fraction_count = (size_t)(s - n.fraction) + 1;
    }
    unit = s < end && *s ? strchr(units, *s == 'k' ? 'K' : *s) : NULL;
    n.unit = unit ? (int)(unit - units) + 1 : 0;
    return n;
}

static int compare_texts(const char *a, size_t n, const char *b, size_t m)
{
    int result = memcmp(a, b, n < m ? n : m);

    return result ? result : (n > m) - (n < m);
}

static int compare_numbers(struct line a, struct line b, bool with_units)
{
    struct number x = read_number(a), y = read_number(b);
    bool x_is_0 = !x.count && !x.fraction_count, y_is_0 = !y.count && !y.fraction_count;
    int result = 0;

    x.negative = x.negative && !x_is_0;
    y.negative = y.negative && !y_is_0;
    if (x.negative != y.negative)
        return x.negative ? -1 : 1;
    if (x_is_0 || y_is_0)
        return x.negative ? x_is_0 - y_is_0 : y_is_0 - x_is_0;
    if (with_units)
        result = (x.unit > y.unit) - (x.unit < y.unit);
    if (!result)
        result = (x.count > y.count) - (x.count < y.count);
    if (!result)
        result = memcmp(x.digits, y.digits, x.count);
    if (!result)
        result = compare_texts(x.fraction_count ? x.fraction : "", x.fraction_count,
                               y.fraction_count ? y.fraction : "", y.fraction_count);
    return x.negative ? -result : result;
}

/* Digits are compared as numbers, and what is between them as text. */
static int compare_versions(struct line a, struct line b)
{
    size_t i = 0, j = 0;

    while (i < a.length && j < b.length) {
        if (isdigit((unsigned char)a.text[i]) && isdigit((unsigned char)b.text[j])) {
            size_t n = 0, m = 0;
            int result;

            while (i < a.length && a.text[i] == '0')
                i++;
            while (j < b.length && b.text[j] == '0')
                j++;
            while (i + n < a.length && isdigit((unsigned char)a.text[i + n]))
                n++;
            while (j + m < b.length && isdigit((unsigned char)b.text[j + m]))
                m++;
            result = n != m ? (n > m) - (n < m) : memcmp(a.text + i, b.text + j, n);
            if (result)
                return result;
            i += n;
            j += m;
        } else if (a.text[i] != b.text[j]) {
            return (unsigned char)a.text[i] - (unsigned char)b.text[j];
        } else {
            i++;
            j++;
        }
    }
    return (i < a.length) - (j < b.length);
}

static int next_character(const struct rule *how, struct line line, size_t *at)
{
    while (*at < line.length) {
        unsigned char c = (unsigned char)line.text[(*at)++];

        if (!how->only_text || isalnum(c) || is_blank((char)c))
            return how->any_case ? toupper(c) : c;
    }
    return -1;
}

static int compare_by(const struct rule *how, struct line a, struct line b)
{
    size_t i = 0, j = 0;
    int x, y;

    if (how->numbers || how->sizes)
        return compare_numbers(a, b, how->sizes);
    while (how->skip_blanks && a.length && is_blank(*a.text))
        a.text++, a.length--;
    while (how->skip_blanks && b.length && is_blank(*b.text))
        b.text++, b.length--;
    if (how->versions)
        return compare_versions(a, b);
    if (!how->any_case && !how->only_text)
        return compare_texts(a.text, a.length, b.text, b.length);
    do {
        x = next_character(how, a, &i);
        y = next_character(how, b, &j);
    } while (x == y && x >= 0);
    return x - y;
}

/* By the keys, or else all of the line. */
static int compare_keys(const struct line *a, const struct line *b)
{
    if (!keys) {
        int result = compare_by(&rule, *a, *b);

        return rule.reverse ? -result : result;
    }
    for (const struct key *key = keys; key; key = key->next) {
        const struct rule *how = key->has_rule ? &key->rule : &rule;
        int result = compare_by(how, find_key(key, how, *a), find_key(key, how, *b));

        if (result)
            return how->reverse ? -result : result;
    }
    return 0;
}

static int compare(const struct line *a, const struct line *b)
{
    int result = compare_keys(a, b);

    if (result || stable || unique)
        return result;
    result = compare_texts(a->text, a->length, b->text, b->length);
    return rule.reverse ? -result : result;
}

/* Merge sort, which keeps the order of lines that are the same. qsort() does not. */
static void sort_lines(struct line *from, struct line *buffer, size_t count)
{
    size_t half = count / 2, i = 0, j = half, out = 0;

    if (count < 2)
        return;
    sort_lines(from, buffer, half);
    sort_lines(from + half, buffer, count - half);
    if (compare(&from[half - 1], &from[half]) <= 0)
        return;
    memcpy(buffer, from, half * sizeof(*from));
    while (i < half && j < count)
        from[out++] = compare(&buffer[i], &from[j]) <= 0 ? buffer[i++] : from[j++];
    memcpy(from + out, buffer + i, (half - i) * sizeof(*from));
}

static void read_lines(FILE *file, const char *name)
{
    char end = zero_ends ? '\0' : '\n', *text, *stop;
    size_t length;

    (void)name;
    text = cu_read_all(file, &length);          /* which the lines point to */
    for (stop = text + length; text < stop;) {
        char *next = memchr(text, end, (size_t)(stop - text));

        if (!next)
            next = stop;
        if (line_count == line_room)
            lines = cu_resize(lines, (line_room = line_room ? 2 * line_room : 256) *
                                         sizeof(*lines));
        lines[line_count++] = (struct line){ text, (size_t)(next - text) };
        text = next + 1;
    }
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    struct line *buffer;

    if (separator && !strcmp(separator, "\\0"))
        separator = "";
    else if (separator && strlen(separator) != 1)
        args_fail(&program, "-t needs a single character");
    if (cu_each_file("sort", count, argv, read_lines))
        return 2;
    if (check) {
        for (size_t i = 1; i < line_count; i++) {
            int result = compare(&lines[i - 1], &lines[i]);

            if (result > 0 || (unique && !result)) {
                fprintf(stderr, "sort: line %zu is not in order: %.*s\n", i + 1,
                        (int)lines[i].length, lines[i].text);
                return 1;
            }
        }
        return 0;
    }
    buffer = cu_allocate((line_count / 2 + 1) * sizeof(*buffer));
    sort_lines(lines, buffer, line_count);
    if (output && !freopen(output, "w", stdout)) {
        cu_perror("sort", output);
        return 2;
    }
    for (size_t i = 0; i < line_count; i++) {
        if (unique && i && !compare_keys(&lines[i - 1], &lines[i])) {
            lines[i] = lines[i - 1];
            continue;
        }
        fwrite(lines[i].text, 1, lines[i].length, stdout);
        putchar(zero_ends ? '\0' : '\n');
    }
    return cu_finish("sort", 0, 2);
}
