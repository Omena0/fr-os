# Programs from Elsewhere (Ports)

Programs that were written for other systems run on Fr OS once they are compiled with its C library. There is no binary compatibility with Linux: a Linux program does not start here, and a program for Fr OS says so and ends when it is started on Linux.

```sh
tools/port.py list
tools/port.py build lua dash    # and install them in filesystem/
make                            # packs them into the root filesystem
./run.sh
```

| Port | What it is |
|---|---|
| `bash` | The shell of GNU 5.2, with readline, job control and process substitution. Without `/dev/tcp`, as there is no network |
| `dash` | The Debian Almquist shell. It can be the shell of a user in `/etc/passwd` |
| `lua` | The Lua language. It passes its own test suite |

They are not part of `make`, since their sources are downloaded, and are not in the release.

## `fr-cc`

`tools/fr-cc` is `gcc` with the headers and the library of Fr OS in place of those of the host. It can compile a single file:

```sh
make libc
tools/fr-cc -O2 hello.c -o host/hello       # /host/hello in the running system
```

and it can be the `CC` of a makefile or a `configure` script. It defines `__fros__`, and not `__linux__`. Libraries such as `-lm` are empty, because everything is in the C library. `-shared` is an error.

`configure` has to be told that it is compiling for another system, with both `--build` and `--host`. With `--host` alone it starts the programs that it compiles, to find out.

## A New Port

A port is a directory in `ports/` with

- `port`, which has lines `key = value`: `version`, `about`, `url`, `sha256`, and `needs` if there are other ports that have to be built first. `$version` in the address is replaced.
- `build`, a shell script that runs in the directory of the sources, and ends at the first command that fails. It installs the files in `$DESTDIR`, as `$DESTDIR/bin/NAME` and so on.
- `*.patch`, changes to the sources, in the order of their names.
- `test`, a script that runs in Fr OS, and `expected`, what it prints. Make `expected` with the same version of the program on Linux, and with `TZ=UTC`, not with its output in Fr OS.

The script can use `$CC`, `$AR`, `$RANLIB`, `$JOBS`, `$BUILD` and `$HOST` for `configure`, `$VERSION`, `$PORT` for the directory of the port, and `$SYSROOT`, where a library can leave its headers and archives for other ports.

Downloads are kept in `build/ports/downloads/`, and are only used if their SHA-256 is right. Each build starts with new sources, so that programs are never linked with an old C library. Its output is in `build/ports/NAME/log`.

If something does not compile, it is usually because the C library lacks a function. Add it there, and a test in `tests/libc/`, before you patch the program.

`make ports-test` builds all ports with the present C library, without installing them, and runs these tests. Run it after larger changes in the C library or in the handling of processes and signals.

## Related Documents

- [C Library](libc.md)
- [Programs](programs.md)
- [Host Share](../filesystem/host-share.md)
