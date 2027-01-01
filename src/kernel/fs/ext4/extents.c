/*
 * extents.c - where the blocks of a file are.
 *
 * An extent maps a run of file blocks to a run of blocks on the volume. They are
 * sorted, and what is between two of them is a hole. The inode has room for four.
 * With more, they are in the leaves of a tree, whose root is in the inode: a node
 * is a sorted list of indexes, each with the first file block below it.
 *
 * An extent can be unwritten: the blocks belong to the file, and read as zeroes
 * until they have been written.
 */
#include <klog.h>
#include "ext4.h"

KLOG_SUBSYSTEM("ext4");

/* Each block of a directory that is freed has to be revoked. */
#define DIR_BLOCKS_AT_ONCE 32u

/* One step of the way from the root to a leaf. */
struct node {
    struct buffer *b;           /* NULL for the root */
    struct ext4_extent_header *header;
    int at;                     /* the last entry not behind the block, or -1 */
};

struct path {
    struct node nodes[EXT4_EXTENT_DEPTH + 1];
    int depth;
};

static struct ext4_extent *extents_of(const struct node *n)
{
    return (struct ext4_extent *)(n->header + 1);
}

static struct ext4_extent_index *indexes_of(const struct node *n)
{
    return (struct ext4_extent_index *)(n->header + 1);
}

static struct node *leaf_of(struct path *p)
{
    return &p->nodes[p->depth];
}

static u64 extent_start(const struct ext4_extent *e)
{
    return ext4_join(e->start_lo, e->start_hi);
}

static bool extent_unwritten(const struct ext4_extent *e)
{
    return e->len > EXT4_EXTENT_LEN_MAX;
}

static u32 extent_len(const struct ext4_extent *e)
{
    return extent_unwritten(e) ? e->len - EXT4_EXTENT_LEN_MAX : e->len;
}

static struct ext4_extent extent_make(u32 index, u64 block, u32 count, bool unwritten)
{
    return (struct ext4_extent){
        .block = index,
        .len = (u16)(count + (unwritten ? EXT4_EXTENT_LEN_MAX : 0)),
        .start_lo = (u32)block,
        .start_hi = (u16)(block >> 32),
    };
}

static u64 index_leaf(const struct ext4_extent_index *i)
{
    return ext4_join(i->leaf_lo, i->leaf_hi);
}

static void index_set_leaf(struct ext4_extent_index *i, u64 block)
{
    i->leaf_lo = (u32)block;
    i->leaf_hi = (u16)(block >> 32);
}

void ext4_extents_init(struct vfs_inode *in)
{
    struct ext4_inode *ei = ext4_i(in);

    memset(ei->block, 0, sizeof(ei->block));
    ei->flags |= EXT4_FL_EXTENTS;
    ei->extents.magic = EXT4_EXTENT_MAGIC;
    ei->extents.max = (sizeof(ei->block) - sizeof(ei->extents)) /
                      sizeof(struct ext4_extent);
}

/* ------------------------------------------------------------------ nodes -- */

static u32 node_capacity(const struct ext4_volume *vol)
{
    return (vol->block_size - sizeof(struct ext4_extent_header)) /
           sizeof(struct ext4_extent);
}

/* The checksum is behind the last entry there is room for. */
static u32 *node_csum(const struct node *n)
{
    return (u32 *)(extents_of(n) + n->header->max);
}

static u32 node_compute_csum(struct vfs_inode *in, const struct node *n)
{
    return crc32c(ext4_i(in)->csum_seed, n->header,
                  (size_t)((u8 *)node_csum(n) - (u8 *)n->header));
}

static void node_store(struct vfs_inode *in, struct node *n)
{
    struct ext4_volume *vol = ext4_vol(in);

    if (!n->b) {
        ext4_store(in);
        return;
    }
    if (vol->csum)
        *node_csum(n) = node_compute_csum(in, n);
    ext4_dirty(vol, n->b);
}

