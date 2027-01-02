/* strings.h - what BSD had for strings. */
#ifndef STRINGS_H
#define STRINGS_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, size_t n);

/* The number of the lowest bit that is set, from 1, or 0. */
int ffs(int n);
int ffsl(long n);
int ffsll(long long n);

/* The older names of memcmp(), memmove(), memset(), strchr() and strrchr(). */
int bcmp(const void *a, const void *b, size_t n);
void bcopy(const void *from, void *to, size_t n);
void bzero(void *to, size_t n);
char *index(const char *s, int c);
char *rindex(const char *s, int c);

#ifdef __cplusplus
}
#endif

#endif /* STRINGS_H */
