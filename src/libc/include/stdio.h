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
#define FILENAME_MAX 4096
#define FOPEN_MAX 1024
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

/* A file without a name, which is gone when it is closed. */
extern FILE *tmpfile(void);
/* A name that nobody uses. mkstemp() is better: somebody else could take it in the meantime. */
#define P_tmpdir "/tmp"
#define L_tmpnam 20
#define TMP_MAX 10000
extern char *tmpnam(char *name);

/* Memory as a file. Without `data` it has its own. */
extern FILE *fmemopen(void *data, size_t size, const char *mode);
/* What is written is in *text after fflush() and fclose(), and is to be given to free(). */
extern FILE *open_memstream(char **text, size_t *length);

/* A stream that is made of functions. Each can be NULL. */
typedef struct {
    ssize_t (*read)(void *cookie, char *to, size_t size);
    ssize_t (*write)(void *cookie, const char *from, size_t size);
    int (*seek)(void *cookie, off_t *offset, int whence);
    int (*close)(void *cookie);
} cookie_io_functions_t;
extern FILE *fopencookie(void *cookie, const char *mode, cookie_io_functions_t io);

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
extern int fgetc(FILE *stream);
extern int getc(FILE *stream);
extern int getchar(void);
extern int ungetc(int c, FILE *stream);
extern void setbuf(FILE *stream, char *buf);
extern void setlinebuf(FILE *stream);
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

/* To a descriptor, without a stream. */
extern int dprintf(int fd, const char *format, ...);
extern int vdprintf(int fd, const char *format, va_list ap);

/* Formatted input. They return how many values were stored, or EOF if it ended before the first.
 * With m, as in %ms, the text is from malloc(). */
extern int scanf(const char *format, ...);
extern int fscanf(FILE *stream, const char *format, ...);
extern int vscanf(const char *format, va_list ap);
extern int vfscanf(FILE *stream, const char *format, va_list ap);
extern int sscanf(const char *str, const char *format, ...);
extern int vsscanf(const char *str, const char *format, va_list ap);

extern void perror(const char *s);

/* A thread can have a stream for itself, for more than one call. The functions above do it on
 * their own, and the last ones here are only for a stream that was locked. */
extern void flockfile(FILE *stream);
extern int ftrylockfile(FILE *stream);          /* 0 if it has it now */
extern void funlockfile(FILE *stream);

#define getc_unlocked(stream)     fgetc(stream)
#define getchar_unlocked()        fgetc(stdin)
#define putc_unlocked(c, stream)  fputc(c, stream)
#define putchar_unlocked(c)       fputc(c, stdout)
#define fgetc_unlocked(stream)    fgetc(stream)
#define fputc_unlocked(c, stream) fputc(c, stream)
#define fgets_unlocked(s, n, stream)        fgets(s, n, stream)
#define fputs_unlocked(s, stream)           fputs(s, stream)
#define fread_unlocked(to, size, n, stream) fread(to, size, n, stream)
#define fwrite_unlocked(from, size, n, stream) fwrite(from, size, n, stream)
#define fflush_unlocked(stream)   fflush(stream)
#define feof_unlocked(stream)     feof(stream)
#define ferror_unlocked(stream)   ferror(stream)
#define clearerr_unlocked(stream) clearerr(stream)

#ifdef __cplusplus
}
#endif

#endif /* STDIO_H */