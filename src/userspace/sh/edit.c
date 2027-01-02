/*
 * edit.c - a line editor for terminals in raw mode.
 *
 * read() returns single bytes, and nothing is echoed. Everything that is on the screen comes
 * from show(), which draws the whole line again, over as many rows as it needs. It waits while
 * more keys are there already, so that pasting a long line stays quick.
 */
#include <errno.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include <wchar.h>
#include "edit.h"

#define DEFAULT_COLUMNS 80
#define MAX_LINE        65536

/* Keys that are not a character. */
enum key {
    KEY_END_OF_INPUT = 0x100, KEY_NONE, KEY_ENTER, KEY_BACKSPACE, KEY_DELETE, KEY_LEFT,
    KEY_RIGHT, KEY_WORD_LEFT, KEY_WORD_RIGHT, KEY_HOME, KEY_LINE_END, KEY_UP, KEY_DOWN,
    KEY_DELETE_WORD, KEY_DELETE_WORD_AFTER, KEY_DELETE_BEFORE, KEY_DELETE_AFTER, KEY_CLEAR,
    KEY_TAB, KEY_CANCEL, KEY_DELETE_OR_END, KEY_PASTE, KEY_SEARCH,
};

struct editor {
    const char *prompt;
    struct text *line;
    size_t at;                  /* where the cursor is */
    size_t row;                 /* and in which row of those that the line has */
    size_t entry;               /* of the history that is shown, or history_count() */
    char *draft;                /* the new line, while another one is shown */
    bool tabbed;                /* the last key was a tab that could not decide */
};

static char *removed;           /* what ^Y puts back */

/* ---------------------------------------------------------- the screen ----- */

static bool is_tail(char c)
{
    return ((unsigned char)c & 0xC0) == 0x80;
}

size_t text_width(const char *text, size_t length)
{
    size_t columns = 0;

    for (size_t i = 0; i < length;) {
        if (text[i] == '\033' && i + 1 < length && text[i + 1] == '[') {
            for (i += 2; i < length && (unsigned char)text[i] < '@'; i++)
                ;
            i++;
        } else {
            wchar_t c;
            int n = mbtowc(&c, text + i, length - i), width = n > 0 ? wcwidth(c) : 1;

            columns += width < 0 ? 1 : (size_t)width;
            i += n > 0 ? (size_t)n : 1;
        }
    }
    return columns;
}

size_t screen_columns(void)
{
    struct winsize ws;

    return ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col ? ws.ws_col
                                                                   : DEFAULT_COLUMNS;
}

static const char *content(const struct editor *e)
{
    return e->line->s ? e->line->s : "";
}

/* The rest of the newest line of the history that begins like this one. */
static const char *suggestion(const struct editor *e)
{
    size_t length = e->line->length;

    if (!length || e->at != length)
        return "";
    for (size_t i = history_count(); i-- > 0;)
        if (!strncmp(history_get(i), e->line->s, length))
            return history_get(i) + length;
    return "";
}

static void draw(struct editor *e, const char *suggested)
{
    size_t columns = screen_columns();
    size_t start = text_width(e->prompt, strlen(e->prompt));
    size_t end = start + text_width(content(e), e->line->length) +
                 text_width(suggested, strlen(suggested));
    size_t cursor = start + text_width(content(e), e->at), up;

    if (e->row)
        printf("\033[%zuA", e->row);
    printf("\r%s", e->prompt);
    put_coloured(content(e), e->line->length);
    if (*suggested)
        printf("\033[90m%s\033[m", suggested);
    /* After the last column of a row, the cursor only goes on with the next character. */
    if (end % columns == 0)
        fputs("\r\n", stdout);
    fputs("\033[J", stdout);
    up = end / columns - cursor / columns;
    if (up)
        printf("\033[%zuA", up);
    putchar('\r');
    if (cursor % columns)
        printf("\033[%zuC", cursor % columns);
    e->row = cursor / columns;
    fflush(stdout);
}

static void show(struct editor *e)
{
    struct pollfd more = { .fd = STDIN_FILENO, .events = POLLIN };

    if (poll(&more, 1, 0) <= 0)
        draw(e, suggestion(e));
}

/*
 * Go to the start of a row that is empty. The output of a program may have ended in the middle
 * of one, which then gets a mark: the spaces after it only reach the next row if something was
 * there already. Otherwise this writes over the mark.
 */
