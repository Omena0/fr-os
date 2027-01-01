/*
 * cond.c - conditions: test, [ and [[.
 *
 * All of them are the same language. For [[, the words come as they were typed, because && and
 * ( are only special when they are not in quotes, and what is behind a == is a pattern.
 */
#include <fnmatch.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "sh.h"

struct condition {
    char **words;
    int count, at;
    bool typed;                 /* [[ */
    bool failed;
    unsigned skipping;          /* the result is known, and nothing is expanded */
};

static bool parse_or(struct condition *c);

static const char *peek(const struct condition *c, int ahead)
{
    return c->at + ahead < c->count ? c->words[c->at + ahead] : NULL;
}

static bool take(struct condition *c, const char *word)
{
    const char *next = peek(c, 0);

    if (!next || strcmp(next, word))
        return false;
    c->at++;
    return true;
}

static void problem(struct condition *c, const char *what, const char *word)
{
    if (!c->failed)
        complain("test: %s%s%s", word ? word : "", word ? ": " : "", what);
    c->failed = true;
}

/* A word as a string or pattern, which the caller frees. */
static char *value(struct condition *c, const char *word, bool pattern)
{
    if (!word)
        problem(c, "an argument is missing", NULL);
    if (!word || c->skipping)
        return xstrdup("");
    if (!c->typed)
        return xstrdup(word);
    return pattern ? expand_pattern(word) : expand_string(word);
}

static long number(struct condition *c, const char *s)
{
    char *end;
    long n;

    if (c->skipping)
        return 0;
    if (c->typed)
        return arithmetic(s);
    n = strtol(s, &end, 10);
    while (*end == ' ')
        end++;
    if (!*s || *end)
        problem(c, "this is not a number", s);
    return n;
}

/* ------------------------------------------------------- one argument ------ */

static bool is_unary(const char *s)
{
    return s && s[0] == '-' && s[1] && !s[2] && strchr("bcdefghknoprstuvwxzLNOGS", s[1]);
}

static bool option_set(const char *name)
{
    static const struct { const char *name; const bool *value; } options[] = {
        { "errexit", &shell.exit_on_error }, { "nounset", &shell.no_unset },
        { "xtrace", &shell.trace }, { "noglob", &shell.no_glob },
        { "noclobber", &shell.no_clobber }, { "allexport", &shell.export_all },
        { "verbose", &shell.verbose }, { "noexec", &shell.no_run },
        { "pipefail", &shell.pipe_fail }, { "monitor", &shell.monitor },
    };

    for (size_t i = 0; i < sizeof(options) / sizeof(*options); i++)
        if (!strcmp(name, options[i].name))
            return *options[i].value;
    return false;
}

static bool test_unary(struct condition *c, char operator, const char *s)
{
    struct stat st;
    mode_t type;

    switch (operator) {
    case 'n': return *s != '\0';
    case 'z': return *s == '\0';
    case 'o': return option_set(s);
    case 'v': return var_get(s) != NULL;
    case 't': return isatty((int)number(c, s));
    case 'r': return eaccess(s, R_OK) == 0;
    case 'w': return eaccess(s, W_OK) == 0;
    case 'x': return eaccess(s, X_OK) == 0;
    }
    if ((operator == 'h' || operator == 'L' ? lstat : stat)(s, &st) < 0)
        return false;
    type = st.st_mode & S_IFMT;
    switch (operator) {
    case 'b': return type == S_IFBLK;
    case 'c': return type == S_IFCHR;
    case 'd': return type == S_IFDIR;
    case 'f': return type == S_IFREG;
    case 'h': case 'L': return type == S_IFLNK;
    case 'p': return type == S_IFIFO;
    case 'S': return type == S_IFSOCK;
    case 'g': return st.st_mode & S_ISGID;
    case 'u': return st.st_mode & S_ISUID;
    case 'k': return st.st_mode & S_ISVTX;
    case 's': return st.st_size > 0;
    case 'O': return st.st_uid == geteuid();
    case 'G': return st.st_gid == getegid();
    case 'N': return st.st_mtime > st.st_atime;
    default:  return true;      /* -e */
    }
}

/* ------------------------------------------------------ two arguments ------ */

static bool is_binary(const char *s)
{
    static const char *const names[] = { "=", "==", "!=", "-eq", "-ne", "-lt", "-le", "-gt",
                                         "-ge", "-nt", "-ot", "-ef", "<", ">" };

    for (size_t i = 0; s && i < sizeof(names) / sizeof(*names); i++)
        if (!strcmp(s, names[i]))
            return true;
    return false;
}

