/*
 * parse.c - from text to a tree of commands.
 *
 * The parser asks its source for more text when it needs some, so it works the same way for a
 * file, for a string, and for somebody who types. It keeps positions and not pointers, as the
 * text moves when it grows.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "sh.h"

enum token {
    TOKEN_END, TOKEN_NEWLINE, TOKEN_WORD,
    TOKEN_AND, TOKEN_OR, TOKEN_SEMICOLON, TOKEN_CASE_END, TOKEN_CASE_FALL, TOKEN_BACKGROUND,
    TOKEN_PIPE, TOKEN_PIPE_ERR, TOKEN_OPEN, TOKEN_CLOSE,
    TOKEN_REDIRECT,
};

struct parser {
    struct source *in;
    struct arena *arena;
    bool failed;
    bool inner;                 /* in a $( ), whose text stays as it is */
    bool quoted;                /* between double quotes, where a ' is nothing special */

    enum token token;           /* the next one */
    size_t start;               /* and where it is */
    char *word;                 /* of TOKEN_WORD */
    enum redirect_type redirect;        /* of TOKEN_REDIRECT */
    int fd;                     /* and the number ahead of it, or -1 */
    bool strip_tabs;
    size_t end;                 /* where the token before it ended */

    struct redirect *here[16];  /* here-documents whose text begins after this line */
    unsigned here_count;
};

static struct node *parse_list(struct parser *p, bool many_lines);
static void scan_word_part(struct parser *p);
static struct node *parse_compound(struct parser *p);

/* -------------------------------------------------------------- source ----- */

void source_add(struct source *s, const char *text, size_t length)
{
    s->text = xrealloc(s->text, s->length + length + 1);
    memcpy(s->text + s->length, text, length);
    s->length += length;
    s->text[s->length] = '\0';
}

void source_free(struct source *s)
{
    free(s->text);
    s->text = NULL;
    s->length = s->at = 0;
}

/* The character at the position, or 0 at the end. */
static char peek(struct parser *p)
{
    struct source *s = p->in;

    while (s->at == s->length) {
        if (!s->more || !s->more(s, !s->started))
            return '\0';
    }
    return s->text[s->at];
}

static char peek_second(struct parser *p)
{
    struct source *s = p->in;

    return s->at + 1 < s->length ? s->text[s->at + 1] : '\0';
}

static void skip(struct parser *p)
{
    if (p->in->text[p->in->at++] == '\n')
        p->in->line++;
}

static void error(struct parser *p, const char *what)
{
    if (interrupted())
        p->failed = true;
    if (!p->failed && p->in->line && !shell.interactive)
        complain("line %u: syntax error: %s", p->in->line, what);
    else if (!p->failed)
        complain("syntax error: %s", what);
    p->failed = true;
    p->token = TOKEN_END;
}

static void unexpected(struct parser *p)
{
    char message[80];

    if (p->token == TOKEN_END)
        error(p, "it ends too early");
    else if (p->token == TOKEN_NEWLINE)
        error(p, "unexpected end of the line");
    else {
        snprintf(message, sizeof(message), "unexpected '%.*s'",
                 (int)(p->in->at - p->start > 40 ? 40 : p->in->at - p->start),
                 p->in->text + p->start);
        error(p, message);
    }
}

/* ------------------------------------------------------------- aliases ----- */

/* Put the text of an alias in place of its name. */
static bool use_alias(struct parser *p)
{
    struct source *s = p->in;
    const struct alias *alias = p->inner ? NULL : alias_find(p->word);
    size_t length, old = s->at - p->start;

    while (s->alias_count && s->at > s->aliases[s->alias_count - 1].end)
        s->alias_count--;
    if (!alias || s->alias_count == sizeof(s->aliases) / sizeof(*s->aliases))
        return false;
    for (unsigned i = 0; i < s->alias_count; i++)
        if (s->aliases[i].alias == alias)
            return false;
    length = strlen(alias->value);
    s->text = xrealloc(s->text, s->length + length + 1);
    memmove(s->text + p->start + length, s->text + s->at, s->length - s->at + 1);
    memcpy(s->text + p->start, alias->value, length);
    s->length += length - old;
    s->at = p->start;
    for (unsigned i = 0; i < s->alias_count; i++)
        s->aliases[i].end += length - old;
    s->aliases[s->alias_count].alias = alias;
    s->aliases[s->alias_count++].end = p->start + length;
    return true;
}

