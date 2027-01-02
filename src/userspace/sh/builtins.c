/*
 * builtins.c - the commands that act on the shell itself, and a few that are quicker in here.
 */
#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <termios.h>
#include <unistd.h>
#include "sh.h"

/* ------------------------------------------------- small and simple ------- */

static int run_true(int argc, char **argv)
{
    (void)argc, (void)argv;
    return 0;
}

static int run_false(int argc, char **argv)
{
    (void)argc, (void)argv;
    return 1;
}

static int run_colon(int argc, char **argv)
{
    return run_true(argc, argv);
}

static int run_eval(int argc, char **argv)
{
    struct text text = { 0 };
    int status;

    for (int i = 1; i < argc; i++) {
        if (i > 1)
            text_add_char(&text, ' ');
        text_add_string(&text, argv[i]);
    }
    status = text.s ? run_string(text.s) : 0;
    text_free(&text);
    return status;
}

static int run_dot(int argc, char **argv)
{
    char *path = NULL;
    struct list outer = shell.arguments;
    int status;

    if (argc < 2) {
        complain("%s: usage: %s FILE [ARGUMENT]...", argv[0], argv[0]);
        return 2;
    }
    if (!strchr(argv[1], '/')) {
        const char *search = var_get("PATH");

        while (search && !path) {
            size_t length = strcspn(search, ":");
            struct text full = { 0 };

            text_add(&full, search, length);
            text_add_string(&full, length ? "/" : "./");
            text_add_string(&full, argv[1]);
            if (access(full.s, R_OK) == 0)
                path = text_take(&full);
            text_free(&full);
            search = search[length] ? search + length + 1 : NULL;
        }
    }
    if (argc > 2) {
        shell.arguments = (struct list){ 0 };
        for (int i = 2; i < argc; i++)
            list_add(&shell.arguments, xstrdup(argv[i]));
    }
    status = run_file(path ? path : argv[1]);
    if (argc > 2) {
        list_free(&shell.arguments);
        shell.arguments = outer;
    }
    free(path);
    if (status < 0) {
        fail("%s: %s: %s", argv[0], argv[1], strerror(errno));
        return 1;
    }
    return status;
}

static int run_exec(int argc, char **argv)
{
    char *path;

    if (argc < 2)
        return 0;               /* only the redirections, which stay */
    path = find_program(argv[1]);
    if (!path && !strchr(argv[1], '/')) {
        fail("exec: %s: command not found", argv[1]);
        return 127;
    }
    free(path);
    traps_reset();
    run_program(argv + 1);
}

static int number_argument(int argc, char **argv, int otherwise)
{
    char *end;
    long n;

    if (argc < 2)
        return otherwise;
    n = strtol(argv[1], &end, 10);
    if (*end || end == argv[1]) {
        complain("%s: %s: this is not a number", argv[0], argv[1]);
        return 2;
    }
    return (int)n;
}

static int run_exit(int argc, char **argv)
{
    shell.status = number_argument(argc, argv, shell.status) & 0xFF;
    shell.unwind = UNWIND_EXIT;
    return shell.status;
}

static int run_return(int argc, char **argv)
{
    shell.status = number_argument(argc, argv, shell.status) & 0xFF;
    shell.unwind = UNWIND_RETURN;
    return shell.status;
}

static int leave_loop(int argc, char **argv, enum unwind unwind)
{
    int loops = number_argument(argc, argv, 1);

    if (!shell.loops)
        return 0;
    if (loops < 1) {
        complain("%s: %s: this has to be 1 or more", argv[0], argv[1]);
        return 1;
    }
    shell.unwind = unwind;
    shell.unwind_loops = (unsigned)loops > shell.loops ? shell.loops : (unsigned)loops;
    return 0;
}

static int run_break(int argc, char **argv)
{
    return leave_loop(argc, argv, UNWIND_BREAK);
}

static int run_continue(int argc, char **argv)
{
    return leave_loop(argc, argv, UNWIND_CONTINUE);
}

