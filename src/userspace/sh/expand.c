/*
 * expand.c - from a word, as it was typed, to what it stands for.
 *
 * While a field is put together, it is a pattern as fnmatch() and glob() take it: a character
 * that was quoted, or that is not special, has a backslash ahead of it if it could be taken
 * for a special one. So nothing else has to remember what was in quotes.
 */
#include <ctype.h>
#include <fnmatch.h>
#include <glob.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sh.h"

struct expansion {
    struct list *out;           /* NULL: everything is one field */
    struct text field;
    bool exists;                /* the field, also when it is empty */
    bool after_space;           /* a space ended the last field, and a : would belong to it */
    bool no_arguments;          /* "$@" stood for nothing */
};

enum context {
    PLAIN,
    QUOTED,                     /* between double quotes */
    TEXT,                       /* a here-document: like that, but quotes are nothing special */
};

static void expand_range(struct expansion *e, const char *s, const char *end,
                         enum context context);

/* -------------------------------------------------------------- fields ----- */

static bool is_special(char c)
{
    return c && strchr("\\*?[]!^-", c);
}

static char *unescape(const char *pattern)
{
    struct text out = { 0 };

    for (; *pattern; pattern++) {
        if (*pattern == '\\' && pattern[1])
            pattern++;
        text_add_char(&out, *pattern);
    }
    return text_take(&out);
}

static bool has_pattern(const char *s)
{
    for (; *s; s++) {
        if (*s == '\\' && s[1])
            s++;
        else if (strchr("*?[", *s))
            return true;
    }
    return false;
}

static void end_field(struct expansion *e)
{
    glob_t files;
    char *pattern;

    if (!e->out)
        return;
    pattern = text_take(&e->field);
    e->exists = false;
    if (!shell.no_glob && has_pattern(pattern) && glob(pattern, 0, NULL, &files) == 0) {
        for (size_t i = 0; i < files.gl_pathc; i++)
            list_add(e->out, xstrdup(files.gl_pathv[i]));
        globfree(&files);
    } else {
        list_add(e->out, unescape(pattern));
    }
    free(pattern);
}

static void add_quoted(struct expansion *e, const char *s, size_t length)
{
    for (size_t i = 0; i < length; i++) {
        if (is_special(s[i]))
            text_add_char(&e->field, '\\');
        text_add_char(&e->field, s[i]);
    }
}

/* A value outside of quotes, which can be several fields, and a pattern. */
static void add_split(struct expansion *e, const char *s)
{
    const char *ifs = var_get("IFS");

    if (!ifs)
        ifs = " \t\n";
    for (; *s; s++) {
        if (!e->out || !strchr(ifs, *s)) {
            if (*s == '\\')
                text_add_char(&e->field, '\\');
            text_add_char(&e->field, *s);
            e->exists = true;
            e->after_space = false;
        } else if (strchr(" \t\n", *s)) {
            if (e->exists) {
                end_field(e);
                e->after_space = true;
            }
        } else if (e->after_space && !e->exists) {
            e->after_space = false;
        } else {
            end_field(e);
        }
    }
}

static void add_value(struct expansion *e, const char *s, enum context context)
{
    if (context == PLAIN)
        add_split(e, s);
    else
        add_quoted(e, s, strlen(s));
}

/* $* or $@, or a part of them. */
static void add_arguments(struct expansion *e, char kind, enum context context, size_t first,
                          size_t count)
{
    const char *ifs = var_get("IFS");
    bool fields = e->out && (kind == '@' || context == PLAIN);

    if (!count && kind == '@')
        e->no_arguments = true;
    for (size_t i = 0; i < count; i++) {
        /* 0 is the name of the shell, as in ${@:0}. */
        size_t n = first + i;
        const char *argument = n ? shell.arguments.items[n - 1] : shell.name;

        if (i && fields) {
            if (e->exists || context != PLAIN)
                end_field(e);
        } else if (i && (kind == '@' || !ifs || *ifs)) {
            add_quoted(e, kind == '@' || !ifs ? " " : ifs, 1);
        }
        add_value(e, argument, context);
        if (context != PLAIN)
            e->exists = true;
    }
}

/* -------------------------------------------- what is behind a $ ---------- */

