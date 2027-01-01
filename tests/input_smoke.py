#!/usr/bin/env python3
"""Press keys and move the mouse, and check what a program in the guest gets.

usage: input_smoke.py [os.img]   (FS_IMAGE is the root filesystem)
"""
import json
import os
import re
import shutil
import socket
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import boot_smoke as boot  # noqa: E402
from shell_smoke import PROMPT, Failure, Guest  # noqa: E402

# Keys to hold, in order, and what comes out of it. \e is ESC.
KEYS = (
    ("a", "a"), ("shift a", "A"), ("ctrl a", r"\x01"), ("alt a", r"\ea"), ("1", "1"),
    ("shift 1", "!"), ("ret", r"\n"), ("tab", r"\x09"), ("backspace", r"\x08"),
    ("ctrl backspace", r"\x17"), ("spc", " "), ("esc", r"\e"),
    ("up", r"\e[A"), ("ctrl left", r"\e[1;5D"), ("home", r"\e[H"), ("end", r"\e[F"),
    ("delete", r"\e[3~"), ("pgup", r"\e[5~"), ("f1", r"\eOP"), ("shift f1", r"\e[1;2P"),
    ("f5", r"\e[15~"), ("f12", r"\e[24~"), ("kp_7", "7"), ("shift kp_7", r"\e[1;2H"),
    ("kp_enter", r"\n"), ("kp_divide", "/"),
    ("caps_lock", None), ("a", "A"), ("shift a", "a"), ("1", "1"), ("caps_lock", None),
    ("num_lock", None), ("kp_7", r"\e[H"), ("num_lock", None),
    ("ctrl bracket_right", r"\x1d"),
)
# With keyboard.layout=fi. ´ and ¨ wait for a letter.
FINNISH = (
    ("semicolon", r"\xc3\xb6"), ("shift semicolon", r"\xc3\x96"), ("alt_r 2", "@"),
    ("alt_r e", r"\xe2\x82\xac"), ("shift 4", r"\xc2\xa4"), ("less", "<"), ("alt_r less", "|"),
    ("equal", None), ("e", r"\xc3\xa9"), ("bracket_right", None), ("u", r"\xc3\xbc"),
    ("alt_r bracket_right", None), ("spc", "~"), ("equal", None), ("x", r"\xc2\xb4x"),
)

# What to call the devices, and settings of run.sh.
DEVICES = (("ps2", {"INPUT": "ps2"}), ("usb", {"INPUT": "usb-mouse"}),
           ("usb hub", {"INPUT": "usb-hub"}), ("usb tablet", {"INPUT": "usb"}))


class Monitor:
    """The control socket of QEMU."""

    def __init__(self, path):
        self.socket = socket.socket(socket.AF_UNIX)
        self.socket.connect(path)
        self.stream = self.socket.makefile("rw")
        self.stream.readline()
        self.command("qmp_capabilities")

    def command(self, name, **arguments):
        self.stream.write(json.dumps({"execute": name, "arguments": arguments}) + "\n")
        self.stream.flush()
        while True:
            reply = json.loads(self.stream.readline())
            if "error" in reply:
                raise Failure(f"QEMU: {name}: {reply['error']}")
            if "return" in reply:
                return reply["return"]

    def events(self, *events):
        self.command("input-send-event", events=[{"type": t, "data": d} for t, d in events])

    def key(self, name, down):
        self.events(("key", {"down": down, "key": {"type": "qcode", "data": name}}))

    def press(self, names):
        for name in names.split():
            self.key(name, True)
        for name in reversed(names.split()):
            self.key(name, False)

    def button(self, name, down):
        self.events(("btn", {"down": down, "button": name}))


class Watcher:
    """Does something, and waits for what the guest says about it."""

    def __init__(self, guest, monitor):
        self.guest, self.monitor = guest, monitor

    def after(self, action, *arguments):
        self.guest.mark = len(self.guest.serial.output)
        action(*arguments)
        return self.guest


def type_keys(guest, monitor, cases):
    guest.send("showkey\n")
    guest.expect("to stop")
    watcher = Watcher(guest, monitor)
    for names, want in cases:
        watcher.after(monitor.press, names)
        if want is None:
            continue
        seen = guest.expect('"\n')
        got = re.search(r'keys "(.*)"', seen)
        if not got or got[1] != want:
            raise Failure(f"{names} became {seen!r} and not {want!r}")


def repeat(guest, monitor):
    """A key that is held comes again and again, and no more when it is released."""
    Watcher(guest, monitor).after(monitor.key, "x", True)
    time.sleep(1)
    monitor.key("x", False)
    monitor.press("y")
    count = guest.expect('y"').count("x")
    # 250 ms, and then 13 in a second.
    if not 5 <= count <= 15:
        raise Failure(f"a key that was held for a second came {count} times")
    monitor.press("ctrl d")
    guest.expect("\n" + PROMPT)


