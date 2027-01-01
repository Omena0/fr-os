/*
 * lsmod.c - list the modules in the kernel.
 */
#include "util.h"
#include <string.h>

int main(void)
{
    FILE *f = fopen("/proc/modules", "r");
    char line[512], name[64], users[256];
    unsigned long long size;
    unsigned uses;

    if (!f) {
        cu_perror("lsmod", "/proc/modules");
        return 1;
    }
    printf("%-20s %8s  %s\n", "Module", "KiB", "Used by");
    while (fgets(line, sizeof(line), f)) {
        size_t length;

        if (sscanf(line, "%63s %llu %u %255s", name, &size, &uses, users) != 4)
            continue;
        length = strlen(users);
        if (length && users[length - 1] == ',')
            users[length - 1] = '\0';
        printf("%-20s %8llu  %u %s\n", name, size / 1024, uses,
               strcmp(users, "-") ? users : "");
    }
    fclose(f);
    return 0;
}
