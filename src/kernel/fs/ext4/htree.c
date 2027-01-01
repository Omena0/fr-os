/*
 * htree.c - the hash tree of large directories.
 *
 * The leaves of the tree are ordinary directory blocks. Each has the names whose hash
 * is in one range, in no order. The root is in block 0 behind "." and "..", and says
 * for each range where it starts and which block it is. With too many ranges for one
 * block, there is a level of nodes between the root and the leaves. To a driver without
 * support for this, root and nodes look like blocks without names.
 *
 * Names with the same hash can be in two leaves. Then the hash of the second has its
 * lowest bit set, which no hash of a name has.
 *
 * readdir goes through the names in the order of their hashes, as adding a name moves
 * others to new blocks but leaves their hashes alone. The position is the hash of the
 * last name.
 */
#include <klog.h>
#include "ext4.h"

KLOG_SUBSYSTEM("ext4");

#define HASH_CONTINUED 1u
#define HASH_MAX       0xFFFFFFFCu      /* more means the end, for Linux */
#define BLOCK_MASK     0x0FFFFFFFu      /* the other bits are reserved */

struct name_hash {
    u32 major;
    u32 minor;
};

/* ------------------------------------------------------------------- hashes -- */

static u32 rol(u32 x, int n)
{
    return x << n | x >> (32 - n);
}

static void tea_transform(u32 state[4], const u32 in[4])
{
    u32 a = state[0], b = state[1], sum = 0;

    for (int i = 0; i < 16; i++) {
        sum += 0x9E3779B9u;
        a += ((b << 4) + in[0]) ^ (b + sum) ^ ((b >> 5) + in[1]);
        b += ((a << 4) + in[2]) ^ (a + sum) ^ ((a >> 5) + in[3]);
    }
    state[0] += a;
    state[1] += b;
}

