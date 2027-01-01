/*
 * radix.h - a tree from numbers to pointers, for numbers that are close together, such as
 * the pages of a file. It gets a level when it has to hold a number that is too large.
 *
 * There is no lock here. NULL means that nothing is there.
 */
#ifndef RADIX_H
#define RADIX_H

#include <types.h>

struct radix_node;

struct radix_tree {
    struct radix_node *root;
    u32 levels;
};

void *radix_get(const struct radix_tree *tree, u64 key);

/* Put `value` there. The place has to be free. 0, or -ENOMEM. */
int radix_insert(struct radix_tree *tree, u64 key, void *value);

/* Returns what was there. Nodes that are empty afterwards are freed. */
void *radix_remove(struct radix_tree *tree, u64 key);

/* The first value at *key or after it, and in *key where that is. NULL at the end. */
void *radix_next(const struct radix_tree *tree, u64 *key);

#endif /* RADIX_H */
