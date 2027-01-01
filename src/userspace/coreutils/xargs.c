/*
 * xargs.c - run a command with what comes in as its arguments.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#define MAX_BYTES 100000        /* of arguments for one command */

static long most, most_lines;
static bool zero_ends, skip_empty, show;
static const char *replace;
static int status;

static const struct arg_option options[] = {
    ARG_NUMBER('n', "max-args", &most, "N", "at most N arguments for each command"),
    ARG_NUMBER('L', "max-lines", &most_lines, "N", "the words of N lines for each command"),
    ARG_STRING('I', "replace", &replace, "TEXT",
               "one command for each line, which takes the place of TEXT"),
    ARG_FLAG('0', "null", &zero_ends, "arguments end with a 0, and quotes mean nothing"),
    ARG_FLAG('r', "no-run-if-empty", &skip_empty, "no command if nothing comes in"),
    ARG_FLAG('t', "verbose", &show, "print each command before it runs"),
    ARG_END
};

static const struct arg_program program = {
    .name = "xargs", .operands = "[command [argument...]]",
    .summary = "Run a command with what comes in as its arguments. Without one it is echo.",
    .options = options, .command = true, .failure = 1,
};

struct words {
    char **list;
    size_t count, room, bytes;
};

static void add(struct words *words, char *word)
{
    if (words->count + 1 >= words->room)
        words->list = cu_resize(words->list, (words->room = words->room ? 2 * words->room : 64) *
                                                 sizeof(*words->list));
    words->list[words->count++] = word;
    words->list[words->count] = NULL;
    words->bytes += strlen(word) + 1;
}

/* Run it, and remember in the exit status what went wrong: 123 to 127, as POSIX wants. */
static void run(char **command)
{
    int result;
    pid_t pid;

    if (show) {
        for (char **word = command; *word; word++)
            fprintf(stderr, "%s%s", word == command ? "" : " ", *word);
        fputc('\n', stderr);
    }
    fflush(stdout);
    pid = fork();
    if (pid == 0) {
        /* The command must not read what are the arguments of the next one. */
        int null = open("/dev/null", O_RDONLY);

        if (null > 0)
            dup2(null, STDIN_FILENO);
        execvp(command[0], command);
        cu_perror("xargs", command[0]);
        _exit(errno == ENOENT ? 127 : 126);
    }
    if (pid < 0) {
        cu_perror("xargs", "fork");
        exit(1);
    }
    while (waitpid(pid, &result, 0) < 0 && errno == EINTR)
        ;
    if (WIFSIGNALED(result))
        exit(125);
    if (WEXITSTATUS(result) == 126 || WEXITSTATUS(result) == 127)
        exit(WEXITSTATUS(result));
    if (WEXITSTATUS(result) == 255)
        exit(124);
    if (WEXITSTATUS(result))
        status = 123;
}

/* The next argument, or NULL at the end. `ends_line` is whether it was the last of its line. */
static char *next_word(bool *ends_line)
{
    static char *buf;
    static size_t room;
    size_t length = 0;
    bool any = false;
    int quote = 0, c;

    *ends_line = false;
    while ((c = getchar()) != EOF) {
        if (zero_ends ? c == '\0' : c == '\n' && !quote) {
            *ends_line = true;
            if (any || zero_ends)
                break;
            continue;
        }
        if (!zero_ends && !quote && !replace && isspace(c)) {
            if (any)
                break;
            continue;
        }
        if (replace && !any && isspace(c))
            continue;
        any = true;
        if (!zero_ends && quote ? c == quote : !zero_ends && (c == '"' || c == '\'')) {
            quote = quote ? 0 : c;
            continue;
        }
        if (!zero_ends && !quote && c == '\\' && (c = getchar()) == EOF)
            break;
        if (length + 2 > room)
            buf = cu_resize(buf, room = room ? 2 * room : 128);
        buf[length++] = (char)c;
    }
    if (quote) {
        fprintf(stderr, "xargs: a %c has no end\n", quote);
        exit(1);
    }
    /* Blanks at the end belong to the line, so look whether that is over as well. */
    while (!*ends_line && !zero_ends && (c = getchar()) != EOF) {
        if (c == '\n') {
            *ends_line = true;
        } else if (!isspace(c)) {
            ungetc(c, stdin);
            break;
        }
    }
    if (!any && !(zero_ends && *ends_line))
        return NULL;
    if (!buf)
        buf = cu_allocate(room = 128);
    buf[length] = '\0';
    return cu_copy_string(buf);
}

static char *replace_all(const char *text, const char *with)
{
    size_t length = strlen(replace), used = 0;
    char *out = cu_allocate(1);
    const char *next;

    while (*text) {
        next = length ? strstr(text, replace) : NULL;
        size_t before = next ? (size_t)(next - text) : strlen(text);
        size_t added = next ? strlen(with) : 0;

        out = cu_resize(out, used + before + added + 1);
        memcpy(out + used, text, before);
        memcpy(out + used + before, with, added);
        used += before + added;
        text += before + (next ? length : 0);
    }
    out[used] = '\0';
    return out;
}

static void run_for(char **command, int count, const char *line)
{
    struct words words = { 0 };

    for (int i = 0; i < count; i++)
        add(&words, replace_all(command[i], line));
    run(words.list);
    for (size_t i = 0; i < words.count; i++)
        free(words.list[i]);
    free(words.list);
}

/* The first `own` words are the command itself. */
static void run_and_empty(struct words *words, size_t own)
{
    run(words->list);
    while (words->count > own) {
        words->bytes -= strlen(words->list[--words->count]) + 1;
        free(words->list[words->count]);
    }
    words->list[own] = NULL;
}

int main(int argc, char **argv)
{
    static char *echo[] = { "echo", NULL };
    int count = args_parse(&program, argc, &argv);
    struct words words = { 0 };
    size_t own;
    bool ends_line, ran = false;
    long in_lines = 0;
    char *word;

    if (!count) {
        argv = echo;
        count = 1;
    }
    for (int i = 0; i < count; i++)
        add(&words, argv[i]);
    own = words.count;
    while ((word = next_word(&ends_line)) != NULL) {
        if (replace) {
            run_for(argv, count, word);
            free(word);
            continue;
        }
        if (words.bytes + strlen(word) > MAX_BYTES && words.count > own) {
            run_and_empty(&words, own);
            ran = true;
        }
        add(&words, word);
        in_lines += ends_line;
        if ((most && words.count - own >= (size_t)most) || (most_lines && in_lines >= most_lines)) {
            run_and_empty(&words, own);
            ran = true;
            in_lines = 0;
        }
    }
    if (!replace && (words.count > own || (!ran && !skip_empty)))
        run(words.list);
    return status;
}
