/*
 * streams.c - scanf() with random formats, and random series of calls on streams, after which
 * the files have to be the same too.
 */
#include "common.h"
#include <unistd.h>

FR(sscanf);
FR(fopen);
FR(fclose);
FR(fread);
FR(fwrite);
FR(fgetc);
FR(fputc);
FR(ungetc);
FR(fseek);
FR(ftell);
FR(feof);
FR(fgets);
FR(fprintf);
FR(fscanf);
FR(fflush);
FR(setvbuf);
FR(fmemopen);
FR(open_memstream);

static void scan(void)
{
    static const char *const conversions[] = {
        "%d", "%i", "%u", "%x", "%o", "%ld", "%hd", "%hhu", "%5d", "%3x", "%*d", "%s", "%4s",
        "%*s", "%c", "%3c", "%[a-z]", "%[^,]", "%[]x]", "%2[0-9]", "%lf", "%f", "%6lf", "%n",
        "%%", "%lx", "%p", "%zu", " ", ",", "x", "%*[a-c]", "%le", "%jd",
    };
    static const char *const inputs[] = {
        "12", "-7", "0x1f", "077", "+3", " ", "  ", "\n", "abc", "x", ",", "3.25", "-1e5", ".5",
        "1e", "0x", "inf", "nan", "infinity", "-", "%", "99999999999999999999", "0", "z9", "]x",
        "1.e2", "0x1.8p1", "12abc", "e", "\t", "a,b", "12345678",
    };
    static _Alignas(16) char a[4][256], b[4][256];
    char format[200] = "", text[200] = "";
    int x, y;

    for (size_t n = 1 + random_below(4); n; n--)
        strcat(format, PICK(conversions));
    for (size_t n = random_below(6); n; n--)
        strcat(text, PICK(inputs));
    memset(a, 0x55, sizeof(a));
    memset(b, 0x55, sizeof(b));
    x = sscanf(text, format, a[0], a[1], a[2], a[3]);
    y = fr_sscanf(text, format, b[0], b[1], b[2], b[3]);
    CHECK(x == y && !memcmp(a, b, sizeof(a)), "sscanf(\"%s\", \"%s\") is %d, and not %d", text,
          format, y, x);
}

/* --------------------------------------------------------------- streams --- */

static char name_a[64], name_b[64];

static void fill(const char *name)
{
    FILE *file = fopen(name, "w");

    for (int i = 0; i < 300; i++)
        fprintf(file, "line %d\n", i);
    fclose(file);
}

static size_t contents(const char *name, char *to, size_t size)
{
    FILE *file = fopen(name, "r");
    size_t n = fread(to, 1, size, file);

    fclose(file);
    return n;
}

static size_t some_length(void)
{
    return random_below(random_below(2) ? 50 : 9000);
}

enum { READ, GETC, GETS, UNGETC, WRITE, PUTC, PRINTF, SEEK, TELL, OPERATIONS };
static const char *const names[] = {
    "fread", "fgetc", "fgets", "ungetc", "fwrite", "fputc", "fprintf", "fseek", "ftell",
};

/* The same on both. False if they differ. `a` is the one of this machine. */
static bool step(int operation, FILE *a, FILE *b)
{
    static char from_a[9000], from_b[9000];
    size_t n = some_length();
    int c = 'A' + (int)random_below(26);

    switch (operation) {
    case READ: {
        size_t x = fread(from_a, 1, n, a), y = fr_fread(from_b, 1, n, b);

        return x == y && !memcmp(from_a, from_b, x);
    }
    case GETC:
        return fgetc(a) == fr_fgetc(b);
    case GETS: {
        int size = 1 + (int)random_below(60);
        char *x = fgets(from_a, size, a), *y = fr_fgets(from_b, size, b);

        return !x == !y && (!x || !strcmp(from_a, from_b));
    }
    case UNGETC: {
        int x = fgetc(a), y = fr_fgetc(b);

        return x == y && (x == EOF || ungetc(c, a) == fr_ungetc(c, b));
    }
    case WRITE: {
        size_t x, y;

        for (size_t i = 0; i < n; i++)
            from_a[i] = (char)('a' + random_below(26));
        if (n > 3)
            from_a[n / 2] = '\n';
        x = fwrite(from_a, 1, n, a);
        y = fr_fwrite(from_a, 1, n, b);
        return x == y;
    }
    case PUTC:
        return fputc(c, a) == fr_fputc(c, b);
    case PRINTF:
        return fprintf(a, "%d-%c\n", (int)n, c) == fr_fprintf(b, "%d-%c\n", (int)n, c);
    case SEEK: {
        int from = (int)random_below(3);
        long by = (long)random_below(3000) * (from == SEEK_END ? -1 : 1) -
                  (from == SEEK_CUR ? 1500 : 0);
        int x = fseek(a, by, from), y = fr_fseek(b, by, from);

        if (x || y) {
            fseek(a, 0, SEEK_SET);
            fr_fseek(b, 0, SEEK_SET);
        }
        return x == y;
    }
    default:
        return ftell(a) == fr_ftell(b);
    }
}

