/*
 * list.c - sorting of lists.
 */
#include <list.h>

typedef bool (*before_fn)(const struct list_head *a, const struct list_head *b);

/* Merge sort, on the `next` links only. The last one is NULL. */
static struct list_head *sort(struct list_head *first, before_fn before)
{
    struct list_head *slow = first, *fast, *second, merged, *tail = &merged;

    if (!first || !first->next)
        return first;
    for (fast = first->next; fast && fast->next; fast = fast->next->next)
        slow = slow->next;
    second = slow->next;
    slow->next = NULL;
    first = sort(first, before);
    second = sort(second, before);
    while (first && second) {
        struct list_head **least = before(second, first) ? &second : &first;

        tail->next = *least;
        tail = *least;
        *least = tail->next;
    }
    tail->next = first ? first : second;
    return merged.next;
}

void list_sort(struct list_head *head, before_fn before)
{
    struct list_head *node, *prev = head;

    if (list_empty(head))
        return;
    head->prev->next = NULL;
    head->next = sort(head->next, before);
    for (node = head->next; node; node = node->next) {
        node->prev = prev;
        prev = node;
    }
    prev->next = head;
    head->prev = prev;
}
