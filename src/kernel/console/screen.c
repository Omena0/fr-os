/*
 * screen.c - the text on the screen, and drawing it. See screen.h.
 */
#include <console.h>
#include <display.h>
#include <io.h>
#include <kstring.h>
#include <tty.h>
#include <vmm.h>
#include "color.h"
#include "screen.h"

extern const u8 font8x16[256][16];
#define FONT_WIDTH      8u
#define FONT_HEIGHT     16u

/* The text mode of a VGA card, for when there is nothing better. */
#define TEXT_MEMORY     0xB8000u
#define TEXT_COLUMNS    80u
#define TEXT_ROWS       25u
#define CRTC_PORT       0x3D4
#define CRTC_NO_CURSOR  0x200A          /* register 0x0A, and its bit 5 */

struct console_grid {
    u32 columns, rows;
    size_t size;                        /* of each of the three */
    struct cell *cells;                 /* the text */
    struct cell *hidden;                /* and that of the other screen */
    struct cell *drawn;                 /* what is on the screen */
};

static struct console_grid *grid;       /* NULL before there is a screen */
static u32 changed_from, changed_to;    /* rows that may have to be drawn */
static struct { u32 x, y; bool visible; } cursor;
static bool blink_visible = true;
static bool on_alternate;
static u32 hidden_row;                  /* where the cursor was on the other screen */

/* ------------------------------------------------------------- drawing ----- */

static void draw_text_mode(u32 x, u32 y, u8 character, u32 foreground, u32 background)
{
    volatile u16 *memory = vmm_boot_ptr(TEXT_MEMORY);

    if (character >= 0x7F)              /* it has a font of its own */
        character = '?';
    memory[y * TEXT_COLUMNS + x] =
        (u16)(color_vga_attribute(foreground, background) << 8 | character);
}

static u32 to_pixel(const struct surface *s, u32 rgb)
{
    if (s->bpp != 32)
        return rgb;
    return (rgb >> 16 & 0xFF) << s->red_shift | (rgb >> 8 & 0xFF) << s->green_shift |
           (rgb & 0xFF) << s->blue_shift;
}

/* The pixels of one row of a character, from the highest bit on. */
static u8 glyph_row(const u8 *glyph, u32 row, u16 style)
{
    if ((style & STYLE_UNDERLINE && row == FONT_HEIGHT - 1) ||
        (style & STYLE_STRIKE && row == FONT_HEIGHT / 2) || (style & STYLE_OVERLINE && row == 0))
        return 0xFF;
    return style & STYLE_ITALIC ? (u8)(glyph[row] >> (FONT_HEIGHT - 1 - row) / 6) : glyph[row];
}

static void draw_pixels(const struct surface *s, u32 x, u32 y, const struct cell *cell,
                        u32 foreground, u32 background)
{
    const u8 *glyph = font8x16[(u8)cell->character];
    u32 bytes = s->bpp / 8;
    u8 *line = s->pixels + (size_t)y * FONT_HEIGHT * s->pitch + (size_t)x * FONT_WIDTH * bytes;

    foreground = to_pixel(s, foreground);
    background = to_pixel(s, background);
    for (u32 row = 0; row < FONT_HEIGHT; row++, line += s->pitch) {
        u8 bits = glyph_row(glyph, row, cell->style);

        for (u32 i = 0; i < FONT_WIDTH; i++) {
            u32 pixel = bits & 0x80 >> i ? foreground : background;

            if (bytes == 4) {
                ((u32 *)line)[i] = pixel;
            } else {
                line[i * 3] = (u8)pixel;
                line[i * 3 + 1] = (u8)(pixel >> 8);
                line[i * 3 + 2] = (u8)(pixel >> 16);
            }
        }
    }
}

static void draw(u32 x, u32 y, const struct cell *cell)
{
    const struct surface *s = display_surface();
    u32 foreground = cell->foreground, background = cell->background;

    color_resolve(&foreground, &background, cell->style);
    if (s)
        draw_pixels(s, x, y, cell, foreground, background);
    else
        draw_text_mode(x, y, (u8)cell->character, foreground, background);
}

