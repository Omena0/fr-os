/*
 * df.c - the space on filesystems.
 */
#include "util.h"
#include <args.h>
#include <mntent.h>
#include <sys/statfs.h>

static bool with_unit, count_files;

static const struct arg_option options[] = {
    ARG_FLAG('h', "human-readable", &with_unit, "sizes such as 1.2M, and not in KiB"),
    ARG_FLAG('i', "inodes", &count_files, "the number of files, and not the space"),
    ARG_END
};

static const struct arg_program program = {
    .name = "df", .operands = "[file...]",
    .summary = "Print the space on the filesystems of these files, or on all that have any.",
    .options = options, .failure = 1,
};

static void print_row(const char *name, unsigned long long total, unsigned long long used,
                      unsigned long long free)
{
    char text[3][24], share[8] = "-";
    unsigned long long values[3] = { total, used, free };

    for (int i = 0; i < 3; i++) {
        if (with_unit && !count_files)
            cu_format_size(values[i], text[i], sizeof(text[i]));
        else
            snprintf(text[i], sizeof(text[i]), "%llu", count_files ? values[i] : values[i] / 1024);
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
    int count = args_parse(&program, argc, &argv), status = 0;

    printf("%10s %10s %10s %5s  %s\n",
           count_files ? "Files" : with_unit ? "Size" : "KiB", "Used", "Free", "Use",
           "Path");
    if (!count)
        status = show_all();
    for (int i = 0; i < count; i++)
        status |= show(argv[i], false);
    return cu_finish("df", status, 1);
}
