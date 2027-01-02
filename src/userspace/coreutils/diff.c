/*
 * diff.c - how two files, or all files of two directories, are different.
 *
 * Every line gets a number, and equal lines get the same one. What equal means depends on the
 * options. compare.c then finds which lines changed, and diff_output.c prints them.
 */
#include "compare.h"
#include "diff.h"
#include "files.h"
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fnmatch.h>
#include <regex.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

enum { SAME, DIFFERENT, TROUBLE };      /* the exit status */

static bool trouble;                    /* something in a directory could not be compared */

/* A file with a 0 in so many bytes at its start is no text. */
#define BINARY_CHECK 4096

static struct output output = { .format = FORMAT_NORMAL, .context = 3 };
static bool brief, report_same, recursive, missing_is_empty, all_text;
static bool ignore_case, ignore_space, ignore_space_amount, ignore_blank_lines, ignore_return;
static const char *color_when = "never";
static const char *labels[2];
static int label_count;
static const char **excluded;
static size_t excluded_count;
static regex_t *ignored_lines;
static size_t ignored_lines_count;
static char *command;                   /* the options, for the line before each file */

static void set_context(const char *number);
static void set_unified(const char *number);
static void set_when_color(const char *when);
static void add_label(const char *label);
static void exclude(const char *pattern);
static void ignore_matching(const char *expression);

static const struct arg_option options[] = {
    ARG_CHOICE('u', NULL, &output.format, FORMAT_UNIFIED, "unified: both versions in one"),
    ARG_CALL('U', "unified", set_unified, "LINES", "the same, with so many lines around a change"),
    ARG_CHOICE('c', NULL, &output.format, FORMAT_CONTEXT, "one version after the other"),
    ARG_CALL('C', "context", set_context, "LINES", "the same, with so many lines around a change"),
    ARG_FLAG('p', "show-c-function", &output.functions, "say in which function a change is"),
    ARG_FLAG('q', "brief", &brief, "only say whether they are different"),
    ARG_FLAG('s', "report-identical-files", &report_same, "also say when they are not"),
    ARG_FLAG('r', "recursive", &recursive, "directories in directories too"),
    ARG_FLAG('N', "new-file", &missing_is_empty, "a file that is not there is an empty one"),
    ARG_CALL('x', "exclude", exclude, "PATTERN", "leave out files with such a name"),
    ARG_FLAG('i', "ignore-case", &ignore_case, "capitals do not matter"),
    ARG_FLAG('b', "ignore-space-change", &ignore_space_amount, "nor how much space there is"),
    ARG_FLAG('w', "ignore-all-space", &ignore_space, "nor whether there is any"),
    ARG_FLAG('B', "ignore-blank-lines", &ignore_blank_lines, "nor lines without anything"),
    ARG_CALL('I', "ignore-matching-lines", ignore_matching, "RE", "nor lines that match this"),
    ARG_FLAG(0, "strip-trailing-cr", &ignore_return, "nor a carriage return at the end"),
    ARG_FLAG('a', "text", &all_text, "every file is text"),
    ARG_CALL('L', "label", add_label, "LABEL", "what to call the files"),
    ARG_CALL(0, "color", set_when_color, "WHEN", "always, never, or auto for a terminal"),
    ARG_END
};

static const struct arg_program program = {
    .name = "diff", .operands = "from to",
    .summary = "Print how two files are different. The exit status is 1 if they are.",
    .options = options, .min = 2, .max = 2,
};

static void set_lines(const char *number, int format)
{
    if (!args_number(number, &output.context))
        args_fail(&program, "'%s' is not a number of lines", number);
    output.format = format;
}

static void set_context(const char *number)
{
    set_lines(number, FORMAT_CONTEXT);
}

static void set_unified(const char *number)
{
    set_lines(number, FORMAT_UNIFIED);
}

static void set_when_color(const char *when)
{
    if (strcmp(when, "auto") && strcmp(when, "always") && strcmp(when, "never"))
        args_fail(&program, "--color can be always, never or auto");
    color_when = when;
}