/* The value of a parameter, which the caller frees. NULL: it is not set. */
static char *parameter(const char *name)
{
    char number[24];
    const char *value;

    if (isdigit((unsigned char)*name)) {
        size_t n = strtoul(name, NULL, 10);

        value = !n ? shell.name : n <= shell.arguments.count ? shell.arguments.items[n - 1] : NULL;
        return value ? xstrdup(value) : NULL;
    }
    switch (*name) {
    case '?': snprintf(number, sizeof(number), "%d", shell.status); break;
    case '$': snprintf(number, sizeof(number), "%d", (int)shell.pid); break;
    case '#': snprintf(number, sizeof(number), "%zu", shell.arguments.count); break;
    case '!':
        if (!shell.last_background)
            return NULL;
        snprintf(number, sizeof(number), "%d", (int)shell.last_background);
        break;
    case '-': return option_letters();
    case '@': case '*': {
        struct text all = { 0 };

        if (!shell.arguments.count)
            return NULL;
        for (size_t i = 0; i < shell.arguments.count; i++) {
            if (i)
                text_add_char(&all, ' ');
            text_add_string(&all, shell.arguments.items[i]);
        }
        return text_take(&all);
    }
    default:
        value = var_get(name);
        return value ? xstrdup(value) : NULL;
    }
    return xstrdup(number);
}

/* The length of the parameter name at the start of this, or 0. */
static size_t parameter_length(const char *s, bool braces)
{
    size_t n = 0;

    if (isdigit((unsigned char)*s)) {
        do
            n++;
        while (braces && isdigit((unsigned char)s[n]));
        return n;
    }
    if (*s && strchr("?$#!-@*", *s))
        return 1;
    return name_length(s);
}

static bool is_tail(char c)
{
    return ((unsigned char)c & 0xC0) == 0x80;
}

static size_t count_characters(const char *s)
{
    size_t n = 0;

    for (; *s; s++)
        n += !is_tail(*s);
    return n;
}

static bool matches(const char *pattern, const char *s, size_t length)
{
    char *part = xstrndup(s, length);
    bool result = fnmatch(pattern, part, 0) == 0;

    free(part);
    return result;
}

/* ${x#pattern} and the like: the value without its start or its end. */
static char *trim(const char *value, const char *pattern, bool at_end, bool longest)
{
    size_t length = strlen(value);

    for (size_t i = 0; i <= length; i++) {
        /* How much is left of the value. A longer match leaves less. */
        size_t left = longest ? i : length - i, cut = length - left;

        if (at_end ? is_tail(value[left]) : is_tail(value[cut]))
            continue;
        if (at_end && matches(pattern, value + left, cut))
            return xstrndup(value, left);
        if (!at_end && matches(pattern, value, cut))
            return xstrdup(value + cut);
    }
    return xstrdup(value);
}

/* The end of the first pattern of ${x/pattern/new}. */
static const char *pattern_end(const char *s)
{
    while (*s && *s != '/')
        s += strchr("\\'\"$`", *s) ? substitution_length(s, false) : 1;
    return s;
}

/* ${x/pattern/new}, where `s` is behind the first slash. */
static char *replace(const char *value, const char *s)
{
    bool all = *s == '/', at_start = *s == '#', at_end = *s == '%', done = false;
    const char *end;
    char *word, *pattern, *new;
    size_t length = strlen(value), i = 0;
    struct text out = { 0 };

    s += all || at_start || at_end;
    end = pattern_end(s);
    word = xstrndup(s, (size_t)(end - s));
    pattern = expand_pattern(word);
    new = expand_string(*end ? end + 1 : end);

    while (i < length) {
        size_t match = 0;

        if (!(done && !all) && !(at_start && i) && !is_tail(value[i]))
            for (size_t n = length - i; n && !match; n--)
                if ((!at_end || i + n == length) && matches(pattern, value + i, n))
                    match = n;
        if (match) {
            text_add_string(&out, new);
            done = true;
            i += match;
        } else {
            text_add_char(&out, value[i++]);
        }
    }
    free(word);
    free(pattern);
    free(new);
    return text_take(&out);
}

