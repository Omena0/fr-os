/*
 * regex_compile.c - regcomp(): read a regular expression and make a program of it.
 *
 * First it becomes a tree, since what is repeated {3,5} times has to be written out five times.
 */
#include "regex_impl.h"
#include <limits.h>
#include <regex.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_REPEAT      32767
#define MAX_DEPTH       200             /* of groups in groups */
#define MAX_LENGTH      200000          /* of the program */
#define NO_LIMIT        (-1)

enum kind { ONE, GROUP, ALTERNATIVES, REPEAT };

/* The nodes that follow each other are linked with next. */
struct node {
    enum kind kind;
    struct node *next;
    struct node *child;         /* the first one of a group or of what is repeated */
    struct node *other;         /* ALTERNATIVES: `child` or this */
    struct instruction code;    /* ONE */
    int number;                 /* GROUP */
    int min, max;               /* REPEAT */
    struct node *allocated;     /* all of them, to free them */
};

struct parser {
    const char *at;
    bool extended, newline, any_case;
    int error;
    int depth;
    unsigned char *closed;      /* whether a group is complete, by number */
    struct node *nodes;
    struct __regex *re;
};

static void fail(struct parser *p, int error)
{
    if (!p->error)
        p->error = error;
}

static struct node *new_node(struct parser *p, enum kind kind)
{
    struct node *node = calloc(1, sizeof(*node));

    if (!node) {
        fail(p, REG_ESPACE);
        return NULL;
    }
    node->kind = kind;
    node->allocated = p->nodes;
    p->nodes = node;
    return node;
}

static struct node *new_one(struct parser *p, enum op op, int a)
{
    struct node *node = new_node(p, ONE);

    if (node)
        node->code = (struct instruction){ op, a, 0 };
    return node;
}

/* ------------------------------------------------------------------ sets --- */

static struct set *new_set(struct parser *p)
{
    struct __regex *re = p->re;
    struct set *more = realloc(re->sets, (re->set_count + 1) * sizeof(*more));

    if (!more) {
        fail(p, REG_ESPACE);
        return NULL;
    }
    re->sets = more;
    return memset(&more[re->set_count++], 0, sizeof(*more));
}

static void add_range(struct parser *p, struct set *set, wint_t first, wint_t last)
{
    struct range *more = realloc(set->ranges, (set->range_count + 1) * sizeof(*more));

    if (!more) {
        fail(p, REG_ESPACE);
        return;
    }
    set->ranges = more;
    more[set->range_count++] = (struct range){ first, last };
}

static bool in_ranges(const struct set *set, wint_t c)
{
    for (size_t i = 0; i < set->range_count; i++)
        if (c >= set->ranges[i].first && c <= set->ranges[i].last)
            return true;
    for (unsigned type = 1; set->classes >> type; type++)
        if (set->classes >> type & 1 && iswctype(c, type))
            return true;
    return false;
}

static bool look_up(const struct set *set, wint_t c, bool any_case)
{
    bool found = in_ranges(set, c) ||
                 (any_case && (in_ranges(set, towlower(c)) || in_ranges(set, towupper(c))));

    return found != set->inverted;
}

bool __regex_set_has(const struct set *set, wint_t c, bool any_case)
{
    return c < 128 ? set->ascii[c / 64] >> (c % 64) & 1 : look_up(set, c, any_case);
}

/* Returns the node for it, after everything was added. `in_line`: [^a] is no newline. */
static struct node *finish_set(struct parser *p, struct set *set, bool in_line)
{
    for (wint_t c = 0; c < 128; c++)
        if (look_up(set, c, p->any_case) && !(c == '\n' && set->inverted && in_line))
            set->ascii[c / 64] |= 1ull << (c % 64);
    return new_one(p, OP_SET, (int)(set - p->re->sets));
}

static wint_t next_character(struct parser *p)
{
    wint_t c;

    /* The 0 at the end is part of no character, so there is no need to look for it. */
    p->at += __regex_decode(p->at, 4, &c);
    return c;
}

