/*
 * limits.h - the ranges of the integer types, and limits of the system.
 */
#ifndef LIMITS_H
#define LIMITS_H

#define CHAR_BIT   8
#define MB_LEN_MAX 4

#define SCHAR_MAX __SCHAR_MAX__
#define SCHAR_MIN (-SCHAR_MAX - 1)
#define UCHAR_MAX (SCHAR_MAX * 2 + 1)
#ifdef __CHAR_UNSIGNED__
#define CHAR_MIN  0
#define CHAR_MAX  UCHAR_MAX
#else
#define CHAR_MIN  SCHAR_MIN
#define CHAR_MAX  SCHAR_MAX
#endif

#define SHRT_MAX  __SHRT_MAX__
#define SHRT_MIN  (-SHRT_MAX - 1)
#define USHRT_MAX (SHRT_MAX * 2 + 1)
#define INT_MAX   __INT_MAX__
#define INT_MIN   (-INT_MAX - 1)
#define UINT_MAX  (INT_MAX * 2u + 1)
#define LONG_MAX  __LONG_MAX__
#define LONG_MIN  (-LONG_MAX - 1)
#define ULONG_MAX (LONG_MAX * 2ul + 1)
#define LLONG_MAX __LONG_LONG_MAX__
#define LLONG_MIN (-LLONG_MAX - 1)
#define ULLONG_MAX (LLONG_MAX * 2ull + 1)
#define SSIZE_MAX LONG_MAX

/* What the kernel accepts. */
#define NAME_MAX 255    /* bytes in the name of a file */
#define PATH_MAX 4096   /* bytes in a path, with the final zero */
#define PIPE_BUF 4096   /* bytes that go into a pipe in one piece */
#define NGROUPS_MAX 32  /* groups of a process, besides the effective one */

#endif /* LIMITS_H */
