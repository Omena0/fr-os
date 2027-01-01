/*
 * keyboard.c - from keys to what a terminal gets. See input.h.
 *
 * Characters come from a keymap. Other keys become the sequences that xterm sends, so that
 * a program does not have to know whether it runs on the screen or on a serial line.
 */
#include "keymap.h"
#include <export.h>
#include <input.h>
#include <klog.h>
#include <ktime.h>
#include <module.h>
#include <spinlock.h>
#include <timer.h>
#include <uapi/errno.h>
#include <utf8.h>

KLOG_SUBSYSTEM("keyboard");

#if defined(KBD_LAYOUT_FI)
#define DEFAULT_LAYOUT "fi"
#elif defined(KBD_LAYOUT_US)
#define DEFAULT_LAYOUT "us"
#else
#error "KBD_LAYOUT has to be us or fi, see src/config.mk"
#endif

static char layout[8] = DEFAULT_LAYOUT;
MODULE_PARAM(layout, "what is printed on the keys: us or fi");

/* A delay of 250 ms, and then 13 in a second. */
#define DEFAULT_REPEAT 0x05

static struct {
    spinlock_t lock;            /* for all of this. Taken under the lock of the timers */
    struct list_head keyboards;
    const struct keymap *map;
    void (*typed)(char c);
    u64 down[KEY_COUNT / 64];
    unsigned leds;              /* and so the locks */
    u32 accent;                 /* a dead key that waits for a letter, or 0 */
    unsigned repeating;         /* the key that went down last, or 0 */
    u8 repeat;
    struct timer timer;
} keys = {
    .lock = SPINLOCK_INIT,
    .keyboards = LIST_HEAD_INIT(keys.keyboards),
    .leds = LED_NUM_LOCK,
    .repeat = DEFAULT_REPEAT,
};

static bool is_down(unsigned key)
{
    return keys.down[key / 64] >> (key % 64) & 1;
}

/* ------------------------------------------------------------- modifiers --- */

static bool shift(void)
{
    return is_down(KEY_LEFTSHIFT) || is_down(KEY_RIGHTSHIFT);
}

static bool ctrl(void)
{
    return is_down(KEY_LEFTCTRL) || is_down(KEY_RIGHTCTRL);
}

static bool altgr(void)
{
    return keys.map->has_altgr && is_down(KEY_RIGHTALT);
}

static bool alt(void)
{
    return is_down(KEY_LEFTALT) || (!keys.map->has_altgr && is_down(KEY_RIGHTALT));
}

static void show_leds(void)
{
    struct keyboard *keyboard;

    list_for_each_entry(keyboard, &keys.keyboards, list)
        keyboard->set_leds(keyboard, keys.leds);
}

/* Keys that do something by themselves. They do not repeat. */
static bool is_modifier(unsigned key)
{
    switch (key) {
    case KEY_LEFTSHIFT: case KEY_RIGHTSHIFT: case KEY_LEFTCTRL: case KEY_RIGHTCTRL:
    case KEY_LEFTALT: case KEY_RIGHTALT: case KEY_LEFTMETA: case KEY_RIGHTMETA:
    case KEY_CAPSLOCK: case KEY_NUMLOCK: case KEY_SCROLLLOCK:
        return true;
    default:
        return false;
    }
}

static unsigned lock_of(unsigned key)
{
    return key == KEY_CAPSLOCK ? LED_CAPS_LOCK : key == KEY_NUMLOCK ? LED_NUM_LOCK
           : key == KEY_SCROLLLOCK ? LED_SCROLL_LOCK : 0;
}

/* -------------------------------------------------------------- sequences -- */

static void send(const char *text)
{
    while (*text)
        keys.typed(*text++);
}

static void send_character(u32 c)
{
    u8 bytes[4];
    size_t n = utf8_encode(c, bytes);

    for (size_t i = 0; i < n; i++)
        keys.typed((char)bytes[i]);
}

static void send_number(unsigned n)
{
    if (n >= 10)
        send_number(n / 10);
    keys.typed((char)('0' + n % 10));
}

/* ESC [ A, or ESC [ 3 ~ for a key with a number. With Shift, Alt or Ctrl they get a second
 * number, and then the first ones need one too. */