static void start_row(void)
{
    printf("\033[7m%%\033[m%*s\r \r", (int)screen_columns() - 1, "");
}

/* Leave the line as it is, and go to the row after it. */
static void leave(struct editor *e)
{
    e->at = e->line->length;
    draw(e, "");
    fputs("\r\n", stdout);
    fflush(stdout);
    e->row = 0;
}

/* ------------------------------------------------------------ editing ----- */

static size_t character_before(const struct editor *e, size_t at)
{
    while (at && is_tail(e->line->s[--at]))
        ;
    return at;
}

static size_t character_after(const struct editor *e, size_t at)
{
    if (at < e->line->length)
        at++;
    while (at < e->line->length && is_tail(e->line->s[at]))
        at++;
    return at;
}

static size_t word_before(const struct editor *e, size_t at)
{
    while (at && e->line->s[at - 1] == ' ')
        at--;
    while (at && e->line->s[at - 1] != ' ')
        at--;
    return at;
}

static size_t word_after(const struct editor *e, size_t at)
{
    while (at < e->line->length && e->line->s[at] == ' ')
        at++;
    while (at < e->line->length && e->line->s[at] != ' ')
        at++;
    return at;
}

static void erase(struct editor *e, size_t from, size_t to)
{
    struct text *l = e->line;

    if (from == to)
        return;
    memmove(l->s + from, l->s + to, l->length - to + 1);
    l->length -= to - from;
    e->at = from;
}

/* The same, but ^Y brings it back. */
static void cut(struct editor *e, size_t from, size_t to)
{
    if (from == to)
        return;
    free(removed);
    removed = xstrndup(e->line->s + from, to - from);
    erase(e, from, to);
}

static void insert(struct editor *e, const char *s, size_t length)
{
    struct text *l = e->line;
    size_t old = l->length;

    if (!length || old + length > MAX_LINE)
        return;
    text_add(l, s, length);     /* makes the room */
    memmove(l->s + e->at + length, l->s + e->at, old - e->at);
    memcpy(l->s + e->at, s, length);
    e->at += length;
}

static void set_line(struct editor *e, const char *text)
{
    e->line->length = 0;
    text_add_string(e->line, text);
    e->at = e->line->length;
}

static void history_move(struct editor *e, int by)
{
    size_t count = history_count();

    if (by < 0 ? !e->entry : e->entry == count)
        return;
    if (e->entry == count) {
        free(e->draft);
        e->draft = xstrdup(content(e));
    }
    e->entry += (size_t)(long)by;
    set_line(e, e->entry < count ? history_get(e->entry) : e->draft ? e->draft : "");
}

/* ---------------------------------------------------------- completion ----- */

static void show_choices(struct editor *e, const struct list *names)
{
    size_t at = e->at, widest = 0, columns, rows;

    for (size_t i = 0; i < names->count; i++) {
        size_t width = text_width(names->items[i], strlen(names->items[i]));

        widest = width > widest ? width : widest;
    }
    columns = screen_columns() / (widest + 2);
    columns = columns ? columns : 1;
    rows = (names->count + columns - 1) / columns;
    leave(e);
    for (size_t row = 0; row < rows; row++) {
        for (size_t i = row; i < names->count; i += rows) {
            const char *name = names->items[i];
            size_t width = text_width(name, strlen(name));
            bool directory = *name && name[strlen(name) - 1] == '/';

            printf("%s%s%s", directory ? "\033[94m" : "", name, directory ? "\033[m" : "");
            if (i + rows < names->count)
                printf("%*s", (int)(widest + 2 - width), "");
        }
        fputs("\r\n", stdout);
    }
    e->at = at;
}

static void use_tab(struct editor *e)
{
    struct list choices = { 0 }, names = { 0 };
    size_t start = complete(content(e), e->at, &choices, &names), common;
    bool tabbed = e->tabbed;

    e->tabbed = false;
    if (choices.count) {
        common = strlen(choices.items[0]);
        for (size_t i = 1; i < choices.count; i++) {
            size_t same = 0;

            while (same < common && choices.items[i][same] == choices.items[0][same])
                same++;
            common = same;
        }
        while (common && is_tail(choices.items[0][common]))
            common--;
        if (choices.count == 1 || common > e->at - start) {
            erase(e, start, e->at);
            insert(e, choices.items[0], common);
        } else if (tabbed) {
            show_choices(e, &names);
        } else {
            e->tabbed = true;
        }
    }
    list_free(&choices);
    list_free(&names);
}

