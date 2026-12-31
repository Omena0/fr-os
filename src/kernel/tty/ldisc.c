/*
 * ldisc.c - the line discipline.
 *
 * Input arrives one byte at a time in ldisc_input(), which maps it, acts on the
 * control characters, edits the line in canonical mode, echoes, and stores what is
 * left. Reading only takes finished bytes out again.
 *
 * Output, echo included, goes through output_char(), which also follows the
 * column. Erasing a tab needs that.
 */
#include <kstring.h>
#include <tty.h>
#include <uapi/signal.h>
#include "ldisc.h"

#define TAB_WIDTH 8

_Static_assert((TTY_INPUT_SIZE & (TTY_INPUT_SIZE - 1)) == 0,
               "positions wrap around, so the size must be a power of two");
_Static_assert(LDISC_EXPANSION >= TAB_WIDTH, "a tab must fit as spaces");

static bool has(const struct tty *tty, u32 lflag)
{
    return (tty->termios.c_lflag & lflag) != 0;
}

/* Whether `c` is the control character with this index. */
static bool is_cc(const struct tty *tty, int index, u8 c)
{
    return c != _POSIX_VDISABLE && tty->termios.c_cc[index] == c;
}

static bool is_control(u8 c)
{
    return c < 0x20 || c == 0x7f;
}

static bool is_utf8_tail(u8 c)
{
    return (c & 0xc0) == 0x80;
}

/* ------------------------------------------------------------- output -------- */

/* Translate one byte into out[] and return how many bytes that gives. */
static size_t output_char(struct tty *tty, u8 c, u8 out[LDISC_EXPANSION])
{
    u32 oflag = tty->termios.c_oflag;
    size_t n = 0;

    if (!(oflag & OPOST)) {
        out[0] = c;
        return 1;
    }
    if (c == '\r') {
        if ((oflag & ONOCR) && tty->column == 0)
            return 0;
        if (oflag & OCRNL)
            c = '\n';
        else
            tty->column = 0;
    }

    switch (c) {
    case '\r':
        break;
    case '\n':
        if (oflag & ONLCR)
            out[n++] = '\r';
        if (oflag & (ONLCR | ONLRET))
            tty->column = 0;
        break;
    case '\b':
        if (tty->column)
            tty->column--;
        break;
    case '\t': {
        u32 width = TAB_WIDTH - tty->column % TAB_WIDTH;

        tty->column += width;
        if ((oflag & TABDLY) == TAB3) {
            memset(out, ' ', width);
            return width;
        }
        break;
    }
    default:
        if (!is_control(c) && !is_utf8_tail(c))
            tty->column++;
    }
    out[n++] = c;
    return n;
}

size_t ldisc_output(struct tty *tty, const u8 *buf, size_t count)
{
    u8 out[128];
    size_t room = tty->ops->room(tty);
    size_t used = 0;
    size_t done;

    for (done = 0; done < count && room - used >= LDISC_EXPANSION; done++) {
        used += output_char(tty, buf[done], out + used);
        if (sizeof(out) - used < LDISC_EXPANSION) {
            tty->ops->write(tty, out, used);
            room -= used;
            used = 0;
        }
    }
    if (used)
        tty->ops->write(tty, out, used);
    return done;
}

/* ------------------------------------------------------------- echo ---------- */

/* Echo that does not fit is lost: input must not wait for output. */
static void echo(struct tty *tty, const char *text, size_t len)
{
    ldisc_output(tty, (const u8 *)text, len);
}

static bool shown_as_caret(const struct tty *tty, u8 c)
{
    return has(tty, ECHOCTL) && is_control(c) && c != '\t' && c != '\n';
}

static void echo_char(struct tty *tty, u8 c)
{
    char text[2] = { (char)c, 0 };

    if (!shown_as_caret(tty, c)) {
        echo(tty, text, 1);
        return;
    }
    text[0] = '^';
    text[1] = (char)(c ^ 0x40);
    echo(tty, text, 2);
}

/* ------------------------------------------------------------- the buffer ---- */

static u8 *slot(struct tty_input *in, u32 pos)
{
    return &in->buf[pos % TTY_INPUT_SIZE];
}

static bool is_end(const struct tty_input *in, u32 pos)
{
    pos %= TTY_INPUT_SIZE;
    return in->ends[pos / 64] & (1ULL << (pos % 64));
}

static void set_end(struct tty_input *in, u32 pos, bool end)
{
    u64 bit = 1ULL << (pos % 64);
    u64 *word = &in->ends[pos % TTY_INPUT_SIZE / 64];

    *word = end ? *word | bit : *word & ~bit;
}

static bool is_eof_mark(struct tty_input *in, u32 pos)
{
    return is_end(in, pos) && *slot(in, pos) == 0;
}

static u32 used(const struct tty_input *in)
{
    return in->head - in->read;
}

static void store(struct tty *tty, u8 c, bool end)
{
    struct tty_input *in = &tty->input;

    *slot(in, in->head) = c;
    set_end(in, in->head, end);
    in->head++;
    if (end)
        in->committed = in->head;
}

