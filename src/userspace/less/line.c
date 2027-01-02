/*
 * line.c - what a line looks like on the screen. See line.h.
 *
 * A line is taken apart into pieces: characters, and others that are shown in a special way. All
 * functions here go through the pieces from the start of the line.
 */
#include "line.h"
#include "document.h"
#include "terminal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

enum kind {
    CHARACTER,
    BOLD,                       /* the same character, backspace, and again: from a typewriter */
    UNDERLINED,                 /* _, backspace, and a character */
    SPECIAL,                    /* something that cannot be shown itself */
    TAB,
    COLOR,                      /* ESC [ ... m, which takes no space */
};

struct piece {
    enum kind kind;
    const char *text;           /* the character itself */
    size_t text_length;
    size_t length;              /* of all of it */
    int width;
    char shown[8];              /* for SPECIAL */
};

static size_t color_length(const char *text, size_t length)
{
    size_t i = 2;

    if (length < 3 || text[0] != '\033' || text[1] != '[')
        return 0;
    while (i < length && ((text[i] >= '0' && text[i] <= '9') || text[i] == ';' || text[i] == ':'))
        i++;
    return i < length && text[i] == 'm' ? i + 1 : 0;
}

/* One character that can be seen. Returns its length, or 0. */
static size_t character(const char *text, size_t length, int *width)
{
    wchar_t c;
    int n = length ? mbtowc(&c, text, length) : 0;

    if (n <= 0 || (*width = wcwidth(c)) < 0 || (c < ' ' && c >= 0))
        return 0;
    return (size_t)n;
}

/* The piece at the start of `text`, which is in `column` of the line. */
static struct piece next_piece(const struct style *style, const char *text, size_t length,
                               long column)
{
    struct piece p = { .text = text, .length = 1 };
    unsigned char c = (unsigned char)*text;
    size_t n, second;
    int width;

    if ((n = character(text, length, &p.width)) != 0) {
        p.text_length = p.length = n;
        if (n + 1 < length && text[n] == '\b' &&
            (second = character(text + n + 1, length - n - 1, &width)) != 0) {
            p.kind = second == n && !memcmp(text, text + n + 1, n) ? BOLD
                   : c == '_' ? UNDERLINED : CHARACTER;
            if (p.kind != CHARACTER) {
                p.text = text + n + 1;
                p.text_length = second;
                p.length = n + 1 + second;
                p.width = width;
            }
        }
    } else if (c == '\t') {
        p.kind = TAB;
        p.width = style->tab - (int)(column % style->tab);
    } else if (style->colors && (n = color_length(text, length)) != 0) {
        p.kind = COLOR;
        p.length = n;
    } else {
        p.kind = SPECIAL;
        p.width = snprintf(p.shown, sizeof(p.shown), c == '\033' ? "ESC" : c < ' ' ? "^%c"
                           : c == 127 ? "^?" : "<%02X>", c < ' ' ? c + '@' : c);
    }
    return p;
}

/* Where pieces are, in rows that are as wide as the screen. */
struct place {
    long row;
    int in_row;                 /* the column in the row */
    long column;                /* and in the line */
};

/* Put a piece at the next place. A wide one that does not fit goes to the next row. */
static void put(const struct style *style, struct place *place, const struct piece *piece)
{
    if (!style->cut && piece->width && place->in_row + piece->width > style->columns &&
        place->in_row) {
        place->row++;
        place->in_row = 0;
    }
}

static void advance(struct place *place, const struct piece *piece)
{
    place->in_row += piece->width;
    place->column += piece->width;
}

long line_rows(const struct style *style, const char *text, size_t length)
{
    struct place place = { 0 };

    if (style->cut)
        return 1;
    for (size_t at = 0; at < length;) {
        struct piece p = next_piece(style, text + at, length - at, place.column);

        put(style, &place, &p);
        advance(&place, &p);
        at += p.length;
    }
    return place.row + 1;
}

/* ------------------------------------------------------------ patterns ----- */

/* A line as one reads it, and where each of its bytes comes from. */
struct plain {
    char *text;
    size_t *from;
    size_t length;
};

static struct plain make_plain(const struct style *style, const char *text, size_t length)
{
    struct plain plain = { .text = allocate(length + 1),
                           .from = allocate((length + 1) * sizeof(size_t)) };