static bool same(const struct cell *a, const struct cell *b)
{
    return !memcmp(a, b, sizeof(*a));
}

static void touch(u32 from, u32 to)
{
    changed_from = MIN(changed_from, from);
    changed_to = MAX(changed_to, to);
}

void screen_update(void)
{
    u32 left = ~0u, right = 0, top = ~0u, bottom = 0;

    /* What a program has drawn stays until it is done. */
    if (!grid || tty_screen_owned())
        return;
    for (u32 y = changed_from; y < changed_to; y++) {
        for (u32 x = 0; x < grid->columns; x++) {
            size_t i = (size_t)y * grid->columns + x;
            struct cell cell = grid->cells[i];

            if (cursor.visible && x == cursor.x && y == cursor.y)
                cell.style |= STYLE_CURSOR;
            if (cell.style & STYLE_BLINK && !blink_visible)
                cell.style |= STYLE_HIDDEN;
            if (same(&cell, &grid->drawn[i]))
                continue;
            grid->drawn[i] = cell;
            draw(x, y, &cell);
            left = MIN(left, x);
            right = MAX(right, x + 1);
            top = MIN(top, y);
            bottom = y + 1;
        }
    }
    changed_from = grid->rows;
    changed_to = 0;
    if (right)
        display_flush(&(struct rect){
            .x = left * FONT_WIDTH, .y = top * FONT_HEIGHT,
            .width = (right - left) * FONT_WIDTH, .height = (bottom - top) * FONT_HEIGHT,
        });
}

void screen_forget(void)
{
    if (!grid)
        return;
    /* No cell of the text is like this. */
    memset(grid->drawn, 0xFF, grid->size);
    touch(0, grid->rows);
}

void screen_set_blink(bool visible)
{
    if (!grid || visible == blink_visible)
        return;
    blink_visible = visible;
    for (size_t i = 0; i < (size_t)grid->columns * grid->rows; i++)
        if (grid->cells[i].style & STYLE_BLINK)
            touch((u32)(i / grid->columns), (u32)(i / grid->columns) + 1);
}

/* ------------------------------------------------------------ the text ----- */

u32 screen_columns(void)
{
    return grid ? grid->columns : 0;
}

u32 screen_rows(void)
{
    return grid ? grid->rows : 0;
}

static struct cell *cell_at(u32 x, u32 y)
{
    return &grid->cells[(size_t)y * grid->columns + x];
}

void screen_put(u32 x, u32 y, const struct cell *cell)
{
    *cell_at(x, y) = *cell;
    touch(y, y + 1);
}

void screen_fill(u32 x, u32 y, u32 count, const struct cell *cell)
{
    struct cell *to = cell_at(x, y);

    if (!count)
        return;
    for (u32 i = 0; i < count; i++)
        to[i] = *cell;
    touch(y, y + (x + count - 1) / grid->columns + 1);
}

void screen_scroll(u32 top, u32 bottom, int count, const struct cell *cell)
{
    u32 rows = bottom - top, n = MIN((u32)(count < 0 ? -count : count), rows);
    size_t kept = (size_t)(rows - n) * grid->columns * sizeof(struct cell);

    if (count > 0) {
        memmove(cell_at(0, top), cell_at(0, top + n), kept);
        screen_fill(0, bottom - n, n * grid->columns, cell);
    } else {
        memmove(cell_at(0, top + n), cell_at(0, top), kept);
        screen_fill(0, top, n * grid->columns, cell);
    }
    touch(top, bottom);
}

void screen_shift(u32 x, u32 y, int count, const struct cell *cell)
{
    u32 cells = grid->columns - x, n = MIN((u32)(count < 0 ? -count : count), cells);
    size_t kept = (size_t)(cells - n) * sizeof(struct cell);

    if (count > 0) {
        memmove(cell_at(x, y), cell_at(x + n, y), kept);
        screen_fill(grid->columns - n, y, n, cell);
    } else {
        memmove(cell_at(x + n, y), cell_at(x, y), kept);
        screen_fill(x, y, n, cell);
    }
    touch(y, y + 1);
}

