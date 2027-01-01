/*
 * lsusb.c - list what is connected to USB.
 */
#include "util.h"
#include <string.h>

int main(void)
{
    FILE *f = fopen("/proc/usb", "r");
    char line[256], name[32], id[16], speed[16], class[16], driver[64], last[32] = "";
    unsigned interface;

    if (!f) {
        fprintf(stderr, "lsusb: there is no USB controller\n");
        return 1;
    }
    /* A device has a line for each of its interfaces. */
    while (fgets(line, sizeof(line), f)) {
        if (sscanf(line, "%31s %15s %15s %u %15s %63s", name, id, speed, &interface, class,
                   driver) != 6)
            continue;
        if (strcmp(name, last))
            printf("%s%s: ID %s, %s Mbit/s:", *last ? "\n" : "", name, id, speed);
        printf(" %s", strcmp(driver, "-") ? driver : "(no driver)");
        snprintf(last, sizeof(last), "%s", name);
    }
    if (*last)
        putchar('\n');
    fclose(f);
    return 0;
}