static bool node_valid(struct vfs_inode *in, const struct node *n, int depth)
{
    const struct ext4_volume *vol = ext4_vol(in);
    u32 capacity = n->b ? node_capacity(vol) : 4;

    if (n->header->magic != EXT4_EXTENT_MAGIC || n->header->depth != depth ||
        n->header->max > capacity || n->header->entries > n->header->max)
        return false;
    /* Only the root can be without an entry. */
    if (n->b && !n->header->entries)
        return false;
    if (n->b && vol->csum && !(n->b->flags & BUFFER_CHECKED)) {
        if ((u8 *)(node_csum(n) + 1) > n->b->data + vol->block_size ||
            *node_csum(n) != node_compute_csum(in, n))
            return false;
        n->b->flags |= BUFFER_CHECKED;
    }
    return true;
}

static void path_release(struct vfs_inode *in, struct path *p)
{
    for (int i = 1; i <= EXT4_EXTENT_DEPTH; i++) {
        buffer_release(&ext4_vol(in)->cache, p->nodes[i].b);
        p->nodes[i].b = NULL;
    }
}

/* The first file block of entry `i`, which is at the same place in both kinds. */
static u32 entry_block(const struct node *n, int i)
{
    return extents_of(n)[i].block;
}

static int node_search(const struct node *n, u32 index)
{
    int low = 0, high = n->header->entries;

    while (low < high) {
        int middle = (low + high) / 2;

        if (entry_block(n, middle) <= index)
            low = middle + 1;
        else
            high = middle;
    }
    return low - 1;
}

/* Go down to the leaf where `index` is or would be. */
static int path_find(struct vfs_inode *in, u32 index, struct path *p)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct node *n = &p->nodes[0];

    memset(p, 0, sizeof(*p));
    if (!(ext4_i(in)->flags & EXT4_FL_EXTENTS)) {
        klog(KLOG_ERROR, "%s: inode %u has no extents, which is not supported",
             vol->dev->name, in->ino);
        return -EOPNOTSUPP;
    }
    n->header = &ext4_i(in)->extents;
    p->depth = n->header->depth;
    if (p->depth > EXT4_EXTENT_DEPTH)
        return ext4_fail(vol, -EIO, "corrupt extent tree in inode", in->ino);

    for (int level = 0;; level++, n++) {
        int rc;

        if (!node_valid(in, n, p->depth - level)) {
            path_release(in, p);
            return ext4_fail(vol, -EIO, "corrupt extent tree in inode", in->ino);
        }
        n->at = node_search(n, index);
        if (level == p->depth)
            return 0;
        n->at = MAX(n->at, 0);
        rc = buffer_read(&vol->cache, index_leaf(&indexes_of(n)[n->at]), &n[1].b);
        if (rc < 0) {
            path_release(in, p);
            return rc;
        }
        n[1].header = (struct ext4_extent_header *)n[1].b->data;
    }
}

/* The first file block that is mapped behind the place of the path. */
static u32 path_next(const struct path *p)
{
    for (int level = p->depth; level >= 0; level--) {
        const struct node *n = &p->nodes[level];

        if (n->at + 1 < n->header->entries)
            return entry_block(n, n->at + 1);
    }
    return EXT4_MAX_FILE_BLOCKS;
}

/* The first entry of the leaf has changed, and so has what the indexes above
 * say about it. */
static void path_fix_indexes(struct vfs_inode *in, struct path *p)
{
    u32 block = entry_block(leaf_of(p), 0);

    for (int level = p->depth - 1; level >= 0; level--) {
        struct node *n = &p->nodes[level];

        indexes_of(n)[n->at].block = block;
        node_store(in, n);
        if (n->at)
            break;
    }
}

/* ---------------------------------------------------------------- mapping -- */

int ext4_map(struct vfs_inode *in, u32 index, struct ext4_map *map)
{
    struct path p;
    struct node *leaf;
    int rc = path_find(in, index, &p);

    if (rc < 0)
        return rc;
    leaf = leaf_of(&p);
    if (leaf->at >= 0) {
        const struct ext4_extent *e = &extents_of(leaf)[leaf->at];

        if (index - e->block < extent_len(e)) {
            *map = (struct ext4_map){
                .block = extent_start(e) + (index - e->block),
                .count = extent_len(e) - (index - e->block),
                .unwritten = extent_unwritten(e),
            };
            if (map->block + map->count > ext4_vol(in)->blocks)
                rc = ext4_fail(ext4_vol(in), -EIO, "corrupt extent in inode", in->ino);
            path_release(in, &p);
            return rc;
        }
    }
    *map = (struct ext4_map){ .count = path_next(&p) - index };
    path_release(in, &p);
    return 0;
}

