/*
 * sed.c - edit text with a script.
 *
 * The script is read into a list of commands, which then runs for each line.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define GROUPS 10

struct text {
    char *s;
    size_t length, room;
};

enum address_kind { NONE, LINE, LAST, MATCH, STEP, MORE, MULTIPLE };

struct address {
    enum address_kind kind;
    unsigned long line, step;
    regex_t *regex;             /* NULL for the last one that was used */
};

/* A last line without a newline stays so, unless something else follows it. */
struct output {
    const char *name;
    FILE *file;
    bool owes_newline;
    struct output *next;
};

struct command {
    struct address from, to;
    bool inverted, active;      /* active: between `from` and `to` */
    unsigned long end;          /* the last line of it, if that is known */
    char name;
    char *text;                 /* of a, i and c, a label, or the name of a file */
    size_t target;              /* of b, t, T and {, as an index */
    regex_t *regex;
    char *replacement;
    bool every, print;
    unsigned long number;       /* which match to replace, or the exit status of q */
    struct output *output;      /* of w, and s with w */
    unsigned char *map;         /* y, for bytes, or NULL */
};

static bool quiet, extended, separate, in_place, zero_ends;
static const char *suffix;
static char *script;

static struct command *commands;
static size_t command_count;

static struct output standard_output, standard_error, *outputs;

static struct text pattern, hold, waiting;      /* waiting: what a and r print after the line */
static regex_t *last_regex;
static unsigned long line_number;
static bool replaced, no_newline;
static int status;

static char **files;
static int file_count, file_at;
static FILE *input;
static char *next_line;
static size_t next_room;
static ssize_t next_length = -1;
static struct output *out = &standard_output;
static char *temporary;

static void add_script(const char *text)
{
    size_t old = script ? strlen(script) + 1 : 0;

    script = cu_resize(script, old + strlen(text) + 1);
    if (old)
        script[old - 1] = '\n';
    strcpy(script + old, text);
}

static void add_script_file(const char *name)
{
    FILE *file = strcmp(name, "-") ? fopen(name, "re") : stdin;
    size_t length;
    char *text;

    if (!file) {
        cu_perror("sed", name);
        exit(1);
    }
    text = cu_read_all(file, &length);
    if (length && text[length - 1] == '\n')
        text[length - 1] = '\0';
    add_script(text);
    free(text);
}

static const struct arg_option options[] = {
    ARG_FLAG('n', "quiet", &quiet, "print only what p and the like say"),
    ARG_CALL('e', "expression", add_script, "SCRIPT", "a script. There can be several"),
    ARG_CALL('f', "file", add_script_file, "FILE", "a file with one"),
    ARG_FLAG('E', "regexp-extended", &extended, "extended expressions: a+ (b|c)"),
    ARG_FLAG('r', NULL, &extended, "the same"),
    ARG_FLAG('i', "in-place", &in_place, "change the files themselves"),
    ARG_STRING(0, "backup", &suffix, "SUFFIX", "with -i, keep the old ones under this name too"),
    ARG_FLAG('s', "separate", &separate, "line numbers start again with each file"),
    ARG_FLAG('z', "null-data", &zero_ends, "lines end with a 0 and not a newline"),
    ARG_END
};

static const struct arg_program program = {
    .name = "sed", .operands = "[script] [file...]",
    .summary = "Edit text. Without -e or -f the first operand is the script.\n\n"
               "Commands: s/a/b/gpI y/ab/cd/ p d = l a\\ i\\ c\\ n N D P h H g G x q Q r w {} b t T :\n"
               "Addresses: 3  $  /text/  2,5  /a/,/b/  /a/,+2  1~2  and ! after them",
    .options = options, .failure = 1,
};

static void stop(const char *message, const char *at)
{
    fprintf(stderr, "sed: %s%s%.20s\n", message, at && *at ? ": " : "", at ? at : "");
    exit(1);
}

/* ---------------------------------------------------------------- texts --- */

static void add(struct text *t, const char *s, size_t length)
{
    if (t->length + length + 1 > t->room)
        t->s = cu_resize(t->s, t->room = 2 * (t->length + length + 1));
    if (length)
        memcpy(t->s + t->length, s, length);
    t->length += length;
    t->s[t->length] = '\0';
}