/* --------------------------------------------------------------- keys ----- */

static int read_byte(void)
{
    unsigned char c;
    ssize_t n;

    do {
        n = read(STDIN_FILENO, &c, 1);
        traps_run();
    } while (n < 0 && errno == EINTR && !interrupted());
    return n == 1 ? c : n < 0 && errno == EINTR ? KEY_CANCEL : KEY_END_OF_INPUT;
}

/* After ESC [: numbers with ; between them, and a character that says what it is. */
static int read_sequence(void)
{
    int numbers[2] = { 0, 0 }, count = 0, c;
    bool control;

    while ((c = read_byte()) < '@') {
        if (c == ';')
            count++;
        else if (c >= '0' && c <= '9' && count < 2)
            numbers[count] = numbers[count] * 10 + c - '0';
    }
    control = numbers[1] == 5 || (count == 0 && numbers[0] == 5);
    switch (c) {
    case KEY_END_OF_INPUT: case KEY_CANCEL: return c;
    case 'A': return KEY_UP;
    case 'B': return KEY_DOWN;
    case 'C': return control ? KEY_WORD_RIGHT : KEY_RIGHT;
    case 'D': return control ? KEY_WORD_LEFT : KEY_LEFT;
    case 'H': return KEY_HOME;
    case 'F': return KEY_LINE_END;
    case '~': break;
    default:  return KEY_NONE;
    }
    switch (numbers[0]) {
    case 1: case 7: return KEY_HOME;
    case 4: case 8: return control ? KEY_DELETE_WORD : KEY_LINE_END;
    case 3:         return control ? KEY_DELETE_WORD_AFTER : KEY_DELETE;
    case 127:       return control ? KEY_DELETE_WORD : KEY_BACKSPACE;
    default:        return KEY_NONE;
    }
}

static int read_key(void)
{
    static const short controls[32] = {
        ['A' - '@'] = KEY_HOME, ['B' - '@'] = KEY_LEFT, ['C' - '@'] = KEY_CANCEL,
        ['D' - '@'] = KEY_DELETE_OR_END, ['E' - '@'] = KEY_LINE_END, ['F' - '@'] = KEY_RIGHT,
        ['H' - '@'] = KEY_BACKSPACE, ['I' - '@'] = KEY_TAB, ['J' - '@'] = KEY_ENTER,
        ['K' - '@'] = KEY_DELETE_AFTER, ['L' - '@'] = KEY_CLEAR, ['M' - '@'] = KEY_ENTER,
        ['N' - '@'] = KEY_DOWN, ['P' - '@'] = KEY_UP, ['R' - '@'] = KEY_SEARCH,
        ['U' - '@'] = KEY_DELETE_BEFORE, ['W' - '@'] = KEY_DELETE_WORD, ['Y' - '@'] = KEY_PASTE,
    };
    int c = read_byte();

    if (c == 0x7F)
        return KEY_BACKSPACE;
    if (c != 0x1B)
        return c >= ' ' ? c : controls[c] ? controls[c] : KEY_NONE;
    c = read_byte();
    switch (c) {
    case '[': case 'O':             return read_sequence();
    case 'b':                       return KEY_WORD_LEFT;
    case 'f':                       return KEY_WORD_RIGHT;
    case 'd':                       return KEY_DELETE_WORD_AFTER;
    case 0x7F: case '\b':           return KEY_DELETE_WORD;
    case KEY_END_OF_INPUT: case KEY_CANCEL: return c;
    default:                        return KEY_NONE;
    }
}

/* ------------------------------------------------------------- search ------ */

/* The newest entry before `before` that has this text in it, or `before`. */
static size_t find_entry(const char *text, size_t before)
{
    for (size_t i = before; *text && i-- > 0;)
        if (strstr(history_get(i), text))
            return i;
    return before;
}