static void add_label(const char *label)
{
    if (label_count == 2)
        args_fail(&program, "there are only two files to label");
    labels[label_count++] = label;
}

static void exclude(const char *pattern)
{
    excluded = cu_resize(excluded, (excluded_count + 1) * sizeof(*excluded));
    excluded[excluded_count++] = pattern;
}

static void ignore_matching(const char *expression)
{
    ignored_lines = cu_resize(ignored_lines, (ignored_lines_count + 1) * sizeof(*ignored_lines));
    if (regcomp(&ignored_lines[ignored_lines_count], expression, REG_NOSUB))
        args_fail(&program, "'%s' is not a regular expression", expression);
    ignored_lines_count++;
}

/* ------------------------------------------------------------- lines -------- */

static void split_lines(struct file *file)
{
    const char *at = file->text, *end = at + file->length;
    long room = 0;

    file->lines = NULL;
    file->count = 0;
    file->unfinished = file->length && end[-1] != '\n';
    while (at < end) {
        const char *newline = memchr(at, '\n', (size_t)(end - at));
        const char *stop = newline ? newline : end;

        if (file->count == room) {
            room = room ? room * 2 : 256;
            file->lines = cu_resize(file->lines, (size_t)room * sizeof(*file->lines));
        }
        file->lines[file->count++] = (struct line){ at, (size_t)(stop - at) };
        at = stop + 1;
    }
}

/* Write what counts of a line to `to`, which has room for one byte more than the line. */
static size_t simplify(const struct line *line, bool unfinished, char *to)
{
    size_t n = 0, length = line->length;
    bool space = false;

    if (ignore_return && length && line->text[length - 1] == '\r')
        length--;
    for (size_t i = 0; i < length; i++) {
        unsigned char c = (unsigned char)line->text[i];

        if ((ignore_space || ignore_space_amount) && isspace(c)) {
            space = true;
            continue;
        }
        if (space && !ignore_space)
            to[n++] = ' ';
        space = false;
        to[n++] = (char)(ignore_case ? tolower(c) : c);
    }
    /* A last line without a newline is another one, unless space does not count. */
    if (unfinished && !ignore_space && !ignore_space_amount)
        to[n++] = '\n';
    return n;
}

struct key {
    const char *text;
    size_t length;
    unsigned long hash;
    int number;
    struct key *next;
};

struct table {
    struct key **buckets;
    size_t mask;
    struct key *keys;
    int count;
};

static int number_of(struct table *table, const char *text, size_t length)
{
    unsigned long hash = 14695981039346656037UL;
    struct key **bucket, *key;

    for (size_t i = 0; i < length; i++)
        hash = (hash ^ (unsigned char)text[i]) * 1099511628211UL;
    bucket = &table->buckets[(hash ^ hash >> 32) & table->mask];
    for (key = *bucket; key; key = key->next)
        if (key->hash == hash && key->length == length && !memcmp(key->text, text, length))
            return key->number;
    key = &table->keys[table->count];
    *key = (struct key){ text, length, hash, table->count, *bucket };
    *bucket = key;
    return table->count++;
}

static bool is_ignored(const struct line *line, size_t simple_length)
{
    bool matches = false;
    char *text;

    if (ignore_blank_lines && !simple_length)
        return true;
    if (!ignored_lines_count)
        return false;
    text = cu_allocate(line->length + 1);
    memcpy(text, line->text, line->length);
    text[line->length] = '\0';
    for (size_t i = 0; i < ignored_lines_count && !matches; i++)
        matches = !regexec(&ignored_lines[i], text, 0, NULL, 0);
    free(text);
    return matches;
}

/* ----------------------------------------------------------- two files ------ */

/* The changes as a list. Returns how many there are. */
static long list_changes(const struct sequence sides[2], bool *const ignored[2],
                         struct change **list)
{
    long at[2] = { 0, 0 }, count = 0, room = 0;

