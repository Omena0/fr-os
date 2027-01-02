/*
 * strptime.c - read a time from a text, by a format. The other way around is strftime.c.
 */
#include <ctype.h>
#include <langinfo.h>
#include <stdbool.h>
#include <string.h>
#include <strings.h>
#include <time.h>

/* What has to be known in full before it goes into a struct tm. */
struct found {
    int century, year;          /* or -1 */
    bool has_year, has_month, has_day, has_yday, has_wday;
    bool half, pm;              /* hours up to 12, and after noon */
};

/* A number of up to `digits` digits from `low` to `high`. */
static const char *read_number(const char *s, int digits, int low, int high, int *to)
{
    int n = 0;

    while (isspace((unsigned char)*s))
        s++;
    if (!isdigit((unsigned char)*s))
        return NULL;
    while (digits-- && isdigit((unsigned char)*s) && n * 10 <= high)
        n = n * 10 + *s++ - '0';
    if (n < low || n > high)
        return NULL;
    *to = n;
    return s;
}

/* One of `count` names, the long one or the short one. */
static const char *read_name(const char *s, nl_item names, nl_item short_names, int count, int *to)
{
    for (int i = 0; i < count; i++) {
        const char *name = nl_langinfo(names + i), *brief = nl_langinfo(short_names + i);
        size_t n = strlen(name);

        if (strncasecmp(s, name, n)) {
            n = strlen(brief);
            if (strncasecmp(s, brief, n))
                continue;
        }
        *to = i;
        return s + n;
    }
    return NULL;
}

/* +hh, +hhmm or +hh:mm, or Z. */
static const char *read_zone(const char *s, struct tm *tm)
{
    int sign, hours, minutes = 0;

    while (isspace((unsigned char)*s))
        s++;
    if (*s == 'Z')
        return s + 1;
    if (*s != '+' && *s != '-')
        return NULL;
    sign = *s++ == '-' ? -1 : 1;
    if (!isdigit((unsigned char)s[0]) || !isdigit((unsigned char)s[1]))
        return NULL;
    hours = (s[0] - '0') * 10 + s[1] - '0';
    s += 2;
    if (*s == ':' && isdigit((unsigned char)s[1]))
        s++;
    if (isdigit((unsigned char)s[0]) && isdigit((unsigned char)s[1])) {
        minutes = (s[0] - '0') * 10 + s[1] - '0';
        s += 2;
    } else if (isdigit((unsigned char)*s)) {
        return NULL;
    }
    if (minutes > 59)
        return NULL;
    tm->tm_gmtoff = sign * (hours * 3600L + minutes * 60L);
    return s;
}

static const char *read_format(const char *s, const char *format, struct tm *tm,
                               struct found *found)
{
    int n;

