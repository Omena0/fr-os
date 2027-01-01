/*
 * buffer.c - the blocks of a volume that are in memory. See buffer.h.
 */
#include <block.h>
#include <buffer.h>
#include <klog.h>
#include <kstring.h>
#include <pmm.h>
#include <uapi/errno.h>
#include <vmm.h>

KLOG_SUBSYSTEM("buffer");

#define MEMORY_SHARE    32                      /* 1/32 of all memory */
#define LIMIT_BYTES_MAX (128ULL * 1024 * 1024)
#define LIMIT_MIN       256u
int buffer_cache_init(struct buffer_cache *cache, struct block_device *dev,
                      u32 block_size, u64 blocks)
{
    u64 limit = MIN(pmm_total_bytes() / MEMORY_SHARE, LIMIT_BYTES_MAX) / block_size;

    *cache = (struct buffer_cache){
        .dev = dev,
        .block_size = block_size,
        .sectors = block_size / BLOCK_SECTOR_SIZE,
        .blocks = blocks,
        .limit = MAX((u32)MIN(limit, blocks), LIMIT_MIN),
        .buckets = 64,
    };
    while (cache->buckets < cache->limit / 2)
        cache->buckets *= 2;
    list_init(&cache->lru);
    list_init(&cache->dirty);
    cache->hash = kmalloc(cache->buckets * sizeof(*cache->hash));
    cache->staging = kmalloc(BUFFER_STAGING_BYTES);
    if (!cache->hash || !cache->staging) {
        buffer_cache_destroy(cache);
        return -ENOMEM;
    }
    for (u32 i = 0; i < cache->buckets; i++)
        list_init(&cache->hash[i]);
    return 0;
}

static void buffer_free(struct buffer_cache *cache, struct buffer *b)
{
    list_del(&b->hash);
    list_del(&b->lru);
    list_del(&b->dirty);
    kfree(b->data, cache->block_size);
    kfree(b, sizeof(*b));
    cache->count--;
}

void buffer_cache_destroy(struct buffer_cache *cache)
{
    for (u32 i = 0; cache->hash && i < cache->buckets; i++)
        while (!list_empty(&cache->hash[i]))
            buffer_free(cache, list_entry(cache->hash[i].next, struct buffer, hash));
    kfree(cache->hash, cache->buckets * sizeof(*cache->hash));
    kfree(cache->staging, BUFFER_STAGING_BYTES);
    cache->hash = NULL;
    cache->staging = NULL;
}

static struct list_head *buffer_bucket(struct buffer_cache *cache, u64 block)
{
    return &cache->hash[(block ^ (block >> 16)) & (cache->buckets - 1)];
}

static struct buffer *buffer_find(struct buffer_cache *cache, u64 block)
{
    struct list_head *bucket = buffer_bucket(cache, block);
    struct buffer *b;

    list_for_each_entry(b, bucket, hash)
        if (b->block == block)
            return b;
    return NULL;
}

/* Make room for one more buffer. When everything is dirty or held, the cache
 * grows over its limit rather than fail. */
static void buffer_make_room(struct buffer_cache *cache)
{
    for (int attempt = 0; attempt < 2 && cache->count >= cache->limit; attempt++) {
        struct buffer *b, *next;

        list_for_each_entry_safe(b, next, &cache->lru, lru) {
            if (b->flags & BUFFER_DIRTY)
                continue;
            buffer_free(cache, b);
            if (cache->count < cache->limit)
                return;
        }
        buffer_write_back(cache);
    }
}

/* The buffer of `block`, held, with whatever contents it has. */
static int buffer_get(struct buffer_cache *cache, u64 block, struct buffer **out)
{
    struct buffer *b;

    if (block >= cache->blocks) {
        klog(KLOG_ERROR, "%s: there is no block %llu", cache->dev->name,
             (unsigned long long)block);
        return -EIO;
    }
    b = buffer_find(cache, block);
    if (b) {
        buffer_hold(b);
        *out = b;
        return 0;
    }

    buffer_make_room(cache);
    b = kmalloc_zeroed(sizeof(*b));
    if (!b)
        return -ENOMEM;
    b->data = kmalloc(cache->block_size);
    if (!b->data) {
        kfree(b, sizeof(*b));
        return -ENOMEM;
    }
    b->block = block;
    b->refs = 1;
    list_init(&b->lru);
    list_init(&b->dirty);
    list_add(&b->hash, buffer_bucket(cache, block));
    cache->count++;
    *out = b;
    return 0;
}

