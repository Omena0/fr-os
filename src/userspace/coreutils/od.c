/*
 * od.c - show files as numbers.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define FORMATS_MAX 16
#define COLUMNS_DEFAULT 16

/* One of the lines that each block of bytes gets. */
struct format {
    char type;                  /* a, c, d, f, o, u or x */
    size_t size;                /* bytes of one value */
    int width;                  /* columns of one value, without the space */
    bool text;                  /* and the characters at the end */
};

static struct format formats[FORMATS_MAX];
static int format_count;
static const char *radix = "o";
static long skip, limit = -1, columns = COLUMNS_DEFAULT;
static bool repeat;             /* also lines that are the same */

static void add_formats(const char *text);

static const struct arg_option options[] = {
    ARG_STRING('A', "address-radix", &radix, "RADIX", "the addresses in o, d or x, or none with n"),
    ARG_CALL('t', "format", add_formats, "TYPE", "a (names), c (characters), d, u, o, x or f, with "
             "the bytes of one value, and z for the text"),
    ARG_NUMBER('j', "skip-bytes", &skip, "BYTES", "start here"),
    ARG_NUMBER('N', "read-bytes", &limit, "BYTES", "only so many"),
    ARG_NUMBER('w', "width", &columns, "BYTES", "so many in each line"),
    ARG_FLAG('v', "output-duplicates", &repeat, "all lines, and no * for those that are the same"),
    ARG_SHORT('a', NULL, add_formats, "a", "the same as -t a"),
    ARG_SHORT('b', NULL, add_formats, "o1", "the same as -t o1"),
    ARG_SHORT('c', NULL, add_formats, "c", "the same as -t c"),
    ARG_SHORT('d', NULL, add_formats, "u2", "the same as -t u2"),
    ARG_SHORT('f', NULL, add_formats, "f4", "the same as -t f4"),
    ARG_SHORT('i', NULL, add_formats, "d4", "the same as -t d4"),
    ARG_SHORT('l', NULL, add_formats, "d8", "the same as -t d8"),
    ARG_SHORT('o', NULL, add_formats, "o2", "the same as -t o2"),
    ARG_SHORT('s', NULL, add_formats, "d2", "the same as -t d2"),
    ARG_SHORT('x', NULL, add_formats, "x2", "the same as -t x2"),
    ARG_END
};

static const struct arg_program program = {
    .name = "od", .operands = "[file...]", .summary = "Show files as numbers.",
    .options = options, .failure = 1,
};

/* ---------------------------------------------------------------- formats ---- */

static int width_of(char type, size_t size)
{
    switch (type) {
    case 'a': case 'c': return 3;
    case 'f': return size == 4 ? 15 : 24;
    case 'x': return (int)size * 2;
    case 'o': return (int)(size * 8 + 2) / 3;
    case 'u': return size == 1 ? 3 : size == 2 ? 5 : size == 4 ? 10 : 20;
    default:  return size == 1 ? 4 : size == 2 ? 6 : size == 4 ? 11 : 20;
    }
}

/* A size in bytes, or a letter for a type of C. Returns 0 if there is none. */
static size_t parse_size(const char **text, char type)
{
    static const struct {
        char letter;
        size_t size;
    } integers[] = { { 'C', 1 }, { 'S', sizeof(short) }, { 'I', sizeof(int) },
                     { 'L', sizeof(long) } },
      floats[] = { { 'F', sizeof(float) }, { 'D', sizeof(double) } };
    size_t count = type == 'f' ? 2 : 4;

    for (size_t i = 0; i < count; i++) {
        if (**text == (type == 'f' ? floats : integers)[i].letter) {
            ++*text;
            return (type == 'f' ? floats : integers)[i].size;
        }
    }
    return isdigit((unsigned char)**text) ? strtoul(*text, (char **)text, 10) : 0;
}

