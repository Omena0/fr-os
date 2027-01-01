/*
 * alloc.c - which blocks and inodes are in use.
 *
 * The volume is divided into groups, each with a bitmap of its blocks, one of its
 * inodes, and a part of the inode table. Things that belong together go in one
 * group: a file close to its directory, and its blocks close to the inode.
 *
 * A block that is freed can still be part of the file if there is a crash before the
 * commit. So it must not be written for something else until then. Each group has a
 * second bitmap of such blocks, ext4_group.freed.
 */
#include <klog.h>
#include "ext4.h"

KLOG_SUBSYSTEM("ext4");

/* Blocks kept for extent trees: 2 % of the volume, and at most this many. */
#define RESERVED_MAX 4096u

/* After looking at this many groups, take the best there was. */
#define GROUPS_TO_TRY 16u

/* ------------------------------------------------------------ descriptors -- */

static bool desc_is_wide(const struct ext4_volume *vol)
{
    return vol->desc_size >= sizeof(struct ext4_group_desc);
}

static u64 block_bitmap(const struct ext4_volume *vol, const struct ext4_group *g)
{
    return ext4_join(g->desc->block_bitmap_lo,
                     desc_is_wide(vol) ? g->desc->block_bitmap_hi : 0);
}

static u64 inode_bitmap(const struct ext4_volume *vol, const struct ext4_group *g)
{
    return ext4_join(g->desc->inode_bitmap_lo,
                     desc_is_wide(vol) ? g->desc->inode_bitmap_hi : 0);
}

static u64 inode_table(const struct ext4_volume *vol, const struct ext4_group *g)
{
    return ext4_join(g->desc->inode_table_lo,
                     desc_is_wide(vol) ? g->desc->inode_table_hi : 0);
}

/* The counts are in two halves of 16 bits. */
static u32 count_get(const struct ext4_volume *vol, const u16 *lo, const u16 *hi)
{
    return *lo | (desc_is_wide(vol) ? (u32)*hi << 16 : 0);
}

static void count_set(const struct ext4_volume *vol, u16 *lo, u16 *hi, u32 value)
{
    *lo = (u16)value;
    if (desc_is_wide(vol))
        *hi = (u16)(value >> 16);
}

