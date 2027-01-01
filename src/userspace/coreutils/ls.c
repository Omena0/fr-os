/*
 * ls.c - list files.
 *
 * On a terminal the names are in columns and have colours, otherwise there is one on each line.
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <dirent.h>
#include <errno.h>
#include <grp.h>
#include <pwd.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>
#include <time.h>
#include <unistd.h>

enum { SORT_NAME, SORT_TIME, SORT_SIZE, SORT_NOT };
enum { FORMAT_AUTO, FORMAT_LINES, FORMAT_COLUMNS, FORMAT_LONG };
enum { HIDE_DOTS, HIDE_ITSELF, HIDE_NOTHING };

static int order = SORT_NAME, format = FORMAT_AUTO, hidden = HIDE_DOTS;
static bool dirs_as_files, human, reverse, recursive, mark_types, inodes, numbers, follow;
static const char *color_when = "auto";
static bool colors;
static long width = 80;
static int status;             /* 1 for something inside of a directory, and 2 for an operand */

static const struct arg_option options[] = {
    ARG_CHOICE('a', "all", &hidden, HIDE_NOTHING, "also names that start with a dot"),
    ARG_CHOICE('A', "almost-all", &hidden, HIDE_ITSELF, "the same without . and .."),
    ARG_CHOICE('l', "long", &format, FORMAT_LONG,
               "permissions, links, owner, group, size and time of change"),
    ARG_CHOICE('1', NULL, &format, FORMAT_LINES, "one name on each line"),
    ARG_CHOICE('C', NULL, &format, FORMAT_COLUMNS, "names in columns"),
    ARG_FLAG('d', "directory", &dirs_as_files, "a directory itself, not what is in it"),
    ARG_FLAG('F', "classify", &mark_types, "add one of / @ * | = for the type"),
    ARG_FLAG('h', "human-readable", &human, "sizes such as 1.2M"),
    ARG_FLAG('i', "inode", &inodes, "the number of each file"),
    ARG_FLAG('L', "dereference", &follow, "what links lead to"),
    ARG_FLAG('n', "numeric-uid-gid", &numbers, "numbers of users and groups, with -l"),
    ARG_FLAG('R', "recursive", &recursive, "directories in directories too"),
    ARG_FLAG('r', "reverse", &reverse, "the other way round"),
    ARG_CHOICE('S', NULL, &order, SORT_SIZE, "the largest first"),
    ARG_CHOICE('t', NULL, &order, SORT_TIME, "the newest first"),
    ARG_CHOICE('U', NULL, &order, SORT_NOT, "in the order of the directory"),
    ARG_STRING(0, "color", &color_when, "WHEN", "always, never, or auto for a terminal"),
    ARG_END
};

static const struct arg_program program = {
    .name = "ls", .operands = "[file...]", .summary = "List files.", .options = options,
};

struct file {
    char *name;
    struct stat st;
    char *target;               /* of a link, with -l */
    bool is_broken;             /* a link that leads to nothing */
};

struct files {
    struct file *list;
    size_t count, room;
};

static void failed(const char *path)
{
    cu_perror("ls", path);
    status = status ? status : 1;
}

/* ------------------------------------------------------------- collecting --- */

static void add(struct files *files, const char *path, const char *name, bool follow_link)
{
    struct file *file;

    if (files->count == files->room) {
        files->room = files->room ? files->room * 2 : 32;
        files->list = cu_resize(files->list, files->room * sizeof(*files->list));
    }
    file = &files->list[files->count];
    memset(file, 0, sizeof(*file));
    if ((follow_link ? stat : lstat)(path, &file->st) < 0 &&
        (!follow_link || lstat(path, &file->st) < 0)) {
        failed(path);
        return;
    }
    file->name = cu_copy_string(name);
    if (S_ISLNK(file->st.st_mode)) {
        struct stat target;

        file->is_broken = stat(path, &target) < 0;
        if (format == FORMAT_LONG)
            file->target = cu_read_link(path);
    }
    files->count++;
}

static void free_files(struct files *files)
{
    for (size_t i = 0; i < files->count; i++) {
        free(files->list[i].name);
        free(files->list[i].target);
    }
    free(files->list);
}

static int compare(const void *a, const void *b)
{
    const struct file *x = a, *y = b;
    int result = 0;

    if (order == SORT_SIZE)
        result = (x->st.st_size < y->st.st_size) - (x->st.st_size > y->st.st_size);
    if (order == SORT_TIME) {
        result = (x->st.st_mtim.tv_sec < y->st.st_mtim.tv_sec) -
                 (x->st.st_mtim.tv_sec > y->st.st_mtim.tv_sec);
        if (!result)
            result = (x->st.st_mtim.tv_nsec < y->st.st_mtim.tv_nsec) -
                     (x->st.st_mtim.tv_nsec > y->st.st_mtim.tv_nsec);
    }
    if (!result)
        result = strcmp(x->name, y->name);
    return reverse ? -result : result;
}

/* --------------------------------------------------------------- printing --- */