int buffer_read(struct buffer_cache *cache, u64 block, struct buffer **out)
{
    int rc = buffer_get(cache, block, out);

    if (rc < 0 || ((*out)->flags & BUFFER_VALID))
        return rc;
    rc = block_read(cache->dev, block * cache->sectors, cache->sectors, (*out)->data);
    if (rc < 0) {
        klog(KLOG_ERROR, "%s: could not read block %llu: %d", cache->dev->name,
             (unsigned long long)block, rc);
        buffer_release(cache, *out);
        *out = NULL;
        return -EIO;
    }
    (*out)->flags |= BUFFER_VALID;
    return 0;
}

int buffer_new(struct buffer_cache *cache, u64 block, struct buffer **out)
{
    int rc = buffer_get(cache, block, out);

    if (rc < 0)
        return rc;
    memset((*out)->data, 0, cache->block_size);
    (*out)->flags |= BUFFER_VALID | BUFFER_CHECKED;
    return 0;
}

void buffer_hold(struct buffer *b)
{
    if (b->refs++ == 0)
        list_del_init(&b->lru);
}

void buffer_release(struct buffer_cache *cache, struct buffer *b)
{
    if (!b || --b->refs)
        return;
    if (b->flags & BUFFER_VALID)
        list_add_tail(&b->lru, &cache->lru);
    else
        buffer_free(cache, b);
}

/* ------------------------------------------------------------ writing back -- */

void buffer_dirty(struct buffer_cache *cache, struct buffer *b)
{
    if (b->flags & BUFFER_DIRTY)
        return;
    b->flags |= BUFFER_DIRTY;
    list_add_tail(&b->dirty, &cache->dirty);
}

void buffer_clean(struct buffer *b)
{
    if (!(b->flags & BUFFER_DIRTY))
        return;
    b->flags &= ~BUFFER_DIRTY;
    list_del_init(&b->dirty);
}

void buffer_forget(struct buffer_cache *cache, u64 block, u32 count)
{
    for (u32 i = 0; i < count; i++) {
        struct buffer *b = buffer_find(cache, block + i);

        if (!b)
            continue;
        buffer_clean(b);
        if (b->refs)
            b->flags &= ~(BUFFER_VALID | BUFFER_CHECKED);
        else
            buffer_free(cache, b);
    }
}

static bool block_before(const struct list_head *a, const struct list_head *b)
{
    return list_entry(a, struct buffer, dirty)->block <
           list_entry(b, struct buffer, dirty)->block;
}

int buffer_write_back(struct buffer_cache *cache)
{
    struct list_head *list = &cache->dirty;
    u32 most = BUFFER_STAGING_BYTES / cache->block_size;

    list_sort(list, block_before);
    while (!list_empty(list)) {
        struct buffer *first = list_entry(list->next, struct buffer, dirty);
        struct buffer *b = first;
        u32 n = 0;
        int rc;

        while (n < most && &b->dirty != list && b->block == first->block + n) {
            memcpy(cache->staging + (size_t)n * cache->block_size, b->data,
                   cache->block_size);
            b = list_entry(b->dirty.next, struct buffer, dirty);
            n++;
        }
        rc = block_write(cache->dev, first->block * cache->sectors,
                         n * cache->sectors, cache->staging);
        if (rc < 0) {
            klog(KLOG_ERROR, "%s: could not write %u blocks at %llu: %d",
                 cache->dev->name, n, (unsigned long long)first->block, rc);
            return -EIO;
        }
        while (n--)
            buffer_clean(list_entry(list->next, struct buffer, dirty));
    }
    return 0;
}
