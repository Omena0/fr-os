/*
 * terminal.c - what the characters that are written to the screen mean.
 *
 * These are the sequences of a VT102 with the colours of xterm, as far as programs use them.
 * One that is not known is read to its end and ignored, and never shown as text.
 */
#include <kstring.h>
#include <types.h>
#include <utf8.h>
#include "color.h"
#include "screen.h"
#include "terminal.h"

#define ESC             0x1B
#define TAB_WIDTH       8u
#define MAX_PARAMETERS  16
#define REPLACEMENT     0xFFFD

enum state {
    TEXT,
    ESCAPE,                     /* after ESC */
    ESCAPE_ONE_MORE,            /* after ESC ( and the like: the name of a character set */
    SEQUENCE,                   /* after ESC [ */
    STRING,                     /* after ESC ] and the like, such as a title for a window */
    STRING_ESCAPE,              /* ESC in it, which begins its end */
};

static const struct cell normal = {
    .foreground = COLOR_INDEX(7), .background = COLOR_INDEX(0), .character = ' ',
};

/* Where the cursor is. After the last column of a row it waits there, and goes to the next
 * row when there is another character. `x` is the number of columns then. */
struct position {
    u32 x, y;
    struct cell pen;            /* a space in the colours that text gets now */
};

static struct terminal {
    struct position at, saved;
    struct position before;     /* of the normal screen, while the alternate one is used */
    u32 top, bottom;            /* the rows that scroll: from `top` to before `bottom` */
    bool cursor_hidden;

    enum state state;
    char private;               /* '?' and the like at the start of a sequence, or 0 */
    u32 parameters[MAX_PARAMETERS];
    unsigned count;

    u8 utf8[4];                 /* a character that is not complete */
    unsigned utf8_used, utf8_size;
} term = { .at.pen = normal, .saved.pen = normal, .before.pen = normal };

/* ---------------------------------------------------------- the cursor ----- */

static void show_cursor(void)
{
    screen_set_cursor(MIN(term.at.x, screen_columns() - 1), term.at.y, !term.cursor_hidden);
}

static void move_to(u32 x, u32 y)
{
    term.at.x = MIN(x, screen_columns() - 1);
    term.at.y = MIN(y, screen_rows() - 1);
}

/* Up or down, but not out of the rows that scroll. */
static void move_rows(int count)
{
    u32 y = term.at.y;
    u32 first = y >= term.top ? term.top : 0;
    u32 last = (y < term.bottom ? term.bottom : screen_rows()) - 1;

    if (count < 0)
        y = y - first > (u32)-count ? y - (u32)-count : first;
    else
        y = MIN(y + (u32)count, last);
    move_to(term.at.x, y);
}

static void line_feed(void)
{
    if (term.at.y + 1 == term.bottom)
        screen_scroll(term.top, term.bottom, 1, &term.at.pen);
    else if (term.at.y + 1 < screen_rows())
        term.at.y++;
}

static void reverse_line_feed(void)
{
    if (term.at.y == term.top)
        screen_scroll(term.top, term.bottom, -1, &term.at.pen);
    else if (term.at.y)
        term.at.y--;
}

static void restore_cursor(const struct position *saved)
{
    term.at.pen = saved->pen;
    move_to(saved->x, saved->y);
}

static void reset(void)
{
    term.at = (struct position){ .pen = normal };
    term.saved = term.at;
    term.top = 0;
    term.bottom = screen_rows();
    term.cursor_hidden = false;
    screen_select(false);
    screen_fill(0, 0, screen_columns() * screen_rows(), &normal);
}

void terminal_resized(u32 up, u32 hidden_up)
{
    term.at.y = term.at.y > up ? term.at.y - up : 0;
    term.saved.y = term.saved.y > up ? term.saved.y - up : 0;
    term.before.y = term.before.y > hidden_up ? term.before.y - hidden_up : 0;
    term.top = 0;
    term.bottom = screen_rows();
    move_to(term.at.x, term.at.y);
    show_cursor();
}

/* ------------------------------------------------------------- colours ----- */

/* 38;5;N or 38;2;R;G;B, and 48 for the background. Returns how many parameters it took. */
static unsigned extended_color(const u32 *p, unsigned count, u32 *color)
{
    if (count >= 3 && p[1] == 5) {
        *color = COLOR_INDEX(p[2]);
        return 3;
    }
    if (count >= 5 && p[1] == 2) {
        *color = COLOR_RGB(p[2], p[3], p[4]);
        return 5;
    }
    return count;
}