/* ------------------------------------------------- the parts of words ------ */

/* Skip up to and with this character. */
static void scan_to(struct parser *p, char end, bool escapes)
{
    char c;

    while ((c = peek(p)) != end) {
        if (!c) {
            error(p, end == '`' ? "a ` is missing" : "a quote is not closed");
            return;
        }
        skip(p);
        if (c == '\\' && escapes && peek(p))
            skip(p);
    }
    skip(p);
}

/* After $(( or ((, up to and with )). Returns false if it is a subshell in parentheses. */
static bool scan_arithmetic(struct parser *p)
{
    size_t start = p->in->at;
    unsigned line = p->in->line, depth = 0;
    char c;

    while ((c = peek(p)) != '\0') {
        if (c == ')' && !depth) {
            skip(p);
            if (peek(p) != ')')
                break;
            skip(p);
            return true;
        }
        depth += c == '(';
        depth -= c == ')';
        if (c == '\\' || c == '\'' || c == '"' || c == '$' || c == '`')
            scan_word_part(p);
        else
            skip(p);
        if (p->failed)
            return true;
    }
    p->in->at = start;
    p->in->line = line;
    return false;
}

/* After $(, up to and with the ). Only the parser knows where that is. */
static void scan_commands(struct parser *p)
{
    struct parser inner = { .in = p->in, .arena = arena_create(), .inner = true };

    parse_list(&inner, true);
    if (!inner.failed && inner.token != TOKEN_CLOSE)
        unexpected(&inner);
    p->failed |= inner.failed;
    arena_put(inner.arena);
}

/* After ${. */
static void scan_braces(struct parser *p)
{
    char c;

    while ((c = peek(p)) != '}') {
        if (!c) {
            error(p, "a } is missing");
            return;
        }
        if (c == '\\' || (c == '\'' && !p->quoted) || c == '"' || c == '$' || c == '`')
            scan_word_part(p);
        else
            skip(p);
        if (p->failed)
            return;
    }
    skip(p);
}

static void scan_dollar(struct parser *p)
{
    skip(p);
    if (peek(p) == '(') {
        skip(p);
        if (peek(p) == '(') {
            skip(p);
            if (scan_arithmetic(p))
                return;
            p->in->at--;
        }
        scan_commands(p);
    } else if (peek(p) == '{') {
        skip(p);
        scan_braces(p);
    } else if (peek(p) == '\'' && !p->quoted) {
        skip(p);
        scan_to(p, '\'', true);
    }
}

/* One character of a word, or something in quotes or with a $. */
static void scan_word_part(struct parser *p)
{
    char c = peek(p);
    bool quoted = p->quoted;

    switch (c) {
    case '\\':
        skip(p);
        if (peek(p))
            skip(p);
        break;
    case '\'':
        skip(p);
        scan_to(p, '\'', false);
        break;
    case '`':
        skip(p);
        scan_to(p, '`', true);
        break;
    case '$':
        scan_dollar(p);
        break;
    case '"':
        skip(p);
        p->quoted = true;
        while ((c = peek(p)) != '"' && !p->failed) {
            if (!c)
                error(p, "a quote is not closed");
            else if (c == '$' || c == '`' || c == '\\')
                scan_word_part(p);
            else
                skip(p);
        }
        if (!p->failed)
            skip(p);
        p->quoted = quoted;
        break;
    default:
        skip(p);
    }
}

size_t substitution_length(const char *s, bool quoted)
{
    struct source in = { .text = (char *)s, .length = strlen(s) };
    struct parser p = { .in = &in, .quoted = quoted };

    scan_word_part(&p);
    return in.at;
}

/* -------------------------------------------------------------- tokens ----- */

