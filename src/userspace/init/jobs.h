/* jobs.h - running programs in the foreground and background. */
#ifndef JOBS_H
#define JOBS_H

#include <stdbool.h>

/* Take the terminal for the shell. Call once, before anything else here. */
void jobs_init(void);

/* Run argv[0], found on PATH, and wait for it unless `background`. */
void job_run(char **argv, bool background);

/* Collect children that changed state and report the jobs among them. */
void jobs_reap(void);

/* The builtins. `which` is a job number, or NULL for the newest job. */
void jobs_list(void);
void job_foreground(const char *which);
void job_background(const char *which);

#endif /* JOBS_H */
