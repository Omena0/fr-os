/*
 * glob.c - the files that a pattern stands for.
 */
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <glob.h>
#include <limits.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

struct search {
    glob_t *result;
    int flags;
    int (*error)(const char *path, int number);
    char path[PATH_MAX];        /* what was found so far */
};

static bool has_pattern(const char *s, size_t length, int flags)
{
    for (size_t i = 0; i < length; i++) {
        if (s[i] == '\\' && !(flags & GLOB_NOESCAPE))
            i++;
        else if (strchr("*?[", s[i]))
            return true;
    }
    return false;
}

static int add(struct search *s, const char *path)
{
    glob_t *r = s->result;
    size_t start = r->gl_offs;
    char **list = realloc(r->gl_pathv, (start + r->gl_pathc + 2) * sizeof(char *));

    if (!list)
        return GLOB_NOSPACE;
    if (!r->gl_pathv)
        memset(list, 0, start * sizeof(char *));
    r->gl_pathv = list;
    list[start + r->gl_pathc] = strdup(path);
    list[start + r->gl_pathc + 1] = NULL;
    return list[start + r->gl_pathc++] ? 0 : GLOB_NOSPACE;
}

static int search(struct search *s, size_t used, const char *pattern);

/* One more name after the path that there is, and then the rest of the pattern. */
static int step(struct search *s, size_t used, const char *name, size_t length, bool escaped,
                const char *rest)
{
    struct stat st;

    for (size_t i = 0; i < length; i++) {
        if (escaped && name[i] == '\\' && i + 1 < length)
            i++;
        if (used + 2 >= sizeof(s->path))
            return 0;
        s->path[used++] = name[i];
    }
    s->path[used] = '\0';
    if (*rest) {
        if (stat(s->path, &st) < 0 || !S_ISDIR(st.st_mode))
            return 0;
        while (*rest == '/' && used + 1 < sizeof(s->path))
            s->path[used++] = *rest++;
        s->path[used] = '\0';
        if (*rest)
            return search(s, used, rest);
        return add(s, s->path);
    }
    if (lstat(s->path, &st) < 0)
        return 0;
    if (s->flags & GLOB_MARK && stat(s->path, &st) == 0 && S_ISDIR(st.st_mode))
        strcpy(s->path + used, "/");
    return add(s, s->path);
}

static int search(struct search *s, size_t used, const char *pattern)
{
    size_t length = strcspn(pattern, "/");
    const char *rest = pattern + length;
    char name[NAME_MAX * 2 + 1];
    struct dirent *entry;
    DIR *dir;
    int rc = 0;

    if (!has_pattern(pattern, length, s->flags))
        return step(s, used, pattern, length, !(s->flags & GLOB_NOESCAPE), rest);
    if (length >= sizeof(name))
        return 0;
    memcpy(name, pattern, length);
    name[length] = '\0';

    dir = opendir(used ? s->path : ".");
    if (!dir) {
        bool stop = s->error && s->error(used ? s->path : ".", errno);

        return stop || s->flags & GLOB_ERR ? GLOB_ABORTED : 0;
    }
    while (rc == 0 && (entry = readdir(dir)) != NULL)
        if (fnmatch(name, entry->d_name,
                    FNM_PERIOD | (s->flags & GLOB_NOESCAPE ? FNM_NOESCAPE : 0)) == 0)
            rc = step(s, used, entry->d_name, strlen(entry->d_name), false, rest);
    closedir(dir);
    return rc;
}

static int compare(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

int glob(const char *pattern, int flags, int (*error)(const char *path, int number),
         glob_t *result)
{
    struct search s = { .result = result, .flags = flags, .error = error };
    size_t used = 0, before;
    const char *at = pattern;
    int rc;

    if (!(flags & GLOB_DOOFFS))
        result->gl_offs = 0;
    if (!(flags & GLOB_APPEND)) {
        result->gl_pathc = 0;
        result->gl_pathv = NULL;
    }
    before = result->gl_pathc;
    while (*at == '/' && used + 1 < sizeof(s.path))
        s.path[used++] = *at++;
    rc = *at ? search(&s, used, at) : *pattern ? add(&s, s.path) : 0;
    if (rc == 0 && result->gl_pathc == before)
        rc = flags & GLOB_NOCHECK ? add(&s, pattern) : GLOB_NOMATCH;
    else if (rc == 0 && !(flags & GLOB_NOSORT))
        qsort(result->gl_pathv + result->gl_offs + before, result->gl_pathc - before, sizeof(char *),
              compare);
    return rc;
}

void globfree(glob_t *result)
{
    if (!result->gl_pathv)
        return;
    for (size_t i = 0; i < result->gl_pathc; i++)
        free(result->gl_pathv[result->gl_offs + i]);
    free(result->gl_pathv);
    result->gl_pathv = NULL;
    result->gl_pathc = 0;
}
