# Bootloader Build

## Sources

| File in `src/boot/` | |
|---|---|
| `stage1.S`, `stage1.ld` | The MBR, exactly 512 bytes |
| `stage2_entry.S` | The start of stage 2, and the calls into the BIOS |
| `stage2.c` | Everything else that stage 2 does |
| `stage2_long.S` | The switch to long mode, and the jump to the kernel |
| `stage2.ld` | |
| `boot_layout.h` | Addresses and sectors that both stages agree on |

gcc assembles and compiles both stages with `-m32`, and no other tools are needed. `objcopy` makes the raw `build/stage1.bin` and `build/stage2.bin` from the linked files.

`make` builds the whole image, `build/os.img`. `tools/disk.py` puts the stages, the kernel and the initrd into it, and its comments describe where each of them is.

## Checks

The build stops if stage 1 is not exactly 512 bytes. `make boot-smoke` boots the image and looks for the messages of each step.

## Related Documents

- [overview.md](overview.md)
- [stage1.md](stage1.md)
- [stage2.md](stage2.md)
- [build/toolchain.md](../build/toolchain.md)
- [build/makefile-structure.md](../build/makefile-structure.md)