/* Several can follow each other: x1zc. */
static void add_formats(const char *text)
{
    const char *all = text;

    while (*text) {
        struct format f = { .type = *text++, .size = 1 };

        if (!strchr("acdfoux", f.type))
            args_fail(&program, "%s: there is no type %c", all, f.type);
        if (f.type != 'a' && f.type != 'c') {
            f.size = parse_size(&text, f.type);
            if (!f.size)
                f.size = f.type == 'f' ? sizeof(double) : sizeof(int);
            if ((f.size != 1 && f.size != 2 && f.size != 4 && f.size != 8) ||
                (f.type == 'f' && f.size < 4))
                args_fail(&program, "%s: there are no values of %zu bytes", all, f.size);
        }
        f.width = width_of(f.type, f.size);
        if (*text == 'z') {
            f.text = true;
            text++;
        }
        if (format_count == FORMATS_MAX)
            args_fail(&program, "these are too many types");
        formats[format_count++] = f;
    }
}

/* ----------------------------------------------------------------- values ---- */

static const char *name_of(unsigned char c)
{
    static const char names[][4] = {
        "nul", "soh", "stx", "etx", "eot", "enq", "ack", "bel", "bs", "ht", "nl", "vt", "ff",
        "cr", "so", "si", "dle", "dc1", "dc2", "dc3", "dc4", "nak", "syn", "etb", "can", "em",
        "sub", "esc", "fs", "gs", "rs", "us", "sp",
    };
    static char letter[2];

    c &= 0x7F;
    if (c <= ' ')
        return names[c];
    *letter = (char)c;
    return c == 0x7F ? "del" : letter;
}

static const char *character_of(unsigned char c)
{
    static const char escapes[] = "0......abtnvfr";
    static char text[4];

    if (c < sizeof(escapes) - 1 && escapes[c] != '.')
        snprintf(text, sizeof(text), "\\%c", escapes[c]);
    else
        snprintf(text, sizeof(text), isprint(c) ? "%c" : "%03o", c);
    return text;
}

/* With as few digits as it takes to read the same value again. */
static void format_float(char *out, size_t size, double value, bool is_single)
{
    for (int digits = is_single ? 6 : 15; digits <= (is_single ? 9 : 17); digits++) {
        snprintf(out, size, "%.*g", digits, value);
        if (is_single ? strtof(out, NULL) == (float)value : strtod(out, NULL) == value)
            break;
    }
}

static void print_value(const struct format *f, const unsigned char *bytes, int width)
{
    uint64_t value = 0;
    char text[40];

    memcpy(&value, bytes, f->size);         /* the lowest byte is the first */
    switch (f->type) {
    case 'a': printf("%*s", width, name_of(*bytes)); return;
    case 'c': printf("%*s", width, character_of(*bytes)); return;
    case 'u': printf("%*llu", width, (unsigned long long)value); return;
    case 'd': {
        unsigned unused = 64 - (unsigned)f->size * 8;

        printf("%*lld", width, (long long)(value << unused) >> unused);
        return;
    }
    case 'f':
        if (f->size == sizeof(float)) {
            float number;

            memcpy(&number, bytes, sizeof(number));
            format_float(text, sizeof(text), number, true);
        } else {
            double number;

            memcpy(&number, bytes, sizeof(number));
            format_float(text, sizeof(text), number, false);
        }
        break;
    default:
        snprintf(text, sizeof(text), f->type == 'x' ? "%0*llx" : "%0*llo", f->width,
                 (unsigned long long)value);
    }
    printf("%*s", width, text);
}

/* ------------------------------------------------------------------ lines ---- */

static void print_address(uintmax_t address)
{
    if (*radix != 'n')
        printf(*radix == 'x' ? "%06jx" : *radix == 'd' ? "%07ju" : "%07jo", address);
}

/* The space that a line needs in all: that of the widest format. */
static int line_width(void)
{
    int widest = 0;

    for (int i = 0; i < format_count; i++) {
        int width = (formats[i].width + 1) * (int)(columns / (long)formats[i].size);

        widest = width > widest ? width : widest;
    }
    return widest;
}