/* MD4 with half of the steps. */
static void half_md4_transform(u32 state[4], const u32 in[8])
{
    static const struct {
        u32 add;
        u8 word[8];
        u8 shift[4];
    } rounds[3] = {
        { 0x00000000, { 0, 1, 2, 3, 4, 5, 6, 7 }, { 3, 7, 11, 19 } },
        { 0x5A827999, { 1, 3, 5, 7, 0, 2, 4, 6 }, { 3, 5, 9, 13 } },
        { 0x6ED9EBA1, { 3, 7, 2, 6, 1, 5, 0, 4 }, { 3, 9, 11, 15 } },
    };
    u32 a = state[0], b = state[1], c = state[2], d = state[3];

    for (int round = 0; round < 3; round++) {
        for (int i = 0; i < 8; i++) {
            u32 f = round == 0 ? d ^ (b & (c ^ d))
                  : round == 1 ? (b & c) + ((b ^ c) & d)
                               : b ^ c ^ d;
            u32 x = rol(a + f + in[rounds[round].word[i]] + rounds[round].add,
                        rounds[round].shift[i % 4]);

            a = d;
            d = c;
            c = b;
            b = x;
        }
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
}

/* Linux began with the signed char of x86, and so there are two kinds of each. */
static int name_byte(const char *name, size_t i, bool is_unsigned)
{
    return is_unsigned ? (u8)name[i] : (signed char)name[i];
}

static u32 legacy_hash(const char *name, size_t len, bool is_unsigned)
{
    u32 a = 0x12A3FE2D, b = 0x37ABE8F9;

    for (size_t i = 0; i < len; i++) {
        u32 x = b + (a ^ (u32)(name_byte(name, i, is_unsigned) * 7152373));

        if (x & 0x80000000)
            x -= 0x7FFFFFFF;
        b = a;
        a = x;
    }
    return a << 1;
}

/* Up to `words` * 4 bytes of a name as words, filled up with the length. */
static void name_words(const char *name, size_t len, bool is_unsigned, u32 *out,
                       size_t words)
{
    u32 pad = (u32)len | (u32)len << 8;
    size_t n = MIN(len, words * 4);

    pad |= pad << 16;
    for (size_t w = 0; w < words; w++) {
        u32 x = pad;

        for (size_t i = w * 4; i < n && i < w * 4 + 4; i++)
            x = (u32)name_byte(name, i, is_unsigned) + (x << 8);
        out[w] = x;
    }
}

static struct name_hash hash_name(const struct ext4_volume *vol, u8 version,
                                  const char *name, size_t len)
{
    static const u32 initial[4] = { 0x67452301, 0xEFCDAB89, 0x98BADCFE, 0x10325476 };
    bool is_unsigned = version >= EXT4_HASH_UNSIGNED;
    u8 kind = is_unsigned ? version - EXT4_HASH_UNSIGNED : version;
    const u32 *seed = vol->super->hash_seed;
    struct name_hash hash = { 0, 0 };
    u32 state[4], in[8];

    memcpy(state, seed[0] | seed[1] | seed[2] | seed[3] ? seed : initial, sizeof(state));
    if (kind == EXT4_HASH_LEGACY) {
        hash.major = legacy_hash(name, len, is_unsigned);
    } else {
        size_t step = kind == EXT4_HASH_TEA ? 16 : 32;

        for (size_t at = 0; at < len; at += step) {
            name_words(name + at, len - at, is_unsigned, in, step / 4);
            if (kind == EXT4_HASH_TEA)
                tea_transform(state, in);
            else
                half_md4_transform(state, in);
        }
        hash.major = kind == EXT4_HASH_TEA ? state[0] : state[1];
        hash.minor = kind == EXT4_HASH_TEA ? state[1] : state[2];
    }
    hash.major &= ~HASH_CONTINUED;
    hash.major = MIN(hash.major, HASH_MAX);
    return hash;
}

/* ----------------------------------------------------------------- the tree -- */

struct frame {
    struct buffer *b;
    struct ext4_dx_entry *entries;
    u32 at;
};

/* The way from the root to a leaf, which is entries[at] of the last frame. */
struct tree {
    struct frame frames[EXT4_DX_LEVELS];
    int depth;                  /* frames in use */
    u8 version;                 /* of the hash */
};

static struct ext4_dx_info *root_info(const struct buffer *b)
{
    return (struct ext4_dx_info *)(b->data + EXT4_DX_INFO_OFFSET);
}

static struct ext4_dx_entry *entries_in(const struct buffer *b, bool root)
{
    return (struct ext4_dx_entry *)(b->data +
                                    (root ? EXT4_DX_ROOT_OFFSET : EXT4_DX_NODE_OFFSET));
}

static u16 entries_limit(const struct ext4_volume *vol, bool root)
{
    u32 room = vol->block_size - (root ? EXT4_DX_ROOT_OFFSET : EXT4_DX_NODE_OFFSET) -
               (vol->csum ? sizeof(struct ext4_dx_tail) : 0);

    return (u16)(room / sizeof(struct ext4_dx_entry));
}

/* A node starts with a record that fills the block, the root with ".". */
static bool is_root(const struct ext4_volume *vol, const struct buffer *b)
{
    return ((const struct ext4_dirent *)b->data)->rec_len != vol->block_size;
}

static u32 tree_csum(const struct vfs_inode *dir, const struct buffer *b)
{
    struct ext4_dx_entry *entries = entries_in(b, is_root(ext4_vol(dir), b));
    struct ext4_dx_tail *tail = (struct ext4_dx_tail *)(entries + entries->limit);
    size_t used = (size_t)((u8 *)(entries + entries->count) - b->data);
    u32 csum = crc32c(ext4_i(dir)->csum_seed, b->data, used);
    u32 zero = 0;

    csum = crc32c(csum, &tail->reserved, sizeof(tail->reserved));
    return crc32c(csum, &zero, sizeof(zero));
}

void ext4_tree_store(struct vfs_inode *dir, struct buffer *b)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct ext4_dx_entry *entries = entries_in(b, is_root(vol, b));

    if (vol->csum)
        ((struct ext4_dx_tail *)(entries + entries->limit))->checksum = tree_csum(dir, b);
    ext4_dirty(vol, b);
}

