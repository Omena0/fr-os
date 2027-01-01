/*
 * help.c - what there is to run.
 */
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DIRECTORY "/bin"
#define LINE_MAX_WIDTH 78

static int is_shown(const struct dirent *entry)
{
    return entry->d_name[0] != '.';
}

int main(void)
{
    struct dirent **entries;
    int count = scandir(DIRECTORY, &entries, is_shown, alphasort), column = 0;

    if (count < 0) {
        perror("help: " DIRECTORY);
        return 1;
    }
    puts("Programs:");
    for (int i = 0; i < count; i++) {
        int width = (int)strlen(entries[i]->d_name) + 2;

        if (column && column + width > LINE_MAX_WIDTH) {
            putchar('\n');
            column = 0;
        }
        printf("  %s", entries[i]->d_name);
        column += width;
        free(entries[i]);
    }
    free(entries);
    puts("\n\nShell: pipes, redirection, variables, if, for, while, case, functions, jobs and more.");
    puts("Keys: Tab completes, ^R searches what you typed before, ^C ends the running command, "
         "and ^Z stops it.");
    return 0;
}
