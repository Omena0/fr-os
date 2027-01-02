/*
 * wctype.c - what kind of character a code point is.
 */
#include <ctype.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <wctype.h>

/* Capital letters, and how far away the small ones are. With step 2 both alternate. */
static const struct { wint_t first, last; int step, distance; } capitals[] = {
    { 'A', 'Z', 1, 32 },          { 0xC0, 0xD6, 1, 32 },       { 0xD8, 0xDE, 1, 32 },
    { 0x100, 0x12E, 2, 1 },       { 0x132, 0x136, 2, 1 },      { 0x139, 0x147, 2, 1 },
    { 0x14A, 0x176, 2, 1 },       { 0x178, 0x178, 1, -121 },   { 0x179, 0x17D, 2, 1 },
    { 0x386, 0x386, 1, 38 },      { 0x388, 0x38A, 1, 37 },     { 0x38C, 0x38C, 1, 64 },
    { 0x38E, 0x38F, 1, 63 },      { 0x391, 0x3A1, 1, 32 },     { 0x3A3, 0x3AB, 1, 32 },
    { 0x400, 0x40F, 1, 80 },      { 0x410, 0x42F, 1, 32 },     { 0x460, 0x480, 2, 1 },
    { 0x48A, 0x4BE, 2, 1 },       { 0x4C1, 0x4CD, 2, 1 },      { 0x4D0, 0x52E, 2, 1 },
    { 0x1E00, 0x1E94, 2, 1 },     { 0x1EA0, 0x1EFE, 2, 1 },
};

static const struct { wint_t first, last; } letters[] = {
    { 'A', 'Z' }, { 'a', 'z' }, { 0xAA, 0xAA }, { 0xB5, 0xB5 }, { 0xBA, 0xBA }, { 0xC0, 0xD6 },
    { 0xD8, 0xF6 }, { 0xF8, 0x2C1 }, { 0x370, 0x373 }, { 0x376, 0x377 }, { 0x37B, 0x37D },
    { 0x37F, 0x37F }, { 0x386, 0x386 }, { 0x388, 0x3F5 }, { 0x3F7, 0x481 }, { 0x48A, 0x52F },
    { 0x531, 0x556 }, { 0x561, 0x587 }, { 0x5D0, 0x5EA }, { 0x620, 0x64A }, { 0x671, 0x6D3 },
    { 0x904, 0x939 }, { 0xE01, 0xE30 }, { 0x10A0, 0x10FF }, { 0x1100, 0x11FF },
    { 0x1E00, 0x1FBC }, { 0x3041, 0x3096 }, { 0x30A1, 0x30FA }, { 0x3400, 0x4DBF },
    { 0x4E00, 0x9FFF }, { 0xAC00, 0xD7A3 }, { 0x20000, 0x323AF },
};

#define COUNT(array) (sizeof(array) / sizeof(*(array)))

wint_t towlower(wint_t c)
{
    for (size_t i = 0; i < COUNT(capitals); i++)
        if (c >= capitals[i].first && c <= capitals[i].last &&
            (c - capitals[i].first) % (wint_t)capitals[i].step == 0)
            return c + (wint_t)capitals[i].distance;
    return c;
}

wint_t towupper(wint_t c)
{
    for (size_t i = 0; i < COUNT(capitals); i++) {
        wint_t capital = c - (wint_t)capitals[i].distance;

        if (capital >= capitals[i].first && capital <= capitals[i].last &&
            (capital - capitals[i].first) % (wint_t)capitals[i].step == 0)
            return capital;
    }
    return c;
}

int iswalpha(wint_t c)
{
    for (size_t i = 0; i < COUNT(letters); i++)
        if (c >= letters[i].first && c <= letters[i].last)
            return true;
    return false;
}

int iswdigit(wint_t c)
{
    return c >= '0' && c <= '9';
}

int iswxdigit(wint_t c)
{
    return c < 0x80 && isxdigit((int)c);
}

int iswalnum(wint_t c)
{
    return iswdigit(c) || iswalpha(c);
}

int iswblank(wint_t c)
{
    return c == ' ' || c == '\t' || c == 0x1680 || (c >= 0x2000 && c <= 0x200A && c != 0x2007) ||
           c == 0x205F || c == 0x3000;
}

int iswspace(wint_t c)
{
    return iswblank(c) || (c >= '\n' && c <= '\r') || c == 0x2028 || c == 0x2029;
}

int iswcntrl(wint_t c)
{
    return c < 0x20 || (c >= 0x7F && c < 0xA0) || c == 0x2028 || c == 0x2029;
}

int iswprint(wint_t c)
{
    return !iswcntrl(c) && c < 0x110000 && (c < 0xD800 || c > 0xDFFF);
}

int iswgraph(wint_t c)
{
    return iswprint(c) && !iswspace(c);
}

int iswpunct(wint_t c)
{
    return iswgraph(c) && !iswalnum(c);
}

int iswupper(wint_t c)
{
    return towlower(c) != c;
}

int iswlower(wint_t c)
{
    return towupper(c) != c || c == 0xDF;       /* the sharp s has no capital */
}

static const struct { const char *name; int (*is)(wint_t); } classes[] = {
    { "alnum", iswalnum }, { "alpha", iswalpha }, { "blank", iswblank }, { "cntrl", iswcntrl },
    { "digit", iswdigit }, { "graph", iswgraph }, { "lower", iswlower }, { "print", iswprint },
    { "punct", iswpunct }, { "space", iswspace }, { "upper", iswupper }, { "xdigit", iswxdigit },
};

wctype_t wctype(const char *name)
{
    for (size_t i = 0; i < COUNT(classes); i++)
        if (!strcmp(classes[i].name, name))
            return i + 1;
    return 0;
}

int iswctype(wint_t c, wctype_t type)
{
    return type && type <= COUNT(classes) && classes[type - 1].is(c);
}

static const int to_lower = 1, to_upper = 2;

wctrans_t wctrans(const char *name)
{
    return !strcmp(name, "tolower") ? &to_lower : !strcmp(name, "toupper") ? &to_upper : NULL;
}

wint_t towctrans(wint_t c, wctrans_t how)
{
    return how == &to_lower ? towlower(c) : how == &to_upper ? towupper(c) : c;
}