/* ----------------------------------------------------------------- adding -- */

/* A new node, in which the caller puts the entries. */
static int node_create(struct vfs_inode *in, u64 goal, u16 depth, struct node *n)
{
    struct ext4_volume *vol = ext4_vol(in);
    u64 block;
    u32 got;
    int rc = ext4_alloc_blocks(in, goal, 1, true, &block, &got);

    if (rc < 0)
        return rc;
    rc = buffer_new(&vol->cache, block, &n->b);
    if (rc < 0) {
        ext4_free_blocks(in, block, 1, BUFFER_META);
        return rc;
    }
    n->header = (struct ext4_extent_header *)n->b->data;
    n->header->magic = EXT4_EXTENT_MAGIC;
    n->header->max = (u16)node_capacity(vol);
    n->header->depth = depth;
    return 0;
}

static void node_insert(struct node *n, int at, const void *entry)
{
    struct ext4_extent *entries = extents_of(n);

    memmove(&entries[at + 1], &entries[at],
            (size_t)(n->header->entries - at) * sizeof(*entries));
    memcpy(&entries[at], entry, sizeof(*entries));
    n->header->entries++;
}

static void node_delete(struct node *n, int at)
{
    struct ext4_extent *entries = extents_of(n);

    n->header->entries--;
    memmove(&entries[at], &entries[at + 1],
            (size_t)(n->header->entries - at) * sizeof(*entries));
}

/* The root is full: move what is in it to a new node below. */
static int tree_grow(struct vfs_inode *in, struct path *p)
{
    struct node *root = &p->nodes[0];
    struct ext4_extent_index index = { 0 };
    struct node below = { 0 };
    int rc;

    if (root->header->depth == EXT4_EXTENT_DEPTH)
        return -EFBIG;
    rc = node_create(in, 0, root->header->depth, &below);
    if (rc < 0)
        return rc;
    memcpy(extents_of(&below), extents_of(root),
           root->header->entries * sizeof(struct ext4_extent));
    below.header->entries = root->header->entries;
    node_store(in, &below);

    index.block = entry_block(root, 0);
    index_set_leaf(&index, below.b->block);
    root->header->depth++;
    root->header->entries = 0;
    node_insert(root, 0, &index);
    node_store(in, root);
    buffer_release(&ext4_vol(in)->cache, below.b);
    return 0;
}

/* Move the upper half of a node that is full to a new one next to it. If the tree
 * grows at its end, as with a file that is written from start to end, move only the
 * last entry, so that the nodes get full. */
static int node_split(struct vfs_inode *in, struct path *p, int level)
{
    struct node *n = &p->nodes[level], *parent = n - 1;
    struct ext4_extent_index index = { 0 };
    struct node new = { 0 };
    int entries = n->header->entries;
    int keep = path_next(p) == EXT4_MAX_FILE_BLOCKS ? entries - 1 : entries / 2;
    int rc = node_create(in, n->b->block, n->header->depth, &new);

    if (rc < 0)
        return rc;
    memcpy(extents_of(&new), &extents_of(n)[keep],
           (size_t)(entries - keep) * sizeof(struct ext4_extent));
    new.header->entries = (u16)(entries - keep);
    node_store(in, &new);
    n->header->entries = (u16)keep;
    node_store(in, n);

    index.block = entry_block(&new, 0);
    index_set_leaf(&index, new.b->block);
    node_insert(parent, parent->at + 1, &index);
    node_store(in, parent);
    buffer_release(&ext4_vol(in)->cache, new.b);
    return 0;
}

/* One step towards a leaf with room. Look the path up again afterwards. */
static int tree_make_room(struct vfs_inode *in, struct path *p)
{
    int level = p->depth;

    while (level > 0 &&
           p->nodes[level - 1].header->entries == p->nodes[level - 1].header->max)
        level--;
    return level ? node_split(in, p, level) : tree_grow(in, p);
}