static int run_shift(int argc, char **argv)
{
    int n = number_argument(argc, argv, 1);
    struct list *l = &shell.arguments;

    if (n < 0 || (size_t)n > l->count) {
        complain("shift: there are only %zu arguments", l->count);
        return 1;
    }
    for (int i = 0; i < n; i++)
        free(l->items[i]);
    if (n) {
        memmove(l->items, l->items + n, (l->count - (size_t)n + 1) * sizeof(*l->items));
        l->count -= (size_t)n;
    }
    return 0;
}

static int run_history(int argc, char **argv)
{
    size_t count = history_count(), wanted = (size_t)number_argument(argc, argv, (int)count);

    for (size_t i = wanted < count ? count - wanted : 0; i < count; i++)
        printf("%5zu  %s\n", i + 1, history_get(i));
    return 0;
}

/* ---------------------------------------------------- the directory ------- */

/* `path` as seen from $PWD, without . and .. in it. */
static char *simplify(const char *base, const char *path)
{
    struct text out = { 0 };

    if (*path != '/')
        text_add_string(&out, base);
    while (*path) {
        size_t length = strcspn(path, "/");

        if (length == 2 && !strncmp(path, "..", 2)) {
            while (out.length && out.s[--out.length] != '/')
                ;
            if (out.s)
                out.s[out.length] = '\0';
        } else if (length && !(length == 1 && *path == '.')) {
            if (!out.length || out.s[out.length - 1] != '/')
                text_add_char(&out, '/');
            text_add(&out, path, length);
        }
        path += length + (path[length] == '/');
    }
    if (!out.length)
        text_add_char(&out, '/');
    return text_take(&out);
}

static int run_cd(int argc, char **argv)
{
    bool physical = false, show = false;
    const char *target, *pwd = var_get("PWD");
    char *path, buffer[PATH_MAX];
    int i = 1;

    for (; i < argc && argv[i][0] == '-' && argv[i][1] && strcmp(argv[i], "--"); i++)
        physical = strchr(argv[i], 'P') != NULL;
    i += i < argc && !strcmp(argv[i], "--");
    target = i < argc ? argv[i] : var_get("HOME");
    if (target && !strcmp(target, "-")) {
        target = var_get("OLDPWD");
        show = true;
    }
    if (!target) {
        complain("cd: %s is not set", show ? "OLDPWD" : "HOME");
        return 1;
    }
    path = simplify(pwd && *pwd == '/' ? pwd : "/", target);
    if (chdir(physical ? target : path) < 0 && chdir(target) < 0) {
        complain("cd: %s: %s", target, strerror(errno));
        free(path);
        return 1;
    }
    if (physical && getcwd(buffer, sizeof(buffer))) {
        free(path);
        path = xstrdup(buffer);
    }
    if (pwd)
        var_set("OLDPWD", pwd);
    var_set("PWD", path);
    if (show)
        puts(path);
    free(path);
    return 0;
}

static int run_pwd(int argc, char **argv)
{
    const char *pwd = var_get("PWD");
    char buffer[PATH_MAX];

    if (argc > 1 && !strcmp(argv[1], "-P"))
        pwd = getcwd(buffer, sizeof(buffer));
    if (!pwd) {
        complain("pwd: %s", strerror(errno));
        return 1;
    }
    puts(pwd);
    return 0;
}

/* -------------------------------------------------------- variables ------- */

static int print_functions(void)
{
    for (const struct function *f = functions(); f; f = f->next)
        printf("%s ()\n", f->name);
    return 0;
}

/* export and readonly */
static int add_flags(int argc, char **argv, unsigned flags)
{
    int i = 1, result = 0;
    bool remove = false;

    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++)
        remove |= strchr(argv[i], 'n') != NULL;
    if (i >= argc) {
        char prefix[16];

        snprintf(prefix, sizeof(prefix), "%s ", argv[0]);
        vars_print(prefix, flags);
        return 0;
    }
    for (; i < argc && !shell.unwind; i++) {
        size_t length = name_length(argv[i]);
        char *name = xstrndup(argv[i], length);

        if (!length || (argv[i][length] && !is_assignment(argv[i]))) {
            complain("%s: %s: this is no name for a variable", argv[0], argv[i]);
            result = 1;
        } else if (!argv[i][length] || var_assign(argv[i])) {
            if (remove)
                var_remove_flags(name, flags);
            else
                var_add_flags(name, flags);
        }
        free(name);
    }
    return result;
}