/* The two numbers of ${x:offset:length}. Returns false when there is no length. */
static bool parse_slice(const char *s, long *offset, long *length)
{
    const char *colon = s;
    unsigned depth = 0;
    char *first, *text;
    bool has_length;

    while (*colon && (*colon != ':' || depth)) {
        depth += *colon == '(' || *colon == '?';
        depth -= depth && (*colon == ')' || *colon == ':');
        colon += *colon == '$' || *colon == '`' ? substitution_length(colon, false) : 1;
    }
    has_length = *colon != '\0';
    first = xstrndup(s, (size_t)(colon - s));
    text = expand_text(first);
    *offset = arithmetic(text);
    free(first);
    free(text);
    if (has_length) {
        text = expand_text(colon + 1);
        *length = arithmetic(text);
        free(text);
    }
    return has_length;
}

/* Turn an offset and a length, which count from the end when negative, into a range. */
static void limit_slice(long count, bool has_length, long *offset, long *length)
{
    if (*offset < 0)
        *offset += count;
    if (*offset < 0 || *offset > count)
        *offset = count;
    if (!has_length)
        *length = count;
    else if (*length < 0)
        *length += count - *offset;
    if (*length < 0)
        *length = 0;
    if (*length > count - *offset)
        *length = count - *offset;
}

static size_t skip_characters(const char *s, long count)
{
    size_t n = 0;

    while (count-- > 0 && s[n])
        do
            n++;
        while (is_tail(s[n]));
    return n;
}

static char *slice(const char *value, const char *s)
{
    long offset, length = 0;
    bool has_length = parse_slice(s, &offset, &length);
    size_t start;

    limit_slice((long)count_characters(value), has_length, &offset, &length);
    start = skip_characters(value, offset);
    return xstrndup(value + start, skip_characters(value + start, length));
}

/* ${x^}, ${x^^}, ${x,} and ${x,,} */
static char *change_case(const char *value, char how, bool all)
{
    char *out = xstrdup(value);

    for (char *c = out; *c && (all || c == out); c++)
        *c = (char)(how == '^' ? toupper((unsigned char)*c) : tolower((unsigned char)*c));
    return out;
}

/* ${x:-word} and the other ones that depend on whether it is set. `operator` is the
 * character. Returns whether that was all. */
static bool conditional(struct expansion *e, const char *name, const char *value, char operator,
                        const char *word, enum context context)
{
    char *text;

    if (operator == '+') {
        if (value)
            expand_range(e, word, word + strlen(word), context);
        return true;
    }
    if (value)
        return false;
    switch (operator) {
    case '-':
        expand_range(e, word, word + strlen(word), context);
        return true;
    case '=':
        if (!name_length(name)) {
            fail("$%s: this cannot be assigned", name);
            return true;
        }
        text = expand_string(word);
        if (var_set(name, text))
            add_value(e, text, context);
        free(text);
        return true;
    default:
        text = expand_string(word);
        fail("%s: %s", name, *text ? text : "parameter not set");
        free(text);
        return true;
    }
}

static void expand_parameter(struct expansion *e, const char *name, const char *rest,
                             enum context context)
{
    char *value = parameter(name), *changed = NULL;
    bool list = (*name == '@' || *name == '*') && !name[1];
    bool colon = *rest == ':' && rest[1] && strchr("-=?+", rest[1]);
    const char *known = colon && value && !*value ? NULL : value;

    if (*rest && strchr("-=?+", rest[colon])) {
        if (conditional(e, name, known, rest[colon], rest + colon + 1, context)) {
            free(value);
            return;
        }
        rest = "";
    }
    if (list && (!*rest || *rest == ':')) {
        long offset = 1, length = (long)shell.arguments.count;

        if (*rest) {
            bool has_length = parse_slice(rest + 1, &offset, &length);

            limit_slice((long)shell.arguments.count + 1, has_length, &offset, &length);
        }
        add_arguments(e, *name, context, (size_t)offset, (size_t)length);
        free(value);
        return;
    }
    if (!value) {
        if (shell.no_unset && !list)
            fail("%s: parameter not set", name);
        value = xstrdup("");
    }
    switch (*rest) {
    case '\0':
        break;
    case '#': case '%': {
        bool longest = rest[1] == *rest;
        char *pattern = expand_pattern(rest + 1 + longest);

        changed = trim(value, pattern, *rest == '%', longest);
        free(pattern);
        break;
    }
    case '/': changed = replace(value, rest + 1); break;
    case ':': changed = slice(value, rest + 1); break;
    case '^': case ',': changed = change_case(value, *rest, rest[1] == *rest); break;
    default:  fail("${%s%s}: bad substitution", name, rest);
    }
    add_value(e, changed ? changed : value, context);
    free(changed);
    free(value);
}

