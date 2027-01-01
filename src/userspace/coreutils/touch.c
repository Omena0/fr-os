/*
 * touch.c - set the times of files, and make those that are missing.
 */
#include "util.h"
#include <args.h>
#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static bool only_access, only_change, no_create, link_itself;
static const char *when_text, *stamp, *like;
static struct timespec times[2];

static const struct arg_option options[] = {
    ARG_FLAG('a', NULL, &only_access, "only the time of the last access"),
    ARG_FLAG('m', NULL, &only_change, "only the time of the last change"),
    ARG_FLAG('c', "no-create", &no_create, "do not make files"),
    ARG_STRING('d', "date", &when_text, "TIME", "this one, such as \"2027-01-02 15:04\""),
    ARG_STRING('t', NULL, &stamp, "TIME", "this one, as [[CC]YY]MMDDhhmm[.ss]"),
    ARG_STRING('r', "reference", &like, "FILE", "the times of this file"),
    ARG_FLAG('h', "no-dereference", &link_itself, "the times of a link itself"),
    ARG_END
};

static const struct arg_program program = {
    .name = "touch", .operands = "file...",
    .summary = "Set the times of files to now, and make those that are missing.",
    .options = options, .min = 1, .failure = 1,
};

static bool parse_stamp(const char *s, struct timespec *when)
{
    size_t digits = strspn(s, "0123456789");
    int parts[6] = { 0 }, count = 0, century = 0;
    struct tm tm;

    clock_gettime(CLOCK_REALTIME, when);
    localtime_r(&when->tv_sec, &tm);
    if ((digits != 8 && digits != 10 && digits != 12) ||
        (s[digits] && (s[digits] != '.' || strlen(s + digits) != 3 ||
                       !isdigit((unsigned char)s[digits + 1]) ||
                       !isdigit((unsigned char)s[digits + 2]))))
        return false;
    for (size_t i = 0; i < digits; i += 2)
        parts[count++] = (s[i] - '0') * 10 + s[i + 1] - '0';
    if (digits == 12)
        century = parts[0] * 100;
    else if (digits == 10)
        century = parts[0] < 69 ? 2000 : 1900;
    if (digits > 8)
        tm.tm_year = century + parts[digits == 12] - 1900;
    tm.tm_mon = parts[count - 4] - 1;
    tm.tm_mday = parts[count - 3];
    tm.tm_hour = parts[count - 2];
    tm.tm_min = parts[count - 1];
    tm.tm_sec = s[digits] ? (s[digits + 1] - '0') * 10 + s[digits + 2] - '0' : 0;
    tm.tm_isdst = -1;
    if (tm.tm_mon < 0 || tm.tm_mon > 11 || tm.tm_mday < 1 || tm.tm_mday > 31 ||
        tm.tm_hour > 23 || tm.tm_min > 59 || tm.tm_sec > 60)
        return false;
    *when = (struct timespec){ .tv_sec = mktime(&tm) };
    return true;
}

static bool touch(const char *path)
{
    int flags = link_itself ? AT_SYMLINK_NOFOLLOW : 0, fd;

    if (utimensat(AT_FDCWD, path, times, flags) == 0)
        return true;
    if (errno == ENOENT && no_create)
        return true;
    if (errno == ENOENT && !link_itself) {
        fd = open(path, O_WRONLY | O_CREAT, 0666);
        if (fd >= 0) {
            bool ok = futimens(fd, times) == 0;

            close(fd);
            if (ok)
                return true;
        }
    }
    cu_perror("touch", path);
    return false;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    struct stat st;
    bool ok = true;

    times[0].tv_nsec = times[1].tv_nsec = UTIME_NOW;
    if (like) {
        if (stat(like, &st) < 0) {
            cu_perror("touch", like);
            return 1;
        }
        times[0] = st.st_atim;
        times[1] = st.st_mtim;
    } else if (when_text || stamp) {
        if (!(when_text ? cu_parse_time : parse_stamp)(when_text ? when_text : stamp, &times[0]))
            args_fail(&program, "%s is not a time", when_text ? when_text : stamp);
        times[1] = times[0];
    }
    if (only_access && !only_change)
        times[1].tv_nsec = UTIME_OMIT;
    if (only_change && !only_access)
        times[0].tv_nsec = UTIME_OMIT;
    for (int i = 0; i < count; i++)
        ok &= touch(argv[i]);
    return !ok;
}