static void set(struct text *t, const char *s, size_t length)
{
    t->length = 0;
    add(t, s, length);
}

static void swap(struct text *a, struct text *b)
{
    struct text old = *a;

    *a = *b;
    *b = old;
}

/* ------------------------------------------------------ reading a script --- */

static void skip_blanks(const char **s)
{
    while (**s == ' ' || **s == '\t')
        ++*s;
}

/* Up to the delimiter, which a backslash or brackets can hide. In what is an expression, \n is
 * a newline. Moves behind the delimiter. */
static char *read_part(const char **s, char delimiter, bool is_regex)
{
    struct text part = { 0 };
    bool in_set = false;

    add(&part, "", 0);
    for (; **s && (**s != delimiter || in_set); ++*s) {
        if (is_regex && **s == '[' && !in_set) {
            in_set = true;
            add(&part, *s, 1);
            if ((*s)[1] == '^')
                add(&part, ++*s, 1);
            if ((*s)[1] == ']')
                add(&part, ++*s, 1);
            continue;
        }
        if (in_set && **s == '[' && (*s)[1] && strchr(":.=", (*s)[1])) {
            char closing[] = { (*s)[1], ']', '\0' };
            const char *end = strstr(*s + 2, closing);

            if (end) {
                add(&part, *s, (size_t)(end + 2 - *s));
                *s = end + 1;
                continue;
            }
        }
        if (in_set && **s == ']')
            in_set = false;
        if (**s == '\\' && (*s)[1]) {
            char next = (*s)[1];

            if (is_regex && next == 'n') {
                add(&part, "\n", 1);
            } else if (is_regex && next == 't') {
                add(&part, "\t", 1);
            } else if (next == delimiter && !in_set) {
                add(&part, &next, 1);
            } else if (in_set) {
                add(&part, *s, 1);      /* where it is an ordinary character */
                continue;
            } else {
                add(&part, *s, 2);
            }
            ++*s;
            continue;
        }
        if (**s == '\n' && is_regex)
            stop("an expression has no end", part.s);
        add(&part, *s, 1);
    }
    if (**s != delimiter)
        stop("an expression has no end", part.s);
    ++*s;
    return part.s;
}

/* An empty one is the one that was used last. */
static regex_t *compile(const char *text, bool any_case)
{
    char message[128];
    regex_t *regex;
    int error;

    if (!*text)
        return NULL;
    regex = cu_allocate(sizeof(*regex));
    error = regcomp(regex, text, (extended ? REG_EXTENDED : 0) | (any_case ? REG_ICASE : 0));
    if (error) {
        regerror(error, regex, message, sizeof(message));
        stop(message, text);
    }
    return regex;
}

static unsigned long read_number(const char **s)
{
    char *end;
    unsigned long n = strtoul(*s, &end, 10);

    *s = end;
    return n;
}

static struct address read_address(const char **s, bool is_second)
{
    struct address a = { NONE, 0, 0, NULL };

    if (isdigit((unsigned char)**s)) {
        a.kind = LINE;
        a.line = read_number(s);
        if (**s == '~') {
            ++*s;
            a.kind = STEP;
            a.step = read_number(s);
        }
    } else if (**s == '$') {
        ++*s;
        a.kind = LAST;
    } else if (**s == '/' || (**s == '\\' && (*s)[1])) {
        char delimiter = *(*s)++;
        bool any_case = false;
        char *text;

        if (delimiter == '\\')
            delimiter = *(*s)++;
        text = read_part(s, delimiter, true);
        while (**s == 'I') {
            any_case = true;
            ++*s;
        }
        a.kind = MATCH;
        a.regex = compile(text, any_case);
        free(text);
    } else if (is_second && (**s == '+' || **s == '~')) {
        a.kind = *(*s)++ == '+' ? MORE : MULTIPLE;
        a.line = read_number(s);
    }
    return a;
}

