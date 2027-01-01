/*
 * ls.c - list files: ls [-a] [-d] [-l] [file...]
 *
 *   -a  also names that start with a dot
 *   -d  a directory itself, not what is in it
 *   -l  type and permissions, links, owner, size, time of change, and name
 */
#include "util.h"
#include <dirent.h>
#include <getopt.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

static bool show_all, show_long, dirs_as_files;

struct names {
    char **list;
    size_t count, room;
};

static bool names_add(struct names *n, const char *name)
{
    if (n->count == n->room) {
        size_t room = n->room ? n->room * 2 : 32;
        char **list = realloc(n->list, room * sizeof(*list));

        if (!list)
            return false;
        n->list = list;
        n->room = room;
    }
    n->list[n->count] = strdup(name);
    return n->list[n->count] && ++n->count;
}

static void names_free(struct names *n)
{
    for (size_t i = 0; i < n->count; i++)
        free(n->list[i]);
    free(n->list);
}

static int by_name(const void *a, const void *b)
{
    return strcmp(*(char *const *)a, *(char *const *)b);
}

static char type_letter(mode_t mode)
{
    switch (mode & S_IFMT) {
    case S_IFDIR: return 'd';
    case S_IFLNK: return 'l';
    case S_IFCHR: return 'c';
    case S_IFBLK: return 'b';
    default:      return '-';
    }
}

static void print_long(const char *path, const char *name, const struct stat *st)
{
    char mode[11] = "?rwxrwxrwx", size[24], when[32], target[256];
    struct tm tm;

    mode[0] = type_letter(st->st_mode);
    for (int bit = 0; bit < 9; bit++)
        if (!(st->st_mode & (0400 >> bit)))
            mode[1 + bit] = '-';
    if (S_ISCHR(st->st_mode) || S_ISBLK(st->st_mode))
        snprintf(size, sizeof(size), "%u,%u", (unsigned)major(st->st_rdev),
                 (unsigned)minor(st->st_rdev));
    else
        snprintf(size, sizeof(size), "%llu", (unsigned long long)st->st_size);
    localtime_r(&st->st_mtime, &tm);
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &tm);
    printf("%s %2u %3u %3u %8s %s %s", mode, (unsigned)st->st_nlink,
           (unsigned)st->st_uid, (unsigned)st->st_gid, size, when, name);
    if (S_ISLNK(st->st_mode)) {
        ssize_t n = readlink(path, target, sizeof(target) - 1);

        if (n >= 0) {
            target[n] = '\0';
            printf(" -> %s", target);
        }
    }
    putchar('\n');
}

/* One line, for the file at `path`. */
static int show(const char *path, const char *name)
{
    struct stat st;

    if (!show_long) {
        puts(name);
        return 0;
    }
    if (lstat(path, &st) < 0) {
        cu_perror("ls", path);
        return 1;
    }
    print_long(path, name, &st);
    return 0;
}

static int list_dir(const char *path)
{
    struct names names = { 0 };
    struct dirent *de;
    DIR *d = opendir(path);
    int rc = 0;

    if (!d) {
        cu_perror("ls", path);
        return 1;
    }
    while ((de = readdir(d)) != NULL) {
        if (de->d_name[0] == '.' && !show_all)
            continue;
        if (!names_add(&names, de->d_name)) {
            cu_perror("ls", path);
            rc = 1;
            break;
        }
    }
    closedir(d);
    qsort(names.list, names.count, sizeof(*names.list), by_name);
    for (size_t i = 0; i < names.count; i++) {
        char full[512];

        snprintf(full, sizeof(full), "%s/%s", path, names.list[i]);
        rc |= show(full, names.list[i]);
    }
    names_free(&names);
    return rc;
}

static bool is_dir(const char *path)
{
    struct stat st;

    /* With -l a link is shown as such, unless a slash asks for what it points to. */
    if ((show_long && path[0] && path[strlen(path) - 1] != '/' ? lstat(path, &st)
                                                               : stat(path, &st)) < 0)
        return false;
    return S_ISDIR(st.st_mode) && !dirs_as_files;
}

int main(int argc, char **argv)
{
    int opt, rc = 0, shown = 0;

    while ((opt = getopt(argc, argv, "adl")) != -1) {
        switch (opt) {
        case 'a': show_all = true; break;
        case 'd': dirs_as_files = true; break;
        case 'l': show_long = true; break;
        default:
            fprintf(stderr, "usage: ls [-a] [-d] [-l] [file...]\n");
            return 2;
        }
    }
    if (optind == argc)
        return dirs_as_files ? show(".", ".") : list_dir(".");

    /* Files first, so that they are not taken for part of a directory. */
    for (int i = optind; i < argc; i++) {
        struct stat st;

        if (is_dir(argv[i]))
            continue;
        if (lstat(argv[i], &st) < 0) {
            cu_perror("ls", argv[i]);
            rc = 1;
            continue;
        }
        rc |= show(argv[i], argv[i]);
        shown++;
    }
    for (int i = optind; i < argc; i++) {
        if (!is_dir(argv[i]))
            continue;
        if (argc - optind > 1)
            printf("%s%s:\n", shown ? "\n" : "", argv[i]);
        rc |= list_dir(argv[i]);
        shown++;
    }
    return rc;
}
