/* Helpers shared by the coreutils programs in this directory. */
#ifndef COREUTIL_UTIL_H
#define COREUTIL_UTIL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdio.h>
#include <sys/types.h>
#include <time.h>

/* Print "<prog>: [what: ]strerror(errno)". */
void cu_perror(const char *prog, const char *what);
/* Memory, or the end of the program if there is none. */
void *cu_allocate(size_t size);
void *cu_resize(void *old, size_t size);
char *cu_copy_string(const char *s);
/* How many columns a text takes: its characters, as UTF-8. */
int cu_width(const char *s);
/* A size such as 512, 1.2K or 34M. */
void cu_format_size(unsigned long long bytes, char *out, size_t size);
/* Ask a question on stderr. Whether the answer starts with y. */
bool cu_confirm(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
/* Call `each` for every file, or for standard input if there is none, and for "-". Returns the
 * exit status: 1 if one of them cannot be read. What was printed is written. */
int cu_each_file(const char *program, int count, char **names,
                 void (*each)(FILE *file, const char *name));
/* All of a file, which the caller frees, with a 0 after it. */
char *cu_read_all(FILE *file, size_t *length);
/* Where the last `count` lines of a text start. */
size_t cu_last_lines(const char *text, size_t length, long count);
/* The end of a program that prints something: writes it, and returns `status`, or `failure` if
 * that does not work. */
int cu_finish(const char *program, int status, int failure);
/* Copy fd in to fd out until EOF. Returns 0 or -1. */
int cu_copy_fd(int in, int out);
/* owner.c: the program chown, or chgrp. */
int cu_change_owner(const char *name, bool only_group, int argc, char **argv);
/* when.c: a time such as "2027-01-02 15:04:05", "15:04", "@seconds", "now", "yesterday", "2 days
 * ago" or "+1 hour". Returns whether it is one. */
bool cu_parse_time(const char *text, struct timespec *when);
/* How long, such as 2, 0.5, 3m, 1h or 1d. */
bool cu_parse_duration(const char *text, struct timespec *duration);
/* mode.c: read a mode such as 755 or u+x,g=, for a file that has `old`. `mask` is that of the
 * process. Returns whether it is one. And write one as "-rwxr-xr-x". */
bool cu_parse_mode(const char *text, mode_t old, bool is_directory, mode_t mask, mode_t *mode);
void cu_format_mode(mode_t mode, char out[11]);
/* Read one line (including '\n') into buf. Returns bytes, 0 at EOF, -1 error. */
ssize_t cu_read_line(int fd, char *buf, size_t cap);

#endif
