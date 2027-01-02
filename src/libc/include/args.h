/*
 * args.h - the options of a program, as a table.
 *
 *     static bool all;
 *     static long width = 80;
 *     static const struct arg_option options[] = {
 *         ARG_FLAG('a', "all", &all, "also names that start with a dot"),
 *         ARG_NUMBER('w', "width", &width, "COLUMNS", "how wide the screen is"),
 *         ARG_END
 *     };
 *     static const struct arg_program program = {
 *         .name = "ls", .operands = "[file...]", .summary = "List files.", .options = options,
 *     };
 *
 *     int count = args_parse(&program, argc, &argv);
 *
 * Then argv[0] to argv[count - 1] are what is not an option. Options can be written as -a -w 40,
 * -aw40, --all --width=40 or --wid 40, and also after the files. After -- everything is a file.
 * --help prints the table. With a wrong option the program ends.
 */
#ifndef ARGS_H
#define ARGS_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

enum arg_kind {
    ARG_KIND_END,
    ARG_KIND_FLAG,              /* bool: becomes true */
    ARG_KIND_CHOICE,            /* int: becomes `choice`. The last one of several counts */
    ARG_KIND_STRING,            /* const char * */
    ARG_KIND_NUMBER,            /* long, not negative. It can end with K, M, G or T */
    ARG_KIND_CALL,              /* a function gets the argument, each time there is one */
    ARG_KIND_SHORT,             /* short for a call with a fixed argument */
};

struct arg_option {
    enum arg_kind kind;
    char letter;                /* or 0 */
    const char *name;           /* the long one, or NULL */
    void *value;
    int choice;
    void (*call)(const char *argument);
    const char *argument;       /* what --help calls it, or what it is for ARG_KIND_SHORT */
    const char *help;
};

#define ARG_FLAG(letter, name, value, help) \
    { ARG_KIND_FLAG, letter, name, 1 ? (value) : (bool *)0, 0, 0, 0, help }
#define ARG_CHOICE(letter, name, value, choice, help) \
    { ARG_KIND_CHOICE, letter, name, 1 ? (value) : (int *)0, choice, 0, 0, help }
#define ARG_STRING(letter, name, value, argument, help) \
    { ARG_KIND_STRING, letter, name, 1 ? (value) : (const char **)0, 0, 0, argument, help }
#define ARG_NUMBER(letter, name, value, argument, help) \
    { ARG_KIND_NUMBER, letter, name, 1 ? (value) : (long *)0, 0, 0, argument, help }
#define ARG_CALL(letter, name, call, argument, help) \
    { ARG_KIND_CALL, letter, name, 0, 0, call, argument, help }
#define ARG_SHORT(letter, name, call, argument, help) \
    { ARG_KIND_SHORT, letter, name, 0, 0, call, argument, help }
#define ARG_END { ARG_KIND_END, 0, 0, 0, 0, 0, 0, 0 }

struct arg_program {
    const char *name;
    const char *operands;       /* for --help, such as "source... target" */
    const char *summary;
    const struct arg_option *options;   /* or NULL */
    int min, max;               /* how many operands. max 0 is no limit, and -1 none at all */
    bool command;               /* the operands are another command, whose options are its own */
    long *digits;               /* -5 sets this, or NULL */
    bool negative;              /* -5 and -.5 are operands */
    int failure;                /* the exit status for a wrong option, or 0 for 2 */
};

/* Returns how many operands there are. *argv then starts with the first one. */
int args_parse(const struct arg_program *program, int argc, char ***argv);

/* Print a message and how to use the program, and end it. */
void args_fail(const struct arg_program *program, const char *format, ...)
    __attribute__((noreturn, format(printf, 2, 3)));

/* Read a number as ARG_NUMBER does. Returns false if it is none. */
bool args_number(const char *text, long *number);

#ifdef __cplusplus
}
#endif

#endif /* ARGS_H */
