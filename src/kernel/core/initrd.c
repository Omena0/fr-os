/*
 * initrd.c - the files that are linked into the kernel.
 *
 *   header   magic u64, version u32, number of files u32, size of everything u64
 *   index    for each file: length of the name u16, mode u16, size u64, offset u64,
 *            and the name
 *   contents where the index ends. The offsets count from here
 *
 * Nothing is aligned.
 */
#include <initrd.h>
#include <kstring.h>

#define INITRD_MAGIC 0x4F53425255444E44ULL

struct header {
    u64 magic;
    u32 version;
    u32 count;
    u64 total;
} __packed;

struct entry {
    u16 name_length;
    u16 mode;
    u64 size;
    u64 offset;
    char name[];
} __packed;

/* From the build. */
extern const unsigned char init_image[];
extern const unsigned long init_image_size;

const void *initrd_find(const char *name, size_t *size)
{
    const struct header *h = (const void *)init_image;
    const u8 *at = init_image + sizeof(*h), *end = init_image + init_image_size;
    const struct entry *found = NULL;
    size_t length = strlen(name);

    if (init_image_size < sizeof(*h) || h->magic != INITRD_MAGIC ||
        h->total > init_image_size)
        return NULL;
    for (u32 i = 0; i < h->count; i++) {
        const struct entry *e = (const void *)at;

        if ((size_t)(end - at) < sizeof(*e) ||
            (size_t)(end - at) - sizeof(*e) < e->name_length)
            return NULL;
        if (!found && e->name_length == length && !memcmp(e->name, name, length))
            found = e;
        at += sizeof(*e) + e->name_length;
    }
    /* Only now it is known where the contents begin. */
    if (!found || found->offset > (size_t)(end - at) ||
        found->size > (size_t)(end - at) - found->offset)
        return NULL;
    *size = found->size;
    return at + found->offset;
}
