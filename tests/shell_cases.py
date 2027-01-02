#!/usr/bin/env python3
"""Compare our shell with bash, or our programs with those of GNU, on the commands in a file.

    python3 tests/shell_cases.py [--tools]            on this machine
    python3 tests/shell_cases.py [--tools] --guest    in Fr OS

Every paragraph of shell_cases.txt, or tool_cases.txt with --tools, is a script, so there are no
empty lines in one. It runs in an empty directory. What it writes to standard output and its exit
status have to be the same; messages can be different.

The first form builds the programs for this machine, with the sanitizers of gcc, and takes a few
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
from concurrent.futures import ThreadPoolExecutor

import boot_smoke as boot
from shell_smoke import Failure, Guest

SOURCE = os.path.join(boot.ROOT, "src")
CASE_TIMEOUT = 20

# Those that only need what other systems have as well.
# They need Fr OS itself. All other programs are compared, so that none is forgotten: one that is
# not built here would be that of this machine, which is always right.
NOT_ON_HOST = ("beep", "dmesg", "insmod", "poweroff", "rmmod", "showkey")
TOOL_LIBRARIES = ("compare", "diff_output", "files", "util", "mode", "owner", "when")

# Keyboard repeat is the only thing in the shell that no other system has.
KBD_H = """#define KBD_TYPEMATIC_DEFAULT 0
static inline int kbd_typematic(int value) { (void)value; return 0; }
"""
DRIVER = """for case in /host/case-???; do
    n=${case##*-}
    mkdir /tmp/case-$n
    cd /tmp/case-$n
    sh $case >/host/out-$n 2>/dev/null </dev/null
    echo $? >/host/status-$n
    cd /
    rm -rf /tmp/case-$n
done
"""


def read_cases(directory, name):
    """Write every case into a file of its own. Returns their paths."""
    with open(os.path.join(boot.ROOT, "tests", name + "_cases.txt"), encoding="utf-8") as f:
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


def run(shell, path, tools=None):
    """Returns standard output, the status and standard error. `tools` is where to find programs
    ahead of those of this machine."""
    env = os.environ | {"ASAN_OPTIONS": "detect_leaks=0", "LC_ALL": "C.UTF-8", "TZ": "UTC"}
    if tools:
        env["PATH"] = tools + ":" + env["PATH"]
    directory = path + ".d"
    os.makedirs(directory)
    try:
        done = subprocess.run([shell, path], stdin=subprocess.DEVNULL, capture_output=True,
                              timeout=CASE_TIMEOUT, env=env, check=False, cwd=directory, preexec_fn=default_signals)
    except subprocess.TimeoutExpired:
        return b"(it does not end)", 0, b""
    finally:
        shutil.rmtree(directory)
    return done.stdout, done.returncode, done.stderr


def compile_program(directory, name, *sources):
    """One of our programs, for this machine."""
    program = os.path.join(directory, name)
    subprocess.run(["gcc", "-g", "-fsanitize=address,undefined", "-D_GNU_SOURCE", "-I",
                    os.path.join(directory, "include"), "-o", program, *sources], check=True)
    return program


def libc_source(name):
    return os.path.join(SOURCE, "libc", "src", name + ".c")


def copy_headers(directory, *names):
    """Those of our libc, for what is compiled from it. The rest is from this machine."""
    os.makedirs(os.path.join(directory, "include"))
    for name in names:
        shutil.copy(os.path.join(SOURCE, "libc", "include", name + ".h"),
                    os.path.join(directory, "include"))


def build_shell(directory):
    copy_headers(directory, "fnmatch", "glob")
    with open(os.path.join(directory, "include", "kbd.h"), "w", encoding="utf-8") as f:
        f.write(KBD_H)
    return compile_program(directory, "sh",
                           *glob.glob(os.path.join(SOURCE, "userspace", "sh", "*.c")),
                           libc_source("fnmatch"), libc_source("glob"))


def build_tools(directory):
    """Returns the directory with all of them."""
    copy_headers(directory, "args", "regex", "wctype")
    tools = os.path.join(SOURCE, "userspace", "coreutils")
    library = [os.path.join(tools, name + ".c") for name in TOOL_LIBRARIES]
    library += map(libc_source, ("args", "regex_compile", "regex_match", "wctype"))
    programs = [name for name in (os.path.basename(path)[:-2] for path in
                                  glob.glob(os.path.join(tools, "*.c")))
                if name not in TOOL_LIBRARIES + NOT_ON_HOST]
    with ThreadPoolExecutor() as pool:
        list(pool.map(lambda name: compile_program(
            directory, name, os.path.join(tools, name + ".c"), *library), programs))
    return directory


def report(path, expected, got, errors=b""):
    """Returns whether the case failed."""
    if expected == got and b"Sanitizer" not in errors and b"runtime error" not in errors:
        return False
    with open(path, encoding="utf-8") as f:
        print(f"FAIL\n{f.read()}  expected: {expected}\n  got:      {got}")
    if errors:
        print("  " + errors.decode("utf-8", "replace")[:2000])
    return True


def on_host(directory, name):
    """For the tools both sides run in bash, and for the shell each in its own."""
    tools = build_tools(directory) if name == "tool" else None
    shell = "bash" if tools else build_shell(directory)
    failed = 0
    cases = read_cases(directory, name)
    for path in cases:
        out, status, errors = run(shell, path, tools)
        failed += report(path, run("bash", path)[:2], (out, status), errors)
    print(f"{name}-cases: {len(cases) - failed} of {len(cases)} ok")
    return boot.EXIT_FAIL if failed else 0


def read_file(path):
    with open(path, "rb") as f:
        return f.read()


def in_guest(directory, name):
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")):
        print(f"{name}-cases: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    cases = read_cases(directory, name)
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
        print(f"{name}-cases: FAIL -- {exc}\n  serial log: {guest.log}")
        return boot.EXIT_FAIL
    finally:
        guest.close()
    print(f"{name}-cases: {len(cases) - failed} of {len(cases)} ok in the guest")
    return boot.EXIT_FAIL if failed else 0


def main(argv):
    name = "tool" if "--tools" in argv else "shell"
    directory = os.path.join(boot.scratch_dir(boot.ROOT), f"{name}-cases-{os.getpid()}")
    os.makedirs(directory)
    try:
        return (in_guest if "--guest" in argv else on_host)(directory, name)
    finally:
        shutil.rmtree(directory)


if __name__ == "__main__":
    sys.exit(main(sys.argv))
