/*
 * less.c - look at a text, one screen at a time.
 *
 * document.c reads it, line.c says what a line looks like, view.c knows what is on the screen, and
 * terminal.c draws it and reads the keys. This is the rest: options and what each key does.
 */
#include "document.h"
#include "line.h"
#include "terminal.h"
#include "view.h"
#include <args.h>
#include <ctype.h>
#include <errno.h>
#include <locale.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define INPUT_MAX   256
#define FOLLOW_TIME 200         /* how often to look if a file has become longer, in ms */
#define NO_NUMBER   (-1L)

static bool numbers, chop, colors, ignore_case, always_ignore_case, long_prompt;
static bool quit_if_short, quit_at_end, no_alternate, quit_on_interrupt, accepted;
static long tab = 8;
static const char *first_pattern;

static const struct arg_option options[] = {
    ARG_FLAG('N', "LINE-NUMBERS", &numbers, "show the number of each line"),
    ARG_FLAG('S', "chop-long-lines", &chop, "one row for each line. The arrows show the rest"),
    ARG_FLAG('R', "RAW-CONTROL-CHARS", &colors, "show colours, and not their sequences"),
    ARG_FLAG('r', "raw-control-chars", &colors, "the same"),
    ARG_FLAG('i', "ignore-case", &ignore_case, "find capitals too, if the pattern has none"),
    ARG_FLAG('I', "IGNORE-CASE", &always_ignore_case, "capitals never matter"),
    ARG_FLAG('M', "LONG-PROMPT", &long_prompt, "say which lines are on the screen"),
    ARG_FLAG('m', "long-prompt", &long_prompt, "the same"),
    ARG_STRING('p', "pattern", &first_pattern, "PATTERN", "start at the first match"),
    ARG_NUMBER('x', "tabs", &tab, "COLUMNS", "how far tabs are apart"),
    ARG_FLAG('F', "quit-if-one-screen", &quit_if_short, "only print what fits on the screen"),
    ARG_FLAG('E', "QUIT-AT-EOF", &quit_at_end, "end when going on behind the end"),
    ARG_FLAG('e', "quit-at-eof", &quit_at_end, "the same"),
    ARG_FLAG('X', "no-init", &no_alternate, "leave the text on the screen at the end"),
    ARG_FLAG('K', "quit-on-intr", &quit_on_interrupt, "end with ^C"),
    /* What scripts and the variable LESS often have. */
    ARG_FLAG('n', "line-numbers", &accepted, "does nothing"),
    ARG_FLAG('f', "force", &accepted, "does nothing"),
    ARG_FLAG('q', "quiet", &accepted, "does nothing"),
    ARG_END
};

static const struct arg_program program = {
    .name = "less", .operands = "[+command] [file...]",
    .summary = "Look at files, or at what another program prints. The key h lists the keys.",
    .options = options, .failure = 1,
};

static const char help[] =
    "  Keys of less\n"
    "\n"
    "  A number in front of a key, marked N here, says how often or where.\n"
    "\n"
    "  q  Q                        Leave, also this text\n"
    "  h  H                        This text\n"
    "\n"
    "  Down  Enter  j  e           Down a line, or N\n"
    "  Up  k  y                    Up a line, or N\n"
    "  PageDown  Space  f          Down a screen, or N lines\n"
    "  PageUp  b                   Up a screen, or N lines\n"
    "  d  u                        Down and up half a screen, or N lines\n"
    "  Right  Left                 Half a screen to the side, or N columns\n"
    "  Home  g  <                  To the start, or to line N\n"
    "  End  G  >                   To the end, or to line N\n"
    "  p  %                        To N percent of the text\n"
    "  F                           To the end, and wait for more, until a key is pressed\n"
    "\n"
    "  /PATTERN  ?PATTERN          Find the next or the previous match. !PATTERN finds lines\n"
    "                              without one, and no pattern means the last one\n"
    "  n  N                        Find it again, or in the other direction\n"
    "  &PATTERN                    Show only lines with a match, and without a pattern all\n"
    "  Escape u                    Do not mark matches, or do it again\n"
    "\n"
    "  mX  'X                      Remember this place with the letter X, and go there\n"
    "  ''                          Where you were before the last jump\n"
    "\n"
    "  :n  :p  :x                  The next, the previous and the first file\n"
    "  :e NAME                     Another file\n"
    "  =  :f  ^G                   Which file and which lines these are\n"
    "  -N  -S  -R  -i  -I  -M      Change an option. less --help says what they are\n"
    "  r  ^L                       Draw the screen again\n"
    "  ^Z                          Stop. fg goes on\n";

