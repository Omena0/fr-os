/*
 * free.c - how the memory is used.
 */
#include "util.h"
#include <args.h>
#include <string.h>

static struct {
    const char *name;
    unsigned long long value;
} rows[] = {
    { "MemTotal:", 0 }, { "MemFree:", 0 }, { "MemAvailable:", 0 }, { "Cached:", 0 },
    { "Shmem:", 0 },
};
enum { TOTAL, FREE, AVAILABLE, CACHED, SHARED, ROWS };

static bool in_mib;

static const struct arg_option options[] = {
    ARG_FLAG('m', "mebi", &in_mib, "in MiB"),
    ARG_END
};

static const struct arg_program program = {
    .name = "free",
    .summary = "Print how the memory is used, in KiB.",
    .options = options, .max = -1, .failure = 1,
};

int main(int argc, char **argv)
{
    unsigned long long unit, value;
    char line[128], name[32];
    FILE *f;

    args_parse(&program, argc, &argv);
    unit = in_mib ? 1024 : 1;
    f = fopen("/proc/meminfo", "r");
    if (!f) {
        cu_perror("free", "/proc/meminfo");
        return 1;
    }
    while (fgets(line, sizeof(line), f))
        if (sscanf(line, "%31s %llu", name, &value) == 2)
            for (int i = 0; i < ROWS; i++)
                if (!strcmp(name, rows[i].name))
                    rows[i].value = value / unit;
    fclose(f);
    printf("%10s %10s %10s %10s %10s %10s\n", "Total", "Used", "Free", "Shared", "Cached",
           "Available");
    printf("%10llu %10llu %10llu %10llu %10llu %10llu\n", rows[TOTAL].value,
           rows[TOTAL].value - rows[FREE].value - rows[CACHED].value, rows[FREE].value,
           rows[SHARED].value, rows[CACHED].value, rows[AVAILABLE].value);
    return 0;
}
