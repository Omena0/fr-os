#!/usr/bin/env python3
"""Stop the kernel in several ways, and check that its report says where and who.

usage: panic_smoke.py [os.img]   (FS_IMAGE is the root filesystem)
"""
import os
import re
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import boot_smoke as boot  # noqa: E402
from shell_smoke import Failure, Guest  # noqa: E402

MODULE = "build/test-modules/test_crash.ko"
# How the module does it, and what the report has to have, in this order.
ENTRY = r"module_load\+0x\S+ \(module/module\.c\)"
INIT = r"crash_init\+0x\S+ \(module test_crash\)"
CASES = {
    "read": (r"page fault: read of 0x0*18, which is not mapped",
             r"In: +crash_read\+0x\S+ \(module test_crash\)", r"Registers:", r"Code:.*\[",
             r"Called from:", INIT, ENTRY),
    "call": (r"page fault: execution of 0x0+, which is not mapped", r"In: +0x0+\n",
             r"Called from:", r"crash_call\S*\+0x", INIT,
             ENTRY),
    "user": (r"page fault: read of 0x0*7fffffffeff0, which is not allowed",
             r"In: +crash_user\S*\+", r"Called from:", INIT, ENTRY),
    "write": (r"page fault: write of 0x\S+, which is not allowed", r"In: +crash_write\S*\+",
              r"Called from:", INIT, ENTRY),
    "stack": (r"the stack of the kernel is full", r"In: +crash_stack\S*\+", r"Called from:",
              r"crash_stack\S*\+", r"crash_stack\S*\+"),
    "panic": (r"the module wants it, 42", r"In: +crash_init\+", r"Called from:", ENTRY),
    "assert": (r'assertion failed: strcmp\(how, "assert"\)', r"it was asked for",
               r"In: +crash_init\+", r"Called from:", ENTRY),
}
ALWAYS = (r"Process: insmod, pid \d+", r"Tasks:", r"1 init +sleeps +\w+\+0x\S+ \(\w+/",
          r"insmod +running", r"Memory: \d+ of \d+ KiB", r"Last messages:\s+\[ *\d+\.\d{6}\] \w+: ",
          r"The system has stopped\.")


def find_in_order(text, patterns, case):
    at = 0
    for pattern in patterns:
        match = re.compile(pattern).search(text, at)
        if not match:
            raise Failure(f"{case}: no {pattern!r} in the report:\n{text}")
        at = match.end()


def check(image, scratch, case):
    share = os.path.join(scratch, "share")
    disk = os.path.join(scratch, "fs.img")
    os.makedirs(share, exist_ok=True)
    shutil.copy(os.path.join(boot.ROOT, MODULE), share)
    shutil.copyfile(os.environ["FS_IMAGE"], disk)
    guest = Guest(image, scratch, FS_IMAGE=disk, HOST_DIR=share)
    try:
        guest.connect()
        guest.wait_for_shell()
        guest.send(f"insmod /host/test_crash.ko how={case}\n")
        text = guest.expect("The system has stopped.")
    finally:
        guest.close()
    text = text[text.index("KERNEL PANIC"):]
    find_in_order(text, CASES[case], case)
    find_in_order(text, ALWAYS, case)
    if "another one" in text:
        raise Failure(f"{case}: the report failed:\n{text}")
    return text


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"panic: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"panic-{os.getpid()}")
    os.makedirs(scratch)
    try:
        for case in CASES:
            text = check(image, scratch, case)
            if "-v" in argv:
                print(text)
            print(f"panic: {case} ok", flush=True)
    except (Failure, OSError) as exc:
        print(f"panic: FAIL -- {exc}", flush=True)
        return boot.EXIT_FAIL
    shutil.rmtree(scratch)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
