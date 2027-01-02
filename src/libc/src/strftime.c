/*
 * strftime.c - the time as text, by a format.
 */
#include <ctype.h>
#include <langinfo.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

struct out {
    char *to;
    size_t room, length;        /* with what did not fit */
};

/* What stands between the % and the letter. */
struct how {
    char pad;                   /* '0', ' ', '-' for nothing, or 0 for what is usual */
    bool upper, swap;           /* in capitals, and the other way around */
    int width;                  /* or -1 */
};

static void put(struct out *out, const char *text, size_t n)
{
    if (out->length + n < out->room)
        memcpy(out->to + out->length, text, n);
    out->length += n;
}

static void fill(struct out *out, char c, int n)
{
    while (n-- > 0)
        put(out, &c, 1);
}

static void put_text(struct out *out, const struct how *how, const char *text)
{
    size_t n = strlen(text);

    fill(out, how->pad == '0' ? '0' : ' ', how->width - (int)n);
    for (; *text; text++) {
        char c = how->upper ? (char)toupper((unsigned char)*text) : *text;

        put(out, &c, 1);
    }
}

/* A number has at least `digits` digits. */
static void put_number(struct out *out, const struct how *how, long long number, int digits,
                       char pad)
{
    char text[24];
    int n = snprintf(text, sizeof(text), "%lld", number < 0 ? -number : number);

    if (how->pad)
        pad = how->pad;
    if (how->width >= 0)
        digits = how->width;
    if (pad == '-')
        digits = 0;
    if (number < 0)
        digits--;
    if (number < 0 && pad != ' ')
        put(out, "-", 1);
    fill(out, pad, digits - n);
    if (number < 0 && pad == ' ')
        put(out, "-", 1);
    put(out, text, (size_t)n);
}

static bool is_leap(long long year)
{
    return year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
}

/* The week of ISO 8601: from Monday, and it is of the year that its Thursday is in. */
static int iso_week(const struct tm *tm, long long *year)
{
    int monday = (tm->tm_wday + 6) % 7;
    int week = (tm->tm_yday - monday + 10) / 7;
    /* Of 31 December, as a day of the week from Monday. */
    int last;

    *year = tm->tm_year + 1900LL;
    if (week < 1) {
        --*year;
        last = ((monday - tm->tm_yday - 1) % 7 + 7) % 7;
        return last == 3 || (last == 4 && is_leap(*year)) ? 53 : 52;
    }
    if (week == 53) {
        last = (monday + 364 + is_leap(*year) - tm->tm_yday) % 7;
        if (last < 3) {
            ++*year;
            return 1;
        }
    }
    return week;
}

/* What it is short for, or NULL. */
static const char *expand(char letter)
{
    switch (letter) {
    case 'c': return nl_langinfo(D_T_FMT);
    case 'D': return "%m/%d/%y";
    case 'F': return "%Y-%m-%d";
    case 'r': return nl_langinfo(T_FMT_AMPM);
    case 'R': return "%H:%M";
    case 'T': return "%H:%M:%S";
    case 'x': return nl_langinfo(D_FMT);
    case 'X': return nl_langinfo(T_FMT);
    default:  return NULL;
    }
}

static const char *name(int number, int count, nl_item first)
{
    return number < 0 || number >= count ? "?" : nl_langinfo(first + number);
}

static void format_time(struct out *out, const char *format, const struct tm *tm);

