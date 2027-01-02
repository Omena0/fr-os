#!/usr/bin/env python3
"""Compare the speed of Fr OS with that of Linux. See docs/src/build/benchmarks.md.

    tools/bench.py [--kernel /boot/vmlinuz-...] [--json FILE] [-- ARGUMENTS OF bench]

The same program, src/userspace/bench/bench.c, runs in Fr OS and in Linux, each with its own C
library, in the same kind of virtual machine with one processor. The Linux is the kernel of this
machine, with nothing else in it. It runs twice: as it is, and with mitigations=off, because Fr OS
does nothing against the faults of processors either. The machines run one after the other.
"""
import argparse
import glob
import gzip
import json
import os
import re
import shutil
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "tests"))

import boot_smoke as boot                       # noqa: E402
from shell_smoke import Failure, Guest          # noqa: E402

LINE = re.compile(r"^([a-z0-9_-]+) +([0-9.]+) (ns|MB/s)\r?$", re.MULTILINE)
SOURCES = ("src/userspace/bench/bench.c", "src/libc/src/args.c")
MEMORY = "1024"
TIMEOUT = 100


def cpio(files):
    """An archive in the format that Linux unpacks as its first root: {name: (mode, data)}."""
    archive = bytearray()
    entries = list(files.items()) + [("TRAILER!!!", (0, b""))]
    for number, (name, (mode, data)) in enumerate(entries, 1):
        fields = (number, mode, 0, 0, 1, 0, len(data), 0, 0, 0, 0, len(name) + 1, 0)
        archive += b"070701" + b"".join(b"%08X" % field for field in fields)
        archive += name.encode() + b"\0"
        archive += bytes(-len(archive) % 4)
        archive += data
        archive += bytes(-len(archive) % 4)
    return gzip.compress(bytes(archive), 1)


def compile_for_linux(directory):
    """Returns the archive with both programs."""
    include = os.path.join(directory, "include")
    os.makedirs(include)
    shutil.copy(os.path.join(ROOT, "src/libc/include/args.h"), include)
    files = {}
    for name, sources in (("bench", SOURCES), ("init", ("tools/bench_init.c",))):
        program = os.path.join(directory, name)
        subprocess.run(["gcc", "-O2", "-static", "-D_GNU_SOURCE", "-I", include, "-o", program,
                        *(os.path.join(ROOT, source) for source in sources)], check=True)
        with open(program, "rb") as file:
            files[name] = (0o100755, file.read())
    archive = os.path.join(directory, "initramfs")
    with open(archive, "wb") as file:
        file.write(cpio(files))
    return archive


def copy_of_disk(directory):
    """Both systems get the same root filesystem of Fr OS as their disk."""
    path = os.path.join(directory, "disk.img")
    subprocess.run(["cp", "--sparse=always", os.path.join(ROOT, "build/fs.img"), path], check=True)
    return path


def run_linux(directory, kernel, archive, arguments, *words):
    command = ["qemu-system-x86_64", "-enable-kvm", "-cpu", "host", "-machine", "pc,acpi=off",
               "-smp", "1", "-m", MEMORY, "-display", "none", "-no-reboot", "-serial", "stdio",
               "-monitor", "none", "-kernel", kernel, "-initrd", archive,
               "-drive", f"file={copy_of_disk(directory)},format=raw,if=virtio",
               "-append", " ".join(("console=ttyS0", "quiet", "panic=-1", *words, "--",
                                    "--disk", "/disk", *arguments))]
    process = subprocess.Popen(command, stdin=subprocess.DEVNULL, stdout=subprocess.PIPE,
                               stderr=subprocess.STDOUT)
    # Without ACPI it cannot turn itself off, so QEMU is stopped when the last line is there.
    output = b""
    deadline = time.time() + TIMEOUT
    os.set_blocking(process.stdout.fileno(), False)
    try:
        while b"bench: finished" not in output:
            output += process.stdout.read() or b""
            if process.poll() is not None or time.time() > deadline:
                raise Failure("Linux did not finish: " + output.decode("utf-8", "replace")[-1500:])
            time.sleep(0.05)
    finally:
        process.terminate()
        process.wait()
    return output.decode("utf-8", "replace")


