/*
 * procfs.h - /proc, where the kernel shows what it knows as text files.
 */
#ifndef PROCFS_H
#define PROCFS_H

#include <textbuf.h>

/*
 * Add the file /proc/`name`. `show` writes all of its contents, each time that somebody
 * reads it from the start. It is called under vfs_lock() and must not sleep.
 */
int procfs_add(const char *name, void (*show)(struct textbuf *out));

/* When this returns, `show` is not running and will not run again. */
void procfs_remove(const char *name);

#endif /* PROCFS_H */
