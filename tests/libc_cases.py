#!/usr/bin/env python3
"""Compare Fr Libc with the C library of this machine, without booting anything.

The sources of Fr Libc are compiled with their own headers and with the sanitizers of gcc, and
all names in them get the prefix fr_. Each program in tests/libc/ then calls the functions of
both libraries with the same random arguments.

    tests/libc_cases.py [--seed N] [--rounds FACTOR] [PROGRAM...]
"""
import argparse
import concurrent.futures
import os
import subprocess
import sys

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
OUT = os.path.join(ROOT, "build", "libc-cases")
SOURCES = """ctype errno format_float locale math memory mktemp multibyte printf scanf stdio stdio_line
    stdio_memory stdio_open strftime string string_more strptime strtod time_fmt utf8
    wcs wctype wide_stdio""".split()
# What a program does in a round, and so how many of them take about five seconds.
PROGRAMS = {"blocks": 200000, "heap": 2000000, "numbers": 60000, "math": 60000, "streams": 200000, "text": 200000, "times": 500000}


def run(*command):
    subprocess.run(command, check=True, cwd=ROOT)


def output(*command):
    return subprocess.run(command, check=True, cwd=ROOT, capture_output=True, text=True).stdout


def add_prefix(prefix, objects):
    """Every global name in the object files gets it."""
    names = os.path.join(OUT, prefix + "names")
    with open(names, "w") as file:
        for line in output("nm", "-gP", "--defined-only", *objects).splitlines():
            words = line.split()
            if len(words) > 2 and "asan" not in words[0]:
                file.write("%s %s%s\n" % (words[0], prefix, words[0]))
    for path in objects:
        run("objcopy", "--redefine-syms=" + names, path)


def build_kernel_strings():
    """The same functions of the kernel start with kernel_. Returns the object file."""
    path = os.path.join(OUT, "kstring.o")
    run("gcc", "-std=gnu11", "-O2", "-g", "-ffreestanding", "-fno-builtin", "-nostdinc",
        "-mgeneral-regs-only", "-isystem", output("gcc", "-print-file-name=include").strip(),
        "-Isrc/kernel/include", "-Isrc/include", "-c", "src/kernel/core/kstring.c", "-o", path)
    add_prefix("kernel_", [path])
    return path


def build_library(sources, directory):
    """Returns the object files, in which every global name starts with fr_."""
    os.makedirs(os.path.join(OUT, directory), exist_ok=True)
    include = output("gcc", "-print-file-name=include").strip()
    objects = {source: os.path.join(OUT, directory, source + ".o") for source in sources}

    def compile_source(source):
        # The sanitizers would not see much in math.c, and make it ten times slower.
        sanitize = [] if source == "math" else ["-fsanitize=address,undefined"]
        run("gcc", "-std=gnu11", "-O1", "-g", "-ffreestanding", "-fno-builtin", "-nostdinc",
            "-fno-stack-protector", *sanitize, "-isystem", include, "-Isrc/libc/include",
            "-Isrc/include", "-c", "src/libc/src/%s.c" % source, "-o", objects[source])

    with concurrent.futures.ThreadPoolExecutor(os.cpu_count()) as pool:
        list(pool.map(compile_source, sources))
    add_prefix("fr_", objects.values())
    return list(objects.values())


def compare(program, objects, seed, rounds):
    path = os.path.join(OUT, program)
    run("gcc", "-std=gnu11", "-O1", "-g", "-Wall", "-Wno-format", "-Wno-format-security",
        "-fno-builtin", "-U_FORTIFY_SOURCE", "-fsanitize=address,undefined",
        "tests/libc/%s.c" % program, *objects, "-lm", "-o", path)
    return subprocess.run([path, str(seed), str(rounds)], cwd=ROOT, capture_output=True,
                          text=True, errors="replace", timeout=600)


def main():
    parser = argparse.ArgumentParser(description=__doc__.splitlines()[0])
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--rounds", type=float, default=1, help="how many times the usual number")
    parser.add_argument("programs", nargs="*", metavar="PROGRAM", help=", ".join(PROGRAMS))
    options = parser.parse_args()
    programs = options.programs or list(PROGRAMS)
    if not set(programs) <= set(PROGRAMS):
        parser.error("the programs are " + ", ".join(PROGRAMS))

    os.makedirs(OUT, exist_ok=True)
    objects = build_library(SOURCES, "library") + [build_kernel_strings()]
    # The others use malloc() of this machine, where the sanitizers see every mistake.
    heap = build_library(["malloc", "errno"], "heap-library")
    failed = False
    with concurrent.futures.ThreadPoolExecutor() as pool:
        results = {name: pool.submit(compare, name, heap if name == "heap" else objects,
                                     options.seed,
                                     int(PROGRAMS[name] * options.rounds)) for name in programs}
        for name, result in results.items():
            result = result.result()
            lines = (result.stdout + result.stderr).splitlines()
            if result.returncode == 77:
                print("libc-cases: %s: SKIPPED, %s" % (name, lines[-1]))
                continue
            failed |= result.returncode != 0
            print("libc-cases: %s: %s" % (name, lines[-1] if lines else "no output"))
            if result.returncode:
                print("\n".join(lines[:60]))
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
