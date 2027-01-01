#!/usr/bin/env python3
"""Make the table of functions that the kernel has of itself (symbol_table.h).

usage: symbols.py empty OUT.c
       symbols.py make KERNEL.elf KERNEL.map OUT.c
       symbols.py check KERNEL.elf OTHER.elf

The kernel is linked twice: first with an empty table, which tells the addresses, and then
with the real one. That changes none of them, because the code comes first in the image
(link.ld). `check` makes sure of it.
"""
import bisect
import re
import subprocess
import sys

# In a map: a section of an object, its address, its size and the file of the object.
PIECE = re.compile(r"^ \.text\S*\s+0x([0-9a-f]+)\s+0x([0-9a-f]+)\s+(\S+)$", re.M)
OBJECT = re.compile(r".*obj/kernel/(.*)\.o$")


def functions(elf):
    """(address, name) of everything in the code, from _stext. One name for an address."""
    out = subprocess.run(["nm", "-n", elf], check=True, capture_output=True, text=True).stdout
    found, start = {}, None
    for line in out.splitlines():
        address, kind, name = line.split()[-3:] if len(line.split()) == 3 else ("0", "U", "")
        if name == "_stext":
            start = int(address, 16)
        elif kind in "tTwW" and name != "_etext":
            # A global name rather than a local one.
            if int(address, 16) not in found or kind in "TW":
                found[int(address, 16)] = name
    return [(address - start, name) for address, name in sorted(found.items())], start


def write(out, table):
    """`table` is a list of (start, name, file)."""
    files = sorted({file for _, _, file in table})
    names, offsets, at = [], [], 0
    for _, name, _ in table:
        names.append(name)
        offsets.append(at)
        at += len(name) + 1

    def numbers(values):
        return ",".join(map(str, values)) or "0"

    with open(out, "w") as f:
        f.write("/* Made by tools/symbols.py. */\n#include <symbol_table.h>\n")
        f.write(f"const u32 symbol_count = {len(table)};\n")
        f.write(f"const u32 symbol_starts[] = {{{numbers(start for start, _, _ in table)}}};\n")
        f.write(f"const u32 symbol_name_offsets[] = {{{numbers(offsets)}}};\n")
        f.write("const u16 symbol_file_of[] = {"
                f"{numbers(files.index(file) for _, _, file in table)}}};\n")
        f.write("const char symbol_names[] =\n")
        f.writelines(f'"{name}\\0"\n' for name in names)
        f.write('"";\nconst char *const symbol_files[] = {\n')
        f.writelines(f'"{file}",\n' for file in files or ["?"])
        f.write("};\n")


def make(elf, map_file, out):
    table, base = functions(elf)
    with open(map_file) as f:
        pieces = sorted((int(address, 16) - base, OBJECT.match(path))
                        for address, size, path in PIECE.findall(f.read()) if int(size, 16))
    starts = [start for start, _ in pieces]

    def file_of(address):
        i = bisect.bisect_right(starts, address) - 1
        return pieces[i][1].group(1) if i >= 0 and pieces[i][1] else "?"

    write(out, [(start, name, file_of(start)) for start, name in table])


def main(args):
    if args[:1] == ["empty"] and len(args) == 2:
        write(args[1], [])
    elif args[:1] == ["make"] and len(args) == 4:
        make(*args[1:])
    elif args[:1] == ["check"] and len(args) == 3:
        if functions(args[1]) != functions(args[2]):
            print(f"symbols.py: the code of {args[2]} is not where that of {args[1]} is",
                  file=sys.stderr)
            return 1
    else:
        print(__doc__, file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