static const struct {
    u8 key, number;
    char final;
} sequences[] = {
    { KEY_UP, 1, 'A' }, { KEY_DOWN, 1, 'B' }, { KEY_RIGHT, 1, 'C' }, { KEY_LEFT, 1, 'D' },
    { KEY_END, 1, 'F' }, { KEY_HOME, 1, 'H' },
    { KEY_INSERT, 2, '~' }, { KEY_DELETE, 3, '~' }, { KEY_PAGEUP, 5, '~' },
    { KEY_PAGEDOWN, 6, '~' },
    { KEY_F1, 1, 'P' }, { KEY_F2, 1, 'Q' }, { KEY_F3, 1, 'R' }, { KEY_F4, 1, 'S' },
    { KEY_F5, 15, '~' }, { KEY_F6, 17, '~' }, { KEY_F7, 18, '~' }, { KEY_F8, 19, '~' },
    { KEY_F9, 20, '~' }, { KEY_F10, 21, '~' }, { KEY_F11, 23, '~' }, { KEY_F12, 24, '~' },
};

static bool send_sequence(unsigned key)
{
    unsigned modifiers = (shift() ? 1 : 0) + (alt() ? 2 : 0) + (ctrl() ? 4 : 0);

    for (size_t i = 0; i < ARRAY_SIZE(sequences); i++) {
        if (sequences[i].key != key)
            continue;
        /* F1 to F4 are older than the others. */
        send(key >= KEY_F1 && key <= KEY_F4 && !modifiers ? "\033O" : "\033[");
        if (modifiers || sequences[i].number != 1)
            send_number(sequences[i].number);
        if (modifiers) {
            send(";");
            send_number(modifiers + 1);
        }
        keys.typed(sequences[i].final);
        return true;
    }
    return false;
}

/* ------------------------------------------------------------- characters -- */

/* The keys on the right are digits or move the cursor, and Shift changes which. */
static bool send_keypad(unsigned key)
{
    static const struct {
        u8 key;
        char digit;
        u8 other;
    } keypad[] = {
        { KEY_KP0, '0', KEY_INSERT }, { KEY_KP1, '1', KEY_END }, { KEY_KP2, '2', KEY_DOWN },
        { KEY_KP3, '3', KEY_PAGEDOWN }, { KEY_KP4, '4', KEY_LEFT }, { KEY_KP5, '5', 0 },
        { KEY_KP6, '6', KEY_RIGHT }, { KEY_KP7, '7', KEY_HOME }, { KEY_KP8, '8', KEY_UP },
        { KEY_KP9, '9', KEY_PAGEUP }, { KEY_KPDOT, '.', KEY_DELETE },
        { KEY_KPPLUS, '+', KEY_KPPLUS }, { KEY_KPMINUS, '-', KEY_KPMINUS },
        { KEY_KPASTERISK, '*', KEY_KPASTERISK }, { KEY_KPSLASH, '/', KEY_KPSLASH },
        { KEY_KPENTER, '\n', KEY_KPENTER },
    };

    for (size_t i = 0; i < ARRAY_SIZE(keypad); i++) {
        if (keypad[i].key != key)
            continue;
        if (keypad[i].other == key || (!!(keys.leds & LED_NUM_LOCK) != shift()))
            keys.typed(keypad[i].digit);
        else if (keypad[i].other)
            send_sequence(keypad[i].other);
        return true;
    }
    return false;
}

static bool is_letter(u32 c)
{
    return (c >= 'a' && c <= 'z') || (c >= 0xE0 && c <= 0xFE && c != 0xF7);
}

static u32 character(unsigned key)
{
    u32 plain, shifted;

    if (key >= KEYMAP_KEYS)
        return 0;
    plain = keys.map->plain[key];
    shifted = keys.map->shifted[key];
    if (altgr())
        return keys.map->altgr[key];
    if (is_letter(plain))
        return shift() != !!(keys.leds & LED_CAPS_LOCK) ? plain - 0x20 : plain;
    return shift() && shifted ? shifted : plain;
}

/* What Ctrl makes of a character, or 0 if that is nothing. */
static u32 control(u32 c)
{
    if (c == '\b')
        return 0x17;            /* ^W, which erases a word */
    if (c >= 'a' && c <= 'z')
        return c & 0x1F;
    return c > '@' && c <= '_' ? c & 0x1F : 0;
}