bool ext4_has_tree(struct vfs_inode *dir)
{
    return ext4_vol(dir)->dir_index && (ext4_i(dir)->flags & EXT4_FL_INDEX);
}

static void tree_close(struct vfs_inode *dir, struct tree *t)
{
    for (int i = 0; i < EXT4_DX_LEVELS; i++) {
        buffer_release(&ext4_vol(dir)->cache, t->frames[i].b);
        t->frames[i].b = NULL;
    }
}

static int tree_corrupt(struct vfs_inode *dir)
{
    return ext4_fail(ext4_vol(dir), -EIO, "corrupt hash tree in directory", dir->ino);
}

/* Read a node or the root, and check it. */
static int frame_read(struct vfs_inode *dir, u32 index, struct frame *f)
{
    struct ext4_volume *vol = ext4_vol(dir);
    bool root = index == 0;
    int rc = ext4_dir_read(dir, index, &f->b);

    if (rc < 0)
        return rc;
    f->entries = entries_in(f->b, root);
    f->at = 0;
    if (is_root(vol, f->b) != root || f->entries->limit != entries_limit(vol, root) ||
        !f->entries->count || f->entries->count > f->entries->limit)
        return tree_corrupt(dir);
    if (vol->csum && !(f->b->flags & BUFFER_CHECKED)) {
        struct ext4_dx_tail *tail = (struct ext4_dx_tail *)(f->entries +
                                                            f->entries->limit);

        if (tail->checksum != tree_csum(dir, f->b))
            return tree_corrupt(dir);
        f->b->flags |= BUFFER_CHECKED;
    }
    return 0;
}

static u32 frame_child(const struct frame *f)
{
    return f->entries[f->at].block & BLOCK_MASK;
}

/* The last range that starts at `hash` or before. Ranges that continue the one before
 * start one higher, so this finds the first of them. */
static void frame_search(struct frame *f, u32 hash)
{
    u32 low = 1, high = f->entries->count;

    while (low < high) {
        u32 middle = (low + high) / 2;

        if (f->entries[middle].hash <= hash)
            low = middle + 1;
        else
            high = middle;
    }
    f->at = low - 1;
}

static int tree_open(struct vfs_inode *dir, struct tree *t)
{
    const struct ext4_volume *vol = ext4_vol(dir);
    const struct ext4_dx_info *info;
    int rc;

    memset(t, 0, sizeof(*t));
    rc = frame_read(dir, 0, &t->frames[0]);
    if (rc < 0)
        goto fail;
    info = root_info(t->frames[0].b);
    if (info->hash_version > EXT4_HASH_TEA || info->levels >= EXT4_DX_LEVELS ||
        info->info_length != sizeof(*info)) {
        rc = tree_corrupt(dir);
        goto fail;
    }
    t->version = info->hash_version;
    if (vol->super->flags & EXT4_FLAG_UNSIGNED_HASH)
        t->version += EXT4_HASH_UNSIGNED;
    t->depth = info->levels + 1;
    return 0;
fail:
    tree_close(dir, t);
    return rc;
}

/* Go to the leaf for a hash. */
static int tree_seek(struct vfs_inode *dir, struct tree *t, u32 hash)
{
    frame_search(&t->frames[0], hash);
    for (int i = 1; i < t->depth; i++) {
        int rc;

        buffer_release(&ext4_vol(dir)->cache, t->frames[i].b);
        t->frames[i].b = NULL;
        rc = frame_read(dir, frame_child(&t->frames[i - 1]), &t->frames[i]);
        if (rc < 0)
            return rc;
        frame_search(&t->frames[i], hash);
    }
    return 0;
}

