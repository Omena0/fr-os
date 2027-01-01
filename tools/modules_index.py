#!/usr/bin/env python3
"""List the PCI and USB devices that kernel modules are for (src/kernel/module/devices.c).

usage: modules_index.py OUT module.ko...
"""
import struct
import sys

SECTION = struct.Struct("<IIQQQQIIQQ")
SYMBOL = struct.Struct("<IBBHQQ")
ID = struct.Struct("<HHII")             # struct pci_id of pci.h, and usb_id of usb.h
TABLES = {b"__pci_ids": "pci", b"__usb_ids": "usb"}     # MODULE_PCI_TABLE() and the like
SHT_SYMTAB = 2


def text_at(data, at):
    return data[at:data.index(b"\0", at)]


def read(path):
    """The name of a module, and the devices that it is for, each with its bus."""
    with open(path, "rb") as f:
        data = f.read()
    at, count, names = (struct.unpack_from("<Q", data, 0x28)[0],
                        *struct.unpack_from("<HH", data, 0x3C))
    sections = [SECTION.unpack_from(data, at + i * SECTION.size) for i in range(count)]
    name, ids = None, []
    for s in sections:
        if text_at(data, sections[names][4] + s[0]) == b".modinfo":
            for entry in data[s[4]:s[4] + s[5]].split(b"\0"):
                if entry.startswith(b"name="):
                    name = entry[5:].decode()
        if s[1] != SHT_SYMTAB:
            continue
        strings = sections[s[6]][4]
        for i in range(s[5] // SYMBOL.size):
            symbol = SYMBOL.unpack_from(data, s[4] + i * SYMBOL.size)
            bus = TABLES.get(text_at(data, strings + symbol[0]))
            if not bus:
                continue
            at = sections[symbol[3]][4] + symbol[4]
            while (entry := ID.unpack_from(data, at))[0]:
                ids.append((bus, entry))
                at += ID.size
    return name, ids


def main(args):
    if not args:
        print(__doc__, file=sys.stderr)
        return 2
    with open(args[0], "w") as out:
        out.write("# bus name vendor device class mask\n")
        for path in args[1:]:
            name, ids = read(path)
            for bus, entry in ids:
                out.write(f"{bus} {name} " + " ".join(f"{n:x}" for n in entry) + "\n")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
