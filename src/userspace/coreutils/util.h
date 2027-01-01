/* Helpers shared by the coreutils programs in this directory. */
#ifndef COREUTIL_UTIL_H
#define COREUTIL_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>

/* Print "<prog>: [what: ]strerror(errno)". */
void cu_perror(const char *prog, const char *what);
/* Ask a question on stderr. Whether the answer starts with y. */
bool cu_confirm(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
int cu_parse_int(const char *s, int def);
/* Copy fd in to fd out until EOF. Returns 0 or -1. */
int cu_copy_fd(int in, int out);
/* owner.c: the program chown, or chgrp. */
int cu_change_owner(const char *name, bool only_group, int argc, char **argv);
/* mode.c: read a mode such as 755 or u+x,g=, for a file that has `old`. `mask` is that of the
 * process. Returns whether it is one. And write one as "-rwxr-xr-x". */
bool cu_parse_mode(const char *text, mode_t old, bool is_directory, mode_t mask, mode_t *mode);
void cu_format_mode(mode_t mode, char out[11]);
/* Read one line (including '\n') into buf. Returns bytes, 0 at EOF, -1 error. */
ssize_t cu_read_line(int fd, char *buf, size_t cap);

#endif