/* Go to the next leaf, and set *start to the hash where it starts. Returns 0 at the
 * end, or 1. */
static int tree_next(struct vfs_inode *dir, struct tree *t, u32 *start)
{
    int i = t->depth - 1;

    while (t->frames[i].at + 1u >= t->frames[i].entries->count)
        if (--i < 0)
            return 0;
    t->frames[i].at++;
    *start = t->frames[i].entries[t->frames[i].at].hash;
    while (++i < t->depth) {
        int rc;

        buffer_release(&ext4_vol(dir)->cache, t->frames[i].b);
        t->frames[i].b = NULL;
        rc = frame_read(dir, frame_child(&t->frames[i - 1]), &t->frames[i]);
        if (rc < 0)
            return rc;
    }
    return 1;
}

static struct frame *tree_bottom(struct tree *t)
{
    return &t->frames[t->depth - 1];
}

int ext4_tree_find(struct vfs_inode *dir, const char *name, size_t len,
                   struct buffer **b, struct ext4_dirent **de,
                   struct ext4_dirent **prev)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct tree t;
    u32 hash, start;
    int rc = tree_open(dir, &t);

    if (rc < 0)
        return rc;
    hash = hash_name(vol, t.version, name, len).major;
    rc = tree_seek(dir, &t, hash);
    while (rc == 0) {
        rc = ext4_dir_read(dir, frame_child(tree_bottom(&t)), b);
        if (rc < 0)
            break;
        rc = ext4_block_find(vol, (*b)->data, name, len, de, prev);
        if (rc == 0)
            break;
        buffer_release(&vol->cache, *b);
        if (rc != -ENOENT)
            break;
        rc = tree_next(dir, &t, &start);
        if (rc < 0)
            break;
        rc = rc && start == (hash | HASH_CONTINUED) ? 0 : -ENOENT;
    }
    tree_close(dir, &t);
    return rc;
}

/* ------------------------------------------------------------------ growing -- */

/* The names of a block, to put them elsewhere. */
struct names {
    u8 *copy;                   /* of the block */
    struct name_at {
        u32 hash;
        u16 off;
        u16 size;
    } *list;
    u32 count, room;
    u32 bytes;                  /* that they need */
};

static void names_free(const struct ext4_volume *vol, struct names *n)
{
    kfree(n->copy, vol->block_size);
    kfree(n->list, n->room * sizeof(*n->list));
}

/* Collect the names in a block from `off` on, sorted by hash. */
static int names_collect(const struct ext4_volume *vol, u8 version, const u8 *data,
                         u32 off, struct names *n)
{
    struct ext4_dirent *de;

    *n = (struct names){ .room = vol->block_size / (sizeof(*de) + 4) };
    n->copy = kmalloc(vol->block_size);
    n->list = kmalloc(n->room * sizeof(*n->list));
    if (!n->copy || !n->list) {
        names_free(vol, n);
        return -ENOMEM;
    }
    memcpy(n->copy, data, vol->block_size);
    for (; off < ext4_dir_space(vol); off += de->rec_len) {
        struct name_at name;
        u32 i;

        de = ext4_dirent_at(vol, n->copy, off);
        if (!de || n->count == n->room) {
            names_free(vol, n);
            return -EIO;
        }
        if (!de->ino)
            continue;
        name = (struct name_at){
            .hash = hash_name(vol, version, de->name, de->name_len).major,
            .off = (u16)off, .size = (u16)ext4_dirent_size(de->name_len),
        };
        for (i = n->count++; i > 0 && n->list[i - 1].hash > name.hash; i--)
            n->list[i] = n->list[i - 1];
        n->list[i] = name;
        n->bytes += name.size;
    }
    return 0;
}