static void set_style(u32 code)
{
    static const u16 on[] = {
        [1] = STYLE_BOLD, [2] = STYLE_DIM, [3] = STYLE_ITALIC, [4] = STYLE_UNDERLINE,
        [5] = STYLE_BLINK, [6] = STYLE_BLINK, [7] = STYLE_INVERSE, [8] = STYLE_HIDDEN,
        [9] = STYLE_STRIKE,
    };
    struct cell *pen = &term.at.pen;

    switch (code) {
    case 0:             *pen = normal; break;
    case 1 ... 9:       pen->style |= on[code]; break;
    case 21: case 22:   pen->style &= (u16)~(STYLE_BOLD | STYLE_DIM); break;
    case 23 ... 25:
    case 27 ... 29:     pen->style &= (u16)~on[code - 20]; break;
    case 53:            pen->style |= STYLE_OVERLINE; break;
    case 55:            pen->style &= (u16)~STYLE_OVERLINE; break;
    case 30 ... 37:     pen->foreground = COLOR_INDEX(code - 30); break;
    case 39:            pen->foreground = normal.foreground; break;
    case 40 ... 47:     pen->background = COLOR_INDEX(code - 40); break;
    case 49:            pen->background = normal.background; break;
    case 90 ... 97:     pen->foreground = COLOR_INDEX(code - 90 + 8); break;
    case 100 ... 107:   pen->background = COLOR_INDEX(code - 100 + 8); break;
    }
}

static void set_styles(void)
{
    unsigned i = 0;

    while (i < term.count) {
        const u32 *p = &term.parameters[i];

        if (*p == 38)
            i += extended_color(p, term.count - i, &term.at.pen.foreground);
        else if (*p == 48)
            i += extended_color(p, term.count - i, &term.at.pen.background);
        else
            i++, set_style(*p);
    }
}

/* ----------------------------------------------------------- sequences ----- */

/* What is erased gets the background, and no lines or blinking. */
static struct cell blank(void)
{
    return (struct cell){ .foreground = term.at.pen.foreground,
                          .background = term.at.pen.background, .character = ' ' };
}

static void erase_screen(u32 what, u32 x)
{
    u32 columns = screen_columns(), before = term.at.y * columns + x;
    u32 all = columns * screen_rows();
    struct cell cell = blank();

    switch (what) {
    case 0: screen_fill(x, term.at.y, all - before, &cell); break;
    case 1: screen_fill(0, 0, before + 1, &cell); break;
    case 2:
    case 3: screen_fill(0, 0, all, &cell); break;
    }
}

static void erase_line(u32 what, u32 x)
{
    struct cell cell = blank();

    switch (what) {
    case 0: screen_fill(x, term.at.y, screen_columns() - x, &cell); break;
    case 1: screen_fill(0, term.at.y, x + 1, &cell); break;
    case 2: screen_fill(0, term.at.y, screen_columns(), &cell); break;
    }
}

static void set_scroll_rows(u32 first, u32 last)
{
    u32 rows = screen_rows();

    if (!last || last > rows)
        last = rows;
    if (first >= last)
        return;
    term.top = first - 1;
    term.bottom = last;
    move_to(0, 0);
}

static void set_mode(u32 mode, bool on)
{
    struct cell cell = blank();

    switch (mode) {
    case 25:
        term.cursor_hidden = !on;
        break;
    case 47:                    /* the alternate screen */
    case 1047:
        screen_select(on);
        break;
    case 1049:                  /* the same, and it is empty, and the cursor comes back later */
        if (on)
            term.before = term.at;
        screen_select(on);
        if (on)
            screen_fill(0, 0, screen_columns() * screen_rows(), &cell);
        else
            restore_cursor(&term.before);
        break;
    }
}

static void run_sequence(char c)
{
    const u32 *p = term.parameters;
    u32 x = MIN(term.at.x, screen_columns() - 1), y = term.at.y;
    /* Most count from 1, and 0 is the same. More than a screen has no use. */
    u32 n = MIN(MAX(p[0], 1u), 0xFFFFu), m = MIN(MAX(p[1], 1u), 0xFFFFu);
    struct cell cell = blank();

    if (term.private) {
        if (term.private == '?' && (c == 'h' || c == 'l'))
            for (unsigned i = 0; i < term.count; i++)
                set_mode(p[i], c == 'h');
        return;
    }
    switch (c) {
    case 'A': move_rows(-(int)n); break;
    case 'B':
    case 'e': move_rows((int)n); break;
    case 'C':
    case 'a': move_to(x + n, y); break;
    case 'D': move_to(x > n ? x - n : 0, y); break;
    case 'E': move_rows((int)n); term.at.x = 0; break;
    case 'F': move_rows(-(int)n); term.at.x = 0; break;
    case 'G':
    case '`': move_to(n - 1, y); break;
    case 'd': move_to(x, n - 1); break;
    case 'H':
    case 'f': move_to(m - 1, n - 1); break;
    case 'J': erase_screen(p[0], x); break;
    case 'K': erase_line(p[0], x); break;
    case 'X': screen_fill(x, y, MIN(n, screen_columns() - x), &cell); break;
    case '@': screen_shift(x, y, -(int)n, &cell); break;
    case 'P': screen_shift(x, y, (int)n, &cell); break;
    case 'L':
    case 'M':
        if (y >= term.top && y < term.bottom)
            screen_scroll(y, term.bottom, c == 'L' ? -(int)n : (int)n, &cell);
        break;
    case 'S': screen_scroll(term.top, term.bottom, (int)n, &cell); break;
    case 'T': screen_scroll(term.top, term.bottom, -(int)n, &cell); break;
    case 'm': set_styles(); break;
    case 'r': set_scroll_rows(n, p[1]); break;
    case 's': term.saved = term.at; break;
    case 'u': restore_cursor(&term.saved); break;
    }
}

