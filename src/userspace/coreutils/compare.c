/*
 * compare.c - the differences of two sequences.
 *
 * This is the algorithm of Myers ("An O(ND) Difference Algorithm and Its Variations") in linear
 * space. Think of a grid with one sequence on each axis. A step to the right removes an element, a
 * step down inserts one, and a step along both is free where the elements are equal. The search
 * for the cheapest path starts at both corners, and where the two meet, the problem is divided.
 *
 * A diagonal has the number x - y. After n steps, the only thing that matters for each diagonal is
 * how far one can get on it.
 */
#include "compare.h"
#include "util.h"
#include <limits.h>
#include <stdlib.h>
#include <string.h>

/* After that many steps any good place to divide will do. */
#define MIN_PATIENCE 1024

/* What is left of a side without the elements that the other one does not have at all. */
struct side {
    int *items;
    long *places;               /* where they are in the whole sequence */
    bool *changed;
};

struct search {
    struct side sides[2];
    long *forward, *backward;   /* the x that was reached on each diagonal */
    long patience;
};

struct area {
    long x, y, x_end, y_end;
};

static bool equal(const struct search *s, long x, long y)
{
    return s->sides[0].items[x] == s->sides[1].items[y];
}

/* No path was found in time: divide where one of the searches got furthest. */
static void divide_anywhere(const struct search *s, const struct area *a, const long low[2],
                            const long high[2], long *x, long *y)
{
    long best[2] = { -1, LONG_MAX }, at[2] = { 0, 0 };

    for (long d = low[0]; d <= high[0]; d += 2) {
        long reached = s->forward[d];

        reached = reached < a->x_end ? reached : a->x_end;
        reached = reached - d < a->y_end ? reached : a->y_end + d;
        if (reached + reached - d > best[0]) {
            best[0] = reached + reached - d;
            at[0] = reached;
        }
    }
    for (long d = low[1]; d <= high[1]; d += 2) {
        long reached = s->backward[d];

        reached = reached > a->x ? reached : a->x;
        reached = reached - d > a->y ? reached : a->y + d;
        if (reached + reached - d < best[1]) {
            best[1] = reached + reached - d;
            at[1] = reached;
        }
    }
    if (best[0] - (a->x + a->y) > a->x_end + a->y_end - best[1]) {
        *x = at[0];
        *y = best[0] - at[0];
    } else {
        *x = at[1];
        *y = best[1] - at[1];
    }
}

/* Find a point on the cheapest path through an area whose corners are not equal. */
static void divide(const struct search *s, const struct area *a, long *split_x, long *split_y)
{
    const long first = a->x - a->y_end, last = a->x_end - a->y;
    const long start = a->x - a->y, end = a->x_end - a->y_end;
    const bool odd = (start - end) & 1;
    long low[2] = { start, end }, high[2] = { start, end };
    long *forward = s->forward, *backward = s->backward;

    forward[start] = a->x;
    backward[end] = a->x_end;
    for (long steps = 1;; steps++) {
        /* One more diagonal on each side, unless that is outside of the area. */
        if (low[0] > first)
            forward[--low[0] - 1] = -1;
        else
            low[0]++;
        if (high[0] < last)
            forward[++high[0] + 1] = -1;
        else
            high[0]--;
        for (long d = high[0]; d >= low[0]; d -= 2) {
            long x = forward[d - 1] < forward[d + 1] ? forward[d + 1] : forward[d - 1] + 1;

            while (x < a->x_end && x - d < a->y_end && equal(s, x, x - d))
                x++;
            forward[d] = x;
            if (odd && d >= low[1] && d <= high[1] && backward[d] <= x) {
                *split_x = x;
                *split_y = x - d;
                return;
            }
        }

        if (low[1] > first)
            backward[--low[1] - 1] = LONG_MAX;
        else
            low[1]++;
        if (high[1] < last)
            backward[++high[1] + 1] = LONG_MAX;
        else
            high[1]--;
        for (long d = high[1]; d >= low[1]; d -= 2) {
            long x = backward[d - 1] < backward[d + 1] ? backward[d - 1] : backward[d + 1] - 1;

            while (x > a->x && x - d > a->y && equal(s, x - 1, x - d - 1))
                x--;
            backward[d] = x;
            if (!odd && d >= low[0] && d <= high[0] && x <= forward[d]) {
                *split_x = x;
                *split_y = x - d;
                return;
            }
        }

        if (steps >= s->patience) {
            divide_anywhere(s, a, low, high, split_x, split_y);
            return;
        }
    }
}

