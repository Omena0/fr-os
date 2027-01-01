/*
 * grep.c - print the lines that match a regular expression.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <ftw.h>
#include <limits.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { BASIC, EXTENDED, FIXED };

static int kind = BASIC;
static bool any_case, inverted, whole_line, whole_word, only_count, only_names, names_without;
static bool numbers, only_match, quiet, silent, recursive, always_name, never_name, binary_is_text;
static const char *color_when = "auto";
static long most = -1, after, before, around = -1;
static bool colors, with_names, matched, failed;

static regex_t *patterns;
static size_t pattern_count;
static char *pattern_text;              /* what -e and -f gave, one on each line */

static void add_pattern(const char *text)
{
    size_t old = pattern_text ? strlen(pattern_text) + 1 : 0, length = strlen(text);

    pattern_text = cu_resize(pattern_text, old + length + 1);
    if (old)
        pattern_text[old - 1] = '\n';
    memcpy(pattern_text + old, text, length + 1);
}

static void add_file(const char *name)
{
    FILE *file = strcmp(name, "-") ? fopen(name, "re") : stdin;
    size_t length;
    char *text;

    if (!file) {
        cu_perror("grep", name);
        exit(2);
    }
    text = cu_read_all(file, &length);
    /* An empty file has no patterns, which is not the same as an empty one. */
    if (length) {
        if (text[length - 1] == '\n')
            text[length - 1] = '\0';
        add_pattern(text);
    } else if (!pattern_text) {
        pattern_text = cu_copy_string("");
        most = most < 0 ? -2 : most;
    }
    free(text);
}

static const struct arg_option options[] = {
    ARG_CHOICE('E', "extended-regexp", &kind, EXTENDED, "extended expressions: a+ (b|c) d{2}"),
    ARG_CHOICE('F', "fixed-strings", &kind, FIXED, "no expressions, but the text itself"),
    ARG_CHOICE('G', "basic-regexp", &kind, BASIC, "basic expressions, as without an option"),
    ARG_CALL('e', "regexp", add_pattern, "PATTERN", "look for this. There can be several"),
    ARG_CALL('f', "file", add_file, "FILE", "look for each line of this file"),
    ARG_FLAG('i', "ignore-case", &any_case, "small and capital letters are the same"),
    ARG_FLAG('v', "invert-match", &inverted, "the lines that do not match"),
    ARG_FLAG('w', "word-regexp", &whole_word, "only whole words"),
    ARG_FLAG('x', "line-regexp", &whole_line, "only whole lines"),
    ARG_FLAG('c', "count", &only_count, "how many lines match, in each file"),
    ARG_FLAG('l', "files-with-matches", &only_names, "only the names of files that match"),
    ARG_FLAG('L', "files-without-match", &names_without, "only the names of the others"),
    ARG_FLAG('n', "line-number", &numbers, "the number of each line"),
    ARG_FLAG('o', "only-matching", &only_match, "only the part that matches"),
    ARG_FLAG('H', "with-filename", &always_name, "the name of the file ahead of each line"),
    ARG_FLAG('h', "no-filename", &never_name, "never that name"),
    ARG_NUMBER('m', "max-count", &most, "N", "stop a file after N lines"),
    ARG_NUMBER('A', "after-context", &after, "N", "also N lines after each one"),
    ARG_NUMBER('B', "before-context", &before, "N", "also N lines before each one"),
    ARG_NUMBER('C', "context", &around, "N", "both"),
    ARG_FLAG('q', "quiet", &quiet, "print nothing, only the exit status"),
    ARG_FLAG('s', "no-messages", &silent, "nothing about files that cannot be read"),
    ARG_FLAG('r', "recursive", &recursive, "all files in directories"),
    ARG_FLAG('a', "text", &binary_is_text, "print lines of files that are no text, too"),
    ARG_STRING(0, "color", &color_when, "WHEN", "always, never, or auto for a terminal"),
    ARG_END
};

static const struct arg_program program = {
    .name = "grep", .operands = "pattern [file...]",
    .summary = "Print the lines that match a pattern. The exit status is 1 if there are none.",
    .options = options, .digits = &around,
};

/* ------------------------------------------------------------- matching --- */

/* Text as an expression for it. */
static char *escape(const char *text)
{
    char *out = cu_allocate(2 * strlen(text) + 1), *o = out;

    for (; *text; text++) {
        if (strchr("\\[.*^$", *text))
            *o++ = '\\';
        *o++ = *text;
    }
    *o = '\0';
    return out;
}