static void read_here_documents(struct parser *p)
{
    for (unsigned i = 0; i < p->here_count; i++) {
        struct redirect *r = p->here[i];
        struct text text = { 0 };

        while (peek(p)) {
            struct source *s = p->in;
            size_t start = s->at, length;

            while (peek(p) && peek(p) != '\n')
                skip(p);
            while (r->strip_tabs && s->text[start] == '\t')
                start++;
            length = s->at - start;
            if (peek(p))
                skip(p);
            if (length == strlen(r->end) && !memcmp(s->text + start, r->end, length))
                break;
            text_add(&text, s->text + start, length);
            text_add_char(&text, '\n');
        }
        r->target = arena_copy(p->arena, text.s ? text.s : "", text.length);
        text_free(&text);
    }
    p->here_count = 0;
}

static bool is_meta(char c)
{
    return !c || strchr(" \t\n|&;()<>", c);
}

static void redirect_token(struct parser *p, enum redirect_type type, unsigned length)
{
    p->token = TOKEN_REDIRECT;
    p->redirect = type;
    p->in->at += length;
}

static bool operator(struct parser *p)
{
    static const struct {
        const char *text;
        enum token token;
        enum redirect_type redirect;
    } operators[] = {           /* longer ones first */
        { "&>>", TOKEN_REDIRECT, REDIRECT_APPEND_ERR }, { "<<<", TOKEN_REDIRECT, REDIRECT_HERE_STRING },
        { "<<-", TOKEN_REDIRECT, REDIRECT_HERE },
        { "&&", TOKEN_AND, 0 }, { "||", TOKEN_OR, 0 }, { ";;", TOKEN_CASE_END, 0 },
        { ";&", TOKEN_CASE_FALL, 0 }, { "|&", TOKEN_PIPE_ERR, 0 },
        { "&>", TOKEN_REDIRECT, REDIRECT_OUT_ERR }, { "<<", TOKEN_REDIRECT, REDIRECT_HERE },
        { ">>", TOKEN_REDIRECT, REDIRECT_APPEND }, { ">|", TOKEN_REDIRECT, REDIRECT_CLOBBER },
        { "<>", TOKEN_REDIRECT, REDIRECT_BOTH }, { "<&", TOKEN_REDIRECT, REDIRECT_COPY },
        { ">&", TOKEN_REDIRECT, REDIRECT_COPY },
        { "<", TOKEN_REDIRECT, REDIRECT_IN }, { ">", TOKEN_REDIRECT, REDIRECT_OUT },
        { ";", TOKEN_SEMICOLON, 0 }, { "&", TOKEN_BACKGROUND, 0 }, { "|", TOKEN_PIPE, 0 },
        { "(", TOKEN_OPEN, 0 }, { ")", TOKEN_CLOSE, 0 },
    };
    const char *at = p->in->text + p->in->at;

    for (size_t i = 0; i < sizeof(operators) / sizeof(*operators); i++) {
        size_t length = strlen(operators[i].text);

        if (strncmp(at, operators[i].text, length))
            continue;
        p->token = operators[i].token;
        p->strip_tabs = !strcmp(operators[i].text, "<<-");
        if (p->token == TOKEN_REDIRECT) {
            if (p->fd < 0)
                p->fd = *at == '<' ? 0 : 1;
            redirect_token(p, operators[i].redirect, (unsigned)length);
        } else {
            p->in->at += length;
        }
        return true;
    }
    return false;
}

/* Skip blanks, comments, and lines that go on. */
static char skip_blanks(struct parser *p)
{
    char c;

    for (;;) {
        c = peek(p);
        if (c == '\\' && p->in->at + 1 == p->in->length && p->in->more)
            p->in->more(p->in, false);
        if (c == '\\' && peek_second(p) == '\n') {
            skip(p);
            skip(p);
        } else if (c == ' ' || c == '\t' || c == '\r') {
            skip(p);
        } else if (c == '#') {
            while (peek(p) && peek(p) != '\n')
                skip(p);
        } else {
            return c;
        }
    }
}

