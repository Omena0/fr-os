/*
 * journal.c - transactions, so that a crash never leaves half a change.
 *
 * The format is that of JBD2, so e2fsck and Linux can replay our log and we theirs.
 *
 * There is one running transaction. It collects the metadata buffers that
 * operations change, which until the commit must not go to their place on the disk.
 * A commit writes the file data, then copies of these buffers and a commit block
 * to the log. From then on the changes survive a crash, and the buffers are
 * ordinary dirty ones.
 *
 * The log is not a ring here. Transactions are appended, and when the next one might
 * not fit any more, a checkpoint writes all those buffers to their places and the
 * log starts again at its first block. This only happens between transactions,
 * where no buffer has contents that are not committed.
 */
#include <klog.h>
#include "ext4.h"

KLOG_SUBSYSTEM("ext4");

/* The log is written and read in pieces of this many blocks at most. */
#define STAGING_BLOCKS 32u

/* A transaction gets at most 1/4 of the log, as in JBD2. */
#define LOG_SHARE      4u
#define REVOKES_MAX    1024u

/* The journal is a file. This is one part of it that is in one piece. */
struct journal_run {
    u32 index;
    u32 count;
    u64 block;
};

struct ext4_journal {
    u32 length;                 /* blocks, with the superblock */
    u32 first;                  /* first block of the log */
    u32 head;                   /* where the next transaction goes */
    u32 sequence;               /* of the next transaction to commit */
    bool empty;                 /* the superblock says that there is no log */
    bool wide;                  /* 64BIT */
    bool csum;                  /* CSUM_V3 */
    u32 csum_seed;
    struct jbd_super *super;    /* a block, of which this is the start */

    struct journal_run *runs;
    u32 run_count, run_room;

    struct list_head buffers;   /* of the running transaction */
    u32 buffer_count, buffer_max;
    u64 *revokes;
    u32 revoke_count;

    u8 *staging;
    u32 staged;                 /* blocks in there */
    u32 staged_at;              /* where in the journal they go */

    u32 depth;                  /* operations begun and not ended */
    bool active;                /* something has changed since the last commit */
};

/* ------------------------------------------------------- blocks of the log -- */

static int journal_place(struct ext4_journal *j, u32 index, u64 *block, u32 *count)
{
    for (u32 i = 0; i < j->run_count; i++) {
        struct journal_run *run = &j->runs[i];

        if (index >= run->index && index - run->index < run->count) {
            *block = run->block + (index - run->index);
            *count = run->count - (index - run->index);
            return 0;
        }
    }
    return -EIO;
}

static int journal_io(struct ext4_volume *vol, u32 index, u32 count, u8 *data,
                      bool write)
{
    u32 sectors = vol->cache.sectors;

    while (count) {
        u64 block;
        u32 n;
        int rc = journal_place(vol->journal, index, &block, &n);

        if (rc < 0)
            return rc;
        n = MIN(n, count);
        rc = write ? block_write(vol->dev, block * sectors, n * sectors, data)
                   : block_read(vol->dev, block * sectors, n * sectors, data);
        if (rc < 0)
            return -EIO;
        index += n;
        count -= n;
        data += (size_t)n * vol->block_size;
    }
    return 0;
}

static int staging_flush(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;
    int rc = journal_io(vol, j->staged_at, j->staged, j->staging, true);

    j->staged_at += j->staged;
    j->staged = 0;
    return rc;
}

/* The next block of the log, to be filled in. */
static int staging_next(struct ext4_volume *vol, u8 **data)
{
    struct ext4_journal *j = vol->journal;

    if (j->staged == STAGING_BLOCKS) {
        int rc = staging_flush(vol);

        if (rc < 0)
            return rc;
    }
    *data = j->staging + (size_t)j->staged * vol->block_size;
    memset(*data, 0, vol->block_size);
    j->staged++;
    return 0;
}

static u32 journal_csum(const struct ext4_journal *j, const void *data, size_t len)
{
    return crc32c(j->csum_seed, data, len);
}

static u32 journal_super_csum(struct jbd_super *s)
{
    be32 saved = s->checksum;
    u32 csum;

    s->checksum = 0;
    csum = crc32c(~0u, s, sizeof(*s));
    s->checksum = saved;
    return csum;
}