/* Fill a block with names [from, end), without space between them. */
static void names_pack(struct vfs_inode *dir, const struct names *n, u32 from, u32 end,
                       struct buffer *b)
{
    const struct ext4_volume *vol = ext4_vol(dir);
    struct ext4_dirent *last = NULL;
    u32 off = 0;

    ext4_dir_clear(vol, b->data);
    for (u32 i = from; i < end; i++) {
        last = (struct ext4_dirent *)(b->data + off);
        memcpy(last, n->copy + n->list[i].off, n->list[i].size);
        last->rec_len = n->list[i].size;
        off += last->rec_len;
    }
    if (last)
        last->rec_len = (u16)(last->rec_len + ext4_dir_space(vol) - off);
    ext4_dir_store(dir, b);
}

/* Add a range behind the one that the frame is at. */
static void frame_insert(struct vfs_inode *dir, struct frame *f, u32 hash, u32 index)
{
    struct ext4_dx_entry *at = &f->entries[f->at + 1];

    memmove(at + 1, at, (f->entries->count - f->at - 1) * sizeof(*at));
    at->hash = hash;
    at->block = index;
    f->entries->count++;
    ext4_tree_store(dir, f->b);
}

/* Add a block for a node of the tree. */
static int node_create(struct vfs_inode *dir, u32 *index, struct frame *f)
{
    struct ext4_volume *vol = ext4_vol(dir);
    int rc = ext4_dir_append(dir, index, &f->b);

    if (rc < 0)
        return rc;
    memset(f->b->data, 0, vol->block_size);
    ((struct ext4_dirent *)f->b->data)->rec_len = (u16)vol->block_size;
    f->entries = entries_in(f->b, false);
    f->entries->limit = entries_limit(vol, false);
    return 0;
}

/* Copy entries to a node that is new. The first loses its hash. */
static void node_fill(struct frame *f, const struct ext4_dx_entry *from, u32 count)
{
    f->entries->count = (u16)count;
    f->entries->block = from->block;
    memcpy(f->entries + 1, from + 1, (count - 1) * sizeof(*from));
}

/* The last frame is full. Add a level, or split the node. */
static int tree_make_room(struct vfs_inode *dir, struct tree *t)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct frame *root = &t->frames[0], *full = tree_bottom(t), new = { 0 };
    u32 index, keep, hash;
    int rc;

    if (t->depth == EXT4_DX_LEVELS && root->entries->count == root->entries->limit) {
        klog(KLOG_WARN, "%s: directory %u is full", vol->dev->name, dir->ino);
        return -ENOSPC;
    }
    rc = node_create(dir, &index, &new);
    if (rc < 0)
        return rc;
    if (t->depth < EXT4_DX_LEVELS) {
        node_fill(&new, root->entries, root->entries->count);
        root->entries->count = 1;
        root->entries->block = index;
        root_info(root->b)->levels++;
        ext4_tree_store(dir, root->b);
    } else {
        keep = full->entries->count / 2;
        hash = full->entries[keep].hash;
        node_fill(&new, full->entries + keep, full->entries->count - keep);
        full->entries->count = (u16)keep;
        ext4_tree_store(dir, full->b);
        frame_insert(dir, root, hash, index);
    }
    ext4_tree_store(dir, new.b);
    buffer_release(&vol->cache, new.b);
    return 0;
}

/* A leaf has no place for a name of `need` bytes. Remove the gaps between its names, or
 * if that is not enough, move the ones with the higher hashes to a new leaf. */
