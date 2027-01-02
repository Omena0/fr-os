# C Library (Fr Libc)

Fr Libc is what programs in C are written against: the functions of C17 and POSIX, and some of glibc that other programs use. It is linked into each program (`build/libc.a`), since there are [no shared libraries](dynamic-linker.md) yet. The sources are in `src/libc/src/`, and the headers in `src/libc/include/`.

Programs from elsewhere are compiled with it by `tools/fr-cc`, which is `gcc` with these headers and this library. See [Ports](ports.md).

## What There Is

| Headers | Notes |
|---|---|
| `stdio.h` | Streams on files, on memory (`fmemopen`, `open_memstream`) and on your own functions (`fopencookie`), `printf` and `scanf` with everything in C and `%m` |
| `stdlib.h`, `inttypes.h` | Numbers, sorting, random numbers, `malloc` (see [Memory](../memory/userspace-malloc.md)) |
| `string.h`, `strings.h`, `ctype.h` | With `memmem`, `strcasestr`, `stpcpy`, `strverscmp` and the like |
| `math.h` | For `float`, `double` and `long double` |
| `wchar.h`, `wctype.h`, `locale.h`, `langinfo.h` | See [Locale](locale.md) |
| `time.h`, `sys/time.h`, `sys/times.h` | Clocks, timers, `strftime`, `strptime`. The time zone is UTC |
| `signal.h`, `setjmp.h` | |
| `unistd.h`, `fcntl.h`, `dirent.h`, `glob.h`, `fnmatch.h`, `ftw.h` | Files and processes |
| `regex.h` | Basic and extended regular expressions |
| `pthread.h` | See [Threads](libc-threading.md) |
| `args.h`, `gfx.h`, `audio.h`, `kbd.h`, `mouse.h` | Of Fr OS only: options of [programs](programs.md), and the screen, sound and input |

What is missing is in `TODO.md`.

## System Calls

`syscall.c` has a function `sys_NAME` for each system call. The kernel returns `-errno`, which `check0` turns into `errno` and -1. The functions in the headers are on top of these.

## Streams

A stream has one buffer, for reading or for writing. Output stays in it until it is full, and

- on a terminal, until the end of a line, or until the program reads from the terminal;
- never, if the stream is unbuffered. `stderr` is, but each `fprintf` to it is still one `write`.

`exit` and the end of `main` write what is left, and `_exit` does not. A program that ends its child with `exit` after a `fork` therefore writes twice what was in the buffer before.

Each function has the stream for itself while it runs, also when other threads use it, and `flockfile` keeps it for longer. The locks are only taken once there was a second thread.

## Floating-Point Numbers

`printf` and `strtod` are exact: each digit is right, also with `%.1000f`, and what is read is the closest number, with ties to the even one. They compute with integers of any size when it is necessary.

The functions in `math.h` use the x87 part of the processor, which has 64 bits of precision for the 53 of a `double`. Their results are the closest number except when two are almost equally close: less than 0.51 units in the last place off. Angles are reduced with as many digits of π as they need, so `sin(1e22)` is right too. The `long double` functions have no bits to spare, and can be wrong in the last one or two.

Nothing sets `errno` in `math.h`, which `math_errhandling` says.

## The Start of a Program

The kernel jumps to `_start` in `crt1.c` with the arguments, the environment and the auxiliary vector on the stack (see [ELF Loading](elf-loading.md)). It then

1. copies the thread-local variables of the first thread, and sets the thread pointer (`tls.c`), since `errno` is one of them;
2. calls the constructors;
3. calls `main`, and `exit` with what it returns.

`exit` calls the functions of `atexit`, the last one first, and writes what is left in the streams.

## Tests

`make libc-cases` compares the library with the one of the machine that builds it. The sources are compiled for that machine, with the sanitizers of gcc, and the programs in `tests/libc/` call the functions of both with millions of random arguments. It takes 10 seconds, and `tests/libc_cases.py --seed 7 --rounds 20` does more.

What depends on the kernel is tested in the running system, in `tests/runtime/kernel/test_libc.c` and others there.

## Related Documents

- [ELF Loading](elf-loading.md)
- [Threads](libc-threading.md)
- [Locale](locale.md)
- [malloc](../memory/userspace-malloc.md)
- [Hardened Allocator](../security/hardened-allocator.md)