/* For a, i and c: the rest of the line, or after a\ the lines up to one without a backslash. */
static char *read_text(const char **s)
{
    struct text text = { 0 };

    skip_blanks(s);
    if (**s == '\\') {
        ++*s;
        skip_blanks(s);
        if (**s == '\n')
            ++*s;
    }
    for (; **s && **s != '\n'; ++*s) {
        if (**s == '\\' && (*s)[1])
            ++*s;
        add(&text, *s, 1);
    }
    add(&text, "\n", 1);
    return text.s;
}

static char *read_word(const char **s, const char *ends)
{
    size_t length;
    char *word;

    skip_blanks(s);
    length = strcspn(*s, ends);
    word = cu_copy_string(*s);
    word[length] = '\0';
    *s += length;
    while (length && isspace((unsigned char)word[length - 1]))
        word[--length] = '\0';
    return word;
}

static struct output *open_output(const char *name)
{
    struct output *o;

    if (!strcmp(name, "/dev/stdout"))
        return &standard_output;
    if (!strcmp(name, "/dev/stderr"))
        return &standard_error;
    for (o = outputs; o; o = o->next)
        if (!strcmp(o->name, name))
            return o;
    o = cu_allocate(sizeof(*o));
    *o = (struct output){ .name = name, .file = fopen(name, "we"), .next = outputs };
    if (!o->file) {
        cu_perror("sed", name);
        exit(1);
    }
    return outputs = o;
}

static void read_substitution(struct command *c, const char **s)
{
    char delimiter = *(*s)++, *text;
    bool any_case = false;

    if (!delimiter || delimiter == '\n' || delimiter == '\\')
        stop("s needs something between its parts", NULL);
    text = read_part(s, delimiter, true);
    c->replacement = read_part(s, delimiter, false);
    c->number = 1;
    for (;; ++*s) {
        if (**s == 'g') {
            c->every = true;
        } else if (**s == 'p') {
            c->print = true;
        } else if (**s == 'i' || **s == 'I') {
            any_case = true;
        } else if (isdigit((unsigned char)**s)) {
            c->number = read_number(s);
            --*s;
            if (!c->number)
                stop("the first match is number 1", NULL);
        } else {
            break;
        }
    }
    if (**s == 'w') {
        ++*s;
        c->text = read_word(s, "\n");
        c->output = open_output(c->text);
    }
    c->regex = compile(text, any_case);
    free(text);
}

/* The characters of both sets, one for one. Only bytes, as tr. */
static void read_map(struct command *c, const char **s)
{
    char delimiter = *(*s)++, *parts[2];
    unsigned char *lists[2];
    size_t counts[2] = { 0, 0 };

    for (int i = 0; i < 2; i++) {
        parts[i] = read_part(s, delimiter, false);
        lists[i] = cu_allocate(strlen(parts[i]) + 1);
        for (char *p = parts[i]; *p; p++) {
            char byte = *p;

            if (byte == '\\' && p[1]) {
                byte = *++p;
                byte = byte == 'n' ? '\n' : byte == 't' ? '\t' : byte;
            }
            lists[i][counts[i]++] = (unsigned char)byte;
        }
        free(parts[i]);
    }
    if (counts[0] != counts[1])
        stop("both parts of y have to be as long", NULL);
    c->map = cu_allocate(256);
    for (int i = 0; i < 256; i++)
        c->map[i] = (unsigned char)i;
    for (size_t i = 0; i < counts[0]; i++)
        c->map[lists[0][i]] = lists[1][i];
    free(lists[0]);
    free(lists[1]);
}

static void find_labels(void)
{
    for (size_t i = 0; i < command_count; i++) {
        struct command *c = &commands[i];

        if (!strchr("btT", c->name))
            continue;
        c->target = command_count;
        if (!*c->text)
            continue;
        for (size_t j = 0; j < command_count; j++)
            if (commands[j].name == ':' && !strcmp(commands[j].text, c->text))
                c->target = j;
        if (c->target == command_count)
            stop("there is no label", c->text);
    }
}