/* `length` is less than `columns` for the last one, and the rest of `block` is 0. The values of
 * each format are spread over the whole width, so that they are below each other. */
static void print_block(uintmax_t address, const unsigned char *block, size_t length)
{
    int whole = line_width();

    for (int i = 0; i < format_count; i++) {
        const struct format *f = &formats[i];
        int count = (int)(columns / (long)f->size), extra = whole - f->width * count;
        int used = (int)((length + f->size - 1) / f->size), before = extra;

        if (!i)
            print_address(address);
        else
            printf("%*s", *radix == 'n' ? 0 : *radix == 'x' ? 6 : 7, "");
        for (int n = 0; n < count; n++) {
            int after = (int)((long)extra * (count - n - 1) / count);

            if (n < used)
                print_value(f, block + (size_t)n * f->size, f->width + before - after);
            else if (f->text)
                printf("%*s", f->width + before - after, "");
            before = after;
        }
        if (f->text) {
            fputs("  >", stdout);
            for (size_t n = 0; n < length; n++)
                putchar(isprint(block[n]) ? block[n] : '.');
            putchar('<');
        }
        putchar('\n');
    }
}

/* ------------------------------------------------------------------ input ---- */

static char **names;
static int names_left, status;
static FILE *input;
static bool opened;             /* there was at least one that can be read */

/* The next byte of all files together. */
static int next_byte(void)
{
    for (;;) {
        const char *name;
        int c;

        if (input) {
            c = getc(input);
            if (c != EOF)
                return c;
            if (ferror(input)) {
                cu_perror("od", names[-1]);
                status = 1;
            }
            if (input != stdin)
                fclose(input);
            input = NULL;
        }
        if (!names_left)
            return EOF;
        names_left--;
        name = *names++;
        input = strcmp(name, "-") ? fopen(name, "r") : stdin;
        if (!input) {
            cu_perror("od", name);
            status = 1;
        }
        opened |= input != NULL;
    }
}

static size_t read_block(unsigned char *block)
{
    size_t length = 0;

    memset(block, 0, (size_t)columns);
    while (length < (size_t)columns && limit) {
        int c = next_byte();

        if (c == EOF)
            break;
        block[length++] = (unsigned char)c;
        if (limit > 0)
            limit--;
    }
    return length;
}

static void check_options(void)
{
    if (strlen(radix) != 1 || !strchr("odxn", *radix))
        args_fail(&program, "%s is not one of o, d, x and n", radix);
    if (!format_count)
        add_formats("o2");
    for (int i = 0; i < format_count; i++)
        if (!columns || columns > 1L << 20 || columns % (long)formats[i].size)
            args_fail(&program, "values of %zu bytes do not fit in lines of %ld",
                      formats[i].size, columns);
}

int main(int argc, char **argv)
{
    static char *standard_input[] = { "-", NULL };
    unsigned char *block, *previous;
    uintmax_t address = 0;
    bool any = false, hidden = false;
    size_t length;

    names_left = args_parse(&program, argc, &argv);
    names = argv;
    if (!names_left) {
        names = standard_input;
        names_left = 1;
    }
    check_options();
    for (; address < (uintmax_t)skip; address++) {
        if (next_byte() == EOF) {
            fprintf(stderr, "od: there are less than %ld bytes\n", skip);
            return 1;
        }
    }

    block = cu_allocate((size_t)columns);
    previous = cu_allocate((size_t)columns);
    while ((length = read_block(block)) > 0) {
        unsigned char *swap = previous;

        if (any && !repeat && length == (size_t)columns && !memcmp(block, previous, length)) {
            if (!hidden)
                puts("*");
            hidden = true;
        } else {
            print_block(address, block, length);
            hidden = false;
        }
        any = true;
        address += length;
        previous = block;
        block = swap;
    }
    if ((opened || !status) && *radix != 'n') {
        print_address(address);
        putchar('\n');
    }
    free(block);
    free(previous);
    return cu_finish("od", status, 1);
}
