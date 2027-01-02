/*
 * blocks.c - memcpy, memmove, memset and memcmp, of Fr Libc and of the kernel. All sizes that are
 * done in different ways, at all alignments, with every kind of overlap. The bytes around the
 * target have to stay.
 */
#include "common.h"

FR(memcpy);
FR(memmove);
FR(memset);
FR(memcmp);
extern __typeof__(memcpy) kernel_memcpy;
extern __typeof__(memmove) kernel_memmove;
extern __typeof__(memset) kernel_memset;
extern __typeof__(memcmp) kernel_memcmp;

static const struct {
    const char *name;
    __typeof__(memcpy) *copy;
    __typeof__(memmove) *move;
    __typeof__(memset) *set;
    __typeof__(memcmp) *compare;
} libraries[] = {
    { "libc", fr_memcpy, fr_memmove, fr_memset, fr_memcmp },
    { "kernel", kernel_memcpy, kernel_memmove, kernel_memset, kernel_memcmp },
};

#define SIZE 8192

static unsigned char from[SIZE], x[SIZE], y[SIZE];

static size_t any_size(void)
{
    static const size_t limits[] = { 40, 40, 150, 800, 3000 };

    return random_below(PICK(limits));
}

static void fill(unsigned char *to)
{
    for (size_t i = 0; i < SIZE; i += 8) {
        uint64_t bits = random_bits();

        memcpy(to + i, &bits, 8);
    }
}

static int sign(int n)
{
    return (n > 0) - (n < 0);
}

int main(int argc, char **argv)
{
    long rounds = start(argc, argv);

    fill(from);
    fill(x);
    memcpy(y, x, SIZE);
    while (rounds--) {
        size_t n = any_size(), to = random_below(4096), at = random_below(4096);
        int c = (int)random_bits();

        /* Half of them are close to each other. */
        if (random_below(2)) {
            at = to + random_below(160);
            at = at < 80 ? 0 : at - 80;
        }
        for (size_t i = 0; i < COUNT(libraries); i++) {
            void *result = libraries[i].copy(x + to, from + at, n);

            memcpy(y + to, from + at, n);
            CHECK(result == x + to && !memcmp(x, y, SIZE), "%s: memcpy(%zu, %zu, %zu)",
                  libraries[i].name, to, at, n);

            result = libraries[i].move(x + to, x + at, n);
            memmove(y + to, y + at, n);
            CHECK(result == x + to && !memcmp(x, y, SIZE), "%s: memmove(%zu, %zu, %zu)",
                  libraries[i].name, to, at, n);

            /* They are the same, but for one or two bytes. */
            memcpy(x + to, from + at, n);
            if (n) {
                x[to + random_below(n)] = (unsigned char)c;
                x[to + random_below(n)] = (unsigned char)(c >> 8);
            }
            CHECK(sign(libraries[i].compare(x + to, from + at, n)) ==
                  sign(memcmp(x + to, from + at, n)), "%s: memcmp(%zu, %zu, %zu)",
                  libraries[i].name, to, at, n);
            memcpy(y + to, x + to, n);

            result = libraries[i].set(x + at, c, n);
            memset(y + at, c, n);
            CHECK(result == x + at && !memcmp(x, y, SIZE), "%s: memset(%zu, %d, %zu)",
                  libraries[i].name, at, c, n);
            memcpy(x + to, from + at, n);
            memcpy(y + to, from + at, n);
        }
    }
    return finish();
}