static void parse(const char *s)
{
    size_t *open = NULL, depth = 0;

    for (;;) {
        struct command *c;

        s += strspn(s, " \t\n;");
        if (*s == '#') {
            s += strcspn(s, "\n");
            continue;
        }
        if (!*s)
            break;
        commands = cu_resize(commands, (command_count + 1) * sizeof(*commands));
        c = &commands[command_count++];
        memset(c, 0, sizeof(*c));
        c->from = read_address(&s, false);
        skip_blanks(&s);
        if (c->from.kind != NONE && *s == ',') {
            s++;
            skip_blanks(&s);
            c->to = read_address(&s, true);
            if (c->to.kind == NONE)
                stop("something is missing after a ,", s);
        }
        for (skip_blanks(&s); *s == '!'; skip_blanks(&s)) {
            c->inverted = true;
            s++;
        }
        c->name = *s ? *s++ : '\0';
        switch (c->name) {
        case '{':
            open = cu_resize(open, (depth + 1) * sizeof(*open));
            open[depth++] = command_count - 1;
            continue;
        case '}':
            if (!depth || c->from.kind != NONE)
                stop("a } was not expected", NULL);
            commands[open[--depth]].target = command_count;
            break;
        case 'a':
        case 'i':
        case 'c':
            c->text = read_text(&s);
            continue;
        case ':':
            c->text = read_word(&s, " \t\n;");
            if (!*c->text)
                stop("a label needs a name", NULL);
            continue;
        case 'b':
        case 't':
        case 'T':
            c->text = read_word(&s, "\n;}");
            break;
        case 'r':
            c->text = read_word(&s, "\n");
            continue;
        case 'w':
            c->text = read_word(&s, "\n");
            c->output = open_output(c->text);
            continue;
        case 's':
            read_substitution(c, &s);
            break;
        case 'y':
            read_map(c, &s);
            break;
        case 'q':
        case 'Q':
            skip_blanks(&s);
            c->number = read_number(&s);
            break;
        case '=': case 'd': case 'D': case 'g': case 'G': case 'h': case 'H': case 'l':
        case 'n': case 'N': case 'p': case 'P': case 'x':
            break;
        default:
            stop("there is no such command", s - (c->name != '\0'));
        }
        skip_blanks(&s);
        if (*s && !strchr("\n;}#", *s))
            stop("this was not expected after a command", s);
    }
    if (depth)
        stop("a { has no }", NULL);
    free(open);
    find_labels();
}

/* ---------------------------------------------------------------- lines --- */

static void finish_file(void)
{
    if (input && input != stdin)
        fclose(input);
    input = NULL;
    if (!temporary)
        return;
    if (fclose(out->file) != 0) {
        cu_perror("sed", temporary);
        exit(1);
    }
    if (suffix) {
        size_t room = strlen(files[file_at - 1]) + strlen(suffix) + 1;
        char *backup = cu_allocate(room);

        snprintf(backup, room, "%s%s", files[file_at - 1], suffix);
        if (rename(files[file_at - 1], backup) < 0)
            cu_perror("sed", backup);
        free(backup);
    }
    if (rename(temporary, files[file_at - 1]) < 0) {
        cu_perror("sed", files[file_at - 1]);
        status = 4;
    }
    free(temporary);
    temporary = NULL;
    out = &standard_output;
}

/* With -i, what is printed goes to a new file, which then takes the place of the old one. */
static bool start_file(const char *name)
{
    static struct output edited;
    struct stat st;
    size_t room;
    int fd;

    input = strcmp(name, "-") || in_place ? fopen(name, "re") : stdin;
    if (!input || fstat(fileno(input), &st) < 0 || S_ISDIR(st.st_mode)) {
        if (input)
            fprintf(stderr, "sed: %s: is a directory\n", name);
        else
            cu_perror("sed", name);
        if (input)
            fclose(input);
        input = NULL;
        status = 2;
        return false;
    }
    if (!in_place)
        return true;
    room = strlen(name) + 8;
    temporary = cu_allocate(room);
    snprintf(temporary, room, "%s.XXXXXX", name);
    fd = mkstemp(temporary);
    if (fd < 0 || fchmod(fd, st.st_mode & 07777) < 0 || !(edited.file = fdopen(fd, "w"))) {
        cu_perror("sed", temporary);
        exit(4);
    }
    edited.owes_newline = false;
    out = &edited;
    if (fchown(fd, st.st_uid, st.st_gid) < 0 && geteuid() == 0)
        cu_perror("sed", temporary);
    return true;
}

