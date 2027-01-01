/*
 * sh.c - the shell of Fr OS: how it starts and ends, and its options.
 *
 *     sh [-abcefilmnsuvxC] [-o OPTION] [FILE [ARGUMENT]...]
 *     sh -c COMMANDS [NAME [ARGUMENT]...]
 *
 * It follows POSIX, with what people miss most from zsh and bash. docs/src/userspace/shell.md
 * describes it.
 */
#include <errno.h>
#include <limits.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#include "sh.h"

struct shell shell;

static const struct option {
    char letter;
    const char *name;
    bool *value;
} options[] = {
    { 'a', "allexport", &shell.export_all }, { 'C', "noclobber", &shell.no_clobber },
    { 'e', "errexit", &shell.exit_on_error }, { 'f', "noglob", &shell.no_glob },
    { 'i', NULL, &shell.interactive }, { 'l', NULL, &shell.login },
    { 'm', "monitor", &shell.monitor }, { 'n', "noexec", &shell.no_run },
    { 'u', "nounset", &shell.no_unset }, { 'v', "verbose", &shell.verbose },
    { 'x', "xtrace", &shell.trace }, { 0, "pipefail", &shell.pipe_fail },
};
#define OPTIONS (sizeof(options) / sizeof(*options))

/* ------------------------------------------------------------ messages ----- */

static void print_message(const char *format, va_list arguments)
{
    fflush(stdout);
    fprintf(stderr, "%s: ", shell.name && *shell.name ? shell.name : "sh");
    vfprintf(stderr, format, arguments);
    fputc('\n', stderr);
}

void complain(const char *format, ...)
{
    va_list arguments;

    va_start(arguments, format);
    print_message(format, arguments);
    va_end(arguments);
}

void fail(const char *format, ...)
{
    va_list arguments;

    if (shell.unwind)
        return;
    va_start(arguments, format);
    print_message(format, arguments);
    va_end(arguments);
    shell.status = 1;
    shell.unwind = shell.interactive ? UNWIND_ABORT : UNWIND_EXIT;
}

void shell_exit(int status)
{
    shell.status = status;
    traps_exit();
    fflush(stdout);
    _exit(shell.status);
}

/* ------------------------------------------------------------- options ----- */

char *option_letters(void)
{
    struct text letters = { 0 };

    for (size_t i = 0; i < OPTIONS; i++)
        if (options[i].letter && *options[i].value)
            text_add_char(&letters, options[i].letter);
    return text_take(&letters);
}

static bool set_option(char letter, const char *name, bool value)
{
    for (size_t i = 0; i < OPTIONS; i++) {
        if (name ? !options[i].name || strcmp(options[i].name, name)
                 : options[i].letter != letter)
            continue;
        *options[i].value = value;
        return true;
    }
    if (name)
        complain("%s: there is no such option", name);
    else
        complain("-%c: there is no such option", letter);
    return false;
}

static void print_options(bool as_commands)
{
    for (size_t i = 0; i < OPTIONS; i++) {
        if (!options[i].name)
            continue;
        if (as_commands)
            printf("set %co %s\n", *options[i].value ? '-' : '+', options[i].name);
        else
            printf("%-12s %s\n", options[i].name, *options[i].value ? "on" : "off");
    }
}

int builtin_set(int argc, char **argv)
{
    int i = 1;
    bool new_arguments = false;

    if (argc < 2) {
        vars_print("", 0);
        return 0;
    }
    for (; i < argc && (argv[i][0] == '-' || argv[i][0] == '+') && argv[i][1]; i++) {
        bool on = argv[i][0] == '-';

        if (!strcmp(argv[i], "--")) {
            new_arguments = true;
            i++;
            break;
        }
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o != 'o') {
                if (!strchr("il", *o) ? !set_option(*o, NULL, on) : true)
                    return 2;
            } else if (i + 1 >= argc) {
                print_options(!on);
                return 0;
            } else if (!set_option(0, argv[++i], on)) {
                return 2;
            } else {
                break;
            }
        }
    }
    if (i < argc || new_arguments) {
        list_free(&shell.arguments);
        for (; i < argc; i++)
            list_add(&shell.arguments, xstrdup(argv[i]));
    }
    return 0;
}

/* --------------------------------------------------------------- start ----- */

static void set_default(const char *name, const char *value, bool exported)
{
    if (!var_get(name) && value)
        var_set(name, value);
    if (exported && value)
        var_add_flags(name, VAR_EXPORT);
}

