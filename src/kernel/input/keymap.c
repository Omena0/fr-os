/*
 * keymap.c - keyboard layouts, and letters with accents. See keymap.h.
 */
#include "keymap.h"
#include <kstring.h>

#define LETTERS \
    [KEY_Q] = 'q', [KEY_W] = 'w', [KEY_E] = 'e', [KEY_R] = 'r', [KEY_T] = 't', \
    [KEY_Y] = 'y', [KEY_U] = 'u', [KEY_I] = 'i', [KEY_O] = 'o', [KEY_P] = 'p', \
    [KEY_A] = 'a', [KEY_S] = 's', [KEY_D] = 'd', [KEY_F] = 'f', [KEY_G] = 'g', \
    [KEY_H] = 'h', [KEY_J] = 'j', [KEY_K] = 'k', [KEY_L] = 'l', [KEY_Z] = 'z', \
    [KEY_X] = 'x', [KEY_C] = 'c', [KEY_V] = 'v', [KEY_B] = 'b', [KEY_N] = 'n', \
    [KEY_M] = 'm'

#define DIGITS \
    [KEY_1] = '1', [KEY_2] = '2', [KEY_3] = '3', [KEY_4] = '4', [KEY_5] = '5', \
    [KEY_6] = '6', [KEY_7] = '7', [KEY_8] = '8', [KEY_9] = '9', [KEY_0] = '0'

#define CONTROLS \
    [KEY_ESC] = 0x1B, [KEY_BACKSPACE] = '\b', [KEY_TAB] = '\t', [KEY_ENTER] = '\n', \
    [KEY_SPACE] = ' '

static const struct keymap keymaps[] = {
    {
        .name = "us",
        .plain = {
            LETTERS, DIGITS, CONTROLS,
            [KEY_MINUS] = '-', [KEY_EQUAL] = '=', [KEY_LEFTBRACE] = '[',
            [KEY_RIGHTBRACE] = ']', [KEY_SEMICOLON] = ';', [KEY_APOSTROPHE] = '\'',
            [KEY_GRAVE] = '`', [KEY_BACKSLASH] = '\\', [KEY_COMMA] = ',', [KEY_DOT] = '.',
            [KEY_SLASH] = '/', [KEY_102ND] = '<',
        },
        .shifted = {
            [KEY_1] = '!', [KEY_2] = '@', [KEY_3] = '#', [KEY_4] = '$', [KEY_5] = '%',
            [KEY_6] = '^', [KEY_7] = '&', [KEY_8] = '*', [KEY_9] = '(', [KEY_0] = ')',
            [KEY_MINUS] = '_', [KEY_EQUAL] = '+', [KEY_LEFTBRACE] = '{',
            [KEY_RIGHTBRACE] = '}', [KEY_SEMICOLON] = ':', [KEY_APOSTROPHE] = '"',
            [KEY_GRAVE] = '~', [KEY_BACKSLASH] = '|', [KEY_COMMA] = '<', [KEY_DOT] = '>',
            [KEY_SLASH] = '?', [KEY_102ND] = '>',
        },
    },
    {
        .name = "fi",
        .has_altgr = true,
        .plain = {
            LETTERS, DIGITS, CONTROLS,
            [KEY_MINUS] = '+', [KEY_EQUAL] = DEAD(0xB4) /* ´ */,
            [KEY_LEFTBRACE] = 0xE5 /* å */, [KEY_RIGHTBRACE] = DEAD(0xA8) /* ¨ */,
            [KEY_SEMICOLON] = 0xF6 /* ö */, [KEY_APOSTROPHE] = 0xE4 /* ä */,
            [KEY_GRAVE] = 0xA7 /* § */, [KEY_BACKSLASH] = '\'', [KEY_COMMA] = ',',
            [KEY_DOT] = '.', [KEY_SLASH] = '-', [KEY_102ND] = '<',
        },
        .shifted = {
            [KEY_1] = '!', [KEY_2] = '"', [KEY_3] = '#', [KEY_4] = 0xA4 /* ¤ */,
            [KEY_5] = '%', [KEY_6] = '&', [KEY_7] = '/', [KEY_8] = '(', [KEY_9] = ')',
            [KEY_0] = '=', [KEY_MINUS] = '?', [KEY_EQUAL] = DEAD('`'),
            [KEY_LEFTBRACE] = 0xC5 /* Å */, [KEY_RIGHTBRACE] = DEAD('^'),
            [KEY_SEMICOLON] = 0xD6 /* Ö */, [KEY_APOSTROPHE] = 0xC4 /* Ä */,
            [KEY_GRAVE] = 0xBD /* ½ */, [KEY_BACKSLASH] = '*', [KEY_COMMA] = ';',
            [KEY_DOT] = ':', [KEY_SLASH] = '_', [KEY_102ND] = '>',
        },
        .altgr = {
            [KEY_2] = '@', [KEY_3] = 0xA3 /* £ */, [KEY_4] = '$', [KEY_5] = 0x20AC /* € */,
            [KEY_7] = '{', [KEY_8] = '[', [KEY_9] = ']', [KEY_0] = '}', [KEY_MINUS] = '\\',
            [KEY_E] = 0x20AC, [KEY_M] = 0xB5 /* µ */, [KEY_RIGHTBRACE] = DEAD('~'),
            [KEY_102ND] = '|',
            /* Not on real keyboards: what a shell needs often, without a dead key. */
            [KEY_LEFTBRACE] = '~', [KEY_BACKSLASH] = '`', [KEY_EQUAL] = '|',
        },
    },
};

const struct keymap *keymap_find(const char *name)
{
    for (size_t i = 0; i < ARRAY_SIZE(keymaps); i++)
        if (!strcmp(keymaps[i].name, name))
            return &keymaps[i];
    return NULL;
}

/* The characters of Latin-1, and of each the letter without its accent. */
static const struct {
    u16 accent;
    const char *letters;
    u16 composed[13];
} accents[] = {
    { '`', "AEIOUaeiou",
      { 0xC0, 0xC8, 0xCC, 0xD2, 0xD9, 0xE0, 0xE8, 0xEC, 0xF2, 0xF9 } },
    { 0xB4, "AEIOUYaeiouy",
      { 0xC1, 0xC9, 0xCD, 0xD3, 0xDA, 0xDD, 0xE1, 0xE9, 0xED, 0xF3, 0xFA, 0xFD } },
    { '^', "AEIOUaeiou",
      { 0xC2, 0xCA, 0xCE, 0xD4, 0xDB, 0xE2, 0xEA, 0xEE, 0xF4, 0xFB } },
    { '~', "ANOano", { 0xC3, 0xD1, 0xD5, 0xE3, 0xF1, 0xF5 } },
    { 0xA8, "AEIOUaeiouy",
      { 0xC4, 0xCB, 0xCF, 0xD6, 0xDC, 0xE4, 0xEB, 0xEF, 0xF6, 0xFC, 0xFF } },
};

u32 keymap_compose(u32 accent, u32 letter)
{
    for (size_t i = 0; i < ARRAY_SIZE(accents); i++)
        if (accents[i].accent == accent)
            for (size_t j = 0; accents[i].letters[j]; j++)
                if ((u32)accents[i].letters[j] == letter)
                    return accents[i].composed[j];
    return 0;
}