static void compile_patterns(void)
{
    char *rest = pattern_text, *text, message[128];

    while ((text = strsep(&rest, "\n")) != NULL) {
        char *expression = kind == FIXED ? escape(text) : text;
        int error;

        patterns = cu_resize(patterns, (pattern_count + 1) * sizeof(*patterns));
        error = regcomp(&patterns[pattern_count], expression,
                        (kind == EXTENDED ? REG_EXTENDED : 0) | (any_case ? REG_ICASE : 0));
        if (error) {
            regerror(error, &patterns[pattern_count], message, sizeof(message));
            fprintf(stderr, "grep: %s: %s\n", text, message);
            exit(2);
        }
        pattern_count++;
        if (kind == FIXED)
            free(expression);
    }
}

static bool is_word(const char *line, regoff_t at, regoff_t length)
{
    unsigned char c = at >= 0 && at < length ? (unsigned char)line[at] : ' ';

    return isalnum(c) || c == '_' || c >= 128;
}

/* The first match of one pattern from `start` on, which -w and -x may refuse. */
static bool match_one(const regex_t *re, const char *line, regoff_t start, regoff_t length,
                      regmatch_t *m)
{
    for (regoff_t from = start; from <= length;) {
        m->rm_so = from;
        m->rm_eo = length;
        if (regexec(re, line, 1, m, REG_STARTEND | (from ? REG_NOTBOL : 0)))
            return false;
        if (whole_line) {
            if (m->rm_so == 0 && m->rm_eo == length)
                return true;
            return false;
        }
        if (!whole_word)
            return true;
        /* A shorter match at the same place can still be a word. */
        for (regoff_t end = m->rm_eo, at = m->rm_so; end >= at;) {
            if (!is_word(line, at - 1, length) && !is_word(line, end, length)) {
                m->rm_eo = end;
                return true;
            }
            if (end == at)
                break;
            m->rm_so = at;
            m->rm_eo = end - 1;
            if (regexec(re, line, 1, m, REG_STARTEND | REG_NOTEOL | (at ? REG_NOTBOL : 0)) ||
                m->rm_so != at)
                break;
            end = m->rm_eo;
            m->rm_so = at;
        }
        from = m->rm_so + 1;
    }
    return false;
}

/* The first one of all patterns, and of those the longest. */
static bool match(const char *line, regoff_t start, regoff_t length, regmatch_t *best)
{
    bool found = false;
    regmatch_t m;

    for (size_t i = 0; i < pattern_count; i++) {
        if (!match_one(&patterns[i], line, start, length, &m))
            continue;
        if (!found || m.rm_so < best->rm_so ||
            (m.rm_so == best->rm_so && m.rm_eo > best->rm_eo))
            *best = m;
        found = true;
    }
    return found;
}

/* ------------------------------------------------------------- printing --- */

static void print_colored(const char *color, const char *text)
{
    if (colors)
        printf("\033[%sm%s\033[0m", color, text);
    else
        fputs(text, stdout);
}

/* `mark` is : for a line that matches, and - for one around it. */
static void print_prefix(const char *name, unsigned long number, char mark)
{
    char text[24];

    if (with_names) {
        print_colored("35", name);
        putchar(mark);
    }
    if (numbers) {
        snprintf(text, sizeof(text), "%lu", number);
        print_colored("32", text);
        putchar(mark);
    }
}

static void print_matches(const char *name, unsigned long number, const char *line,
                          regoff_t length)
{
    regmatch_t m;
    regoff_t at = 0;

    if (!only_match)
        print_prefix(name, number, ':');
    while (at <= length && !inverted && match(line, at, length, &m)) {
        if (!only_match)
            fwrite(line + at, 1, (size_t)(m.rm_so - at), stdout);
        if (m.rm_eo > m.rm_so) {
            if (only_match)
                print_prefix(name, number, ':');
            if (colors)
                fputs("\033[1;31m", stdout);
            fwrite(line + m.rm_so, 1, (size_t)(m.rm_eo - m.rm_so), stdout);
            if (colors)
                fputs("\033[0m", stdout);
            if (only_match)
                putchar('\n');
        } else if (m.rm_so < length && !only_match) {
            putchar(line[m.rm_so]);
        }
        at = m.rm_eo > m.rm_so ? m.rm_eo : m.rm_so + 1;
    }
    if (only_match)
        return;
    if (at < length)
        fwrite(line + at, 1, (size_t)(length - at), stdout);
    putchar('\n');
}

struct line {
    char *text;
    size_t room;
    ssize_t length;
};

