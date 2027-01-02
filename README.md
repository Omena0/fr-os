
# Fr OS

[![Docs](https://github.com/Omena0/fr-os/actions/workflows/pages.yml/badge.svg)](https://github.com/Omena0/fr-os/actions/workflows/pages.yml)
[![Test](https://github.com/Omena0/fr-os/actions/workflows/test.yml/badge.svg)](https://github.com/Omena0/fr-os/actions/workflows/test.yml)
![LoC](https://img.shields.io/badge/Lines%20Of%20Code-119.1K-red?logo=code)
![License](https://img.shields.io/badge/license-PolyForm%20Noncommercial-blue)

A x86-64 operating system for QEMU: a bootloader, a kernel, a C runtime and
a userspace, written from scratch in C11 and x86-64 assembly.

| Component | What it is  |
|---|---|
| **Fr OS** | The project as a whole |
| **Fr Core** | The kernel |
| **Fr Boot** | The bootloader |
| **Fr Init** | The first userspace process, and system bring-up |
| **Fr Libc** | The C runtime shared by the kernel and Fr Userland |
| **Fr Userland** | The programs that run on top of Fr Init |

Fr OS and Fr Core are not the same thing, and the distinction is load-bearing. A
panic that says "Fr OS" is claiming the entire system is down when in fact one
component failed; a panic that says "Fr Core" is claiming the kernel failed while
the bootloader and the firmware are still fine. The kernel's banner and its panic
path therefore print **Fr Core**, not Fr OS. `KERNEL_VERSION_STRING` is
`FR_CORE_NAME " " KERNEL_VERSION`.

## Versions

A version is a number and a letter: the number is the major version and the
letter is the minor or patch version. `0A` is the first alpha and `1A` is
the first full version. Changes are listed in [changelog.md](changelog.md), and
[releases](https://github.com/Omena0/fr-os/releases) contain ready-made disk
images. See [Versions and Releases](docs/src/build/releases.md).

## Running your own executables

1. Build the project with `make -j$(nproc)`
2. Compile your program with `tools/fr-cc hello.c -o host/hello`, which is gcc with the headers
   and the C library of Fr OS
3. Run the OS with `./run.sh`, and in it `/host/hello`. The directory `host/` is shared, so a new
   build of the program needs no reboot

To have it in the system, copy it to `filesystem/bin/` and run `make`, which packs the root
filesystem again (this needs `e2fsprogs`; `make FS_TYPE=frfs` does not). `tools/port.py` builds
larger programs, such as bash; see [Ports](docs/src/userspace/ports.md).

### Frscript

Frscript supports `fr-os` build target.

Add `--target fr-os` to your `fr native` command, and the following `c_link` statement:

```fr
c_link build/libc.a -Isrc/libc/include
```

For example to import `unistd.h` do:

```fr
c_import src/libc/include/unistd.h
c_link build/libc.a -Isrc/libc/include
```
