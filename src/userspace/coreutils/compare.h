/* compare.h - finding what to remove and to insert to turn one sequence into another. */
#ifndef COREUTIL_COMPARE_H
#define COREUTIL_COMPARE_H

#include <stdbool.h>

/* A sequence of numbers: equal elements have equal numbers, from 0 to `classes` - 1. */
struct sequence {
    const int *items;
    long count;
    bool *changed;              /* the result: which elements the other one does not have */
};

/* Mark as few elements as possible, or nearly so for long sequences with little in common. */
void cu_compare(struct sequence sides[2], int classes);

#endif
