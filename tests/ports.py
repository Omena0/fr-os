#!/usr/bin/env python3
"""Run the tests of programs from elsewhere in the guest: tests/ports.py [NAME...]

Each ports/NAME has a script `test`, and what it prints in `expected`. The programs have to be
built (tools/port.py compile), and are used from where they were built, through /host. So what is in
filesystem/ does not matter. `make ports-test` does both for all of them."""
import difflib
import os
import shutil
import sys

import boot_smoke as boot
from shell_smoke import Failure, Guest

PORTS = os.path.join(boot.ROOT, "ports")


def prepare(share, name):
    stage = os.path.join(boot.ROOT, "build", "ports", name, "stage")
    if not os.path.isdir(os.path.join(stage, "bin")):
        raise Failure(f"{name} is not built")
    shutil.copytree(stage, os.path.join(share, name), symlinks=True)
    shutil.copy(os.path.join(PORTS, name, "test"), os.path.join(share, name))


def check(share, name):
    """Returns whether it printed the right text."""
    texts = []
    for path in (os.path.join(PORTS, name, "expected"), os.path.join(share, name, "output")):
        with open(path, encoding="utf-8", errors="replace") as file:
            texts.append(file.readlines())
    difference = list(difflib.unified_diff(*texts, "expected", "output"))
    print(f"ports: {name} {'FAIL' if difference else 'ok'}", flush=True)
    for line in difference:
        print("  " + line.rstrip("\n"))
    return not difference


def run(share, names):
    guest = Guest(os.path.join(boot.ROOT, "build", "os.img"), boot.scratch_dir(boot.ROOT),
                  HOST_DIR=share)
    try:
        guest.connect()
        guest.wait_for_shell()
        results = []
        for name in names:
            guest.command(f"PATH=/host/{name}/bin:/bin sh /host/{name}/test "
                          f">/host/{name}/output 2>&1 </dev/null; echo finished", "\nfinished\n")
            results.append(check(share, name))
        return all(results)
    finally:
        guest.close()


def main(names):
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")):
        print(f"ports: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    names = names or sorted(name for name in os.listdir(PORTS)
                            if os.path.exists(os.path.join(PORTS, name, "test")))
    share = os.path.join(boot.scratch_dir(boot.ROOT), f"ports-{os.getpid()}")
    os.makedirs(share)
    try:
        for name in names:
            prepare(share, name)
        return 0 if run(share, names) else boot.EXIT_FAIL
    except (Failure, OSError) as exc:
        print(f"ports: FAIL -- {exc}")
        return boot.EXIT_FAIL
    finally:
        shutil.rmtree(share)


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
