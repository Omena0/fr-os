/*
 * terminal.h - what the characters that are written to the screen mean.
 */
#ifndef CONSOLE_TERMINAL_H
#define CONSOLE_TERMINAL_H

/* With display_lock(). screen_update() draws the result. */
void terminal_write(char c);

#endif /* CONSOLE_TERMINAL_H */