/* What is between ${ and }. */
static void expand_braces(struct expansion *e, const char *s, enum context context)
{
    bool length = *s == '#' && s[1] && parameter_length(s + 1, true) == strlen(s + 1);
    bool indirect = *s == '!' && name_length(s + 1);
    size_t n = parameter_length(s + (length || indirect), true);
    char *name = xstrndup(s + (length || indirect), n);

    if (!n) {
        fail("${%s}: bad substitution", s);
    } else if (length) {
        char *value = parameter(name), number[24];

        snprintf(number, sizeof(number), "%zu",
                 *name == '@' || *name == '*' ? shell.arguments.count
                                              : value ? count_characters(value) : 0);
        if (!value && shell.no_unset && name_length(name))
            fail("%s: parameter not set", name);
        add_value(e, number, context);
        free(value);
    } else if (indirect) {
        char *target = parameter(name);

        if (target && parameter_length(target, true) == strlen(target) && *target)
            expand_parameter(e, target, s + 1 + n, context);
        else
            fail("${%s}: bad substitution", s);
        free(target);
    } else {
        expand_parameter(e, name, s + n, context);
    }
    free(name);
}

/* $(( )) and not a subshell in a $( ): a parenthesis never closes one that is outside. */
static bool is_arithmetic(const char *s, size_t length)
{
    int depth = 0;

    if (length < 5 || s[2] != '(' || s[length - 2] != ')')
        return false;
    for (size_t i = 3; i < length - 2 && depth >= 0; i++)
        depth += (s[i] == '(') - (s[i] == ')');
    return depth == 0;
}

static void add_output(struct expansion *e, const char *command, enum context context)
{
    char *output = run_capture(command);

    add_value(e, output, context);
    free(output);
}

/* `command`, in which a backslash can be ahead of a few characters. */
static void expand_backquotes(struct expansion *e, const char *s, const char *end,
                              enum context context)
{
    struct text command = { 0 };

    for (; s < end; s++) {
        if (*s == '\\' && s + 1 < end &&
            (strchr("$`\\", s[1]) || (s[1] == '"' && context == QUOTED)))
            s++;
        text_add_char(&command, *s);
    }
    add_output(e, command.s ? command.s : "", context);
    text_free(&command);
}

/* One character after a backslash, as in $'\n'. Returns what comes after it. */
static const char *escape(struct text *out, const char *s)
{
    static const char from[] = "abefnrtv", to[] = "\a\b\033\f\n\r\t\v";
    const char *known = *s ? strchr(from, *s) : NULL;
    unsigned value = 0, digits = 0;

    if (known) {
        text_add_char(out, to[known - from]);
        return s + 1;
    }
    if (*s == 'x' && isxdigit((unsigned char)s[1])) {
        for (s++; digits < 2 && isxdigit((unsigned char)*s); s++, digits++)
            value = value * 16 + (unsigned)(isdigit((unsigned char)*s) ? *s - '0'
                                                                      : (*s | 0x20) - 'a' + 10);
    } else if (*s >= '0' && *s <= '7') {
        for (; digits < 3 && *s >= '0' && *s <= '7'; s++, digits++)
            value = value * 8 + (unsigned)(*s - '0');
    } else {
        value = (unsigned char)*s++;
    }
    text_add_char(out, (char)value);
    return s;
}

static void expand_escapes(struct expansion *e, const char *s, const char *end)
{
    struct text out = { 0 };

    while (s < end) {
        if (*s == '\\' && s + 1 < end)
            s = escape(&out, s + 1);
        else
            text_add_char(&out, *s++);
    }
    if (out.length)
        add_quoted(e, out.s, out.length);
    text_free(&out);
    e->exists = true;
}

