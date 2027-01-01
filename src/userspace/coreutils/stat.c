/*
 * stat.c - everything about a file.
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <grp.h>
#include <pwd.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

static const char *format;
static bool follow;

static const struct arg_option options[] = {
    ARG_STRING('c', "format", &format, "FORMAT", "print this, as in the list above"),
    ARG_FLAG('L', "dereference", &follow, "what links lead to"),
    ARG_END
};

static const struct arg_program program = {
    .name = "stat", .operands = "file...",
    .summary = "Print everything about files. A format can have: %n name, %N name and link, %s "
               "size,\n%b blocks of %B bytes, %a %A permissions, %u %U user, %g %G group, %h links, "
               "%i inode,\n%d device, %f mode in hex, %F type, %x %y %z times, and %X %Y %Z in "
               "seconds.",
    .options = options, .min = 1, .failure = 1,
};

static const char *type_name(const struct stat *st)
{
    switch (st->st_mode & S_IFMT) {
    case S_IFREG: return st->st_size ? "regular file" : "regular empty file";
    case S_IFDIR: return "directory";
    case S_IFLNK: return "symbolic link";
    case S_IFCHR: return "character special file";
    case S_IFBLK: return "block special file";
    case S_IFIFO: return "fifo";
    default:      return "socket";
    }
}

static void print_time(const struct timespec *time)
{
    char text[32], zone[8];
    struct tm tm;

    localtime_r(&time->tv_sec, &tm);
    strftime(text, sizeof(text), "%Y-%m-%d %H:%M:%S", &tm);
    strftime(zone, sizeof(zone), "%z", &tm);
    printf("%s.%09ld %s", text, (long)time->tv_nsec, zone);
}

static void print_field(char letter, const char *path, const struct stat *st)
{
    const struct passwd *user;
    const struct group *group;
    char mode[11], *target;

    switch (letter) {
    case 'n': fputs(path, stdout); break;
    case 'N':
        fputs(path, stdout);
        target = S_ISLNK(st->st_mode) ? cu_read_link(path) : NULL;
        if (target)
            printf(" -> %s", target);
        free(target);
        break;
    case 's': printf("%llu", (unsigned long long)st->st_size); break;
    case 'b': printf("%llu", (unsigned long long)st->st_blocks); break;
    case 'B': fputs("512", stdout); break;
    case 'o': printf("%lu", (unsigned long)st->st_blksize); break;
    case 'a': printf("%o", st->st_mode & 07777); break;
    case 'A':
        cu_format_mode(st->st_mode, mode);
        fputs(mode, stdout);
        break;
    case 'f': printf("%x", st->st_mode); break;
    case 'F': fputs(type_name(st), stdout); break;
    case 'u': printf("%u", st->st_uid); break;
    case 'g': printf("%u", st->st_gid); break;
    case 'U':
        user = getpwuid(st->st_uid);
        fputs(user ? user->pw_name : "UNKNOWN", stdout);
        break;
    case 'G':
        group = getgrgid(st->st_gid);
        fputs(group ? group->gr_name : "UNKNOWN", stdout);
        break;
    case 'h': printf("%lu", (unsigned long)st->st_nlink); break;
    case 'i': printf("%llu", (unsigned long long)st->st_ino); break;
    case 'd': printf("%llu", (unsigned long long)st->st_dev); break;
    case 't': printf("%x", (unsigned)major(st->st_rdev)); break;
    case 'T': printf("%x", (unsigned)minor(st->st_rdev)); break;
    case 'x': print_time(&st->st_atim); break;
    case 'y': print_time(&st->st_mtim); break;
    case 'z': print_time(&st->st_ctim); break;
    case 'X': printf("%lld", (long long)st->st_atim.tv_sec); break;
    case 'Y': printf("%lld", (long long)st->st_mtim.tv_sec); break;
    case 'Z': printf("%lld", (long long)st->st_ctim.tv_sec); break;
    case '%': putchar('%'); break;
    default:  printf("%%%c", letter); break;
    }
}

static void print(const char *text, const char *path, const struct stat *st)
{
    for (; *text; text++) {
        if (*text == '%' && text[1])
            print_field(*++text, path, st);
        else
            putchar(*text);
    }
    putchar('\n');
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), status = 0;

    for (int i = 0; i < count; i++) {
        struct stat st;

        if ((follow ? stat : lstat)(argv[i], &st) < 0) {
            cu_perror("stat", argv[i]);
            status = 1;
            continue;
        }
        if (format) {
            print(format, argv[i], &st);
            continue;
        }
        print("  File: %N\n  Size: %s\tBlocks: %b\tIO block: %o\t%F", argv[i], &st);
        if (S_ISCHR(st.st_mode) || S_ISBLK(st.st_mode))
            print("Device: %d\tInode: %i\tLinks: %h\tNumber: %t,%T", argv[i], &st);
        else
            print("Device: %d\tInode: %i\tLinks: %h", argv[i], &st);
        print("Access: (%a/%A)  Uid: (%u/%U)   Gid: (%g/%G)\n"
              "Access: %x\nModify: %y\nChange: %z", argv[i], &st);
    }
    return cu_finish("stat", status, 1);
}