/* One end of a range: a character, or [.x.]. */
static wint_t parse_range_end(struct parser *p)
{
    wint_t c;

    if (p->at[0] != '[' || p->at[1] != '.')
        return next_character(p);
    p->at += 2;
    if (!*p->at) {
        fail(p, REG_EBRACK);
        return 0;
    }
    c = next_character(p);
    if (p->at[0] != '.' || p->at[1] != ']')
        fail(p, REG_ECOLLATE);
    else
        p->at += 2;
    return c;
}

/* [:alpha:] or [=a=], after the first bracket. */
static void parse_class(struct parser *p, struct set *set)
{
    char kind = *p->at, name[16], closing[] = { kind, ']', '\0' };
    const char *end = strstr(p->at + 1, closing);
    size_t length = end ? (size_t)(end - p->at - 1) : 0;
    wctype_t type;

    if (!end) {
        fail(p, REG_EBRACK);
        return;
    }
    p->at++;
    if (kind == '=') {
        wint_t c = next_character(p);

        if (p->at != end)
            fail(p, REG_ECOLLATE);
        else
            add_range(p, set, c, c);
    } else {
        snprintf(name, sizeof(name), "%.*s", (int)(length < sizeof(name) ? length : 0), p->at);
        type = wctype(name);
        if (!type)
            fail(p, REG_ECTYPE);
        else
            set->classes |= 1u << type;
    }
    p->at = end + 2;
}

/* After the [. */
static struct node *parse_set(struct parser *p)
{
    struct set *set = new_set(p);
    const char *first;

    if (!set)
        return NULL;
    if (*p->at == '^') {
        set->inverted = true;
        p->at++;
    }
    for (first = p->at; *p->at != ']' || p->at == first;) {
        wint_t from, to;

        if (!*p->at)
            fail(p, REG_EBRACK);
        if (p->error)
            return NULL;
        if (*p->at == '[' && (p->at[1] == ':' || p->at[1] == '=')) {
            p->at++;
            parse_class(p, set);
            continue;
        }
        from = to = parse_range_end(p);
        if (*p->at == '-' && p->at[1] && p->at[1] != ']') {
            p->at++;
            to = parse_range_end(p);
            if (to < from)
                fail(p, REG_ERANGE);
        }
        add_range(p, set, from, to);
    }
    p->at++;
    return finish_set(p, set, p->newline);
}

/* \w and \s, and with a capital everything else. */
static struct node *class_escape(struct parser *p, char letter)
{
    bool word = letter == 'w' || letter == 'W';
    struct set *set = new_set(p);

    if (!set)
        return NULL;
    set->inverted = letter == 'W' || letter == 'S';
    set->classes = 1u << wctype(word ? "alnum" : "space");
    if (word)
        add_range(p, set, '_', '_');
    return finish_set(p, set, false);
}

/* ------------------------------------------------------------- the rest --- */

/* Whether `symbol` comes next, as the kind of expression writes it: ( or \(. */
static bool is_symbol(const struct parser *p, char symbol)
{
    return p->extended ? *p->at == symbol : *p->at == '\\' && p->at[1] == symbol;
}

static void skip_symbol(struct parser *p)
{
    p->at += p->extended ? 1 : 2;
}

static int parse_number(const char **s)
{
    int n = -1;

    for (; **s >= '0' && **s <= '9'; ++*s)
        n = n > MAX_REPEAT ? n : (n < 0 ? 0 : n) * 10 + (**s - '0');
    return n;
}

/* {n}, {n,}, {,m} or {n,m}. Returns false if it is none, which the caller decides about. */
static bool parse_interval(struct parser *p, int *min, int *max)
{
    const char *s = p->at + (p->extended ? 1 : 2);

    *min = *max = parse_number(&s);
    if (*s == ',') {
        s++;
        *max = parse_number(&s);
        if (*min < 0 && *max < 0 && *s != '}')
            return false;
        if (*min < 0)
            *min = 0;
    } else if (*min < 0) {
        return false;
    }
    if (!p->extended && *s++ != '\\')
        return false;
    if (*s != '}')
        return false;
    if (*min > MAX_REPEAT || *max > MAX_REPEAT || (*max >= 0 && *max < *min))
        fail(p, REG_BADBR);
    p->at = s + 1;
    return true;
}