static int leaf_make_room(struct vfs_inode *dir, struct tree *t, struct buffer *b,
                          u32 need)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct frame *f = tree_bottom(t);
    struct buffer *new;
    struct names n;
    u32 split, moved = 0, index, hash;
    int rc = names_collect(vol, t->version, b->data, 0, &n);

    if (rc < 0)
        return rc == -EIO ? tree_corrupt(dir) : rc;
    if (n.bytes + need <= ext4_dir_space(vol)) {
        names_pack(dir, &n, 0, n.count, b);
        goto out;
    }
    if (f->entries->count == f->entries->limit) {
        rc = tree_make_room(dir, t);
        goto out;
    }

    for (split = n.count; split > 1; split--) {
        if (moved + n.list[split - 1].size / 2 > n.bytes / 2)
            break;
        moved += n.list[split - 1].size;
    }
    split = MIN(split, n.count - 1);
    rc = ext4_dir_append(dir, &index, &new);
    if (rc < 0)
        goto out;
    hash = n.list[split].hash;
    if (hash == n.list[split - 1].hash)
        hash |= HASH_CONTINUED;
    names_pack(dir, &n, split, n.count, new);
    names_pack(dir, &n, 0, split, b);
    buffer_release(&vol->cache, new);
    frame_insert(dir, f, hash, index);
out:
    names_free(vol, &n);
    return rc;
}

int ext4_tree_add(struct vfs_inode *dir, const char *name, size_t len, u32 ino, u8 type)
{
    struct ext4_volume *vol = ext4_vol(dir);
    int rc;

    for (;;) {
        struct buffer *b;
        struct tree t;

        rc = tree_open(dir, &t);
        if (rc < 0)
            return rc;
        rc = tree_seek(dir, &t, hash_name(vol, t.version, name, len).major);
        if (rc == 0)
            rc = ext4_dir_read(dir, frame_child(tree_bottom(&t)), &b);
        if (rc < 0) {
            tree_close(dir, &t);
            return rc;
        }
        rc = ext4_block_add(vol, b->data, name, len, ino, type);
        if (rc == 0) {
            ext4_dir_store(dir, b);
        } else if (rc == -ENOSPC) {
            rc = leaf_make_room(dir, &t, b, ext4_dirent_size(len));
            if (rc == 0)
                rc = -EAGAIN;
        }
        buffer_release(&vol->cache, b);
        tree_close(dir, &t);
        if (rc != -EAGAIN)
            return rc;
    }
}

int ext4_tree_create(struct vfs_inode *dir)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct ext4_dirent *dot, *dotdot;
    struct ext4_dx_entry *entries;
    struct buffer *root, *leaf;
    struct names n;
    u32 index;
    int rc = ext4_dir_read(dir, 0, &root);

    if (rc < 0)
        return rc;
    dot = ext4_dirent_at(vol, root->data, 0);
    dotdot = dot ? ext4_dirent_at(vol, root->data, dot->rec_len) : NULL;
    if (!dotdot || dot->name_len != 1 || dot->name[0] != '.' || dotdot->name_len != 2 ||
        memcmp(dotdot->name, "..", 2)) {
        rc = ext4_fail(vol, -EIO, "no '.' and '..' in directory", dir->ino);
        goto out;
    }
    rc = names_collect(vol, vol->hash_version, root->data,
                       (u32)((u8 *)dotdot - root->data) + dotdot->rec_len, &n);
    if (rc < 0)
        goto out;
    rc = ext4_dir_append(dir, &index, &leaf);
    if (rc == 0) {
        u32 parent = dotdot->ino;

        names_pack(dir, &n, 0, n.count, leaf);
        buffer_release(&vol->cache, leaf);

        dot->rec_len = (u16)ext4_dirent_size(1);
        memset(root->data + dot->rec_len, 0, vol->block_size - dot->rec_len);
        dotdot = (struct ext4_dirent *)(root->data + dot->rec_len);
        dotdot->ino = parent;
        dotdot->rec_len = (u16)(vol->block_size - dot->rec_len);
        dotdot->name_len = 2;
        dotdot->type = EXT4_FT_DIR;
        memcpy(dotdot->name, "..", 2);
        root_info(root)->hash_version = vol->hash_version % EXT4_HASH_UNSIGNED;
        root_info(root)->info_length = sizeof(struct ext4_dx_info);
        entries = entries_in(root, true);
        entries->limit = entries_limit(vol, true);
        entries->count = 1;
        entries->block = index;
        ext4_i(dir)->flags |= EXT4_FL_INDEX;
        ext4_tree_store(dir, root);
        rc = ext4_store(dir);
    }
    names_free(vol, &n);