    for (size_t at = 0; at < length;) {
        struct piece p = next_piece(style, text + at, length - at, 0);
        size_t n = p.kind == COLOR ? 0 : p.text_length ? p.text_length : 1;

        for (size_t i = 0; i < n; i++) {
            /* For regexec(), a 0 would be the end. */
            plain.text[plain.length] = p.text[i] ? p.text[i] : ' ';
            plain.from[plain.length++] = at;
        }
        at += p.length;
    }
    plain.from[plain.length] = length;
    return plain;
}

static void free_plain(struct plain *plain)
{
    free(plain->text);
    free(plain->from);
}

/* Which bytes of a line are in a match, or NULL if none is. */
static bool *find_marks(const struct style *style, const char *text, size_t length,
                        const struct pattern *pattern)
{
    bool *marks = NULL;
    struct plain plain;
    regmatch_t match;
    size_t at = 0;

    if (!pattern->set || pattern->inverted)
        return NULL;
    plain = make_plain(style, text, length);
    while (at <= plain.length &&
           !regexec(&pattern->regex, plain.text + at, 1, &match, at ? REG_NOTBOL : 0)) {
        size_t start = at + (size_t)match.rm_so, end = at + (size_t)match.rm_eo;

        if (!marks)
            marks = allocate(length + 1);
        memset(marks + plain.from[start], true, plain.from[end] - plain.from[start]);
        at = end > start ? end : end + 1;
    }
    free_plain(&plain);
    return marks;
}

void pattern_clear(struct pattern *pattern)
{
    if (pattern->set)
        regfree(&pattern->regex);
    pattern->set = false;
}

const char *pattern_set(struct pattern *pattern, const char *text, bool ignore_case)
{
    static char message[128];
    bool inverted = *text == '!';
    regex_t regex;
    int error = regcomp(&regex, text + inverted, REG_EXTENDED | (ignore_case ? REG_ICASE : 0));

    if (error) {
        regerror(error, &regex, message, sizeof(message));
        return message;
    }
    pattern_clear(pattern);
    *pattern = (struct pattern){ .regex = regex, .set = true, .inverted = inverted };
    return NULL;
}

bool pattern_matches(const struct pattern *pattern, const struct style *style, const char *text,
                     size_t length)
{
    struct plain plain = make_plain(style, text, length);
    bool matches = !regexec(&pattern->regex, plain.text, 0, NULL, 0);

    free_plain(&plain);
    return matches != pattern->inverted;
}

/* ------------------------------------------------------------ one row ----- */

static void print_piece(FILE *out, const struct piece *p, bool marked)
{
    bool reverse = marked != (p->kind == SPECIAL);
    bool styled = reverse || p->kind == BOLD || p->kind == UNDERLINED;

    if (reverse)
        fputs("\033[7m", out);
    if (p->kind == BOLD)
        fputs("\033[1m", out);
    if (p->kind == UNDERLINED)
        fputs("\033[4m", out);
    if (p->kind == TAB)
        fprintf(out, "%*s", p->width, "");
    else if (p->kind == SPECIAL)
        fputs(p->shown, out);
    else
        fwrite(p->text, 1, p->text_length, out);
    if (styled)
        fputs("\033[22;24;27m", out);   /* and not the colours of the line */
}

char *line_row(const struct style *style, const char *text, size_t length, long row,
               const struct pattern *marked)
{
    bool *marks = find_marks(style, text, length, marked);
    struct place place = { 0 };
    char *result = NULL;
    size_t size = 0;
    FILE *out = open_memstream(&result, &size);

    if (!out) {
        free(marks);
        return allocate(1);
    }
    for (size_t at = 0; at < length;) {
        struct piece p = next_piece(style, text + at, length - at, place.column);

        put(style, &place, &p);
        if (place.row > row)
            break;
        if (p.kind == COLOR) {
            /* Those from earlier in the line still count. */
            fwrite(text + at, 1, p.length, out);
        } else if (style->cut) {
            long start = place.column - style->left;

            if (start + p.width > style->columns || (start + p.width == style->columns &&
                                                     at + p.length < length)) {
                fputs(PLAIN REVERSE ">" PLAIN, out);    /* there is more */
                break;
            }
            if (start >= 0)
                print_piece(out, &p, marks && marks[at]);
            else if (start + p.width > 0)
                fprintf(out, "%*s", (int)(start + p.width), "");
        } else if (place.row == row) {
            print_piece(out, &p, marks && marks[at]);
        }
        advance(&place, &p);
        at += p.length;
    }
    fclose(out);
    free(marks);
    return result;
}
