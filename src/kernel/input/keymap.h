/*
 * keymap.h - what is printed on the keys.
 */
#ifndef KEYMAP_H
#define KEYMAP_H

#include <types.h>
#include <uapi/keys.h>

/* Keys from here on are not characters in any layout. */
#define KEYMAP_KEYS (KEY_102ND + 1)

/* An accent that waits for the letter that it belongs to. */
#define DEAD(c)             ((u16)((c) | 0x8000))
#define KEYMAP_IS_DEAD(c)   ((c) & 0x8000)
#define KEYMAP_CHARACTER(c) ((c) & 0x7FFF)

/* Characters of Unicode for each key, or 0. A letter that is missing in `shifted` is the
 * capital one of `plain`. */
struct keymap {
    const char *name;
    u16 plain[KEYMAP_KEYS], shifted[KEYMAP_KEYS];
    u16 altgr[KEYMAP_KEYS];
    bool has_altgr;             /* without it, the right Alt key is like the left one */
};

/* The layout with this name, or NULL. */
const struct keymap *keymap_find(const char *name);

/* The letter with the accent, or 0 if there is none. */
u32 keymap_compose(u32 accent, u32 letter);

#endif /* KEYMAP_H */
