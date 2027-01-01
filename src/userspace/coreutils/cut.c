/*
 * cut.c - print parts of each line.
 */
#include "util.h"
#include <args.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>

enum { BYTES, CHARACTERS, FIELDS };

struct range {
    long first, last;
};

static const char *lists[3], *delimiter = "\t", *between;
static bool only_delimited, complement;
static struct range *ranges;
static size_t range_count;
static int kind;

static const struct arg_option options[] = {
    ARG_STRING('f', "fields", &lists[FIELDS], "LIST", "these fields, such as 1,3-5 or 2-"),
    ARG_STRING('c', "characters", &lists[CHARACTERS], "LIST", "these characters"),
    ARG_STRING('b', "bytes", &lists[BYTES], "LIST", "these bytes"),
    ARG_STRING('d', "delimiter", &delimiter, "C", "what is between fields. A tab otherwise"),
    ARG_STRING(0, "output-delimiter", &between, "TEXT", "what to print between them"),
    ARG_FLAG('s', "only-delimited", &only_delimited, "no lines without a delimiter"),
    ARG_FLAG(0, "complement", &complement, "all the others"),
    ARG_END
};

static const struct arg_program program = {
    .name = "cut", .operands = "[file...]", .summary = "Print parts of each line.",
    .options = options, .failure = 1,
};

static void parse_list(const char *list)
{
    while (*list) {
        struct range range = { 1, LONG_MAX };
        char *end = (char *)list;

        if (*list != '-')
            range.first = range.last = strtol(list, &end, 10);
        if (*end == '-') {
            const char *last = end + 1;

            range.last = strtol(last, &end, 10);
            if (end == last)
                range.last = last == list + 1 ? 0 : LONG_MAX;
        }
        if (range.first < 1 || range.last < range.first || (*end && *end != ','))
            args_fail(&program, "%s is no list", list);
        ranges = cu_resize(ranges, (range_count + 1) * sizeof(*ranges));
        ranges[range_count++] = range;
        list = *end ? end + 1 : end;
    }
}

static bool is_wanted(long n)
{
    for (size_t i = 0; i < range_count; i++)
        if (n >= ranges[i].first && n <= ranges[i].last)
            return !complement;
    return complement;
}

static void cut_fields(const char *line, size_t length)
{
    const char *end = line + length, *next;
    bool printed = false;

    if (!memchr(line, *delimiter, length)) {
        if (!only_delimited) {
            fwrite(line, 1, length, stdout);
            putchar('\n');
        }
        return;
    }
    for (long n = 1; line <= end; n++, line = next + 1) {
        next = memchr(line, *delimiter, (size_t)(end - line));
        if (!next)
            next = end;
        if (!is_wanted(n))
            continue;
        if (printed)
            fputs(between, stdout);
        fwrite(line, 1, (size_t)(next - line), stdout);
        printed = true;
    }
    putchar('\n');
}

static void cut_characters(const char *line, size_t length)
{
    bool printed = false, gap = false;
    long n = 0;

    for (size_t i = 0; i < length; i++) {
        if (kind == BYTES || (line[i] & 0xC0) != 0x80)
            n++;
        if (!is_wanted(n)) {
            gap = true;
            continue;
        }
        if (gap && printed && between)
            fputs(between, stdout);
        putchar(line[i]);
        printed = true;
        gap = false;
    }
    putchar('\n');
}

static void cut(FILE *file, const char *name)
{
    char *line = NULL;
    size_t size = 0;
    ssize_t length;

    (void)name;
    while ((length = getline(&line, &size, file)) > 0) {
        if (line[length - 1] == '\n')
            length--;
        (kind == FIELDS ? cut_fields : cut_characters)(line, (size_t)length);
    }
    free(line);
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), given = 0;
    static char single[2];

    for (int i = 0; i < 3; i++)
        if (lists[i]) {
            kind = i;
            given++;
        }
    if (given != 1)
        args_fail(&program, "it needs one of -b, -c and -f");
    if (strlen(delimiter) > 1)
        args_fail(&program, "-d needs a single character");
    parse_list(lists[kind]);
    single[0] = *delimiter;
    if (!between && kind == FIELDS)
        between = single;
    return cu_each_file("cut", count, argv, cut);
}
