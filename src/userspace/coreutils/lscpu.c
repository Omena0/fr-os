/*
 * lscpu.c - what the processor is, from /proc/cpuinfo.
 */
#include "util.h"
#include <string.h>

/* The columns of the first processor that are worth showing. */
static const char *const shown[] = {
    "vendor_id", "model name", "cpu family", "model", "stepping", "cpu MHz", "flags",
};

int main(void)
{
    FILE *f = fopen("/proc/cpuinfo", "r");
    char line[2048];
    int count = 0;

    if (!f) {
        cu_perror("lscpu", "/proc/cpuinfo");
        return 1;
    }
    while (fgets(line, sizeof(line), f)) {
        char *value = strchr(line, ':');
        size_t length = strcspn(line, "\t:");

        if (!value)
            continue;
        line[length] = '\0';
        count += !strcmp(line, "processor");
        for (size_t i = 0; count == 1 && i < sizeof(shown) / sizeof(*shown); i++)
            if (!strcmp(line, shown[i]))
                printf("%-12s%s", line, value + 1);
    }
    fclose(f);
    printf("%-12s %d\n", "processors", count);
    return 0;
}