static void set_variables(void)
{
    const struct passwd *user = getpwuid(getuid());
    const char *pwd = var_get("PWD"), *level = var_get("SHLVL");
    char buffer[PATH_MAX], number[24];
    struct stat named, here;

    set_default("PATH", "/bin:/usr/bin", true);
    set_default("HOME", user ? user->pw_dir : "/", true);
    set_default("USER", user ? user->pw_name : "root", true);
    set_default("PS1", "%F{green}%n@%m%f:%F{12}%~%f%# ", false);
    set_default("PS2", "> ", false);
    set_default("PS4", "+ ", false);
    var_set("IFS", " \t\n");
    var_set("OPTIND", "1");
    /* A name with symbolic links in it can stay, if it is right. */
    if (!pwd || *pwd != '/' || stat(pwd, &named) < 0 || stat(".", &here) < 0 ||
        named.st_dev != here.st_dev || named.st_ino != here.st_ino)
        var_set("PWD", getcwd(buffer, sizeof(buffer)) ? buffer : "/");
    var_add_flags("PWD", VAR_EXPORT);
    snprintf(number, sizeof(number), "%d", level ? atoi(level) + 1 : 1);
    var_set("SHLVL", number);
    var_add_flags("SHLVL", VAR_EXPORT);
}

static void run_if_there(const char *word)
{
    char *path = expand_string(word);

    if (access(path, R_OK) == 0)
        run_file(path);
    free(path);
    if (shell.unwind == UNWIND_EXIT)
        shell_exit(shell.status);
    shell.unwind = UNWIND_NONE;
}

/* A line of a script that comes from standard input. It is read a byte at a time, as the rest
 * belongs to the programs that the script runs. */
static bool input_more(struct source *s, bool first)
{
    char c;
    bool any = false;

    (void)first;
    while (read(STDIN_FILENO, &c, 1) == 1) {
        source_add(s, &c, 1);
        any = true;
        if (c == '\n')
            break;
    }
    return any;
}

static int run_input(void)
{
    struct source s = { .line = !shell.interactive, .more = shell.interactive ? terminal_more
                                                                              : input_more };

    run_source(&s);
    source_free(&s);
    return shell.status;
}

int main(int argc, char **argv)
{
    extern char **environ;
    bool commands = false, from_input = false;
    int i = 1;

    /* A program with the set-user-ID bit that runs commands may not know what they do. */
    if (geteuid() != getuid() || getegid() != getgid()) {
        setgid(getgid());
        setuid(getuid());
    }
    shell.pid = getpid();
    shell.login = argc && argv[0][0] == '-';
    shell.name = xstrdup(!argc ? "sh" : argv[0] + shell.login);
    for (; i < argc && (argv[i][0] == '-' || argv[i][0] == '+') && argv[i][1]; i++) {
        bool on = argv[i][0] == '-';

        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'c')
                commands = true;
            else if (*o == 's')
                from_input = true;
            else if (*o == 'o' ? i + 1 >= argc || !set_option(0, argv[++i], on)
                               : !set_option(*o, NULL, on))
                return 2;
            if (*o == 'o')
                break;
        }
    }
    if (commands && i >= argc) {
        complain("-c needs commands");
        return 2;
    }
    from_input |= !commands && i >= argc;
    shell.interactive |= from_input && !commands && isatty(STDIN_FILENO) && isatty(STDERR_FILENO);
    shell.monitor = false;

    vars_init(environ);
    set_variables();
    if (!from_input || commands) {
        const char *first = argv[i++];

        if (!commands || i < argc) {
            free(shell.name);
            shell.name = xstrdup(commands ? argv[i++] : first);
        }
        for (int n = i; n < argc; n++)
            list_add(&shell.arguments, xstrdup(argv[n]));
        traps_init();
        if (shell.login)
            run_if_there("/etc/profile");
        if (commands) {
            run_string(first);
        } else if (run_file(first) < 0) {
            complain("%s", strerror(errno));
            shell_exit(errno == ENOENT ? 127 : 126);
        }
        shell_exit(shell.status);
    }
    for (; i < argc; i++)
        list_add(&shell.arguments, xstrdup(argv[i]));
    traps_init();
    jobs_init();
    if (shell.login) {
        run_if_there("/etc/profile");
        run_if_there("$HOME/.profile");
    }
    if (shell.interactive) {
        run_if_there("${ENV:-$HOME/.shrc}");
        history_init();
    }
    shell_exit(run_input());
}
