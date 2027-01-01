/*
 * p9_channel.h - connections to 9P servers.
 *
 * A driver of a transport registers one for each server it finds. The client in
 * fs/9p/ writes a request to `request`, calls `exchange`, and reads the answer from
 * `reply`. There is one request at a time, and the caller sees to that.
 */
#ifndef P9_CHANNEL_H
#define P9_CHANNEL_H

#include <list.h>
#include <types.h>

#define P9_TAG_MAX 63

struct p9_channel {
    char tag[P9_TAG_MAX + 1];   /* what the server calls itself */
    u32 size;                   /* of each of the buffers */
    u8 *request;
    u8 *reply;
    /* Send `length` bytes and wait. Returns the length of the answer or an errno. */
    int (*exchange)(struct p9_channel *ch, u32 length);
    void *private;
    bool used;                  /* it is mounted, which can be once at a time */
    struct list_head list;
};

void p9_channel_register(struct p9_channel *ch);

/* The channel with this tag, or NULL. */
struct p9_channel *p9_channel_find(const char *tag);

/* The one after `ch`, or the first for NULL. Returns NULL at the end. */
struct p9_channel *p9_channel_next(struct p9_channel *ch);

void virtio_9p_init(void);

#endif
