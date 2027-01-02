/*
 * stty.c - print or change the settings of the terminal.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <stddef.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static bool all, as_text;

static const struct arg_option options[] = {
    ARG_FLAG('a', "all", &all, "print all settings"),
    ARG_FLAG('g', "save", &as_text, "print them as a word that stty can read again"),
    ARG_END
};

static const struct arg_program program = {
    .name = "stty", .operands = "[setting...]",
    .summary = "Print the settings of the terminal, or change them. A setting is one of those\n"
               "that -a shows, such as -echo or intr ^C, and also sane, raw, cooked, size,\n"
               "rows N and cols N.",
    .options = options, .failure = 1,
};

static const struct {
    const char *name;
    size_t field;
    tcflag_t bit;
    bool sane;
} flags[] = {
#define INPUT   offsetof(struct termios, c_iflag)
#define OUTPUT  offsetof(struct termios, c_oflag)
#define LOCAL   offsetof(struct termios, c_lflag)
    { "brkint", INPUT, BRKINT, false },   { "istrip", INPUT, ISTRIP, false },
    { "inlcr", INPUT, INLCR, false },     { "igncr", INPUT, IGNCR, false },
    { "icrnl", INPUT, ICRNL, true },      { "ixon", INPUT, IXON, true },
    { "ixoff", INPUT, IXOFF, false },     { "ixany", INPUT, IXANY, false },
    { "imaxbel", INPUT, IMAXBEL, true },  { "iutf8", INPUT, IUTF8, true },
    { "opost", OUTPUT, OPOST, true },     { "onlcr", OUTPUT, ONLCR, true },
    { "isig", LOCAL, ISIG, true },        { "icanon", LOCAL, ICANON, true },
    { "iexten", LOCAL, IEXTEN, true },    { "echo", LOCAL, ECHO, true },
    { "echoe", LOCAL, ECHOE, true },      { "echok", LOCAL, ECHOK, true },
    { "echonl", LOCAL, ECHONL, false },   { "noflsh", LOCAL, NOFLSH, false },
    { "tostop", LOCAL, TOSTOP, false },   { "echoctl", LOCAL, ECHOCTL, true },
    { "echoke", LOCAL, ECHOKE, true },
};

static const struct {
    const char *name;
    int index;
    cc_t sane;
} keys[] = {
    { "intr", VINTR, 'C' & 31 },  { "quit", VQUIT, '\\' & 31 }, { "erase", VERASE, 127 },
    { "kill", VKILL, 'U' & 31 },  { "eof", VEOF, 'D' & 31 },    { "eol", VEOL, 0 },
    { "start", VSTART, 'Q' & 31 }, { "stop", VSTOP, 'S' & 31 }, { "susp", VSUSP, 'Z' & 31 },
    { "rprnt", VREPRINT, 'R' & 31 }, { "werase", VWERASE, 'W' & 31 },
    { "lnext", VLNEXT, 'V' & 31 },
};

#define COUNT(array) (sizeof(array) / sizeof(*(array)))

static tcflag_t *field_of(struct termios *t, size_t i)
{
    return (tcflag_t *)((char *)t + flags[i].field);
}

static void print_key(cc_t c)
{
    if (!c)
        fputs("<undef>", stdout);
    else if (c < 32 || c == 127)
        printf("^%c", c ^ 64);
    else
        putchar(c);
}

/* All, or only what is not as usual. */
static void print(struct termios *t)
{
    struct winsize size = { 0 };
    bool any = false;

    ioctl(STDIN_FILENO, TIOCGWINSZ, &size);
    if (all)
        printf("rows %u; columns %u;\n", size.ws_row, size.ws_col);
    for (size_t i = 0; i < COUNT(keys); i++) {
        if (!all && t->c_cc[keys[i].index] == keys[i].sane)
            continue;
        printf("%s%s = ", any ? " " : "", keys[i].name);
        print_key(t->c_cc[keys[i].index]);
        putchar(';');
        any = true;
    }
    if (any)
        putchar('\n');
    any = false;
    for (size_t i = 0; i < COUNT(flags); i++) {
        bool on = *field_of(t, i) & flags[i].bit;

        if (!all && on == flags[i].sane)
            continue;
        if (any)
            putchar(i && flags[i].field != flags[i - 1].field && all ? '\n' : ' ');
        printf("%s%s", on ? "" : "-", flags[i].name);
        any = true;
    }
    if (any)
        putchar('\n');
}

