/*
 * when.c - times as people write them, for date and touch.
 */
#include "util.h"
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

static const struct { const char *name; long seconds; } units[] = {
    { "second", 1 }, { "sec", 1 }, { "minute", 60 }, { "min", 60 }, { "hour", 3600 },
    { "day", 86400 }, { "week", 7 * 86400 },
};

struct parser {
    const char *at;
    struct tm tm;
    long add;                   /* seconds */
    bool has_date, has_time;
};

static void skip_blanks(struct parser *p)
{
    while (isspace((unsigned char)*p->at))
        p->at++;
}

/* A word at the current place, in any case. */
static bool take_word(struct parser *p, const char *word)
{
    size_t length = strlen(word);

    if (strncasecmp(p->at, word, length) || isalpha((unsigned char)p->at[length]))
        return false;
    p->at += length;
    return true;
}

/* Exactly so many digits, between two values. */
static bool take_digits(struct parser *p, int digits, int least, int most, int *value)
{
    *value = 0;
    for (; digits--; p->at++) {
        if (!isdigit((unsigned char)*p->at))
            return false;
        *value = *value * 10 + (*p->at - '0');
    }
    return *value >= least && *value <= most;
}

static bool take_date(struct parser *p)
{
    int year, month, day;
    struct parser before = *p;

    if (!take_digits(p, 4, 0, 9999, &year) || *p->at++ != '-' ||
        !take_digits(p, 2, 1, 12, &month) || *p->at++ != '-' ||
        !take_digits(p, 2, 1, 31, &day)) {
        *p = before;
        return false;
    }
    p->tm.tm_year = year - 1900;
    p->tm.tm_mon = month - 1;
    p->tm.tm_mday = day;
    p->has_date = true;
    if (*p->at == 'T')
        p->at++;
    return true;
}

static bool take_time(struct parser *p)
{
    int hour, minute, second = 0;
    struct parser before = *p;

    if (!take_digits(p, 2, 0, 23, &hour) || *p->at++ != ':' ||
        !take_digits(p, 2, 0, 59, &minute) ||
        (*p->at == ':' && (p->at++, !take_digits(p, 2, 0, 60, &second)))) {
        *p = before;
        return false;
    }
    p->tm.tm_hour = hour;
    p->tm.tm_min = minute;
    p->tm.tm_sec = second;
    p->has_time = true;
    return true;
}

/* "2 days", "+1 hour" or "3 weeks ago" */
static bool take_distance(struct parser *p)
{
    char *end;
    long n = strtol(p->at, &end, 10), seconds = 0;

    if (end == p->at)
        return false;
    p->at = end;
    skip_blanks(p);
    for (size_t i = 0; i < sizeof(units) / sizeof(*units) && !seconds; i++) {
        size_t length = strlen(units[i].name);

        if (strncasecmp(p->at, units[i].name, length))
            continue;
        length += p->at[length] == 's' || p->at[length] == 'S';
        if (isalpha((unsigned char)p->at[length]))
            continue;
        p->at += length;
        seconds = units[i].seconds;
    }
    if (!seconds || __builtin_mul_overflow(n, seconds, &n))
        return false;
    skip_blanks(p);
    p->add += take_word(p, "ago") ? -n : n;
    return true;
}

bool cu_parse_time(const char *text, struct timespec *when)
{
    struct parser p = { .at = text };
    bool absolute = false;

    clock_gettime(CLOCK_REALTIME, when);
    skip_blanks(&p);
    if (*p.at == '@') {
        char *end;

        when->tv_sec = strtol(p.at + 1, &end, 10);
        when->tv_nsec = 0;
        if (end == p.at + 1)
            return false;
        p.at = end;
        absolute = true;
    }
    localtime_r(&when->tv_sec, &p.tm);
    for (skip_blanks(&p); *p.at; skip_blanks(&p)) {
        if (take_word(&p, "now") || take_word(&p, "today") || take_word(&p, "UTC"))
            continue;
        if (take_word(&p, "yesterday"))
            p.add -= 86400;
        else if (take_word(&p, "tomorrow"))
            p.add += 86400;
        else if (absolute || (!(!p.has_date && take_date(&p)) && !(!p.has_time && take_time(&p))))
            if (!take_distance(&p))
                return false;
    }
    if (p.has_date || p.has_time) {
        if (!p.has_time)
            p.tm.tm_hour = p.tm.tm_min = p.tm.tm_sec = 0;
        p.tm.tm_isdst = -1;
        when->tv_sec = mktime(&p.tm);
        when->tv_nsec = 0;
    }
    return !__builtin_add_overflow(when->tv_sec, p.add, &when->tv_sec);
}

bool cu_parse_duration(const char *text, struct timespec *duration)
{
    static const struct { char letter; long seconds; } letters[] = {
        { 's', 1 }, { 'm', 60 }, { 'h', 3600 }, { 'd', 86400 },
    };
    long seconds = 0, nanoseconds = 0, unit = 1000000000, factor = 1;
    bool any = false;

    for (; isdigit((unsigned char)*text); text++, any = true)
        if (__builtin_mul_overflow(seconds, 10, &seconds) ||
            __builtin_add_overflow(seconds, *text - '0', &seconds))
            return false;
    if (*text == '.')
        for (text++; isdigit((unsigned char)*text); text++, any = true) {
            unit /= 10;
            nanoseconds += (*text - '0') * unit;
        }
    if (*text) {
        factor = 0;
        for (size_t i = 0; i < sizeof(letters) / sizeof(*letters); i++)
            if (*text == letters[i].letter && !text[1])
                factor = letters[i].seconds;
    }
    if (!any || !factor || __builtin_mul_overflow(seconds, factor, &seconds))
        return false;
    nanoseconds *= factor;
    duration->tv_sec = seconds + nanoseconds / 1000000000;
    duration->tv_nsec = nanoseconds % 1000000000;
    return true;
}