static void mark(struct side *side, long from, long to)
{
    for (; from < to; from++)
        side->changed[side->places[from]] = true;
}

static void compare_area(struct search *s, struct area a)
{
    for (;;) {
        long x, y;

        while (a.x < a.x_end && a.y < a.y_end && equal(s, a.x, a.y))
            a.x++, a.y++;
        while (a.x < a.x_end && a.y < a.y_end && equal(s, a.x_end - 1, a.y_end - 1))
            a.x_end--, a.y_end--;
        if (a.x == a.x_end || a.y == a.y_end) {
            mark(&s->sides[0], a.x, a.x_end);
            mark(&s->sides[1], a.y, a.y_end);
            return;
        }
        divide(s, &a, &x, &y);
        compare_area(s, (struct area){ a.x, a.y, x, y });
        a.x = x;
        a.y = y;
    }
}

/*
 * A group of changed elements can often be moved: in "a b a b", either "a b" can be the new one.
 * Move each group as far down as possible, which puts it behind what it was copied from, but
 * prefer a place where the other side has a change too, so that they become one.
 *
 * Both sides have the same elements that did not change, so their number says where a group is.
 */
static void move_groups(struct sequence *side, const struct sequence *other)
{
    const int *items = side->items;
    bool *changed = side->changed;
    bool *gaps = cu_allocate((size_t)other->count + 1);    /* is there a change before number n? */
    long same = 0, start, end = 0;

    memset(gaps, 0, (size_t)other->count + 1);
    for (long i = 0; i < other->count; i++) {
        if (other->changed[i])
            gaps[same] = true;
        else
            same++;
    }

    for (same = 0;; same++, end++) {
        long length, aligned;

        while (end < side->count && !changed[end])
            end++, same++;
        if (end == side->count)
            break;
        for (start = end; end < side->count && changed[end];)
            end++;
        do {
            length = end - start;
            while (start > 0 && items[start - 1] == items[end - 1]) {
                changed[--start] = true;
                changed[--end] = false;
                same--;
                while (start > 0 && changed[start - 1])
                    start--;
            }
            aligned = gaps[same] ? end : -1;
            while (end < side->count && items[start] == items[end]) {
                changed[start++] = false;
                changed[end++] = true;
                same++;
                while (end < side->count && changed[end])
                    end++;
                if (gaps[same])
                    aligned = end;
            }
        } while (end - start != length);        /* it has met another group, and is longer now */
        while (aligned >= 0 && end > aligned) {
            changed[--start] = true;
            changed[--end] = false;
            same--;
        }
        if (end == side->count)
            break;
    }
    free(gaps);
}

/* Elements that the other side does not have are changed in any case. Without them there is much
 * less to do. */
static long keep_common(struct sequence *from, const struct sequence *other, int classes,
                        struct side *to)
{
    bool *present = cu_allocate((size_t)classes + 1);
    long kept = 0;

    memset(present, 0, (size_t)classes + 1);
    for (long i = 0; i < other->count; i++)
        present[other->items[i]] = true;
    to->items = cu_allocate(((size_t)from->count + 1) * sizeof(*to->items));
    to->places = cu_allocate(((size_t)from->count + 1) * sizeof(*to->places));
    to->changed = from->changed;
    for (long i = 0; i < from->count; i++) {
        from->changed[i] = !present[from->items[i]];
        if (!from->changed[i]) {
            to->items[kept] = from->items[i];
            to->places[kept++] = i;
        }
    }
    free(present);
    return kept;
}

void cu_compare(struct sequence sides[2], int classes)
{
    struct search s = { .patience = MIN_PATIENCE };
    long counts[2], diagonals;
    long *memory;

    for (int i = 0; i < 2; i++)
        counts[i] = keep_common(&sides[i], &sides[!i], classes, &s.sides[i]);
    diagonals = counts[0] + counts[1] + 3;
    while (s.patience * s.patience < diagonals)
        s.patience *= 2;
    memory = cu_allocate((size_t)diagonals * 2 * sizeof(*memory));
    s.forward = memory + counts[1] + 1;
    s.backward = s.forward + diagonals;
    compare_area(&s, (struct area){ 0, 0, counts[0], counts[1] });
    free(memory);
    for (int i = 0; i < 2; i++) {
        free(s.sides[i].items);
        free(s.sides[i].places);
    }
    for (int i = 0; i < 2; i++)
        move_groups(&sides[i], &sides[!i]);
}
