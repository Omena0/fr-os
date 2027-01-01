/*
 * uniq.c - leave out lines that are the same as the one before.
 */
#include "util.h"
#include <args.h>
#include <string.h>

static bool counts, only_repeated, only_single, any_case;
static long skip_fields, skip_chars, most_chars = -1;

static const struct arg_option options[] = {
    ARG_FLAG('c', "count", &counts, "how often each line came"),
    ARG_FLAG('d', "repeated", &only_repeated, "only lines that came several times"),
    ARG_FLAG('u', "unique", &only_single, "only lines that came once"),
    ARG_FLAG('i', "ignore-case", &any_case, "small and capital letters are the same"),
    ARG_NUMBER('f', "skip-fields", &skip_fields, "N", "do not compare the first N fields"),
    ARG_NUMBER('s', "skip-chars", &skip_chars, "N", "nor the N characters after them"),
    ARG_NUMBER('w', "check-chars", &most_chars, "N", "compare at most N characters"),
    ARG_END
};

static const struct arg_program program = {
    .name = "uniq", .operands = "[input [output]]",
    .summary = "Leave out lines that are the same as the one before.",
    .options = options, .max = 2, .failure = 1,
};

/* The part of a line that counts. */
static const char *part(const char *line)
{
    for (long i = 0; i < skip_fields; i++) {
        line += strspn(line, " \t");
        line += strcspn(line, " \t");
    }
    for (long i = 0; i < skip_chars && *line; i++)
        line++;
    return line;
}

static bool is_same(const char *a, const char *b)
{
    size_t most = most_chars < 0 ? (size_t)-1 : (size_t)most_chars;

    a = part(a);
    b = part(b);
    return !(any_case ? strncasecmp : strncmp)(a, b, most);
}

static void print(const char *line, unsigned long count)
{
    if ((only_repeated && count < 2) || (only_single && count > 1))
        return;
    if (counts)
        printf("%7lu ", count);
    puts(line);
}

int main(int argc, char **argv)
{
    int files = args_parse(&program, argc, &argv);
    char *line = NULL, *last = NULL;
    size_t size = 0, last_size = 0;
    unsigned long count = 0;
    ssize_t length;

    if (files > 0 && strcmp(argv[0], "-") && !freopen(argv[0], "r", stdin)) {
        cu_perror("uniq", argv[0]);
        return 1;
    }
    if (files > 1 && !freopen(argv[1], "w", stdout)) {
        cu_perror("uniq", argv[1]);
        return 1;
    }
    while ((length = getline(&line, &size, stdin)) > 0) {
        char *other = last;
        size_t other_size = last_size;

        if (line[length - 1] == '\n')
            line[length - 1] = '\0';
        if (count && is_same(line, last)) {
            count++;
            continue;
        }
        if (count)
            print(last, count);
        last = line;
        last_size = size;
        line = other;
        size = other_size;
        count = 1;
    }
    if (count)
        print(last, count);
    return cu_finish("uniq", 0, 1);
}
