/* lineedit.h — a small raw-terminal line editor. */
#ifndef LINEEDIT_H
#define LINEEDIT_H

#include <stddef.h>

/*
 * Read a line from the terminal, which has to be in raw mode, into `line` with room for `max`
 * bytes. Returns its length, or -1 at the end of the input.
 *
 * Keys: the arrows, by words with Ctrl; Home and End, or ^A and ^E; Backspace, Delete, ^W for
 * a word, ^U and ^K for what is before and after the cursor; ^L to clear the screen; and up
 * and down for earlier lines.
 */
int line_edit(const char *prompt, char *line, size_t max);

#endif /* LINEEDIT_H */
