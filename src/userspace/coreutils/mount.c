/*
 * mount.c - mount a filesystem, or list what is mounted.
 */
#include "util.h"
#include <errno.h>
#include <args.h>
#include <mntent.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mount.h>

static const struct {
    const char *name;
    unsigned long set, clear;
} mount_options[] = {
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
static bool read_only, bind, move;
static const char *type;

static void add_data(const char *option)
{
    size_t used = strlen(data);

    if (used + strlen(option) + 2 > sizeof(data)) {
        fprintf(stderr, "mount: too many options\n");
        exit(1);
    }
    snprintf(data + used, sizeof(data) - used, "%s%s", used ? "," : "", option);
}

static void parse_options(const char *text)
{
    char *list = cu_copy_string(text), *rest = list, *option;

    while ((option = strsep(&rest, ",")) != NULL) {
        size_t i = 0;

        while (i < sizeof(mount_options) / sizeof(*mount_options) &&
               strcmp(mount_options[i].name, option))
            i++;
        if (i < sizeof(mount_options) / sizeof(*mount_options))
            flags = (flags | mount_options[i].set) & ~mount_options[i].clear;
        else if (*option)
            add_data(option);
    }
    free(list);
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

static const struct arg_option options[] = {
    ARG_STRING('t', "types", &type, "TYPE", "the kind. Without it, those for disks are tried"),
    ARG_CALL('o', "options", parse_options, "LIST",
             "ro, rw, nosuid, nodev, noexec, sync, noatime, bind, move, remount, ..."),
    ARG_FLAG('r', "read-only", &read_only, "the same as -o ro"),
    ARG_FLAG('B', "bind", &bind, "the source is a directory, which is then at both places"),
    ARG_FLAG('M', "move", &move, "the source is a mount, which goes to another place"),
    ARG_END
};

static const struct arg_program program = {
    .name = "mount", .operands = "[source directory]",
    .summary = "Mount a filesystem, or without operands list what is mounted.",
    .options = options, .max = 2, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv), rc;
    const char *source, *target;

    flags |= (read_only ? MS_RDONLY : 0) | (bind ? MS_BIND : 0) | (move ? MS_MOVE : 0);
    if (!count && !flags)
        return list_mounts(type);
    if (count != 2 && !(count == 1 && (flags & MS_REMOUNT)))
        args_fail(&program, "it needs a source and a directory");
    source = count == 2 ? argv[0] : "";
    target = argv[count - 1];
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