static char **names;            /* the files, and a view for each that was opened */
static struct view **views;
static int file_count, current;

static struct pattern found;    /* what was searched for */
static char found_text[INPUT_MAX];
static bool found_backward, hide_marks;
static char message[INPUT_MAX];
static bool quit;

/* -------------------------------------------------------------- files ------ */

static struct view *view_of(struct document *document)
{
    struct view *v = allocate(sizeof(*v));

    v->doc = document;
    return v;
}

static void apply_options(struct view *v)
{
    bool cut = chop || v->style.left;

    if (v->style.cut != cut)
        v->top.row = 0;
    v->style.cut = cut;
    v->style.colors = colors;
    v->style.tab = tab ? (int)tab : 1;
    v->numbers = numbers;
    view_measure(v);
}

/* Go to another file. Returns false, and sets the message, if it cannot be read. */
static bool open_file(int number)
{
    struct document *document;

    if (!views[number]) {
        document = document_open(names[number]);
        if (!document) {
            snprintf(message, sizeof(message), "%s: %s", names[number], strerror(errno));
            return false;
        }
        views[number] = view_of(document);
    }
    current = number;
    return true;
}

static void add_file(char *name)
{
    names = resize(names, (size_t)(file_count + 1) * sizeof(*names));
    views = resize(views, (size_t)(file_count + 1) * sizeof(*views));
    names[file_count] = name;
    views[file_count++] = NULL;
}

static void remove_file(int number)
{
    memmove(&names[number], &names[number + 1],
            (size_t)(file_count - number - 1) * sizeof(*names));
    memmove(&views[number], &views[number + 1],
            (size_t)(file_count - number - 1) * sizeof(*views));
    file_count--;
}

static void change_file(int number)
{
    if (number < 0 || number >= file_count)
        snprintf(message, sizeof(message), "There is no %s file",
                 number < 0 ? "previous" : "next");
    else
        open_file(number);
}

/* ----------------------------------------------------------- last row ----- */

static void describe(const struct view *v, char *text, size_t size)
{
    size_t bottom = v->last_line + 1 < v->doc->count ? v->doc->starts[v->last_line + 1]
                                                     : v->doc->length;
    int n = snprintf(text, size, "%s", v->doc->name);

    if (v->doc->count)
        n += snprintf(text + n, size - (size_t)n, " lines %ld-%ld", v->first_line + 1,
                      v->last_line + 1);
    if (v->doc->ended && v->doc->length)
        snprintf(text + n, size - (size_t)n, "/%ld %d%%", v->doc->count,
                 (int)(100.0 * (double)bottom / (double)v->doc->length));
}

static void set_prompt(const struct view *v, const char *keys_so_far, bool is_first)
{
    char text[2 * INPUT_MAX], name[INPUT_MAX] = "";
    const char *end = v->at_end ? " (END)" : "";

    if (*keys_so_far) {
        terminal_set_row(terminal_rows() - 1, keys_so_far);
        return;
    }
    if (*message)
        snprintf(name, sizeof(name), "%s", message);
    else if (long_prompt)
        describe(v, name, sizeof(name));
    else if (is_first && file_count > 1)
        snprintf(name, sizeof(name), "%.200s (file %d of %d)", v->doc->name, current + 1,
                 file_count);
    else if (is_first)
        snprintf(name, sizeof(name), "%.200s", v->doc->name);
    else if (!v->at_end)
        snprintf(name, sizeof(name), ":");
    /* It must not be wider than the screen. Names can have other characters, but rarely do. */
    snprintf(text, sizeof(text), "%s%.*s%s" PLAIN, strcmp(name, ":") ? REVERSE : "",
             terminal_columns() - 8 > 0 ? terminal_columns() - 8 : 1, name,
             *message ? "" : *name ? end : end + (*end != '\0'));
    terminal_set_row(terminal_rows() - 1, text);
}

/* ------------------------------------------------------------- finding ----- */

static bool has_capitals(const char *text)
{
    while (*text && !isupper((unsigned char)*text))
        text++;
    return *text != '\0';
}

static bool use_pattern(struct pattern *pattern, const char *text)
{
    const char *error = pattern_set(pattern, text, always_ignore_case ||
                                                   (ignore_case && !has_capitals(text)));

    if (error)
        snprintf(message, sizeof(message), "%s", error);
    return !error;
}