    *list = NULL;
    while (at[0] < sides[0].count || at[1] < sides[1].count) {
        struct change c = { .start = { at[0], at[1] }, .ignored = true };

        for (int i = 0; i < 2; i++)
            for (; at[i] < sides[i].count && sides[i].changed[at[i]]; at[i]++) {
                c.count[i]++;
                c.ignored &= ignored[i][at[i]];
            }
        if (!c.count[0] && !c.count[1]) {
            at[0]++, at[1]++;
            continue;
        }
        if (count == room)
            *list = cu_resize(*list, (size_t)(room = room ? room * 2 : 64) * sizeof(**list));
        (*list)[count++] = c;
    }
    return count;
}

static int compare_text(struct file files[2], const char *before)
{
    struct sequence sides[2];
    bool *ignored[2];
    struct change *changes;
    struct table table = { .mask = 255 };
    char *simple, *to;
    long count, relevant = 0;
    size_t total;

    for (int i = 0; i < 2; i++)
        split_lines(&files[i]);
    total = (size_t)(files[0].count + files[1].count);
    while (table.mask < total)
        table.mask = table.mask * 2 + 1;
    table.buckets = cu_allocate((table.mask + 1) * sizeof(*table.buckets));
    memset(table.buckets, 0, (table.mask + 1) * sizeof(*table.buckets));
    table.keys = cu_allocate((total + 1) * sizeof(*table.keys));
    to = simple = cu_allocate(files[0].length + files[1].length + 4);

    for (int i = 0; i < 2; i++) {
        int *items = cu_allocate(((size_t)files[i].count + 1) * sizeof(*items));

        sides[i] = (struct sequence){ items, files[i].count,
                                      cu_allocate((size_t)files[i].count + 1) };
        ignored[i] = cu_allocate((size_t)files[i].count + 1);
        for (long j = 0; j < files[i].count; j++) {
            bool unfinished = files[i].unfinished && j == files[i].count - 1;
            size_t length = simplify(&files[i].lines[j], unfinished, to);

            items[j] = number_of(&table, to, length);
            ignored[i][j] = is_ignored(&files[i].lines[j], length);
            to += length;
        }
    }
    cu_compare(sides, table.count);
    count = list_changes(sides, ignored, &changes);
    for (long i = 0; i < count; i++)
        relevant += !changes[i].ignored;
    if (relevant && brief) {
        printf("Files %s and %s differ\n", files[0].name, files[1].name);
    } else if (relevant) {
        if (before)
            puts(before);
        diff_print(&output, files, changes, count);
    }

    for (int i = 0; i < 2; i++) {
        free((void *)sides[i].items);
        free(sides[i].changed);
        free(ignored[i]);
        free(files[i].lines);
    }
    free(changes);
    free(table.buckets);
    free(table.keys);
    free(simple);
    return relevant ? DIFFERENT : SAME;
}

/* Read a file. One that is not there is empty, if `info` says so with a mode of 0. */
static bool read_file(struct file *file, const struct stat *info)
{
    bool is_input = !strcmp(file->name, "-"), ok;
    FILE *f;

    file->time = info->st_mtim;
    if (!info->st_mode) {
        file->text = cu_allocate(1);
        return true;
    }
    f = is_input ? stdin : fopen(file->name, "re");
    if (f)
        file->text = cu_read_all(f, &file->length);
    ok = f && !ferror(f);
    if (!ok)
        cu_perror("diff", file->name);
    if (f && !is_input)
        fclose(f);
    return ok;
}

static bool is_binary(const struct file *file)
{
    size_t length = file->length < BINARY_CHECK ? file->length : BINARY_CHECK;

    return !all_text && length && memchr(file->text, 0, length);
}

