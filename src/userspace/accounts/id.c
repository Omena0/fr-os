/*
 * id.c - who somebody is.
 */
#include <args.h>
#include <grp.h>
#include <limits.h>
#include <pwd.h>
#include <stdbool.h>
#include <stdio.h>
#include <unistd.h>

static bool names;
static int status;

static const char *user_name(uid_t uid)
{
    const struct passwd *p = getpwuid(uid);

    return p ? p->pw_name : NULL;
}

static const char *group_name(gid_t gid)
{
    const struct group *g = getgrgid(gid);

    return g ? g->gr_name : NULL;
}

/* "7(name)", or only one of them if there is no more or not more was asked for. */
static void print_both(const char *label, unsigned id, const char *name)
{
    printf("%s%u", label, id);
    if (name)
        printf("(%s)", name);
}

static void print_one(unsigned id, const char *name, char after)
{
    if (names && name)
        printf("%s%c", name, after);
    else
        printf("%u%c", id, after);
    if (names && !name)
        status = 1;
}

static bool real;
static int what;

static const struct arg_option options[] = {
    ARG_CHOICE('u', "user", &what, 'u', "only the number of the user"),
    ARG_CHOICE('g', "group", &what, 'g', "only that of the group"),
    ARG_CHOICE('G', "groups", &what, 'G', "those of all groups"),
    ARG_FLAG('n', "name", &names, "names, and not numbers"),
    ARG_FLAG('r', "real", &real, "the real ones, and not the effective ones"),
    ARG_END
};

static const struct arg_program program = {
    .name = "id", .operands = "[user]",
    .summary = "Print who a user is, or who runs this.",
    .options = options, .max = 1,
};

int main(int argc, char **argv)
{
    int given = args_parse(&program, argc, &argv), count;
    uid_t uid = getuid(), euid = geteuid();
    gid_t gid = getgid(), egid = getegid(), groups[NGROUPS_MAX + 1];

    if (given) {
        const struct passwd *p = getpwnam(argv[0]);

        if (!p) {
            fprintf(stderr, "id: %s: there is no such user\n", argv[0]);
            return 1;
        }
        uid = euid = p->pw_uid;
        gid = egid = p->pw_gid;
        count = NGROUPS_MAX + 1;
        getgrouplist(argv[0], gid, groups, &count);
    } else {
        gid_t others[NGROUPS_MAX];
        int n = getgroups(NGROUPS_MAX, others);

        /* The effective one comes first, and may be among the others. */
        groups[0] = egid;
        count = 1;
        for (int i = 0; i < n; i++)
            if (others[i] != egid)
                groups[count++] = others[i];
    }

    if (what == 'u') {
        uid_t id = real ? uid : euid;

        print_one(id, user_name(id), '\n');
    } else if (what == 'g') {
        gid_t id = real ? gid : egid;

        print_one(id, group_name(id), '\n');
    } else if (what == 'G') {
        for (int i = 0; i < count; i++)
            print_one(groups[i], group_name(groups[i]), i + 1 < count ? ' ' : '\n');
    } else {
        print_both("uid=", uid, user_name(uid));
        print_both(" gid=", gid, group_name(gid));
        if (euid != uid)
            print_both(" euid=", euid, user_name(euid));
        if (egid != gid)
            print_both(" egid=", egid, group_name(egid));
        for (int i = 0; i < count; i++)
            print_both(i ? "," : " groups=", groups[i], group_name(groups[i]));
        putchar('\n');
    }
    return status;
}