/* Say where the log starts, or that it is empty. */
static int journal_store_super(struct ext4_volume *vol, bool empty)
{
    struct ext4_journal *j = vol->journal;
    int rc;

    j->super->sequence = to_be32(j->sequence);
    j->super->start = empty ? 0 : to_be32(j->first);
    if (j->csum)
        j->super->checksum = to_be32(journal_super_csum(j->super));
    rc = journal_io(vol, 0, 1, (u8 *)j->super, true);
    if (rc == 0)
        rc = block_flush(vol->dev);
    if (rc == 0)
        j->empty = empty;
    return rc;
}

/* ------------------------------------------------------------- operations --- */

/* Blocks that a transaction of the largest size needs in the log. */
static u32 journal_need(const struct ext4_volume *vol)
{
    const struct ext4_journal *j = vol->journal;
    u32 tags = (vol->block_size - sizeof(struct jbd_header) - 20) /
               sizeof(struct jbd_tag3);
    u32 revokes = (vol->block_size - sizeof(struct jbd_revoke_header) - 4) /
                  sizeof(be64);

    return j->buffer_max + j->buffer_max / tags + 1 + REVOKES_MAX / revokes + 1 + 1;
}

int ext4_begin(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;
    int rc = 0;

    if (vol->failed)
        return -EROFS;
    if (j->depth++)
        return 0;

    /* Room for the largest operation, in the transaction and on the volume. The
     * blocks freed last can only be used again after a commit. */
    if (j->active &&
        (j->buffer_count + EXT4_OP_BLOCKS > j->buffer_max ||
         j->revoke_count + EXT4_OP_BLOCKS > REVOKES_MAX ||
         (vol->freed_blocks && vol->free_blocks - vol->freed_blocks <
                                   vol->reserved_blocks + vol->blocks_per_group / 4)))
        rc = ext4_commit(vol);
    if (rc == 0 && !j->active && j->length &&
        j->head + journal_need(vol) > j->length)
        rc = ext4_checkpoint(vol, false);
    if (rc < 0)
        j->depth--;
    return rc;
}

int ext4_end(struct ext4_volume *vol, int rc)
{
    vol->journal->depth--;
    if (vol->failed && rc == 0)
        return -EROFS;
    return rc;
}

void ext4_dirty(struct ext4_volume *vol, struct buffer *b)
{
    struct ext4_journal *j = vol->journal;

    if (vol->failed || (b->flags & BUFFER_OWNED))
        return;
    buffer_clean(&vol->cache, b, BUFFER_META);
    buffer_hold(b);
    b->flags |= BUFFER_OWNED;
    list_add_tail(&b->dirty, &j->buffers);
    j->buffer_count++;
    j->active = true;
}

/* Take a buffer out of the transaction. */
static void journal_drop(struct ext4_volume *vol, struct buffer *b)
{
    list_del_init(&b->dirty);
    b->flags &= ~BUFFER_OWNED;
    vol->journal->buffer_count--;
}

void ext4_revoke(struct ext4_volume *vol, u64 block, u32 count)
{
    struct ext4_journal *j = vol->journal;

    for (u32 i = 0; i < count; i++) {
        struct buffer *b, *next;

        list_for_each_entry_safe(b, next, &j->buffers, dirty) {
            if (b->block != block + i)
                continue;
            journal_drop(vol, b);
            buffer_release(&vol->cache, b);
            break;
        }
        if (j->length && j->revoke_count < REVOKES_MAX)
            j->revokes[j->revoke_count++] = block + i;
    }
    j->active = true;
    buffer_forget(&vol->cache, block, count, BUFFER_META);
}

int ext4_fail(struct ext4_volume *vol, int rc, const char *what, u64 where)
{
    struct ext4_journal *j = vol->journal;

    klog(KLOG_ERROR, "%s: %s %llu: %d%s", vol->dev->name, what,
         (unsigned long long)where, rc,
         vol->failed ? "" : "; no more changes to this volume");
    vol->failed = true;
    vol->sb->s_flags |= VFS_RDONLY;
    while (j && !list_empty(&j->buffers)) {
        struct buffer *b = list_entry(j->buffers.next, struct buffer, dirty);

        /* What is in memory is newer than the disk and may be inconsistent, but
         * it is what open files refer to. It stays, and is never written. */
        list_del_init(&b->dirty);
        j->buffer_count--;
    }
    return rc;
}

/* ----------------------------------------------------------------- commit --- */

