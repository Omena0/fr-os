/*
 * times.c - dates: from seconds and back, as text, and read from it. Always in UTC.
 */
#include "common.h"
#include <time.h>

FR(gmtime_r);
FR(timegm);
FR(asctime_r);
FR(strftime);
FR(strptime);

static bool same_time(const struct tm *a, const struct tm *b)
{
    return a->tm_sec == b->tm_sec && a->tm_min == b->tm_min && a->tm_hour == b->tm_hour &&
           a->tm_mday == b->tm_mday && a->tm_mon == b->tm_mon && a->tm_year == b->tm_year &&
           a->tm_wday == b->tm_wday && a->tm_yday == b->tm_yday && a->tm_gmtoff == b->tm_gmtoff;
}

static time_t any_time(void)
{
    switch (random_below(4)) {
    case 0:  return (time_t)random_below(4102444800);                       /* until 2100 */
    case 1:  return (time_t)random_below(60) * 31556952 + (time_t)random_below(864000) - 432000;
    case 2:  return -(time_t)random_below(50000000000);
    default: return (time_t)random_below(200000000000);
    }
}

/* From the year 1000 on. Before, glibc leaves out the zero of %C. */
static void print(const struct tm *tm)
{
    static const char letters[] = "aAbBcCdDeFgGhHIjklmMnpPrRsStTuUVwWxXyYzZ%";
    static const char *const flags[] = { "", "", "", "", "-", "_", "0", "^", "#" };
    char format[64] = "", a[400], b[400];
    size_t size = random_below(20) ? sizeof(a) : random_below(20), n, m;

    if (tm->tm_year < 1000 - 1900)
        return;
    for (size_t i = 1 + random_below(3); i; i--) {
        const char *flag = PICK(flags);
        char letter = letters[random_below(sizeof(letters) - 1)];

        /* Only with some of the letters. Others are printed as they are, or not, by glibc. */
        if (!random_below(8) && strchr("cCxXyY", letter))
            flag = "E";
        if (!random_below(8) && strchr("deHImMSuUVwWy", letter))
            flag = "O";
        sprintf(format + strlen(format), "%%%s%c ", flag, letter);
    }
    n = strftime(a, size, format, tm);
    m = fr_strftime(b, size, format, tm);
    CHECK(n == m && (!n || !strcmp(a, b)), "strftime(\"%s\") of %d-%d-%d is \"%s\", and not \"%s\"",
          format, tm->tm_year + 1900, tm->tm_mon + 1, tm->tm_mday, m ? b : "", n ? a : "");
}

static void read_back(const struct tm *tm)
{
    static const char *const formats[] = {
        "%Y-%m-%d %H:%M:%S", "%F %T", "%a, %d %b %Y %H:%M:%S %z", "%c", "%D %R", "%d/%m/%y",
        "%Y %j", "%I:%M %p", "%A %e %B %Y", "%r", "%H%M%S", "%Y%m%d%n%t%H", "%s", "100%% %d.%m.%y",
    };
    const char *format = PICK(formats), *other = random_below(8) ? format : PICK(formats);
    struct tm a = { 0 }, b = { 0 };
    char text[200], *x, *y;

    if (tm->tm_year < 0 || tm->tm_year > 8000)
        return;
    strftime(text, sizeof(text), format, tm);
    if (!random_below(10) && *text)
        text[random_below(strlen(text))] = "0 9xA:"[random_below(6)];
    x = strptime(text, other, &a);
    y = fr_strptime(text, other, &b);
    /* glibc is wrong about the days of the week long ago, and takes the 366th day of any year
     * for 32 December. */
    CHECK(x == y && (!x || a.tm_year < 0 || a.tm_mday == 32 || same_time(&a, &b)),
          "strptime(\"%s\", \"%s\") stops at %td, and not at %td: %d-%d-%d %d:%d day %d %d, not "
          "%d-%d-%d %d:%d day %d %d",
          text, other, y ? y - text : -1, x ? x - text : -1, b.tm_year, b.tm_mon, b.tm_mday,
          b.tm_hour, b.tm_min, b.tm_wday, b.tm_yday, a.tm_year, a.tm_mon, a.tm_mday, a.tm_hour,
          a.tm_min, a.tm_wday, a.tm_yday);
}

int main(int argc, char **argv)
{
    long rounds = start(argc, argv);

    setenv("TZ", "UTC", 1);
    tzset();
    for (long i = 0; i < rounds; i++) {
        time_t when = any_time();
        struct tm a, b;
        char x[64], y[64];

        localtime_r(&when, &a);         /* gmtime_r() says GMT, and not UTC */
        fr_gmtime_r(&when, &b);
        CHECK(same_time(&a, &b), "gmtime(%ld)", when);
        CHECK(!strcmp(asctime_r(&a, x), fr_asctime_r(&a, y)), "asctime(%ld): %s", when, y);
        print(&a);
        read_back(&a);
        /* Numbers that are too large or small go to the next day, month or year. */
        a.tm_mon += (int)random_below(40) - 20;
        a.tm_mday += (int)random_below(100) - 50;
        a.tm_hour += (int)random_below(100) - 50;
        a.tm_sec += (int)random_below(1000) - 500;
        b = a;
        CHECK(timegm(&a) == fr_timegm(&b) && same_time(&a, &b), "timegm() near %ld", when);
    }
    return finish();
}