/* What begins with this $. Returns what comes after it. */
static const char *expand_dollar(struct expansion *e, const char *s, enum context context)
{
    size_t length;
    char *inside;

    if (s[1] == '(' || s[1] == '{' || (s[1] == '\'' && context == PLAIN)) {
        length = substitution_length(s, context != PLAIN);
        if (s[1] == '\'') {
            expand_escapes(e, s + 2, s + length - 1);
        } else if (s[1] == '{') {
            inside = xstrndup(s + 2, length - 3);
            expand_braces(e, inside, context);
            free(inside);
        } else if (is_arithmetic(s, length)) {
            char number[24], *text;

            inside = xstrndup(s + 3, length - 5);
            text = expand_text(inside);
            snprintf(number, sizeof(number), "%ld", arithmetic(text));
            add_value(e, number, context);
            free(text);
            free(inside);
        } else {
            inside = xstrndup(s + 2, length - 3);
            add_output(e, inside, context);
            free(inside);
        }
        return s + length;
    }
    length = parameter_length(s + 1, false);
    if (length) {
        inside = xstrndup(s + 1, length);
        expand_parameter(e, inside, "", context);
        free(inside);
    } else {
        text_add_char(&e->field, '$');
        e->exists = true;
    }
    return s + 1 + length;
}

/* --------------------------------------------------------------- words ----- */

/* Something between double quotes. */
static void expand_quotes(struct expansion *e, const char *s, const char *end)
{
    size_t before = e->field.length;
    bool existed = e->exists;

    e->no_arguments = false;
    expand_range(e, s, end, QUOTED);
    e->exists = existed || !e->no_arguments || e->field.length != before;
    e->no_arguments = false;
}

static void expand_range(struct expansion *e, const char *s, const char *end,
                         enum context context)
{
    while (s < end) {
        const char *next = s + 1;

        if (*s == '\\' && next < end) {
            if (context == PLAIN || strchr("$`\\\n", *next) || (*next == '"' && context == QUOTED))
                s++;
            if (*s != '\n')             /* with a backslash, the line goes on */
                add_quoted(e, s, 1);
            e->exists = true;
            s++;
        } else if (*s == '\'' && context == PLAIN) {
            next = s + substitution_length(s, false);
            add_quoted(e, s + 1, (size_t)(next - s - 2));
            e->exists = true;
            s = next;
        } else if (*s == '"' && context != TEXT) {
            next = s + substitution_length(s, false);
            expand_quotes(e, s + 1, next - 1);
            s = next;
        } else if (*s == '$') {
            s = expand_dollar(e, s, context);
        } else if (*s == '`') {
            next = s + substitution_length(s, context != PLAIN);
            expand_backquotes(e, s + 1, next - 1, context);
            s = next;
        } else {
            if (context == PLAIN)
                text_add_char(&e->field, *s);
            else
                add_quoted(e, s, 1);
            e->exists = true;
            e->after_space = false;
            s++;
        }
    }
}

/* ~ and ~name at the start of a word. Returns what comes after it. */
static const char *expand_tilde(struct expansion *e, const char *s, const char *ends)
{
    size_t length;
    const char *home = NULL;

    if (*s != '~')
        return s;
    length = strcspn(s, ends);
    if (length == 1) {
        home = var_get("HOME");
    } else if (length == 2 && s[1] == '+') {
        home = var_get("PWD");
    } else if (length == 2 && s[1] == '-') {
        home = var_get("OLDPWD");
    } else {
        char *name = xstrndup(s + 1, length - 1);
        const struct passwd *user = getpwnam(name);

        home = user ? user->pw_dir : NULL;
        free(name);
    }
    if (!home)
        return s;
    /* A slash follows, and / is no reason to have two. */
    add_quoted(e, home, strlen(home) - (s[length] == '/' && !strcmp(home, "/")));
    e->exists = true;
    return s + length;
}

static void expand_word(struct expansion *e, const char *word)
{
    const char *s = expand_tilde(e, word, "/");

    expand_range(e, s, s + strlen(s), PLAIN);
}

/* -------------------------------------------------------------- braces ----- */

static size_t part_length(const char *s)
{
    return strchr("\\'\"$`", *s) ? substitution_length(s, false) : 1;
}

/* The } for this {, or NULL. `*comma` says whether a comma belongs to it. */
static const char *brace_end(const char *s, bool *comma)
{
    unsigned depth = 0;

    *comma = false;
    for (; *s; s += part_length(s)) {
        depth += *s == '{';
        if (*s == ',' && depth == 1)
            *comma = true;
        if (*s == '}' && --depth == 0)
            return s;
    }
    return NULL;
}

static void expand_brace(const char *word, struct list *out);

static void brace_add(const char *word, size_t prefix, const char *part, size_t length,
                      const char *rest, struct list *out)
{
    struct text t = { 0 };

    text_add(&t, word, prefix);
    text_add(&t, part, length);
    text_add_string(&t, rest);
    expand_brace(t.s, out);
    text_free(&t);
}