static void descriptor_start(const struct ext4_journal *j, u8 *data, u32 type)
{
    struct jbd_header *header = (struct jbd_header *)data;

    header->magic = to_be32(JBD_MAGIC);
    header->type = to_be32(type);
    header->sequence = to_be32(j->sequence);
}

/* Descriptor and revoke blocks have their checksum at the end. */
static void descriptor_finish(const struct ext4_volume *vol, u8 *data)
{
    be32 *tail = (be32 *)(data + vol->block_size - sizeof(be32));

    if (vol->journal->csum)
        *tail = to_be32(journal_csum(vol->journal, data, vol->block_size));
}

static int commit_revokes(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;
    u32 width = j->wide ? sizeof(be64) : sizeof(be32);
    u32 room = vol->block_size - (j->csum ? sizeof(be32) : 0);
    u32 i = 0;

    while (i < j->revoke_count) {
        u32 at = sizeof(struct jbd_revoke_header);
        u8 *data;
        int rc = staging_next(vol, &data);

        if (rc < 0)
            return rc;
        descriptor_start(j, data, JBD_REVOKE);
        for (; i < j->revoke_count && at + width <= room; i++, at += width) {
            if (j->wide)
                *(be64 *)(data + at) = to_be64(j->revokes[i]);
            else
                *(be32 *)(data + at) = to_be32((u32)j->revokes[i]);
        }
        ((struct jbd_revoke_header *)data)->count = to_be32(at);
        descriptor_finish(vol, data);
    }
    return 0;
}

static u32 tag_size(const struct ext4_journal *j)
{
    if (j->csum)
        return sizeof(struct jbd_tag3);
    return j->wide ? sizeof(struct jbd_tag)
                   : sizeof(struct jbd_tag) - sizeof(be32);
}

static void tag_write(const struct ext4_journal *j, u8 *at, u64 block, u32 flags,
                      u32 csum)
{
    if (j->csum) {
        *(struct jbd_tag3 *)at = (struct jbd_tag3){
            .block = to_be32((u32)block), .block_hi = to_be32((u32)(block >> 32)),
            .flags = to_be32(flags), .checksum = to_be32(csum),
        };
        return;
    }
    ((struct jbd_tag *)at)->block = to_be32((u32)block);
    ((struct jbd_tag *)at)->flags = to_be16((u16)flags);
    if (j->wide)
        ((struct jbd_tag *)at)->block_hi = to_be32((u32)(block >> 32));
}

/* The checksum of a block in the log also covers the transaction it is of. */
static u32 tag_csum(const struct ext4_journal *j, be32 sequence, const u8 *data,
                    u32 block_size)
{
    return crc32c(journal_csum(j, &sequence, sizeof(sequence)), data, block_size);
}

/* Write a descriptor and the blocks it describes, from `first` on. Returns the
 * first buffer that did not fit in it. */
static int commit_blocks(struct ext4_volume *vol, struct list_head **first)
{
    struct ext4_journal *j = vol->journal;
    u32 room = vol->block_size - (j->csum ? sizeof(be32) : 0);
    u32 at = sizeof(struct jbd_header);
    struct list_head *pos = *first;
    u8 *tags = kmalloc_zeroed(vol->block_size);
    u32 descriptor_at = j->staged_at + j->staged;
    u8 *data;
    int rc;

    if (!tags)
        return -ENOMEM;
    descriptor_start(j, tags, JBD_DESCRIPTOR);
    /* A place for it. The checksums in the tags are only known later. */
    rc = staging_next(vol, &data);
    while (rc == 0 && pos != &j->buffers) {
        struct buffer *b = list_entry(pos, struct buffer, dirty);
        u32 flags = at > sizeof(struct jbd_header) ? JBD_TAG_SAME_UUID : 0;
        u32 size = tag_size(j) + (flags ? 0 : sizeof(j->super->uuid));

        if (at + size > room)
            break;
        rc = staging_next(vol, &data);
        if (rc < 0)
            break;
        memcpy(data, b->data, vol->block_size);
        if (*(be32 *)data == to_be32(JBD_MAGIC)) {
            *(be32 *)data = 0;
            flags |= JBD_TAG_ESCAPE;
        }
        pos = pos->next;
        if (pos == &j->buffers || at + size + tag_size(j) > room)
            flags |= JBD_TAG_LAST;
        tag_write(j, tags + at, b->block, flags,
                  j->csum ? tag_csum(j, to_be32(j->sequence), data, vol->block_size)
                          : 0);
        if (!(flags & JBD_TAG_SAME_UUID))
            memcpy(tags + at + tag_size(j), j->super->uuid, sizeof(j->super->uuid));
        at += size;
    }
    descriptor_finish(vol, tags);
    if (rc == 0) {
        if (descriptor_at >= j->staged_at)
            memcpy(j->staging + (size_t)(descriptor_at - j->staged_at) *
                                    vol->block_size, tags, vol->block_size);
        else
            rc = journal_io(vol, descriptor_at, 1, tags, true);
    }
    kfree(tags, vol->block_size);
    *first = pos;
    return rc;
}