def mouse(guest, monitor):
    """The guest says where the pointer is when anything about it changes."""
    watcher = Watcher(guest, monitor)
    place = re.compile(r"mouse (\d+),(\d+) of (\d+),(\d+) buttons (...) wheel (-?\d+)\n")

    def state(want, action, *arguments):
        """Wait until the last place that was printed is `want`."""
        seen = watcher.after(action, *arguments).expect(want)
        return place.search(seen)

    guest.send("showkey -m\n")
    guest.expect(" wheel 0\n")
    x, y = map(int, place.search(guest.expect(" wheel 0\n")).groups()[:2])
    state(f"mouse {x + 30},{y - 20} of ", monitor.events,
          ("rel", {"axis": "x", "value": 30}), ("rel", {"axis": "y", "value": -20}))
    for name, shown in (("left", "L--"), ("right", "--R"), ("middle", "-M-")):
        state(f"buttons {shown}", monitor.button, name, True)
        state("buttons ---", monitor.button, name, False)
    for name, count in (("wheel-up", 1), ("wheel-down", 0)):
        state(f"wheel {count}\n", monitor.button, name, True)
        monitor.button(name, False)
    monitor.press("ctrl d")
    guest.expect("\n" + PROMPT)


def tablet(guest, monitor):
    """It says where it is, from 0 to 32767 in both directions."""
    watcher = Watcher(guest, monitor)
    guest.send("showkey -m\n")
    width, height = map(int, re.search(r" of (\d+),(\d+) ", guest.expect(" wheel 0\n")).groups())
    for x, y in ((0, 0), (32767, 32767), (16384, 8192)):
        want = f"mouse {x * (width - 1) // 32767},{y * (height - 1) // 32767} of "
        watcher.after(monitor.events, ("abs", {"axis": "x", "value": x}),
                      ("abs", {"axis": "y", "value": y})).expect(want)
    watcher.after(monitor.button, "left", True).expect("buttons L--")
    watcher.after(monitor.button, "left", False).expect("buttons ---")
    monitor.press("ctrl d")
    guest.expect("\n" + PROMPT)


def plug(guest, monitor):
    """A keyboard that is pulled out while a key is down, and another one that comes."""
    watcher = Watcher(guest, monitor)
    monitor.command("device_add", driver="usb-kbd", id="second", bus="usb.0")
    time.sleep(1)
    guest.send("showkey\n")
    guest.expect("to stop")
    watcher.after(monitor.press, "a").expect('"a"\n')
    watcher.after(monitor.key, "x", True).expect('x')
    monitor.command("device_del", id="second")
    time.sleep(1)
    guest.mark = len(guest.serial.output)
    monitor.press("y")          # to the first one now
    seen = guest.expect('y"')
    if seen.count("x") > 20:
        raise Failure("the key of a keyboard that is gone stayed down")
    time.sleep(0.5)
    if b"x" in guest.serial.output[guest.mark:]:
        raise Failure("the key of a keyboard that is gone is still down")
    monitor.press("ctrl d")
    guest.expect("\n" + PROMPT)
    for command in ("rmmod usbhid", "rmmod xhci", "rmmod usbcore", "insmod xhci"):
        seen = guest.command(command)
        if "rror" in seen or "annot" in seen:
            raise Failure(f"{command}: {seen!r}")


def wait_for_usb(guest, name):
    wanted = {"ps2": 0, "usb hub": 3}.get(name, 2)
    for _ in range(50):
        if guest.command("lsusb").count(" ID ") >= wanted:
            return
        time.sleep(0.1)
    raise Failure("the USB devices were not found")


def check(image, scratch, name, settings):
    layouts = (("us", KEYS), ("fi", FINNISH)) if name == "ps2" else (("us", KEYS),)
    for layout, keys in layouts:
        disk, qmp = os.path.join(scratch, "fs.img"), os.path.join(scratch, "qmp")
        shutil.copyfile(os.environ["FS_IMAGE"], disk)
        guest = Guest(image, scratch, f"keyboard.layout={layout}", FS_IMAGE=disk, QMP=qmp,
                      **settings)
        try:
            guest.connect()
            guest.expect("EOF to stop")
            guest.expect("\n" + PROMPT)
            # The devices are found while the shell starts.
            wait_for_usb(guest, name)
            monitor = Monitor(qmp)
            type_keys(guest, monitor, keys)
            repeat(guest, monitor)
            if layout == "us":
                (tablet if name == "usb tablet" else mouse)(guest, monitor)
            if name == "usb":
                plug(guest, monitor)
        finally:
            guest.close()
    print(f"input: {name} ok", flush=True)


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"input: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"input-{os.getpid()}")
    os.makedirs(scratch)
    try:
        for device in DEVICES:
            check(image, scratch, *device)
    except (Failure, OSError) as exc:
        print(f"input: FAIL -- {exc}", flush=True)
        return boot.EXIT_FAIL
    shutil.rmtree(scratch)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
