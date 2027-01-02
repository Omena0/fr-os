/*
 * kstring.h - strings and blocks of memory for the kernel, which has no libc.
 */
#ifndef KSTRING_H
#define KSTRING_H

#include <types.h>

void *memset(void *dst, int c, size_t n);
void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int   memcmp(const void *a, const void *b, size_t n);
void *memchr(const void *s, int c, size_t n);

size_t strlen(const char *s);
size_t strnlen(const char *s, size_t max);
int    strcmp(const char *a, const char *b);
int    strncmp(const char *a, const char *b, size_t n);
char  *strchr(const char *s, int c);
size_t strcspn(const char *s, const char *reject);      /* bytes before one of `reject` */
char  *strrchr(const char *s, int c);
char  *strstr(const char *haystack, const char *needle);

/* Bounded copy with an explicit size, returning bytes written or -1 if the
 * source did not fit. Used for all copies into fixed-size kernel buffers. */
ksize_t strlcpy(char *dst, const char *src, size_t size);
ksize_t strlcat(char *dst, const char *src, size_t size);

/* Case-insensitive comparison, ASCII only. */
int strcasecmp(const char *a, const char *b);
int strncasecmp(const char *a, const char *b, size_t n);

/* Number parsing. Return the number of characters consumed, or 0 on
 * malformed input; *out receives the value only when the return is non-zero. */
ksize_t kstrtoul(const char *s, unsigned long *out, int base);
ksize_t kstrtoull(const char *s, unsigned long long *out, int base);

#endif /* KSTRING_H */
