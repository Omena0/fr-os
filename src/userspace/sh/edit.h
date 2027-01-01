/*
 * edit.h - the parts of the line editor.
 */
#ifndef EDIT_H
#define EDIT_H

#include <stdbool.h>
#include <stddef.h>
#include "sh.h"

enum edit_result { EDIT_LINE, EDIT_END, EDIT_CANCELLED };

/* Read a line into `line`. The terminal has to be in raw mode. */
enum edit_result edit_line(const char *prompt, struct text *line);
size_t screen_columns(void);

/* How many columns a text needs. Every character has one, and escape sequences have none. */
size_t text_width(const char *text, size_t length);

/* complete.c: what the word that ends at `at` can become. Returns where that word starts. Each
 * of `choices` is what belongs there, with its quotes and with what follows. `names` are the
 * same ones to show. */
size_t complete(const char *line, size_t at, struct list *choices, struct list *names);

/* prompt.c */
char *prompt_expand(const char *format);
/* Write a line with colours that say what the parts of it are. */
void put_coloured(const char *line, size_t length);

#endif /* EDIT_H */
