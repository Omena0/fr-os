/* line.h - what a line looks like on the screen, and finding something in it. */
#ifndef LESS_LINE_H
#define LESS_LINE_H

#include <regex.h>
#include <stdbool.h>
#include <stddef.h>

struct style {
    int columns;
    int tab;                    /* how far tabs are apart */
    bool colors;                /* ESC [ ... m does what it says, and is not shown */
    bool cut;                   /* one row for each line, from column `left` on */
    long left;
};

/* A regular expression. */
struct pattern {
    regex_t regex;
    bool set;
    bool inverted;              /* lines where it is not */
};

/* How many rows a line takes, which is at least 1. */
long line_rows(const struct style *style, const char *text, size_t length);
/* One of them, for terminal_set_row(). What `marked` matches is marked. The caller frees it. */
char *line_row(const struct style *style, const char *text, size_t length, long row,
               const struct pattern *marked);

/* Replace the pattern. Returns NULL, or what is wrong with it. */
const char *pattern_set(struct pattern *pattern, const char *text, bool ignore_case);
void pattern_clear(struct pattern *pattern);
bool pattern_matches(const struct pattern *pattern, const struct style *style, const char *text,
                     size_t length);

#endif
