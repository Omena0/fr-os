/* err.h - messages with the name of the program. */
#ifndef ERR_H
#define ERR_H

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* With the text of errno (not those with an x), and for err() an end with `status`. */
void warn(const char *format, ...) __attribute__((format(printf, 1, 2)));
void warnx(const char *format, ...) __attribute__((format(printf, 1, 2)));
void err(int status, const char *format, ...)
    __attribute__((noreturn, format(printf, 2, 3)));
void errx(int status, const char *format, ...)
    __attribute__((noreturn, format(printf, 2, 3)));
void vwarn(const char *format, va_list ap);
void vwarnx(const char *format, va_list ap);
void verr(int status, const char *format, va_list ap) __attribute__((noreturn));
void verrx(int status, const char *format, va_list ap) __attribute__((noreturn));

#ifdef __cplusplus
}
#endif

#endif /* ERR_H */