void ldisc_flush_input(struct tty *tty)
{
    struct tty_input *in = &tty->input;

    in->read = in->committed = in->head;
    tty->literal_next = false;
}

/* ------------------------------------------------------------- line editing -- */

/* The width on the screen of the line that is being typed, up to `end`. */
static u32 line_width(struct tty *tty, u32 end)
{
    struct tty_input *in = &tty->input;
    u32 column = tty->line_column;

    for (u32 pos = in->committed; pos != end; pos++) {
        u8 c = *slot(in, pos);

        if (c == '\t')
            column += TAB_WIDTH - column % TAB_WIDTH;
        else if (is_control(c))
            column += shown_as_caret(tty, c) ? 2 : 0;
        else if (!is_utf8_tail(c))
            column++;
    }
    return column - tty->line_column;
}

/* Cut the line off at `end`, on the screen too. */
static void erase_to(struct tty *tty, u32 end)
{
    u32 width = line_width(tty, tty->input.head) - line_width(tty, end);

    tty->input.head = end;
    while (has(tty, ECHO) && width-- > 0)
        echo(tty, "\b \b", 3);
}

/* Where the last character starts. */
static u32 last_char(struct tty *tty, u32 end)
{
    struct tty_input *in = &tty->input;

    end--;
    if (tty->termios.c_iflag & IUTF8)
        while (end != in->committed && is_utf8_tail(*slot(in, end)))
            end--;
    return end;
}

/* Where the last word starts. A word is letters, digits, underscores and anything
 * that is not ASCII. */
static u32 last_word(struct tty *tty)
{
    struct tty_input *in = &tty->input;
    u32 end = in->head;
    bool in_word = false;

    while (end != in->committed) {
        u8 c = *slot(in, end - 1);
        bool word = c >= 0x80 || c == '_' || (c >= '0' && c <= '9') ||
                    ((c | 0x20) >= 'a' && (c | 0x20) <= 'z');

        if (in_word && !word)
            break;
        in_word = word;
        end--;
    }
    return end;
}

static void erase(struct tty *tty, u8 c, u32 end)
{
    if (end == tty->input.head)
        return;
    if (has(tty, ECHOE)) {
        erase_to(tty, end);
        return;
    }
    tty->input.head = end;
    if (has(tty, ECHO))
        echo_char(tty, c);
}

static void kill_line(struct tty *tty, u8 c)
{
    struct tty_input *in = &tty->input;

    if (has(tty, ECHOE) && has(tty, ECHOK) && has(tty, ECHOKE)) {
        erase_to(tty, in->committed);
        return;
    }
    in->head = in->committed;
    if (!has(tty, ECHO))
        return;
    echo_char(tty, c);
    if (has(tty, ECHOK))
        echo(tty, "\n", 1);
}

static void reprint(struct tty *tty, u8 c)
{
    struct tty_input *in = &tty->input;

    echo_char(tty, c);
    echo(tty, "\n", 1);
    tty->line_column = tty->column;
    for (u32 pos = in->committed; pos != in->head; pos++)
        echo_char(tty, *slot(in, pos));
}

/* Add an ordinary character to the input. */
static void add_char(struct tty *tty, u8 c, bool end)
{
    struct tty_input *in = &tty->input;

    /* The last place is for the end of the line: without one, nobody could ever
     * read it. */
    if (has(tty, ICANON) && !end && used(in) == TTY_INPUT_SIZE - 1) {
        if (tty->termios.c_iflag & IMAXBEL)
            echo(tty, "\a", 1);
        return;
    }
    if (in->head == in->committed)
        tty->line_column = tty->column;
    if (has(tty, ECHO))
        echo_char(tty, c);
    store(tty, c, end);
}

/* The characters that mean something in canonical mode only. Returns false for one
 * that does not. */
static bool edit_line(struct tty *tty, u8 c)
{
    bool extended = has(tty, IEXTEN);

    if (is_cc(tty, VERASE, c)) {
        if (tty->input.head != tty->input.committed)
            erase(tty, c, last_char(tty, tty->input.head));
    } else if (is_cc(tty, VKILL, c)) {
        kill_line(tty, c);
    } else if (extended && is_cc(tty, VWERASE, c)) {
        erase(tty, c, last_word(tty));
    } else if (extended && is_cc(tty, VREPRINT, c)) {
        if (has(tty, ECHO))
            reprint(tty, c);
    } else if (is_cc(tty, VEOF, c)) {
        store(tty, 0, true);
    } else if (c == '\n') {
        if (has(tty, ECHO) || has(tty, ECHONL))
            echo(tty, "\n", 1);
        store(tty, c, true);
    } else if (is_cc(tty, VEOL, c) || (extended && is_cc(tty, VEOL2, c))) {
        add_char(tty, c, true);
    } else {
        return false;
    }
    return true;
}

/* ------------------------------------------------------------- input --------- */

static int signal_of(const struct tty *tty, u8 c)
{
    if (!has(tty, ISIG))
        return 0;
    if (is_cc(tty, VINTR, c))
        return SIGINT;
    if (is_cc(tty, VQUIT, c))
        return SIGQUIT;
    if (is_cc(tty, VSUSP, c))
        return SIGTSTP;
    return 0;
}

