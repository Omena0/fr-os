/*
 * vars.c - variables and aliases.
 */
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include "sh.h"

#define BUCKETS 128

/* What a variable was before, for the end of its scope. */
struct saved {
    struct saved *next;
    char *name;                 /* NULL: a scope begins here */
    char *value;
    unsigned flags;
    bool existed;
};

static struct variable *variables[BUCKETS];
static struct saved *saved;
static struct alias *alias_list;
static time_t start_time;

/* ----------------------------------------------------------- variables ----- */

size_t name_length(const char *s)
{
    size_t n = 0;

    if (isdigit((unsigned char)*s))
        return 0;
    while (isalnum((unsigned char)s[n]) || s[n] == '_')
        n++;
    return n;
}

bool is_assignment(const char *word)
{
    size_t n = name_length(word);

    return n && (word[n] == '=' || (word[n] == '+' && word[n + 1] == '='));
}

static struct variable **bucket_of(const char *name)
{
    unsigned hash = 5381;

    for (const char *s = name; *s; s++)
        hash = hash * 33 + (unsigned char)*s;
    return &variables[hash % BUCKETS];
}

static struct variable *find(const char *name)
{
    struct variable *v = *bucket_of(name);

    while (v && strcmp(v->name, name))
        v = v->next;
    return v;
}

static struct variable *find_or_create(const char *name)
{
    struct variable *v = find(name), **bucket = bucket_of(name);

    if (v)
        return v;
    v = xmalloc(sizeof(*v));
    *v = (struct variable){ .next = *bucket, .name = xstrdup(name) };
    return *bucket = v;
}

static void drop(const char *name)
{
    struct variable **at = bucket_of(name), *v;

    while ((v = *at) != NULL && strcmp(v->name, name))
        at = &v->next;
    if (!v)
        return;
    *at = v->next;
    free(v->name);
    free(v->value);
    free(v);
}

/* Those whose value is not stored anywhere. */
static const char *computed(const char *name)
{
    static char number[24];
    long n;

    if (!strcmp(name, "RANDOM"))
        n = rand() & 0x7FFF;
    else if (!strcmp(name, "SECONDS"))
        n = (long)(time(NULL) - start_time);
    else if (!strcmp(name, "LINENO"))
        n = shell.line;
    else
        return NULL;
    snprintf(number, sizeof(number), "%ld", n);
    return number;
}

const char *var_get(const char *name)
{
    const struct variable *v = find(name);

    return v && v->value ? v->value : computed(name);
}

bool var_set(const char *name, const char *value)
{
    struct variable *v = find_or_create(name);
    char *copy;

    if (v->flags & VAR_READONLY) {
        fail("%s: this variable is read-only", name);
        return false;
    }
    copy = xstrdup(value);      /* `value` can be the old one */
    free(v->value);
    v->value = copy;
    if (shell.export_all)
        v->flags |= VAR_EXPORT;
    return true;
}

bool var_assign(const char *assignment)
{
    size_t length = name_length(assignment);
    char *name = xstrndup(assignment, length);
    const char *old = var_get(name);
    bool done;

    if (assignment[length] == '+') {
        struct text joined = { 0 };

        text_add_string(&joined, old ? old : "");
        text_add_string(&joined, assignment + length + 2);
        done = var_set(name, joined.s);
        text_free(&joined);
    } else {
        done = var_set(name, assignment + length + 1);
    }
    free(name);
    return done;
}

void var_add_flags(const char *name, unsigned flags)
{
    find_or_create(name)->flags |= flags;
}

void var_remove_flags(const char *name, unsigned flags)
{
    struct variable *v = find(name);

    if (v)
        v->flags &= ~flags;
}

bool var_unset(const char *name)
{
    const struct variable *v = find(name);

    if (v && v->flags & VAR_READONLY) {
        fail("%s: this variable is read-only", name);
        return false;
    }
    drop(name);
    return true;
}