static int commit_record(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;
    u64 now = ktime_realtime_ns();
    struct jbd_commit *commit;
    u8 *data;
    int rc = staging_next(vol, &data);

    if (rc < 0)
        return rc;
    descriptor_start(j, data, JBD_COMMIT);
    commit = (struct jbd_commit *)data;
    commit->seconds = to_be64(now / NSEC_PER_SEC);
    commit->nanoseconds = to_be32((u32)(now % NSEC_PER_SEC));
    if (j->csum)
        commit->checksum[0] = to_be32(journal_csum(j, data, vol->block_size));
    return staging_flush(vol);
}

/* Write the running transaction to the log. */
static int commit_log(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;
    struct list_head *pos = j->buffers.next;
    int rc = 0;

    if (j->empty)
        rc = journal_store_super(vol, false);
    j->staged = 0;
    j->staged_at = j->head;
    if (rc == 0)
        rc = commit_revokes(vol);
    while (rc == 0 && pos != &j->buffers)
        rc = commit_blocks(vol, &pos);
    if (rc == 0)
        rc = staging_flush(vol);
    /* The file data and all of the transaction, before what makes it count. */
    if (rc == 0)
        rc = block_flush(vol->dev);
    if (rc == 0)
        rc = commit_record(vol);
    if (rc == 0)
        rc = block_flush(vol->dev);
    if (rc < 0)
        return rc;
    j->head = j->staged_at;
    j->sequence++;
    return 0;
}

int ext4_commit(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;
    int rc;

    if (vol->failed)
        return -EROFS;
    if (!j->active) {
        rc = buffer_write_back(&vol->cache, BUFFER_DATA);
        if (rc == 0)
            rc = block_flush(vol->dev);
        return rc < 0 ? -EIO : 0;
    }

    rc = ext4_seal_groups(vol);
    if (rc < 0)
        return ext4_fail(vol, rc, "could not finish transaction", j->sequence);
    ext4_seal_super(vol);
    rc = buffer_write_back(&vol->cache, BUFFER_DATA);
    if (rc == 0 && j->length)
        rc = commit_log(vol);
    if (rc < 0)
        return ext4_fail(vol, rc, "could not commit transaction", j->sequence);

    while (!list_empty(&j->buffers)) {
        struct buffer *b = list_entry(j->buffers.next, struct buffer, dirty);

        journal_drop(vol, b);
        buffer_dirty(&vol->cache, b, BUFFER_META);
        buffer_release(&vol->cache, b);
    }
    j->revoke_count = 0;
    j->active = false;
    ext4_release_freed(vol);
    return j->length ? 0 : ext4_checkpoint(vol, false);
}

/* Only between transactions. */
int ext4_checkpoint(struct ext4_volume *vol, bool clean)
{
    struct ext4_journal *j = vol->journal;
    int rc;

    if (vol->failed)
        return -EROFS;
    rc = buffer_write_back(&vol->cache, BUFFER_META);
    if (rc == 0)
        rc = block_flush(vol->dev);
    if (rc == 0 && j->length && (clean || !j->empty)) {
        /* The log in the old place has older numbers, which ends a replay. */
        j->head = j->first;
        rc = journal_store_super(vol, clean);
    }
    return rc < 0 ? ext4_fail(vol, rc, "could not empty the log at", j->sequence) : 0;
}

/* ----------------------------------------------------------------- replay --- */

enum replay_pass { REPLAY_SCAN, REPLAY_REVOKE, REPLAY_WRITE };

struct revoked {
    u64 block;
    u32 sequence;
};

struct replay {
    struct ext4_volume *vol;
    enum replay_pass pass;
    u32 end;                    /* the first sequence that is not complete */
    struct revoked *revoked;
    u32 revoked_count, revoked_room;
    u32 written;
    u8 *data;                   /* one block */
};

