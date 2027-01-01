# Input Driver

## Overview

Drivers say which keys go down and up and how the pointer moves (`src/kernel/include/input.h`). What that means is the same for all devices, and in `src/kernel/input/`:

| File | |
|---|---|
| `keyboard.c` | Makes characters of keys and gives them to the console. Repeats keys that are held. Shift, Ctrl, Alt, AltGr and the locks, with their lights |
| `keymap.c` | What is printed on the keys: the layouts `us` and `fi`, and letters with accents |
| `pointer.c` | The place of the pointer, its buttons and the wheel |

Several devices of a kind work as one.

| Driver | Devices |
|---|---|
| `ps2` | Keyboard and mouse on the PS/2 controller. Laptops have their own keyboard on it. A [module](../kernel/module-system.md) that is always loaded, because such a controller cannot be found without trying |
| `usbhid` | Keyboards, mice and tablets on [USB](usb.md) |

`showkey` shows what the keyboard sends, and with `-m` also the mouse. `make input-smoke` presses keys and moves the mouse in QEMU.

## Keys

A key has the number of Linux (`KEY_*` in `uapi/keys.h`), which says where it is and not what is printed on it. A driver calls `keyboard_key(key, down)`.

- **Characters** come from the layout, in UTF-8. Ctrl makes control characters of `a` to `z` and of `[ \ ] ^ _`, and of Backspace `^W`. The left Alt key puts ESC before the character. A dead key waits for its letter; with a space it is the accent alone.
- **Other keys** send what xterm does, for example `ESC [ A` for the up arrow, and `ESC [ 1 ; 5 A` together with Ctrl.
- **The layout** is that of the host when the kernel is built (`KBD_LAYOUT`), and `keyboard.layout=us` or `fi` on the command line of the kernel changes it.
- **Repeating** starts after 250 ms, with 13 in a second. `kbd_typematic()` changes that.

Games that want to know which keys are held use `kbd_state()`.

## The Pointer

A mouse says how far it moves (`pointer_move()`), and a tablet where it is (`pointer_place()`). Programs read the place with `mouse_get()`, in pixels and in characters.

## Input Events

Not implemented. Programs will get each key and each movement as an event from a file, in this form:

```c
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

## Event Queue to Applications

The GUI/display server distributes input events to the focused window's owning process via its input event fd (a Unix domain socket or an eventfd). Applications call `epoll_wait` on this fd to receive input events without polling.

## Related Documents

- [overview.md](overview.md)
- [hybrid-architecture.md](hybrid-architecture.md)
- [kernel/interrupt-handling.md](../kernel/interrupt-handling.md)
- [userspace/gui-architecture.md](../userspace/gui-architecture.md)
