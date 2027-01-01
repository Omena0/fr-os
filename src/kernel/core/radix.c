/*
 * radix.c - a tree from numbers to pointers. See radix.h.
 */
#include <radix.h>
#include <uapi/errno.h>
#include <vmm.h>

#define BITS  6u
#define SLOTS (1u << BITS)

/* 64 bits need this many. */
#define LEVELS_MAX 11u

struct radix_node {
    u32 used;
    void *slots[SLOTS];         /* nodes, and values on the last level */
};

static u32 slot_of(u64 key, u32 level)
{
    return (u32)(key >> (BITS * (level - 1))) & (SLOTS - 1);
}

/* Whether a tree with so many levels has a place for `key`. */
static bool fits(u32 levels, u64 key)
{
    return levels >= LEVELS_MAX || key >> (BITS * levels) == 0;
}

void *radix_get(const struct radix_tree *tree, u64 key)
{
    void *at = tree->root;

    if (!fits(tree->levels, key))
        return NULL;
    for (u32 level = tree->levels; at && level; level--)
        at = ((struct radix_node *)at)->slots[slot_of(key, level)];
    return at;
}

/* Free the nodes on the way to `key` that have nothing in them, and then the top as long
 * as it only leads to the first slot. */
static void prune(struct radix_tree *tree, u64 key)
{
    struct radix_node *path[LEVELS_MAX + 1] = { NULL };
    struct radix_node *node = tree->root;

    for (u32 level = tree->levels; node && level; level--) {
        path[level] = node;
        node = level > 1 ? node->slots[slot_of(key, level)] : NULL;
    }
    for (u32 level = 1; level <= tree->levels; level++) {
        if (!path[level])
            continue;
        if (path[level]->used)
            break;
        kfree(path[level], sizeof(*path[level]));
        if (level == tree->levels) {
            tree->root = NULL;
            tree->levels = 0;
            return;
        }
        path[level + 1]->slots[slot_of(key, level + 1)] = NULL;
        path[level + 1]->used--;
    }
    while (tree->levels > 1 && tree->root->used == 1 && tree->root->slots[0]) {
        node = tree->root;
        tree->root = node->slots[0];
        tree->levels--;
        kfree(node, sizeof(*node));
    }
}

int radix_insert(struct radix_tree *tree, u64 key, void *value)
{
    struct radix_node *node;

    if (!tree->root) {
        tree->root = kmalloc_zeroed(sizeof(*node));
        if (!tree->root)
            return -ENOMEM;
        for (tree->levels = 1; !fits(tree->levels, key); tree->levels++)
            ;
    }
    while (!fits(tree->levels, key)) {
        node = kmalloc_zeroed(sizeof(*node));
        if (!node)
            goto no_memory;
        node->slots[0] = tree->root;
        node->used = 1;
        tree->root = node;
        tree->levels++;
    }
    node = tree->root;
    for (u32 level = tree->levels; level > 1; level--) {
        void **slot = &node->slots[slot_of(key, level)];

        if (!*slot) {
            *slot = kmalloc_zeroed(sizeof(*node));
            if (!*slot)
                goto no_memory;
            node->used++;
        }
        node = *slot;
    }
    node->slots[slot_of(key, 1)] = value;
    node->used++;
    return 0;

no_memory:
    prune(tree, key);
    return -ENOMEM;
}

void *radix_remove(struct radix_tree *tree, u64 key)
{
    struct radix_node *node = tree->root;
    void *value;

    if (!radix_get(tree, key))
        return NULL;
    for (u32 level = tree->levels; level > 1; level--)
        node = node->slots[slot_of(key, level)];
    value = node->slots[slot_of(key, 1)];
    node->slots[slot_of(key, 1)] = NULL;
    node->used--;
    prune(tree, key);
    return value;
}

static void *next_below(const struct radix_node *node, u32 level, u64 *key)
{
    u32 shift = BITS * (level - 1);

    for (u32 i = slot_of(*key, level); i < SLOTS; i++) {
        u64 after = ((*key >> shift) + 1) << shift;     /* the start of the next slot */
        void *found = node->slots[i];

        if (found && level > 1)
            found = next_below(found, level - 1, key);
        if (found)
            return found;
        *key = after;
    }
    return NULL;
}

void *radix_next(const struct radix_tree *tree, u64 *key)
{
    if (!tree->root || !fits(tree->levels, *key))
        return NULL;
    return next_below(tree->root, tree->levels, key);
}
