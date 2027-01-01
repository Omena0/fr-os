#include <stdio.h>

static const char *tools[] = {
    "beep", "cat", "clear", "cp", "date", "df", "echo", "env", "false", "free", "head", "help",
    "insmod", "ls", "lscpu", "lsmod", "lsusb", "mem", "mkdir", "modinfo", "mount", "ps", "pwd", "rm",
    "rmmod", "showkey", "sleep", "strlen", "tail", "time", "touch", "true", "umount", "uname", "uptime",
    "whoami", NULL
};

int main(void)
{
    puts("Fr OS coreutils:");
    for (int i = 0; tools[i]; i++)
        printf("  %s\n", tools[i]);
    puts("Shell: cd, exit, jobs, fg [n], bg [n], and 'command &' to run in the "
         "background.");
    puts("Keys: ^C ends the running command, ^Z stops it.");
    return 0;
}
