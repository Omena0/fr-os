/*
 * lineedit.c - a line editor for terminals in raw mode.
 *
 * read() returns single bytes, and nothing is echoed. Everything that is on the screen comes
 * from show(), which draws the whole line again, over as many rows as it needs. Typing at the
 * end of the line is the common case, and only writes the new character.
 */
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <unistd.h>
#include "lineedit.h"

#define HISTORY_MAX     200
#define DEFAULT_COLUMNS 80

/* Keys that are not a character. */
enum key {
    KEY_END_OF_INPUT = 0x100, KEY_NONE, KEY_ENTER, KEY_BACKSPACE, KEY_DELETE, KEY_LEFT,
    KEY_RIGHT, KEY_WORD_LEFT, KEY_WORD_RIGHT, KEY_HOME, KEY_LINE_END, KEY_UP, KEY_DOWN,
    KEY_DELETE_WORD, KEY_DELETE_BEFORE, KEY_DELETE_AFTER, KEY_CLEAR,
};

struct editor {
    const char *prompt;
    char *line;
    size_t size;                /* of `line`, with the 0 at its end */
    size_t length;
    size_t at;                  /* where the cursor is */
    size_t row;                 /* and in which row of those that the line has */
    int entry;                  /* of the history that is shown, or history_count */
    char *draft;                /* the new line, while another one is shown */
};

static char *history[HISTORY_MAX];
static int history_count;

/* ---------------------------------------------------------- the screen ----- */

static bool is_utf8_tail(char c)
{
    return ((unsigned char)c & 0xC0) == 0x80;
}

/* How many columns a text needs. Every character has one. */
static size_t width(const char *text, size_t length)
{
    size_t columns = 0;

    for (size_t i = 0; i < length; i++)
        columns += !is_utf8_tail(text[i]);
    return columns;
}

static size_t screen_columns(void)
{
    struct winsize ws;

    return ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == 0 && ws.ws_col ? ws.ws_col
                                                                   : DEFAULT_COLUMNS;
}

static void show(struct editor *e)
{
    size_t columns = screen_columns();
    size_t start = width(e->prompt, strlen(e->prompt));
    size_t end = start + width(e->line, e->length), cursor = start + width(e->line, e->at);
    size_t up;

    if (e->row)
        printf("\033[%zuA", e->row);
    printf("\r%s", e->prompt);
    fwrite(e->line, 1, e->length, stdout);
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
    e->at = e->length;
    show(e);
    fputs("\r\n", stdout);
    fflush(stdout);
}

/* ------------------------------------------------------------ editing ----- */

static size_t character_before(const struct editor *e, size_t at)
{
    while (at && is_utf8_tail(e->line[--at]))
        ;
    return at;
}

static size_t character_after(const struct editor *e, size_t at)
{
    if (at < e->length)
        at++;
    while (at < e->length && is_utf8_tail(e->line[at]))
        at++;
    return at;
}

static size_t word_before(const struct editor *e, size_t at)
{
    while (at && e->line[at - 1] == ' ')
        at--;
    while (at && e->line[at - 1] != ' ')
        at--;
    return at;
}

static size_t word_after(const struct editor *e, size_t at)
{
    while (at < e->length && e->line[at] == ' ')
        at++;
    while (at < e->length && e->line[at] != ' ')
        at++;
    return at;
}

static void erase(struct editor *e, size_t from, size_t to)
{
    memmove(e->line + from, e->line + to, e->length - to + 1);
    e->length -= to - from;
    e->at = from;
}

static void set_line(struct editor *e, const char *text)
{
    e->length = strnlen(text, e->size - 1);
    memcpy(e->line, text, e->length);
    e->line[e->length] = '\0';
    e->at = e->length;
}

/* Returns whether the screen shows it already. */
static bool insert(struct editor *e, char c)
{
    bool at_end = e->at == e->length;

    if (e->length + 1 >= e->size)
        return true;
    memmove(e->line + e->at + 1, e->line + e->at, e->length - e->at + 1);
    e->line[e->at++] = c;
    e->length++;
    if (!at_end || (width(e->prompt, strlen(e->prompt)) + width(e->line, e->length)) %
                       screen_columns() == 0)
        return false;
    putchar(c);
    fflush(stdout);
    return true;
}