/* The line after this one, if it is in the same file, or in another one with the same output. */
static void read_ahead(void)
{
    bool own_numbers = separate || in_place;

    for (;;) {
        if (input) {
            next_length = getdelim(&next_line, &next_room, zero_ends ? '\0' : '\n', input);
            if (next_length >= 0 || own_numbers)
                return;
            finish_file();
        }
        if (file_at >= file_count) {
            next_length = -1;
            return;
        }
        start_file(files[file_at++]);
    }
}

static bool is_last(void)
{
    return next_length < 0;
}

/* The next one becomes the pattern space, or with `append` a part of it. */
static bool take_line(bool append)
{
    size_t length;

    if (next_length < 0)
        return false;
    length = (size_t)next_length;
    no_newline = next_line[length - 1] != (zero_ends ? '\0' : '\n');
    length -= !no_newline;
    if (append)
        add(&pattern, "\n", 1);
    else
        pattern.length = 0;
    add(&pattern, next_line, length);
    line_number++;
    read_ahead();
    return true;
}

/* Where the next output goes, with the newline that was left out. */
static FILE *begin(struct output *to)
{
    if (to->owes_newline)
        putc(zero_ends ? '\0' : '\n', to->file);
    to->owes_newline = false;
    return to->file;
}

static void print(struct output *to, const char *s, size_t length)
{
    fwrite(s, 1, length, begin(to));
    if (no_newline && is_last())
        to->owes_newline = true;
    else
        putc(zero_ends ? '\0' : '\n', to->file);
}

static void print_waiting(void)
{
    if (waiting.length)
        fwrite(waiting.s, 1, waiting.length, begin(out));
    waiting.length = 0;
}

/* What cannot be seen is written as in C, and a $ shows the end. */
static void print_visible(void)
{
    static const char letters[] = "\\\a\b\f\r\t\v\n", names[] = "\\abfrtvn";
    FILE *file = begin(out);
    int column = 0;

    for (size_t i = 0; i < pattern.length; i++) {
        unsigned char c = (unsigned char)pattern.s[i];
        const char *letter = c ? strchr(letters, c) : NULL;
        char shown[8];
        int width;

        if (letter)
            width = snprintf(shown, sizeof(shown), "\\%c", names[letter - letters]);
        else if (c < 32 || c > 126)
            width = snprintf(shown, sizeof(shown), "\\%03o", c);
        else
            width = snprintf(shown, sizeof(shown), "%c", c);
        if (column + width > 69) {
            fputs("\\\n", file);
            column = 0;
        }
        fputs(shown, file);
        column += width;
    }
    fputs("$\n", file);
}

/* ------------------------------------------------------------- matching --- */

static bool match(regex_t *regex, size_t from, regmatch_t *m, size_t count)
{
    if (!regex)
        regex = last_regex;
    if (!regex)
        stop("there is no expression yet", NULL);
    last_regex = regex;
    m[0].rm_so = (regoff_t)from;
    m[0].rm_eo = (regoff_t)pattern.length;
    return !regexec(regex, pattern.s, count, m, REG_STARTEND | (from ? REG_NOTBOL : 0));
}

static bool is_at(const struct address *a)
{
    regmatch_t m[1];

    switch (a->kind) {
    case LINE:  return line_number == a->line;
    case LAST:  return is_last();
    case MATCH: return match(a->regex, 0, m, 1);
    case STEP:  return a->step ? line_number >= a->line && (line_number - a->line) % a->step == 0
                               : line_number == a->line;
    default:    return true;
    }
}