/* Look at the next token. */
static void next(struct parser *p)
{
    size_t digits = 0;
    char c;

    if (p->failed)
        return;
    p->end = p->in->at;
    c = skip_blanks(p);
    p->start = p->in->at;
    p->word = NULL;
    p->fd = -1;
    if (!c) {
        p->token = TOKEN_END;
        return;
    }
    p->in->started = true;
    if (c == '\n') {
        skip(p);
        p->token = TOKEN_NEWLINE;
        read_here_documents(p);
        return;
    }
    while (isdigit((unsigned char)p->in->text[p->in->at + digits]))
        digits++;
    if (digits && strchr("<>", p->in->text[p->in->at + digits]) &&
        p->in->text[p->in->at + digits]) {
        p->fd = atoi(p->in->text + p->in->at);
        p->in->at += digits;
    }
    if (operator(p))
        return;

    while (!is_meta(peek(p)) && !p->failed) {
        /* A line that goes on does so in the middle of a word as well. */
        if (peek(p) == '\\' && peek_second(p) == '\n') {
            struct source *s = p->in;

            memmove(s->text + s->at, s->text + s->at + 2, s->length - s->at - 1);
            s->length -= 2;
            s->line++;
            continue;
        }
        scan_word_part(p);
    }
    if (p->failed)
        return;
    p->token = TOKEN_WORD;
    p->word = arena_copy(p->arena, p->in->text + p->start, p->in->at - p->start);
}

static bool at_word(struct parser *p, const char *word)
{
    return p->token == TOKEN_WORD && !strcmp(p->word, word);
}

static void expect_word(struct parser *p, const char *word)
{
    char message[40];

    if (at_word(p, word)) {
        next(p);
    } else if (p->token == TOKEN_END) {
        snprintf(message, sizeof(message), "'%s' is missing", word);
        error(p, message);
    } else {
        unexpected(p);
    }
}

static void skip_newlines(struct parser *p)
{
    while (p->token == TOKEN_NEWLINE)
        next(p);
}

/* ------------------------------------------------------------ commands ----- */

static struct node *node_create(struct parser *p, enum node_type type)
{
    struct node *n = arena_alloc(p->arena, sizeof(*n));

    n->type = type;
    n->line = p->in->line;
    n->arena = p->arena;
    return n;
}

static struct node *pair(struct parser *p, enum node_type type, struct node *left,
                         struct node *right)
{
    struct node *n = node_create(p, type);

    n->left = left;
    n->right = right;
    return n;
}

static struct word ***add_word(struct parser *p, struct word ***end)
{
    struct word *w = arena_alloc(p->arena, sizeof(*w));

    w->text = p->word;
    **end = w;
    *end = &w->next;
    return end;
}

/* The word without its quotes, as it ends a here-document. */
static char *unquoted(struct parser *p, const char *word, bool *quoted)
{
    char *copy = arena_copy(p->arena, word, strlen(word)), *to = copy;

    *quoted = strpbrk(word, "\\'\"") != NULL;
    for (const char *s = word; *s; s++) {
        if (*s == '\\' && s[1])
            *to++ = *++s;
        else if (*s != '\'' && *s != '"')
            *to++ = *s;
    }
    *to = '\0';
    return copy;
}

static bool parse_redirect(struct parser *p, struct redirect ***end)
{
    struct redirect *r;

    if (p->token != TOKEN_REDIRECT)
        return false;
    r = arena_alloc(p->arena, sizeof(*r));
    r->type = p->redirect;
    r->fd = p->fd;
    r->strip_tabs = p->strip_tabs;
    next(p);
    if (p->token != TOKEN_WORD) {
        unexpected(p);
        return false;
    }
    r->target = p->word;
    if (r->type == REDIRECT_HERE) {
        r->end = unquoted(p, p->word, &r->literal);
        if (p->here_count == sizeof(p->here) / sizeof(*p->here)) {
            error(p, "too many here-documents");
            return false;
        }
        p->here[p->here_count++] = r;
    }
    **end = r;
    *end = &r->next;
    next(p);
    return true;
}

static struct node *parse_function(struct parser *p, char *name)
{
    struct node *n = node_create(p, NODE_FUNCTION);

    n->name = name;
    skip_newlines(p);
    n->left = parse_compound(p);
    if (!n->left && !p->failed)
        unexpected(p);
    return n;
}