/* Returns false if there is no such letter. */
static bool convert(struct out *out, char letter, struct how *how, const struct tm *tm)
{
    long long year = tm->tm_year + 1900LL, iso_year;
    int hour = tm->tm_hour % 12 ? tm->tm_hour % 12 : 12, week = iso_week(tm, &iso_year);
    const char *longer = expand(letter);
    struct tm copy;

    if (longer) {
        char text[128];
        struct out inner = { text, sizeof(text), 0 };

        format_time(&inner, longer, tm);
        text[inner.length < sizeof(text) ? inner.length : 0] = '\0';
        put_text(out, how, text);
        return true;
    }
    switch (letter) {
    case '%': put_text(out, how, "%"); break;
    case 'n': put_text(out, how, "\n"); break;
    case 't': put_text(out, how, "\t"); break;
    case 'a': how->upper |= how->swap; put_text(out, how, name(tm->tm_wday, 7, ABDAY_1)); break;
    case 'A': how->upper |= how->swap; put_text(out, how, name(tm->tm_wday, 7, DAY_1)); break;
    case 'h':
    case 'b': how->upper |= how->swap; put_text(out, how, name(tm->tm_mon, 12, ABMON_1)); break;
    case 'B': how->upper |= how->swap; put_text(out, how, name(tm->tm_mon, 12, MON_1)); break;
    case 'p': put_text(out, how, tm->tm_hour < 12 ? how->swap ? "am" : "AM"
                                                  : how->swap ? "pm" : "PM"); break;
    case 'P': how->upper = false; put_text(out, how, tm->tm_hour < 12 ? "am" : "pm"); break;
    case 'Z': put_text(out, how, how->swap ? "utc" : "UTC"); break;
    case 'z': put(out, "+", 1); put_number(out, how, 0, 4, '0'); break;
    case 'C': put_number(out, how, year / 100 - (year % 100 < 0), 2, '0'); break;
    case 'd': put_number(out, how, tm->tm_mday, 2, '0'); break;
    case 'e': put_number(out, how, tm->tm_mday, 2, ' '); break;
    case 'G': put_number(out, how, iso_year, 1, '0'); break;
    case 'g': put_number(out, how, (iso_year % 100 + 100) % 100, 2, '0'); break;
    case 'H': put_number(out, how, tm->tm_hour, 2, '0'); break;
    case 'I': put_number(out, how, hour, 2, '0'); break;
    case 'j': put_number(out, how, tm->tm_yday + 1, 3, '0'); break;
    case 'k': put_number(out, how, tm->tm_hour, 2, ' '); break;
    case 'l': put_number(out, how, hour, 2, ' '); break;
    case 'M': put_number(out, how, tm->tm_min, 2, '0'); break;
    case 'm': put_number(out, how, tm->tm_mon + 1, 2, '0'); break;
    case 'S': put_number(out, how, tm->tm_sec, 2, '0'); break;
    case 's': copy = *tm; put_number(out, how, mktime(&copy), 1, '0'); break;
    case 'U': put_number(out, how, (tm->tm_yday + 7 - tm->tm_wday) / 7, 2, '0'); break;
    case 'u': put_number(out, how, tm->tm_wday ? tm->tm_wday : 7, 1, '0'); break;
    case 'V': put_number(out, how, week, 2, '0'); break;
    case 'W': put_number(out, how, (tm->tm_yday + 7 - (tm->tm_wday + 6) % 7) / 7, 2, '0'); break;
    case 'w': put_number(out, how, tm->tm_wday, 1, '0'); break;
    case 'Y': put_number(out, how, year, 1, '0'); break;
    case 'y': put_number(out, how, (year % 100 + 100) % 100, 2, '0'); break;
    default:  return false;
    }
    return true;
}

static void format_time(struct out *out, const char *format, const struct tm *tm)
{
    while (*format) {
        struct how how = { .width = -1 };
        const char *start = format;

        if (*format++ != '%') {
            put(out, start, 1);
            continue;
        }
        for (; *format && strchr("_-0^#", *format); format++) {
            if (*format == '^')
                how.upper = true;
            else if (*format == '#')
                how.swap = true;
            else
                how.pad = *format == '_' ? ' ' : *format;
        }
        for (; isdigit((unsigned char)*format); format++)
            if (how.width < 1000)
                how.width = (how.width < 0 ? 0 : how.width * 10) + *format - '0';
        /* Other calendars and digits, which there are none of here. */
        if (*format == 'E' || *format == 'O')
            format++;
        if (*format && convert(out, *format, &how, tm))
            format++;
        else
            put(out, start, (size_t)(format - start));
    }
}

size_t strftime(char *to, size_t size, const char *format, const struct tm *tm)
{
    struct out out = { to, size, 0 };

    format_time(&out, format, tm);
    if (out.length >= size)
        return 0;
    to[out.length] = '\0';
    return out.length;
}
