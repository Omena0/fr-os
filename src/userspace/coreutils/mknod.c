/*
 * mknod.c - make a device or a pipe.
 */
#include "util.h"
#include <args.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/sysmacros.h>

static const char *mode_text;
static mode_t mode = 0666;

static const struct arg_option options[] = {
    ARG_STRING('m', "mode", &mode_text, "MODE", "permissions as for chmod, whatever the umask"),
    ARG_END
};

static const struct arg_program program = {
    .name = "mknod", .operands = "name type [major minor]",
    .summary = "Make a device (type b for a disk, c or u for others) or a pipe (type p).",
    .options = options, .min = 2, .max = 4, .failure = 1,
};

static unsigned parse_number(const char *text, unsigned most)
{
    char *end;
    unsigned long number = strtoul(text, &end, 0);

    if (*text < '0' || *text > '9' || *end || number > most)
        args_fail(&program, "%s is not the number of a device", text);
    return (unsigned)number;
}

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    const char *type = argv[1];
    dev_t device = 0;

    if (strlen(type) != 1 || !strchr("bcup", *type))
        args_fail(&program, "%s is not a type", type);
    if (count != (*type == 'p' ? 2 : 4))
        args_fail(&program, *type == 'p' ? "a pipe has no number"
                                         : "a device needs two numbers");
    if (mode_text && !cu_parse_mode(mode_text, mode, false, 0, &mode))
        args_fail(&program, "%s is not a mode", mode_text);
    if (*type != 'p')
        device = makedev(parse_number(argv[2], 0xFFFFFF), parse_number(argv[3], 0xFF));

    if (mknod(argv[0], mode | (*type == 'p' ? S_IFIFO : *type == 'b' ? S_IFBLK : S_IFCHR),
              device) < 0 || (mode_text && chmod(argv[0], mode) < 0)) {
        cu_perror("mknod", argv[0]);
        return 1;
    }
    return 0;
}