/* Sequence numbers wrap around. */
static bool sequence_before(u32 a, u32 b)
{
    return (s32)(a - b) < 0;
}

static u32 log_next(const struct ext4_journal *j, u32 index, u32 count)
{
    index += count;
    return index >= j->length ? index - j->length + j->first : index;
}

static int replay_note_revokes(struct replay *r, const u8 *data, u32 sequence)
{
    struct ext4_journal *j = r->vol->journal;
    u32 width = j->wide ? sizeof(be64) : sizeof(be32);
    u32 end = from_be32(((const struct jbd_revoke_header *)data)->count);

    if (end > r->vol->block_size)
        return -EIO;
    for (u32 at = sizeof(struct jbd_revoke_header); at + width <= end; at += width) {
        if (r->revoked_count == r->revoked_room) {
            u32 room = r->revoked_room ? r->revoked_room * 2 : 256;
            void *grown = krealloc(r->revoked, r->revoked_room * sizeof(*r->revoked),
                                   room * sizeof(*r->revoked));

            if (!grown)
                return -ENOMEM;
            r->revoked = grown;
            r->revoked_room = room;
        }
        r->revoked[r->revoked_count++] = (struct revoked){
            .block = j->wide ? from_be64(*(const be64 *)(data + at))
                             : from_be32(*(const be32 *)(data + at)),
            .sequence = sequence,
        };
    }
    return 0;
}

static bool replay_is_revoked(const struct replay *r, u64 block, u32 sequence)
{
    for (u32 i = 0; i < r->revoked_count; i++)
        if (r->revoked[i].block == block &&
            !sequence_before(r->revoked[i].sequence, sequence))
            return true;
    return false;
}

static int replay_block(struct replay *r, u32 index, u64 block, u32 flags, u32 csum,
                        be32 sequence)
{
    struct ext4_volume *vol = r->vol;
    int rc;

    if (replay_is_revoked(r, block, from_be32(sequence)))
        return 0;
    if (block >= vol->blocks)
        return -EIO;
    rc = journal_io(vol, index, 1, r->data, false);
    if (rc < 0)
        return rc;
    if (vol->journal->csum &&
        csum != tag_csum(vol->journal, sequence, r->data, vol->block_size)) {
        klog(KLOG_ERROR, "%s: wrong checksum in the journal, block %u",
             vol->dev->name, index);
        return -EIO;
    }
    if (flags & JBD_TAG_ESCAPE)
        *(be32 *)r->data = to_be32(JBD_MAGIC);
    r->written++;
    return block_write(vol->dev, block * vol->cache.sectors, vol->cache.sectors,
                       r->data);
}

/* Go through the blocks of a descriptor, and set *index behind them. */
static int replay_descriptor(struct replay *r, const u8 *tags, u32 *index)
{
    struct ext4_journal *j = r->vol->journal;
    u32 room = r->vol->block_size - (j->csum ? sizeof(be32) : 0);
    u32 at = sizeof(struct jbd_header);
    u32 flags;

    do {
        u64 block;
        u32 csum = 0;

        if (at + tag_size(j) > room)
            return -EIO;
        if (j->csum) {
            const struct jbd_tag3 *tag = (const struct jbd_tag3 *)(tags + at);

            flags = from_be32(tag->flags);
            csum = from_be32(tag->checksum);
            block = ext4_join(from_be32(tag->block),
                              j->wide ? from_be32(tag->block_hi) : 0);
        } else {
            const struct jbd_tag *tag = (const struct jbd_tag *)(tags + at);

            flags = from_be16(tag->flags);
            block = ext4_join(from_be32(tag->block),
                              j->wide ? from_be32(tag->block_hi) : 0);
        }
        at += tag_size(j) + (flags & JBD_TAG_SAME_UUID ? 0 : sizeof(j->super->uuid));
        if (r->pass == REPLAY_WRITE) {
            int rc = replay_block(r, *index, block, flags, csum,
                                  ((const struct jbd_header *)tags)->sequence);

            if (rc < 0)
                return rc;
        }
        *index = log_next(j, *index, 1);
    } while (!(flags & JBD_TAG_LAST));
    return 0;
}