static int run_export(int argc, char **argv)
{
    return add_flags(argc, argv, VAR_EXPORT);
}

static int run_readonly(int argc, char **argv)
{
    return add_flags(argc, argv, VAR_READONLY);
}

static int run_local(int argc, char **argv)
{
    if (!shell.calls) {
        complain("local: this only works in a function");
        return 1;
    }
    for (int i = 1; i < argc && !shell.unwind; i++) {
        size_t length = name_length(argv[i]);
        char *name = xstrndup(argv[i], length);

        if (!length || (argv[i][length] && !is_assignment(argv[i]))) {
            complain("local: %s: this is no name for a variable", argv[i]);
            free(name);
            return 1;
        }
        scope_save(name);
        if (argv[i][length])
            var_assign(argv[i]);
        else
            var_unset(name);
        free(name);
    }
    return 0;
}

static int run_unset(int argc, char **argv)
{
    bool function = false;

    for (int i = 1; i < argc && !shell.unwind; i++) {
        if (!strcmp(argv[i], "-f") || !strcmp(argv[i], "-v"))
            function = argv[i][1] == 'f';
        else if (function)
            function_unset(argv[i]);
        else
            var_unset(argv[i]);
    }
    return 0;
}

static int run_alias(int argc, char **argv)
{
    int result = 0;

    for (const struct alias *a = argc < 2 ? aliases() : NULL; a; a = a->next) {
        struct text value = { 0 };

        quote(&value, a->value);
        printf("%s=%s\n", a->name, value.s);
        text_free(&value);
    }
    for (int i = 1; i < argc; i++) {
        char *equals = strchr(argv[i], '=');
        const struct alias *a;

        if (equals && equals > argv[i]) {
            *equals = '\0';
            alias_set(argv[i], equals + 1);
            *equals = '=';
        } else if ((a = alias_find(argv[i])) != NULL) {
            struct text value = { 0 };

            quote(&value, a->value);
            printf("%s=%s\n", a->name, value.s);
            text_free(&value);
        } else {
            complain("alias: %s: there is no such alias", argv[i]);
            result = 1;
        }
    }
    return result;
}

static int run_unalias(int argc, char **argv)
{
    int result = 0;

    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-a")) {
            while (aliases())
                alias_unset(aliases()->name);
        } else if (!alias_unset(argv[i])) {
            complain("unalias: %s: there is no such alias", argv[i]);
            result = 1;
        }
    }
    return result;
}

/* ------------------------------------------------------------- input ------ */

/* Read a line, a byte at a time, as the rest belongs to what reads next. Characters that a
 * backslash quotes get a 1 in `quoted`. Returns the status. */
static int read_line(struct text *line, struct text *quoted, bool raw, long limit)
{
    bool escaped = false;
    char c;

    while (limit < 0 || (long)line->length < limit) {
        ssize_t n = read(STDIN_FILENO, &c, 1);

        if (n < 0 && errno == EINTR) {
            traps_run();
            if (interrupted())
                return 130;
            continue;
        }
        if (n <= 0)
            return 1;
        if (escaped) {
            escaped = false;
            if (c == '\n')
                continue;
            text_add_char(quoted, 1);
            text_add_char(line, c);
        } else if (c == '\\' && !raw) {
            escaped = true;
        } else if (c == '\n') {
            return 0;
        } else if (c) {
            text_add_char(quoted, 2);
            text_add_char(line, c);
        }
    }
    return 0;
}

