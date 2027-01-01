/*
 * ps2.c - keyboard and mouse on the PS/2 controller, an 8042 or what acts as one. Laptops
 * have their own keyboard on it until today.
 *
 * Both devices share one register for what they send; a bit in the status says whose byte it
 * is. They also share the one for commands, whose answers come back among the other bytes.
 */
#include <input.h>
#include <io.h>
#include <irq.h>
#include <klog.h>
#include <module.h>
#include <spinlock.h>
#include <types.h>
#include <uapi/errno.h>
#include <wait.h>

MODULE_DESCRIPTION("PS/2 keyboard and mouse");

KLOG_SUBSYSTEM("ps2");

#define PORT_DATA           0x60
#define PORT_STATUS         0x64
#define   STATUS_HAS_DATA     0x01
#define   STATUS_BUSY         0x02      /* it has not taken the last byte yet */
#define   STATUS_FROM_MOUSE   0x20
#define PORT_COMMAND        0x64

enum controller_command {
    READ_CONFIG = 0x20, WRITE_CONFIG = 0x60,
    DISABLE_MOUSE = 0xA7, ENABLE_MOUSE = 0xA8,
    DISABLE_KEYBOARD = 0xAD, ENABLE_KEYBOARD = 0xAE,
    TO_MOUSE = 0xD4,
};

#define CONFIG_KEYBOARD_IRQ 0x01
#define CONFIG_MOUSE_IRQ    0x02
#define CONFIG_KEYBOARD_OFF 0x10
#define CONFIG_MOUSE_OFF    0x20
#define CONFIG_TRANSLATE    0x40        /* keys have the codes of set 1 */

enum device_command {
    KEYBOARD_SET_LEDS = 0xED,
    MOUSE_SET_RATE = 0xF3,
    DEVICE_GET_ID = 0xF2,
    DEVICE_START = 0xF4,
    DEVICE_DEFAULTS = 0xF6,
};

#define ANSWER_OK           0xFA
#define ANSWER_AGAIN        0xFE

/* A device needs up to 20 ms for an answer. */
#define TIMEOUT_US          25000
/* More than it can hold. A loop over a device needs a limit, or a missing one hangs us. */
#define MAX_BYTES           64

static spinlock_t lock = SPINLOCK_INIT;

/* ---------------------------------------------------------- controller ----- */

static bool has_data(void *arg)
{
    (void)arg;
    return inb(PORT_STATUS) & STATUS_HAS_DATA;
}

static bool is_ready(void *arg)
{
    (void)arg;
    return !(inb(PORT_STATUS) & STATUS_BUSY);
}

static bool write_port(u16 port, u8 value)
{
    if (!wait_poll(is_ready, NULL, TIMEOUT_US))
        return false;
    outb(port, value);
    return true;
}

/* A byte, or -1 if none comes. */
static int read_data(void)
{
    return wait_poll(has_data, NULL, TIMEOUT_US) ? inb(PORT_DATA) : -1;
}

static void forget_data(void)
{
    for (unsigned i = 0; i < MAX_BYTES && has_data(NULL); i++) {
        (void)inb(PORT_DATA);
        io_wait();
    }
}

/* Send a byte to a device. Only before its interrupt is on, as this takes the answer. */
static bool send(bool to_mouse, u8 byte)
{
    if (to_mouse && !write_port(PORT_COMMAND, TO_MOUSE))
        return false;
    return write_port(PORT_DATA, byte) && read_data() == ANSWER_OK;
}

static bool write_config(u8 config)
{
    return write_port(PORT_COMMAND, WRITE_CONFIG) && write_port(PORT_DATA, config);
}

/* ------------------------------------------------------------ keyboard ----- */

static struct {
    bool extended;              /* the last byte was 0xE0 */
    unsigned skip;              /* bytes of the Pause key to ignore */
    u8 leds;
    bool leds_follow;           /* when the keyboard has taken KEYBOARD_SET_LEDS */
} keyboard;

