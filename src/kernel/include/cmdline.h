/*
 * cmdline.h - the command line that the kernel was started with, and the syntax that it
 * shares with the parameters of modules.
 */
#ifndef CMDLINE_H
#define CMDLINE_H

#include <types.h>

const char *boot_cmdline(void);         /* all of it */
const char *get_init_cmdline(void);     /* what init= says, or "" */

/*
 * The next word of `*text`, which is `key` or `key=value`. A value can be in double
 * quotes, with a backslash before a quote in it. What does not fit is cut off. Without a
 * value, `value` is empty and *has_value false. Returns false at the end.
 */
bool cmdline_next(const char **text, char *key, size_t key_size, char *value,
                  size_t value_size, bool *has_value);

#endif /* CMDLINE_H */