out:
    buffer_release(&vol->cache, root);
    return rc;
}

/* ------------------------------------------------------------------ listing -- */

/* The position that readdir returns is 1 behind ".", 2 behind "..", and the key of the
 * last name after that. */
#define POSITION_DOTDOT 1u
#define POSITION_NAMES  2u

static u64 key_of(struct name_hash hash)
{
    u64 key = (u64)(hash.major >> 1) << 32 | hash.minor;

    return MAX(key, (u64)POSITION_NAMES + 1);
}

/* The names of one leaf in the order of their keys, kept for the next call. There is
 * one for the whole volume. */
struct ext4_listing {
    u32 ino, generation, version;       /* what it is of */
    u32 from, to;                       /* the hashes it covers, without `to` */
    bool last;                          /* no names after these */
    u32 count, room;
    struct listed {
        u64 key;
        u32 index;
        u32 off;
    } *names;
};

static int listing_add_block(struct vfs_inode *dir, struct ext4_listing *l, u8 version,
                             u32 index)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct ext4_dirent *de;
    struct buffer *b;
    int rc = ext4_dir_read(dir, index, &b);

    if (rc < 0)
        return rc;
    for (u32 off = 0; off < ext4_dir_space(vol); off += de->rec_len) {
        struct listed name = { .index = index, .off = off };
        u32 i;

        de = ext4_dirent_at(vol, b->data, off);
        if (!de) {
            rc = -EIO;
            break;
        }
        /* "." and ".." are reported before all the others. */
        if (!de->ino || (index == 0 && de->name[0] == '.' &&
                         (de->name_len == 1 || (de->name_len == 2 && de->name[1] == '.'))))
            continue;
        if (l->count == l->room) {
            u32 room = l->room ? l->room * 2 : 128;
            void *grown = krealloc(l->names, l->room * sizeof(*l->names),
                                   room * sizeof(*l->names));

            if (!grown) {
                rc = -ENOMEM;
                break;
            }
            l->names = grown;
            l->room = room;
        }
        name.key = key_of(hash_name(vol, version, de->name, de->name_len));
        for (i = l->count++; i > 0 && l->names[i - 1].key > name.key; i--)
            l->names[i] = l->names[i - 1];
        l->names[i] = name;
    }
    buffer_release(&vol->cache, b);
    return rc;
}

static bool listing_covers(const struct vfs_inode *dir, const struct ext4_listing *l,
                           u32 hash)
{
    const struct ext4_inode *ei = ext4_i(dir);

    return l->ino == dir->ino && l->generation == ei->generation &&
           l->version == ei->version && hash >= l->from && (l->last || hash < l->to);
}

/* Collect the names of the leaf for a hash, and of those that continue it. */
static int listing_load(struct vfs_inode *dir, struct ext4_listing *l, u32 hash)
{
    struct ext4_volume *vol = ext4_vol(dir);
    u32 start = 0;
    struct tree t;
    int rc;

    l->ino = 0;
    l->count = 0;
    l->from = 0;
    l->last = true;
    if (!ext4_has_tree(dir)) {
        rc = listing_add_block(dir, l, vol->hash_version, 0);
    } else {
        rc = tree_open(dir, &t);
        if (rc < 0)
            return rc;
        rc = tree_seek(dir, &t, hash);
        /* Entry 0 has no hash of its own, but the node has one above. */
        for (int i = 0; rc == 0 && i < t.depth; i++)
            if (t.frames[i].at)
                l->from = t.frames[i].entries[t.frames[i].at].hash & ~HASH_CONTINUED;
        do {
            if (rc == 0)
                rc = listing_add_block(dir, l, t.version, frame_child(tree_bottom(&t)));
            if (rc == 0)
                rc = tree_next(dir, &t, &start);
            if (rc == 1) {
                l->last = false;
                l->to = start;
                rc = 0;
            } else {
                l->last = true;
                start = 0;
            }
        } while (rc == 0 && (start & HASH_CONTINUED));
        tree_close(dir, &t);
    }
    if (rc < 0)
        return rc;
    l->ino = dir->ino;
    l->generation = ext4_i(dir)->generation;
    l->version = ext4_i(dir)->version;
    return 0;
}

