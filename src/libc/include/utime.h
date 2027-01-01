/*
 * utime.h - setting the times of a file, in seconds. sys/stat.h has utimensat().
 */
#ifndef UTIME_H
#define UTIME_H

#include <time.h>

#ifdef __cplusplus
extern "C" {
#endif

struct utimbuf {
    time_t actime;      /* last read */
    time_t modtime;     /* last change */
};

int utime(const char *path, const struct utimbuf *times);

#ifdef __cplusplus
}
#endif

#endif /* UTIME_H */
