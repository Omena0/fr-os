#!/usr/bin/env python3
"""Type at the prompt of the shell over the serial port and check job control.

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
import subprocess
import sys
import time

import boot_smoke as boot

PROMPT = boot.PROMPT
ANSWER_TIMEOUT = 20.0       # for one answer; TCG on a busy CI machine is slow
SETTLE = 0.5                # for a program that prints nothing when it is ready

CTRL_C, CTRL_D, CTRL_Z = "\x03", "\x04", "\x1a"

# What the shell writes ahead of a prompt, in case that a line is not finished.
ROW_START = re.compile(r"\x1b\[7m%\x1b\[m *\r \r")
ESCAPES = re.compile(r"\x1b\[[0-9;?]*[A-Za-z]")


class Failure(Exception):
    pass


def plain(text):
    """Text as compared: no escapes and no CR."""
    return ESCAPES.sub("", ROW_START.sub("", text)).replace("\r", "")


class Guest:
    """A booted image with its serial port on a socket. `arguments` are for the kernel,
    and `settings` for run.sh."""

    def __init__(self, image, scratch, *arguments, **settings):
        pid = os.getpid()
        self.log = os.path.join(scratch, f"shell-{pid}.log")
        self.image = os.path.join(scratch, f"shell-{pid}.img")
        self.path = os.path.join(scratch, f"shell-{pid}.sock")
        self.mark = 0
        self.serial = boot.SerialPort(self.path, self.log)
        shutil.copyfile(image, self.image)
        env = os.environ | {
            "IMAGE": self.image, "LOG": self.log, "HEADLESS": "1",
            "AUDIO": "0", "RUN_TIMEOUT": "", "TMPDIR": scratch,
            "BOOT_SMOKE_SERIAL_SOCKET": self.path,
        } | settings
        self.proc = subprocess.Popen(
            ["./run.sh", boot.PROMPT_ARGUMENT, *arguments], cwd=boot.ROOT, env=env, stdin=subprocess.DEVNULL,
            stdout=subprocess.DEVNULL, stderr=subprocess.PIPE)

    def connect(self):
        if not self.serial.connect(self.proc, ANSWER_TIMEOUT):
            raise Failure("QEMU did not open its serial port")

    def send(self, text):
        """Type `text`. expect() looks only at what comes after this."""
        self.mark = len(self.serial.output)
        self.serial.send(text)

    def expect(self, want):
        """Wait for `want` in the output since the last send(), and return
        that output."""
        want = plain(want)
        deadline = time.time() + ANSWER_TIMEOUT
        while True:
            ended = self.serial.closed
            seen = plain(self.serial.output[self.mark:].decode("utf-8", "replace"))
            if want in seen:
                return seen
            if time.time() > deadline or ended:
                raise Failure(f"expected {want!r}, got {seen[-400:]!r}")
            time.sleep(0.01)

    def wait_for_shell(self):
        """Wait for the first prompt."""
        self.expect("Fr Init: type 'help'")
        self.expect("\n" + PROMPT)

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
    guest.expect("[1]+ Stopped    cat\n" + PROMPT)
    guest.command("jobs", "[1]+ Stopped    cat\n")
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
    seen = guest.command("jobs", "[1]+ Running    sleep 1\n")
    guest.await_notice(seen, "[1]+ Done       sleep 1\n")

    start(guest, "sleep 100")
    guest.send(CTRL_Z)
    guest.expect("[1]+ Stopped    sleep 100\n" + PROMPT)
    guest.command("bg", "[1]+ Running    sleep 100\n")
    guest.command("jobs", "[1]+ Running    sleep 100\n")
    guest.send("fg %1\n")
    guest.expect("\nsleep 100\n")
    time.sleep(SETTLE)
    guest.send(CTRL_C)
    guest.expect("\n" + PROMPT)


def background_read(guest):
    seen = guest.command("cat &", "[1] ")
    guest.await_notice(seen, "[1]+ Stopped    cat\n")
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
    guest.command("fg", "sh: fg: current: no such job\n")
    guest.command("bg 7", "sh: bg: 7: no such job\n")
    guest.command("nosuchprogram", "sh: nosuchprogram: command not found\n")
    guest.command("cat /bin", "cat: /bin: Is a directory\n")


def typing(guest):
    """Keys that do more than to add a character."""
    guest.command("ech\t tab", "\ntab\n")
    guest.command("mkdir '/tmp/a directory'; echo text >'/tmp/a directory/file'")
    guest.command("cat /tmp/a\tfi\t", "\ntext\n")
    guest.command("\x12/file", "\ntext\n")              # ^R
    guest.command("echo ta\x15echo killed", "\nkilled\n")
    guest.send("echo unwanted" + CTRL_C)
    guest.expect("echo unwanted\n" + PROMPT)
    guest.send("for i in 1 2; do\n")
    guest.expect("\n> ")
    guest.command("echo $i; done", "\n1\n2\n")
    guest.send("if true\n")
    guest.expect("\n> ")
    guest.send(CTRL_C)
    guest.expect("\n" + PROMPT)
    guest.send("PS1='%n %~%# '\n")
    guest.expect("\nroot ~# ")
    guest.send("cd /\n")
    guest.expect("\nroot /# ")
    guest.command(f"cd; PS1='{PROMPT}'")


def pipelines(guest):
    """Jobs of several processes."""
    start(guest, "cat | cat")
    guest.send("ab\n")
    guest.expect("ab\nab\n")
    guest.send(CTRL_Z)
    guest.expect("[1]+ Stopped    cat | cat\n" + PROMPT)
    guest.send("fg\n")
    guest.expect("fg\ncat | cat\n")
    guest.send("cd\n")
    guest.expect("cd\ncd\n")
    guest.send(CTRL_C)
    guest.expect("\n" + PROMPT)
    guest.send("while true; do sleep 1; done\n")
    time.sleep(SETTLE)
    guest.send(CTRL_C)          # ends the loop, and not only the program in it
    guest.expect("\n" + PROMPT)
    guest.command("echo $?", "\n130\n")


def pager(guest):
    """less reads keys while its text comes from a pipe, and stops and continues."""
    guest.send("(echo a$((3 * 4)); sleep 1; echo b$((3 * 4))) | less\n")
    guest.expect("a12")
    guest.expect("b12")
    guest.expect("(END)")
    guest.send(CTRL_Z)
    guest.expect("Stopped")
    guest.expect("\n" + PROMPT)
    guest.send("fg\n")
    guest.expect("b12")
    guest.expect("(END)")
    guest.send("q")
    guest.expect(PROMPT)
    guest.send("yes | less\n")
    guest.expect("standard input")
    guest.send("G")             # which never ends
    time.sleep(SETTLE)
    guest.send(CTRL_C)
    time.sleep(SETTLE)          # it also drops what was typed and not read
    guest.send("q")
    guest.expect(PROMPT)
    guest.command("seq 3 | less -F | cat", "\n1\n2\n3\n")


def leaving(guest):
    """Somebody else can log in when the shell ends. This one has no password."""
    for end in "x=old; exit\n", CTRL_D:
        guest.send(end)
        guest.expect("login: ")
        guest.send("root\n")
        guest.expect("\n" + PROMPT)
        guest.command("echo ${x:-new} $SHLVL", "\nnew 1\n")


CASES = (interrupt, stop_and_continue, background, background_read, games, errors, typing, pipelines,
         pager, leaving)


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
    guest = Guest(image, scratch)
    name = "boot"
    try:
        guest.connect()
        guest.wait_for_shell()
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