void vars_init(char **environment)
{
    start_time = time(NULL);
    srand((unsigned)(start_time ^ shell.pid << 8));
    for (; *environment; environment++) {
        size_t length = name_length(*environment);
        char *name;

        if (!length || (*environment)[length] != '=')
            continue;
        name = xstrndup(*environment, length);
        var_set(name, *environment + length + 1);
        var_add_flags(name, VAR_EXPORT);
        free(name);
    }
}

static int compare(const void *a, const void *b)
{
    return strcmp((*(const struct variable *const *)a)->name,
                  (*(const struct variable *const *)b)->name);
}

void vars_print(const char *prefix, unsigned flags)
{
    const struct variable **list;
    size_t count = 0;

    for (unsigned i = 0; i < BUCKETS; i++)
        for (const struct variable *v = variables[i]; v; v = v->next)
            count++;
    list = xmalloc(count * sizeof(*list));
    count = 0;
    for (unsigned i = 0; i < BUCKETS; i++)
        for (const struct variable *v = variables[i]; v; v = v->next)
            if ((v->flags & flags) == flags && (v->value || flags))
                list[count++] = v;
    qsort(list, count, sizeof(*list), compare);
    for (size_t i = 0; i < count; i++) {
        struct text value = { 0 };

        if (list[i]->value)
            quote(&value, list[i]->value);
        printf("%s%s%s%s\n", prefix, list[i]->name, list[i]->value ? "=" : "",
               value.s ? value.s : "");
        text_free(&value);
    }
    free(list);
}

char **vars_environment(void)
{
    static struct list all;

    list_free(&all);
    for (unsigned i = 0; i < BUCKETS; i++) {
        for (const struct variable *v = variables[i]; v; v = v->next) {
            struct text entry = { 0 };

            if (!(v->flags & VAR_EXPORT) || !v->value)
                continue;
            text_add_string(&entry, v->name);
            text_add_char(&entry, '=');
            text_add_string(&entry, v->value);
            list_add(&all, text_take(&entry));
        }
    }
    if (!all.items)             /* it needs its NULL */
        all = (struct list){ .items = memset(xmalloc(sizeof(char *)), 0, sizeof(char *)) };
    return all.items;
}

/* -------------------------------------------------------------- scopes ----- */

static void save(const char *name)
{
    const struct variable *v = name ? find(name) : NULL;
    struct saved *s = xmalloc(sizeof(*s));

    *s = (struct saved){ .next = saved, .name = name ? xstrdup(name) : NULL,
                         .value = v && v->value ? xstrdup(v->value) : NULL,
                         .flags = v ? v->flags : 0, .existed = v != NULL };
    saved = s;
}

void scope_begin(void)
{
    save(NULL);
}

bool scope_exists(void)
{
    return saved != NULL;
}

void scope_save(const char *name)
{
    save(name);
}

void scope_end(void)
{
    bool last = false;

    while (!last) {
        struct saved *s = saved;

        saved = s->next;
        last = !s->name;
        if (s->existed) {
            struct variable *v = find_or_create(s->name);

            free(v->value);
            v->value = s->value;
            v->flags = s->flags;
        } else if (s->name) {
            drop(s->name);
        }
        free(s->name);
        free(s);
    }
}

/* ------------------------------------------------------------- aliases ----- */

const struct alias *alias_find(const char *name)
{
    const struct alias *a = alias_list;

    while (a && strcmp(a->name, name))
        a = a->next;
    return a;
}

bool alias_unset(const char *name)
{
    for (struct alias **at = &alias_list; *at; at = &(*at)->next) {
        struct alias *a = *at;

        if (strcmp(a->name, name))
            continue;
        *at = a->next;
        free(a->name);
        free(a->value);
        free(a);
        return true;
    }
    return false;
}

void alias_set(const char *name, const char *value)
{
    struct alias **at = &alias_list, *a = xmalloc(sizeof(*a));

    alias_unset(name);
    while (*at && strcmp((*at)->name, name) < 0)
        at = &(*at)->next;
    *a = (struct alias){ .next = *at, .name = xstrdup(name), .value = xstrdup(value) };
    *at = a;
}

const struct alias *aliases(void)
{
    return alias_list;
}
