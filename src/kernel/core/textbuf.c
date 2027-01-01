/*
 * textbuf.c - text that grows. See textbuf.h.
 */
#include <export.h>
#include <kprintf.h>
#include <kstring.h>
#include <textbuf.h>
#include <vmm.h>

#define FIRST_SIZE 256u

char *text_reserve(struct textbuf *t, size_t len)
{
    size_t size = t->size ? t->size : FIRST_SIZE;
    char *data;

    if (t->failed)
        return NULL;
    while (size - t->len < len)
        size *= 2;
    if (size != t->size) {
        data = krealloc(t->data, t->size, size);
        if (!data) {
            t->failed = true;
            return NULL;
        }
        t->data = data;
        t->size = size;
    }
    return t->data + t->len;
}

void text_append(struct textbuf *t, const void *data, size_t len)
{
    char *to = text_reserve(t, len);

    if (!to)
        return;
    memcpy(to, data, len);
    t->len += len;
}
EXPORT_SYMBOL(text_append);

static void put(char c, void *arg)
{
    text_append(arg, &c, 1);
}

void text_printf(struct textbuf *t, const char *fmt, ...)
{
    va_list ap;

    va_start(ap, fmt);
    kvprintf(put, t, fmt, ap);
    va_end(ap);
}
EXPORT_SYMBOL(text_printf);

void text_free(struct textbuf *t)
{
    kfree(t->data, t->size);
    *t = (struct textbuf){ 0 };
}
