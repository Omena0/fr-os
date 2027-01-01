/*
 * regex_impl.h - a compiled regular expression.
 *
 * It is a program for a very small machine, which regex_compile.c makes and regex_match.c runs.
 */
#ifndef REGEX_IMPL_H
#define REGEX_IMPL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <wctype.h>

enum op {
    OP_MATCH,
    OP_CHAR,            /* the character a */
    OP_ANY,
    OP_ANY_IN_LINE,     /* but no newline */
    OP_SET,             /* one of sets[a] */
    OP_REFERENCE,       /* what group a has matched */
    /* The rest takes no characters. */
    OP_SPLIT,           /* go on at a, and if that fails, at b */
    OP_JUMP,            /* to a */
    OP_SAVE,            /* the position, in slot a */
    OP_MARK,            /* the same, at the start of what is repeated */
    OP_PROGRESS,        /* go to b if nothing was matched since slot a was marked */
    OP_LINE_START,
    OP_LINE_END,
    OP_TEXT_START,
    OP_TEXT_END,
    OP_WORD_START,
    OP_WORD_END,
    OP_WORD_EDGE,
    OP_NO_WORD_EDGE,
};

struct instruction {
    enum op op;
    int a, b;
};

struct range {
    wint_t first, last;
};

struct set {
    uint64_t ascii[2];          /* those below 128, which the rest does not have to be asked for */
    bool inverted;
    struct range *ranges;
    size_t range_count;
    unsigned classes;           /* bit n for wctype_t n */
};

struct __regex {
    struct instruction *code;
    size_t length, room;
    struct set *sets;
    size_t set_count;
    int groups;
    int slots;                  /* two for each group and for all of it, then those of OP_MARK */
    int flags;
    bool has_references;
    bool starts_line;           /* it can only match at the start of a line */
    uint64_t first[4];          /* the bytes that a match can start with */
};

/* A byte that is not UTF-8 is a character of its own, above all others. */
#define REGEX_BAD_BYTE 0x110000u

static inline bool __regex_is_word(wint_t c)
{
    return c == '_' || iswalnum(c);
}

/* The character at s, of at most n bytes, which is not 0. Returns how long it is. */
static inline int __regex_decode(const char *s, size_t n, wint_t *c)
{
    const unsigned char *p = (const unsigned char *)s;
    int length = *p < 0x80 ? 1 : *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : 2;

    if (length == 1) {
        *c = *p;
        return 1;
    }
    *c = *p & (0x7Fu >> length);
    for (int i = 1; i < length; i++) {
        if (*p < 0xC2 || (size_t)i >= n || (p[i] & 0xC0) != 0x80) {
            *c = REGEX_BAD_BYTE + *p;
            return 1;
        }
        *c = *c << 6 | (p[i] & 0x3Fu);
    }
    return length;
}

bool __regex_set_has(const struct set *set, wint_t c, bool any_case);

#endif /* REGEX_IMPL_H */
