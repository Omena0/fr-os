#!/usr/bin/env python3
"""Type at the Fr Init prompt over the serial port and check job control.

    python3 tests/shell_smoke.py [IMAGE]

The runtime tests cover the kernel side of signals and the terminal from inside
the guest. This covers what a user sees: ^C, ^Z, jobs, fg, bg and &, with the
real shell and real programs.

It boots through run.sh like boot_smoke.py does, and takes its rules from there:
the same skip conditions, the same scratch directory, SIGTERM to stop QEMU.
FS_IMAGE has to name a scratch copy of the root image. Exit codes: 0 pass,
77 skipped, anything else a failure.
"""
import os
import re
import shutil
import signal
import socket
import subprocess
import sys
import time

import boot_smoke as boot

PROMPT = "Fr Init> "
ANSWER_TIMEOUT = 20.0       # for one answer; TCG on a busy CI machine is slow
SETTLE = 0.5                # for a program that prints nothing when it is ready

CTRL_C, CTRL_D, CTRL_Z = "\x03", "\x04", "\x1a"

ESCAPES = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


class Failure(Exception):
    pass


def plain(text):
    """Text as compared: no escapes, no CR, and repeated characters collapsed,
    because the guest's serial output sometimes repeats one."""
    return boot._collapse_runs(ESCAPES.sub("", text).replace("\r", ""))