static void make_sane(struct termios *t)
{
    for (size_t i = 0; i < COUNT(flags); i++)
        *field_of(t, i) = (*field_of(t, i) & ~flags[i].bit) | (flags[i].sane ? flags[i].bit : 0);
    for (size_t i = 0; i < COUNT(keys); i++)
        t->c_cc[keys[i].index] = keys[i].sane;
    t->c_cc[VMIN] = 1;
    t->c_cc[VTIME] = 0;
}

/* ^C, undef, or the character itself. */
static cc_t parse_key(const char *text)
{
    if (!strcmp(text, "undef") || !strcmp(text, "^-"))
        return 0;
    if (text[0] == '^' && text[1] && !text[2])
        return text[1] == '?' ? 127 : (cc_t)(toupper((unsigned char)text[1]) & 31);
    if (!text[0] || text[1])
        args_fail(&program, "%s is not a key", text);
    return (cc_t)text[0];
}

/* What -g has printed. */
static bool parse_saved(struct termios *t, const char *text)
{
    unsigned char *bytes = (unsigned char *)t;

    if (strlen(text) != 2 * sizeof(*t) || strspn(text, "0123456789abcdef") != 2 * sizeof(*t))
        return false;
    for (size_t i = 0; i < sizeof(*t); i++) {
        char pair[3] = { text[2 * i], text[2 * i + 1], '\0' };

        bytes[i] = (unsigned char)strtoul(pair, NULL, 16);
    }
    return true;
}

static void set_size(const char *name, const char *text)
{
    struct winsize size;
    long n;

    if (!text || !args_number(text, &n) || n > 65535)
        args_fail(&program, "%s needs a number", name);
    if (ioctl(STDIN_FILENO, TIOCGWINSZ, &size) < 0) {
        cu_perror("stty", "standard input");
        exit(1);
    }
    *(*name == 'r' ? &size.ws_row : &size.ws_col) = (unsigned short)n;
    if (ioctl(STDIN_FILENO, TIOCSWINSZ, &size) < 0) {
        cu_perror("stty", name);
        exit(1);
    }
}

/* Returns how many words it was. */
static int apply(struct termios *t, char **words)
{
    const char *word = words[0];
    bool on = *word != '-';
    struct winsize size;

    for (size_t i = 0; i < COUNT(flags); i++)
        if (!strcmp(word + !on, flags[i].name)) {
            *field_of(t, i) = on ? *field_of(t, i) | flags[i].bit
                                 : *field_of(t, i) & ~flags[i].bit;
            return 1;
        }
    for (size_t i = 0; i < COUNT(keys); i++)
        if (!strcmp(word, keys[i].name)) {
            if (!words[1])
                args_fail(&program, "%s needs a key", word);
            t->c_cc[keys[i].index] = parse_key(words[1]);
            return 2;
        }
    if (!strcmp(word, "sane")) {
        make_sane(t);
    } else if (!strcmp(word, "raw") || !strcmp(word, "-cooked")) {
        cfmakeraw(t);
    } else if (!strcmp(word, "cooked") || !strcmp(word, "-raw")) {
        t->c_iflag |= BRKINT | ICRNL | IXON;
        t->c_oflag |= OPOST;
        t->c_lflag |= ISIG | ICANON;
    } else if (!strcmp(word, "size")) {
        if (ioctl(STDIN_FILENO, TIOCGWINSZ, &size) == 0)
            printf("%u %u\n", size.ws_row, size.ws_col);
    } else if (!strcmp(word, "rows") || !strcmp(word, "cols") || !strcmp(word, "columns")) {
        set_size(word, words[1]);
        return 2;
    } else if (!parse_saved(t, word)) {
        args_fail(&program, "there is no setting %s", word);
    }
    return 1;
}

int main(int argc, char **argv)
{
    bool has_option = argc > 1 && (!strcmp(argv[1], "-a") || !strcmp(argv[1], "-g") ||
                                   !strncmp(argv[1], "--", 2));
    char **words = argv + 1;
    struct termios t, before;

    /* Settings can start with a -, and so only the first word can be an option. */
    if (has_option) {
        args_parse(&program, argc, &argv);
        words = argv;
    }
    if (tcgetattr(STDIN_FILENO, &t) < 0) {
        cu_perror("stty", "standard input");
        return 1;
    }
    if (as_text) {
        for (size_t i = 0; i < sizeof(t); i++)
            printf("%02x", ((unsigned char *)&t)[i]);
        putchar('\n');
    } else if (all || argc == 1) {
        print(&t);
    } else {
        before = t;
        while (*words)
            words += apply(&t, words);
        if (memcmp(&before, &t, sizeof(t)) && tcsetattr(STDIN_FILENO, TCSADRAIN, &t) < 0) {
            cu_perror("stty", "standard input");
            return 1;
        }
    }
    return cu_finish("stty", 0, 1);
}
