/*
 * date.c - print the time.
 */
#include "util.h"
#include <args.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static const char *when_text, *file;
static bool utc, iso, mail;

static const struct arg_option options[] = {
    ARG_STRING('d', "date", &when_text, "TIME", "this time, such as \"yesterday 15:04\""),
    ARG_STRING('r', "reference", &file, "FILE", "when this file was changed"),
    ARG_FLAG('u', "utc", &utc, "in UTC"),
    ARG_FLAG('I', "iso-8601", &iso, "only the date, as 2027-01-02"),
    ARG_FLAG('R', "rfc-email", &mail, "as in an email"),
    ARG_END
};

static const struct arg_program program = {
    .name = "date", .operands = "[+format]",
    .summary = "Print the time. The format is that of strftime(), such as \"+%F %T\".",
    .options = options, .max = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    const char *format = iso ? "%F" : mail ? "%a, %d %b %Y %H:%M:%S %z"
                                           : "%a %b %e %H:%M:%S %Z %Y";
    struct timespec when;
    struct stat st;
    char text[1024];
    struct tm tm;

    if (count && argv[0][0] != '+')
        args_fail(&program, "%s does not start with +", argv[0]);
    if (count)
        format = argv[0] + 1;
    if (file) {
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
    return cu_finish("date", 0, 1);
}
