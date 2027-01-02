/*
 * dmesg.c - print the messages of the kernel, which are in /dev/kmsg.
 */
#include "util.h"
#include <args.h>
#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

/* The most that one message takes, with all of its bytes escaped. */
#define MESSAGE_MAX 4096

static const char *const level_names[] = {
    "emerg", "alert", "crit", "err", "warn", "notice", "info", "debug",
};
#define LEVELS (sizeof(level_names) / sizeof(level_names[0]))

static const char *const level_colors[LEVELS] = {
    "97;41", "97;41", "97;41", "31", "33", NULL, NULL, "90",
};

static bool follow, follow_new, readable_time, no_time, decode, raw;
static const char *color_when = "auto";
static bool colors;
static unsigned wanted = (1u << LEVELS) - 1;
static time_t started;          /* when the time of the messages was 0 */

static void choose_levels(const char *list);

static const struct arg_option options[] = {
    ARG_CALL('l', "level", choose_levels, "LIST", "only these levels, such as err,warn or warn+"),
    ARG_FLAG('T', "ctime", &readable_time, "the date and time of each message"),
    ARG_FLAG('t', "notime", &no_time, "no times"),
    ARG_FLAG('x', "decode", &decode, "the level of each message"),
    ARG_FLAG('r', "raw", &raw, "the messages as they are in /dev/kmsg"),
    ARG_FLAG('w', "follow", &follow, "wait for more messages"),
    ARG_FLAG('W', "follow-new", &follow_new, "wait, and print only new messages"),
    ARG_STRING('L', "color", &color_when, "WHEN", "always, never, or auto for a terminal"),
    ARG_END
};

static const struct arg_program program = {
    .name = "dmesg", .summary = "Print the messages of the kernel.",
    .options = options, .max = -1, .failure = 1,
};

/* A list of names. With a + behind it, a name also means all that is more important. */
static void choose_levels(const char *list)
{
    char *copy = cu_copy_string(list), *rest = copy, *name;

    wanted = 0;
    while ((name = strsep(&rest, ",")) != NULL) {
        size_t length = strlen(name), level = 0;
        bool above = length && name[length - 1] == '+';

        if (above)
            name[length - 1] = '\0';
        while (level < LEVELS && strcmp(name, level_names[level]))
            level++;
        if (level == LEVELS)
            args_fail(&program, "'%s' is not a level", name);
        wanted |= above ? (2u << level) - 1 : 1u << level;
    }
    free(copy);
}

static int hex_digit(char c)
{
    return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : -1;
}

/* Undo \xNN. Control characters stay as they are written, as a terminal would obey them. */
static void unescape(char *text)
{
    char *to = text;

    while (*text) {
        if (text[0] == '\\' && text[1] == 'x' && hex_digit(text[2]) >= 0 &&
            hex_digit(text[3]) >= 0) {
            int c = hex_digit(text[2]) << 4 | hex_digit(text[3]);

            if (c == '\t' || (c >= ' ' && c != 127)) {
                *to++ = (char)c;
                text += 4;
                continue;
            }
        }
        *to++ = *text++;
    }
    *to = '\0';
}

static void print_time(unsigned long long time)
{
    time_t when = started + (time_t)(time / 1000000);
    char text[40];
    struct tm tm;

    if (readable_time) {
        localtime_r(&when, &tm);
        strftime(text, sizeof(text), "%a %b %e %H:%M:%S %Y", &tm);
        printf("[%s] ", text);
    } else {
        printf("[%5llu.%06llu] ", time / 1000000, time % 1000000);
    }
}

/* One message, in the format that is described in kmsg.c of the kernel. */
static void print_message(char *message)
{
    unsigned long long time;
    unsigned priority;
    char *text = strchr(message, ';'), *end, *subsystem;
    const char *color;

    if (!text || sscanf(message, "%u,%*u,%llu", &priority, &time) != 2)
        return;
    priority %= LEVELS;             /* above that is which part of the system it is from */
    if (!(wanted & 1u << priority))
        return;
    if (raw) {
        fputs(message, stdout);
        return;
    }
    *text++ = '\0';
    subsystem = strstr(text, "\n SUBSYSTEM=");
    if ((end = strchr(text, '\n')) != NULL)
        *end = '\0';
    unescape(text);
    if (decode)
        printf("%-6s: ", level_names[priority]);
    if (!no_time)
        print_time(time);
    if (subsystem) {
        subsystem += strlen("\n SUBSYSTEM=");
        subsystem[strcspn(subsystem, "\n")] = '\0';
        printf(colors ? "\033[32m%s\033[0m: " : "%s: ", subsystem);
    }
    color = colors ? level_colors[priority] : NULL;
    if (color)
        printf("\033[%sm%s\033[0m\n", color, text);
    else
        puts(text);
}

int main(int argc, char **argv)
{
    static char message[MESSAGE_MAX + 1];
    struct timespec now, up;
    ssize_t length;
    int fd;

    args_parse(&program, argc, &argv);
    if (strcmp(color_when, "auto") && strcmp(color_when, "always") && strcmp(color_when, "never"))
        args_fail(&program, "--color can be always, never or auto");
    colors = !strcmp(color_when, "always") ||
             (!strcmp(color_when, "auto") && isatty(STDOUT_FILENO));
    follow |= follow_new;
    clock_gettime(CLOCK_REALTIME, &now);
    clock_gettime(CLOCK_BOOTTIME, &up);
    started = now.tv_sec - up.tv_sec;

    if (follow)
        setvbuf(stdout, NULL, _IOLBF, 0);

    fd = open("/dev/kmsg", O_RDONLY | O_CLOEXEC | (follow ? 0 : O_NONBLOCK));
    if (fd < 0 || (follow_new && lseek(fd, 0, SEEK_END) < 0)) {
        cu_perror("dmesg", "/dev/kmsg");
        return 1;
    }
    while (!ferror(stdout)) {
        length = read(fd, message, MESSAGE_MAX);
        if (length > 0) {
            message[length] = '\0';
            print_message(message);
        } else if (length == 0 || errno == EAGAIN) {
            break;
        } else if (errno != EPIPE && errno != EINTR) {  /* EPIPE: some were lost before this */
            cu_perror("dmesg", "/dev/kmsg");
            return 1;
        }
    }
    return cu_finish("dmesg", 0, 1);
}
