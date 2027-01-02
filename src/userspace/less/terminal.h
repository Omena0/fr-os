/* terminal.h - keys, and the rows of the screen. */
#ifndef LESS_TERMINAL_H
#define LESS_TERMINAL_H

#include <stdbool.h>
#include <stddef.h>

enum key {
    KEY_NONE = 0x100,           /* a signal or the end of the time. Draw everything again */
    KEY_INPUT,                  /* there is something to read from the other file */
    KEY_END_OF_INPUT, KEY_UP, KEY_DOWN, KEY_LEFT, KEY_RIGHT, KEY_HOME, KEY_END, KEY_PAGE_UP,
    KEY_PAGE_DOWN, KEY_ESCAPE,
    KEY_ALT = 0x200,            /* added to a character that came with Alt, or after Escape */
};

#define CONTROL(c) ((c) & 31)
#define REVERSE    "\033[7m"
#define PLAIN      "\033[m"

/* Use the terminal for a full screen, or not any more. With `alternate`, what was there before
 * comes back. Returns false if there are no keys to read. */
bool terminal_enter(bool alternate);
void terminal_leave(void);
/* Stop the program, as ^Z does, and go on later. */
void terminal_suspend(void);

/* Valid after terminal_measure(), and later the size that it has now. */
void terminal_measure(void);
int terminal_rows(void);
int terminal_columns(void);

/* Set what is in a row. It is drawn by terminal_draw(), if it is not there already. */
void terminal_set_row(int row, const char *text);
void terminal_draw(void);
/* Draw all of it the next time. */
void terminal_forget(void);

/* The next key. With `fd`, it also returns if there is something to read there, and with
 * `timeout` after so many milliseconds. Both can be -1. */
int terminal_key(int fd, int timeout);
/* Let the user type a line behind `prompt` in the last row. `line` has the text at first. Returns
 * false if the user changed their mind. `previous` is for the up arrow, or NULL. */
bool terminal_ask(const char *prompt, char *line, size_t size, const char *previous);

/* Whether ^C was pressed since the last time. */
bool terminal_interrupted(void);

#endif