static void search(struct view *v, bool backward, bool again, long times)
{
    long line = v->top.line + (backward ? -1 : again);

    if (!found.set) {
        snprintf(message, sizeof(message), "There is no pattern yet");
        return;
    }
    hide_marks = false;
    while (times-- > 0) {
        switch (view_search(v, &found, line, backward)) {
        case SEARCH_NOT_FOUND: snprintf(message, sizeof(message), "Pattern not found"); return;
        case SEARCH_STOPPED:   snprintf(message, sizeof(message), "Stopped"); return;
        }
        line = v->top.line + (backward ? -1 : 1);
    }
}

static void ask_pattern(struct view *v, char key, long times)
{
    const char prompt[] = { key, '\0' };
    char text[INPUT_MAX] = "";

    if (!terminal_ask(prompt, text, sizeof(text), found_text))
        return;
    if (key == '&') {
        if (!*text)
            pattern_clear(&v->filter);
        else
            use_pattern(&v->filter, text);
        v->top.row = 0;
        return;
    }
    if (*text) {
        if (!use_pattern(&found, text))
            return;
        memcpy(found_text, text, sizeof(found_text));
    }
    found_backward = key == '?';
    search(v, found_backward, !*text, times);
}

/* -------------------------------------------------------------- keys ------- */

static void follow(struct view *v)
{
    for (;;) {
        int key;

        view_to_end(v, false);
        view_draw(v, &found);
        terminal_set_row(terminal_rows() - 1,
                         REVERSE "Waiting for more. Press a key to stop" PLAIN);
        terminal_draw();
        key = terminal_key(v->doc->ended ? -1 : v->doc->fd, FOLLOW_TIME);
        if (terminal_interrupted() || (key != KEY_NONE && key != KEY_INPUT))
            return;
        if (key == KEY_INPUT)
            document_read(v->doc);
        else if (v->doc->fd >= 0)
            v->doc->ended = false;      /* look again: a file can become longer */
        apply_options(v);
    }
}

static void toggle_option(void)
{
    static const struct {
        char letter;
        bool *value;
        const char *what;
    } toggles[] = {
        { 'N', &numbers, "Line numbers" }, { 'S', &chop, "Cutting long lines" },
        { 'R', &colors, "Colours" }, { 'i', &ignore_case, "Ignoring capitals, if there are none," },
        { 'I', &always_ignore_case, "Ignoring capitals" }, { 'M', &long_prompt, "The long prompt" },
    };
    int key;

    terminal_set_row(terminal_rows() - 1, "-");
    terminal_draw();
    key = terminal_key(-1, -1);
    for (size_t i = 0; i < sizeof(toggles) / sizeof(toggles[0]); i++)
        if (toggles[i].letter == key) {
            *toggles[i].value ^= true;
            snprintf(message, sizeof(message), "%s is %s", toggles[i].what,
                     *toggles[i].value ? "on" : "off");
            if (*found_text && (key == 'i' || key == 'I'))
                use_pattern(&found, found_text);
            return;
        }
    snprintf(message, sizeof(message), "There is no such option to change");
}

static void colon_command(struct view *v, long number)
{
    char text[INPUT_MAX] = "";
    long steps = number == NO_NUMBER ? 1 : number;
    int key;

    terminal_set_row(terminal_rows() - 1, ":");
    terminal_draw();
    key = terminal_key(-1, -1);
    switch (key) {
    case 'n': change_file(steps < file_count ? current + (int)steps : file_count); break;
    case 'p': change_file(steps < file_count ? current - (int)steps : -1); break;
    case 'x': change_file(0); break;
    case 'q': quit = true; break;
    case 'f': describe(v, message, sizeof(message)); break;
    case 'e':
        if (terminal_ask("File: ", text, sizeof(text), NULL) && text[strspn(text, " ")]) {
            add_file(strdup(text + strspn(text, " ")));
            if (!open_file(file_count - 1))
                remove_file(file_count - 1);
        }
        break;
    }
}

static void mark_or_jump(struct view *v, bool jump)
{
    struct position here = v->top;
    int key;

    terminal_set_row(terminal_rows() - 1, jump ? "'" : "m");
    terminal_draw();
    key = terminal_key(-1, -1);
    if (jump && key == '\'') {
        v->top = v->last;
        v->last = here;
    } else if (key > ' ' && key < MARKS) {
        if (jump) {
            v->top = v->marks[key];
            v->last = here;
        } else {
            v->marks[key] = here;
        }
    }
}

static void run(struct view *v, bool is_help);

