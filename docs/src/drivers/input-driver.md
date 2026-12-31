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

Status: implemented in `src/kernel/tty/`. A `struct tty` is one terminal, and its driver is what is at the other end: `console_tty.c` for the console. `ldisc.c` is the line discipline. It processes input when it arrives and not when it is read, so echo, line editing and signal characters also work while a program is busy.

| Flag | Effect |
|---|---|
| `ISTRIP` | Input is cut to 7 bits |
| `INLCR`, `IGNCR`, `ICRNL` | Newline becomes carriage return, carriage return is dropped, carriage return becomes newline |
| `IXON`, `IXANY` | `VSTOP` (`^S`) holds output back and `VSTART` (`^Q`) lets it go on; with `IXANY` any character does |
| `IMAXBEL` | A character that does not fit on the line rings the bell |
| `IUTF8` | `VERASE` erases a whole UTF-8 character |
| `OPOST` | Without it, output is not changed and the other output flags have no effect |
| `ONLCR`, `OCRNL`, `ONOCR`, `ONLRET` | Mapping of newlines and carriage returns in output |
| `TAB3` | Tabs are printed as spaces |
| `ICANON` | A read returns one line. `VEOF` ends a line without a newline, and on an empty line it is end of file. `VEOL` and `VEOL2` end a line as well |
| `IEXTEN` | `VWERASE` (`^W`), `VREPRINT` (`^R`), `VLNEXT` (`^V`) and `VEOL2` work |
| `ISIG` | `VINTR`, `VQUIT` and `VSUSP` signal the foreground process group. They are not data, and they discard unread input |
| `NOFLSH` | They do not discard it |
| `ECHO`, `ECHONL` | Input is echoed; a newline is echoed also without `ECHO` |
| `ECHOE`, `ECHOK`, `ECHOKE` | `VERASE` and `VKILL` remove the characters from the screen |
| `ECHOCTL` | Control characters are echoed as `^X` |
| `TOSTOP` | Output from the background stops the program with `SIGTTOU` |

The other flags are stored and reported. The ones about breaks, parity and speed describe a serial line, which no terminal here has. A control character of `_POSIX_VDISABLE` (0) is switched off.

A terminal starts with the settings that programs expect: canonical mode, echo, signal characters, and newline mapping both ways. A line is at most 4096 bytes. When the mode changes, unread input stays: bytes that were typed ahead in raw mode are edited and mapped when canonical mode starts.

Without `ICANON`, `c_cc[VMIN]` and `c_cc[VTIME]` (in tenths of a second) decide when a read returns:

| `VMIN` | `VTIME` | The read returns |
|---|---|---|
| > 0 | 0 | when `VMIN` bytes have arrived |
| > 0 | > 0 | the same, or when `VTIME` passes after a byte with no other one |
| 0 | > 0 | at the first byte, or with 0 after `VTIME` |
| 0 | 0 | at once, with 0 if there is no input |

With `O_NONBLOCK`, a read that would wait returns `EAGAIN`. `poll(2)` reports the terminal as readable when a read would return without waiting.

| `ioctl` | libc | Effect |
|---|---|---|
| `TCGETS`, `TCSETS`, `TCSETSW`, `TCSETSF` | `tcgetattr`, `tcsetattr` | Read and change the settings |
| `TIOCGWINSZ`, `TIOCSWINSZ` | | The size in characters. A change sends `SIGWINCH` to the foreground group |
| `TCFLSH` | `tcflush` | Discard unread input |
| `TCXONC` | `tcflow` | Stop and start output |
| `FIONREAD` | | How much can be read |
| `TIOCGPGRP`, `TIOCSPGRP` | `tcgetpgrp`, `tcsetpgrp` | The foreground process group |
| `TIOCGSID`, `TIOCSCTTY`, `TIOCNOTTY` | `tcgetsid` | The session; see [signals.md](../ipc/signals.md) |
| `TIOCSTI` | | Type one byte. The runtime tests use it as their keyboard. Only for the terminal's own session, and for root |

A program outside the foreground process group is stopped when it reads the terminal or changes its settings. See [ipc/signals.md](../ipc/signals.md), "TTY job control".

The settings belong to the terminal, and the kernel does not restore them when a program exits. The shell does, after every program.

## Pseudo-Terminals

Status: implemented in `src/kernel/tty/pty.c`. A pseudo-terminal is a terminal whose other end is a program, such as a terminal emulator. Opening `/dev/ptmx` creates a pair and returns its **master**. The **slave** is a normal terminal at `/dev/pts/N`, which exists until the master is closed. What is written to the master arrives at the slave as if it had been typed, and the master reads what a screen would show: output after `OPOST`, and echo.

| `ioctl` on the master | libc | Effect |
|---|---|---|
| `TIOCGPTN` | `ptsname`, `ptsname_r` | The number N |
| `TIOCSPTLCK`, `TIOCGPTLCK` | `unlockpt` | The slave starts locked, and opening its name fails with `EIO` |
| `TIOCGPTPEER` | | Open the slave with the given flags, also while it is locked |

All others work on the terminal, so the master can also set its size and settings. `openpty`, `forkpty` and `login_tty` in `<pty.h>` do the usual steps in one call.

- Each direction holds 4096 bytes. A write waits when they are full, or fails with `EAGAIN`.
- When the last slave is closed, the master can read what is left and then gets `EIO`. A slave can be opened again.
- When the master is closed, the slave hangs up: `SIGHUP` goes to the foreground group and the session leader, reads return end of file, and everything else fails with `EIO`.
- There are at most 64 pairs. Packet mode (`TIOCPKT`) does not exist.

`/dev/tty` opens the controlling terminal of the caller, and `/dev/console` the console.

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