static void series(void)
{
    static const char *const modes[] = { "r", "r+", "w", "w+", "a", "a+" };
    static const int ours[] = { 0, 1, 2 }, theirs[] = { _IOFBF, _IOLBF, _IONBF };
    static char all_a[200000], all_b[200000], buffers[2][64];
    const char *mode = PICK(modes);
    bool reads = *mode == 'r' || mode[1], writes = *mode != 'r' || mode[1], ok = true;
    char log[400] = "";
    int last = SEEK;
    size_t size_a, size_b;
    FILE *a, *b;

    fill(name_a);
    fill(name_b);
    a = fopen(name_a, mode);
    b = fr_fopen(name_b, mode);
    if (!random_below(3)) {
        size_t how = random_below(3), size = how == 2 ? 0 : 64;

        setvbuf(a, buffers[0], theirs[how], size);
        fr_setvbuf(b, buffers[1], ours[how], size);
    }
    for (size_t n = 1 + random_below(12); n && ok; n--) {
        int operation = (int)random_below(OPERATIONS);

        if ((operation <= UNGETC && !reads) || (operation >= WRITE && operation <= PRINTF && !writes))
            continue;
        /* C leaves open what happens without a seek between reading and writing, and where a
         * seek from here goes after ungetc(). */
        if (last == UNGETC && operation >= SEEK)
            continue;
        if (operation < SEEK && last < SEEK && (operation <= UNGETC) != (last <= UNGETC)) {
            long at = last == UNGETC ? 0 : ftell(a);

            fseek(a, at, SEEK_SET);
            fr_fseek(b, at, SEEK_SET);
        }
        ok = step(operation, a, b) && !feof(a) == !fr_feof(b);
        sprintf(log + strlen(log), " %s", names[operation]);
        if (operation != TELL)
            last = operation;
    }
    CHECK(ok, "mode %s, and then%s", mode, log);
    fclose(a);
    fr_fclose(b);
    size_a = contents(name_a, all_a, sizeof(all_a));
    size_b = contents(name_b, all_b, sizeof(all_b));
    CHECK(size_a == size_b && !memcmp(all_a, all_b, size_a), "the files after mode %s,%s", mode, log);
}

static void memory(void)
{
    char *text, buffer[10] = "12 34 zz";
    size_t size;
    int a = 0, b = 0;
    FILE *stream = fr_open_memstream(&text, &size);

    fr_fprintf(stream, "%s %d", "hello", 5);
    fr_fflush(stream);
    CHECK(size == 7 && !strcmp(text, "hello 5"), "open_memstream()");
    fr_fseek(stream, 1, SEEK_SET);
    fr_fputc('E', stream);
    fr_fclose(stream);
    CHECK(!strcmp(text, "hEllo 5"), "a seek in open_memstream(): %s", text);
    free(text);
    stream = fr_fmemopen(buffer, 8, "r");
    CHECK(fr_fscanf(stream, "%d", &a) == 1 && fr_fscanf(stream, "%d", &b) == 1 && a == 12 &&
              b == 34 && fr_fgetc(stream) == ' ', "fscanf() from fmemopen()");
    fr_fclose(stream);
    stream = fr_fmemopen(buffer, sizeof(buffer), "w");
    fr_fprintf(stream, "abc");
    fr_fclose(stream);
    CHECK(!strcmp(buffer, "abc"), "writing to fmemopen()");
}

int main(int argc, char **argv)
{
    long rounds = start(argc, argv);

    snprintf(name_a, sizeof(name_a), "%s.theirs", argv[0]);
    snprintf(name_b, sizeof(name_b), "%s.ours", argv[0]);
    memory();
    for (long i = 0; i < rounds; i++) {
        scan();
        if (i % 20 == 0)
            series();
    }
    unlink(name_a);
    unlink(name_b);
    return finish();
}