static bool parse_repeat(struct parser *p, int *min, int *max)
{
    *max = NO_LIMIT;
    if (*p->at == '*') {
        *min = 0;
        p->at++;
    } else if (is_symbol(p, '+')) {
        *min = 1;
        skip_symbol(p);
    } else if (is_symbol(p, '?')) {
        *min = 0;
        *max = 1;
        skip_symbol(p);
    } else if (is_symbol(p, '{')) {
        if (!parse_interval(p, min, max)) {
            /* In an extended one the brace then stands for itself. */
            if (!p->extended)
                fail(p, strchr(p->at, '}') ? REG_BADBR : REG_EBRACE);
            return false;
        }
    } else {
        return false;
    }
    return true;
}

static struct node *parse_alternatives(struct parser *p);

/* Any case of a character is part of the comparison, so it is stored as a small one. */
static struct node *character(struct parser *p, wint_t c)
{
    return new_one(p, OP_CHAR, (int)(p->any_case ? towlower(c) : c));
}

static struct node *parse_group(struct parser *p)
{
    struct node *node = new_node(p, GROUP);
    unsigned char *closed;

    skip_symbol(p);
    if (!node)
        return NULL;
    if (++p->depth > MAX_DEPTH) {
        fail(p, REG_ESPACE);
        return NULL;
    }
    node->number = ++p->re->groups;
    closed = realloc(p->closed, (size_t)node->number + 1);
    if (!closed) {
        fail(p, REG_ESPACE);
        return NULL;
    }
    p->closed = closed;
    closed[node->number] = false;
    node->child = parse_alternatives(p);
    if (!is_symbol(p, ')'))
        fail(p, REG_EPAREN);
    else
        skip_symbol(p);
    p->closed[node->number] = true;
    p->depth--;
    return node;
}

static struct node *parse_escape(struct parser *p)
{
    static const struct { char letter; enum op op; } places[] = {
        { '<', OP_WORD_START }, { '>', OP_WORD_END }, { 'b', OP_WORD_EDGE },
        { 'B', OP_NO_WORD_EDGE }, { '`', OP_TEXT_START }, { '\'', OP_TEXT_END },
    };
    char c = p->at[1];

    if (!c) {
        fail(p, REG_EESCAPE);
        return NULL;
    }
    p->at++;
    if (c >= '1' && c <= '9') {
        int number = c - '0';

        p->at++;
        if (number > p->re->groups || !p->closed[number]) {
            fail(p, REG_ESUBREG);
            return NULL;
        }
        p->re->has_references = true;
        return new_one(p, OP_REFERENCE, number);
    }
    if (strchr("wWsS", c)) {
        p->at++;
        return class_escape(p, c);
    }
    for (size_t i = 0; i < sizeof(places) / sizeof(*places); i++)
        if (places[i].letter == c) {
            p->at++;
            return new_one(p, places[i].op, 0);
        }
    return character(p, next_character(p));
}

/* One thing that can be repeated. `first` is for the start of a group or an alternative. */
static struct node *parse_one(struct parser *p, bool first)
{
    if (is_symbol(p, '('))
        return parse_group(p);
    switch (*p->at) {
    case '[':
        p->at++;
        return parse_set(p);
    case '.':
        p->at++;
        return new_one(p, p->newline ? OP_ANY_IN_LINE : OP_ANY, 0);
    case '\\':
        return parse_escape(p);
    case '^':
        if (!p->extended && !first)
            break;
        p->at++;
        return new_one(p, OP_LINE_START, 0);
    case '$':
        if (!p->extended && p->at[1] && strncmp(p->at + 1, "\\)", 2) &&
            strncmp(p->at + 1, "\\|", 2))
            break;
        p->at++;
        return new_one(p, OP_LINE_END, 0);
    }
    return character(p, next_character(p));
}

/* Things that follow each other. */
static struct node *parse_sequence(struct parser *p)
{
    struct node *first = NULL, **end = &first, *one;
    bool at_start = true;
    int min, max;

    while (*p->at && !p->error && !is_symbol(p, '|') &&
           !(is_symbol(p, ')') && (p->depth || !p->extended))) {
        /* There is nothing to repeat yet. In a basic expression a star then is a star. */
        if (at_start && p->extended && strchr("*+?", *p->at)) {
            p->at++;
            continue;
        }
        one = parse_one(p, at_start);
        if (!one)
            break;
        at_start = !p->extended && one->kind == ONE && one->code.op == OP_LINE_START;
        while (!at_start && !p->error && parse_repeat(p, &min, &max)) {
            struct node *repeat = new_node(p, REPEAT);

            if (!repeat)
                break;
            repeat->child = one;
            repeat->min = min;
            repeat->max = max;
            one = repeat;
        }
        *end = one;
        end = &one->next;
    }
    return first;
}

