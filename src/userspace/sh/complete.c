/*
 * complete.c - what the Tab key adds.
 *
 * The first word of a command is the name of something that runs. Everything else is a file, or
 * a variable after a $.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "edit.h"

struct completion {
    struct list *choices, *names;
};

/* ` `, and what has a meaning for the shell. */
static void add_quoted(struct text *out, const char *s)
{
    for (; *s; s++) {
        if (strchr(" \t\\'\"$`*?[]{}()<>|&;!#~", *s))
            text_add_char(out, '\\');
        text_add_char(out, *s);
    }
}

static void add(struct completion *c, const char *before, const char *name, const char *after)
{
    struct text choice = { 0 }, shown = { 0 };

    text_add_string(&choice, before);
    add_quoted(&choice, name);
    text_add_string(&choice, after);
    text_add_string(&shown, name);
    if (*after == '/')
        text_add_char(&shown, '/');
    for (size_t i = 0; i < c->choices->count; i++) {
        if (!strcmp(c->choices->items[i], choice.s)) {
            text_free(&choice);
            text_free(&shown);
            return;
        }
    }
    list_add(c->choices, text_take(&choice));
    list_add(c->names, text_take(&shown));
}

/* Names in a directory. `before` is what was typed ahead of them. */
static void add_files(struct completion *c, const char *directory, const char *before,
                      const char *start, bool programs, bool also_directories)
{
    DIR *dir = opendir(directory);
    size_t length = strlen(start);
    struct dirent *entry;

    while (dir && (entry = readdir(dir)) != NULL) {
        struct text path = { 0 };
        struct stat st;
        bool is_directory;

        if (strncmp(entry->d_name, start, length) || (*entry->d_name == '.' && *start != '.') ||
            !strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
            continue;
        text_add_string(&path, directory);
        text_add_char(&path, '/');
        text_add_string(&path, entry->d_name);
        is_directory = stat(path.s, &st) == 0 && S_ISDIR(st.st_mode);
        if (is_directory ? also_directories : !programs || access(path.s, X_OK) == 0)
            add(c, before, entry->d_name, is_directory ? "/" : " ");
        text_free(&path);
    }
    if (dir)
        closedir(dir);
}

static void add_commands(struct completion *c, const char *start)
{
    size_t length = strlen(start), count;
    const struct builtin *list = builtins(&count);
    const char *path = var_get("PATH");

    for (size_t i = 0; i < count; i++)
        if (!strncmp(list[i].name, start, length))
            add(c, "", list[i].name, " ");
    for (const struct function *f = functions(); f; f = f->next)
        if (!strncmp(f->name, start, length))
            add(c, "", f->name, " ");
    for (const struct alias *a = aliases(); a; a = a->next)
        if (!strncmp(a->name, start, length))
            add(c, "", a->name, " ");
    while (path) {
        size_t size = strcspn(path, ":");
        char *directory = xstrndup(path, size);

        add_files(c, size ? directory : ".", "", start, true, false);
        free(directory);
        path = path[size] ? path + size + 1 : NULL;
    }
}

/* Where the word starts that ends here, and whether a command begins with it. */
static size_t find_word(const char *line, size_t at, bool *is_command)
{
    size_t start = 0;
    bool first = true;
    char in_quotes = '\0';

    for (size_t i = 0; i < at; i++) {
        char c = line[i];

        if (c == '\\' && in_quotes != '\'') {
            i++;
        } else if (in_quotes) {
            in_quotes = c == in_quotes ? '\0' : in_quotes;
        } else if (c == '\'' || c == '"') {
            in_quotes = c;
        } else if (strchr(" \t;|&()<>", c)) {
            char *word = xstrndup(line + start, i - start);

            /* An assignment or a word such as `if` can be ahead of the command. */
            if (strchr(";|&(", c))
                first = true;
            else if (strchr("<>", c))
                first = false;
            else if (i > start && !is_assignment(word) && !command_follows(word))
                first = false;
            free(word);
            start = i + 1;
        }
    }
    *is_command = first;
    return start;
}

size_t complete(const char *line, size_t at, struct list *choices, struct list *names)
{
    struct completion c = { .choices = choices, .names = names };
    bool is_command;
    size_t start = find_word(line, at, &is_command);
    char *word = xstrndup(line + start, at - start), *slash = strrchr(word, '/');
    char *dollar = strrchr(word, '$');

    if (dollar && name_length(dollar + 1) == strlen(dollar + 1)) {
        char *before = xstrndup(word, (size_t)(dollar + 1 - word));

        for (char **entry = vars_environment(); *entry; entry++) {
            char *name = xstrndup(*entry, name_length(*entry));

            if (!strncmp(name, dollar + 1, strlen(dollar + 1)))
                add(&c, before, name, "");
            free(name);
        }
        free(before);
    } else if (is_command && !slash) {
        add_commands(&c, word);
    } else {
        /* The directory as it was typed stays in the line. */
        char *before = slash ? xstrndup(word, (size_t)(slash + 1 - word)) : xstrdup("");
        size_t quotes = strcspn(before, "$`(");
        char *directory = before[quotes] ? xstrdup(before) : expand_string(before);
        char *name = expand_string(slash ? slash + 1 : word);

        add_files(&c, *directory ? directory : ".", before, name, is_command, true);
        free(before);
        free(directory);
        free(name);
    }
    free(word);
    return start;
}
