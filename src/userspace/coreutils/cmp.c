/*
 * cmp.c - find the first difference of two files.
 */
#include "util.h"
#include <args.h>
#include <string.h>

static bool silent, all;

static const struct arg_option options[] = {
    ARG_FLAG('s', "quiet", &silent, "print nothing, only the exit status"),
    ARG_FLAG('l', "verbose", &all, "every byte that is different, in octal"),
    ARG_END
};

static const struct arg_program program = {
    .name = "cmp", .operands = "file [file]",
    .summary = "Find the first difference of two files. The exit status is 1 if there is one.",
    .options = options, .min = 1, .max = 2,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status = 0;
    const char *names[2] = { argv[0], count > 1 ? argv[1] : "-" };
    unsigned long long at = 1, line = 1;
    FILE *files[2];

    for (int i = 0; i < 2; i++) {
        files[i] = strcmp(names[i], "-") ? fopen(names[i], "re") : stdin;
        if (!files[i]) {
            cu_perror("cmp", names[i]);
            return 2;
        }
    }
    for (;; at++) {
        int a = getc(files[0]), b = getc(files[1]);

        for (int i = 0; i < 2; i++)
            if (ferror(files[i])) {
                cu_perror("cmp", names[i]);
                return 2;
            }
        if (a == EOF && b == EOF)
            break;
        if (a == EOF || b == EOF) {
            if (!silent)
                fprintf(stderr, "cmp: %s ends after byte %llu\n", names[a != EOF], at - 1);
            status = 1;
            break;
        }
        if (a != b) {
            status = 1;
            if (silent)
                break;
            if (!all) {
                printf("%s %s differ: byte %llu, line %llu\n", names[0], names[1], at, line);
                break;
            }
            printf("%llu %3o %3o\n", at, a, b);
        }
        line += a == '\n';
    }
    return cu_finish("cmp", status, 2);
}