/* Give the words of a line to variables. The last one gets all that is left. */
static void assign_words(char **names, int count, const struct text *line,
                         const struct text *quoted)
{
    const char *ifs = var_get("IFS"), *s = line->s ? line->s : "";
    const char *q = quoted->s ? quoted->s : "";
    size_t i = 0, end = line->length;

    if (!ifs)
        ifs = " \t\n";
#define IS_SPACE(n) (q[n] == 2 && strchr(ifs, s[n]) && strchr(" \t\n", s[n]))
#define IS_BREAK(n) (q[n] == 2 && strchr(ifs, s[n]))
    while (i < end && IS_SPACE(i))
        i++;
    while (end > i && IS_SPACE(end - 1))
        end--;
    for (int n = 0; n < count && !shell.unwind; n++) {
        size_t start = i, stop = end;
        char *word;

        if (n + 1 < count) {
            while (i < end && !IS_BREAK(i))
                i++;
            stop = i;
            while (i < end && IS_SPACE(i))
                i++;
            if (i < end && i >= stop && !IS_SPACE(i) && IS_BREAK(i)) {
                i++;
                while (i < end && IS_SPACE(i))
                    i++;
            }
        }
        word = xstrndup(s + start, stop - start);
        var_set(names[n], word);
        free(word);
    }
#undef IS_SPACE
#undef IS_BREAK
}

static int run_read(int argc, char **argv)
{
    static char *reply[] = { (char *)"REPLY" };
    struct text line = { 0 }, quoted = { 0 };
    const char *prompt = NULL;
    bool raw = false, silent = false, is_terminal = isatty(STDIN_FILENO);
    long limit = -1;
    struct termios old, modes;
    int i = 1, status;

    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'r') {
                raw = true;
            } else if (*o == 's') {
                silent = true;
            } else if (*o == 'p' || *o == 'n') {
                const char *value = o[1] ? o + 1 : i + 1 < argc ? argv[++i] : "";

                if (*o == 'p')
                    prompt = value;
                else
                    limit = atol(value);
                break;
            } else {
                complain("read: -%c: there is no such option", *o);
                return 2;
            }
        }
    }
    for (int n = i; n < argc; n++) {
        if (!name_length(argv[n]) || argv[n][name_length(argv[n])]) {
            complain("read: %s: this is no name for a variable", argv[n]);
            return 2;
        }
    }
    if (prompt && is_terminal)
        fputs(prompt, stderr);
    is_terminal = is_terminal && (silent || limit >= 0) && tcgetattr(STDIN_FILENO, &old) == 0;
    if (is_terminal) {
        modes = old;
        if (silent)
            modes.c_lflag &= ~(tcflag_t)ECHO;
        if (limit >= 0)
            modes.c_lflag &= ~(tcflag_t)ICANON;
        tcsetattr(STDIN_FILENO, TCSANOW, &modes);
    }
    status = read_line(&line, &quoted, raw, limit);
    if (is_terminal)
        tcsetattr(STDIN_FILENO, TCSANOW, &old);
    if (i < argc)
        assign_words(argv + i, argc - i, &line, &quoted);
    else
        var_set(*reply, line.s ? line.s : "");
    text_free(&line);
    text_free(&quoted);
    return status;
}

static int run_getopts(int argc, char **argv)
{
    static int within;          /* an argument with several letters */
    static long last_index;
    char **arguments = argc > 3 ? argv + 3 : shell.arguments.items;
    size_t count = argc > 3 ? (size_t)argc - 3 : shell.arguments.count;
    const char *stored = var_get("OPTIND"), *word, *found;
    long index = stored ? atol(stored) : 1;
    char letter[2] = { 0 }, number[24];
    bool quiet;
    int status = 0;

    if (argc < 3) {
        complain("getopts: usage: getopts LETTERS NAME [ARGUMENT]...");
        return 2;
    }
    quiet = *argv[1] == ':';
    if (index < 1)
        index = 1;
    if (index != last_index)    /* the script starts anew */
        within = 0;
    word = (size_t)index <= count ? arguments[index - 1] : NULL;
    var_unset("OPTARG");
    if (!within && (!word || word[0] != '-' || !word[1] || !strcmp(word, "--"))) {
        index += word && !strcmp(word, "--");
        var_set(argv[2], "?");
        status = 1;
        goto out;
    }
    if (!within)
        within = 1;
    letter[0] = word[within++];
    found = letter[0] != ':' ? strchr(argv[1], letter[0]) : NULL;
    if (found && found[1] == ':') {
        const char *value = word[within] ? word + within
                                         : (size_t)index < count ? arguments[index++] : NULL;

        index++;
        within = 0;
        if (value) {
            var_set("OPTARG", value);
        } else {
            if (quiet)
                var_set("OPTARG", letter);
            else
                complain("-%s needs an argument", letter);
            letter[0] = quiet ? ':' : '?';
        }
    } else {
        if (!word[within]) {
            index++;
            within = 0;
        }
        if (!found) {
            if (quiet)
                var_set("OPTARG", letter);
            else
                complain("-%s: there is no such option", letter);
            letter[0] = '?';
        }
    }
    var_set(argv[2], letter);
out:
    last_index = index;
    snprintf(number, sizeof(number), "%ld", index);
    var_set("OPTIND", number);
    return status;
}

