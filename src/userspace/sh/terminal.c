/*
 * terminal.c - the prompt, the colours of a line, and lines from the terminal.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/utsname.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>
#include "edit.h"

/* -------------------------------------------------------------- prompt ----- */

static const char *const colours[] = { "black", "red", "green", "yellow", "blue", "magenta",
                                       "cyan", "white" };

/* %F{red} or %K{4}: a colour for the text or behind it. Returns what comes after it. */
static const char *add_colour(struct text *out, const char *s, int base)
{
    const char *end = *s == '{' ? strchr(s, '}') : NULL;
    char sequence[40];
    long number = -1;

    if (!end)
        return s;
    s++;
    for (int i = 0; i < 8; i++)
        if (strlen(colours[i]) == (size_t)(end - s) && !strncmp(s, colours[i], (size_t)(end - s)))
            number = i;
    if (number < 0)
        number = strtol(s, NULL, 10);
    if (number < 8)
        snprintf(sequence, sizeof(sequence), "\033[%ldm", base + number);
    else if (number < 16)       /* the bright ones */
        snprintf(sequence, sizeof(sequence), "\033[%ldm", base + 60 + number - 8);
    else
        snprintf(sequence, sizeof(sequence), "\033[%d;5;%ldm", base + 8, number);
    text_add_string(out, sequence);
    return end + 1;
}

static void add_directory(struct text *out, bool short_home, bool last_part)
{
    const char *pwd = var_get("PWD"), *home = var_get("HOME");
    size_t length = home ? strlen(home) : 0;

    pwd = pwd ? pwd : "?";
    if (short_home && length > 1 && !strncmp(pwd, home, length) &&
        (!pwd[length] || pwd[length] == '/')) {
        if (!last_part || !pwd[length])
            text_add_char(out, '~');
        pwd += length;
    }
    if (last_part && strrchr(pwd, '/') && strrchr(pwd, '/')[1])
        pwd = strrchr(pwd, '/') + 1;
    text_add_string(out, pwd);
}

static void add_time(struct text *out, const char *format)
{
    time_t now = time(NULL);
    char buffer[32];

    strftime(buffer, sizeof(buffer), format, localtime(&now));
    text_add_string(out, buffer);
}

char *prompt_expand(const char *format)
{
    char *expanded = expand_text(format), number[16];
    struct text out = { 0 };
    struct utsname names;

    for (const char *s = expanded; *s;) {
        if (*s != '%' || !s[1]) {
            text_add_char(&out, *s++);
            continue;
        }
        s += 2;
        switch (s[-1]) {
        case 'n': text_add_string(&out, var_get("USER") ? var_get("USER") : "?"); break;
        case 'm': case 'M': text_add_string(&out, uname(&names) == 0 ? names.nodename : "?"); break;
        case '~': add_directory(&out, true, false); break;
        case 'd': case '/': add_directory(&out, false, false); break;
        case '1': case 'c': add_directory(&out, true, true); s += s[-1] == '1' && *s == '~'; break;
        case '#': text_add_char(&out, geteuid() ? '$' : '#'); break;
        case '?': snprintf(number, sizeof(number), "%d", shell.status);
                  text_add_string(&out, number); break;
        case 'T': add_time(&out, "%H:%M"); break;
        case '*': add_time(&out, "%H:%M:%S"); break;
        case 'F': s = add_colour(&out, s, 30); break;
        case 'K': s = add_colour(&out, s, 40); break;
        case 'f': text_add_string(&out, "\033[39m"); break;
        case 'k': text_add_string(&out, "\033[49m"); break;
        case 'B': text_add_string(&out, "\033[1m"); break;
        case 'b': text_add_string(&out, "\033[22m"); break;
        case 'U': text_add_string(&out, "\033[4m"); break;
        case 'u': text_add_string(&out, "\033[24m"); break;
        case '%': text_add_char(&out, '%'); break;
        default:  text_add(&out, s - 2, 2);
        }
    }
    free(expanded);
    return text_take(&out);
}

/* ------------------------------------------------------------- colours ----- */

/* Whether this would run. The answer is kept, as the same word is asked for at every key. */
static bool is_command(const char *name)
{
    static char *last;
    static bool known;
    char *path;

    if (alias_find(name) || builtin_find(name) || function_find(name))
        return true;
    if (last && !strcmp(last, name))
        return known;
    path = find_program(name);
    known = path || access(name, X_OK) == 0;
    free(path);
    free(last);
    last = xstrdup(name);
    return known;
}

static void put(const char *colour, const char *s, size_t length)
{
    if (!length)
        return;
    fputs(colour, stdout);
    fwrite(s, 1, length, stdout);
    if (*colour)
        fputs("\033[39m", stdout);
}

/* The length of a word, or of what stands between two, from here on. */
static size_t word_end(const char *line, size_t at, size_t length)
{
    for (; at < length && !strchr(" \t;|&()<>", line[at]); at++) {
        if (line[at] == '\\' && at + 1 < length) {
            at++;
        } else if (line[at] == '\'' || line[at] == '"') {
            char quote = line[at++];

            while (at < length && line[at] != quote)
                at += line[at] == '\\' && quote == '"' && at + 1 < length ? 2 : 1;
            if (at >= length)
                return length;
        }
    }
    return at;
}

void put_coloured(const char *line, size_t length)
{
    bool first = true;

    for (size_t i = 0; i < length;) {
        size_t end = word_end(line, i, length);
        char c = line[i], *word;

        if (end == i) {
            first = strchr(";|&(", c) ? true : strchr("<>", c) ? false : first;
            put(c == ' ' || c == '\t' ? "" : "\033[36m", line + i, 1);
            i++;
            continue;
        }
        word = xstrndup(line + i, end - i);
        if (c == '#') {
            end = length;
            put("\033[90m", line + i, end - i);
        } else if (first && is_reserved(word)) {
            put("\033[35m", line + i, end - i);
            first = command_follows(word);
        } else if (first && is_assignment(word)) {
            put("\033[36m", line + i, end - i);
        } else if (first) {
            put(is_command(word) ? "\033[32m" : "\033[31m", line + i, end - i);
            first = false;
        } else {
            put(strpbrk(word, "'\"") ? "\033[33m" : strchr(word, '$') ? "\033[36m" : "",
                line + i, end - i);
        }
        free(word);
        i = end;
    }
}

/* --------------------------------------------------------------- lines ----- */

bool terminal_more(struct source *s, bool first)
{
    struct text line = { 0 };
    struct termios old, raw;
    const char *format = var_get(first ? "PS1" : "PS2");
    enum edit_result result;
    char *prompt;

    if (first)
        jobs_notify();
    prompt = prompt_expand(format ? format : "");
    if (tcgetattr(STDIN_FILENO, &old) < 0) {
        free(prompt);
        return false;
    }
    raw = old;
    cfmakeraw(&raw);
    raw.c_oflag = old.c_oflag;
    tcsetattr(STDIN_FILENO, TCSADRAIN, &raw);
    result = edit_line(prompt, &line);
    tcsetattr(STDIN_FILENO, TCSADRAIN, &old);
    free(prompt);

    if (result == EDIT_LINE) {
        history_add(line.s ? line.s : "");
        text_add_char(&line, '\n');
        source_add(s, line.s, line.length);
    } else if (result == EDIT_CANCELLED) {
        /* Everything that belongs to this command goes away. */
        raise(SIGINT);
        shell.status = 130;
    }
    text_free(&line);
    return result == EDIT_LINE;
}
