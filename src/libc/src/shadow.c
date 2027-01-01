/*
 * shadow.c - reading /etc/shadow.
 */
#include <shadow.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHADOW_FILE "/etc/shadow"
#define FIELDS 9

static long number(const char *field)
{
    return *field ? strtol(field, NULL, 10) : -1;
}

/* name:hash:last change:min:max:warn:inactive:expire:flag */
struct spwd *getspnam(const char *name)
{
    static char line[1024];
    static struct spwd entry;
    FILE *file = fopen(SHADOW_FILE, "re");
    char *fields[FIELDS] = { NULL }, *rest = line;

    if (!file)
        return NULL;
    while (fgets(line, sizeof(line), file)) {
        rest = line;
        line[strcspn(line, "\n")] = '\0';
        for (int i = 0; i < FIELDS; i++)
            fields[i] = strsep(&rest, ":");
        if (fields[1] && !strcmp(fields[0], name))
            break;
        fields[1] = NULL;
    }
    fclose(file);
    if (!fields[1])
        return NULL;
    for (int i = 2; i < FIELDS; i++)
        if (!fields[i])
            fields[i] = "";
    entry = (struct spwd){
        .sp_namp = fields[0], .sp_pwdp = fields[1], .sp_lstchg = number(fields[2]),
        .sp_min = number(fields[3]), .sp_max = number(fields[4]), .sp_warn = number(fields[5]),
        .sp_inact = number(fields[6]), .sp_expire = number(fields[7]),
        .sp_flag = (unsigned long)number(fields[8]),
    };
    return &entry;
}
