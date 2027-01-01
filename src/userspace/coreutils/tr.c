/*
 * tr.c - replace or remove characters.
 *
 * It works on bytes, as that of GNU does.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static bool delete, squeeze, complement, truncate_first;

static const struct arg_option options[] = {
    ARG_FLAG('d', "delete", &delete, "remove the characters of the first set"),
    ARG_FLAG('s', "squeeze-repeats", &squeeze, "one of several in a row, of the last set"),
    ARG_FLAG('c', "complement", &complement, "all characters that are not in the first set"),
    ARG_FLAG('C', NULL, &complement, "the same"),
    ARG_FLAG('t', "truncate-set1", &truncate_first, "a first set that is longer is cut off"),
    ARG_END
};

static const struct arg_program program = {
    .name = "tr", .operands = "set [set]",
    .summary = "Replace or remove characters of standard input. A set is such as a-z, [:upper:], "
               "\\n,\nor [x*] for as many x as are needed.",
    .options = options, .min = 1, .max = 2, .failure = 1,
};

struct set {
    unsigned char *list;
    size_t count, room;
    long fill;                  /* where [x*] is, or -1 */
    unsigned char fill_with;
};

static void add(struct set *set, int c)
{
    if (set->count == set->room)
        set->list = cu_resize(set->list, set->room = set->room ? 2 * set->room : 256);
    set->list[set->count++] = (unsigned char)c;
}

/* A character, where \n and \012 are one. */
static int parse_character(const char **s)
{
    static const char names[] = "abfnrtv", values[] = "\a\b\f\n\r\t\v";
    const char *name;
    int c = (unsigned char)*(*s)++;

    if (c != '\\' || !**s)
        return c;
    if (**s >= '0' && **s <= '7') {
        c = 0;
        for (int i = 0; i < 3 && **s >= '0' && **s <= '7'; i++)
            c = c * 8 + *(*s)++ - '0';
        return c & 0xFF;
    }
    name = strchr(names, *(*s)++);
    return name ? values[name - names] : (unsigned char)(*s)[-1];
}

static void add_class(struct set *set, const char *name, size_t length)
{
    static const struct { const char *name; int (*is)(int); } classes[] = {
        { "alnum", isalnum }, { "alpha", isalpha }, { "blank", isblank }, { "cntrl", iscntrl },
        { "digit", isdigit }, { "graph", isgraph }, { "lower", islower }, { "print", isprint },
        { "punct", ispunct }, { "space", isspace }, { "upper", isupper }, { "xdigit", isxdigit },
    };

    for (size_t i = 0; i < sizeof(classes) / sizeof(*classes); i++) {
        if (strlen(classes[i].name) != length || memcmp(classes[i].name, name, length))
            continue;
        for (int c = 0; c < 128; c++)
            if (classes[i].is(c))
                add(set, c);
        return;
    }
    args_fail(&program, "there is no class %.*s", (int)length, name);
}

/* [:name:], [=c=], [c*] or [c*5]. Returns whether it is one of them. */
static bool parse_brackets(struct set *set, const char **s)
{
    const char *text = *s + 1, *end;

    if (*text == ':' && (end = strstr(text + 1, ":]")) != NULL) {
        add_class(set, text + 1, (size_t)(end - text - 1));
        *s = end + 2;
        return true;
    }
    if (*text == '=' && text[1] && text[2] == '=' && text[3] == ']') {
        add(set, (unsigned char)text[1]);
        *s = text + 4;
        return true;
    }
    if (*text) {
        int c = parse_character(&text);
        char *after;
        long count;

        if (*text != '*')
            return false;
        count = strtol(text + 1, &after, text[1] == '0' ? 8 : 10);
        if (*after != ']' || count < 0)
            return false;
        if (!count) {
            set->fill = (long)set->count;
            set->fill_with = (unsigned char)c;
        }
        while (count--> 0)
            add(set, c);
        *s = after + 1;
        return true;
    }
    return false;
}

static struct set parse_set(const char *s)
{
    struct set set = { .fill = -1 };

    while (*s) {
        int first, last;

        if (*s == '[' && parse_brackets(&set, &s))
            continue;
        first = last = parse_character(&s);
        if (*s == '-' && s[1]) {
            s++;
            last = parse_character(&s);
            if (last < first)
                args_fail(&program, "%c-%c is the wrong way round", first, last);
        }
        for (; first <= last; first++)
            add(&set, first);
    }
    return set;
}

static void invert(struct set *set)
{
    bool has[256] = { false };

    for (size_t i = 0; i < set->count; i++)
        has[set->list[i]] = true;
    set->count = 0;
    for (int c = 0; c < 256; c++)
        if (!has[c])
            add(set, c);
}

/* Make the second set as long as the first one. */
static void extend(struct set *set, size_t count)
{
    size_t missing = count > set->count ? count - set->count : 0, at, rest;

    if (set->fill < 0) {
        if (!set->count)
            args_fail(&program, "the second set is empty");
        while (missing--)
            add(set, set->list[set->count - 1]);
        return;
    }
    at = (size_t)set->fill;
    rest = set->count - at;
    for (size_t i = 0; i < missing; i++)
        add(set, 0);
    memmove(set->list + at + missing, set->list + at, rest);
    memset(set->list + at, set->fill_with, missing);
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), last = -1, c;
    unsigned char becomes[256];
    bool removed[256] = { false }, squeezed[256] = { false }, translates;
    struct set first, second = { .fill = -1 };

    translates = count == 2 && !delete;
    if (count == 1 && !delete && !squeeze)
        args_fail(&program, "it needs a second set");
    if (count == 2 && delete && !squeeze)
        args_fail(&program, "%s is too much", argv[1]);
    first = parse_set(argv[0]);
    if (complement)
        invert(&first);
    if (count == 2)
        second = parse_set(argv[1]);
    for (c = 0; c < 256; c++)
        becomes[c] = (unsigned char)c;
    if (translates) {
        if (truncate_first && first.count > second.count)
            first.count = second.count;
        else
            extend(&second, first.count);
        for (size_t i = 0; i < first.count; i++)
            becomes[first.list[i]] = second.list[i];
    }
    if (delete)
        for (size_t i = 0; i < first.count; i++)
            removed[first.list[i]] = true;
    if (squeeze) {
        const struct set *set = count == 2 ? &second : &first;

        for (size_t i = 0; i < set->count; i++)
            squeezed[set->list[i]] = true;
    }
    while ((c = getchar()) != EOF) {
        if (removed[c])
            continue;
        c = becomes[c];
        if (c == last && squeezed[c])
            continue;
        last = c;
        putchar(c);
    }
    if (ferror(stdin)) {
        cu_perror("tr", "standard input");
        return 1;
    }
    return cu_finish("tr", 0, 1);
}