static bool applies(struct command *c)
{
    if (c->to.kind == NONE)
        return is_at(&c->from) != c->inverted;
    if (c->active) {
        if (c->end ? line_number >= c->end : is_at(&c->to))
            c->active = false;
        /* A line number that was passed already ends it ahead of this line. */
        return (c->end && line_number > c->end ? false : true) != c->inverted;
    }
    /* 0,/text/ can end with the first line, and 1,/text/ cannot. */
    if (c->from.kind == LINE && !c->from.line && line_number == 1) {
        c->active = !is_at(&c->to);
        return !c->inverted;
    }
    if (!is_at(&c->from))
        return c->inverted;
    c->end = c->to.kind == LINE ? c->to.line
           : c->to.kind == MORE ? line_number + c->to.line
           : c->to.kind == MULTIPLE && c->to.line
               ? (line_number + c->to.line - 1) / c->to.line * c->to.line : 0;
    c->active = c->to.kind == MATCH || (c->to.kind == LAST && !is_last()) || c->end > line_number;
    return !c->inverted;
}

/* \U, \L and \E for what follows, \u and \l for one character. */
static void add_cased(struct text *to, const char *s, size_t length, char *all, char *one)
{
    for (size_t i = 0; i < length; i++) {
        char how = *one ? *one : *all, c = s[i];

        c = how == 'U' || how == 'u' ? (char)toupper((unsigned char)c)
          : how == 'L' || how == 'l' ? (char)tolower((unsigned char)c) : c;
        add(to, &c, 1);
        *one = '\0';
    }
}

static void add_replacement(struct text *to, const char *r, const regmatch_t *m)
{
    char all = '\0', one = '\0';

    for (; *r; r++) {
        int group = -1;

        if (*r == '&') {
            group = 0;
        } else if (*r == '\\' && r[1]) {
            r++;
            if (isdigit((unsigned char)*r)) {
                group = *r - '0';
            } else if (strchr("ULE", *r)) {
                all = *r == 'E' ? '\0' : *r;
                one = '\0';
                continue;
            } else if (*r == 'u' || *r == 'l') {
                one = *r;
                continue;
            } else {
                add_cased(to, *r == 'n' ? "\n" : *r == 't' ? "\t" : r, 1, &all, &one);
                continue;
            }
        }
        if (group < 0)
            add_cased(to, r, 1, &all, &one);
        else if (m[group].rm_so >= 0)
            add_cased(to, pattern.s + m[group].rm_so, (size_t)(m[group].rm_eo - m[group].rm_so),
                      &all, &one);
    }
}

static void substitute(const struct command *c)
{
    static struct text result;
    regmatch_t m[GROUPS];
    size_t at = 0, copied = 0, last_end = 0;
    unsigned long count = 0;
    bool any = false;

    result.length = 0;
    while (at <= pattern.length && match(c->regex, at, m, GROUPS)) {
        size_t start = (size_t)m[0].rm_so, end = (size_t)m[0].rm_eo;
        bool is_empty = start == end;

        /* Nothing, right after a match, is not one of its own. */
        if (!(is_empty && count && start == last_end) && ++count >= c->number) {
            add(&result, pattern.s + copied, start - copied);
            add_replacement(&result, c->replacement, m);
            copied = end;
            any = true;
            if (!c->every)
                break;
        }
        last_end = at = end;
        if (is_empty)
            for (at++; at < pattern.length && (pattern.s[at] & 0xC0) == 0x80; at++)
                ;
    }
    if (!any)
        return;
    add(&result, pattern.s + copied, pattern.length - copied);
    swap(&pattern, &result);
    replaced = true;
    if (c->print)
        print(out, pattern.s, pattern.length);
    if (c->output)
        print(c->output, pattern.s, pattern.length);
}

static void add_file(const char *name)
{
    FILE *file = fopen(name, "re");
    size_t length;
    char *text;

    if (!file)
        return;                 /* as POSIX wants */
    text = cu_read_all(file, &length);
    add(&waiting, text, length);
    free(text);
    fclose(file);
}

/* -------------------------------------------------------------- running --- */

static void end_line(void)
{
    if (!quiet)
        print(out, pattern.s, pattern.length);
    print_waiting();
}

static void quit(const struct command *c)
{
    if (c->name == 'q')
        end_line();
    /* With -i the rest of the file must not get lost. */
    while (in_place && next_length >= 0) {
        fwrite(next_line, 1, (size_t)next_length, begin(out));
        read_ahead();
    }
    finish_file();
    exit(cu_finish("sed", (int)c->number, 4));
}

