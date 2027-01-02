/*
 * cat.c - print files, one after the other.
 */
#include "util.h"
#include <args.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <unistd.h>

static bool number, number_text, squeeze, show_ends, show_tabs, show_others, unused;

/* Options that stand for several others: their letters. */
static void turn_on(const char *letters)
{
    show_others = true;
    show_ends |= strchr(letters, 'E') != NULL;
    show_tabs |= strchr(letters, 'T') != NULL;
}

static const struct arg_option options[] = {
    ARG_FLAG('n', "number", &number, "number the lines"),
    ARG_FLAG('b', "number-nonblank", &number_text, "number the lines that are not empty"),
    ARG_FLAG('s', "squeeze-blank", &squeeze, "only one of several empty lines"),
    ARG_FLAG('E', "show-ends", &show_ends, "a $ at the end of each line"),
    ARG_FLAG('T', "show-tabs", &show_tabs, "tabs as ^I"),
    ARG_FLAG('v', "show-nonprinting", &show_others, "other control characters as ^X, and M-x "
             "for what is not ASCII"),
    ARG_SHORT('A', "show-all", turn_on, "ET", "the same as -vET"),
    ARG_SHORT('e', NULL, turn_on, "E", "the same as -vE"),
    ARG_SHORT('t', NULL, turn_on, "T", "the same as -vT"),
    ARG_FLAG('u', NULL, &unused, "do not wait for more, which it never does"),
    ARG_END
};

static const struct arg_program program = {
    .name = "cat", .operands = "[file...]", .summary = "Print files, one after the other.",
    .options = options, .failure = 1,
};

/* ^A for control characters, and M- ahead of what is not ASCII. */
static void show(unsigned char c)
{
    if (c == '\t' && !show_tabs) {
        putchar(c);
        return;
    }
    if (show_others && c >= 128) {
        fputs("M-", stdout);
        c -= 128;
    }
    if ((c < 32 || c == 127) && (show_others || c == '\t'))
        printf("^%c", c ^ 64);
    else
        putchar(c);
}

static void print(FILE *file, const char *name)
{
    static unsigned long count;
    static int empty_lines;
    static bool in_line;
    int c;

    (void)name;
    while ((c = getc(file)) != EOF) {
        if (!in_line) {
            empty_lines = c == '\n' ? empty_lines + 1 : 0;
            if (squeeze && empty_lines > 1)
                continue;
            if (number_text ? c != '\n' : number)
                printf("%6lu\t", ++count);
        }
        in_line = c != '\n';
        if (in_line)
            show((unsigned char)c);
        else
            fputs(show_ends ? "$\n" : "\n", stdout);
    }
}

static int copy(const char *name)
{
    int fd = strcmp(name, "-") ? open(name, O_RDONLY) : STDIN_FILENO, rc;

    rc = fd < 0 ? -1 : cu_copy_fd(fd, STDOUT_FILENO);
    if (rc < 0)
        cu_perror("cat", name);
    if (fd > STDIN_FILENO)
        close(fd);
    return rc < 0;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status = 0;

    if (number || number_text || squeeze || show_ends || show_tabs || show_others)
        return cu_each_file("cat", count, argv, print);
    if (!count)
        return copy("-");
    for (int i = 0; i < count; i++)
        status |= copy(argv[i]);
    return status;
}