/* ^R: look for a line while its text is typed. Returns the key that ends this. */
static int search(struct editor *e)
{
    const char *prompt = e->prompt;
    struct text wanted = { 0 };
    char *old = xstrdup(content(e));
    size_t found = history_count();
    int key;

    for (;;) {
        struct text title = { 0 };

        text_add_string(&title, "search: ");
        text_add_string(&title, wanted.s ? wanted.s : "");
        text_add_string(&title, found < history_count() || !wanted.length ? "  " : " (nothing)  ");
        e->prompt = title.s;
        set_line(e, found < history_count() ? history_get(found) : "");
        draw(e, "");
        text_free(&title);
        key = read_key();
        if (key == KEY_SEARCH) {
            found = find_entry(wanted.s ? wanted.s : "", found);
        } else if (key == KEY_BACKSPACE && wanted.length) {
            while (is_tail(wanted.s[--wanted.length]))
                ;
            wanted.s[wanted.length] = '\0';
            found = find_entry(wanted.s, history_count());
        } else if (key < KEY_END_OF_INPUT) {
            text_add_char(&wanted, (char)key);
            found = find_entry(wanted.s, found < history_count() ? found + 1 : found);
        } else if (key != KEY_NONE) {
            break;
        }
    }
    if (key == KEY_CANCEL || found == history_count()) {
        set_line(e, old);
        key = key == KEY_CANCEL ? KEY_NONE : key;
    } else {
        e->entry = found;
    }
    e->prompt = prompt;
    free(old);
    text_free(&wanted);
    return key;
}

/* ------------------------------------------------------------------------- */

static void accept_suggestion(struct editor *e, bool only_word)
{
    char *rest = xstrdup(suggestion(e));
    size_t length = strlen(rest);

    if (only_word) {
        length = strspn(rest, " ");
        length += strcspn(rest + length, " ");
    }
    insert(e, rest, length);
    free(rest);
}

static void edit(struct editor *e, int key)
{
    size_t length = e->line->length;
    char c = (char)key;

    if (key != KEY_TAB)
        e->tabbed = false;
    switch (key) {
    case KEY_NONE:          return;
    case KEY_BACKSPACE:     erase(e, character_before(e, e->at), e->at); break;
    case KEY_DELETE_OR_END:
    case KEY_DELETE:        erase(e, e->at, character_after(e, e->at)); break;
    case KEY_DELETE_WORD:   cut(e, word_before(e, e->at), e->at); break;
    case KEY_DELETE_WORD_AFTER: cut(e, e->at, word_after(e, e->at)); break;
    case KEY_DELETE_BEFORE: cut(e, 0, e->at); break;
    case KEY_DELETE_AFTER:  cut(e, e->at, length); break;
    case KEY_PASTE:         insert(e, removed ? removed : "", removed ? strlen(removed) : 0); break;
    case KEY_LEFT:          e->at = character_before(e, e->at); break;
    case KEY_WORD_LEFT:     e->at = word_before(e, e->at); break;
    case KEY_HOME:          e->at = 0; break;
    case KEY_RIGHT:
        if (e->at == length)
            accept_suggestion(e, false);
        else
            e->at = character_after(e, e->at);
        break;
    case KEY_WORD_RIGHT:
        if (e->at == length)
            accept_suggestion(e, true);
        else
            e->at = word_after(e, e->at);
        break;
    case KEY_LINE_END:
        if (e->at == length)
            accept_suggestion(e, false);
        e->at = e->line->length;
        break;
    case KEY_UP:            history_move(e, -1); break;
    case KEY_DOWN:          history_move(e, 1); break;
    case KEY_CLEAR:         fputs("\033[H\033[2J", stdout); e->row = 0; break;
    case KEY_TAB:           use_tab(e); break;
    default:                insert(e, &c, 1);
    }
}

enum edit_result edit_line(const char *prompt, struct text *line)
{
    struct editor e = { .prompt = prompt, .line = line, .entry = history_count() };
    int key;

    line->length = 0;
    start_row();
    draw(&e, "");
    for (;;) {
        key = read_key();
        if (key == KEY_SEARCH) {
            key = search(&e);
            if (key != KEY_ENTER)
                draw(&e, "");
        }
        if (key == KEY_ENTER || key == KEY_END_OF_INPUT || key == KEY_CANCEL ||
            (key == KEY_DELETE_OR_END && !line->length))
            break;
        edit(&e, key);
        show(&e);
    }
    leave(&e);
    free(e.draft);
    return key == KEY_ENTER ? EDIT_LINE : key == KEY_CANCEL ? EDIT_CANCELLED : EDIT_END;
}