/* The keys that an 0xE0 comes before. */
static const u8 extended_keys[0x60] = {
    [0x1C] = KEY_KPENTER, [0x1D] = KEY_RIGHTCTRL, [0x20] = KEY_MUTE,
    [0x2E] = KEY_VOLUMEDOWN, [0x30] = KEY_VOLUMEUP, [0x35] = KEY_KPSLASH,
    [0x37] = KEY_SYSRQ, [0x38] = KEY_RIGHTALT, [0x47] = KEY_HOME, [0x48] = KEY_UP,
    [0x49] = KEY_PAGEUP, [0x4B] = KEY_LEFT, [0x4D] = KEY_RIGHT, [0x4F] = KEY_END,
    [0x50] = KEY_DOWN, [0x51] = KEY_PAGEDOWN, [0x52] = KEY_INSERT, [0x53] = KEY_DELETE,
    [0x5B] = KEY_LEFTMETA, [0x5C] = KEY_RIGHTMETA, [0x5D] = KEY_MENU,
};

static void keyboard_byte(u8 byte)
{
    unsigned code = byte & 0x7F;

    if (keyboard.skip) {
        if (!--keyboard.skip) {
            keyboard_key(KEY_PAUSE, true);
            keyboard_key(KEY_PAUSE, false);
        }
        return;
    }
    switch (byte) {
    case 0xE0:
        keyboard.extended = true;
        return;
    case 0xE1:                  /* and five more, and the key is never released */
        keyboard.skip = 5;
        return;
    case ANSWER_OK:
        if (keyboard.leds_follow) {
            keyboard.leds_follow = false;
            write_port(PORT_DATA, keyboard.leds);
        }
        return;
    case ANSWER_AGAIN:
    case 0x00: case 0xFF:       /* too many keys at once */
        keyboard.leds_follow = false;
        return;
    }
    if (keyboard.extended)
        code = code < ARRAY_SIZE(extended_keys) ? extended_keys[code] : 0;
    else if (code > KEY_F12)    /* up to there they are the same */
        code = 0;
    keyboard.extended = false;
    keyboard_key(code, !(byte & 0x80));
}

/* The answers come as interrupts. */
static void set_leds(struct keyboard *k, unsigned leds)
{
    (void)k;
    keyboard.leds = (u8)((leds & LED_SCROLL_LOCK ? 1 : 0) | (leds & LED_NUM_LOCK ? 2 : 0) |
                         (leds & LED_CAPS_LOCK ? 4 : 0));
    keyboard.leds_follow = write_port(PORT_DATA, KEYBOARD_SET_LEDS);
}

static struct keyboard ps2_keyboard = { .name = "PS/2 keyboard", .set_leds = set_leds };

/* --------------------------------------------------------------- mouse ----- */

#define MOUSE_ALWAYS    0x08            /* in the first byte of a packet */
#define MOUSE_X_SIGN    0x10
#define MOUSE_Y_SIGN    0x20
#define MOUSE_OVERFLOW  0xC0
#define MOUSE_HAS_WHEEL 3               /* its id */

static struct {
    u8 packet[4];
    unsigned length, size;
} mouse;

static void mouse_byte(u8 byte)
{
    const u8 *p = mouse.packet;
    s32 dx, dy;

    /* If a byte was lost, wait for one that can be the first. */
    if (!mouse.length && !(byte & MOUSE_ALWAYS))
        return;
    mouse.packet[mouse.length++] = byte;
    if (mouse.length < mouse.size)
        return;
    mouse.length = 0;
    dx = p[1] - (p[0] & MOUSE_X_SIGN ? 256 : 0);
    dy = p[2] - (p[0] & MOUSE_Y_SIGN ? 256 : 0);
    if (p[0] & MOUSE_OVERFLOW)
        dx = dy = 0;
    /* Its buttons are in the order of BUTTON_*, and its y goes up. */
    pointer_move(dx, -dy, mouse.size == 4 ? -(s8)p[3] : 0, p[0] & 7);
}

