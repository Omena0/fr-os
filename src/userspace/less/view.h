/* view.h - which part of a document is on the screen. */
#ifndef LESS_VIEW_H
#define LESS_VIEW_H

#include "document.h"
#include "line.h"

#define MARKS 128

/* A row of a line, which takes several if it is long. */
struct position {
    long line, row;
};

struct view {
    struct document *doc;
    struct position top;        /* the first row on the screen */
    struct position last;       /* where it was before the last jump */
    struct position marks[MARKS];       /* by letter. Those without one are at the start */
    struct pattern filter;      /* only these lines are shown, if it is set */
    bool numbers;
    struct style style;
    /* From the last time that it was drawn. */
    long first_line, last_line;
    bool full;                  /* there was something for each row */
    bool at_end;
};

/* Take over the size of the terminal. */
void view_measure(struct view *v);
/* Set all rows but the last one, with what was read up to now. */
void view_draw(struct view *v, const struct pattern *marked);

/* These read as much as they need. They return false if there is nothing more to see. */
bool view_down(struct view *v, long rows);
bool view_up(struct view *v, long rows);

void view_to_line(struct view *v, long line);
/* To the end of what was read, or with `all` of everything. */
void view_to_end(struct view *v, bool all);

enum { SEARCH_FOUND, SEARCH_NOT_FOUND, SEARCH_STOPPED };
/* Find the next line from `line` on, or before it, and show it at the top. */
int view_search(struct view *v, const struct pattern *pattern, long line, bool backward);

#endif
