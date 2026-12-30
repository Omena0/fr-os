/*
 * lineedit.c — a small raw-terminal line editor.
 *
 * The terminal has no line discipline: read() returns raw bytes. This editor
 * owns echo, a block cursor, insertion in the middle, Backspace, Ctrl+W /
 * Ctrl+Backspace word delete, Left/Right, Home/End and Delete.
 *
 * The block cursor is an inverse-video character rather than the hardware
 * cursor because the framebuffer console has no visible cursor. The real
 * terminal cursor is hidden while editing so the serial and framebuffer
 * backends look the same.
 *
 * Kept separate from init so a future shell, debugger or other interactive
 * program can link the same editor.
 */
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include "lineedit.h"

/* Command history. A small fixed ring of complete lines; Up/Down walk it, and
 * the in-progress line is parked in a draft slot while walking so Down past
 * the newest entry brings it back. */
#define HIST_MAX       32
#define HIST_LINE_MAX  512

static char hist[HIST_MAX][HIST_LINE_MAX];
static char hist_draft[HIST_LINE_MAX];
static int hist_count;          /* number of committed entries */
static int hist_cursor;         /* 0..hist_count, hist_count = fresh line */
static bool draft_held;         /* the draft slot holds the fresh line */

static void line_draw_plain(const char *prompt, const char *line, size_t len)
{
    fputs("\r", stdout);
    fputs(prompt, stdout);
    fwrite(line, 1, len, stdout);
    fputs("\033[K", stdout);
    fflush(stdout);
}

static void line_redraw(const char *prompt, const char *line, size_t len,
                        size_t pos)
{
    fputs("\r", stdout);
    fputs(prompt, stdout);
    for (size_t i = 0; i < len; i++) {
        if (i == pos)
            printf("\033[7m%c\033[0m", line[i]);
        else
            putchar(line[i]);
    }
    if (pos == len)
        fputs("\033[7m \033[0m", stdout);
    fputs("\033[K", stdout);
    fflush(stdout);
}

static void line_delete(char *line, size_t *len, size_t *pos,
                        size_t from, size_t to)
{
    if (to > *len)
        to = *len;
    if (from >= to)
        return;
    memmove(line + from, line + to, *len - to);
    *len -= to - from;
    line[*len] = '\0';
    if (*pos >= to)
        *pos -= to - from;
    else if (*pos > from)
        *pos = from;
}

static void hist_commit(const char *line, size_t len)
{
    if (len == 0)
        return;
    if (len >= HIST_LINE_MAX)
        len = HIST_LINE_MAX - 1;
    /* Skip a repeat of the newest entry. */
    if (hist_count > 0 && strcmp(hist[hist_count - 1], line) == 0)
        return;
    if (hist_count < HIST_MAX) {
        memcpy(hist[hist_count], line, len);
        hist[hist_count][len] = '\0';
        hist_count++;
    } else {
        /* Ring full: drop the oldest and shift. */
        memmove(hist[0], hist[1], sizeof(hist[0]) * (HIST_MAX - 1));
        memcpy(hist[HIST_MAX - 1], line, len);
        hist[HIST_MAX - 1][len] = '\0';
    }
    hist_cursor = hist_count;
    draft_held = false;
}

/* Load a history entry into the edit buffer, resetting the cursor to the end,
 * and redraw. `hist[hist_cursor]` is the entry to show. */
static void hist_load(char *line, size_t *len, size_t *pos, const char *prompt)
{
    size_t n = strnlen(hist[hist_cursor], HIST_LINE_MAX - 1);

    memcpy(line, hist[hist_cursor], n);
    line[n] = '\0';
    *len = n;
    *pos = n;
    line_redraw(prompt, line, *len, *pos);
}

/* Move one word left: back over the separator, then the word itself, stopping
 * on a UTF-8 character boundary like the word delete does. */
static void line_word_left(const char *line, size_t *pos)
{
    size_t p = *pos;

    while (p > 0 && line[p - 1] == ' ')
        p--;
    while (p > 0 && (line[p - 1] & 0xC0) == 0x80)
        p--;
    while (p > 0 && line[p - 1] != ' ')
        p--;
    *pos = p;
}

/* Move one word right: skip the separator, then the word, and land on a
 * UTF-8 character boundary at the start of the following word. */
static void line_word_right(const char *line, size_t len, size_t *pos)
{
    size_t p = *pos;

    while (p < len && line[p] == ' ')
        p++;
    while (p < len && line[p] != ' ')
        p++;
    while (p < len && (line[p] & 0xC0) == 0x80)
        p++;
    *pos = p;
}

static int read_byte(void)
{
    unsigned char c;

    return read(0, &c, 1) == 1 ? (int)c : -1;
}

