#!/usr/bin/env python3
"""Read the screen of the guest, with each graphics card.

usage: display_smoke.py [os.img]   (FS_IMAGE is the root filesystem)
"""
import os
import re
import shutil
import socket
import struct
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import boot_smoke as boot  # noqa: E402
from input_smoke import Monitor  # noqa: E402
from shell_smoke import PROMPT, Failure, Guest  # noqa: E402

TIMEOUT = 10
WIDTH, HEIGHT = 8, 16           # of a character
CRASH = "build/test-modules/test_crash.ko"
BLUE = (28, 44, 76)             # behind the triangle

RED_ON_BLUE, RGB = ((0xAA, 0, 0), (0, 0, 0xAA)), ((1, 2, 3), (0, 0, 0))


def sequences(columns):
    """What is written, and the rows that come out of it."""
    text = (
        "\x1b[2J\x1b[Hone\ntwo"
        "\x1b[5;10Hx\x1b[Ay\x1b[2Bz\x1b[5Dw"
        "\x1b[8;1Habcdef\x1b[8;3H\x1b[2P\x1b[8;2H\x1b[@"
        "\x1b[9;1Habcdef\x1b[9;3H\x1b[1K"
        "\x1b[10;1Habcdef\x1b[10;4H\x1b[K"
        "\x1b[12;1Ha\nb\nc\x1b[12;14r\x1b[14;1H\nd\x1b[r"
        f"\x1b[16;1H{'m' * columns}\x1b[17;3Hq"
        f"\x1b[18;1H{'n' * columns}p"
        "\x1b]0;title\x07\x1b(B\x1b[21;1H\x1b[>4;1mok\x1b[?25h"
        "\x1b[22;1H\x1b[31;44mR\x1b[0;38;2;1;2;3mT\x1b[0m\x1b[7;31;44mI\x1b[0m"
        "\x1b[23;1H\x1b[s\x1b[1;30Hfar\x1b[u\x1b[24;1H")
    rows = {1: "one" + " " * 26 + "far", 2: "two", 3: "", 4: " " * 10 + "y",
            5: " " * 9 + "x", 6: " " * 7 + "w" + " " * 3 + "z", 7: "", 8: "a bef",
            9: "   def", 10: "abc", 12: "b", 13: "c", 14: "d", 15: "", 16: "m" * columns,
            17: "  q", 18: "n" * columns, 19: "p", 20: "", 21: "ok", 22: "RTI", 23: "",
            24: PROMPT.strip()}
    return text, rows


def read_font():
    """The characters by their pixels."""
    with open(os.path.join(boot.ROOT, "src/kernel/drivers/font8x16.c"), encoding="utf-8") as f:
        rows = re.findall(r"^ *\{ (0x[^}]*) \}", f.read(), re.M)
    return {bytes(int(v, 16) for v in rows[code].split(",")): chr(code)
            for code in range(0x20, 0x7F)}


