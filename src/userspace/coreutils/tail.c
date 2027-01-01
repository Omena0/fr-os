/*
 * tail.c - the last part of files.
 */
#include "util.h"
#include <args.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define LOOK_EVERY_US 200000

static const char *lines_text, *bytes_text;
static long amount = 10;
static bool quiet, verbose, from_start, with_titles, follow;

static const struct arg_option options[] = {
    ARG_STRING('n', "lines", &lines_text, "N", "so many lines, or with +N all from line N"),
    ARG_STRING('c', "bytes", &bytes_text, "N", "so many bytes, or with +N all from byte N"),
    ARG_FLAG('f', "follow", &follow, "wait for what is added, until ^C"),
    ARG_FLAG('q', "quiet", &quiet, "no names of files"),
    ARG_FLAG('v', "verbose", &verbose, "the name also of a single file"),
    ARG_END
};

static const struct arg_program program = {
    .name = "tail", .operands = "[file...]",
    .summary = "Print the last 10 lines of each file.",
    .options = options, .digits = &amount, .failure = 1,
};

/* Without the first ones. */
static void skip(FILE *file)
{
    char buf[4096];
    size_t n;
    int c;

    for (long left = amount - 1; left > 0 && (c = getc(file)) != EOF;)
        left -= bytes_text || c == '\n';
    while ((n = fread(buf, 1, sizeof(buf), file)) > 0)
        fwrite(buf, 1, n, stdout);
}

static void last(FILE *file)
{
    size_t length, start;
    char *text = cu_read_all(file, &length);

    if (bytes_text)
        start = length > (size_t)amount ? length - (size_t)amount : 0;
    else
        start = cu_last_lines(text, length, amount);
    fwrite(text + start, 1, length - start, stdout);
    free(text);
}

static void print(FILE *file, const char *name)
{
    static bool printed;

    if (with_titles)
        printf("%s==> %s <==\n", printed ? "\n" : "", name);
    printed = true;
    if (from_start)
        skip(file);
    else
        last(file);
}

/* Look at all of them again and again. One that became shorter was written anew. */
static int follow_files(int count, char **names)
{
    struct { int fd; off_t at; } *files = cu_allocate((size_t)count * sizeof(*files));
    int shown = count - 1;

    for (int i = 0; i < count; i++) {
        files[i].fd = open(names[i], O_RDONLY);
        files[i].at = files[i].fd < 0 ? 0 : lseek(files[i].fd, 0, SEEK_END);
    }
    for (;;) {
        for (int i = 0; i < count; i++) {
            struct stat st;

            if (files[i].fd < 0 || fstat(files[i].fd, &st) < 0 || (off_t)st.st_size == files[i].at)
                continue;
            if ((off_t)st.st_size < files[i].at)
                lseek(files[i].fd, 0, SEEK_SET);
            if (with_titles && shown != i)
                printf("\n==> %s <==\n", names[i]);
            shown = i;
            fflush(stdout);
            if (cu_copy_fd(files[i].fd, STDOUT_FILENO) < 0) {
                cu_perror("tail", names[i]);
                return 1;
            }
            files[i].at = lseek(files[i].fd, 0, SEEK_CUR);
        }
        usleep(LOOK_EVERY_US);
    }
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status;
    const char *text = bytes_text ? bytes_text : lines_text;

    if (text) {
        from_start = *text == '+';
        if (!args_number(text + (from_start || *text == '-'), &amount))
            args_fail(&program, "%s is not a number", text);
    }
    with_titles = (count > 1 || verbose) && !quiet;
    status = cu_each_file("tail", count, argv, print);
    /* What comes from a pipe has an end, and was read up to there. */
    return follow && count ? follow_files(count, argv) : status;
}