static bool replay_csum_ok(const struct ext4_volume *vol, u8 *data, u32 type)
{
    be32 *place = type == JBD_COMMIT
                      ? ((struct jbd_commit *)data)->checksum
                      : (be32 *)(data + vol->block_size - sizeof(be32));
    be32 saved = *place;
    u32 csum;

    if (!vol->journal->csum)
        return true;
    *place = 0;
    csum = journal_csum(vol->journal, data, vol->block_size);
    *place = saved;
    return csum == from_be32(saved);
}

static int replay_pass(struct replay *r, enum replay_pass pass)
{
    struct ext4_journal *j = r->vol->journal;
    u32 sequence = from_be32(j->super->sequence);
    u32 index = from_be32(j->super->start);
    u32 seen = 0;
    u8 *data = kmalloc(r->vol->block_size);
    int rc = data ? 0 : -ENOMEM;

    r->pass = pass;
    while (rc == 0 && seen++ < j->length &&
           (pass == REPLAY_SCAN || sequence_before(sequence, r->end))) {
        const struct jbd_header *header = (const struct jbd_header *)data;
        u32 type;

        rc = journal_io(r->vol, index, 1, data, false);
        if (rc < 0)
            break;
        type = from_be32(header->type);
        /* The log ends where something else begins, or something older. */
        if (from_be32(header->magic) != JBD_MAGIC ||
            from_be32(header->sequence) != sequence ||
            !replay_csum_ok(r->vol, data, type))
            break;
        index = log_next(j, index, 1);
        if (type == JBD_DESCRIPTOR)
            rc = replay_descriptor(r, data, &index);
        else if (type == JBD_REVOKE && pass == REPLAY_REVOKE)
            rc = replay_note_revokes(r, data, sequence);
        else if (type == JBD_COMMIT)
            sequence++;
        else if (type != JBD_REVOKE)
            break;
    }
    if (pass == REPLAY_SCAN)
        r->end = sequence;
    kfree(data, r->vol->block_size);
    return rc;
}

static int journal_replay(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;
    struct replay r = { .vol = vol, .data = kmalloc(vol->block_size) };
    u32 from = from_be32(j->super->sequence);
    u32 start = from_be32(j->super->start);
    int rc = r.data ? 0 : -ENOMEM;

    if (start < j->first || start >= j->length)
        rc = -EIO;
    if (rc == 0)
        rc = replay_pass(&r, REPLAY_SCAN);
    if (rc == 0)
        rc = replay_pass(&r, REPLAY_REVOKE);
    if (rc == 0)
        rc = replay_pass(&r, REPLAY_WRITE);
    if (rc == 0)
        rc = block_flush(vol->dev);
    if (rc == 0) {
        klog(KLOG_WARN, "%s: was not unmounted, replayed %u transactions (%u blocks)",
             vol->dev->name, r.end - from, r.written);
        /* One more, so that nothing in the log can pass for a new one. */
        j->sequence = r.end + 1;
        rc = journal_store_super(vol, true);
    } else {
        klog(KLOG_ERROR, "%s: could not replay the journal: %d", vol->dev->name, rc);
    }
    kfree(r.revoked, r.revoked_room * sizeof(*r.revoked));
    kfree(r.data, vol->block_size);
    return rc < 0 ? rc : 1;
}

/* ---------------------------------------------------------------- opening --- */

static int journal_map(struct ext4_volume *vol, struct vfs_inode *in)
{
    struct ext4_journal *j = vol->journal;
    u64 length = in->size >> vol->block_bits;
    u32 index = 0;

    while (index < length) {
        struct ext4_map map;
        int rc = ext4_map(in, index, &map);

        if (rc < 0)
            return rc;
        if (!map.block)
            return -EIO;
        if (j->run_count == j->run_room) {
            u32 room = j->run_room ? j->run_room * 2 : 16;
            void *grown = krealloc(j->runs, j->run_room * sizeof(*j->runs),
                                   room * sizeof(*j->runs));

            if (!grown)
                return -ENOMEM;
            j->runs = grown;
            j->run_room = room;
        }
        j->runs[j->run_count++] = (struct journal_run){
            .index = index, .count = map.count, .block = map.block,
        };
        index += map.count;
    }
    j->length = (u32)length;
    return 0;
}

