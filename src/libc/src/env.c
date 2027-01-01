/*
 * env.c - the environment.
 *
 * It starts as the kernel has put it on the stack, and the program can give environ another
 * array at any time. So what this file has allocated is known by a list of its own.
 */
#include <errno.h>
#include <pthread.h>
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

static char **array;            /* ours, if environ still is it */
static size_t array_room;
static char **owned;            /* strings of setenv() that can be freed */
static size_t owned_count, owned_room;
static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;

static bool is_valid(const char *name)
{
    if (name && *name && !strchr(name, '='))
        return true;
    errno = EINVAL;
    return false;
}

static char **find(const char *name, size_t length)
{
    for (char **e = environ; e && *e; e++)
        if (!strncmp(*e, name, length) && (*e)[length] == '=')
            return e;
    return NULL;
}

/* Free the string if it was made here. */
static void drop(char *string)
{
    for (size_t i = 0; i < owned_count; i++)
        if (owned[i] == string) {
            owned[i] = owned[--owned_count];
            free(string);
            return;
        }
}

static bool grow(char ***list, size_t *room, size_t count)
{
    char **more;

    if (count <= *room)
        return true;
    more = realloc(*list, count * 2 * sizeof(*more));
    if (!more)
        return false;
    *list = more;
    *room = count * 2;
    return true;
}

/* Put "NAME=value" in the place of what has this name, or at the end. */
static bool put(char *string, size_t length)
{
    char **at = find(string, length);
    size_t count = 0;

    if (at) {
        char *old = *at;

        *at = string;
        drop(old);
        return true;
    }
    while (environ && environ[count])
        count++;
    if (environ != array || count + 2 > array_room) {
        bool ours = array && environ == array;
        char **from = environ;

        if (!grow(&array, &array_room, count + 2))
            return false;
        if (!ours && count)
            memcpy(array, from, count * sizeof(*array));
    }
    array[count] = string;
    array[count + 1] = NULL;
    environ = array;
    return true;
}

char *getenv(const char *name)
{
    size_t length = strlen(name);
    char **at = find(name, length);

    return at ? *at + length + 1 : NULL;
}

int setenv(const char *name, const char *value, int overwrite)
{
    size_t length, size;
    char *string;
    int rc = -1;

    if (!is_valid(name))
        return -1;
    length = strlen(name);
    pthread_mutex_lock(&lock);
    if (!overwrite && find(name, length)) {
        rc = 0;
    } else {
        size = strlen(value) + 1;
        string = malloc(length + 1 + size);
        if (string) {
            memcpy(string, name, length);
            string[length] = '=';
            memcpy(string + length + 1, value, size);
            if (grow(&owned, &owned_room, owned_count + 1) && put(string, length)) {
                owned[owned_count++] = string;
                rc = 0;
            } else {
                free(string);
            }
        }
    }
    pthread_mutex_unlock(&lock);
    return rc;
}

/* The string itself becomes part of the environment, and can be changed later. */
int putenv(char *string)
{
    char *equals = strchr(string, '=');
    bool ok;

    if (!equals)
        return unsetenv(string);
    if (equals == string) {
        errno = EINVAL;
        return -1;
    }
    pthread_mutex_lock(&lock);
    ok = put(string, (size_t)(equals - string));
    pthread_mutex_unlock(&lock);
    return ok ? 0 : -1;
}

int unsetenv(const char *name)
{
    size_t length;
    char **at;

    if (!is_valid(name))
        return -1;
    length = strlen(name);
    pthread_mutex_lock(&lock);
    while ((at = find(name, length)) != NULL) {
        char *old = *at;

        for (; *at; at++)
            *at = at[1];
        drop(old);
    }
    pthread_mutex_unlock(&lock);
    return 0;
}

int clearenv(void)
{
    pthread_mutex_lock(&lock);
    while (owned_count)
        free(owned[--owned_count]);
    free(array);
    array = NULL;
    array_room = 0;
    environ = NULL;
    pthread_mutex_unlock(&lock);
    return 0;
}
