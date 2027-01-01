/*
 * stdio.h — buffered stdio.
 *
 * The buffering model is the classic one: each FILE owns a buffer and an
 * fd. A write goes into the buffer and is flushed to the fd when the buffer
 * fills, when a newline is seen on a line-buffered stream, or on fflush.
 * A read pulls a buffer's worth from the fd at a time. stderr is unbuffered
 * by default; stdout is line-buffered when it refers to a tty.
 */
#ifndef STDIO_H
#define STDIO_H

#include <stddef.h>
#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

#include <sys/types.h>

#define _IOFBF  0
#define _IOLBF  1
#define _IONBF  2

#ifndef BUFSIZ
#define BUFSIZ 4096
#endif

#define EOF       (-1)
#ifndef SEEK_SET
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
#endif

#define FREAD   0x01
#define FWRITE  0x02
#define FAPPEND 0x04

typedef struct _IO_FILE FILE;

extern FILE *stdin;
extern FILE *stdout;
extern FILE *stderr;

extern FILE *fopen(const char *path, const char *mode);
extern FILE *fdopen(int fd, const char *mode);
extern FILE *freopen(const char *path, const char *mode, FILE *stream);
extern int fclose(FILE *stream);
extern int fileno(FILE *stream);

/* Where the next byte is read or written. */
typedef off_t fpos_t;
extern long ftell(FILE *stream);
extern int fseek(FILE *stream, long offset, int whence);
extern off_t ftello(FILE *stream);
extern int fseeko(FILE *stream, off_t offset, int whence);
extern void rewind(FILE *stream);
extern int fgetpos(FILE *stream, fpos_t *position);
extern int fsetpos(FILE *stream, const fpos_t *position);

/* Run a command of the shell, and read what it prints or write what it reads. */
extern FILE *popen(const char *command, const char *mode);
extern int pclose(FILE *stream);        /* returns its status, as waitpid() */

extern int remove(const char *path);
extern int rename(const char *from, const char *to);

extern int fflush(FILE *stream);
extern int fputc(int c, FILE *stream);
extern int putc(int c, FILE *stream);
extern int putchar(int c);
extern int fputs(const char *s, FILE *stream);
extern int puts(const char *s);
extern int ferror(FILE *stream);
extern int feof(FILE *stream);
extern void clearerr(FILE *stream);

extern size_t fwrite(const void *ptr, size_t size, size_t nmemb, FILE *stream);
extern size_t fread(void *ptr, size_t size, size_t nmemb, FILE *stream);
extern char *fgets(char *s, int size, FILE *stream);
/* A line of any length, with what ends it. *line is from malloc(), or NULL at first. Returns how
 * long it is, or -1 at the end. */
extern ssize_t getline(char **line, size_t *size, FILE *stream);
extern ssize_t getdelim(char **line, size_t *size, int delimiter, FILE *stream);
extern int getc(FILE *stream);
extern int getchar(void);
extern int ungetc(int c, FILE *stream);
extern void setbuf(FILE *stream, char *buf);
extern int setvbuf(FILE *stream, char *buf, int mode, size_t size);

extern int fprintf(FILE *stream, const char *format, ...);
extern int printf(const char *format, ...);
extern int vfprintf(FILE *stream, const char *format, va_list ap);
extern int vprintf(const char *format, va_list ap);

extern int snprintf(char *str, size_t size, const char *format, ...);
extern int sprintf(char *str, const char *format, ...);
extern int vsnprintf(char *str, size_t size, const char *format, va_list ap);
extern int vsprintf(char *str, const char *format, va_list ap);

/* Allocate a formatted string with malloc; free() the result. */
extern int asprintf(char **strp, const char *format, ...);
extern int vasprintf(char **strp, const char *format, va_list ap);

/* Formatted input. Supports %d %i %u %o %x %X %s %c %n and the h/hh/l/ll/z
 * length modifiers, field widths and '*' suppression. */
extern int sscanf(const char *str, const char *format, ...);
extern int vsscanf(const char *str, const char *format, va_list ap);

extern int perror(const char *s);

#ifdef __cplusplus
}
#endif

#endif /* STDIO_H */