void screen_select(bool alternate)
{
    struct cell *cells = grid->cells;

    if (alternate == on_alternate)
        return;
    on_alternate = alternate;
    hidden_row = cursor.y;
    grid->cells = grid->hidden;
    grid->hidden = cells;
    touch(0, grid->rows);
}

void screen_set_cursor(u32 x, u32 y, bool visible)
{
    if (!grid || (x == cursor.x && y == cursor.y && visible == cursor.visible))
        return;
    if (cursor.y < grid->rows)
        touch(cursor.y, cursor.y + 1);
    cursor.x = x;
    cursor.y = y;
    cursor.visible = visible;
    touch(y, y + 1);
}

/* ------------------------------------------------------- another display --- */

struct console_grid *console_grid_create(const struct surface *s)
{
    struct console_grid *g = kmalloc_zeroed(sizeof(*g));

    if (!g)
        return NULL;
    g->columns = s ? s->width / FONT_WIDTH : TEXT_COLUMNS;
    g->rows = s ? s->height / FONT_HEIGHT : TEXT_ROWS;
    g->size = (size_t)g->columns * g->rows * sizeof(struct cell);
    if (g->size) {
        g->cells = kmalloc(g->size);
        g->hidden = kmalloc(g->size);
        g->drawn = kmalloc(g->size);
    }
    if (!g->cells || !g->hidden || !g->drawn) {
        console_grid_free(g);
        return NULL;
    }
    return g;
}

void console_grid_free(struct console_grid *g)
{
    if (!g)
        return;
    kfree(g->cells, g->size);
    kfree(g->hidden, g->size);
    kfree(g->drawn, g->size);
    kfree(g, sizeof(*g));
}

/* Copy the text of one screen to a grid of another size, without its first `up` rows. */
static void copy_cells(const struct console_grid *to, struct cell *cells,
                       const struct console_grid *from, const struct cell *old, u32 up)
{
    static const struct cell empty = {
        .foreground = COLOR_INDEX(7), .background = COLOR_INDEX(0), .character = ' ',
    };

    for (size_t i = 0; i < (size_t)to->columns * to->rows; i++)
        cells[i] = empty;
    for (u32 y = 0; from && y < to->rows && y + up < from->rows; y++)
        memcpy(&cells[(size_t)y * to->columns], &old[(size_t)(y + up) * from->columns],
               MIN(to->columns, from->columns) * sizeof(struct cell));
}

/* How many rows at the top do not fit, if this one is to stay visible. */
static u32 rows_too_many(const struct console_grid *g, u32 row)
{
    return row >= g->rows ? row - g->rows + 1 : 0;
}

/* Take over the text, with the row of the cursor if not all of it fits. */
struct console_grid *console_grid_use(struct console_grid *g)
{
    struct console_grid *old = grid;
    u32 up = 0, hidden_up = 0;

    grid = g;
    if (!g)
        return old;
    if (!display_surface())
        outw(CRTC_PORT, CRTC_NO_CURSOR);
    if (old) {
        up = rows_too_many(g, cursor.y);
        hidden_up = rows_too_many(g, hidden_row);
        hidden_row -= hidden_up;
    }
    copy_cells(g, g->cells, old, old ? old->cells : NULL, up);
    copy_cells(g, g->hidden, old, old ? old->hidden : NULL, hidden_up);
    changed_from = 0;
    changed_to = g->rows;
    terminal_resized(up, hidden_up);
    screen_forget();
    screen_update();
    return old;
}

/* ------------------------------------------------------- for other files --- */

u32 console_columns(void)
{
    return grid ? grid->columns : TEXT_COLUMNS;
}

u32 console_rows(void)
{
    return grid ? grid->rows : TEXT_ROWS;
}

void console_font_cell(u32 *width, u32 *height)
{
    *width = FONT_WIDTH;
    *height = FONT_HEIGHT;
}
