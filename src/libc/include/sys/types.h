/*
 * sys/types.h — POSIX type aliases.
 *
 * These are the fixed-width aliases the kernel ABI uses, re-exposed under the
 * POSIX names so libc and user programs can talk about off_t, pid_t and
 * ssize_t without reaching for the kernel's internal types.
 */
#ifndef SYS_TYPES_H
#define SYS_TYPES_H

#include <stdint.h>
#include <stddef.h>

typedef int64_t  off_t;
typedef int32_t  pid_t;
typedef uint32_t mode_t;
typedef uint32_t useconds_t;
typedef int64_t  ssize_t;
typedef uint32_t uid_t;
typedef uint32_t gid_t;
typedef uint32_t dev_t;
typedef uint64_t ino_t;
typedef uint32_t nlink_t;
typedef int64_t  time_t;
typedef int64_t  blkcnt_t;
typedef int64_t  blksize_t;
typedef char    *caddr_t;

/* What BSD has, and older programs expect. */
typedef unsigned char  u_char;
typedef unsigned short u_short;
typedef unsigned int   u_int;
typedef unsigned long  u_long;
typedef uint8_t  u_int8_t;
typedef uint16_t u_int16_t;
typedef uint32_t u_int32_t;
typedef uint64_t u_int64_t;
typedef int64_t  quad_t;
typedef uint64_t u_quad_t;

#endif /* SYS_TYPES_H */