static const char *color_of(const struct file *file)
{
    mode_t mode = file->st.st_mode;

    if (S_ISDIR(mode))
        return (mode & (S_ISVTX | S_IWOTH)) == (S_ISVTX | S_IWOTH) ? "30;42" : "1;34";
    if (S_ISLNK(mode))
        return file->is_broken ? "1;31" : "1;36";
    if (S_ISCHR(mode) || S_ISBLK(mode))
        return "1;33";
    if (S_ISFIFO(mode))
        return "33";
    if (S_ISSOCK(mode))
        return "1;35";
    if (mode & (S_ISUID | S_ISGID))
        return "37;41";
    return mode & 0111 ? "1;32" : NULL;
}

static char type_mark(mode_t mode)
{
    return S_ISDIR(mode) ? '/' : S_ISLNK(mode) ? '@' : S_ISFIFO(mode) ? '|'
         : S_ISSOCK(mode) ? '=' : S_ISREG(mode) && mode & 0111 ? '*' : '\0';
}

static int digits(unsigned long long n)
{
    return snprintf(NULL, 0, "%llu", n);
}

static int width_of(const struct file *file)
{
    return cu_width(file->name) + (mark_types && type_mark(file->st.st_mode));
}

static void print_name(const struct file *file, int inode_width)
{
    const char *color = colors ? color_of(file) : NULL;
    char mark = mark_types ? type_mark(file->st.st_mode) : '\0';

    if (inodes)
        printf("%*llu ", inode_width, (unsigned long long)file->st.st_ino);
    if (color)
        printf("\033[%sm%s\033[0m", color, file->name);
    else
        fputs(file->name, stdout);
    if (mark && !(mark == '@' && file->target))
        putchar(mark);
}

/* Files of a directory mostly belong to the same user, so the last name is kept. */
static const char *user_name(uid_t uid)
{
    static char name[33];
    static uid_t last;
    const struct passwd *p;

    if (!*name || uid != last) {
        p = numbers ? NULL : getpwuid(uid);
        if (p)
            snprintf(name, sizeof(name), "%s", p->pw_name);
        else
            snprintf(name, sizeof(name), "%u", uid);
        last = uid;
    }
    return name;
}

static const char *group_name(gid_t gid)
{
    static char name[33];
    static gid_t last;
    const struct group *g;

    if (!*name || gid != last) {
        g = numbers ? NULL : getgrgid(gid);
        if (g)
            snprintf(name, sizeof(name), "%s", g->gr_name);
        else
            snprintf(name, sizeof(name), "%u", gid);
        last = gid;
    }
    return name;
}

static void format_size(const struct stat *st, char out[32])
{
    if (S_ISCHR(st->st_mode) || S_ISBLK(st->st_mode))
        snprintf(out, 32, "%u, %u", (unsigned)major(st->st_rdev), (unsigned)minor(st->st_rdev));
    else if (human)
        cu_format_size((unsigned long long)st->st_size, out, 32);
    else
        snprintf(out, 32, "%llu", (unsigned long long)st->st_size);
}

static int larger(int a, int b)
{
    return a > b ? a : b;
}

static void print_long(const struct files *files, int inode_width)
{
    int links = 0, user = 0, group = 0, size = 0;
    char text[32], mode[11];
    struct tm tm;

    for (size_t i = 0; i < files->count; i++) {
        const struct stat *st = &files->list[i].st;

        format_size(st, text);
        links = larger(links, digits(st->st_nlink));
        user = larger(user, (int)strlen(user_name(st->st_uid)));
        group = larger(group, (int)strlen(group_name(st->st_gid)));
        size = larger(size, (int)strlen(text));
    }
    for (size_t i = 0; i < files->count; i++) {
        const struct file *file = &files->list[i];
        const struct stat *st = &file->st;

        cu_format_mode(st->st_mode, mode);
        format_size(st, text);
        printf("%s %*llu %-*s %-*s %*s ", mode, links, (unsigned long long)st->st_nlink, user,
               user_name(st->st_uid), group, group_name(st->st_gid), size, text);
        localtime_r(&st->st_mtim.tv_sec, &tm);
        strftime(text, sizeof(text), "%Y-%m-%d %H:%M", &tm);
        printf("%s ", text);
        print_name(file, inode_width);
        if (file->target)
            printf(" -> %s", file->target);
        putchar('\n');
    }
}

/* As many columns as fit, each as wide as its longest name. They are read downwards. */
static void print_columns(const struct files *files, int inode_width)
{
    size_t count = files->count, rows = 0;
    int extra = (inodes ? inode_width + 1 : 0) + 2, *widths;
    bool fits = false;

    widths = cu_allocate((count + 1) * sizeof(*widths));
    while (!fits && ++rows < count) {
        long total = -2;

        for (size_t i = 0; i < count; i += rows) {
            int widest = 0;

            for (size_t j = i; j < i + rows && j < count; j++)
                widest = larger(widest, width_of(&files->list[j]));
            widths[i / rows] = widest;
            total += widest + extra;
        }
        fits = total <= width;
    }
    for (size_t row = 0; row < rows && row < count; row++) {
        for (size_t i = row; i < count; i += rows) {
            print_name(&files->list[i], inode_width);
            if (i + rows < count)
                printf("%*s", widths[i / rows] - width_of(&files->list[i]) + 2, "");
        }
        putchar('\n');
    }
    free(widths);
}