/* ------------------------------------------------------------ output ------ */

/* Write one escape of echo -e or printf. Returns what comes after it, or NULL after \c. */
static const char *put_escape(const char *s, bool octal_has_zero)
{
    static const char from[] = "abefnrtv\\", to[] = "\a\b\033\f\n\r\t\v\\";
    const char *known = *s ? strchr(from, *s) : NULL;
    int value = 0, digits = 0;

    if (known) {
        putchar(to[known - from]);
        return s + 1;
    }
    if (*s == 'c')
        return NULL;
    if (*s == 'x' && isxdigit((unsigned char)s[1])) {
        for (s++; digits < 2 && isxdigit((unsigned char)*s); digits++, s++)
            value = value * 16 + (isdigit((unsigned char)*s) ? *s - '0' : (*s | 0x20) - 'a' + 10);
        putchar(value);
        return s;
    }
    if (*s >= '0' && *s <= '7') {
        if (octal_has_zero && *s == '0')
            s++;
        for (; digits < 3 && *s >= '0' && *s <= '7'; digits++, s++)
            value = value * 8 + *s - '0';
        putchar(value);
        return s;
    }
    putchar('\\');
    return s;
}

static bool put_escapes(const char *s)
{
    while (s && *s) {
        if (*s == '\\' && s[1])
            s = put_escape(s + 1, true);
        else
            putchar(*s++);
    }
    return s != NULL;
}

static int run_echo(int argc, char **argv)
{
    bool newline = true, escapes = false;
    int i = 1;

    for (; i < argc && argv[i][0] == '-' && argv[i][1] &&
           !argv[i][1 + strspn(argv[i] + 1, "neE")]; i++) {
        for (const char *o = argv[i] + 1; *o; o++) {
            if (*o == 'n')
                newline = false;
            else
                escapes = *o == 'e';
        }
    }
    for (int first = i; i < argc; i++) {
        if (i > first)
            putchar(' ');
        if (!escapes)
            fputs(argv[i], stdout);
        else if (!put_escapes(argv[i]))
            return 0;
    }
    if (newline)
        putchar('\n');
    return 0;
}

/* The value of a number for printf, which can be 'c for a character. */
static long long print_number(const char *s, int *result)
{
    char *end;
    long long n;

    if (*s == '\'' || *s == '"')
        return (unsigned char)s[1];
    n = *s == '-' ? strtoll(s, &end, 0) : (long long)strtoull(s, &end, 0);
    if (*end) {
        complain("printf: %s: this is not a number", s);
        *result = 1;
    }
    return n;
}

/* One conversion of a format, from after the %. Returns what comes after it, or NULL if the
 * output ends here. */
static const char *put_conversion(const char *s, char ***arguments, int *result)
{
    char format[64] = "%";
    size_t length = 1;
    const char *argument;

    for (; *s && strchr("-+ #0123456789.*", *s); s++) {
        if (*s == '*') {
            int n = **arguments ? (int)print_number(*(*arguments)++, result) : 0;

            length += (size_t)snprintf(format + length, sizeof(format) - length, "%d", n);
        } else {
            format[length++] = *s;
        }
        if (length > sizeof(format) - 8)
            break;
    }
    if (!*s) {
        complain("printf: the format ends with a %%");
        *result = 1;
        return s;
    }
    argument = **arguments ? *(*arguments)++ : NULL;
    switch (*s) {
    case 'd': case 'i': case 'o': case 'u': case 'x': case 'X':
        snprintf(format + length, sizeof(format) - length, "ll%c", *s);
        printf(format, argument ? print_number(argument, result) : 0);
        break;
    case 'c':
        strcpy(format + length, "c");
        if (argument && *argument)
            printf(format, *argument);
        break;
    case 's':
        strcpy(format + length, "s");
        printf(format, argument ? argument : "");
        break;
    case 'b':
        if (argument && !put_escapes(argument))
            return NULL;
        break;
    case 'q': {
        struct text quoted = { 0 };

        quote(&quoted, argument ? argument : "");
        fputs(quoted.s, stdout);
        text_free(&quoted);
        break;
    }
    default:
        complain("printf: %%%c: there is no such conversion", *s);
        *result = 1;
        return NULL;
    }
    return s + 1;
}

