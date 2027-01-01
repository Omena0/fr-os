/*
 * hashtable.h - a table of lists, for objects that are found by a key.
 *
 * An object has a struct list_head for it. To find one, go through the list of its
 * hash_bucket() and compare the keys; to take one out, use list_del(). The caller does
 * the locking.
 */
#ifndef HASHTABLE_H
#define HASHTABLE_H

#include <list.h>
#include <uapi/errno.h>
#include <vmm.h>

struct hash_table {
    struct list_head *buckets;
    u32 bits;
};

/* Make at least `buckets` lists, and at least two. */
static inline int hash_init(struct hash_table *t, u32 buckets)
{
    t->bits = 1;
    while (t->bits < 31 && (1u << t->bits) < buckets)
        t->bits++;
    t->buckets = kmalloc(sizeof(*t->buckets) << t->bits);
    if (!t->buckets)
        return -ENOMEM;
    for (u32 i = 0; i < 1u << t->bits; i++)
        list_init(&t->buckets[i]);
    return 0;
}

static inline void hash_destroy(struct hash_table *t)
{
    kfree(t->buckets, sizeof(*t->buckets) << t->bits);
    t->buckets = NULL;
}

/* The upper bits of the product depend on all bits of the key. */
static inline struct list_head *hash_bucket(const struct hash_table *t, u64 key)
{
    return &t->buckets[(key * 0x9E3779B97F4A7C15ULL) >> (64 - t->bits)];
}

/* A key for a name that belongs to something, such as a directory (FNV-1a). */
static inline u64 hash_name(u64 owner, const char *name)
{
    u64 hash = owner ^ 0xCBF29CE484222325ULL;

    while (*name)
        hash = (hash ^ (u8)*name++) * 0x100000001B3ULL;
    return hash;
}

#endif /* HASHTABLE_H */
