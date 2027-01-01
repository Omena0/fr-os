/*
 * mntent.c - reading lists of mounts.
 */
#include <mntent.h>
#include <stdlib.h>
#include <string.h>

FILE *setmntent(const char *path, const char *mode)
{
    return fopen(path, mode);
}

int endmntent(FILE *stream)
{
    if (stream)
        fclose(stream);
    return 1;
}

static int is_octal(const char *s)
{
    for (int i = 0; i < 3; i++)
        if (s[i] < '0' || s[i] > '7')
            return 0;
    return 1;
}

/* Blanks in a name are written as a backslash and three octal digits. */
static char *next_column(char **line)
{
    char *start = *line + strspn(*line, " \t"), *from = start, *to = start;

    while (*from && *from != ' ' && *from != '\t' && *from != '\n') {
        if (*from == '\\' && is_octal(from + 1)) {
            *to++ = (char)((from[1] - '0') << 6 | (from[2] - '0') << 3 | (from[3] - '0'));
            from += 4;
        } else {
            *to++ = *from++;
        }
    }
    *line = *from ? from + 1 : from;
    *to = '\0';
    return start;
}

struct mntent *getmntent_r(FILE *stream, struct mntent *out, char *buf, int size)
{
    while (fgets(buf, size, stream)) {
        char *line = buf;
        size_t blanks = strspn(buf, " \t\n");

        if (!buf[blanks] || buf[blanks] == '#')
            continue;
        out->mnt_fsname = next_column(&line);
        out->mnt_dir = next_column(&line);
        out->mnt_type = next_column(&line);
        out->mnt_opts = next_column(&line);
        out->mnt_freq = atoi(next_column(&line));
        out->mnt_passno = atoi(next_column(&line));
        return out;
    }
    return NULL;
}

struct mntent *getmntent(FILE *stream)
{
    static struct mntent mount;
    static char buf[4096];

    return getmntent_r(stream, &mount, buf, sizeof(buf));
}

char *hasmntopt(const struct mntent *mount, const char *option)
{
    size_t len = strlen(option);
    char *at = mount->mnt_opts;

    while (at && *at) {
        if (!strncmp(at, option, len) && (!at[len] || at[len] == ',' || at[len] == '='))
            return at;
        at = strchr(at, ',');
        if (at)
            at++;
    }
    return NULL;
}
