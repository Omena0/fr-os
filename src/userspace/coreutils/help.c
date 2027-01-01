#include <stdio.h>

static const char *tools[] = {
    "beep", "cat", "clear", "cp", "date", "df", "echo", "env", "false", "free", "head", "help",
    "insmod", "ls", "lscpu", "lsmod", "lsusb", "mem", "mkdir", "modinfo", "mount", "poweroff", "ps", "pwd", "rm",
    "rmmod", "showkey", "sleep", "strlen", "tail", "time", "touch", "true", "umount", "uname", "uptime",
    "whoami", NULL
};

int main(void)
{
    puts("Fr OS coreutils:");
    for (int i = 0; tools[i]; i++)
        printf("  %s\n", tools[i]);
    puts("Shell: pipes, redirection, variables, if, for, while, case, functions, jobs and more.");
    puts("Keys: Tab completes, ^R searches what you typed before, ^C ends the running command, "
         "and ^Z stops it.");
    return 0;
}