static bool mouse_start(void)
{
    /* These rates, one after the other, make a mouse with a wheel tell about it. */
    static const u8 rates[] = { 200, 100, 80 };

    if (!send(true, DEVICE_DEFAULTS))
        return false;
    for (size_t i = 0; i < ARRAY_SIZE(rates); i++)
        if (!send(true, MOUSE_SET_RATE) || !send(true, rates[i]))
            return false;
    mouse.size = send(true, DEVICE_GET_ID) && read_data() == MOUSE_HAS_WHEEL ? 4 : 3;
    mouse.length = 0;
    return send(true, DEVICE_START);
}

/* -------------------------------------------------------------- driver ----- */

/* For both lines: a byte of one device can come with the interrupt of the other. */
static void ps2_irq(void *arg)
{
    u64 flags = spinlock_irqsave(&lock);

    (void)arg;
    for (unsigned i = 0; i < MAX_BYTES; i++) {
        u8 status = inb(PORT_STATUS), byte;

        if (!(status & STATUS_HAS_DATA))
            break;
        byte = inb(PORT_DATA);
        if (status & STATUS_FROM_MOUSE)
            mouse_byte(byte);
        else
            keyboard_byte(byte);
    }
    spinlock_unlock_irqrestore(&lock, flags);
}

static bool has_mouse;

static void controller_off(void)
{
    write_port(PORT_COMMAND, DISABLE_KEYBOARD);
    write_port(PORT_COMMAND, DISABLE_MOUSE);
    forget_data();
}

static int ps2_init(void)
{
    int config;

    if (inb(PORT_STATUS) == 0xFF)
        return -ENODEV;
    controller_off();
    if (!write_port(PORT_COMMAND, READ_CONFIG) || (config = read_data()) < 0)
        return -ENODEV;
    config &= ~(CONFIG_KEYBOARD_IRQ | CONFIG_MOUSE_IRQ);
    if (!write_config((u8)(config | CONFIG_TRANSLATE)))
        return -ENODEV;

    /* One at a time, as the other could talk in between. */
    write_port(PORT_COMMAND, ENABLE_MOUSE);
    has_mouse = mouse_start();
    write_port(PORT_COMMAND, DISABLE_MOUSE);
    forget_data();
    write_port(PORT_COMMAND, ENABLE_KEYBOARD);
    if (!send(false, DEVICE_START)) {
        klog(KLOG_INFO, "no keyboard");
        if (!has_mouse) {
            controller_off();
            return -ENODEV;
        }
    }
    config |= CONFIG_TRANSLATE | CONFIG_KEYBOARD_IRQ | (has_mouse ? CONFIG_MOUSE_IRQ : 0);
    config &= ~(CONFIG_KEYBOARD_OFF | (has_mouse ? CONFIG_MOUSE_OFF : 0));
    if (has_mouse)
        write_port(PORT_COMMAND, ENABLE_MOUSE);
    write_config((u8)config);

    irq_request(IRQ_LINE_KEYBOARD, IRQ_EDGE, ps2_irq, &keyboard, "ps2");
    if (has_mouse) {
        irq_request(IRQ_LINE_MOUSE, IRQ_EDGE, ps2_irq, &mouse, "ps2");
        pointer_register("PS/2 mouse");
    }
    keyboard_register(&ps2_keyboard);
    /* A byte from before the interrupts were on would keep all others from coming. */
    ps2_irq(NULL);
    return 0;
}

static void ps2_exit(void)
{
    keyboard_unregister(&ps2_keyboard);
    irq_free(IRQ_LINE_KEYBOARD, &keyboard);
    if (has_mouse) {
        irq_free(IRQ_LINE_MOUSE, &mouse);
        pointer_unregister();
    }
    controller_off();
}

module_init(ps2_init);
module_exit(ps2_exit);
