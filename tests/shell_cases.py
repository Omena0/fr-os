#!/usr/bin/env python3
"""Compare the shell with bash, on the commands in shell_cases.txt.

    python3 tests/shell_cases.py            on this machine
    python3 tests/shell_cases.py --guest    in Fr OS

Every paragraph of the file is a script, so there are no empty lines in one. What it writes to
standard output and its exit status have to be the same as with bash; messages can be different.

The first form builds the shell for this machine, with the sanitizers of gcc, and takes a few
seconds. The second one boots Fr OS, so the same scripts also try the kernel and libc. It needs
FS_IMAGE to name a scratch copy of the root image. Exit codes: 0 pass, 77 skipped, anything else
a failure.
"""
import glob
import os
import shutil
import signal
import subprocess
import sys

import boot_smoke as boot
from shell_smoke import Failure, Guest

CASES = os.path.join(boot.ROOT, "tests", "shell_cases.txt")
CASE_TIMEOUT = 20

# Keyboard repeat is the only thing in the shell that no other system has.
KBD_H = """#define KBD_TYPEMATIC_DEFAULT 0
static inline int kbd_typematic(int value) { (void)value; return 0; }
"""
DRIVER = """for case in /host/case-???; do
    n=${case##*-}
    sh $case >/host/out-$n 2>/dev/null </dev/null
    echo $? >/host/status-$n
done
"""


def read_cases(directory):
    """Write every case into a file of its own. Returns their paths."""
    with open(CASES, encoding="utf-8") as f:
        cases = f.read().strip("\n").split("\n\n")
    paths = []
    for i, case in enumerate(cases):
        paths.append(os.path.join(directory, f"case-{i:03}"))
        with open(paths[-1], "w", encoding="utf-8") as f:
            f.write(case + "\n")
    return paths


def default_signals():
    """What runs in the background ignores ^C, and bash lists that as a trap."""
    signal.signal(signal.SIGINT, signal.SIG_DFL)
    signal.signal(signal.SIGQUIT, signal.SIG_DFL)


def run(shell, path):
    env = os.environ | {"ASAN_OPTIONS": "detect_leaks=0", "LC_ALL": "C.UTF-8"}
    try:
        done = subprocess.run([shell, path], stdin=subprocess.DEVNULL, capture_output=True,
                              timeout=CASE_TIMEOUT, env=env, check=False, preexec_fn=default_signals)
    except subprocess.TimeoutExpired:
        return b"(it does not end)", 0, b""
    return done.stdout, done.returncode, done.stderr


def build(directory):
    """The shell as a program for this machine."""
    source = os.path.join(boot.ROOT, "src")
    shell = os.path.join(directory, "sh")
    with open(os.path.join(directory, "kbd.h"), "w", encoding="utf-8") as f:
        f.write(KBD_H)
    for name in ("fnmatch.h", "glob.h"):
        shutil.copy(os.path.join(source, "libc", "include", name), directory)
    subprocess.run(["gcc", "-g", "-fsanitize=address,undefined", "-D_GNU_SOURCE", "-I", directory,
                    "-o", shell, *glob.glob(os.path.join(source, "userspace", "sh", "*.c")),
                    *(os.path.join(source, "libc", "src", name) for name in ("fnmatch.c", "glob.c"))],
                   check=True)
    return shell


def report(path, expected, got, errors=b""):
    """Returns whether the case failed."""
    if expected == got and b"Sanitizer" not in errors and b"runtime error" not in errors:
        return False
    with open(path, encoding="utf-8") as f:
        print(f"shell-cases: FAIL\n{f.read()}  bash: {expected}\n  ours: {got}")
    if errors:
        print("  " + errors.decode("utf-8", "replace")[:2000])
    return True


def on_host(directory):
    shell = build(directory)
    failed = 0
    cases = read_cases(directory)
    for path in cases:
        out, status, errors = run(shell, path)
        failed += report(path, run("bash", path)[:2], (out, status), errors)
    print(f"shell-cases: {len(cases) - failed} of {len(cases)} ok")
    return boot.EXIT_FAIL if failed else 0


def read_file(path):
    with open(path, "rb") as f:
        return f.read()


def in_guest(directory):
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")):
        print(f"shell-cases: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    cases = read_cases(directory)
    with open(os.path.join(directory, "driver"), "w", encoding="utf-8") as f:
        f.write(DRIVER)
    guest = Guest(os.path.join(boot.ROOT, "build/os.img"), boot.scratch_dir(boot.ROOT),
                  HOST_DIR=directory)
    failed = 0
    try:
        guest.connect()
        guest.wait_for_shell()
        guest.command("sh /host/driver; echo finished", "\nfinished\n")
        for path in cases:
            n = path[-3:]
            got = read_file(os.path.join(directory, "out-" + n))
            status = int(read_file(os.path.join(directory, "status-" + n)))
            failed += report(path, run("bash", path)[:2], (got, status))
    except (Failure, OSError, ValueError) as exc:
        print(f"shell-cases: FAIL -- {exc}\n  serial log: {guest.log}")
        return boot.EXIT_FAIL
    finally:
        guest.close()
    print(f"shell-cases: {len(cases) - failed} of {len(cases)} ok in the guest")
    return boot.EXIT_FAIL if failed else 0


def main(argv):
    directory = os.path.join(boot.scratch_dir(boot.ROOT), f"shell-cases-{os.getpid()}")
    os.makedirs(directory)
    try:
        return in_guest(directory) if "--guest" in argv else on_host(directory)
    finally:
        shutil.rmtree(directory)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