class Guest:
    """A booted image with its serial port on a socket."""

    def __init__(self, image, scratch, allow_tcg):
        pid = os.getpid()
        self.log = os.path.join(scratch, f"shell-{pid}.log")
        self.image = os.path.join(scratch, f"shell-{pid}.img")
        self.path = os.path.join(scratch, f"shell-{pid}.sock")
        self.output = ""
        self.mark = 0
        self.serial = None
        shutil.copyfile(image, self.image)
        env = os.environ | {
            "IMAGE": self.image, "LOG": self.log, "HEADLESS": "1",
            "AUDIO": "0", "RUN_TIMEOUT": "", "TMPDIR": scratch,
            "BOOT_SMOKE_SERIAL_SOCKET": self.path,
        }
        if allow_tcg:
            env["FORCE_TCG"] = "1"
        self.proc = subprocess.Popen(
            ["./run.sh"], cwd=boot.ROOT, env=env, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    def connect(self):
        deadline = time.time() + ANSWER_TIMEOUT
        while time.time() < deadline and self.proc.poll() is None:
            self.serial = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            try:
                self.serial.connect(self.path)
                self.serial.settimeout(0.1)
                return
            except OSError:
                self.serial.close()
                self.serial = None
                time.sleep(0.05)
        raise Failure("QEMU did not open its serial port")

    def send(self, text):
        """Type `text`. expect() looks only at what comes after this."""
        self.mark = len(self.output)
        self.serial.sendall(text.encode())

    def expect(self, want):
        """Wait for `want` in the output since the last send(), and return
        that output."""
        want = plain(want)
        deadline = time.time() + ANSWER_TIMEOUT
        while True:
            seen = plain(self.output[self.mark:])
            if want in seen:
                return seen
            if time.time() > deadline or self.proc.poll() is not None:
                raise Failure(f"expected {want!r}, got {seen[-400:]!r}")
            try:
                data = self.serial.recv(4096)
            except socket.timeout:
                continue
            if not data:
                raise Failure(f"the guest went away waiting for {want!r}")
            self.output += data.decode("utf-8", "replace")

    def command(self, line, *wants):
        """Run a command that ends by itself; return what it printed."""
        self.send(line + "\n")
        for want in wants:
            self.expect(want)
        return self.expect("\n" + PROMPT)

    def await_notice(self, seen, notice):
        """Press Enter until the shell reports a change of a background job.
        `seen` is the output of the command before: a job that is quick is
        reported there, ahead of the prompt."""
        notice = plain(notice)
        deadline = time.time() + ANSWER_TIMEOUT
        while notice not in plain(seen):
            if time.time() > deadline:
                raise Failure(f"expected {notice!r}, got {seen[-400:]!r}")
            time.sleep(0.1)
            seen = self.command("")

    def close(self):
        qemu = boot.find_qemu(self.proc.pid)
        if qemu:
            os.kill(qemu, signal.SIGTERM)
        else:
            self.proc.terminate()
        try:
            self.proc.communicate(timeout=boot.DRAIN_TIMEOUT)
        except subprocess.TimeoutExpired:
            self.proc.kill()
            self.proc.wait()
        if self.serial:
            self.serial.close()
        for path in (self.image, self.path):
            try:
                os.unlink(path)
            except FileNotFoundError:
                pass


def start(guest, line):
    """Run a command that waits, and give it time to get there."""
    guest.send(line + "\n")
    guest.expect(line + "\n")
    time.sleep(SETTLE)


def start_cat(guest):
    """Start cat and wait until it answers, so that it is known to run."""
    start(guest, "cat")
    guest.send("ab\n")
    guest.expect("ab\nab\n")


def interrupt(guest):
    start_cat(guest)
    guest.send(CTRL_C)
    guest.expect("\n" + PROMPT)

    start(guest, "sleep 100")
    guest.send(CTRL_C)
    guest.expect("\n" + PROMPT)


def stop_and_continue(guest):
    start_cat(guest)
    guest.send(CTRL_Z)
    guest.expect("[1] Stopped    cat\n" + PROMPT)
    guest.command("jobs", "[1] Stopped    cat\n")
    guest.send("fg\n")
    guest.expect("fg\ncat\n")
    guest.send("cd\n")
    guest.expect("cd\ncd\n")
    guest.send(CTRL_D)
    guest.expect(PROMPT)
    if "cat" in guest.command("jobs"):
        raise Failure("cat is still a job after it ended")


def background(guest):
    guest.command("sleep 1 & echo next", "[1] ", "next\n")
    seen = guest.command("jobs", "[1] Running    sleep 1\n")
    guest.await_notice(seen, "[1] Done       sleep 1\n")

    start(guest, "sleep 100")
    guest.send(CTRL_Z)
    guest.expect("[1] Stopped    sleep 100\n" + PROMPT)
    guest.command("bg", "[1] Running    sleep 100\n")
    guest.command("jobs", "[1] Running    sleep 100\n")
    guest.send("fg %1\n")
    guest.expect("\nsleep 100\n")
    time.sleep(SETTLE)
    guest.send(CTRL_C)
    guest.expect("\n" + PROMPT)


def background_read(guest):
    seen = guest.command("cat &", "[1] ")
    guest.await_notice(seen, "[1] Stopped    cat\n")
    guest.send("fg\n")
    guest.expect("fg\ncat\n")
    guest.send("ef\n")
    guest.expect("ef\nef\n")
    guest.send(CTRL_C)
    guest.expect("\n" + PROMPT)


def games(guest):
    """Programs that take over the keyboard give it back when they end, whether
    they quit or are killed."""
    for name, key in (("snake", "q"), ("tetris", "q"), ("paint", "q"),
                      ("paint_gui", "q"), ("triangle", CTRL_C)):
        start(guest, name)
        time.sleep(SETTLE)
        guest.send(key)
        guest.expect(PROMPT)
        guest.command("echo back", "\nback\n")
    start_cat(guest)
    guest.send(CTRL_D)
    guest.expect(PROMPT)


def errors(guest):
    guest.command("fg", "fg: current: no such job\n")
    guest.command("bg 7", "bg: 7: no such job\n")
    guest.command("nosuchprogram", "nosuchprogram: ")


CASES = (interrupt, stop_and_continue, background, background_read, games, errors)


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"shell-smoke: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP

    scratch = boot.scratch_dir(boot.ROOT)
    os.makedirs(scratch, exist_ok=True)
    guest = Guest(image, scratch, not kvm)
    name = "boot"
    try:
        guest.connect()
        guest.expect("EOF to stop")
        guest.expect("\n" + PROMPT)
        for case in CASES:
            name = case.__name__
            case(guest)
            print(f"shell-smoke: {name} ok")
    except (Failure, OSError) as exc:
        print(f"shell-smoke: FAIL in {name} -- {exc}")
        print(f"  serial log: {guest.log}")
        return boot.EXIT_FAIL
    finally:
        guest.close()
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
