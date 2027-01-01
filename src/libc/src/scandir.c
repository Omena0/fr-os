/*
 * scandir.c - a whole directory as a sorted array.
 */
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>

int alphasort(const struct dirent **a, const struct dirent **b)
{
    return strcmp((*a)->d_name, (*b)->d_name);
}

int scandir(const char *path, struct dirent ***result,
            int (*wanted)(const struct dirent *),
            int (*compare)(const struct dirent **, const struct dirent **))
{
    DIR *dir = opendir(path);
    struct dirent **list = NULL, *entry;
    size_t count = 0, room = 0;
    int error;

    if (!dir)
        return -1;
    while (errno = 0, (entry = readdir(dir)) != NULL) {
        if (wanted && !wanted(entry))
            continue;
        if (count == room) {
            struct dirent **more = realloc(list, (room = room ? room * 2 : 16) * sizeof(*list));

            if (!more)
                break;
            list = more;
        }
        list[count] = malloc(sizeof(*entry));
        if (!list[count])
            break;
        memcpy(list[count++], entry, sizeof(*entry));
    }
    error = errno;
    closedir(dir);
    if (error) {
        while (count)
            free(list[--count]);
        free(list);
        errno = error;
        return -1;
    }
    if (compare && count)
        qsort(list, count, sizeof(*list), (int (*)(const void *, const void *))compare);
    *result = list;
    return (int)count;
}
