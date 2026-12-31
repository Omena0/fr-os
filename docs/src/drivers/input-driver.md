# Input Driver

## Overview

The input driver handles keyboard and mouse (pointer) input from hardware devices, normalizes events into a device-independent format, and delivers them to the GUI and application processes via event queues.

## Supported Input Sources

| Device | Interface | QEMU Device |
|---|---|---|
| Keyboard | PS/2 (I/O ports 0x60/0x64) | `ps2` (default) |
| Mouse | PS/2 (I/O port 0x60) | `ps2` (default) |
| USB keyboard | USB HID (via future USB stack) | `usb-kbd` (planned) |
| USB mouse | USB HID | `usb-mouse` (planned) |

In QEMU, PS/2 keyboard and mouse are available by default with no additional arguments.

## Kernel-Side Input Core

The kernel handles the PS/2 interrupt (IRQ 1 for keyboard, IRQ 12 for mouse):

**Keyboard ISR** (IRQ 1):

1. Read scancode from I/O port 0x60.
2. Handle multi-byte scancode sequences (e.g., extended scancodes with 0xE0 prefix).
3. Translate scancode to a logical key code (using a built-in scancode→keycode table).
4. Write a `struct input_event` to the kernel input event ring buffer.
5. EOI to LAPIC.
6. Increment `irq_count` in the shared region to wake the userspace input driver.

**Mouse ISR** (IRQ 12):

1. Read 3 bytes from I/O port 0x60 (button state + X delta + Y delta).
2. Write a `struct input_event` of type `INPUT_EV_MOUSE_REL` to the ring buffer.
3. EOI.

## Input Event Format

```c
#define INPUT_EV_KEY        1   // keyboard key press/release
#define INPUT_EV_MOUSE_REL  2   // relative mouse movement
#define INPUT_EV_MOUSE_BTN  3   // mouse button press/release

struct input_event {
    uint32_t type;
    uint64_t timestamp_ns;
    union {
        struct { uint16_t keycode; uint8_t state; } key;      // state: 0=up, 1=down
        struct { int16_t dx, dy; int8_t dz; } mouse_rel;     // relative movement
        struct { uint8_t button; uint8_t state; } mouse_btn;
    };
};
```

## Terminal Input Modes

Status: implemented in `src/kernel/console/tty.c` for the console. Keyboard and COM1 bytes go into one input ring, and `read(2)` on the terminal processes them as its termios say (`TCGETS`, `TCSETS`, `TCSETSW`, `TCSETSF`). Unlisted flags are stored and reported, but have no effect.

| Flag | Effect |
|---|---|
| `ICANON` | A read returns one line. `VERASE` and `VKILL` edit it, `VEOF` ends it, and on an empty line `VEOF` is end of file |
| `ICRNL` | Carriage return becomes newline, in both modes |
| `ISIG` | `VINTR`, `VQUIT` and `VSUSP` signal the foreground process group as soon as they are typed. They are not data, and they discard unread input |
| `ECHO`, `ECHOE`, `ECHOK` | Input is echoed when it is read, not when it is typed |

Without `ICANON`, `c_cc[VMIN]` and `c_cc[VTIME]` (in tenths of a second) decide when a read returns:

| `VMIN` | `VTIME` | The read returns |
|---|---|---|
| > 0 | 0 | when `VMIN` bytes have arrived |
| > 0 | > 0 | the same, or when `VTIME` passes after a byte with no other one |
| 0 | > 0 | at the first byte, or with 0 after `VTIME` |
| 0 | 0 | at once, with 0 if there is no input |

With `O_NONBLOCK`, a read that would wait returns `EAGAIN`. `poll(2)` reports the terminal as readable when a read would return without waiting.

`TIOCSTI` puts one byte into the input ring, as if it had been typed. The runtime tests use it as their keyboard.

A program outside the foreground process group is stopped when it reads the terminal or changes its settings. See [ipc/signals.md](../ipc/signals.md), "TTY job control".

There is one set of attributes for the whole console, and the kernel does not restore them when a program exits. The shell does, after every program.

## Userspace Input Driver

The userspace input driver process (`/usr/lib/drivers/input_drv`):

1. Receives the shared region fd from `DRIVER_INIT`.
2. Maps the shared region. Enters the event loop.
3. On `irq_count` increment: drains the kernel input event ring buffer.
4. Translates keycodes to Unicode codepoints (using the active keyboard layout table).
5. Dispatches events to the GUI event queue (via a Unix domain socket or shared memory to the display server).

## Keyboard Layout

Layout tables are loaded from `/usr/share/keymaps/<layout>.map` at driver startup. The default layout is US-QWERTY. The driver supports modifier key tracking (Shift, Ctrl, Alt, AltGr, CapsLock, NumLock) to produce the correct Unicode output.

## Event Queue to Applications

The GUI/display server distributes input events to the focused window's owning process via its input event fd (a Unix domain socket or an eventfd). Applications call `epoll_wait` on this fd to receive input events without polling.

## Related Documents

- [overview.md](overview.md)
- [hybrid-architecture.md](hybrid-architecture.md)
- [kernel/interrupt-handling.md](../kernel/interrupt-handling.md)
- [userspace/gui-architecture.md](../userspace/gui-architecture.md)