    for (; *format && s; format++) {
        if (isspace((unsigned char)*format)) {
            while (isspace((unsigned char)*s))
                s++;
            continue;
        }
        if (*format != '%') {
            if (*s++ != *format)
                return NULL;
            continue;
        }
        format++;
        while (*format && strchr("_-0^#", *format))
            format++;
        if (*format == 'E' || *format == 'O')
            format++;
        switch (*format) {
        case '%': s = *s == '%' ? s + 1 : NULL; break;
        case 'n':
        case 't': while (isspace((unsigned char)*s)) s++; break;
        case 'a':
        case 'A': s = read_name(s, DAY_1, ABDAY_1, 7, &tm->tm_wday); found->has_wday = true; break;
        case 'b':
        case 'B':
        case 'h': s = read_name(s, MON_1, ABMON_1, 12, &tm->tm_mon); found->has_month = true; break;
        case 'c': s = read_format(s, nl_langinfo(D_T_FMT), tm, found); break;
        case 'C': s = read_number(s, 2, 0, 99, &found->century); break;
        case 'd':
        case 'e': s = read_number(s, 2, 1, 31, &tm->tm_mday); found->has_day = true; break;
        case 'D':
        case 'x': s = read_format(s, "%m/%d/%y", tm, found); break;
        case 'F': s = read_format(s, "%Y-%m-%d", tm, found); break;
        case 'k':
        case 'H': s = read_number(s, 2, 0, 23, &tm->tm_hour); found->half = false; break;
        case 'l':
        case 'I':
            s = read_number(s, 2, 1, 12, &tm->tm_hour);
            tm->tm_hour %= 12;
            found->half = true;
            break;
        case 'j':
            s = read_number(s, 3, 1, 366, &tm->tm_yday);
            tm->tm_yday--;
            found->has_yday = true;
            break;
        case 'm':
            s = read_number(s, 2, 1, 12, &tm->tm_mon);
            tm->tm_mon--;
            found->has_month = true;
            break;
        case 'M': s = read_number(s, 2, 0, 59, &tm->tm_min); break;
        case 'p':
        case 'P':
            if (strncasecmp(s, "AM", 2) && strncasecmp(s, "PM", 2))
                return NULL;
            found->pm = tolower((unsigned char)*s) == 'p';
            s += 2;
            break;
        case 'r': s = read_format(s, "%I:%M:%S %p", tm, found); break;
        case 'R': s = read_format(s, "%H:%M", tm, found); break;
        case 's': {
            time_t when = 0;

            if (!isdigit((unsigned char)*s))
                return NULL;
            while (isdigit((unsigned char)*s))
                when = when * 10 + *s++ - '0';
            localtime_r(&when, tm);
            break;
        }
        case 'S': s = read_number(s, 2, 0, 61, &tm->tm_sec); break;
        case 'T':
        case 'X': s = read_format(s, "%H:%M:%S", tm, found); break;
        case 'u':
            s = read_number(s, 1, 1, 7, &tm->tm_wday);
            tm->tm_wday %= 7;
            found->has_wday = true;
            break;
        case 'w': s = read_number(s, 1, 0, 6, &tm->tm_wday); found->has_wday = true; break;
        case 'U':
        case 'V':
        case 'W': s = read_number(s, 2, 0, 53, &n); break;      /* says nothing new */
        case 'y': s = read_number(s, 2, 0, 99, &found->year); break;
        case 'Y':
            s = read_number(s, 4, 0, 9999, &tm->tm_year);
            tm->tm_year -= 1900;
            found->has_year = true;
            found->year = found->century = -1;
            break;
        case 'z': s = read_zone(s, tm); break;
        case 'Z': while (isalpha((unsigned char)*s)) s++; break;
        default:  return NULL;
        }
    }
    return s;
}

/* Two digits are of 1969 to 2068, unless %C says something else. */
static void set_year(struct tm *tm, struct found *found)
{
    if (found->century < 0 && found->year < 0)
        return;
    if (found->century < 0)
        found->century = found->year < 69 ? 20 : 19;
    tm->tm_year = found->century * 100 + (found->year < 0 ? 0 : found->year) - 1900;
    found->has_year = true;
}

char *strptime(const char *text, const char *format, struct tm *tm)
{
    struct found found = { .century = -1, .year = -1 };
    const char *end = read_format(text, format, tm, &found);
    struct tm day;

    if (!end)
        return NULL;
    set_year(tm, &found);
    if (found.half && found.pm)
        tm->tm_hour += 12;
    /* The day of the week and of the year follow from the date, or the date from the latter. */
    if (found.has_year && (found.has_yday || (found.has_month && found.has_day))) {
        day = (struct tm){ .tm_year = tm->tm_year, .tm_mon = tm->tm_mon, .tm_mday = tm->tm_mday };
        if (!found.has_month || !found.has_day) {
            day.tm_mon = 0;
            day.tm_mday = tm->tm_yday + 1;
        }
        mktime(&day);
        if (!found.has_month || !found.has_day) {
            tm->tm_mon = day.tm_mon;
            tm->tm_mday = day.tm_mday;
        }
        if (!found.has_wday)
            tm->tm_wday = day.tm_wday;
        tm->tm_yday = day.tm_yday;
    }
    return (char *)end;
}