/* {1..5}, {5..1..2} or {a..e} */
static bool brace_sequence(const char *word, const char *start, const char *end, struct list *out)
{
    const char *s = start;
    bool letters = isalpha((unsigned char)s[1]) && s[2] == '.';
    long from, to, step = 1;
    int width = 0;
    char *at;

    from = letters ? s[1] : strtol(s + 1, &at, 10);
    if (letters)
        at = (char *)s + 2;
    else if (at == s + 1)
        return false;
    else if (s[1 + (s[1] == '-')] == '0' && at - s > 2)
        width = (int)(at - s - 1);      /* 01 keeps its zeros */
    if (strncmp(at, "..", 2))
        return false;
    s = at + 2;
    to = letters ? *s : strtol(s, &at, 10);
    if (letters ? !isalpha((unsigned char)*s) : at == s)
        return false;
    if (letters)
        at = (char *)s + 1;
    if (!strncmp(at, "..", 2)) {
        s = at + 2;
        step = labs(strtol(s, &at, 10));
    }
    if (at != end || !step)
        return false;
    for (long i = from; from <= to ? i <= to : i >= to; i += from <= to ? step : -step) {
        char number[32];

        if (letters)
            snprintf(number, sizeof(number), "%c", (char)i);
        else
            snprintf(number, sizeof(number), "%0*ld", width, i);
        brace_add(word, (size_t)(start - word), number, strlen(number), end + 1, out);
    }
    return true;
}

/* Make several words out of one with {a,b} in it. */
static void expand_brace(const char *word, struct list *out)
{
    for (const char *s = word; *s; s += part_length(s)) {
        bool comma;
        const char *end, *part;
        unsigned depth = 0;

        if (*s != '{' || !(end = brace_end(s, &comma)))
            continue;
        if (!comma) {
            if (brace_sequence(word, s, end, out))
                return;
            continue;
        }
        for (const char *at = part = s + 1; ; at += part_length(at)) {
            if (at == end || (*at == ',' && !depth)) {
                brace_add(word, (size_t)(s - word), part, (size_t)(at - part), end + 1, out);
                part = at + 1;
            }
            if (at == end)
                return;
            depth += *at == '{';
            depth -= *at == '}';
        }
    }
    list_add(out, xstrdup(word));
}

/* ------------------------------------------------------------------------- */

void expand_words(const struct word *words, struct list *out)
{
    for (; words; words = words->next) {
        struct list parts = { 0 };

        expand_brace(words->text, &parts);
        for (size_t i = 0; i < parts.count; i++) {
            struct expansion e = { .out = out };

            expand_word(&e, parts.items[i]);
            if (e.exists)
                end_field(&e);
            text_free(&e.field);
        }
        list_free(&parts);
    }
}

char *expand_pattern(const char *word)
{
    struct expansion e = { 0 };

    expand_word(&e, word);
    return text_take(&e.field);
}

char *expand_string(const char *word)
{
    char *pattern = expand_pattern(word), *s = unescape(pattern);

    free(pattern);
    return s;
}

char *expand_assignment(const char *value)
{
    struct expansion e = { 0 };
    char *s;

    while (*value) {
        const char *part = expand_tilde(&e, value, "/:"), *end = part;

        while (*end && *end != ':')
            end += part_length(end);
        end += *end == ':';
        expand_range(&e, part, end, PLAIN);
        value = end;
    }
    s = unescape(e.field.s ? e.field.s : "");
    text_free(&e.field);
    return s;
}

char *expand_text(const char *text)
{
    struct expansion e = { 0 };
    char *s;

    expand_range(&e, text, text + strlen(text), TEXT);
    s = unescape(e.field.s ? e.field.s : "");
    text_free(&e.field);
    return s;
}

void quote(struct text *out, const char *s)
{
    static const char plain[] = "%+,-./:=@_^";
    bool simple = *s != '\0';

    for (const char *c = s; *c && simple; c++)
        simple = isalnum((unsigned char)*c) || strchr(plain, *c) || (unsigned char)*c >= 0x80;
    if (simple) {
        text_add_string(out, s);
        return;
    }
    text_add_char(out, '\'');
    for (; *s; s++) {
        if (*s == '\'')
            text_add_string(out, "'\\''");
        else
            text_add_char(out, *s);
    }
    text_add_char(out, '\'');
}