static int run_printf(int argc, char **argv)
{
    int first = argc > 1 && !strcmp(argv[1], "--") ? 2 : 1, result = 0;
    char **arguments = argv + first + 1, **before;

    if (first >= argc) {
        complain("printf: usage: printf FORMAT [ARGUMENT]...");
        return 2;
    }
    do {                        /* again, as long as there are arguments */
        const char *s = argv[first];

        before = arguments;
        while (*s) {
            if (*s == '%' && s[1] == '%') {
                putchar('%');
                s += 2;
            } else if (*s == '%') {
                s = put_conversion(s + 1, &arguments, &result);
            } else if (*s == '\\' && s[1]) {
                s = put_escape(s + 1, false);
            } else {
                putchar(*s++);
            }
            if (!s)
                return result;
        }
    } while (*arguments && arguments != before);
    return result;
}

/* ---------------------------------------------------------- commands ------ */

/* Say what a command is. Returns whether there is one. */
static bool describe(const char *name, bool briefly)
{
    const struct alias *a = alias_find(name);
    const char *kind = NULL;
    char *path;

    if (a) {
        struct text value = { 0 };

        quote(&value, a->value);
        printf(briefly ? "alias %s=%s\n" : "%s is an alias for %s\n", name, value.s);
        text_free(&value);
        return true;
    }
    if (is_reserved(name))
        kind = "a word of the shell";
    else if (builtin_find(name) && builtin_find(name)->special)
        kind = "a special builtin";
    else if (function_find(name))
        kind = "a function";
    else if (builtin_find(name))
        kind = "a builtin";
    if (kind) {
        if (briefly)
            puts(name);
        else
            printf("%s is %s\n", name, kind);
        return true;
    }
    path = find_program(name);
    if (!path)
        return false;
    if (briefly)
        puts(path);
    else
        printf("%s is %s\n", name, path);
    free(path);
    return true;
}

/* One of the parts of "u=rwx,g=rx,o=": what each of them may do, which is the opposite of the
 * mask. Returns what follows, or NULL. */
static const char *change_allowed(const char *s, mode_t *allowed)
{
    mode_t who = 0, bits = 0;
    char operator;

    for (; *s && strchr("ugoa", *s); s++)
        who |= *s == 'u' ? 0700 : *s == 'g' ? 0070 : *s == 'o' ? 0007 : 0777;
    if (!who)
        who = 0777;
    operator = *s++;
    if (!operator || !strchr("+-=", operator))
        return NULL;
    for (; *s && strchr("rwx", *s); s++)
        bits |= *s == 'r' ? 0444 : *s == 'w' ? 0222 : 0111;
    bits &= who;
    if (operator == '=')
        *allowed &= ~who;
    *allowed = operator == '-' ? *allowed & ~bits : *allowed | bits;
    return !*s || (*s == ',' && s[1]) ? s + (*s == ',') : NULL;
}

static void print_allowed(mode_t allowed)
{
    for (int i = 0; i < 3; i++) {
        unsigned bits = allowed >> (6 - 3 * i) & 7;

        printf("%s%c=%s%s%s", i ? "," : "", "ugo"[i], bits & 4 ? "r" : "", bits & 2 ? "w" : "",
               bits & 1 ? "x" : "");
    }
    putchar('\n');
}

static void print_time(const struct timeval *tv, char end)
{
    printf("%ldm%ld.%03lds%c", (long)tv->tv_sec / 60, (long)tv->tv_sec % 60,
           (long)tv->tv_usec / 1000, end);
}