/* Consume a CSI sequence (after ESC [). Returns false on EOF. */
static bool handle_csi(char *line, size_t *len, size_t *pos,
                       const char *prompt)
{
    int params[4] = { 0, 0, 0, 0 };
    int np = 0;
    int v = 0;
    bool have = false;

    for (;;) {
        int c = read_byte();

        if (c < 0)
            return false;
        if (c >= '0' && c <= '9') {
            v = v * 10 + (c - '0');
            have = true;
            continue;
        }
        if (c == ';') {
            if (np < 4)
                params[np++] = have ? v : 0;
            v = 0;
            have = false;
            continue;
        }
        if (np < 4)
            params[np++] = have ? v : 0;

        if (c == '~') {
            int p = params[0];

            if (p == 3 && *pos < *len) {            /* Delete */
                line_delete(line, len, pos, *pos, *pos + 1);
                line_redraw(prompt, line, *len, *pos);
            } else if (p == 1) {                    /* Home */
                *pos = 0;
                line_redraw(prompt, line, *len, *pos);
            } else if (p == 4) {                    /* End */
                *pos = *len;
                line_redraw(prompt, line, *len, *pos);
            } else if ((p == 127 || p == 8) && np >= 2 && params[1] == 5) {
                /* Ctrl+Backspace in modifyOtherKeys form. */
                size_t from = *pos;

                while (from > 0 && line[from - 1] == ' ')
                    from--;
                while (from > 0 && line[from - 1] != ' ')
                    from--;
                line_delete(line, len, pos, from, *pos);
                line_redraw(prompt, line, *len, *pos);
            }
        } else if (c == 'A' || c == 'B') {
            /* Up/Down: walk the command history. The first time Up is pressed
             * from a fresh line, park the in-progress text in the draft slot
             * so Down past the newest entry restores it. */
            if (!hist_count)
                goto csi_done;

            if (hist_cursor == hist_count && !draft_held) {
                size_t d = *len < HIST_LINE_MAX - 1 ? *len
                                                    : HIST_LINE_MAX - 1;

                memcpy(hist_draft, line, d);
                hist_draft[d] = '\0';
                draft_held = true;
            }

            if (c == 'A' && hist_cursor > 0) {
                hist_cursor--;
            } else if (c == 'B' && hist_cursor < hist_count) {
                hist_cursor++;
            }

            if (hist_cursor == hist_count) {
                if (draft_held) {
                    size_t n = strlen(hist_draft);

                    memcpy(line, hist_draft, n);
                    line[n] = '\0';
                    *len = n;
                    *pos = n;
                    line_redraw(prompt, line, *len, *pos);
                }
            } else {
                hist_load(line, len, pos, prompt);
            }
        } else if (c == 'C') {
            /* Ctrl modifier (param 1;5 or lone 5) moves one word right. */
            bool ctrl = (np >= 2 && params[1] == 5) ||
                        (np == 1 && params[0] == 5);

            if (ctrl)
                line_word_right(line, *len, pos);
            else if (*pos < *len)
                (*pos)++;
            line_redraw(prompt, line, *len, *pos);
        } else if (c == 'D') {
            bool ctrl = (np >= 2 && params[1] == 5) ||
                        (np == 1 && params[0] == 5);

            if (ctrl)
                line_word_left(line, pos);
            else if (*pos > 0)
                (*pos)--;
            line_redraw(prompt, line, *len, *pos);
        } else if (c == 'H') {
            *pos = 0;
            line_redraw(prompt, line, *len, *pos);
        } else if (c == 'F') {
            *pos = *len;
            line_redraw(prompt, line, *len, *pos);
        }
csi_done:
        return true;
    }
}

int line_edit(const char *prompt, char *line, size_t max)
{
    size_t len = 0, pos = 0;

    line[0] = '\0';
    fputs("\033[?25l", stdout);
    line_redraw(prompt, line, len, pos);

    for (;;) {
        int c = read_byte();

        if (c < 0) {
            line_draw_plain(prompt, line, len);
            fputs("\033[0m\033[?25h\n", stdout);
            fflush(stdout);
            return -1;
        }
        if (c == '\r' || c == '\n') {
            line_draw_plain(prompt, line, len);
            fputs("\033[0m\033[?25h\n", stdout);
            fflush(stdout);
            hist_commit(line, len);
            return (int)len;
        }
        if (c == '\b' || c == 0x7f) {                /* Backspace */
            if (pos > 0) {
                size_t from = pos - 1;
                /* Back up over continuation bytes (0x80-0xBF) to find
                 * the start of the UTF-8 character (the lead byte, which
                 * is anything else). Deleting byte by byte would leave a
                 * dangling lead byte that renders as U+FFFD. */
                while (from > 0 && (line[from] & 0xC0) == 0x80)
                    from--;
                line_delete(line, &len, &pos, from, pos);
                line_redraw(prompt, line, len, pos);
            }
            continue;
        }
        if (c == 0x17) {  /* Ctrl+W / Ctrl+Backspace */
            size_t from = pos;

            while (from > 0 && line[from - 1] == ' ')
                from--;
            /* Back up over UTF-8 continuation bytes so the deleted word
             * ends at a character boundary, not mid-code-point. */
            while (from > 0 && (line[from - 1] & 0xC0) == 0x80)
                from--;
            while (from > 0 && line[from - 1] != ' ')
                from--;
            line_delete(line, &len, &pos, from, pos);
            line_redraw(prompt, line, len, pos);
            continue;
        }
        if (c == 0x1b) {
            int c1 = read_byte();

            if (c1 < 0) {
                fputs("\033[0m\033[?25h\n", stdout);
                return -1;
            }
            if (c1 == '[') {
                if (!handle_csi(line, &len, &pos, prompt)) {
                    fputs("\033[0m\033[?25h\n", stdout);
                    return -1;
                }
            } else if (c1 == 'O') {
                int c2 = read_byte();

                if (c2 == 'C' && pos < len) {
                    pos++;
                    line_redraw(prompt, line, len, pos);
                } else if (c2 == 'D' && pos > 0) {
                    pos--;
                    line_redraw(prompt, line, len, pos);
                } else if (c2 == 'H') {
                    pos = 0;
                    line_redraw(prompt, line, len, pos);
                } else if (c2 == 'F') {
                    pos = len;
                    line_redraw(prompt, line, len, pos);
                }
            }
            continue;
        }
        if (c < 0x20)
            continue;
        if (len + 1 >= max)
            continue;
        memmove(line + pos + 1, line + pos, len - pos);
        line[pos] = (char)c;
        len++;
        pos++;
        line[len] = '\0';
        line_redraw(prompt, line, len, pos);
    }
}
