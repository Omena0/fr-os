/*
 * du.c - how much of the disk files take.
 */
#include "util.h"
#include "files.h"
#include <args.h>
#include <dirent.h>
#include <limits.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static bool all, summary, human, apparent, total, one_filesystem, bytes;
static long depth = LONG_MAX;
static int status;

static const struct arg_option options[] = {
    ARG_FLAG('a', "all", &all, "files too, and not only directories"),
    ARG_FLAG('s', "summarize", &summary, "only one line for each operand"),
    ARG_NUMBER('d', "max-depth", &depth, "N", "only directories so many levels down"),
    ARG_FLAG('h', "human-readable", &human, "sizes such as 1.2M, and not in KiB"),
    ARG_FLAG('b', "bytes", &bytes, "the sizes of the files themselves, in bytes"),
    ARG_FLAG(0, "apparent-size", &apparent, "those sizes, and not what they take on the disk"),
    ARG_FLAG('c', "total", &total, "a line for all of it"),
    ARG_FLAG('x', "one-file-system", &one_filesystem, "nothing that is mounted in there"),
    ARG_END
};

static const struct arg_program program = {
    .name = "du", .operands = "[file...]", .summary = "Print how much of the disk files take.",
    .options = options, .failure = 1,
};

/* Files with several names count once. */
static struct seen { dev_t dev; ino_t ino; } *seen;
static size_t seen_count, seen_room;

static bool was_seen(const struct stat *st)
{
    for (size_t i = 0; i < seen_count; i++)
        if (seen[i].dev == st->st_dev && seen[i].ino == st->st_ino)
            return true;
    if (seen_count == seen_room)
        seen = cu_resize(seen, (seen_room = seen_room ? 2 * seen_room : 64) * sizeof(*seen));
    seen[seen_count++] = (struct seen){ st->st_dev, st->st_ino };
    return false;
}

static void print(unsigned long long size, const char *path)
{
    char text[32];

    if (human)
        cu_format_size(size, text, sizeof(text));
    else
        snprintf(text, sizeof(text), "%llu", bytes ? size : (size + 1023) / 1024);
    printf("%s\t%s\n", text, path);
}

static void failed(const char *path)
{
    cu_perror("du", path);
    status = 1;
}

static unsigned long long measure(const char *path, long level, dev_t dev)
{
    unsigned long long size;
    struct dirent *entry;
    struct stat st;
    DIR *dir;

    if (lstat(path, &st) < 0) {
        failed(path);
        return 0;
    }
    if (level && one_filesystem && st.st_dev != dev)
        return 0;
    if (!S_ISDIR(st.st_mode) && st.st_nlink > 1 && was_seen(&st))
        return 0;
    size = apparent ? (unsigned long long)st.st_size : (unsigned long long)st.st_blocks * 512;
    if (S_ISDIR(st.st_mode)) {
        dir = opendir(path);
        if (!dir)
            failed(path);
        while (dir && (entry = readdir(dir)) != NULL) {
            char *full;

            if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
                continue;
            full = cu_join(path, entry->d_name);
            size += measure(full, level + 1, st.st_dev);
            free(full);
        }
        if (dir)
            closedir(dir);
    }
    if (!level || (level <= depth && (all || S_ISDIR(st.st_mode))))
        print(size, path);
    return size;
}

int main(int argc, char **argv)
{
    static char *here[] = { ".", NULL };
    int count = args_parse(&program, argc, &argv);
    unsigned long long sum = 0;

    apparent |= bytes;
    if (summary)
        depth = 0;
    if (!count) {
        argv = here;
        count = 1;
    }
    for (int i = 0; i < count; i++)
        sum += measure(argv[i], 0, 0);
    if (total)
        print(sum, "total");
    return cu_finish("du", status, 1);
}