static int compare_files(const char *const names[2], const struct stat info[2],
                         const char *before)
{
    struct file files[2] = { { .name = names[0], .label = labels[0] },
                             { .name = names[1], .label = labels[1] } };
    int status = TROUBLE;

    if (read_file(&files[0], &info[0]) && read_file(&files[1], &info[1])) {
        if (files[0].length == files[1].length &&
            !memcmp(files[0].text, files[1].text, files[0].length)) {
            status = SAME;
        } else if (is_binary(&files[0]) || is_binary(&files[1])) {
            printf(brief ? "Files %s and %s differ\n" : "Binary files %s and %s differ\n",
                   names[0], names[1]);
            status = DIFFERENT;
        } else {
            status = compare_text(files, before);
        }
        if (status == SAME && report_same)
            printf("Files %s and %s are identical\n", names[0], names[1]);
    }
    free(files[0].text);
    free(files[1].text);
    return status;
}

/* ---------------------------------------------------------- directories ----- */

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

/* The sorted names in a directory, or nothing for one that is not there. */
static bool read_names(const char *path, bool exists, char ***names, size_t *count)
{
    DIR *dir = exists ? opendir(path) : NULL;
    struct dirent *entry;

    *names = NULL;
    *count = 0;
    if (!exists)
        return true;
    while (dir && (errno = 0, entry = readdir(dir)) != NULL) {
        bool skip = !strcmp(entry->d_name, ".") || !strcmp(entry->d_name, "..");

        for (size_t i = 0; i < excluded_count && !skip; i++)
            skip = !fnmatch(excluded[i], entry->d_name, 0);
        if (skip)
            continue;
        *names = cu_resize(*names, (*count + 1) * sizeof(**names));
        (*names)[(*count)++] = cu_copy_string(entry->d_name);
    }
    if (!dir || errno) {
        cu_perror("diff", path);
        if (dir)
            closedir(dir);
        return false;
    }
    closedir(dir);
    if (*count)
        qsort(*names, *count, sizeof(**names), by_name);
    return true;
}

static int compare_paths(const char *const names[2], bool top);

static int compare_directories(const char *const names[2], const struct stat info[2])
{
    char **entries[2];
    size_t counts[2], at[2] = { 0, 0 };
    int status = SAME;

    for (int i = 0; i < 2; i++)
        if (!read_names(names[i], info[i].st_mode, &entries[i], &counts[i]))
            status = TROUBLE;
    while (status != TROUBLE && (at[0] < counts[0] || at[1] < counts[1])) {
        int order = at[0] == counts[0] ? 1 : at[1] == counts[1] ? -1
                  : strcmp(entries[0][at[0]], entries[1][at[1]]), result = DIFFERENT;
        const char *name = order <= 0 ? entries[0][at[0]] : entries[1][at[1]];

        if (order && !missing_is_empty) {
            printf("Only in %s: %s\n", names[order > 0], name);
        } else {
            char *paths[2] = { cu_join(names[0], name), cu_join(names[1], name) };

            result = compare_paths((const char *const *)paths, false);
            free(paths[0]);
            free(paths[1]);
        }
        /* One file that cannot be read is no reason to stop. */
        if (result == TROUBLE)
            trouble = true;
        else if (result == DIFFERENT)
            status = DIFFERENT;
        at[0] += order <= 0;
        at[1] += order >= 0;
    }
    for (int i = 0; i < 2; i++) {
        for (size_t j = 0; j < counts[i]; j++)
            free(entries[i][j]);
        free(entries[i]);
    }
    return status;
}

static const char *type_name(const struct stat *info)
{
    return S_ISREG(info->st_mode) ? info->st_size ? "regular file" : "regular empty file"
         : S_ISDIR(info->st_mode) ? "directory"
         : S_ISCHR(info->st_mode) ? "character special file"
         : S_ISBLK(info->st_mode) ? "block special file"
         : S_ISFIFO(info->st_mode) ? "fifo"
         : S_ISSOCK(info->st_mode) ? "socket" : "weird file";
}

