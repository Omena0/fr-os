#!/usr/bin/env python3
"""Check that the kernel, or another module, exports every symbol that a module needs.

usage: check_modules.py kernel.elf module.ko...
"""
import subprocess
import sys

PREFIX = "__export_"


def symbols(path):
    out = subprocess.run(["nm", path], check=True, capture_output=True, text=True).stdout
    return [line.split()[-2:] for line in out.splitlines()]


def main():
    exported, needed, ok = set(), {}, True
    for path in sys.argv[1:]:
        table = symbols(path)
        exported |= {name[len(PREFIX):] for _, name in table if name.startswith(PREFIX)}
        needed[path] = {name for kind, name in table if kind == "U"}
    for path in sys.argv[2:]:
        for name in sorted(needed[path] - exported):
            print(f"{path}: {name} is not exported", file=sys.stderr)
            ok = False
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
