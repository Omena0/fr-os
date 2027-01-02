/*
 * diff_output.c - the formats of diff.
 */
#include "diff.h"
#include <ctype.h>
#include <stdio.h>

#define BOLD  "1"
#define CYAN  "36"
#define RED   "31"
#define GREEN "32"

/* The most that is shown of the line with the name of a function. */
#define FUNCTION_MAX 40

static const char *const side_colors[2] = { RED, GREEN };

static void color(const struct output *o, const char *code)
{
    if (o->colors)
        printf("\033[%sm", code);
}

static void end_line(const struct output *o)
{
    fputs(o->colors ? "\033[0m\n" : "\n", stdout);
}

static void print_line(const struct output *o, const struct file *file, long number,
                       const char *prefix, const char *code)
{
    if (code)
        color(o, code);
    fputs(prefix, stdout);
    fwrite(file->lines[number].text, 1, file->lines[number].length, stdout);
    if (code)
        end_line(o);
    else
        putchar('\n');
    if (file->unfinished && number == file->count - 1)
        puts("\\ No newline at end of file");
}

/* The first and the last of `count` lines. Without any, the one before them. */
static void print_range(long start, long count)
{
    if (count > 1)
        printf("%ld,%ld", start + 1, start + count);
    else
        printf("%ld", start + count);
}

static void print_normal(const struct output *o, const struct file files[2],
                         const struct change *c)
{
    color(o, CYAN);
    print_range(c->start[0], c->count[0]);
    putchar(!c->count[0] ? 'a' : !c->count[1] ? 'd' : 'c');
    print_range(c->start[1], c->count[1]);
    end_line(o);
    for (long i = 0; i < c->count[0]; i++)
        print_line(o, &files[0], c->start[0] + i, "< ", RED);
    if (c->count[0] && c->count[1])
        puts("---");
    for (long i = 0; i < c->count[1]; i++)
        print_line(o, &files[1], c->start[1] + i, "> ", GREEN);
}

static void print_header(const struct output *o, const struct file files[2])
{
    static const char *const marks[][2] = {
        [FORMAT_UNIFIED] = { "---", "+++" }, [FORMAT_CONTEXT] = { "***", "---" },
    };

    for (int i = 0; i < 2; i++) {
        char date[32], zone[8];
        struct tm tm;

        color(o, BOLD);
        if (files[i].label) {
            printf("%s %s", marks[o->format][i], files[i].label);
        } else {
            localtime_r(&files[i].time.tv_sec, &tm);
            strftime(date, sizeof(date), "%Y-%m-%d %H:%M:%S", &tm);
            strftime(zone, sizeof(zone), "%z", &tm);
            printf("%s %s\t%s.%09ld %s", marks[o->format][i], files[i].name, date,
                   files[i].time.tv_nsec, zone);
        }
        end_line(o);
    }
}

/* The last line before `before` that starts like a function does. */
static void print_function(const struct file *file, long before)
{
    while (--before >= 0) {
        const struct line *line = &file->lines[before];
        int first = line->length ? (unsigned char)line->text[0] : 0;
        size_t length = line->length < FUNCTION_MAX ? line->length : FUNCTION_MAX;

        if (!isalpha(first) && first != '_' && first != '$')
            continue;
        while (length && isspace((unsigned char)line->text[length - 1]))
            length--;
        printf(" %.*s", (int)length, line->text);
        return;
    }
}

/* Some changes, and the lines around them, which are `start` to `end` of each file. */
struct hunk {
    const struct change *changes;
    long count;
    long start[2], end[2];
};

static void print_unified(const struct output *o, const struct file files[2],
                          const struct hunk *h)
{
    long at = h->start[0];

    color(o, CYAN);
    printf("@@");
    for (int i = 0; i < 2; i++) {
        long count = h->end[i] - h->start[i];

        printf(" %c%ld", "-+"[i], h->start[i] + (count > 0));
        if (count != 1)
            printf(",%ld", count);
    }
    printf(" @@");
    if (o->colors)
        printf("\033[0m");
    if (o->functions)
        print_function(&files[0], h->start[0]);
    putchar('\n');
    for (const struct change *c = h->changes; c < h->changes + h->count; c++) {
        while (at < c->start[0])
            print_line(o, &files[0], at++, " ", NULL);
        for (int i = 0; i < 2; i++)
            for (long j = 0; j < c->count[i]; j++)
                print_line(o, &files[i], c->start[i] + j, i ? "+" : "-", side_colors[i]);
        at += c->count[0];
    }
    while (at < h->end[0])
        print_line(o, &files[0], at++, " ", NULL);
}

static void print_context(const struct output *o, const struct file files[2],
                          const struct hunk *h)
{
    printf("***************");
    if (o->functions)
        print_function(&files[0], h->start[0]);
    putchar('\n');
    for (int i = 0; i < 2; i++) {
        long at = h->start[i];
        bool any = false;

        color(o, CYAN);
        printf(i ? "--- " : "*** ");
        print_range(at, h->end[i] - at);
        printf(i ? " ----" : " ****");
        end_line(o);
        for (long j = 0; j < h->count; j++)
            any |= h->changes[j].count[i] > 0;
        if (!any)
            continue;           /* all of it is in the other half too */
        for (const struct change *c = h->changes; c < h->changes + h->count; c++) {
            const char *prefix = c->count[!i] ? "! " : i ? "+ " : "- ";

            while (at < c->start[i])
                print_line(o, &files[i], at++, "  ", side_colors[i]);
            while (at < c->start[i] + c->count[i])
                print_line(o, &files[i], at++, prefix, side_colors[i]);
        }
        while (at < h->end[i])
            print_line(o, &files[i], at++, "  ", side_colors[i]);
    }
}

/* Take as many changes as have no more than the context between them. */
static struct hunk next_hunk(const struct output *o, const struct file files[2],
                             const struct change *changes, long count)
{
    struct hunk h = { .changes = changes, .count = 1 };
    const struct change *last = changes;

    while (h.count < count) {
        const struct change *next = &changes[h.count];
        long between = next->start[0] - last->start[0] - last->count[0];

        if (between >= (next->ignored ? o->context : 2 * o->context + 1))
            break;
        last = next;
        h.count++;
    }
    for (int i = 0; i < 2; i++) {
        h.start[i] = changes->start[i] > o->context ? changes->start[i] - o->context : 0;
        h.end[i] = last->start[i] + last->count[i];
        h.end[i] = files[i].count - h.end[i] > o->context ? h.end[i] + o->context
                                                          : files[i].count;
    }
    return h;
}

void diff_print(const struct output *o, const struct file files[2],
                const struct change *changes, long count)
{
    if (o->format == FORMAT_NORMAL) {
        for (long i = 0; i < count; i++)
            if (!changes[i].ignored)
                print_normal(o, files, &changes[i]);
        return;
    }
    print_header(o, files);
    while (count) {
        struct hunk h = next_hunk(o, files, changes, count);
        bool ignored = true;

        for (long i = 0; i < h.count; i++)
            ignored &= h.changes[i].ignored;
        if (!ignored && o->format == FORMAT_UNIFIED)
            print_unified(o, files, &h);
        else if (!ignored)
            print_context(o, files, &h);
        changes += h.count;
        count -= h.count;
    }
}