static struct listed *listing_after(struct ext4_listing *l, u64 key)
{
    u32 low = 0, high = l->count;

    while (low < high) {
        u32 middle = (low + high) / 2;

        if (l->names[middle].key <= key)
            low = middle + 1;
        else
            high = middle;
    }
    return low < l->count ? &l->names[low] : NULL;
}

bool ext4_lists_by_hash(struct vfs_inode *dir)
{
    struct ext4_volume *vol = ext4_vol(dir);
    u8 version = vol->hash_version;

    if (!vol->dir_index)
        return false;
    if (ext4_has_tree(dir)) {
        struct tree t;

        if (tree_open(dir, &t) < 0)
            return false;
        version = t.version;
        tree_close(dir, &t);
    } else if (dir->size != vol->block_size) {
        return false;           /* it stays as it is */
    }
    /* This one is too short to tell names apart. */
    return version % EXT4_HASH_UNSIGNED != EXT4_HASH_LEGACY;
}

static int report_dots(struct vfs_inode *dir, u64 *pos, struct kdirent *out, size_t cap)
{
    struct ext4_volume *vol = ext4_vol(dir);
    struct ext4_dirent *de;
    struct buffer *b;
    int rc = ext4_dir_read(dir, 0, &b);

    if (rc < 0)
        return rc;
    de = ext4_dirent_at(vol, b->data, 0);
    if (de && *pos == POSITION_DOTDOT)
        de = ext4_dirent_at(vol, b->data, de->rec_len);
    rc = de ? ext4_dirent_report(de, (s64)*pos + 1, out, cap) : -EIO;
    buffer_release(&vol->cache, b);
    if (rc == 1)
        ++*pos;
    return rc;
}

int ext4_tree_readdir(struct vfs_inode *dir, u64 *pos, struct kdirent *out, size_t cap)
{
    struct ext4_volume *vol = ext4_vol(dir);
    u32 hash = (u32)(*pos >> 32) << 1;
    struct ext4_listing *l;
    struct listed *name;
    struct buffer *b;
    int rc;

    if (*pos < POSITION_NAMES)
        return report_dots(dir, pos, out, cap);
    if (!vol->listing) {
        vol->listing = kmalloc_zeroed(sizeof(*vol->listing));
        if (!vol->listing)
            return -ENOMEM;
    }
    l = vol->listing;
    for (;;) {
        if (!listing_covers(dir, l, hash)) {
            rc = listing_load(dir, l, hash);
            if (rc < 0)
                return rc;
        }
        name = listing_after(l, *pos);
        if (name)
            break;
        if (l->last)
            return 0;
        hash = l->to;
    }
    rc = ext4_dir_read(dir, name->index, &b);
    if (rc < 0)
        return rc;
    rc = ext4_dirent_report((struct ext4_dirent *)(b->data + name->off), (s64)name->key,
                            out, cap);
    buffer_release(&vol->cache, b);
    if (rc == 1)
        *pos = name->key;
    return rc;
}

void ext4_listing_free(struct ext4_volume *vol)
{
    if (!vol->listing)
        return;
    kfree(vol->listing->names, vol->listing->room * sizeof(*vol->listing->names));
    kfree(vol->listing, sizeof(*vol->listing));
    vol->listing = NULL;
}