static void show_help(void)
{
    struct view *v = view_of(document_of_text("Help", help));

    run(v, true);
    quit = false;
    free(v->doc->text);
    free(v->doc->starts);
    free(v->doc);
    pattern_clear(&v->filter);
    free(v);
}

static void move_down(struct view *v, long rows)
{
    if (!view_down(v, rows) && quit_at_end)
        quit = true;
}

static void move_aside(struct view *v, long columns)
{
    v->style.left += columns;
    if (v->style.left < 0)
        v->style.left = 0;
}

static void to_percent(struct view *v, long percent)
{
    size_t wanted;
    long line = 0;

    document_read_all(v->doc);
    wanted = (size_t)((double)v->doc->length * (double)(percent > 100 ? 100 : percent) / 100);
    while (line + 1 < v->doc->count && v->doc->starts[line + 1] <= wanted)
        line++;
    view_to_line(v, line);
}

/* `number` is what was typed in front of the key, or NO_NUMBER. */
static void obey(struct view *v, int key, long number, bool is_help)
{
    int screen = terminal_rows() - 1, half = screen / 2 ? screen / 2 : 1;
    bool has_number = number != NO_NUMBER;
    long times = has_number ? number : 1;

    switch (key) {
    case 'q': case 'Q': case KEY_END_OF_INPUT:
        quit = true;
        break;
    case 'j': case 'e': case '\r': case '\n': case CONTROL('E'): case CONTROL('N'): case KEY_DOWN:
        move_down(v, times);
        break;
    case 'k': case 'y': case CONTROL('Y'): case CONTROL('P'): case CONTROL('K'): case KEY_UP:
        view_up(v, times);
        break;
    case ' ': case 'f': case CONTROL('F'): case CONTROL('V'): case KEY_PAGE_DOWN:
        move_down(v, has_number ? number : screen);
        break;
    case 'b': case CONTROL('B'): case KEY_ALT + 'v': case KEY_PAGE_UP:
        view_up(v, has_number ? number : screen);
        break;
    case 'd': case CONTROL('D'):
        move_down(v, has_number ? number : half);
        break;
    case 'u': case CONTROL('U'):
        view_up(v, has_number ? number : half);
        break;
    case KEY_RIGHT: case KEY_ALT + ')':
        move_aside(v, has_number ? number : terminal_columns() / 2);
        break;
    case KEY_LEFT: case KEY_ALT + '(':
        move_aside(v, -(has_number ? number : terminal_columns() / 2));
        break;
    case 'g': case '<': case KEY_ALT + '<': case KEY_HOME:
        view_to_line(v, times > 0 ? times - 1 : 0);
        break;
    case 'G': case '>': case KEY_ALT + '>': case KEY_END:
        if (has_number) {
            view_to_line(v, number > 0 ? number - 1 : 0);
        } else {
            v->last = v->top;
            view_to_end(v, true);
        }
        break;
    case 'p': case '%':
        to_percent(v, has_number ? number : 0);
        break;
    case 'F':
        follow(v);
        break;
    case '/': case '?': case '&':
        ask_pattern(v, (char)key, times);
        break;
    case 'n':
        search(v, found_backward, true, times);
        break;
    case 'N':
        search(v, !found_backward, true, times);
        break;
    case KEY_ALT + 'u':
        hide_marks = !hide_marks;
        break;
    case 'm':
        mark_or_jump(v, false);
        break;
    case '\'':
        mark_or_jump(v, true);
        break;
    case '-':
        toggle_option();
        break;
    case ':':
        if (!is_help)
            colon_command(v, number);
        break;
    case '=': case CONTROL('G'):
        describe(v, message, sizeof(message));
        break;
    case 'h': case 'H':
        if (!is_help)
            show_help();
        break;
    case 'r': case 'R': case CONTROL('L'): case CONTROL('R'):
        terminal_forget();
        break;
    case CONTROL('Z'):
        terminal_suspend();
        break;
    }
}