static struct node *parse_alternatives(struct parser *p)
{
    struct node *first = parse_sequence(p), *node, **end = &first;

    while (!p->error && is_symbol(p, '|')) {
        skip_symbol(p);
        node = new_node(p, ALTERNATIVES);
        if (!node)
            break;
        node->child = *end;
        node->other = parse_sequence(p);
        *end = node;
        end = &node->other;
    }
    return first;
}

/* ------------------------------------------------------------- the code --- */

static int emit(struct parser *p, enum op op, int a, int b)
{
    struct __regex *re = p->re;

    if (re->length == re->room) {
        size_t room = re->room ? re->room * 2 : 32;
        struct instruction *more = room > 2 * MAX_LENGTH ? NULL
                                                         : realloc(re->code, room * sizeof(*more));

        if (!more) {
            fail(p, REG_ESPACE);
            return 0;
        }
        re->code = more;
        re->room = room;
    }
    re->code[re->length] = (struct instruction){ op, a, b };
    return (int)re->length++;
}

static void generate(struct parser *p, const struct node *node);

static void generate_repeat(struct parser *p, const struct node *node)
{
    struct instruction *code;
    int start, split = -1, mark, optional = 0;

    for (int i = 0; i < node->min - (node->max == NO_LIMIT) && !p->error; i++)
        generate(p, node->child);
    if (node->max == NO_LIMIT) {
        /* Once, or for * not even that, and then again and again. */
        if (!node->min)
            split = emit(p, OP_SPLIT, (int)p->re->length + 1, 0);
        mark = p->re->slots++;
        start = emit(p, OP_MARK, mark, 0);
        generate(p, node->child);
        emit(p, OP_PROGRESS, mark, (int)p->re->length + 2);
        emit(p, OP_SPLIT, start, (int)p->re->length + 1);
        if (split >= 0 && !p->error)
            p->re->code[split].b = (int)p->re->length;
        return;
    }
    /* Each one that can be left out goes to the end, which is not known yet. */
    for (int i = node->min; i < node->max && !p->error; i++, optional++) {
        split = emit(p, OP_SPLIT, (int)p->re->length + 1, split);
        generate(p, node->child);
    }
    code = p->re->code;
    while (optional-- && !p->error) {
        int before = code[split].b;

        code[split].b = (int)p->re->length;
        split = before;
    }
}

static void generate(struct parser *p, const struct node *node)
{
    int split, jump;

    for (; node && !p->error; node = node->next) {
        switch (node->kind) {
        case ONE:
            emit(p, node->code.op, node->code.a, 0);
            break;
        case GROUP:
            emit(p, OP_SAVE, 2 * node->number, 0);
            generate(p, node->child);
            emit(p, OP_SAVE, 2 * node->number + 1, 0);
            break;
        case REPEAT:
            generate_repeat(p, node);
            break;
        case ALTERNATIVES:
            split = emit(p, OP_SPLIT, (int)p->re->length + 1, 0);
            generate(p, node->child);
            jump = emit(p, OP_JUMP, 0, 0);
            if (p->error)
                break;
            p->re->code[split].b = (int)p->re->length;
            generate(p, node->other);
            p->re->code[jump].a = (int)p->re->length;
            break;
        }
    }
}

/* ------------------------------------------ what a match can start with --- */

static void first_byte(struct __regex *re, wint_t c)
{
    unsigned byte = c >= REGEX_BAD_BYTE ? c - REGEX_BAD_BYTE
                    : c < 0x80 ? c
                    : c < 0x800 ? 0xC0 | c >> 6
                    : c < 0x10000 ? 0xE0 | c >> 12 : 0xF0 | c >> 18;

    re->first[byte / 64] |= 1ull << (byte % 64);
}

