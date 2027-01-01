/*
 * wc.c - count lines, words, characters and bytes.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <string.h>

enum { LINES, WORDS, CHARACTERS, BYTES, LONGEST, KINDS };

static bool wanted[KINDS];
static unsigned long long total[KINDS], (*results)[KINDS];
static const char **names;
static int files;

static const struct arg_option options[] = {
    ARG_FLAG('l', "lines", &wanted[LINES], "count lines"),
    ARG_FLAG('w', "words", &wanted[WORDS], "count words"),
    ARG_FLAG('m', "chars", &wanted[CHARACTERS], "count characters, as UTF-8"),
    ARG_FLAG('c', "bytes", &wanted[BYTES], "count bytes"),
    ARG_FLAG('L', "max-line-length", &wanted[LONGEST], "how wide the longest line is"),
    ARG_END
};

static const struct arg_program program = {
    .name = "wc", .operands = "[file...]",
    .summary = "Count lines, words and bytes.", .options = options, .failure = 1,
};

static void count_file(FILE *file, const char *name)
{
    unsigned long long *n = results[files], column = 0;
    bool in_word = false;
    char buf[4096];
    size_t got;

    names[files++] = name;
    while ((got = fread(buf, 1, sizeof(buf), file)) > 0) {
        n[BYTES] += got;
        for (size_t i = 0; i < got; i++) {
            unsigned char c = (unsigned char)buf[i];
            bool starts = (c & 0xC0) != 0x80;

            n[LINES] += c == '\n';
            n[CHARACTERS] += starts;
            n[WORDS] += !isspace(c) && !in_word;
            in_word = !isspace(c);
            if (c == '\n' || c == '\r' || c == '\f')
                column = 0;
            else
                column = c == '\t' ? (column | 7) + 1 : column + (starts && c >= 32 && c != 127);
            if (column > n[LONGEST])
                n[LONGEST] = column;
        }
    }
    for (int i = 0; i < KINDS; i++)
        total[i] = i == LONGEST ? (n[i] > total[i] ? n[i] : total[i]) : total[i] + n[i];
}

static void print(const unsigned long long *n, const char *name, int width)
{
    bool first = true;

    for (int i = 0; i < KINDS; i++) {
        if (!wanted[i])
            continue;
        printf("%s%*llu", first ? "" : " ", width, n[i]);
        first = false;
    }
    printf("%s%s\n", name ? " " : "", name ? name : "");
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), columns = 0, width, status;

    for (int i = 0; i < KINDS; i++)
        columns += wanted[i];
    if (!columns) {
        wanted[LINES] = wanted[WORDS] = wanted[BYTES] = true;
        columns = 3;
    }
    results = cu_allocate((size_t)(count + 1) * sizeof(*results));
    memset(results, 0, (size_t)(count + 1) * sizeof(*results));
    names = cu_allocate((size_t)(count + 1) * sizeof(*names));
    status = cu_each_file("wc", count, argv, count_file);
    width = columns == 1 && count <= 1 ? 1 : snprintf(NULL, 0, "%llu", total[BYTES]);
    for (int i = 0; i < files; i++)
        print(results[i], !count ? NULL : strcmp(names[i], "standard input") ? names[i] : "-",
              width);
    if (count > 1)
        print(total, "total", width);
    return cu_finish("wc", status, 1);
}
