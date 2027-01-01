/*
 * head.c - the first part of files.
 */
#include "util.h"
#include <args.h>
#include <stdlib.h>
#include <string.h>

static const char *lines_text, *bytes_text;
static long amount = 10;
static bool quiet, verbose, all_but, with_titles;

static const struct arg_option options[] = {
    ARG_STRING('n', "lines", &lines_text, "N", "so many lines, or with -N all but the last N"),
    ARG_STRING('c', "bytes", &bytes_text, "N", "so many bytes, or with -N all but the last N"),
    ARG_FLAG('q', "quiet", &quiet, "no names of files"),
    ARG_FLAG('v', "verbose", &verbose, "the name also of a single file"),
    ARG_END
};

static const struct arg_program program = {
    .name = "head", .operands = "[file...]",
    .summary = "Print the first 10 lines of each file.",
    .options = options, .digits = &amount, .failure = 1,
};

static void first_lines(FILE *file)
{
    char *line = NULL;
    size_t size = 0;
    ssize_t length;

    for (long i = 0; i < amount && (length = getline(&line, &size, file)) > 0; i++)
        fwrite(line, 1, (size_t)length, stdout);
    free(line);
}

static void first_bytes(FILE *file)
{
    char buf[4096];
    size_t n;

    for (long left = amount; left > 0; left -= (long)n) {
        n = fread(buf, 1, left < (long)sizeof(buf) ? (size_t)left : sizeof(buf), file);
        if (!n)
            break;
        fwrite(buf, 1, n, stdout);
    }
}

/* Everything has to be read before it is known where the last part starts. */
static void all_but_last(FILE *file)
{
    size_t length, end;
    char *text = cu_read_all(file, &length);

    if (bytes_text)
        end = length > (size_t)amount ? length - (size_t)amount : 0;
    else
        end = cu_last_lines(text, length, amount);
    fwrite(text, 1, end, stdout);
    free(text);
}

static void print(FILE *file, const char *name)
{
    static bool printed;

    if (with_titles)
        printf("%s==> %s <==\n", printed ? "\n" : "", name);
    printed = true;
    if (all_but)
        all_but_last(file);
    else if (bytes_text)
        first_bytes(file);
    else
        first_lines(file);
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    const char *text = bytes_text ? bytes_text : lines_text;

    if (text) {
        all_but = *text == '-';
        if (!args_number(text + all_but, &amount))
            args_fail(&program, "%s is not a number", text);
    }
    with_titles = (count > 1 || verbose) && !quiet;
    return cu_each_file("head", count, argv, print);
}