static enum state escape(char c)
{
    switch (c) {
    case '[':
        term.private = 0;
        term.count = 1;
        memset(term.parameters, 0, sizeof(term.parameters));
        return SEQUENCE;
    case ']': case 'P': case 'X': case '^': case '_':
        return STRING;
    case '(': case ')': case '*': case '+': case '#': case '%': case ' ':
        return ESCAPE_ONE_MORE;
    case '7': term.saved = term.at; break;
    case '8': restore_cursor(&term.saved); break;
    case 'D': line_feed(); break;
    case 'E': line_feed(); term.at.x = 0; break;
    case 'M': reverse_line_feed(); break;
    case 'c': reset(); break;
    }
    return TEXT;
}

static enum state sequence(char c)
{
    u32 *last = &term.parameters[MIN(term.count, (unsigned)MAX_PARAMETERS) - 1];

    if (c >= '0' && c <= '9') {
        if (term.count <= MAX_PARAMETERS)
            *last = MIN(*last * 10 + (u32)(c - '0'), 0xFFFFu);
    } else if (c == ';' || c == ':') {
        term.count++;
    } else if (c >= '<' && c <= '?') {
        term.private = c;
    } else if (c >= ' ' && c <= '/') {
        term.private = c;       /* in front of the last character: nothing that is known */
    } else {
        term.count = MIN(term.count, (unsigned)MAX_PARAMETERS);
        run_sequence(c);
        return TEXT;
    }
    return SEQUENCE;
}

/* ---------------------------------------------------------------- text ----- */

static void show_character(u32 code)
{
    struct cell cell = term.at.pen;

    if (term.at.x >= screen_columns()) {
        term.at.x = 0;
        line_feed();
    }
    cell.character = code < 0x100 ? (u16)code : '?';
    screen_put(term.at.x, term.at.y, &cell);
    term.at.x++;
}

static void show_byte(u8 byte)
{
    int size;

    if (term.utf8_used && (byte & 0xC0) == 0x80) {
        term.utf8[term.utf8_used++] = byte;
        if (term.utf8_used == term.utf8_size) {
            const u8 *p = term.utf8;
            size_t left = term.utf8_size;
            u32 code = utf8_decode(&p, &left);

            term.utf8_used = 0;
            show_character(code == (u32)-1 ? REPLACEMENT : code);
        }
        return;
    }
    if (term.utf8_used) {       /* it ends too early */
        term.utf8_used = 0;
        show_character(REPLACEMENT);
    }
    size = utf8_seqlen(byte);
    if (size > 1) {
        term.utf8[0] = byte;
        term.utf8_used = 1;
        term.utf8_size = (unsigned)size;
    } else {
        show_character(size == 1 ? byte : REPLACEMENT);
    }
}

/* These also work in the middle of a sequence. */
static bool control(char c)
{
    switch (c) {
    case '\n':
    case '\v':
    case '\f':
        line_feed();
        return true;
    case '\r':
        term.at.x = 0;
        return true;
    case '\b':
        term.at.x = MIN(term.at.x, screen_columns() - 1);
        if (term.at.x)
            term.at.x--;
        return true;
    case '\t':
        move_to((term.at.x / TAB_WIDTH + 1) * TAB_WIDTH, term.at.y);
        return true;
    case ESC:
        term.state = ESCAPE;
        return true;
    case 0x18:                  /* CAN and SUB: stop it */
    case 0x1A:
        term.state = TEXT;
        return true;
    }
    return (u8)c < ' ' || c == 0x7F;
}

void terminal_write(char c)
{
    if (!screen_columns())
        return;
    if (term.state == STRING || term.state == STRING_ESCAPE) {
        if (c == '\a' || term.state == STRING_ESCAPE)
            term.state = TEXT;
        else if (c == ESC)
            term.state = STRING_ESCAPE;
        return;
    }
    if (!control(c)) {
        switch (term.state) {
        case ESCAPE:            term.state = escape(c); break;
        case ESCAPE_ONE_MORE:   term.state = TEXT; break;
        case SEQUENCE:          term.state = sequence(c); break;
        default:                show_byte((u8)c); break;
        }
    }
    show_cursor();
}
