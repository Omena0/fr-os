/*
 * history.c - the lines that were typed before.
 *
 * They are in the file $HISTFILE, which every shell adds its lines to at once, so that none are
 * lost when the machine stops.
 */
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sh.h"

#define LINES_MAX 1000

static struct list lines;

static bool remember(const char *line)
{
    if (lines.count && !strcmp(lines.items[lines.count - 1], line))
        return false;
    if (lines.count == LINES_MAX) {
        free(lines.items[0]);
        memmove(lines.items, lines.items + 1, lines.count * sizeof(*lines.items));
        lines.count--;
    }
    list_add(&lines, xstrdup(line));
    return true;
}

size_t history_count(void)
{
    return lines.count;
}

const char *history_get(size_t i)
{
    return lines.items[i];
}

/* Write the file anew with the lines that are remembered. */
static void shorten_file(const char *path)
{
    FILE *file = fopen(path, "we");

    if (!file)
        return;
    for (size_t i = 0; i < lines.count; i++)
        fprintf(file, "%s\n", lines.items[i]);
    fclose(file);
}

void history_init(void)
{
    const char *path = var_get("HISTFILE");
    struct text line = { 0 };
    size_t count = 0;
    FILE *file;
    int c;

    if (!path) {
        char *standard = expand_string("$HOME/.sh_history");

        var_set("HISTFILE", standard);
        free(standard);
        path = var_get("HISTFILE");
    }
    file = fopen(path, "re");
    if (!file)
        return;
    while ((c = getc(file)) != EOF) {
        if (c != '\n') {
            text_add_char(&line, (char)c);
            continue;
        }
        if (line.length)
            remember(line.s);
        line.length = 0;
        count++;
    }
    fclose(file);
    text_free(&line);
    if (count > 2 * LINES_MAX)
        shorten_file(path);
}

void history_add(const char *line)
{
    const char *path = var_get("HISTFILE");
    struct text text = { 0 };
    int fd;

    /* A space ahead keeps a line out of it. */
    if (!*line || *line == ' ' || !remember(line) || !path || !*path)
        return;
    fd = open(path, O_WRONLY | O_CREAT | O_APPEND | O_CLOEXEC, 0600);
    if (fd < 0)
        return;
    text_add_string(&text, line);
    text_add_char(&text, '\n');
    if (write(fd, text.s, text.length) != (ssize_t)text.length)
        complain("cannot write %s", path);
    text_free(&text);
    close(fd);
}