static bool test_files(const char *a, char operator, const char *b)
{
    struct stat first, second;
    bool has_first = stat(a, &first) == 0, has_second = stat(b, &second) == 0;

    if (operator == 'e')
        return has_first && has_second && first.st_dev == second.st_dev &&
               first.st_ino == second.st_ino;
    if (operator == 'o')
        return has_second && (!has_first || first.st_mtime < second.st_mtime);
    return has_first && (!has_second || first.st_mtime > second.st_mtime);
}

static bool test_binary(struct condition *c, const char *a, const char *operator, const char *b)
{
    long x, y;

    if (*operator == '=' || *operator == '!') {
        bool same = c->typed ? fnmatch(b, a, 0) == 0 : !strcmp(a, b);

        return same == (*operator == '=');
    }
    if (*operator == '<')
        return strcmp(a, b) < 0;
    if (*operator == '>')
        return strcmp(a, b) > 0;
    if (!strcmp(operator, "-nt") || !strcmp(operator, "-ot") || !strcmp(operator, "-ef"))
        return test_files(a, operator[1], b);
    x = number(c, a);
    y = number(c, b);
    switch (operator[1] << 8 | operator[2]) {
    case 'e' << 8 | 'q': return x == y;
    case 'n' << 8 | 'e': return x != y;
    case 'l' << 8 | 't': return x < y;
    case 'l' << 8 | 'e': return x <= y;
    case 'g' << 8 | 't': return x > y;
    default:             return x >= y;
    }
}

/* ------------------------------------------------------------- grammar ----- */

static bool parse_test(struct condition *c)
{
    const char *first = peek(c, 0), *second = peek(c, 1);
    char *a, *b;
    bool result;

    if (!first) {
        problem(c, "an argument is missing", NULL);
        return false;
    }
    /* With something on both sides it is an operator, whatever the first word looks like. */
    if (is_binary(second) && peek(c, 2)) {
        bool pattern = *second == '=' || *second == '!';

        a = value(c, first, false);
        b = value(c, peek(c, 2), pattern);
        c->at += 3;
        result = !c->skipping && test_binary(c, a, second, b);
        free(a);
        free(b);
        return result;
    }
    if (take(c, "(")) {
        result = parse_or(c);
        if (!take(c, ")"))
            problem(c, "a ) is missing", NULL);
        return result;
    }
    if (is_unary(first) && second) {
        a = value(c, second, false);
        c->at += 2;
        result = !c->skipping && test_unary(c, first[1], a);
    } else {
        a = value(c, first, false);
        c->at++;
        result = *a != '\0';
    }
    free(a);
    return result;
}

static bool parse_not(struct condition *c)
{
    /* A ! alone is a string like any other. */
    if (peek(c, 1) && !(is_binary(peek(c, 1)) && peek(c, 2)) && take(c, "!"))
        return !parse_not(c);
    return parse_test(c);
}

static bool parse_and(struct condition *c)
{
    bool result = parse_not(c);

    while (take(c, c->typed ? "&&" : "-a")) {
        bool right;

        c->skipping += !result;
        right = parse_not(c);
        c->skipping -= !result;
        result = result && right;
    }
    return result;
}

static bool parse_or(struct condition *c)
{
    bool result = parse_and(c);

    while (take(c, c->typed ? "||" : "-o")) {
        bool right;

        c->skipping += result;
        right = parse_and(c);
        c->skipping -= result;
        result = result || right;
    }
    return result;
}

static int evaluate(struct condition *c)
{
    bool result;

    if (!c->count)
        return 1;
    result = parse_or(c);
    if (!c->failed && c->at < c->count)
        problem(c, "this is unexpected", c->words[c->at]);
    return c->failed ? 2 : !result;
}

int test_arguments(int argc, char **argv)
{
    struct condition c = { .words = argv + 1, .count = argc - 1 };

    if (!strcmp(argv[0], "[") && (!c.count || strcmp(c.words[--c.count], "]"))) {
        complain("[: a ] is missing");
        return 2;
    }
    return evaluate(&c);
}

int test_words(const struct word *words)
{
    struct list list = { 0 };
    struct condition c = { .typed = true };
    int result;

    for (; words; words = words->next)
        list_add(&list, xstrdup(words->text));
    c.words = list.items;
    c.count = (int)list.count;
    result = evaluate(&c);
    list_free(&list);
    return result;
}