#define COUNT(vol, g, name) \
    count_get(vol, &(g)->desc->name##_lo, &(g)->desc->name##_hi)
#define SET_COUNT(vol, g, name, value) \
    count_set(vol, &(g)->desc->name##_lo, &(g)->desc->name##_hi, value)

static bool has_desc_csum(const struct ext4_volume *vol)
{
    return vol->csum || (vol->super->feature_ro_compat & EXT4_RO_GDT_CSUM);
}

static u16 desc_csum(const struct ext4_volume *vol, u32 group)
{
    struct ext4_group_desc *desc = vol->groups[group].desc;
    size_t at = offsetof(struct ext4_group_desc, checksum);
    size_t behind = at + sizeof(desc->checksum);
    const u8 *bytes = (const u8 *)desc;
    u16 zero = 0;

    if (vol->csum) {
        u32 csum = crc32c(vol->csum_seed, &group, sizeof(group));

        csum = crc32c(csum, bytes, at);
        csum = crc32c(csum, &zero, sizeof(zero));
        csum = crc32c(csum, bytes + behind, vol->desc_size - behind);
        return (u16)csum;
    } else {
        u16 csum = crc16(0xFFFF, vol->super->uuid, sizeof(vol->super->uuid));

        csum = crc16(csum, &group, sizeof(group));
        csum = crc16(csum, bytes, at);
        return crc16(csum, bytes + behind, vol->desc_size - behind);
    }
}

static void group_changed(struct ext4_volume *vol, struct ext4_group *g)
{
    g->bitmaps_changed = true;
    ext4_dirty(vol, g->desc_buf);
}

/* ---------------------------------------------------------------- bitmaps -- */

static bool bit_test(const u8 *bits, u32 i)
{
    return bits[i / 8] & (1u << (i % 8));
}

static void bits_set(u8 *bits, u32 from, u32 count)
{
    for (u32 i = from; i < from + count; i++)
        bits[i / 8] |= (u8)(1u << (i % 8));
}

static void bits_clear(u8 *bits, u32 from, u32 count)
{
    for (u32 i = from; i < from + count; i++)
        bits[i / 8] &= (u8)~(1u << (i % 8));
}

static u64 group_start(const struct ext4_volume *vol, u32 group)
{
    return vol->first_block + (u64)group * vol->blocks_per_group;
}

/* The last group can be shorter. */
static u32 group_blocks(const struct ext4_volume *vol, u32 group)
{
    return (u32)MIN(vol->blocks - group_start(vol, group),
                    (u64)vol->blocks_per_group);
}

static bool is_power_of(u32 n, u32 base)
{
    while (n > 1 && n % base == 0)
        n /= base;
    return n == 1;
}

/* Whether the group begins with a copy of the superblock and the descriptors. */
static bool group_has_super(const struct ext4_volume *vol, u32 group)
{
    const struct ext4_super *s = vol->super;

    if (group == 0)
        return true;
    if (s->feature_compat & EXT4_COMPAT_SPARSE_SUPER2)
        return group == s->backup_bgs[0] || group == s->backup_bgs[1];
    if (group == 1 || !(s->feature_ro_compat & EXT4_RO_SPARSE_SUPER))
        return true;
    return is_power_of(group, 3) || is_power_of(group, 5) || is_power_of(group, 7);
}

static u32 desc_blocks(const struct ext4_volume *vol)
{
    u32 per_block = vol->block_size / vol->desc_size;

    return (vol->group_count + per_block - 1) / per_block;
}

static void mark_own(const struct ext4_volume *vol, u32 group, u8 *bits, u64 block,
                     u32 count)
{
    u64 start = group_start(vol, group);

    for (; count; block++, count--)
        if (block >= start && block - start < group_blocks(vol, group))
            bits_set(bits, (u32)(block - start), 1);
}

/* mkfs does not write the bitmap of a group that has only its own metadata in it.
 * This is what it would be. */
static void build_block_bitmap(const struct ext4_volume *vol, u32 group, u8 *bits)
{
    const struct ext4_group *g = &vol->groups[group];
    u32 size = group_blocks(vol, group);

    memset(bits, 0, vol->block_size);
    if (group_has_super(vol, group))
        bits_set(bits, 0, 1 + desc_blocks(vol) + vol->super->reserved_gdt_blocks);
    mark_own(vol, group, bits, block_bitmap(vol, g), 1);
    mark_own(vol, group, bits, inode_bitmap(vol, g), 1);
    mark_own(vol, group, bits, inode_table(vol, g), vol->table_blocks);
    bits_set(bits, size, vol->block_size * 8 - size);
}

static u32 bitmap_csum(const struct ext4_volume *vol, const u8 *bits, u32 count)
{
    return crc32c(vol->csum_seed, bits, count / 8);
}

/* The checksum of a bitmap has 32 bits only in wide descriptors. */
static bool bitmap_csum_ok(const struct ext4_volume *vol, u32 csum, u16 lo, u16 hi)
{
    return (u16)csum == lo && (!desc_is_wide(vol) || (u16)(csum >> 16) == hi);
}

static int read_block_bitmap(struct ext4_volume *vol, u32 group, struct buffer **out)
{
    struct ext4_group *g = &vol->groups[group];
    int rc;

    if (g->desc->flags & EXT4_BG_BLOCK_UNINIT) {
        rc = buffer_new(&vol->cache, block_bitmap(vol, g), out);
        if (rc == 0)
            build_block_bitmap(vol, group, (*out)->data);
        return rc;
    }
    rc = buffer_read(&vol->cache, block_bitmap(vol, g), out);
    if (rc < 0 || ((*out)->flags & BUFFER_CHECKED))
        return rc;
    if (vol->csum &&
        !bitmap_csum_ok(vol, bitmap_csum(vol, (*out)->data, vol->blocks_per_group),
                        g->desc->block_bitmap_csum_lo, g->desc->block_bitmap_csum_hi)) {
        buffer_release(&vol->cache, *out);
        return ext4_fail(vol, -EIO, "wrong checksum of the block bitmap of group", group);
    }
    (*out)->flags |= BUFFER_CHECKED;
    return 0;
}

static int read_inode_bitmap(struct ext4_volume *vol, u32 group, struct buffer **out)
{
    struct ext4_group *g = &vol->groups[group];
    u32 count = vol->inodes_per_group;
    int rc;

    if (g->desc->flags & EXT4_BG_INODE_UNINIT) {
        rc = buffer_new(&vol->cache, inode_bitmap(vol, g), out);
        if (rc == 0)
            bits_set((*out)->data, count, vol->block_size * 8 - count);
        return rc;
    }
    rc = buffer_read(&vol->cache, inode_bitmap(vol, g), out);
    if (rc < 0 || ((*out)->flags & BUFFER_CHECKED))
        return rc;
    if (vol->csum &&
        !bitmap_csum_ok(vol, bitmap_csum(vol, (*out)->data, count),
                        g->desc->inode_bitmap_csum_lo, g->desc->inode_bitmap_csum_hi)) {
        buffer_release(&vol->cache, *out);
        return ext4_fail(vol, -EIO, "wrong checksum of the inode bitmap of group", group);
    }
    (*out)->flags |= BUFFER_CHECKED;
    return 0;
}

int ext4_seal_groups(struct ext4_volume *vol)
{
    for (u32 group = 0; group < vol->group_count; group++) {
        struct ext4_group *g = &vol->groups[group];

        if (!g->bitmaps_changed)
            continue;
        if (vol->csum) {
            struct buffer *b;
            u32 csum;
            int rc = 0;

            if (!(g->desc->flags & EXT4_BG_BLOCK_UNINIT)) {
                rc = buffer_read(&vol->cache, block_bitmap(vol, g), &b);
                if (rc < 0)
                    return rc;
                csum = bitmap_csum(vol, b->data, vol->blocks_per_group);
                count_set(vol, &g->desc->block_bitmap_csum_lo,
                          &g->desc->block_bitmap_csum_hi, csum);
                buffer_release(&vol->cache, b);
            }
            if (!(g->desc->flags & EXT4_BG_INODE_UNINIT)) {
                rc = buffer_read(&vol->cache, inode_bitmap(vol, g), &b);
                if (rc < 0)
                    return rc;
                csum = bitmap_csum(vol, b->data, vol->inodes_per_group);
                count_set(vol, &g->desc->inode_bitmap_csum_lo,
                          &g->desc->inode_bitmap_csum_hi, csum);
                buffer_release(&vol->cache, b);
            }
        }
        if (has_desc_csum(vol))
            g->desc->checksum = desc_csum(vol, group);
        g->bitmaps_changed = false;
    }
    return 0;
}

void ext4_release_freed(struct ext4_volume *vol)
{
    for (u32 group = 0; vol->freed_blocks && group < vol->group_count; group++) {
        kfree(vol->groups[group].freed, vol->block_size);
        vol->groups[group].freed = NULL;
    }
    vol->freed_blocks = 0;
}

/* ----------------------------------------------------------------- blocks -- */

/* A run of free blocks in a group. */
struct run {
    u32 start;
    u32 count;
};

static bool block_usable(const struct ext4_group *g, const u8 *bits, u32 i)
{
    return !bit_test(bits, i) && !(g->freed && bit_test(g->freed, i));
}

/* The first run of `want` blocks at or behind `from`, or the longest there is. */
static struct run find_run(const struct ext4_group *g, const u8 *bits, u32 size,
                           u32 from, u32 want)
{
    struct run best = { 0, 0 };
    u32 i = from;

    while (i < size) {
        struct run r;

        if (i % 64 == 0 && i + 64 <= size && ((const u64 *)bits)[i / 64] == ~0ULL) {
            i += 64;
            continue;
        }
        if (!block_usable(g, bits, i)) {
            i++;
            continue;
        }
        r.start = i;
        while (i < size && i - r.start < want && block_usable(g, bits, i))
            i++;
        r.count = i - r.start;
        if (r.count > best.count)
            best = r;
        if (best.count == want)
            break;
    }
    return best;
}

static int take_run(struct ext4_volume *vol, u32 group, struct run r)
{
    struct ext4_group *g = &vol->groups[group];
    struct buffer *b;
    int rc = read_block_bitmap(vol, group, &b);

    if (rc < 0)
        return rc;
    g->desc->flags &= (u16)~EXT4_BG_BLOCK_UNINIT;
    bits_set(b->data, r.start, r.count);
    ext4_dirty(vol, b);
    buffer_release(&vol->cache, b);
    SET_COUNT(vol, g, free_blocks_count, COUNT(vol, g, free_blocks_count) - r.count);
    vol->free_blocks -= r.count;
    group_changed(vol, g);
    return 0;
}

int ext4_alloc_blocks(struct vfs_inode *in, u64 goal, u32 want, bool reserve,
                      u64 *block, u32 *got)
{
    struct ext4_volume *vol = ext4_vol(in);
    u64 usable = vol->free_blocks - vol->freed_blocks;
    struct run best = { 0, 0 };
    u32 best_group = 0, first, from, tried = 0;
    int rc;

    if (!reserve)
        usable = usable > vol->reserved_blocks ? usable - vol->reserved_blocks : 0;
    if (!usable)
        return -ENOSPC;
    want = (u32)MIN((u64)MIN(want, vol->blocks_per_group), usable);

    if (goal < vol->first_block || goal >= vol->blocks)
        goal = group_start(vol, (in->ino - 1) / vol->inodes_per_group);
    first = (u32)((goal - vol->first_block) / vol->blocks_per_group);
    from = (u32)((goal - vol->first_block) % vol->blocks_per_group);

    /* The group of the goal comes twice: first what is behind the goal, and at the
     * end all of it. */
    for (u32 n = 0; n <= vol->group_count; n++) {
        u32 group = (first + n) % vol->group_count;
        struct ext4_group *g = &vol->groups[group];
        struct buffer *b;
        struct run r;

        if (!COUNT(vol, g, free_blocks_count))
            continue;
        rc = read_block_bitmap(vol, group, &b);
        if (rc < 0)
            return rc;
        r = (struct run){ 0, 0 };
        if (n == 0 && from && from < group_blocks(vol, group) &&
            block_usable(g, b->data, from)) {
            /* Right behind the last block of the file, however short it is. */
            r = (struct run){ from, 1 };
            while (r.count < want && from + r.count < group_blocks(vol, group) &&
                   block_usable(g, b->data, from + r.count))
                r.count++;
            best = r;
            best_group = group;
            want = r.count;
        } else {
            r = find_run(g, b->data, group_blocks(vol, group), n ? 0 : from, want);
        }
        buffer_release(&vol->cache, b);
        if (r.count > best.count) {
            best = r;
            best_group = group;
        }
        if (best.count == want || (best.count && ++tried >= GROUPS_TO_TRY))
            break;
    }
    if (!best.count)
        return -ENOSPC;
    rc = take_run(vol, best_group, best);
    if (rc < 0)
        return rc;
    *block = group_start(vol, best_group) + best.start;
    *got = best.count;
    in->blocks += (u64)best.count * vol->cache.sectors;
    return 0;
}

int ext4_free_blocks(struct vfs_inode *in, u64 block, u32 count,
                     enum buffer_kind kind)
{
    struct ext4_volume *vol = ext4_vol(in);

    if (block < vol->first_block || block >= vol->blocks || count > vol->blocks - block)
        return ext4_fail(vol, -EIO, "freeing blocks that do not exist, at", block);

    if (kind == BUFFER_META)
        ext4_revoke(vol, block, count);
    else
        buffer_forget(&vol->cache, block, count, BUFFER_DATA);

    while (count) {
        u32 group = (u32)((block - vol->first_block) / vol->blocks_per_group);
        u32 start = (u32)((block - vol->first_block) % vol->blocks_per_group);
        u32 n = MIN(count, vol->blocks_per_group - start);
        struct ext4_group *g = &vol->groups[group];
        struct buffer *b;
        int rc = read_block_bitmap(vol, group, &b);

        if (rc < 0)
            return rc;
        for (u32 i = start; i < start + n; i++) {
            if (!bit_test(b->data, i)) {
                buffer_release(&vol->cache, b);
                return ext4_fail(vol, -EIO, "freeing a block that is not in use,",
                                 group_start(vol, group) + i);
            }
        }
        if (!g->freed) {
            g->freed = kmalloc_zeroed(vol->block_size);
            if (!g->freed) {
                buffer_release(&vol->cache, b);
                return ext4_fail(vol, -ENOMEM, "could not free block", block);
            }
        }
        bits_set(g->freed, start, n);
        bits_clear(b->data, start, n);
        ext4_dirty(vol, b);
        buffer_release(&vol->cache, b);
        SET_COUNT(vol, g, free_blocks_count, COUNT(vol, g, free_blocks_count) + n);
        group_changed(vol, g);
        vol->free_blocks += n;
        vol->freed_blocks += n;
        in->blocks -= (u64)n * vol->cache.sectors;
        block += n;
        count -= n;
    }
    return 0;
}

/* ----------------------------------------------------------------- inodes -- */

int ext4_inode_place(struct ext4_volume *vol, u32 ino, u64 *block, u32 *offset)
{
    u32 group = (ino - 1) / vol->inodes_per_group;
    u32 index = (ino - 1) % vol->inodes_per_group;
    u32 per_block = vol->block_size / vol->inode_size;

    if (!ino || ino > vol->inodes)
        return -EIO;
    *block = inode_table(vol, &vol->groups[group]) + index / per_block;
    *offset = index % per_block * vol->inode_size;
    return 0;
}

/* A directory goes in a group with more free space than most, so that what will be
 * in it finds room there. Anything else goes where its directory is. */
static u32 pick_group(struct ext4_volume *vol, u32 parent, bool is_dir)
{
    u32 inodes = vol->free_inodes / vol->group_count;
    u64 blocks = vol->free_blocks / vol->group_count;

    for (u32 n = 0; is_dir && n < vol->group_count; n++) {
        u32 group = (parent + n) % vol->group_count;
        struct ext4_group *g = &vol->groups[group];

        if (COUNT(vol, g, free_inodes_count) &&
            COUNT(vol, g, free_inodes_count) >= inodes &&
            COUNT(vol, g, free_blocks_count) >= blocks)
            return group;
    }
    for (u32 n = 0; n < vol->group_count; n++) {
        u32 group = (parent + n) % vol->group_count;
        struct ext4_group *g = &vol->groups[group];

        if (COUNT(vol, g, free_inodes_count) && COUNT(vol, g, free_blocks_count))
            return group;
    }
    return parent;
}

/* Mark inode `index` of the group as used, and the table up to there as written. */
static int take_inode(struct ext4_volume *vol, u32 group, u32 index, bool is_dir,
                      struct buffer *bitmap)
{
    struct ext4_group *g = &vol->groups[group];
    u32 written = vol->inodes_per_group - COUNT(vol, g, itable_unused);

    /* A group with inodes needs a real block bitmap as well. */
    if (g->desc->flags & EXT4_BG_BLOCK_UNINIT) {
        struct buffer *b;
        int rc = read_block_bitmap(vol, group, &b);

        if (rc < 0)
            return rc;
        ext4_dirty(vol, b);
        buffer_release(&vol->cache, b);
    }
    g->desc->flags &= (u16)~(EXT4_BG_INODE_UNINIT | EXT4_BG_BLOCK_UNINIT);
    bits_set(bitmap->data, index, 1);
    ext4_dirty(vol, bitmap);
    SET_COUNT(vol, g, free_inodes_count, COUNT(vol, g, free_inodes_count) - 1);
    if (is_dir)
        SET_COUNT(vol, g, used_dirs_count, COUNT(vol, g, used_dirs_count) + 1);
    if (has_desc_csum(vol) && index >= written)
        SET_COUNT(vol, g, itable_unused, vol->inodes_per_group - index - 1);
    vol->free_inodes--;
    group_changed(vol, g);
    return 0;
}

int ext4_alloc_ino(struct ext4_volume *vol, const struct vfs_inode *dir,
                   bool is_dir, u32 *ino)
{
    u32 first = pick_group(vol, (dir->ino - 1) / vol->inodes_per_group, is_dir);

    for (u32 n = 0; n < vol->group_count; n++) {
        u32 group = (first + n) % vol->group_count;
        u32 index = group ? 0 : vol->first_ino - 1;
        struct buffer *b;
        int rc;

        if (!COUNT(vol, &vol->groups[group], free_inodes_count))
            continue;
        rc = read_inode_bitmap(vol, group, &b);
        if (rc < 0)
            return rc;
        while (index < vol->inodes_per_group && bit_test(b->data, index))
            index++;
        rc = index < vol->inodes_per_group ? take_inode(vol, group, index, is_dir, b)
                                           : -ENOSPC;
        buffer_release(&vol->cache, b);
        if (rc != -ENOSPC) {
            *ino = group * vol->inodes_per_group + index + 1;
            return rc;
        }
    }
    return -ENOSPC;
}

int ext4_free_ino(struct ext4_volume *vol, u32 ino, bool is_dir)
{
    u32 group = (ino - 1) / vol->inodes_per_group;
    u32 index = (ino - 1) % vol->inodes_per_group;
    struct ext4_group *g = &vol->groups[group];
    struct buffer *b;
    int rc = read_inode_bitmap(vol, group, &b);

    if (rc < 0)
        return rc;
    if (ino < vol->first_ino || !bit_test(b->data, index)) {
        buffer_release(&vol->cache, b);
        return ext4_fail(vol, -EIO, "freeing an inode that is not in use,", ino);
    }
    bits_clear(b->data, index, 1);
    ext4_dirty(vol, b);
    buffer_release(&vol->cache, b);
    SET_COUNT(vol, g, free_inodes_count, COUNT(vol, g, free_inodes_count) + 1);
    if (is_dir)
        SET_COUNT(vol, g, used_dirs_count, COUNT(vol, g, used_dirs_count) - 1);
    vol->free_inodes++;
    group_changed(vol, g);
    return 0;
}

/* ---------------------------------------------------------------- opening -- */

int ext4_groups_open(struct ext4_volume *vol)
{
    u32 per_block = vol->block_size / vol->desc_size;
    u64 table = vol->super_buf->block + 1;

    vol->groups = kmalloc_zeroed(vol->group_count * sizeof(*vol->groups));
    if (!vol->groups)
        return -ENOMEM;
    for (u32 group = 0; group < vol->group_count; group++) {
        struct ext4_group *g = &vol->groups[group];
        u64 end = vol->blocks;
        int rc = buffer_read(&vol->cache, table + group / per_block, &g->desc_buf);

        if (rc < 0)
            return rc;
        g->desc = (struct ext4_group_desc *)(g->desc_buf->data +
                                             group % per_block * vol->desc_size);
        if (has_desc_csum(vol) && g->desc->checksum != desc_csum(vol, group)) {
            klog(KLOG_ERROR, "%s: wrong checksum of group %u", vol->dev->name, group);
            return -EIO;
        }
        if (!block_bitmap(vol, g) || block_bitmap(vol, g) >= end ||
            !inode_bitmap(vol, g) || inode_bitmap(vol, g) >= end ||
            !inode_table(vol, g) || inode_table(vol, g) >= end - vol->table_blocks) {
            klog(KLOG_ERROR, "%s: group %u is corrupt", vol->dev->name, group);
            return -EIO;
        }
        vol->free_blocks += COUNT(vol, g, free_blocks_count);
        vol->free_inodes += COUNT(vol, g, free_inodes_count);
    }
    vol->reserved_blocks = MIN(vol->blocks / 50, (u64)RESERVED_MAX);
    return 0;
}

void ext4_groups_close(struct ext4_volume *vol)
{
    for (u32 group = 0; vol->groups && group < vol->group_count; group++) {
        buffer_release(&vol->cache, vol->groups[group].desc_buf);
        kfree(vol->groups[group].freed, vol->block_size);
    }
    kfree(vol->groups, vol->group_count * sizeof(*vol->groups));
    vol->groups = NULL;
}