/* Whether `b` continues `a`, so that one extent can be both. */
static bool can_merge(const struct ext4_extent *a, const struct ext4_extent *b)
{
    u32 most = extent_unwritten(a) ? EXT4_UNWRITTEN_MAX : EXT4_EXTENT_LEN_MAX;

    return extent_unwritten(a) == extent_unwritten(b) &&
           a->block + extent_len(a) == b->block &&
           extent_start(a) + extent_len(a) == extent_start(b) &&
           extent_len(a) + extent_len(b) <= most;
}

static int tree_insert(struct vfs_inode *in, struct ext4_extent new)
{
    struct path p;
    int rc;

    for (;;) {
        struct node *leaf;
        struct ext4_extent *e;
        int entries;

        rc = path_find(in, new.block, &p);
        if (rc < 0)
            return rc;
        leaf = leaf_of(&p);
        entries = leaf->header->entries;
        e = extents_of(leaf) + leaf->at;            /* the one before it */

        if (leaf->at >= 0 && can_merge(e, &new)) {
            e->len = (u16)(e->len + extent_len(&new));
            if (leaf->at + 1 < entries && can_merge(e, e + 1)) {
                e->len = (u16)(e->len + extent_len(e + 1));
                node_delete(leaf, leaf->at + 1);
            }
            node_store(in, leaf);
            break;
        }
        if (leaf->at + 1 < entries && can_merge(&new, e + 1)) {
            new.len = (u16)(new.len + extent_len(e + 1));
            e[1] = new;
            node_store(in, leaf);
            if (leaf->at < 0)
                path_fix_indexes(in, &p);
            break;
        }
        if (entries < leaf->header->max) {
            node_insert(leaf, leaf->at + 1, &new);
            node_store(in, leaf);
            if (leaf->at < 0)
                path_fix_indexes(in, &p);
            break;
        }
        rc = tree_make_room(in, &p);
        path_release(in, &p);
        if (rc < 0)
            return rc;
    }
    path_release(in, &p);
    return 0;
}

int ext4_extent_add(struct vfs_inode *in, u32 index, u64 block, u32 count,
                    bool unwritten)
{
    u32 most = unwritten ? EXT4_UNWRITTEN_MAX : EXT4_EXTENT_LEN_MAX;

    while (count) {
        u32 n = MIN(count, most);
        int rc = tree_insert(in, extent_make(index, block, n, unwritten));

        if (rc < 0)
            return rc;
        index += n;
        block += n;
        count -= n;
    }
    return 0;
}

/* --------------------------------------------------------------- removing -- */

/* The leaf is empty: take it out of the tree, and every node that only had it. */
static int tree_prune(struct vfs_inode *in, struct path *p)
{
    int level = p->depth;

    while (level > 0 && !p->nodes[level].header->entries) {
        struct node *n = &p->nodes[level], *parent = n - 1;
        u64 block = n->b->block;
        int rc;

        buffer_release(&ext4_vol(in)->cache, n->b);
        n->b = NULL;
        rc = ext4_free_blocks(in, block, 1, BUFFER_META);
        if (rc < 0)
            return rc;
        node_delete(parent, parent->at);
        node_store(in, parent);
        level--;
        if (level > 0 && parent->header->entries && parent->at == 0) {
            p->depth = level;
            path_fix_indexes(in, p);
        }
    }
    if (!p->nodes[0].header->entries) {
        p->nodes[0].header->depth = 0;
        node_store(in, &p->nodes[0]);
    }
    return 0;
}

/* When one node is left below the root and fits in it, do without that node. */
static int tree_shrink(struct vfs_inode *in)
{
    struct ext4_volume *vol = ext4_vol(in);
    struct node root = { .header = &ext4_i(in)->extents };

    while (root.header->depth && root.header->entries == 1) {
        u64 block = index_leaf(&indexes_of(&root)[0]);
        struct node below = { 0 };
        int rc = buffer_read(&vol->cache, block, &below.b);

        if (rc < 0)
            return rc;
        below.header = (struct ext4_extent_header *)below.b->data;
        if (!node_valid(in, &below, root.header->depth - 1)) {
            buffer_release(&vol->cache, below.b);
            return ext4_fail(vol, -EIO, "corrupt extent tree in inode", in->ino);
        }
        if (below.header->entries > root.header->max) {
            buffer_release(&vol->cache, below.b);
            return 0;
        }
        memcpy(extents_of(&root), extents_of(&below),
               below.header->entries * sizeof(struct ext4_extent));
        root.header->entries = below.header->entries;
        root.header->depth--;
        buffer_release(&vol->cache, below.b);
        rc = ext4_free_blocks(in, block, 1, BUFFER_META);
        node_store(in, &root);
        if (rc < 0)
            return rc;
    }
    return 0;
}