static struct node *parse_simple(struct parser *p)
{
    struct node *n = node_create(p, NODE_COMMAND);
    struct word **words = &n->words, **assignments = &n->assignments;
    struct redirect **redirects = &n->redirects;

    for (;;) {
        if (parse_redirect(p, &redirects))
            continue;
        if (p->token != TOKEN_WORD)
            break;
        if (!n->words && is_assignment(p->word)) {
            add_word(p, &assignments);
            next(p);
            continue;
        }
        /* The alias of the first word, also when something is ahead of it. */
        if (!n->words && (n->assignments || n->redirects) && use_alias(p)) {
            next(p);
            continue;
        }
        add_word(p, &words);
        next(p);
        if (p->token == TOKEN_OPEN && n->words && !n->words->next && !n->assignments &&
            !n->redirects) {
            next(p);
            if (p->token != TOKEN_CLOSE) {
                unexpected(p);
                return NULL;
            }
            next(p);
            return parse_function(p, n->words->text);
        }
    }
    if (!n->words && !n->assignments && !n->redirects)
        return NULL;
    return n;
}

static struct node *parse_body(struct parser *p)
{
    struct node *n = parse_list(p, true);

    if (!n && !p->failed)
        unexpected(p);
    return n;
}

static struct node *parse_if(struct parser *p)
{
    struct node *n = node_create(p, NODE_IF);

    next(p);
    n->condition = parse_body(p);
    expect_word(p, "then");
    n->left = parse_body(p);
    if (at_word(p, "elif")) {
        n->right = parse_if(p);
        return n;
    }
    if (at_word(p, "else")) {
        next(p);
        n->right = parse_body(p);
    }
    expect_word(p, "fi");
    return n;
}

static struct node *parse_do(struct parser *p)
{
    struct node *body;

    expect_word(p, "do");
    body = parse_body(p);
    expect_word(p, "done");
    return body;
}

static struct node *parse_loop(struct parser *p, enum node_type type)
{
    struct node *n = node_create(p, type);

    next(p);
    n->condition = parse_body(p);
    n->left = parse_do(p);
    return n;
}

static struct node *parse_for(struct parser *p)
{
    struct node *n = node_create(p, NODE_FOR);
    struct word **words = &n->words;

    next(p);
    if (p->token != TOKEN_WORD || !name_length(p->word) || p->word[name_length(p->word)]) {
        unexpected(p);
        return NULL;
    }
    n->name = p->word;
    next(p);
    skip_newlines(p);
    n->all_arguments = !at_word(p, "in");
    if (!n->all_arguments)
        for (next(p); p->token == TOKEN_WORD; next(p))
            add_word(p, &words);
    if (p->token == TOKEN_SEMICOLON)
        next(p);
    skip_newlines(p);
    n->left = parse_do(p);
    return n;
}

static struct node *parse_case(struct parser *p)
{
    struct node *n = node_create(p, NODE_CASE);
    struct word **words = &n->words;
    struct case_item **items = &n->items;

    next(p);
    if (p->token != TOKEN_WORD) {
        unexpected(p);
        return NULL;
    }
    add_word(p, &words);
    next(p);
    skip_newlines(p);
    expect_word(p, "in");
    skip_newlines(p);
    while (!p->failed && !at_word(p, "esac")) {
        struct case_item *item = arena_alloc(p->arena, sizeof(*item));
        struct word **patterns = &item->patterns;

        if (p->token == TOKEN_OPEN)
            next(p);
        while (p->token == TOKEN_WORD) {
            add_word(p, &patterns);
            next(p);
            if (p->token != TOKEN_PIPE)
                break;
            next(p);
        }
        if (!item->patterns || p->token != TOKEN_CLOSE) {
            unexpected(p);
            return NULL;
        }
        next(p);
        item->body = parse_list(p, true);
        item->fall_through = p->token == TOKEN_CASE_FALL;
        *items = item;
        items = &item->next;
        if (p->token != TOKEN_CASE_END && p->token != TOKEN_CASE_FALL)
            break;
        next(p);
        skip_newlines(p);
    }
    expect_word(p, "esac");
    return n;
}

