/*
 * fnmatch.c - patterns with *, ? and [...], on UTF-8.
 */
#include <ctype.h>
#include <fnmatch.h>
#include <stdbool.h>
#include <string.h>

/* The character at *s, which moves behind it. A byte that is not UTF-8 stands for itself. */
static int next_character(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    int length = *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : *p >= 0xC0 ? 2 : 1;
    int c = length == 1 ? *p : *p & (0x7F >> length);

    for (int i = 1; i < length; i++) {
        if ((p[i] & 0xC0) != 0x80) {
            ++*s;
            return *p;
        }
        c = c << 6 | (p[i] & 0x3F);
    }
    *s += length;
    return c;
}

static int fold(int c, int flags)
{
    return flags & FNM_CASEFOLD && c < 0x80 ? tolower(c) : c;
}

static bool in_class(const char *name, size_t length, int c)
{
    static const struct { const char *name; int (*is)(int); } classes[] = {
        { "alnum", isalnum }, { "alpha", isalpha }, { "blank", isblank }, { "cntrl", iscntrl },
        { "digit", isdigit }, { "graph", isgraph }, { "lower", islower }, { "print", isprint },
        { "punct", ispunct }, { "space", isspace }, { "upper", isupper }, { "xdigit", isxdigit },
    };

    for (size_t i = 0; i < sizeof(classes) / sizeof(*classes); i++)
        if (strlen(classes[i].name) == length && !memcmp(classes[i].name, name, length))
            return c < 0x80 && classes[i].is(c);
    return false;
}

/* Match c with the set after a [. Returns what comes after the ], or NULL if there is none and
 * the [ stands for itself. */
static const char *match_set(const char *p, int c, int flags, bool *matches)
{
    bool inverted = *p == '!' || *p == '^', found = false;
    const char *first;

    p += inverted;
    c = fold(c, flags);
    for (first = p; *p != ']' || p == first;) {
        const char *end;
        int from, to;

        if (!*p || (*p == '/' && flags & FNM_PATHNAME))
            return NULL;
        if (*p == '[' && p[1] == ':' && (end = strstr(p + 2, ":]")) != NULL) {
            found |= in_class(p + 2, (size_t)(end - p - 2), c);
            p = end + 2;
            continue;
        }
        if (*p == '\\' && !(flags & FNM_NOESCAPE) && p[1])
            p++;
        from = to = fold(next_character(&p), flags);
        if (*p == '-' && p[1] && p[1] != ']') {
            p++;
            if (*p == '\\' && !(flags & FNM_NOESCAPE) && p[1])
                p++;
            to = fold(next_character(&p), flags);
        }
        found |= from <= c && c <= to;
    }
    *matches = found != inverted;
    return p + 1;
}

/* Whether a dot here has to be written as one. */
static bool hides(const char *s, const char *start, int flags)
{
    return *s == '.' && flags & FNM_PERIOD &&
           (s == start || (flags & FNM_PATHNAME && s[-1] == '/'));
}

int fnmatch(const char *pattern, const char *string, int flags)
{
    const char *p = pattern, *s = string;
    /* Where to go on after the last *, with one more character for it. One before that never
     * has to be tried again, unless a slash is in between. */
    const char *star = NULL, *star_at = NULL;

    for (;;) {
        bool matches = false;

        if (*p == '*') {
            if (hides(s, string, flags))
                return FNM_NOMATCH;
            while (*p == '*')
                p++;
            star = p;
            star_at = s;
            continue;
        }
        if (!*s) {
            if (!*p)
                return 0;
        } else if (*p) {
            const char *after = p + 1, *next = s;
            int c = next_character(&next);

            if (*p == '?' || *p == '[') {
                bool wild = (c != '/' || !(flags & FNM_PATHNAME)) && !hides(s, string, flags);
                const char *end = *p == '[' ? match_set(p + 1, c, flags, &matches) : NULL;

                if (*p == '?')
                    matches = wild;
                else if (end)
                    after = end, matches = matches && wild;
                else
                    matches = c == '[';
            } else {
                after = p;
                if (*p == '\\' && !(flags & FNM_NOESCAPE) && p[1])
                    after++;
                matches = fold(next_character(&after), flags) == fold(c, flags);
            }
            if (matches) {
                p = after;
                s = next;
                continue;
            }
        }
        if (!star || !*star_at || (*star_at == '/' && flags & FNM_PATHNAME))
            return FNM_NOMATCH;
        next_character(&star_at);
        s = star_at;
        p = star;
    }
}