/* Cut [from, end), or `most` blocks of that, out of the first extent that has a part
 * of it. What was there is in *cut, which has no length if there is no such extent. */
static int tree_cut(struct vfs_inode *in, u32 from, u32 end, u32 most,
                    struct ext4_extent *cut)
{
    struct path p;
    struct node *leaf;
    struct ext4_extent *e, old;
    u32 first, last, old_end;
    int rc;

    cut->len = 0;
    for (;;) {
        u32 next;

        rc = path_find(in, from, &p);
        if (rc < 0)
            return rc;
        leaf = leaf_of(&p);
        e = extents_of(leaf) + leaf->at;
        if (leaf->at >= 0 && from - e->block < extent_len(e))
            break;
        next = path_next(&p);
        path_release(in, &p);
        if (next >= end)
            return 0;
        from = next;
    }

    old = *e;
    old_end = old.block + extent_len(&old);
    first = MAX(old.block, from);
    last = MIN(MIN(old_end, end), first + MIN(most, EXT4_EXTENT_LEN_MAX));
    *cut = extent_make(first, extent_start(&old) + (first - old.block), last - first,
                       extent_unwritten(&old));

    if (first > old.block) {
        *e = extent_make(old.block, extent_start(&old), first - old.block,
                         extent_unwritten(&old));
        node_store(in, leaf);
        path_release(in, &p);
        if (last == old_end)
            return 0;
        rc = tree_insert(in, extent_make(last, extent_start(&old) + (last - old.block),
                                         old_end - last, extent_unwritten(&old)));
        if (rc < 0) {
            /* No room for the part behind it: put the extent back together. */
            cut->len = 0;
            if (path_find(in, old.block, &p) == 0) {
                leaf = leaf_of(&p);
                extents_of(leaf)[leaf->at] = old;
                node_store(in, leaf);
                path_release(in, &p);
            }
        }
        return rc;
    }

    if (last < old_end) {
        *e = extent_make(last, extent_start(&old) + (last - old.block), old_end - last,
                         extent_unwritten(&old));
    } else {
        node_delete(leaf, leaf->at);
    }
    node_store(in, leaf);
    if (!leaf->header->entries)
        rc = tree_prune(in, &p);
    else if (leaf->at == 0)
        path_fix_indexes(in, &p);
    path_release(in, &p);
    return rc;
}

int ext4_extent_remove(struct vfs_inode *in, u32 from, u32 end, u32 *next)
{
    bool is_dir = ext4_is_dir(in);
    struct ext4_extent cut;
    int rc = tree_cut(in, from, end, is_dir ? DIR_BLOCKS_AT_ONCE : ~0u, &cut);

    *next = end;
    if (rc < 0 || !cut.len)
        return rc;
    *next = cut.block + extent_len(&cut);
    rc = ext4_free_blocks(in, extent_start(&cut), extent_len(&cut),
                          is_dir ? BUFFER_META : BUFFER_DATA);
    if (rc == 0)
        rc = tree_shrink(in);
    return rc < 0 ? rc : ext4_store(in);
}

int ext4_extent_mark(struct vfs_inode *in, u32 index, u64 block, u32 count,
                     bool unwritten)
{
    struct ext4_extent cut;
    int rc = tree_cut(in, index, index + count, count, &cut);

    if (rc < 0)
        return rc;
    if (!cut.len || cut.block != index || extent_len(&cut) != count ||
        extent_start(&cut) != block)
        return ext4_fail(ext4_vol(in), -EIO, "lost an extent of inode", in->ino);
    rc = ext4_extent_add(in, index, block, count, unwritten);
    if (rc < 0)
        return ext4_fail(ext4_vol(in), rc, "lost an extent of inode", in->ino);
    return ext4_store(in);
}