/* The characters that act at once and are never input. */
static bool act_at_once(struct tty *tty, u8 c, int *sig)
{
    u32 iflag = tty->termios.c_iflag;

    if (iflag & IXON) {
        if (is_cc(tty, VSTART, c)) {
            tty->stopped = false;
            return true;
        }
        if (is_cc(tty, VSTOP, c)) {
            tty->stopped = true;
            return true;
        }
        if (iflag & IXANY)
            tty->stopped = false;
    }
    *sig = signal_of(tty, c);
    if (!*sig)
        return false;
    if (!has(tty, NOFLSH))
        ldisc_flush_input(tty);
    tty->stopped = false;
    if (has(tty, ECHO))
        echo_char(tty, c);
    return true;
}

/* A line that is still being typed always has room, because add_char() leaves the
 * last place free. Anything else has to wait for a reader. */
bool ldisc_has_room(const struct tty *tty)
{
    const struct tty_input *in = &tty->input;

    if (!has(tty, ICANON))
        return used(in) < TTY_INPUT_SIZE;
    return in->committed == in->read || used(in) < TTY_INPUT_SIZE - 1;
}

/* Map, edit and store a byte that is input. There is room for it. */
static void take_input(struct tty *tty, u8 c)
{
    u32 iflag = tty->termios.c_iflag;

    if (tty->literal_next) {
        tty->literal_next = false;
        add_char(tty, c, false);
        return;
    }
    if (c == '\r') {
        if (iflag & IGNCR)
            return;
        if (iflag & ICRNL)
            c = '\n';
    } else if (c == '\n' && (iflag & INLCR)) {
        c = '\r';
    }
    if (has(tty, IEXTEN) && has(tty, ICANON) && is_cc(tty, VLNEXT, c)) {
        tty->literal_next = true;
        if (has(tty, ECHO) && has(tty, ECHOCTL))
            echo(tty, "^\b", 2);
        return;
    }
    if (has(tty, ICANON) && edit_line(tty, c))
        return;
    add_char(tty, c, false);
}

int ldisc_input(struct tty *tty, u8 c, bool *full)
{
    int sig = 0;

    *full = false;
    if (tty->termios.c_iflag & ISTRIP)
        c &= 0x7f;
    if (!tty->literal_next && act_at_once(tty, c, &sig))
        return sig;
    if (ldisc_has_room(tty))
        take_input(tty, c);
    else
        *full = true;
    return 0;
}

/* ------------------------------------------------------------- reading ------- */

size_t ldisc_available(const struct tty *tty)
{
    const struct tty_input *in = &tty->input;

    return (has(tty, ICANON) ? in->committed : in->head) - in->read;
}

bool ldisc_readable(const struct tty *tty)
{
    const u8 *cc = tty->termios.c_cc;
    size_t enough = 1;

    /* With VTIME set, one byte is enough for the read to end by itself. */
    if (!has(tty, ICANON) && !cc[VTIME])
        enough = MAX((size_t)cc[VMIN], (size_t)1);
    return ldisc_available(tty) >= enough;
}

size_t ldisc_take(struct tty *tty, u8 *buf, size_t count)
{
    struct tty_input *in = &tty->input;
    bool canonical = has(tty, ICANON);
    size_t n = 0;

    count = MIN(count, ldisc_available(tty));
    while (n < count) {
        bool end = canonical && is_end(in, in->read);
        u8 c = *slot(in, in->read++);

        if (end && c == 0)
            return n;
        buf[n++] = c;
        if (end)
            return n;
    }
    /* A VEOF right after the last byte ended this line. Left there, it would be an
     * end of file for the next read. */
    if (canonical && n && in->read != in->committed && is_eof_mark(in, in->read))
        in->read++;
    return n;
}

/* ------------------------------------------------------------- settings ------ */

/*
 * What is in the buffer stays when the mode changes. Raw bytes go through canonical
 * mode as if they had just been typed, so that a command typed ahead of a program
 * is a normal line for it. For raw mode, only the end-of-file marks have to go.
 */
static void change_mode(struct tty *tty, bool canonical)
{
    struct tty_input *in = &tty->input;
    u32 pos = in->read;
    u32 end = in->head;

    /* The bytes are stored again from the start of the buffer. Every byte gives one
     * at most, so this never overtakes the reading. */
    in->head = in->committed = pos;
    tty->literal_next = false;
    for (; pos != end; pos++) {
        u8 c = *slot(in, pos);

        if (canonical)
            take_input(tty, c);
        else if (!is_eof_mark(in, pos))
            store(tty, c, false);
    }
}

void ldisc_set_termios(struct tty *tty, const struct termios *t)
{
    bool was_canonical = has(tty, ICANON);

    tty->termios = *t;
    if (has(tty, ICANON) != was_canonical)
        change_mode(tty, !was_canonical);
    if (!(t->c_iflag & IXON))
        tty->stopped = false;
}
