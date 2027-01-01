/* poweroff - write everything to the disks, and turn the machine off. */
#include <stdio.h>

extern int sys_shutdown(int fn);

int main(void)
{
    if (sys_shutdown(0) < 0) {
        perror("poweroff");
        return 1;
    }
    return 0;
}