static void print_files(struct files *files)
{
    int inode_width = 0;

    if (order != SORT_NOT && files->count)
        qsort(files->list, files->count, sizeof(*files->list), compare);
    for (size_t i = 0; inodes && i < files->count; i++)
        inode_width = larger(inode_width, digits(files->list[i].st.st_ino));
    if (format == FORMAT_LONG) {
        print_long(files, inode_width);
    } else if (format == FORMAT_COLUMNS) {
        print_columns(files, inode_width);
    } else {
        for (size_t i = 0; i < files->count; i++) {
            print_name(&files->list[i], inode_width);
            putchar('\n');
        }
    }
}

/* ------------------------------------------------------------- directories --- */

static bool is_shown(const char *name)
{
    if (name[0] != '.' || hidden == HIDE_NOTHING)
        return true;
    return hidden == HIDE_ITSELF && strcmp(name, ".") && strcmp(name, "..");
}

/* How much of the disk the files of a directory take, in KiB. */
static void print_total(const struct files *files)
{
    unsigned long long blocks = 0;
    char text[32];

    for (size_t i = 0; i < files->count; i++)
        blocks += (unsigned long long)files->list[i].st.st_blocks;
    snprintf(text, sizeof(text), "%llu", (blocks + 1) / 2);
    if (human)
        cu_format_size(blocks * 512, text, sizeof(text));
    printf("total %s\n", text);
}

static void list_directory(const char *path, bool with_title)
{
    static bool printed;
    struct files files = { 0 };
    struct dirent *entry;
    DIR *dir = opendir(path);

    if (!dir) {
        failed(path);
        return;
    }
    while (errno = 0, (entry = readdir(dir)) != NULL) {
        char *full;

        if (!is_shown(entry->d_name))
            continue;
        full = cu_join(path, entry->d_name);
        add(&files, full, entry->d_name, follow);
        free(full);
    }
    if (errno)
        failed(path);
    closedir(dir);
    if (with_title)
        printf("%s%s:\n", printed ? "\n" : "", path);
    printed = true;
    if (format == FORMAT_LONG)
        print_total(&files);
    print_files(&files);
    for (size_t i = 0; recursive && i < files.count; i++) {
        const struct file *file = &files.list[i];

        if (S_ISDIR(file->st.st_mode) && strcmp(file->name, ".") && strcmp(file->name, "..")) {
            char *full = cu_join(path, file->name);

            list_directory(full, true);
            free(full);
        }
    }
    free_files(&files);
}

int main(int argc, char **argv)
{
    static char *here[] = { ".", NULL };
    struct files files = { 0 }, dirs = { 0 };
    struct winsize size;
    bool terminal = isatty(STDOUT_FILENO), follow_names;
    int count = args_parse(&program, argc, &argv);

    if (strcmp(color_when, "auto") && strcmp(color_when, "always") && strcmp(color_when, "never"))
        args_fail(&program, "--color can be always, never or auto");
    colors = !strcmp(color_when, "always") || (terminal && !strcmp(color_when, "auto"));
    if (format == FORMAT_AUTO)
        format = terminal ? FORMAT_COLUMNS : FORMAT_LINES;
    if (terminal && ioctl(STDOUT_FILENO, TIOCGWINSZ, &size) == 0 && size.ws_col)
        width = size.ws_col;
    if (!count) {
        argv = here;
        count = 1;
    }

    /* A link to a directory that was asked for is followed, unless it is about the link. */
    follow_names = follow || (format != FORMAT_LONG && !dirs_as_files && !mark_types);
    for (int i = 0; i < count; i++) {
        size_t before = files.count;

        add(&files, argv[i], argv[i], follow_names);
        if (files.count == before)
            status = 2;
        if (files.count == before || dirs_as_files ||
            !S_ISDIR(files.list[before].st.st_mode))
            continue;
        /* Files come first, so that they are not taken for part of a directory. */
        if (dirs.count == dirs.room) {
            dirs.room = dirs.room ? dirs.room * 2 : 8;
            dirs.list = cu_resize(dirs.list, dirs.room * sizeof(*dirs.list));
        }
        dirs.list[dirs.count++] = files.list[--files.count];
    }
    print_files(&files);
    if (files.count && dirs.count)
        putchar('\n');
    if (order != SORT_NOT && dirs.count)
        qsort(dirs.list, dirs.count, sizeof(*dirs.list), compare);
    for (size_t i = 0; i < dirs.count; i++)
        list_directory(dirs.list[i].name, count > 1 || recursive);
    free_files(&files);
    free_files(&dirs);
    return fflush(stdout) || ferror(stdout) ? 1 : status;
}