/* Most positions in a text can be skipped with this. */
static void find_first_bytes(struct __regex *re)
{
    bool *seen = calloc(re->length, sizeof(*seen));
    int *todo = calloc(re->length, sizeof(*todo)), count = 0, pc;
    bool any = !seen || !todo;

#define VISIT(target) do { int t_ = (target); if (!seen[t_]) seen[t_] = true, todo[count++] = t_; } while (0)
    if (!any)
        VISIT(0);
    while (!any && count) {
        const struct instruction *in = &re->code[pc = todo[--count]];

        switch (in->op) {
        case OP_CHAR:
            first_byte(re, (wint_t)in->a);
            if (re->flags & REG_ICASE)
                first_byte(re, towupper((wint_t)in->a));
            break;
        case OP_SET:
            re->first[0] |= re->sets[in->a].ascii[0];
            re->first[1] |= re->sets[in->a].ascii[1];
            re->first[2] = re->first[3] = ~0ull;
            break;
        case OP_MATCH:
        case OP_ANY:
        case OP_ANY_IN_LINE:
        case OP_REFERENCE:
            any = true;
            break;
        case OP_JUMP:
            VISIT(in->a);
            break;
        case OP_SPLIT:
            VISIT(in->a);
            VISIT(in->b);
            break;
        case OP_PROGRESS:
            VISIT(in->b);
            VISIT(pc + 1);
            break;
        default:
            VISIT(pc + 1);
            break;
        }
    }
#undef VISIT
    if (any)
        memset(re->first, 0xFF, sizeof(re->first));
    free(seen);
    free(todo);
}

/* ------------------------------------------------------------ interface --- */

int regcomp(regex_t *out, const char *pattern, int flags)
{
    struct __regex *re = calloc(1, sizeof(*re));
    struct parser p = {
        .at = pattern, .extended = flags & REG_EXTENDED, .newline = flags & REG_NEWLINE,
        .any_case = flags & REG_ICASE, .re = re,
    };
    struct node *tree;
    size_t first;

    out->__program = re;
    out->re_nsub = 0;
    if (!re)
        return REG_ESPACE;
    re->flags = flags;
    tree = parse_alternatives(&p);
    if (!p.error && *p.at)
        fail(&p, REG_EPAREN);           /* a ) too many */
    re->slots = 2 * (re->groups + 1);
    if (!p.error) {
        emit(&p, OP_SAVE, 0, 0);
        generate(&p, tree);
        emit(&p, OP_SAVE, 1, 0);
        emit(&p, OP_MATCH, 0, 0);
    }
    while (p.nodes) {
        struct node *next = p.nodes->allocated;

        free(p.nodes);
        p.nodes = next;
    }
    free(p.closed);
    if (p.error) {
        regfree(out);
        return p.error;
    }
    for (first = 0; re->code[first].op == OP_SAVE; first++)
        ;
    re->starts_line = re->code[first].op == OP_LINE_START;
    find_first_bytes(re);
    out->re_nsub = (size_t)re->groups;
    return 0;
}

void regfree(regex_t *out)
{
    struct __regex *re = out->__program;

    if (!re)
        return;
    for (size_t i = 0; i < re->set_count; i++)
        free(re->sets[i].ranges);
    free(re->sets);
    free(re->code);
    free(re);
    out->__program = NULL;
}

size_t regerror(int error, const regex_t *re, char *buf, size_t size)
{
    static const char *const messages[] = {
        [REG_NOERROR] = "Success", [REG_NOMATCH] = "No match",
        [REG_BADPAT] = "Invalid regular expression",
        [REG_ECOLLATE] = "Invalid collation character",
        [REG_ECTYPE] = "Invalid character class name", [REG_EESCAPE] = "Trailing backslash",
        [REG_ESUBREG] = "Invalid back reference", [REG_EBRACK] = "Unmatched [",
        [REG_EPAREN] = "Unmatched ( or )", [REG_EBRACE] = "Unmatched \\{",
        [REG_BADBR] = "Invalid content of \\{\\}", [REG_ERANGE] = "Invalid range end",
        [REG_ESPACE] = "Regular expression too big",
        [REG_BADRPT] = "Invalid preceding regular expression",
    };
    const char *message = error >= 0 && (size_t)error < sizeof(messages) / sizeof(*messages)
                              ? messages[error] : "Unknown error";

    (void)re;
    return (size_t)snprintf(buf, size, "%s", message) + 1;
}