/* Show a document until the user leaves it or chooses another one. */
static void run(struct view *v, bool is_help)
{
    static const struct pattern nothing;
    int file = current;
    bool is_first = true;
    char typed[20] = "";

    while (!quit && current == file) {
        size_t digits = strlen(typed);
        bool wants_more;
        long number;
        int key;

        apply_options(v);
        view_draw(v, hide_marks ? &nothing : &found);
        wants_more = !v->full && !v->doc->ended;
        set_prompt(v, typed, is_first);
        terminal_draw();

        key = terminal_key(wants_more ? v->doc->fd : -1, -1);
        if (key == KEY_INPUT) {
            document_read(v->doc);
            continue;
        }
        *message = '\0';
        if (terminal_interrupted()) {
            quit = quit_on_interrupt;
            typed[0] = '\0';
        }
        if (key == KEY_NONE)
            continue;
        if (key >= '0' && key <= '9' && digits < 9) {
            typed[digits] = (char)key;
            typed[digits + 1] = '\0';
            continue;
        }
        if ((key == '\b' || key == 127) && digits) {
            typed[digits - 1] = '\0';
            continue;
        }
        number = digits ? atol(typed) : NO_NUMBER;
        typed[0] = '\0';
        is_first = false;
        obey(v, key, number, is_help);
        if (terminal_interrupted())
            quit = quit_on_interrupt;
    }
}

/* --------------------------------------------------------------- start ----- */

/* Without a screen, this is cat. */
static int copy_files(void)
{
    int status = 0;

    for (int i = 0; i < file_count; i++) {
        struct document *d = document_open(names[i]);

        if (!d) {
            fprintf(stderr, "less: %s: %s\n", names[i], strerror(errno));
            status = 1;
            continue;
        }
        while (document_read(d) || !d->ended) {
            fwrite(d->text, 1, d->length, stdout);
            d->length = 0;
            d->count = 0;
            if (fflush(stdout))
                return 1;
        }
    }
    return status;
}

/* Whether all of it is shorter than the screen. */
static bool is_short(struct view *v)
{
    long rows = 0;

    apply_options(v);
    for (long line = 0; rows < terminal_rows() && document_has(v->doc, line); line++) {
        size_t length;
        const char *text = document_line(v->doc, line, &length);

        rows += line_rows(&v->style, text, length);
    }
    return v->doc->ended && rows < terminal_rows();
}

/* The options from the environment, and then those of the command line. +COMMAND is taken out. */
static char **collect_arguments(int *argc, char **argv, const char **command)
{
    const char *variable = getenv("LESS");
    char *words = strcpy(allocate(strlen(variable ? variable : "") + 1),
                         variable ? variable : ""), *word;
    char **all = allocate((strlen(words) + (size_t)*argc + 2) * sizeof(*all));
    int count = 0;

    all[count++] = argv[0];
    while ((word = strsep(&words, " ")) != NULL) {
        char *option;

        if (!*word)
            continue;
        option = allocate(strlen(word) + 2);
        sprintf(option, "%s%s", *word == '-' ? "" : "-", word);
        all[count++] = option;
    }
    for (int i = 1; i < *argc; i++) {
        if (argv[i][0] == '+')
            *command = argv[i] + 1;
        else
            all[count++] = argv[i];
    }
    *argc = count;
    return all;
}

/* +G, +F, +25 or +/PATTERN, or the pattern of -p. */
static void start_with(struct view *v, const char *command)
{
    char *end;
    long number = strtol(command, &end, 10);

    apply_options(v);
    if (*end == '/') {
        snprintf(found_text, sizeof(found_text), "%s", end + 1);
        if (use_pattern(&found, found_text))
            search(v, false, false, 1);
    } else if (*command) {
        obey(v, *end ? (unsigned char)*end : 'g', end > command ? number : NO_NUMBER, false);
    }
}

int main(int argc, char **argv)
{
    const char *command = "";
    char **arguments = collect_arguments(&argc, argv, &command), pattern[INPUT_MAX];
    int count = args_parse(&program, argc, &arguments);

    setlocale(LC_CTYPE, "");
    if (!count && isatty(STDIN_FILENO))
        args_fail(&program, "a file is missing");
    for (int i = 0; i < count; i++)
        add_file(arguments[i]);
    if (!count)
        add_file("-");
    if (!isatty(STDOUT_FILENO))
        return copy_files();
    if (first_pattern) {
        snprintf(pattern, sizeof(pattern), "/%s", first_pattern);
        command = pattern;
    }

    while (file_count && !open_file(0)) {
        fprintf(stderr, "less: %s\n", message);
        remove_file(0);
    }
    if (!file_count)
        return 1;
    *message = '\0';
    terminal_measure();
    if (quit_if_short && file_count == 1 && is_short(views[0])) {
        fwrite(views[0]->doc->text, 1, views[0]->doc->length, stdout);
        return fflush(stdout) ? 1 : 0;
    }
    if (!terminal_enter(!no_alternate)) {
        fputs("less: there is no terminal to read keys from\n", stderr);
        return 1;
    }
    start_with(views[0], command);
    while (!quit)
        run(views[current], false);
    terminal_leave();
    return 0;
}