/* ------------------------------------------------------------ history ----- */

static void history_add(const char *line)
{
    char *copy;

    if (!*line || (history_count && !strcmp(history[history_count - 1], line)))
        return;
    copy = strdup(line);
    if (!copy)
        return;
    if (history_count == HISTORY_MAX) {
        free(history[0]);
        memmove(history, history + 1, sizeof(history) - sizeof(history[0]));
        history_count--;
    }
    history[history_count++] = copy;
}

static void history_move(struct editor *e, int by)
{
    int entry = e->entry + by;

    if (entry < 0 || entry > history_count)
        return;
    if (e->entry == history_count) {
        free(e->draft);
        e->draft = strdup(e->line);
    }
    e->entry = entry;
    set_line(e, entry < history_count ? history[entry] : e->draft ? e->draft : "");
}

/* --------------------------------------------------------------- keys ----- */

static int read_byte(void)
{
    unsigned char c;

    return read(STDIN_FILENO, &c, 1) == 1 ? c : KEY_END_OF_INPUT;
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
    case KEY_END_OF_INPUT: return c;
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
    case 3:         return KEY_DELETE;
    case 127:       return control ? KEY_DELETE_WORD : KEY_BACKSPACE;
    default:        return KEY_NONE;
    }
}

static int read_key(void)
{
    int c = read_byte();

    switch (c) {
    case '\r': case '\n':   return KEY_ENTER;
    case '\b': case 0x7F:   return KEY_BACKSPACE;
    case 'A' - '@':         return KEY_HOME;
    case 'E' - '@':         return KEY_LINE_END;
    case 'K' - '@':         return KEY_DELETE_AFTER;
    case 'L' - '@':         return KEY_CLEAR;
    case 'U' - '@':         return KEY_DELETE_BEFORE;
    case 'W' - '@':         return KEY_DELETE_WORD;
    case 0x1B:              break;
    default:                return c < ' ' ? KEY_NONE : c;
    }
    c = read_byte();
    if (c == '[' || c == 'O')
        return read_sequence();
    return c == KEY_END_OF_INPUT ? c : KEY_NONE;
}

/* ------------------------------------------------------------------------- */

static bool edit(struct editor *e, int key)
{
    switch (key) {
    case KEY_NONE:          return true;
    case KEY_BACKSPACE:     erase(e, character_before(e, e->at), e->at); break;
    case KEY_DELETE:        erase(e, e->at, character_after(e, e->at)); break;
    case KEY_DELETE_WORD:   erase(e, word_before(e, e->at), e->at); break;
    case KEY_DELETE_BEFORE: erase(e, 0, e->at); break;
    case KEY_DELETE_AFTER:  erase(e, e->at, e->length); break;
    case KEY_LEFT:          e->at = character_before(e, e->at); break;
    case KEY_RIGHT:         e->at = character_after(e, e->at); break;
    case KEY_WORD_LEFT:     e->at = word_before(e, e->at); break;
    case KEY_WORD_RIGHT:    e->at = word_after(e, e->at); break;
    case KEY_HOME:          e->at = 0; break;
    case KEY_LINE_END:      e->at = e->length; break;
    case KEY_UP:            history_move(e, -1); break;
    case KEY_DOWN:          history_move(e, 1); break;
    case KEY_CLEAR:         fputs("\033[H\033[2J", stdout); e->row = 0; break;
    default:                return insert(e, (char)key);
    }
    return false;
}

int line_edit(const char *prompt, char *line, size_t max)
{
    struct editor e = { .prompt = prompt, .line = line, .size = max, .entry = history_count };
    int key;

    line[0] = '\0';
    start_row();
    show(&e);
    while ((key = read_key()) != KEY_ENTER && key != KEY_END_OF_INPUT)
        if (!edit(&e, key))
            show(&e);
    leave(&e);
    free(e.draft);
    if (key == KEY_END_OF_INPUT)
        return -1;
    history_add(line);
    return (int)e.length;
}
