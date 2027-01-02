/*
 * date.c - print the time, or set the clock.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char *when_text, *file, *set_text;
static bool utc, iso, mail;

static const struct arg_option options[] = {
    ARG_STRING('d', "date", &when_text, "TIME", "this time, such as \"yesterday 15:04\""),
    ARG_STRING('r', "reference", &file, "FILE", "when this file was changed"),
    ARG_STRING('s', "set", &set_text, "TIME", "set the clock to this time first"),
    ARG_FLAG('u', "utc", &utc, "in UTC"),
    ARG_FLAG('I', "iso-8601", &iso, "only the date, as 2027-01-02"),
    ARG_FLAG('R', "rfc-email", &mail, "as in an email"),
    ARG_END
};

static const struct arg_program program = {
    .name = "date", .operands = "[+format | MMDDhhmm[[CC]YY][.ss]]",
    .summary = "Print the time. The format is that of strftime(), such as \"+%F %T\". "
               "With a number, set the clock to that month, day, hour and minute.",
    .options = options, .max = 1, .failure = 1,
};

/* The next two digits, if they are there and not too much. */
static bool take_two(const char **text, int low, int high, int *value)
{
    const char *p = *text;

    if (!isdigit((unsigned char)p[0]) || !isdigit((unsigned char)p[1]))
        return false;
    *value = (p[0] - '0') * 10 + p[1] - '0';
    *text = p + 2;
    return *value >= low && *value <= high;
}

/* MMDDhhmm[[CC]YY][.ss], where a year without a century is from 1969 to 2068. */
static bool parse_stamp(const char *text, struct timespec *when)
{
    int month, day, hour, minute, second = 0, century, year, want;
    time_t now = time(NULL);
    struct tm tm;

    localtime_r(&now, &tm);
    year = tm.tm_year + 1900;
    if (!take_two(&text, 1, 12, &month) || !take_two(&text, 1, 31, &day) ||
        !take_two(&text, 0, 23, &hour) || !take_two(&text, 0, 59, &minute))
        return false;
    if (isdigit((unsigned char)*text)) {
        if (!take_two(&text, 0, 99, &century))
            return false;
        if (!isdigit((unsigned char)*text))
            year = century + (century < 69 ? 2000 : 1900);
        else if (take_two(&text, 0, 99, &year))
            year += century * 100;
        else
            return false;
    }
    if (*text == '.' && (text++, !take_two(&text, 0, 60, &second)))
        return false;
    want = day;
    tm = (struct tm){ .tm_year = year - 1900, .tm_mon = month - 1, .tm_mday = day,
                      .tm_hour = hour, .tm_min = minute, .tm_sec = second };
    *when = (struct timespec){ .tv_sec = mktime(&tm) };
    return !*text && tm.tm_mday == want;    /* or it was the 30th of February */
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    const char *format = iso ? "%F" : mail ? "%a, %d %b %Y %H:%M:%S %z"
                                           : "%a %b %e %H:%M:%S %Z %Y";
    struct timespec when;
    struct stat st;
    char text[1024];
    struct tm tm;
    bool set = set_text, failed = false;

    if (count && argv[0][0] == '+')
        format = argv[0] + 1;
    else if (count && (set || when_text || file))
        args_fail(&program, "%s does not start with +", argv[0]);
    else if (count && !parse_stamp(argv[0], &when))
        args_fail(&program, "%s is not MMDDhhmm[[CC]YY][.ss] or a format with +", argv[0]);
    else
        set |= count;
    if (set_text && (when_text || file))
        args_fail(&program, "-s does not go with -d or -r");

    if (set) {
        if (set_text && !cu_parse_time(set_text, &when))
            args_fail(&program, "%s is not a time", set_text);
        failed = clock_settime(CLOCK_REALTIME, &when) < 0;
        if (failed)
            perror("date: cannot set the clock");
    } else if (file) {
        if (stat(file, &st) < 0) {
            cu_perror("date", file);
            return 1;
        }
        when = st.st_mtim;
    } else if (!cu_parse_time(when_text ? when_text : "now", &when)) {
        args_fail(&program, "%s is not a time", when_text);
    }
    (utc ? gmtime_r : localtime_r)(&when.tv_sec, &tm);
    if (!*format)
        text[0] = '\0';
    else if (!strftime(text, sizeof(text), format, &tm)) {
        fprintf(stderr, "date: the format is too long\n");
        return 1;
    }
    puts(text);
    return cu_finish("date", failed, 1);
}