static void send_key(unsigned key)
{
    u32 c;

    if (send_sequence(key) || send_keypad(key))
        return;
    c = character(key);
    if (!c)
        return;
    if (KEYMAP_IS_DEAD(c) && !keys.accent) {
        keys.accent = KEYMAP_CHARACTER(c);
        return;
    }
    c = KEYMAP_CHARACTER(c);
    if (keys.accent) {
        u32 accent = keys.accent, composed = keymap_compose(accent, c);

        keys.accent = 0;
        /* With a space, or twice, it is the accent alone. */
        if (composed)
            c = composed;
        else
            send_character(accent);
        if (!composed && (c == ' ' || c == accent))
            return;
    }
    if (ctrl() && control(c))
        c = control(c);
    if (alt())
        keys.typed('\033');
    send_character(c);
}

/* ------------------------------------------------------------------ keys --- */

static u64 repeat_delay(void)
{
    return ((keys.repeat >> 5 & 3) + 1) * 250 * 1000000ull;
}

/* The formula of the PS/2 keyboard: from 30 in a second to 2. */
static u64 repeat_interval(void)
{
    return (u64)(8 + (keys.repeat & 7)) * (1u << (keys.repeat >> 3 & 3)) * 4170 * 1000;
}

static void repeat_key(struct timer *timer)
{
    u64 flags = spinlock_irqsave(&keys.lock);

    (void)timer;
    if (keys.repeating)
        send_key(keys.repeating);
    spinlock_unlock_irqrestore(&keys.lock, flags);
}

void keyboard_key(unsigned key, bool down)
{
    u64 flags, delay, interval;

    if (key == 0 || key >= KEY_COUNT)
        return;
    flags = spinlock_irqsave(&keys.lock);
    if (is_down(key) == down) {
        spinlock_unlock_irqrestore(&keys.lock, flags);
        return;
    }
    keys.down[key / 64] ^= 1ull << (key % 64);
    if (keys.repeating == key || (down && !is_modifier(key)))
        keys.repeating = down ? key : 0;
    if (down && lock_of(key)) {
        keys.leds ^= lock_of(key);
        show_leds();
    } else if (down && !is_modifier(key)) {
        send_key(key);
    }
    delay = repeat_delay();
    interval = repeat_interval();
    down = down && keys.repeating == key;
    spinlock_unlock_irqrestore(&keys.lock, flags);

    /* A timer that runs for nothing finds no key to repeat, and is replaced later. */
    if (down)
        timer_start(&keys.timer, ktime_mono_ns() + delay, interval, NULL);
    else if (!keys.repeating)
        timer_stop(&keys.timer, NULL);
}
EXPORT_SYMBOL(keyboard_key);

/* -------------------------------------------------------------- keyboards -- */

void keyboard_register(struct keyboard *keyboard)
{
    u64 flags = spinlock_irqsave(&keys.lock);

    list_add_tail(&keyboard->list, &keys.keyboards);
    keyboard->set_leds(keyboard, keys.leds);
    spinlock_unlock_irqrestore(&keys.lock, flags);
    klog(KLOG_INFO, "%s, with the layout %s", keyboard->name, keys.map->name);
}
EXPORT_SYMBOL(keyboard_register);

void keyboard_unregister(struct keyboard *keyboard)
{
    u64 flags = spinlock_irqsave(&keys.lock);

    list_del(&keyboard->list);
    spinlock_unlock_irqrestore(&keys.lock, flags);
    for (unsigned key = 1; key < KEY_COUNT; key++)
        keyboard_key(key, false);
}
EXPORT_SYMBOL(keyboard_unregister);

void keyboard_init(void (*typed)(char c))
{
    keys.typed = typed;
    keys.map = keymap_find(DEFAULT_LAYOUT);
    timer_init(&keys.timer, repeat_key);
}

/* The parameters are known now. */
static int keyboard_choose_layout(void)
{
    const struct keymap *map = keymap_find(layout);

    if (!map) {
        klog(KLOG_ERROR, "there is no layout '%s'", layout);
        return -EINVAL;
    }
    keys.map = map;
    return 0;
}

module_init(keyboard_choose_layout);

/* ------------------------------------------------------------- for others -- */

u64 keyboard_state(void)
{
    return keys.down[0];
}

u8 keyboard_repeat(void)
{
    return keys.repeat;
}

void keyboard_set_repeat(u8 value)
{
    keys.repeat = value & 0x7F;
}