/* Run the script for one line. Returns false if D wants it again without another line. */
static bool run(void)
{
    for (size_t i = 0; i < command_count;) {
        struct command *c = &commands[i++];
        char *newline;

        if (c->name == '}' || c->name == ':')
            continue;
        if (!applies(c)) {
            if (c->name == '{')
                i = c->target;
            continue;
        }
        switch (c->name) {
        case '{': break;
        case 's': substitute(c); break;
        case 'y':
            for (size_t j = 0; j < pattern.length; j++)
                pattern.s[j] = (char)c->map[(unsigned char)pattern.s[j]];
            break;
        case 'p': print(out, pattern.s, pattern.length); break;
        case 'P':
            newline = memchr(pattern.s, '\n', pattern.length);
            fwrite(pattern.s, 1, newline ? (size_t)(newline - pattern.s) : pattern.length,
                   begin(out));
            putc('\n', out->file);
            break;
        case 'd': print_waiting(); return true;
        case 'D':
            newline = memchr(pattern.s, '\n', pattern.length);
            print_waiting();
            if (!newline)
                return true;
            pattern.length -= (size_t)(newline + 1 - pattern.s);
            memmove(pattern.s, newline + 1, pattern.length + 1);
            return false;
        case '=': fprintf(begin(out), "%lu\n", line_number); break;
        case 'l': print_visible(); break;
        case 'a': add(&waiting, c->text, strlen(c->text)); break;
        case 'i': fputs(c->text, begin(out)); break;
        case 'c':
            if (c->to.kind == NONE || c->inverted || !c->active)
                fputs(c->text, begin(out));
            print_waiting();
            return true;
        case 'n':
            if (is_last()) {
                end_line();
                return true;
            }
            end_line();
            take_line(false);
            break;
        case 'N':
            if (is_last()) {
                end_line();
                return true;
            }
            print_waiting();
            take_line(true);
            break;
        case 'h': set(&hold, pattern.s, pattern.length); break;
        case 'H':
            add(&hold, "\n", 1);
            add(&hold, pattern.s, pattern.length);
            break;
        case 'g':
            set(&pattern, hold.s, hold.length);
            no_newline = false;
            break;
        case 'G':
            add(&pattern, "\n", 1);
            add(&pattern, hold.s, hold.length);
            no_newline = false;
            break;
        case 'x':
            swap(&pattern, &hold);
            no_newline = false;
            break;
        case 'r': add_file(c->text); break;
        case 'w': print(c->output, pattern.s, pattern.length); break;
        case 'q':
        case 'Q': quit(c); break;
        case 'b': i = c->target; break;
        case 't':
        case 'T':
            if (replaced == (c->name == 't'))
                i = c->target;
            replaced = false;
            break;
        }
    }
    end_line();
    return true;
}

static void edit(void)
{
    bool needs_line = true;

    read_ahead();
    while (!needs_line || take_line(false)) {
        replaced = replaced && !needs_line;
        needs_line = run();
    }
}

int main(int argc, char **argv)
{
    static char *standard_input[] = { "-", NULL };
    int count = args_parse(&program, argc, &argv);

    if (!script) {
        if (!count)
            args_fail(&program, "there is no script");
        add_script(*argv++);
        count--;
    }
    if (in_place && !count)
        args_fail(&program, "-i needs files");
    if (!strncmp(script, "#n\n", 3))
        quiet = true;
    standard_output.file = stdout;
    standard_error.file = stderr;
    parse(script);
    add(&pattern, "", 0);
    add(&hold, "", 0);
    files = count ? argv : standard_input;
    file_count = count ? count : 1;
    if (separate || in_place) {
        while (file_at < file_count) {
            if (!start_file(files[file_at++]))
                continue;
            line_number = 0;
            edit();
            finish_file();
        }
    } else {
        edit();
    }
    for (struct output *o = outputs; o; o = o->next)
        if (fclose(o->file) != 0) {
            cu_perror("sed", o->name);
            status = 4;
        }
    return cu_finish("sed", status, 4);
}