/* The time in programs and in the kernel, of the shell and of what it has run. */
static int run_times(int argc, char **argv)
{
    static const int who[] = { RUSAGE_SELF, RUSAGE_CHILDREN };

    (void)argc, (void)argv;
    for (int i = 0; i < 2; i++) {
        struct rusage usage = { 0 };

        getrusage(who[i], &usage);
        print_time(&usage.ru_utime, ' ');
        print_time(&usage.ru_stime, '\n');
    }
    return 0;
}

static int run_umask(int argc, char **argv)
{
    bool letters = argc > 1 && !strcmp(argv[1], "-S");
    const char *s = argv[1 + letters];
    mode_t mask = umask(0), allowed = ~mask & 0777;
    char *end;

    umask(mask);
    if (1 + letters >= argc) {
        if (letters)
            print_allowed(allowed);
        else
            printf("%04o\n", mask);
        return 0;
    }
    if (isdigit((unsigned char)*s)) {
        unsigned long number = strtoul(s, &end, 8);

        s = *end || number > 0777 ? NULL : end;
        allowed = ~(mode_t)number & 0777;
    } else {
        do
            s = change_allowed(s, &allowed);
        while (s && *s);
    }
    if (!s) {
        complain("umask: %s: this is not a mode", argv[1 + letters]);
        return 1;
    }
    umask(~allowed & 0777);
    return 0;
}

static int run_type(int argc, char **argv)
{
    int result = 0;

    for (int i = 1; i < argc; i++) {
        if (describe(argv[i], false))
            continue;
        complain("type: %s: not found", argv[i]);
        result = 1;
    }
    return result;
}

static int run_command_builtin(int argc, char **argv)
{
    char option = '\0';
    int i = 1, result = 0;

    for (; i < argc && argv[i][0] == '-' && argv[i][1]; i++) {
        if (!strcmp(argv[i], "--")) {
            i++;
            break;
        }
        option = argv[i][1];
    }
    if (i >= argc)
        return 0;
    if (option != 'v' && option != 'V')
        return run_command(argc - i, argv + i);
    for (; i < argc; i++) {
        if (describe(argv[i], option == 'v'))
            continue;
        if (option == 'V')
            complain("%s: not found", argv[i]);
        result = 1;
    }
    return result;
}

/* ------------------------------------------------------------------------- */

static int run_functions(int argc, char **argv)
{
    (void)argc, (void)argv;
    return print_functions();
}

/* In the order of their names. */
static const struct builtin list[] = {
    { ".", run_dot, true },
    { ":", run_colon, true },
    { "[", test_arguments, false },
    { "alias", run_alias, false },
    { "bg", builtin_bg, false },
    { "break", run_break, true },
    { "cd", run_cd, false },
    { "command", run_command_builtin, false },
    { "continue", run_continue, true },
    { "echo", run_echo, false },
    { "eval", run_eval, true },
    { "exec", run_exec, true },
    { "exit", run_exit, true },
    { "export", run_export, true },
    { "false", run_false, false },
    { "fg", builtin_fg, false },
    { "functions", run_functions, false },
    { "getopts", run_getopts, false },
    { "history", run_history, false },
    { "jobs", builtin_jobs, false },
    { "kill", builtin_kill, false },
    { "local", run_local, false },
    { "printf", run_printf, false },
    { "pwd", run_pwd, false },
    { "read", run_read, false },
    { "readonly", run_readonly, true },
    { "return", run_return, true },
    { "set", builtin_set, true },
    { "shift", run_shift, true },
    { "source", run_dot, false },
    { "test", test_arguments, false },
    { "times", run_times, true },
    { "trap", builtin_trap, true },
    { "true", run_true, false },
    { "type", run_type, false },
    { "ulimit", builtin_ulimit, false },
    { "umask", run_umask, false },
    { "unalias", run_unalias, false },
    { "unset", run_unset, true },
    { "wait", builtin_wait, false },
};

static int compare(const void *name, const void *builtin)
{
    return strcmp(name, ((const struct builtin *)builtin)->name);
}

const struct builtin *builtin_find(const char *name)
{
    return bsearch(name, list, sizeof(list) / sizeof(*list), sizeof(*list), compare);
}

const struct builtin *builtins(size_t *count)
{
    *count = sizeof(list) / sizeof(*list);
    return list;
}
