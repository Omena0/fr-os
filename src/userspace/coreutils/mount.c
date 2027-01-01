/*
 * mount.c - mount a filesystem: mount [-t type] [-o options] source directory
 *
 *   -t  the kind of filesystem; without it those for disks are tried
 *   -o  ro, rw, nosuid, nodev, noexec, sync, noatime, nodiratime, relatime, strictatime,
 *       bind, rbind, move, remount, and options for the filesystem itself
 *   -r  the same as -o ro
 *   -B, -M  the same as -o bind and -o move
 *
 * With -o remount, the source can be left out. Without arguments, mount lists what is
 * mounted.
 */
#include "util.h"
#include <errno.h>
#include <getopt.h>
#include <mntent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>

static const struct {
    const char *name;
    unsigned long set, clear;
} options[] = {
    { "ro", MS_RDONLY, 0 },           { "rw", 0, MS_RDONLY },
    { "nosuid", MS_NOSUID, 0 },       { "suid", 0, MS_NOSUID },
    { "nodev", MS_NODEV, 0 },         { "dev", 0, MS_NODEV },
    { "noexec", MS_NOEXEC, 0 },       { "exec", 0, MS_NOEXEC },
    { "sync", MS_SYNCHRONOUS, 0 },    { "async", 0, MS_SYNCHRONOUS },
    { "noatime", MS_NOATIME, 0 },     { "atime", 0, MS_NOATIME },
    { "nodiratime", MS_NODIRATIME, 0 }, { "diratime", 0, MS_NODIRATIME },
    { "relatime", MS_RELATIME, 0 },   { "strictatime", MS_STRICTATIME, 0 },
    { "bind", MS_BIND, 0 },           { "rbind", MS_BIND | MS_REC, 0 },
    { "move", MS_MOVE, 0 },           { "remount", MS_REMOUNT, 0 },
    { "defaults", 0, 0 },
};

static const char *const disk_types[] = { "ext4", "frfs" };

static unsigned long flags;
static char data[1024];

static int add_data(const char *option)
{
    size_t used = strlen(data);

    if (used + strlen(option) + 2 > sizeof(data)) {
        fprintf(stderr, "mount: too many options\n");
        return -1;
    }
    if (used)
        strcat(data, ",");
    strcat(data, option);
    return 0;
}

static int parse_options(char *list)
{
    char *save, *option = strtok_r(list, ",", &save);

    for (; option; option = strtok_r(NULL, ",", &save)) {
        size_t i = 0;

        while (i < sizeof(options) / sizeof(*options) && strcmp(options[i].name, option))
            i++;
        if (i == sizeof(options) / sizeof(*options)) {
            if (add_data(option) < 0)
                return -1;
            continue;
        }
        flags = (flags | options[i].set) & ~options[i].clear;
    }
    return 0;
}

/* Without a type, try those that are on disks. A disk with something else is EINVAL. */
static int mount_any(const char *source, const char *target)
{
    for (size_t i = 0; i < sizeof(disk_types) / sizeof(*disk_types); i++) {
        if (mount(source, target, disk_types[i], flags, data) == 0)
            return 0;
        if (errno != EINVAL && errno != ENODEV)
            return -1;
    }
    return -1;
}

static int list_mounts(const char *type)
{
    FILE *f = setmntent(MOUNTED, "r");
    struct mntent *m;

    if (!f) {
        cu_perror("mount", MOUNTED);
        return 1;
    }
    while ((m = getmntent(f)))
        if (!type || !strcmp(type, m->mnt_type))
            printf("%s on %s type %s (%s)\n", m->mnt_fsname, m->mnt_dir, m->mnt_type,
                   m->mnt_opts);
    endmntent(f);
    return 0;
}

int main(int argc, char **argv)
{
    const char *type = NULL, *source, *target;
    int c, rc;

    while ((c = getopt(argc, argv, "t:o:rBM")) != -1) {
        switch (c) {
        case 't': type = optarg; break;
        case 'r': flags |= MS_RDONLY; break;
        case 'B': flags |= MS_BIND; break;
        case 'M': flags |= MS_MOVE; break;
        case 'o':
            if (parse_options(optarg) < 0)
                return 1;
            break;
        default:
            return 1;
        }
    }
    argc -= optind;
    argv += optind;
    if (!argc && !flags)
        return list_mounts(type);
    if (argc != 2 && !(argc == 1 && (flags & MS_REMOUNT))) {
        fprintf(stderr, "usage: mount [-rBM] [-t type] [-o options] source directory\n");
        return 1;
    }
    source = argc == 2 ? argv[0] : "";
    target = argv[argc - 1];
    if (type || (flags & (MS_BIND | MS_MOVE | MS_REMOUNT)))
        rc = mount(source, target, type, flags, data);
    else
        rc = mount_any(source, target);
    if (rc < 0) {
        cu_perror("mount", target);
        return 1;
    }
    return 0;
}
