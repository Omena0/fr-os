/*
 * view.c - which part of a document is on the screen. See view.h.
 */
#include "view.h"
#include "terminal.h"
#include <stdio.h>
#include <stdlib.h>

#define NUMBER_WIDTH 8

/* How often a search looks for ^C, in lines. */
#define SEARCH_STEP 1024

static int text_rows(void)
{
    return terminal_rows() - 1;
}

static bool is_shown(const struct view *v, long line)
{
    size_t length;
    const char *text;

    if (!v->filter.set)
        return true;
    text = document_line(v->doc, line, &length);
    return pattern_matches(&v->filter, &v->style, text, length);
}

static long rows_of(const struct view *v, long line)
{
    size_t length;
    const char *text = document_line(v->doc, line, &length);

    return line_rows(&v->style, text, length);
}

/* The next row. With `wait`, more of the document is read for it. */
static bool next(struct view *v, struct position *p, bool wait)
{
    long line = p->line;

    if (line >= v->doc->count)
        return false;
    if (p->row + 1 < rows_of(v, line)) {
        p->row++;
        return true;
    }
    do
        line++;
    while ((wait ? document_has(v->doc, line) : line < v->doc->count) && !is_shown(v, line));
    if (line >= v->doc->count)
        return false;
    *p = (struct position){ line, 0 };
    return true;
}

static bool previous(struct view *v, struct position *p)
{
    long line = p->line;

    if (p->row) {
        p->row--;
        return true;
    }
    do
        line--;
    while (line >= 0 && !is_shown(v, line));
    if (line < 0)
        return false;
    *p = (struct position){ line, rows_of(v, line) - 1 };
    return true;
}

void view_measure(struct view *v)
{
    v->style.columns = terminal_columns() - (v->numbers ? NUMBER_WIDTH : 0);
    if (v->style.columns < 1)
        v->style.columns = 1;
    if (v->top.line < v->doc->count) {
        long rows = rows_of(v, v->top.line);

        if (v->top.row >= rows)
            v->top.row = rows - 1;
    }
}

static void draw_row(const struct view *v, int row, struct position p,
                     const struct pattern *marked)
{
    size_t length, size;
    const char *text = document_line(v->doc, p.line, &length);
    char *shown = line_row(&v->style, text, length, p.row, marked), *all = NULL;
    FILE *out;

    if (v->numbers && (out = open_memstream(&all, &size)) != NULL) {
        if (p.row)
            fprintf(out, "%*s%s", NUMBER_WIDTH, "", shown);
        else
            fprintf(out, "\033[1m%*ld" PLAIN " %s", NUMBER_WIDTH - 1, p.line + 1, shown);
        fclose(out);
    }
    terminal_set_row(row, all ? all : shown);
    free(all);
    free(shown);
}

void view_draw(struct view *v, const struct pattern *marked)
{
    struct position p = v->top;
    bool more = p.line < v->doc->count;

    /* The first line may be one that is not shown. */
    if (more && !is_shown(v, p.line))
        more = next(v, &p, false);
    if (more)
        v->top = p;
    v->first_line = v->last_line = p.line;
    for (int row = 0; row < text_rows(); row++) {
        if (!more) {
            terminal_set_row(row, v->doc->ended ? "~" : "");
            continue;
        }
        draw_row(v, row, p, marked);
        v->last_line = p.line;
        v->full = row == text_rows() - 1;
        more = next(v, &p, false);
    }
    if (!v->doc->count)
        v->full = false;
    v->at_end = !more && v->doc->ended;
}

bool view_down(struct view *v, long rows)
{
    struct position bottom = v->top;

    for (int i = 1; i < text_rows(); i++)
        if (!next(v, &bottom, true))
            return false;
    for (long i = 0; i < rows; i++) {
        if (!next(v, &bottom, true))
            return i > 0;
        next(v, &v->top, true);
    }
    return true;
}

bool view_up(struct view *v, long rows)
{
    for (long i = 0; i < rows; i++)
        if (!previous(v, &v->top))
            return i > 0;
    return true;
}

void view_to_line(struct view *v, long line)
{
    struct position wanted;

    v->last = v->top;
    if (!document_has(v->doc, line))
        line = v->doc->count ? v->doc->count - 1 : 0;
    wanted = v->top = (struct position){ line, 0 };
    /* Near the end, show the end at the bottom. */
    for (int i = 1; i < text_rows(); i++)
        if (!next(v, &wanted, true)) {
            view_to_end(v, true);
            break;
        }
}

void view_to_end(struct view *v, bool all)
{
    if (all)
        document_read_all(v->doc);
    if (!v->doc->count)
        return;
    v->top.line = v->doc->count - 1;
    v->top.row = rows_of(v, v->top.line) - 1;
    if (!is_shown(v, v->top.line) && !previous(v, &v->top))
        return;
    view_up(v, text_rows() - 1);
}

int view_search(struct view *v, const struct pattern *pattern, long line, bool backward)
{
    for (long i = 0; backward ? line >= 0 : document_has(v->doc, line); i++) {
        size_t length;
        const char *text = document_line(v->doc, line, &length);

        if (pattern_matches(pattern, &v->style, text, length) && is_shown(v, line)) {
            v->last = v->top;
            v->top = (struct position){ line, 0 };
            return SEARCH_FOUND;
        }
        if (i % SEARCH_STEP == 0 && terminal_interrupted())
            return SEARCH_STOPPED;
        line += backward ? -1 : 1;
    }
    return terminal_interrupted() ? SEARCH_STOPPED : SEARCH_NOT_FOUND;
}
