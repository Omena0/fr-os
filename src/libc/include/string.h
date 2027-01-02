/*
 * string.h — memory and string primitives.
 *
 * These are the functions the compiler may synthesise calls to (for struct
 * assignment and array initialisation) as well as the standard string API, so
 * they must be present with their canonical names and signatures.
 */
#ifndef STRING_H
#define STRING_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
void *memchr(const void *s, int c, size_t n);

size_t strlen(const char *s);
size_t strnlen(const char *s, size_t max);
char  *strcpy(char *dst, const char *src);
char  *strncpy(char *dst, const char *src, size_t n);
char  *strcat(char *dst, const char *src);
char  *strncat(char *dst, const char *src, size_t n);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strchr(const char *s, int c);
char  *strrchr(const char *s, int c);
char  *strpbrk(const char *s, const char *accept);
char  *strstr(const char *haystack, const char *needle);
char  *strdup(const char *s);
char  *strndup(const char *s, size_t n);
char  *strsep(char **stringp, const char *delim);
size_t strlcpy(char *dst, const char *src, size_t size);
size_t strlcat(char *dst, const char *src, size_t size);
int    strcasecmp(const char *a, const char *b);
int    strncasecmp(const char *a, const char *b, size_t n);
size_t strspn(const char *s, const char *accept);
size_t strcspn(const char *s, const char *reject);
char  *strtok(char *s, const char *delim);
char  *strtok_r(char *s, const char *delim, char **save);
char  *strerror(int errnum);
int    strerror_r(int errnum, char *buf, size_t size);      /* returns an error number */

/* They return where the copy ends, and not where it starts. */
void *mempcpy(void *dst, const void *src, size_t n);
char *stpcpy(char *dst, const char *src);
char *stpncpy(char *dst, const char *src, size_t n);

void *memccpy(void *dst, const void *src, int c, size_t n);     /* up to and with c */
void *memrchr(const void *s, int c, size_t n);
void *memmem(const void *haystack, size_t size, const void *needle, size_t length);
char *strchrnul(const char *s, int c);      /* the end of the string if there is no c */
char *strcasestr(const char *haystack, const char *needle);
int   strverscmp(const char *a, const char *b);     /* with numbers as such: x9 before x10 */

/* By the order of the locale, which is that of the bytes. */
int    strcoll(const char *a, const char *b);
size_t strxfrm(char *dst, const char *src, size_t n);
char  *strsignal(int sig);

#ifdef __cplusplus
}
#endif

#endif /* STRING_H */