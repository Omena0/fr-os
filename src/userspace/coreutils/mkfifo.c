/*
 * mkfifo.c - make pipes that have a name.
 */
#include "util.h"
#include <args.h>
#include <sys/stat.h>

static const char *mode_text;
static mode_t mode = 0666;

static const struct arg_option options[] = {
    ARG_STRING('m', "mode", &mode_text, "MODE", "permissions as for chmod, whatever the umask"),
    ARG_END
};

static const struct arg_program program = {
    .name = "mkfifo", .operands = "name...", .summary = "Make pipes that have a name.",
    .options = options, .min = 1, .failure = 1,
};

int main(int argc, char **argv)
{
    int count = args_parse(&program, argc, &argv);
    bool ok = true;

    if (mode_text && !cu_parse_mode(mode_text, mode, false, 0, &mode))
        args_fail(&program, "%s is not a mode", mode_text);
    for (int i = 0; i < count; i++) {
        if (mkfifo(argv[i], mode) < 0 || (mode_text && chmod(argv[i], mode) < 0)) {
            cu_perror("mkfifo", argv[i]);
            ok = false;
        }
    }
    return !ok;
}