/* `top` is for what the user has named, and not for what was found in directories. */
static int compare_paths(const char *const names[2], bool top)
{
    struct stat info[2];
    bool missing[2] = { false, false }, failed = false;

    for (int i = 0; i < 2; i++) {
        bool is_input = top && !strcmp(names[i], "-");

        memset(&info[i], 0, sizeof(info[i]));
        if ((is_input ? fstat(STDIN_FILENO, &info[i]) : stat(names[i], &info[i])) == 0) {
            if (is_input)
                clock_gettime(CLOCK_REALTIME, &info[i].st_mtim);
            continue;
        }
        memset(&info[i], 0, sizeof(info[i]));
        missing[i] = true;
        if (missing_is_empty && errno == ENOENT)
            continue;
        cu_perror("diff", names[i]);
        failed = true;
    }
    if (missing[0] && missing[1] && !failed) {
        errno = ENOENT;         /* one of them has to be there */
        cu_perror("diff", names[0]);
        errno = ENOENT;
        cu_perror("diff", names[1]);
        failed = true;
    }
    if (failed)
        return TROUBLE;
    if (info[0].st_ino == info[1].st_ino && info[0].st_dev == info[1].st_dev &&
        !missing[0] && !S_ISREG(info[0].st_mode))
        return SAME;

    if ((S_ISDIR(info[0].st_mode) || !info[0].st_mode) &&
        (S_ISDIR(info[1].st_mode) || !info[1].st_mode)) {
        if (top || recursive)
            return compare_directories(names, info);
        printf("Common subdirectories: %s and %s\n", names[0], names[1]);
        return SAME;
    }
    if (top && S_ISDIR(info[0].st_mode) != S_ISDIR(info[1].st_mode)) {
        /* A file and a directory: the file with the same name in there. */
        int dir = S_ISDIR(info[1].st_mode);
        const char *file = names[!dir];
        const char *paths[2] = { names[0], names[1] };
        char *inside;
        int status;

        if (!strcmp(file, "-")) {
            fputs("diff: cannot compare '-' to a directory\n", stderr);
            return TROUBLE;
        }
        paths[dir] = inside = cu_target(names[dir], file);
        status = compare_paths(paths, true);
        free(inside);
        return status;
    }
    if (!top) {
        char *before;
        size_t size;
        int status;

        if ((info[0].st_mode && !S_ISREG(info[0].st_mode)) ||
            (info[1].st_mode && !S_ISREG(info[1].st_mode))) {
            printf("File %s is a %s while file %s is a %s\n", names[0],
                   type_name(&info[missing[0]]), names[1], type_name(&info[!missing[1]]));
            return DIFFERENT;
        }
        size = strlen(command) + strlen(names[0]) + strlen(names[1]) + 3;
        before = cu_allocate(size);
        snprintf(before, size, "%s %s %s", command, names[0], names[1]);
        status = compare_files(names, info, before);
        free(before);
        return status;
    }
    return compare_files(names, info, NULL);
}

/* "diff", and the arguments that are no files. */
static char *describe_command(int argc, char *const *all, char *const *names)
{
    size_t size = sizeof("diff"), at;
    char *text;

    for (int i = 1; i < argc; i++)
        size += strlen(all[i]) + 1;
    text = cu_allocate(size);
    at = (size_t)snprintf(text, size, "diff");
    for (int i = 1; i < argc; i++)
        if (all[i] != names[0] && all[i] != names[1])
            at += (size_t)snprintf(text + at, size - at, " %s", all[i]);
    return text;
}

int main(int argc, char **argv)
{
    char **all = cu_allocate((size_t)(argc + 1) * sizeof(*all));
    int status;

    memcpy(all, argv, (size_t)(argc + 1) * sizeof(*all));
    args_parse(&program, argc, &argv);
    command = describe_command(argc, all, argv);
    free(all);
    output.colors = !strcmp(color_when, "always") ||
                    (!strcmp(color_when, "auto") && isatty(STDOUT_FILENO));
    status = compare_paths((const char *const *)argv, true);
    free(command);
    return cu_finish("diff", trouble ? TROUBLE : status, TROUBLE);
}
