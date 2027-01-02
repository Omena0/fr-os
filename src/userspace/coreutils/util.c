#include "util.h"
#include <unistd.h>
#include <errno.h>
#include <string.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <wchar.h>

void cu_perror(const char *prog, const char *what)
{
    if (what)
        fprintf(stderr, "%s: %s: %s\n", prog, what, strerror(errno));
    else
        fprintf(stderr, "%s: %s\n", prog, strerror(errno));
}

static void *check(void *memory)
{
    if (memory)
        return memory;
    fputs("there is not enough memory\n", stderr);
    exit(2);
}

void *cu_allocate(size_t size)
{
    return check(malloc(size ? size : 1));
}

void *cu_resize(void *old, size_t size)
{
    return check(realloc(old, size ? size : 1));
}

char *cu_copy_string(const char *s)
{
    return check(strdup(s));
}

int cu_width(const char *s)
{
    int columns = 0;

    while (*s) {
        wchar_t c;
        int n = mbtowc(&c, s, MB_CUR_MAX), width = n > 0 ? wcwidth(c) : 1;

        /* What is no character, or cannot be seen, is shown as one. */
        columns += width < 0 ? 1 : width;
        s += n > 0 ? n : 1;
    }
    return columns;
}

void cu_format_size(unsigned long long bytes, char *out, size_t size)
{
    static const char units[] = "KMGTPE";
    unsigned long long tenths;
    int unit = -1;

    /* Rounded up, as df and du do. */
    if (bytes < 1024) {
        snprintf(out, size, "%llu", bytes);
        return;
    }
    while (bytes >= 1024 * 1024) {
        bytes = bytes / 1024 + (bytes % 1024 != 0);
        unit++;
    }
    unit++;
    tenths = (bytes * 10 + 1023) / 1024;
    if (tenths < 100)
        snprintf(out, size, "%llu.%llu%c", tenths / 10, tenths % 10, units[unit]);
    else if (bytes > 1023 * 1024)
        snprintf(out, size, "1.0%c", units[unit + 1]);
    else
        snprintf(out, size, "%llu%c", (bytes + 1023) / 1024, units[unit]);
}

bool cu_confirm(const char *fmt, ...)
{
    char answer[64];
    va_list ap;

    va_start(ap, fmt);
    vfprintf(stderr, fmt, ap);
    va_end(ap);
    fflush(stderr);
    return cu_read_line(STDIN_FILENO, answer, sizeof(answer)) > 0 &&
           (answer[0] == 'y' || answer[0] == 'Y');
}

char *cu_read_all(FILE *file, size_t *length)
{
    size_t room = 16384, n;
    char *text = cu_allocate(room);

    *length = 0;
    while ((n = fread(text + *length, 1, room - *length - 1, file)) > 0) {
        *length += n;
        if (*length + 1 == room)
            text = cu_resize(text, room *= 2);
    }
    text[*length] = '\0';
    return text;
}

size_t cu_last_lines(const char *text, size_t length, long count)
{
    size_t at = length;

    if (!count)
        return length;
    /* The newline at the very end is that of the last line. */
    while (at > 0 && !(text[at - 1] == '\n' && at != length && !--count))
        at--;
    return at;
}

int cu_finish(const char *program, int status, int failure)
{
    if (!fflush(stdout) && !ferror(stdout))
        return status;
    cu_perror(program, "standard output");
    return failure;
}

int cu_each_file(const char *program, int count, char **names,
                 void (*each)(FILE *file, const char *name))
{
    static char *standard_input[] = { "-", NULL };
    int status = 0;

    if (!count) {
        names = standard_input;
        count = 1;
    }
    for (int i = 0; i < count; i++) {
        bool is_input = !strcmp(names[i], "-");
        FILE *file = is_input ? stdin : fopen(names[i], "re");

        if (!file) {
            cu_perror(program, names[i]);
            status = 1;
            continue;
        }
        each(file, is_input ? "standard input" : names[i]);
        if (ferror(file)) {
            cu_perror(program, names[i]);
            status = 1;
        }
        if (is_input)
            clearerr(file);
        else
            fclose(file);
    }
    return cu_finish(program, status, 1);
}

int cu_copy_fd(int in, int out)
{
    char buf[4096];
    ssize_t copied;

    /* From one file to another the kernel can do it alone. For anything else, or if
     * that fails, the loop goes on from here and finds out what is wrong. */
    while ((copied = copy_file_range(in, NULL, out, NULL, 1 << 30, 0)) > 0)
        ;
    if (copied == 0)
        return 0;

    for (;;) {
        ssize_t n = read(in, buf, sizeof(buf));
        size_t done = 0;

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            return 0;
        while (done < (size_t)n) {
            ssize_t w = write(out, buf + done, (size_t)n - done);

            if (w < 0) {
                if (errno == EINTR)
                    continue;
                return -1;
            }
            done += (size_t)w;
        }
    }
}

ssize_t cu_read_line(int fd, char *buf, size_t cap)
{
    size_t len = 0;

    if (cap == 0)
        return 0;
    while (len + 1 < cap) {
        char c;
        ssize_t n = read(fd, &c, 1);

        if (n < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (n == 0)
            break;
        buf[len++] = c;
        if (c == '\n')
            break;
    }
    buf[len] = '\0';
    return (ssize_t)len;
}