static int journal_load(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;
    struct vfs_inode *in;
    struct jbd_super *s = j->super;
    u32 incompat, type;
    int rc;

    if (!vol->super->journal_inum)
        return -EOPNOTSUPP;             /* on a device of its own */
    rc = ext4_iget(vol->sb, vol->super->journal_inum, &in);
    if (rc < 0)
        return rc;
    rc = journal_map(vol, in);
    vfs_inode_put(in);
    if (rc == 0)
        rc = journal_io(vol, 0, 1, (u8 *)s, false);
    if (rc < 0)
        return rc;

    type = from_be32(s->header.type);
    incompat = from_be32(s->feature_incompat);
    if (from_be32(s->header.magic) != JBD_MAGIC ||
        from_be32(s->block_size) != vol->block_size ||
        from_be32(s->max_len) > j->length)
        return -EIO;
    if (type != JBD_SUPER_V2 || (incompat & ~JBD_INCOMPAT_KNOWN) ||
        from_be32(s->fast_commit_blocks)) {
        klog(KLOG_ERROR, "%s: unknown features of the journal (0x%x)",
             vol->dev->name, incompat);
        return -EOPNOTSUPP;
    }
    j->length = from_be32(s->max_len);
    j->first = from_be32(s->first);
    j->sequence = from_be32(s->sequence);
    j->empty = !s->start;
    j->wide = incompat & JBD_INCOMPAT_64BIT;
    j->csum = incompat & JBD_INCOMPAT_CSUM_V3;
    j->csum_seed = crc32c(~0u, s->uuid, sizeof(s->uuid));
    if (j->csum && from_be32(s->checksum) != journal_super_csum(s))
        return -EIO;
    if (!j->first || j->first >= j->length)
        return -EIO;
    return 0;
}

/* The log is empty, so its format can change. mkfs leaves that to the driver. */
static int journal_upgrade(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;
    u32 incompat = JBD_INCOMPAT_REVOKE;

    j->wide = vol->super->feature_incompat & EXT4_INCOMPAT_64BIT;
    j->csum = vol->csum;
    if (j->wide)
        incompat |= JBD_INCOMPAT_64BIT;
    if (j->csum) {
        incompat |= JBD_INCOMPAT_CSUM_V3;
        j->super->checksum_type = JBD_CHECKSUM_CRC32C;
    }
    j->super->feature_incompat = to_be32(incompat);
    j->super->feature_compat = 0;
    j->head = j->first;
    j->buffer_max = (j->length - j->first) / LOG_SHARE;
    if (j->buffer_max < 2 * EXT4_OP_BLOCKS || journal_need(vol) > j->length - j->first) {
        klog(KLOG_ERROR, "%s: the journal is too small (%u blocks)", vol->dev->name,
             j->length);
        return -EOPNOTSUPP;
    }
    return journal_store_super(vol, true);
}

int ext4_journal_open(struct ext4_volume *vol)
{
    bool has_log = vol->super->feature_compat & EXT4_COMPAT_HAS_JOURNAL;
    bool writable = vol->dev->write != NULL;
    struct ext4_journal *j = kmalloc_zeroed(sizeof(*j));
    int rc = 0;

    if (!j)
        return -ENOMEM;
    vol->journal = j;
    list_init(&j->buffers);
    j->buffer_max = ~0u / 2;
    j->super = kmalloc_zeroed(vol->block_size);
    j->staging = kmalloc((size_t)STAGING_BLOCKS * vol->block_size);
    j->revokes = kmalloc(REVOKES_MAX * sizeof(*j->revokes));
    if (!j->super || !j->staging || !j->revokes)
        return -ENOMEM;
    if (!has_log)
        return 0;

    rc = journal_load(vol);
    if (rc < 0)
        return rc;
    if (!j->empty) {
        if (!writable) {
            klog(KLOG_ERROR, "%s: needs its journal replayed, and is read-only",
                 vol->dev->name);
            return -EROFS;
        }
        rc = journal_replay(vol);
    }
    if (rc == 0 && writable)
        rc = journal_upgrade(vol);
    return rc;
}

void ext4_journal_close(struct ext4_volume *vol)
{
    struct ext4_journal *j = vol->journal;

    if (!j)
        return;
    kfree(j->runs, j->run_room * sizeof(*j->runs));
    kfree(j->revokes, REVOKES_MAX * sizeof(*j->revokes));
    kfree(j->staging, (size_t)STAGING_BLOCKS * vol->block_size);
    kfree(j->super, vol->block_size);
    kfree(j, sizeof(*j));
    vol->journal = NULL;
}
