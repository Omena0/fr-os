/*
 * time_fmt.c - between seconds and dates.
 *
 * The kernel gives Unix seconds. This file turns them into broken-down UTC
 * and back. strftime.c formats them. There is no timezone database, so localtime()
 * is gmtime() and tm_isdst is always 0.
 */
#include <langinfo.h>
#include <time.h>
#include <stdio.h>
#include <string.h>
#include <stdint.h>

/* Days since 1970-01-01 for a proleptic Gregorian date (Howard Hinnant). */
static int64_t days_from_civil(int y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153u * (m + (m > 2 ? -3u : 9u)) + 2u) / 5u + d - 1u;
    unsigned doe = yoe * 365u + yoe / 4u - yoe / 100u + doy;

    return (int64_t)era * 146097 + (int64_t)doe - 719468;
}

/* Inverse of days_from_civil. */
static void civil_from_days(int64_t z, int *y, unsigned *m, unsigned *d)
{
    z += 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int year = (int)yoe + (int)era * 400;
    unsigned doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    unsigned mp = (5u * doy + 2u) / 153u;
    unsigned day = doy - (153u * mp + 2u) / 5u + 1u;
    unsigned month = (mp < 10u) ? mp + 3u : mp - 9u;

    *y = year + (month <= 2u);
    *m = month;
    *d = day;
}

struct tm *gmtime_r(const time_t *t, struct tm *out)
{
    if (!t || !out)
        return NULL;

    int64_t secs = (int64_t)*t;
    int64_t days = secs / 86400;
    int64_t rem = secs % 86400;

    if (rem < 0) {
        rem += 86400;
        days--;
    }

    int year;
    unsigned month, day;

    civil_from_days(days, &year, &month, &day);

    out->tm_year = year - 1900;
    out->tm_mon = (int)month - 1;
    out->tm_mday = (int)day;
    out->tm_hour = (int)(rem / 3600);
    out->tm_min = (int)((rem % 3600) / 60);
    out->tm_sec = (int)(rem % 60);
    out->tm_wday = (int)((days + 4) % 7);
    if (out->tm_wday < 0)
        out->tm_wday += 7;
    out->tm_yday = (int)(days - days_from_civil(year, 1, 1));
    out->tm_isdst = 0;
    out->tm_gmtoff = 0;
    out->tm_zone = tzname[0];
    return out;
}

struct tm *localtime_r(const time_t *t, struct tm *out)
{
    /* No timezone database: local time is UTC. */
    return gmtime_r(t, out);
}

static struct tm static_tm;

struct tm *gmtime(const time_t *t)
{
    return gmtime_r(t, &static_tm);
}

struct tm *localtime(const time_t *t)
{
    return localtime_r(t, &static_tm);
}

time_t mktime(struct tm *tm)
{
    int year = tm->tm_year + 1900;
    int mon = tm->tm_mon;

    year += mon / 12;
    mon %= 12;
    if (mon < 0) {
        mon += 12;
        year--;
    }

    int64_t days = days_from_civil(year, (unsigned)mon + 1, 1) +
                   (tm->tm_mday - 1);
    int64_t secs = days * 86400 + (int64_t)tm->tm_hour * 3600 +
                   (int64_t)tm->tm_min * 60 + tm->tm_sec;
    time_t t = (time_t)secs;
    struct tm norm;

    /* Normalise the caller's structure, as mktime is allowed to. */
    if (gmtime_r(&t, &norm))
        *tm = norm;
    return t;
}

double difftime(time_t t1, time_t t0)
{
    return (double)t1 - (double)t0;
}

char *asctime_r(const struct tm *tm, char *buf)
{
    if (!tm || !buf)
        return NULL;

    snprintf(buf, 26, "%s %s %2d %02d:%02d:%02d %d\n",
             nl_langinfo(ABDAY_1 + tm->tm_wday % 7),
             nl_langinfo(ABMON_1 + (tm->tm_mon % 12 + 12) % 12),
             tm->tm_mday, tm->tm_hour, tm->tm_min, tm->tm_sec,
             tm->tm_year + 1900);
    return buf;
}

static char static_asctime[32];

char *asctime(const struct tm *tm)
{
    return asctime_r(tm, static_asctime);
}

char *ctime_r(const time_t *t, char *buf)
{
    struct tm tm;

    if (!t || !buf || !gmtime_r(t, &tm))
        return NULL;
    return asctime_r(&tm, buf);
}

static char static_ctime[32];

char *ctime(const time_t *t)
{
    return ctime_r(t, static_ctime);
}

/* ------------------------------------------------------------- time zone --- */

char *tzname[2] = { "UTC", "UTC" };
long timezone;
int daylight;

void tzset(void)
{
}

time_t timegm(struct tm *tm)
{
    return mktime(tm);
}
