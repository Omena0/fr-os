/*
 * regex.h - regular expressions of POSIX, basic and extended, on UTF-8.
 *
 * As in GNU, both kinds also know \w \W \s \S \b \B \< \> \` and \', references such as \1, and
 * the basic ones \+ \? and \|.
 */
#ifndef REGEX_H
#define REGEX_H

#include <stddef.h>
#include <sys/types.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef ssize_t regoff_t;

typedef struct {
    size_t re_nsub;             /* groups in the expression */
    struct __regex *__program;
} regex_t;

typedef struct {
    regoff_t rm_so, rm_eo;      /* from here up to there, or both -1 */
} regmatch_t;

/* For regcomp(). */
#define REG_EXTENDED    1
#define REG_ICASE       2
#define REG_NOSUB       4       /* only whether it matches */
#define REG_NEWLINE     8       /* ^ and $ are also next to a newline, which . does not match */

/* For regexec(). */
#define REG_NOTBOL      1       /* the start is not that of a line */
#define REG_NOTEOL      2
#define REG_STARTEND    4       /* look only at what matches[0] says. With REG_NOTBOL what is
                                 * ahead of it counts for \b and the like */

enum {
    REG_NOERROR, REG_NOMATCH, REG_BADPAT, REG_ECOLLATE, REG_ECTYPE, REG_EESCAPE, REG_ESUBREG,
    REG_EBRACK, REG_EPAREN, REG_EBRACE, REG_BADBR, REG_ERANGE, REG_ESPACE, REG_BADRPT,
};

int regcomp(regex_t *re, const char *pattern, int flags);
int regexec(const regex_t *re, const char *string, size_t count, regmatch_t *matches, int flags);
size_t regerror(int error, const regex_t *re, char *buf, size_t size);
void regfree(regex_t *re);

#ifdef __cplusplus
}
#endif

#endif /* REGEX_H */
