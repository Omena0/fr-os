/*
 * input.h - keyboards and pointers.
 *
 * A driver says which keys go down and up, and how the pointer moves. What that means is
 * the same for all devices: input/keyboard.c makes characters of keys, and repeats them,
 * and input/pointer.c keeps the place of the pointer. Several devices of a kind work as
 * one. docs/src/drivers/input-driver.md describes it.
 *
 * All of this can be called from interrupt handlers.
 */
#ifndef INPUT_H
#define INPUT_H

#include <list.h>
#include <types.h>
#include <uapi/keys.h>
#include <uapi/mouse.h>

/* ------------------------------------------------------------ for drivers -- */

#define LED_NUM_LOCK    (1u << 0)
#define LED_CAPS_LOCK   (1u << 1)
#define LED_SCROLL_LOCK (1u << 2)

struct keyboard {
    const char *name;
    /* Show these LED_*. Called with interrupts off, and must not wait for the device. */
    void (*set_leds)(struct keyboard *keyboard, unsigned leds);
    struct list_head list;
};

void keyboard_register(struct keyboard *keyboard);
/* Releases all keys, as nobody else would any more. */
void keyboard_unregister(struct keyboard *keyboard);

/* A key goes down or up. Saying the same again changes nothing, so a keyboard that
 * repeats keys by itself may do so. */
void keyboard_key(unsigned key, bool down);

#define BUTTON_LEFT     (1u << 0)
#define BUTTON_RIGHT    (1u << 1)
#define BUTTON_MIDDLE   (1u << 2)

void pointer_register(const char *name);
void pointer_unregister(void);

/* Move by pixels, with y down, and the wheel by steps, up being positive. */
void pointer_move(s32 dx, s32 dy, s32 wheel, unsigned buttons);
/* Go to a place, where `max_x` and `max_y` are the right and the lower edge. */
void pointer_place(u32 x, u32 y, u32 max_x, u32 max_y, s32 wheel, unsigned buttons);

/* ------------------------------------------------------- for everyone else -- */

/* `typed` gets the characters, in UTF-8, with interrupts off. */
void keyboard_init(void (*typed)(char c));

/* Which of the keys below 64 are down, each as a bit. */
u64 keyboard_state(void);

/* How keys repeat: bits 5 and 6 are the delay, in units of 250 ms and from 1, and bits 0 to
 * 4 the time between two, as in a PS/2 keyboard. */
u8 keyboard_repeat(void);
void keyboard_set_repeat(u8 value);

/* How large the screen is in pixels, or 0 for one with text. */
void pointer_set_area(u32 width, u32 height);
void pointer_get(struct mouse_state *out);

#endif /* INPUT_H */
