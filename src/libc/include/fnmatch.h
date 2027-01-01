/* fnmatch.h - comparing names with the patterns of a shell. */
#ifndef FNMATCH_H
#define FNMATCH_H

#define FNM_NOMATCH     1

#define FNM_NOESCAPE    0x01    /* a backslash is a character like any other */
#define FNM_PATHNAME    0x02    /* only a slash matches a slash */
#define FNM_PERIOD      0x04    /* only a dot matches a dot at the start */
#define FNM_CASEFOLD    0x10

int fnmatch(const char *pattern, const char *string, int flags);

#endif /* FNMATCH_H */
