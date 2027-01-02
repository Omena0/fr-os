/*
 * args.c - the options of a program, as a table.
 */
#include <args.h>
#include <ctype.h>
#include <limits.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HELP_COLUMN 28

static const struct arg_option no_options[] = { ARG_END };

static const struct arg_option *options_of(const struct arg_program *program)
{
    return program->options ? program->options : no_options;
}

static bool has_argument(const struct arg_option *option)
{
    return option->kind == ARG_KIND_STRING || option->kind == ARG_KIND_NUMBER ||
           option->kind == ARG_KIND_CALL;
}

static void print_usage(const struct arg_program *program, FILE *to)
{
    fprintf(to, "usage: %s%s%s%s\n", program->name,
            options_of(program)->kind != ARG_KIND_END ? " [options]" : "",
            program->operands ? " " : "", program->operands ? program->operands : "");
}

static void print_help(const struct arg_program *program)
{
    print_usage(program, stdout);
    if (program->summary)
        printf("%s\n", program->summary);
    putchar('\n');
    for (const struct arg_option *o = options_of(program); o->kind != ARG_KIND_END; o++) {
        int column = o->letter ? printf("  -%c", o->letter) : printf("    ");

        if (o->name)
            column += printf("%s--%s", o->letter ? ", " : "  ", o->name);
        if (has_argument(o))
            column += printf("%c%s", o->name ? '=' : ' ', o->argument);
        /* One that is too long has a line for itself. */
        if (column > HELP_COLUMN - 2) {
            putchar('\n');
            column = 0;
        }
        printf("%*s%s\n", HELP_COLUMN - column, "", o->help);
    }
    printf("%-*s%s\n", HELP_COLUMN, "      --help", "print this");
}

void args_fail(const struct arg_program *program, const char *format, ...)
{
    va_list ap;

    fflush(stdout);
    fprintf(stderr, "%s: ", program->name);
    va_start(ap, format);
    vfprintf(stderr, format, ap);
    va_end(ap);
    fputc('\n', stderr);
    print_usage(program, stderr);
    exit(program->failure ? program->failure : 2);
}

bool args_number(const char *text, long *number)
{
    static const char units[] = "KMGT";
    const char *unit;
    long n = 0;

    if (!isdigit((unsigned char)*text))
        return false;
    for (; isdigit((unsigned char)*text); text++)
        if (__builtin_mul_overflow(n, 10, &n) || __builtin_add_overflow(n, *text - '0', &n))
            return false;
    if (*text) {
        unit = strchr(units, toupper((unsigned char)*text));
        if (!unit || text[1] || __builtin_mul_overflow(n, 1L << (10 * (unit - units + 1)), &n))
            return false;
    }
    *number = n;
    return true;
}

/* `shown` is how the option was written, for messages. */
static void apply(const struct arg_program *program, const struct arg_option *option,
                  const char *argument, const char *shown)
{
    switch (option->kind) {
    case ARG_KIND_FLAG:
        *(bool *)option->value = true;
        break;
    case ARG_KIND_CHOICE:
        *(int *)option->value = option->choice;
        break;
    case ARG_KIND_STRING:
        *(const char **)option->value = argument;
        break;
    case ARG_KIND_NUMBER:
        if (!args_number(argument, option->value))
            args_fail(program, "%s: %s is not a number", shown, argument);
        break;
    case ARG_KIND_CALL:
        option->call(argument);
        break;
    case ARG_KIND_SHORT:
        option->call(option->argument);
        break;
    case ARG_KIND_END:
        break;
    }
}

/* The name can be shortened, as long as it is clear which one it is. */
static const struct arg_option *find_name(const struct arg_program *program, const char *name,
                                          size_t length)
{
    const struct arg_option *found = NULL;

    for (const struct arg_option *o = options_of(program); o->kind != ARG_KIND_END; o++) {
        if (!o->name || strncmp(o->name, name, length))
            continue;
        if (!o->name[length])
            return o;
        if (found)
            args_fail(program, "--%.*s can be --%s or --%s", (int)length, name, found->name,
                      o->name);
        found = o;
    }
    return found;
}

/* --name, --name=argument or --name argument. Returns how many words it took. */
static int parse_long(const struct arg_program *program, char **words)
{
    const char *name = words[0] + 2, *equals = strchr(name, '='), *argument = NULL;
    size_t length = equals ? (size_t)(equals - name) : strlen(name);
    const struct arg_option *option;

    if (!strcmp(name, "help")) {
        print_help(program);
        exit(0);
    }
    option = find_name(program, name, length);
    if (!option)
        args_fail(program, "there is no option --%.*s", (int)length, name);
    if (!has_argument(option)) {
        if (equals)
            args_fail(program, "--%s takes no argument", option->name);
    } else {
        argument = equals ? equals + 1 : words[1];
        if (!argument)
            args_fail(program, "--%s needs an argument", option->name);
    }
    apply(program, option, argument, words[0]);
    return has_argument(option) && !equals ? 2 : 1;
}

/* -abc, where the last one can have an argument. Returns how many words it took. */
static int parse_letters(const struct arg_program *program, char **words)
{
    for (const char *letter = words[0] + 1; *letter; letter++) {
        const struct arg_option *option = options_of(program);
        char shown[] = { '-', *letter, '\0' };
        const char *argument;

        while (option->kind != ARG_KIND_END && option->letter != *letter)
            option++;
        if (option->kind == ARG_KIND_END)
            args_fail(program, "there is no option -%c", *letter);
        if (!has_argument(option)) {
            apply(program, option, NULL, shown);
            continue;
        }
        argument = letter[1] ? letter + 1 : words[1];
        if (!argument)
            args_fail(program, "-%c needs an argument", *letter);
        apply(program, option, argument, shown);
        return letter[1] ? 1 : 2;
    }
    return 1;
}

static bool is_negative(const char *word)
{
    return isdigit((unsigned char)word[word[1] == '.' ? 2 : 1]);
}

int args_parse(const struct arg_program *program, int argc, char ***argv)
{
    char **words = *argv + (argc > 0), **end = *argv + argc, **operands = words;
    int count = 0;

    /* The operands move to the front, over the options that were read. */
    while (words < end) {
        char *word = *words;

        if (word[0] != '-' || !word[1] || (program->negative && is_negative(word))) {
            if (program->command)
                break;
            operands[count++] = word;
            words++;
        } else if (!strcmp(word, "--")) {
            words++;
            break;
        } else if (word[1] == '-') {
            words += parse_long(program, words);
        } else if (program->digits && isdigit((unsigned char)word[1])) {
            if (!args_number(word + 1, program->digits))
                args_fail(program, "%s is not a number", word + 1);
            words++;
        } else {
            words += parse_letters(program, words);
        }
    }
    while (words < end)
        operands[count++] = *words++;
    operands[count] = NULL;
    if (count < program->min)
        args_fail(program, count ? "something is missing after %s" : "nothing to work on",
                  count ? operands[count - 1] : "");
    if (program->max && count > (program->max < 0 ? 0 : program->max))
        args_fail(program, "%s is too much", operands[program->max < 0 ? 0 : program->max]);
    *argv = operands;
    return count;
}