class Screen:
    """A picture of the screen, as text."""
    font = read_font()

    def __init__(self, path):
        with open(path, "rb") as f:
            kind, size, _, self.pixels = f.read().split(b"\n", 3)
        if kind != b"P6":
            raise Failure("QEMU made no picture")
        self.width, self.height = map(int, size.split())
        self.cells = {}

    def pixel(self, x, y):
        at = (y * self.width + x) * 3
        return tuple(self.pixels[at:at + 3])

    def cell(self, column, row):
        """The character and its colours. What is no character is \\0."""
        lines = []
        for y in range(HEIGHT):
            at = ((row * HEIGHT + y) * self.width + column * WIDTH) * 3
            lines.append(self.pixels[at:at + WIDTH * 3])
        block = b"".join(lines)
        if block not in self.cells:
            self.cells[block] = self.recognize(block)
        return self.cells[block]

    def recognize(self, block):
        pixels = [tuple(block[i:i + 3]) for i in range(0, len(block), 3)]
        colors = sorted(set(pixels))
        if len(colors) == 1:
            return " ", (None, colors[0])
        for front, back in (colors, colors[::-1]) if len(colors) == 2 else ():
            bits = bytes(sum((pixels[y * WIDTH + x] == front) << 7 - x for x in range(WIDTH))
                         for y in range(HEIGHT))
            if bits in self.font:
                return self.font[bits], (front, back)
        return "\0", (None, None)

    def rows(self):
        return ["".join(self.cell(x, y)[0] for x in range(self.width // WIDTH)).rstrip()
                for y in range(self.height // HEIGHT)]


class Window:
    """A VNC client that only changes the size of its window."""

    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.settimeout(TIMEOUT)
        self.socket.connect(path)
        self.receive(12)
        self.socket.sendall(b"RFB 003.008\n")
        self.receive(self.receive(1)[0])
        self.socket.sendall(b"\x01")            # no password
        self.receive(4)
        self.socket.sendall(b"\x01")
        self.receive(struct.unpack(">20xI", self.receive(24))[0])
        # Without the pseudo-encoding for sizes, the server does not take one.
        self.socket.sendall(struct.pack(">BxHii", 2, 2, 0, -308))

    def receive(self, size):
        data = b""
        while len(data) < size:
            part = self.socket.recv(size - len(data))
            if not part:
                raise Failure("QEMU closed the connection of the window")
            data += part
        return data

    def resize(self, width, height):
        self.socket.sendall(struct.pack(">BxHHBxIHHHHI", 251, width, height, 1,
                                        0, 0, 0, width, height, 0))


class Test:
    def __init__(self, image, scratch, gpu):
        self.scratch = scratch
        self.share = os.path.join(scratch, "share")
        self.picture = os.path.join(scratch, "screen.ppm")
        os.makedirs(self.share, exist_ok=True)
        shutil.copy(os.path.join(boot.ROOT, CRASH), self.share)
        disk, qmp, self.vnc = (os.path.join(scratch, n) for n in ("fs.img", "qmp", "vnc"))
        shutil.copyfile(os.environ["FS_IMAGE"], disk)
        self.guest = Guest(image, scratch, FS_IMAGE=disk, HOST_DIR=self.share, QMP=qmp,
                           VNC=self.vnc, GPU=gpu)
        self.guest.connect()
        self.guest.wait_for_shell()
        self.monitor = Monitor(qmp)

    def screen(self):
        self.monitor.command("screendump", filename=self.picture)
        return Screen(self.picture)

    def wait(self, test, what):
        """Until the picture is right. The card shows it a moment later."""
        deadline = time.time() + TIMEOUT
        while True:
            screen = self.screen()
            if test(screen):
                return screen
            if time.time() > deadline:
                raise Failure(f"{what}; the screen has {screen.width} x {screen.height} and\n"
                              + "\n".join(screen.rows()))
            time.sleep(0.1)

    def wait_size(self, width, height, last):
        """Until the screen has this size, and this text in the row of the cursor."""
        def right(screen):
            return (screen.width, screen.height) == (width, height) and \
                last in [row for row in screen.rows() if row][-1:]
        return self.wait(right, f"expected {width} x {height} with {last!r}")

    def start_triangle(self):
        self.guest.send("triangle\n")
        self.guest.expect("frame presented")
        self.wait(lambda s: s.pixel(1, 1) == BLUE, "no triangle")

    def stop_triangle(self):
        self.guest.send("\x03")
        self.guest.expect("\n" + PROMPT)


def text(test, columns):
    written, rows = sequences(columns)
    with open(os.path.join(test.share, "text"), "w", encoding="utf-8", newline="") as f:
        f.write(written)
    test.guest.send("cat /host/text\n")

    def right(screen):
        got = screen.rows()
        return all(got[n - 1] == row for n, row in rows.items())
    screen = test.wait(right, "the text is wrong")
    colors = [screen.cell(x, 21)[1] for x in range(3)]
    if colors != [RED_ON_BLUE, RGB, RED_ON_BLUE[::-1]]:
        raise Failure(f"the colours are {colors}")


def editing(test, columns):
    """Lines of the shell that are longer than a row."""
    line = "echo " + "0123456789" * (columns // 5)
    for keys, want in (
            ("", line), ("\x01\x1b[3~E", "E" + line[1:]), ("\x1b[F!", "E" + line[1:] + "!"),
            ("\x1b[D\x1b[D\x7f", "E" + line[1:-2] + line[-1] + "!"), ("\x15", "9!"),
            ("\x05\x15", "")):
        test.guest.serial.send(keys or "\x0c" + line)
        text = PROMPT + want
        rows = [text[i:i + columns].rstrip() for i in range(0, len(text), columns)]
        test.wait(lambda s: s.rows() == rows + [""] * (s.height // HEIGHT - len(rows)),
                  f"{keys!r} gives something else than {want!r}")
    test.guest.send(line + "\n")
    test.guest.expect("\n" + line[5:] + "\n" + PROMPT)
    test.guest.send("\x1b[A\n")
    test.guest.expect("\n" + line[5:] + "\n" + PROMPT)
    with open(os.path.join(test.share, "unfinished"), "w", encoding="utf-8") as f:
        f.write("no newline")
    test.guest.send("\x0ccat /host/unfinished\n")
    test.wait(lambda s: s.rows()[1:4] == ["no newline%", PROMPT.rstrip(), ""],
              "an unfinished line is not visible")


def program(test):
    """A program that draws, and the text that comes back after it."""
    test.start_triangle()
    test.stop_triangle()
    test.wait(lambda s: "triangle: frame presented" in s.rows(), "the text is not back")


def pager(test):
    """less has the alternate screen, and the text from before comes back."""
    guest = test.guest
    guest.send("clear; seq 200 >/tmp/n; less /tmp/n\n")

    def shows(first, last_row):
        def right(screen):
            rows = screen.rows()
            return rows[:-1] == [str(first + i) for i in range(len(rows) - 1)] and \
                rows[-1] == last_row
        test.wait(right, f"less does not show {first} and {last_row!r}")
    shows(1, "/tmp/n")
    for keys, first, last_row in (
            ("j", 2, ":"), (" ", None, ":"), ("g", 1, ":"), ("50g", 50, ":"), ("/7$\r", 57, ":"),
            ("n", 67, ":"), ("?6\r", 66, ":"), ("/x\r", 66, "Pattern not found"), ("G", None, "(END)")):
        rows = test.screen().height // HEIGHT - 1
        guest.serial.send(keys)
        shows(first or (2 + rows if keys == " " else 201 - rows), last_row)
    guest.send("q")
    guest.expect(PROMPT)
    test.wait(lambda s: [row for row in s.rows() if row] == [PROMPT.strip()],
              "the text from before is not back")


def resize(test):
    window, prompt = Window(test.vnc), PROMPT.strip()
    test.guest.command("echo before")
    window.resize(1000, 700)
    screen = test.wait_size(1000, 700, prompt)
    if "before" not in screen.rows():
        raise Failure("the text was lost")
    with open(os.path.join(test.share, "long"), "w", encoding="utf-8") as f:
        f.write("w" * 130 + "\n")
    test.guest.command("cat /host/long")
    test.wait(lambda s: "w" * 5 in s.rows(), "a line does not wrap at the new width")
    # Both screens change, and less is told.
    test.guest.send("seq 200 | less\n")
    test.wait(lambda s: s.rows()[-1] == "standard input", "no less")
    window.resize(800, 640)
    test.wait(lambda s: s.height == 640 and s.rows() == [str(i + 1) for i in range(39)] +
              ["standard input"], "less does not use the new size")
    test.guest.send("q")
    test.wait(lambda s: [row for row in s.rows() if row][-1:] == [prompt] and
              "before" in s.rows(), "the text from before less is not back")
    window.resize(1000, 700)
    test.wait_size(1000, 700, prompt)
    # The program goes on with the old size.
    test.start_triangle()
    window.resize(1440, 900)
    time.sleep(1.5)
    if test.screen().width != 1000:
        raise Failure("the size changed under a program")
    test.stop_triangle()
    test.wait_size(1440, 900, prompt)


def driver(test):
    """Without its driver the card goes back to what the BIOS set up."""
    test.guest.command("rmmod virtiogpu")
    test.wait_size(1280, 720, PROMPT.strip())
    test.start_triangle()
    test.stop_triangle()
    test.guest.command("insmod virtiogpu")
    test.wait(lambda s: s.width != 1280 or s.height != 720, "the driver does nothing")
    test.guest.command("echo again", "\nagain\n")
    test.wait(lambda s: "again" in s.rows(), "no text after the driver came back")


def panic(test):
    """The report is on the screen, even if a program had it."""
    test.guest.send("triangle &\n")
    test.guest.expect("frame presented")
    test.guest.send("insmod /host/test_crash.ko how=panic\n")
    test.guest.expect("The system has stopped.")
    test.wait(lambda s: [row for row in s.rows() if row][-1:] == ["The system has stopped."],
              "no report")


# The card, its columns, and what to do.
CARDS = (("virtio", 160, (program, pager, resize, driver, panic)), ("vga", 160, (program, panic)),
         ("virtio-only", 160, (program, panic)))


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"display: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    for card, columns, cases in CARDS:
        scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"display-{os.getpid()}")
        os.makedirs(scratch)
        name, test = "start", None
        try:
            test = Test(image, scratch, card)
            name = "text"
            text(test, columns)
            name = "editing"
            editing(test, columns)
            for case in cases:
                name = case.__name__
                case(test)
        except (Failure, OSError) as exc:
            print(f"display: {card}: {name}: FAIL -- {exc}", flush=True)
            return boot.EXIT_FAIL
        finally:
            if test:
                test.guest.close()
        shutil.rmtree(scratch)
        print(f"display: {card} ok", flush=True)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