/* Everything between [[ and ]] is a word, also what is an operator elsewhere. */
static struct node *parse_condition(struct parser *p)
{
    struct node *n = node_create(p, NODE_CONDITION);
    struct word **words = &n->words;

    for (next(p); !at_word(p, "]]"); next(p)) {
        if (p->token == TOKEN_NEWLINE)
            continue;
        if (p->token == TOKEN_END) {
            error(p, "']]' is missing");
            return NULL;
        }
        if (!p->word)
            p->word = arena_copy(p->arena, p->in->text + p->start, p->in->at - p->start);
        add_word(p, &words);
    }
    next(p);
    return n;
}

/* Commands that begin with a word of their own, or a parenthesis. NULL if this is none. */
static struct node *parse_compound(struct parser *p)
{
    struct node *n;
    struct redirect **redirects;

    if (p->token == TOKEN_OPEN) {
        size_t start = p->in->at;

        if (peek(p) == '(') {
            skip(p);
            if (scan_arithmetic(p)) {
                n = node_create(p, NODE_ARITHMETIC);
                n->name = arena_copy(p->arena, p->in->text + start + 1,
                                     p->in->at - start - 3);
                next(p);
                goto redirects;
            }
            p->in->at = start;
        }
        next(p);
        n = pair(p, NODE_SUBSHELL, parse_body(p), NULL);
        if (p->token != TOKEN_CLOSE && !p->failed)
            unexpected(p);
        next(p);
    } else if (at_word(p, "{")) {
        next(p);
        n = pair(p, NODE_GROUP, parse_body(p), NULL);
        expect_word(p, "}");
    } else if (at_word(p, "if")) {
        n = parse_if(p);
    } else if (at_word(p, "while")) {
        n = parse_loop(p, NODE_WHILE);
    } else if (at_word(p, "until")) {
        n = parse_loop(p, NODE_UNTIL);
    } else if (at_word(p, "for")) {
        n = parse_for(p);
    } else if (at_word(p, "case")) {
        n = parse_case(p);
    } else if (at_word(p, "[[")) {
        n = parse_condition(p);
    } else if (at_word(p, "function")) {
        char *name;

        next(p);
        name = p->word;
        if (!name) {
            unexpected(p);
            return NULL;
        }
        next(p);
        if (p->token == TOKEN_OPEN) {
            next(p);
            if (p->token == TOKEN_CLOSE)
                next(p);
        }
        return parse_function(p, name);
    } else {
        return NULL;
    }
redirects:
    if (p->failed)
        return NULL;
    redirects = &n->redirects;
    while (parse_redirect(p, &redirects))
        ;
    return n;
}

bool is_reserved(const char *word)
{
    static const char *const words[] = { "!", "{", "}", "case", "do", "done", "elif", "else",
        "esac", "fi", "for", "function", "if", "in", "then", "until", "while", "[[", "]]" };

    for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++)
        if (!strcmp(word, words[i]))
            return true;
    return false;
}

bool command_follows(const char *word)
{
    static const char *const others[] = { "case", "for", "function", "in", "[[", "]]" };

    for (size_t i = 0; i < sizeof(others) / sizeof(*others); i++)
        if (!strcmp(word, others[i]))
            return false;
    return is_reserved(word);
}

static bool ends_list(struct parser *p)
{
    static const char *const words[] = { "then", "do", "done", "fi", "elif", "else", "esac", "}" };

    if (p->token == TOKEN_END || p->token == TOKEN_CLOSE || p->token == TOKEN_CASE_END ||
        p->token == TOKEN_CASE_FALL)
        return true;
    for (size_t i = 0; i < sizeof(words) / sizeof(*words); i++)
        if (at_word(p, words[i]))
            return true;
    return false;
}

static struct node *parse_command(struct parser *p)
{
    struct node *n;

    while (p->token == TOKEN_WORD && !is_reserved(p->word) && use_alias(p))
        next(p);
    if (ends_list(p)) {
        unexpected(p);
        return NULL;
    }
    n = parse_compound(p);
    if (!n && !p->failed)
        n = parse_simple(p);
    if (!n && !p->failed)
        unexpected(p);
    return n;
}

