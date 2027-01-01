/*
 * memory.c - strings, lists, and memory that is freed together.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "sh.h"

#define BLOCK_SIZE 4000

struct arena_block {
    struct arena_block *next;
    size_t used, size;
    max_align_t data[];
};

static void *check(void *p)
{
    if (p)
        return p;
    fputs("sh: out of memory\n", stderr);
    _exit(2);
}

void *xmalloc(size_t size)
{
    return check(malloc(size ? size : 1));
}

void *xrealloc(void *old, size_t size)
{
    return check(realloc(old, size ? size : 1));
}

char *xstrdup(const char *s)
{
    return check(strdup(s));
}

char *xstrndup(const char *s, size_t length)
{
    return check(strndup(s, length));
}

/* ------------------------------------------------------------- strings ----- */

void text_add(struct text *t, const char *s, size_t length)
{
    if (t->length + length + 1 > t->size) {
        t->size = (t->length + length + 1) * 2;
        t->s = xrealloc(t->s, t->size);
    }
    memcpy(t->s + t->length, s, length);
    t->length += length;
    t->s[t->length] = '\0';
}

void text_add_string(struct text *t, const char *s)
{
    text_add(t, s, strlen(s));
}

void text_add_char(struct text *t, char c)
{
    text_add(t, &c, 1);
}

char *text_take(struct text *t)
{
    char *s = t->s ? t->s : xstrdup("");

    *t = (struct text){ 0 };
    return s;
}

void text_free(struct text *t)
{
    free(t->s);
    *t = (struct text){ 0 };
}

/* --------------------------------------------------------------- lists ----- */

void list_add(struct list *l, char *item)
{
    if (l->count + 2 > l->size) {
        l->size = (l->count + 2) * 2;
        l->items = xrealloc(l->items, l->size * sizeof(*l->items));
    }
    l->items[l->count++] = item;
    l->items[l->count] = NULL;
}

void list_free(struct list *l)
{
    for (size_t i = 0; i < l->count; i++)
        free(l->items[i]);
    free(l->items);
    *l = (struct list){ 0 };
}

/* -------------------------------------------------------------- arenas ----- */

struct arena *arena_create(void)
{
    struct arena *a = xmalloc(sizeof(*a));

    *a = (struct arena){ .references = 1 };
    return a;
}

void arena_get(struct arena *a)
{
    a->references++;
}

void arena_put(struct arena *a)
{
    if (!a || --a->references)
        return;
    while (a->blocks) {
        struct arena_block *next = a->blocks->next;

        free(a->blocks);
        a->blocks = next;
    }
    free(a);
}

void *arena_alloc(struct arena *a, size_t size)
{
    struct arena_block *b = a->blocks;
    void *p;

    size = (size + sizeof(max_align_t) - 1) / sizeof(max_align_t) * sizeof(max_align_t);
    if (!b || b->used + size > b->size) {
        size_t space = size > BLOCK_SIZE ? size : BLOCK_SIZE;

        b = xmalloc(sizeof(*b) + space);
        *b = (struct arena_block){ .next = a->blocks, .size = space };
        a->blocks = b;
    }
    p = (char *)b->data + b->used;
    b->used += size;
    return memset(p, 0, size);
}

char *arena_copy(struct arena *a, const char *s, size_t length)
{
    char *copy = arena_alloc(a, length + 1);

    return memcpy(copy, s, length);
}
