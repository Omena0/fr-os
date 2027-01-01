/*
 * df.c - the space on filesystems: df [-h] [-i] [file...]
 *
 *   -h  sizes with a unit, and not in KiB
 *   -i  the number of files, and not the space
 *
 * Without a file, all filesystems that have any space.
 */
#include "util.h"
#include <getopt.h>
#include <mntent.h>
#include <stdbool.h>
#include <sys/statfs.h>

static bool with_unit, count_files;

static void format_size(char *out, size_t size, unsigned long long bytes)
{
    static const char units[] = "BKMGT";
    unsigned long long tenths = bytes * 10;
    int unit = 0;

    if (!with_unit) {
        snprintf(out, size, "%llu", bytes / 1024);
        return;
    }
    for (; tenths >= 10240 && units[unit + 1]; unit++)
        tenths /= 1024;
    if (tenths < 100 && unit)
        snprintf(out, size, "%llu.%llu%c", tenths / 10, tenths % 10, units[unit]);
    else
        snprintf(out, size, "%llu%c", tenths / 10, units[unit]);
}

static void print_row(const char *name, unsigned long long total, unsigned long long used,
                      unsigned long long free)
{
    char text[3][24], share[8] = "-";
    unsigned long long values[3] = { total, used, free };

    for (int i = 0; i < 3; i++) {
        if (count_files)
            snprintf(text[i], sizeof(text[i]), "%llu", values[i]);
        else
            format_size(text[i], sizeof(text[i]), values[i]);
    }
    /* Rounded up, and of what a program could use. */
    if (used + free)
        snprintf(share, sizeof(share), "%llu%%",
                 (used * 100 + used + free - 1) / (used + free));
    printf("%10s %10s %10s %5s  %s\n", text[0], text[1], text[2], share, name);
}

static int show(const char *path, bool skip_empty)
{
    struct statfs st;
    unsigned long long unit;

    if (statfs(path, &st) < 0) {
        cu_perror("df", path);
        return 1;
    }
    if (skip_empty && !st.f_blocks)
        return 0;
    unit = (unsigned long long)st.f_frsize;
    if (count_files)
        print_row(path, st.f_files, st.f_files - st.f_ffree, st.f_ffree);
    else
        print_row(path, st.f_blocks * unit,
                  (st.f_blocks > st.f_bfree ? st.f_blocks - st.f_bfree : 0) * unit,
                  st.f_bavail * unit);
    return 0;
}

static int show_all(void)
{
    FILE *f = setmntent(MOUNTED, "r");
    struct mntent *m;
    int rc = 0;

    if (!f)
        return show("/", false);
    while ((m = getmntent(f)))
        rc |= show(m->mnt_dir, true);
    endmntent(f);
    return rc;
}

int main(int argc, char **argv)
{
    int rc = 0, c;

    while ((c = getopt(argc, argv, "hi")) != -1) {
        switch (c) {
        case 'h': with_unit = true; break;
        case 'i': count_files = true; break;
        default:  return 1;
        }
    }
    argc -= optind;
    argv += optind;
    printf("%10s %10s %10s %5s  %s\n",
           count_files ? "Files" : with_unit ? "Size" : "KiB", "Used", "Free", "Use",
           "Path");
    if (!argc)
        return show_all();
    for (int i = 0; i < argc; i++)
        rc |= show(argv[i], false);
    return rc;
}