def run_fr_os(directory, arguments):
    guest = Guest(os.path.join(ROOT, "build/os.img"), directory, SMP="1", MEM=MEMORY,
                  FS_IMAGE=copy_of_disk(directory), HOST_DIR="")
    try:
        guest.connect()
        guest.wait_for_shell()
        guest.send(" ".join(("bench --disk /root", *arguments)) + "; echo finished\n")
        deadline = time.time() + TIMEOUT
        while True:
            try:
                return guest.expect("\nfinished\n")
            except Failure:
                if time.time() > deadline:
                    raise
    finally:
        guest.close()


def read_results(output):
    results = {name: (float(value), unit) for name, value, unit in LINE.findall(output)}
    if not results:
        raise Failure("no results in " + output[-1500:])
    return results


def factor(ours, theirs, unit):
    """How many times faster ours is."""
    return ours / theirs if unit == "MB/s" else theirs / ours


def show(results):
    """The last column compares with the faster Linux."""
    names = list(results)
    print(f"{'':20}" + "".join(f"{name:>18}" for name in names) + f"{'Fr OS is':>18}")
    for name, (ours, unit) in results[names[0]].items():
        row = [results[system].get(name) for system in names]
        cells = "".join(f"{value[0]:>12,.{0 if unit == 'MB/s' else 1}f} {unit:5}" if value
                        else f"{'-':>18}" for value in row)
        others = [factor(ours, value[0], unit) for value in row[1:] if value]
        times = min(others, default=1)
        verdict = ("the same" if 0.95 < times < 1.05 else
                   f"{times:.1f}x as fast" if times >= 1 else f"{1 / times:.1f}x slower")
        print(f"{name:20}{cells}{verdict:>18}")


def find_kernel():
    """The one that runs here, or any other. Their names differ between distributions."""
    found = [path for path in sorted(glob.glob("/boot/vmlinuz*")) if os.access(path, os.R_OK)]
    return next((path for path in found if path.endswith(os.uname().release)),
                found[0] if found else None)


def main():
    parser = argparse.ArgumentParser(description="Compare the speed of Fr OS with that of Linux.")
    parser.add_argument("--kernel", default=None,
                        help="the Linux to compare with, which needs virtio_blk and ext4 built in")
    parser.add_argument("--json", metavar="FILE", help="also write the results there")
    parser.add_argument("arguments", nargs="*", help="for bench, such as --only pipe")
    options = parser.parse_args()
    kvm, why = boot.kvm_expected()
    if not kvm:
        print(f"bench: SKIP -- {why}")
        return boot.EXIT_SKIP
    options.kernel = options.kernel or find_kernel()
    if not options.kernel:
        print("bench: there is no kernel that can be read in /boot: use --kernel", file=sys.stderr)
        return boot.EXIT_FAIL
    directory = os.path.join(boot.scratch_dir(ROOT), f"bench-{os.getpid()}")
    os.makedirs(directory)
    try:
        archive = compile_for_linux(directory)
        results = {
            "Fr OS": run_fr_os(directory, options.arguments),
            "Linux": run_linux(directory, options.kernel, archive, options.arguments),
            "no mitigations": run_linux(directory, options.kernel, archive,
                                             options.arguments, "mitigations=off"),
        }
        results = {name: read_results(output) for name, output in results.items()}
    except (Failure, OSError, subprocess.CalledProcessError) as exc:
        print(f"bench: FAIL -- {exc}", file=sys.stderr)
        return boot.EXIT_FAIL
    finally:
        shutil.rmtree(directory)
    show(results)
    if options.json:
        with open(options.json, "w", encoding="utf-8") as file:
            json.dump(results, file, indent=1)
    return 0


if __name__ == "__main__":
    sys.exit(main())