/* 2>&1, which |& puts behind everything else. */
static void redirect_errors(struct parser *p, struct node *n)
{
    struct redirect **end = &n->redirects, *r = arena_alloc(p->arena, sizeof(*r));

    *r = (struct redirect){ .type = REDIRECT_COPY, .fd = 2, .target = (char *)"1" };
    while (*end)
        end = &(*end)->next;
    *end = r;
}

static struct node *parse_pipeline(struct parser *p)
{
    bool inverted = false;
    size_t start;
    struct node *n, *first, **end;

    while (at_word(p, "!")) {
        inverted = !inverted;
        next(p);
    }
    start = p->start;
    n = first = parse_command(p);
    if (n && (p->token == TOKEN_PIPE || p->token == TOKEN_PIPE_ERR)) {
        n = node_create(p, NODE_PIPE);
        n->list = first;
        end = &first->next;
        while (p->token == TOKEN_PIPE || p->token == TOKEN_PIPE_ERR) {
            struct node *command;

            if (p->token == TOKEN_PIPE_ERR)
                redirect_errors(p, first);
            next(p);
            skip_newlines(p);
            command = first = parse_command(p);
            if (!command)
                return NULL;
            *end = command;
            end = &command->next;
        }
    }
    if (n && p->end > start)
        n->text = arena_copy(p->arena, p->in->text + start, p->end - start);
    return n && inverted ? pair(p, NODE_NOT, n, NULL) : n;
}

static struct node *parse_and_or(struct parser *p)
{
    size_t start = p->start;
    struct node *n = parse_pipeline(p);

    while (n && (p->token == TOKEN_AND || p->token == TOKEN_OR)) {
        enum node_type type = p->token == TOKEN_AND ? NODE_AND : NODE_OR;
        struct node *right;

        next(p);
        skip_newlines(p);
        right = parse_pipeline(p);
        if (!right)
            return NULL;
        n = pair(p, type, n, right);
        n->text = arena_copy(p->arena, p->in->text + start, p->end - start);
    }
    return n;
}

/* Commands up to something that ends them, or up to the end of the line. */
static struct node *parse_list(struct parser *p, bool many_lines)
{
    struct node *all = NULL, **last = &all;

    if (many_lines && p->token == TOKEN_END && !p->word)
        next(p);                /* there is no token yet, after a $( */
    for (;;) {
        struct node *n;

        if (many_lines)
            skip_newlines(p);
        if (ends_list(p) || p->token == TOKEN_NEWLINE)
            break;
        n = parse_and_or(p);
        if (!n)
            return NULL;
        if (p->token == TOKEN_BACKGROUND) {
            char *text = n->text;

            n = pair(p, NODE_BACKGROUND, n, NULL);
            n->text = text;
        }
        if (all) {
            *last = pair(p, NODE_SEQUENCE, *last, n);
            last = &(*last)->right;
        } else {
            all = n;
        }
        if (p->token == TOKEN_BACKGROUND || p->token == TOKEN_SEMICOLON)
            next(p);
        else if (p->token != TOKEN_NEWLINE && !ends_list(p))
            unexpected(p);
        if (p->failed)
            return NULL;
    }
    return all;
}

enum parse_result parse(struct source *s, struct arena *arena, struct node **out)
{
    struct parser p = { .in = s, .arena = arena };

    /* What was read before is done. */
    memmove(s->text, s->text + s->at, s->length - s->at + (s->text != NULL));
    s->length -= s->at;
    s->at = 0;
    s->alias_count = 0;
    s->started = false;

    *out = NULL;
    next(&p);
    if (p.token == TOKEN_END && !p.failed)
        return PARSE_END;
    *out = parse_list(&p, false);
    /* The line ends here. Without that, a ) or `fi` is left over. */
    if (!p.failed && p.token != TOKEN_NEWLINE && p.token != TOKEN_END)
        unexpected(&p);
    return p.failed ? PARSE_ERROR : PARSE_OK;
}