static void search(FILE *file, const char *name)
{
    /* The last lines, in a ring: number n is at n % (before + 1). */
    size_t kept = (size_t)before + 1;
    struct line *lines = cu_allocate(kept * sizeof(*lines));
    unsigned long number = 0, printed = 0, found = 0;
    static bool printed_any;
    bool is_binary = false;
    long follow = 0;
    regmatch_t m;

    memset(lines, 0, kept * sizeof(*lines));
    while (most != 0 && !(most > 0 && found >= (unsigned long)most && !follow)) {
        struct line *line = &lines[++number % kept];
        bool hit;

        line->length = getline(&line->text, &line->room, file);
        if (line->length < 0)
            break;
        if (line->text[line->length - 1] == '\n')
            line->text[--line->length] = '\0';
        if (!binary_is_text && memchr(line->text, '\0', (size_t)line->length))
            is_binary = true;
        hit = most != -2 && !(most > 0 && found >= (unsigned long)most) &&
              match(line->text, 0, line->length, &m);
        if (most > 0 && found >= (unsigned long)most)
            hit = inverted;
        if (hit != inverted) {
            found++;
            matched = true;
            if (quiet)
                exit(0);
            if (only_names || names_without)
                break;
            if (only_count)
                continue;
            if (is_binary) {
                fflush(stdout);
                printf("grep: %s: binary file matches\n", name);
                break;
            }
            if (printed_any && (after || before) &&
                number - 1 - printed > (unsigned long)before)
                print_colored("36", "--"), putchar('\n');
            for (unsigned long n = number > (unsigned long)before ? number - (unsigned long)before
                                                                  : 1; n < number; n++) {
                if (n <= printed)
                    continue;
                print_prefix(name, n, '-');
                fwrite(lines[n % kept].text, 1, (size_t)lines[n % kept].length, stdout);
                putchar('\n');
            }
            print_matches(name, number, line->text, line->length);
            printed = number;
            printed_any = true;
            follow = after;
        } else if (follow) {
            follow--;
            print_prefix(name, number, '-');
            fwrite(line->text, 1, (size_t)line->length, stdout);
            putchar('\n');
            printed = number;
        }
    }
    if (only_count && !only_names && !names_without) {
        if (with_names)
            print_colored("35", name), putchar(':');
        printf("%lu\n", found);
    }
    if (only_names ? found > 0 : names_without && !found)
        print_colored("35", name), putchar('\n');
    for (size_t i = 0; i < kept; i++)
        free(lines[i].text);
    free(lines);
}

static void cannot_read(const char *name)
{
    if (!silent)
        cu_perror("grep", name);
    failed = true;
}

static void search_file(const char *name)
{
    FILE *file = fopen(name, "re");

    if (!file) {
        cannot_read(name);
        return;
    }
    search(file, name);
    if (ferror(file))
        cannot_read(name);
    fclose(file);
}

static int visit(const char *path, const struct stat *st, int type, struct FTW *where)
{
    (void)where;
    if (type == FTW_NS || type == FTW_DNR)
        cannot_read(path);
    else if (type == FTW_F && S_ISREG(st->st_mode))
        search_file(path);
    return 0;
}

int main(int argc, char **argv)
{
    static char *here[] = { ".", NULL };
    int count = args_parse(&program, argc, &argv);

    if (!pattern_text) {
        if (!count)
            args_fail(&program, "there is no pattern");
        add_pattern(*argv++);
        count--;
    }
    if (around >= 0) {
        after = after ? after : around;
        before = before ? before : around;
    }
    if (only_match || only_count || only_names || names_without)
        after = before = 0;
    compile_patterns();
    colors = !strcmp(color_when, "always") || (!strcmp(color_when, "auto") && isatty(1));
    with_names = always_name || ((count > 1 || recursive) && !never_name);
    if (!count && recursive) {
        argv = here;
        count = 1;
        /* Names are then written without the directory. */
        if (nftw(".", visit, 16, FTW_PHYS) < 0)
            cannot_read(".");
        return cu_finish("grep", failed ? 2 : matched ? 0 : 1, 2);
    }
    if (!count)
        search(stdin, "(standard input)");
    for (int i = 0; i < count; i++) {
        struct stat st;

        if (!strcmp(argv[i], "-"))
            search(stdin, "(standard input)");
        else if (recursive && stat(argv[i], &st) == 0 && S_ISDIR(st.st_mode))
            nftw(argv[i], visit, 16, FTW_PHYS);
        else
            search_file(argv[i]);
    }
    return cu_finish("grep", failed ? 2 : matched ? 0 : 1, 2);
}
