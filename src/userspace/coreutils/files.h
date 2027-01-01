/* files.h - copying and removing, for cp and mv. */
#ifndef COREUTIL_FILES_H
#define COREUTIL_FILES_H

#include <stdbool.h>
#include <sys/types.h>

struct copy {
    const char *program;        /* for messages */
    bool recursive;
    bool keep;                  /* owner, permissions and times */
    bool keep_links;            /* copy a symbolic link itself */
    bool follow;                /* never do that */
    bool force;                 /* remove what cannot be opened */
    bool ask, never_replace, newer, verbose;
};

/* Copy one file, or with `recursive` a directory. `level` is 0 for what the user has named.
 * Prints what goes wrong, goes on with the rest, and returns whether all of it worked. */
bool cu_copy(struct copy *copy, const char *from, const char *to, int level);
/* Remove a file, or a directory with everything in it. */
bool cu_remove(const char *program, const char *path);

/* All of these return memory that the caller frees. */
char *cu_join(const char *dir, const char *name);
char *cu_target(const char *dir, const char *from);     /* dir/ and the last part of `from` */
char *cu_read_link(const char *path);                   /* or NULL */
char *cu_resolve(const char *path);                     /* as realpath(), or NULL. The file
                                                         * itself does not have to exist */

bool cu_is_directory(const char *path);

#endif
