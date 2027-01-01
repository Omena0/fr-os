#!/usr/bin/env python3
"""
fs_stress.py - put the ext4 driver under stress, and check the volume with e2fsck.

Needs build/os.img and build/fs-stress; `make fs-stress` builds them. Cases run
several at a time, each in a machine of its own:

  layouts  Random operations in the guest, compared with a model in memory. The volume
           is checked, mounted again, compared again, filled up and emptied. Once for
           each way to format a volume.
  kill     The machine is killed in the middle. What is on the disk then has to be
           right after e2fsck has replayed the journal, and after the guest has.
  power    Every write is recorded. Then the disk is built as it would be if the power
           had failed at some moment: all writes up to the last flush, and any of the
           ones after it. Again both e2fsck and the guest have to cope.

Logs, and the disks of cases that failed, are in build/fs-stress-work.
"""

import argparse
import concurrent.futures
import os
import random
import shutil
import struct
import subprocess
import sys
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
BUILD = os.path.join(ROOT, "build")
WORK = os.path.join(BUILD, "fs-stress-work")

size_mb = 64                    # of a volume; main sets these
machine_arguments = []          # accelerator and processor

LAYOUTS = {
    "default": "",
    "no-journal": "-O ^has_journal",
    "1k-blocks": "-b 1024",
    "2k-blocks": "-b 2048",
    "no-checksums": "-O ^metadata_csum,^64bit",
    "small-inodes": "-I 128",
    "no-tree": "-O ^dir_index",
    "no-flex": "-O ^flex_bg,uninit_bg,^metadata_csum -g 8192",
}


# Less than what the volume of a layout case holds in the end.
SMALL_MEMORY = "48M"


class Failure(Exception):
    pass


def sbin(name):
    path = shutil.which(name, path=os.environ.get("PATH", "") + ":/usr/sbin:/sbin")
    if not path:
        sys.exit(f"fs-stress: {name} not found")
    return path


def path_for(name, suffix):
    return os.path.join(WORK, f"{name}.{suffix}")


def make_image(name, options):
    image = path_for(name, "img")
    subprocess.run([sys.executable, os.path.join(ROOT, "tools/mkext4.py"),
                    os.path.join(WORK, "tree"), "--out", image, "--size-mb", str(size_mb),
                    f"--options={options}"], check=True, stdout=subprocess.DEVNULL)
    return image


# What QEMU gets besides the drive, which has the id "volume", for each kind of disk.
BUSES = {
    "virtio": ("-device", "virtio-blk-pci,drive=volume"),
    "nvme": ("-device", "nvme,serial=volume,drive=volume"),
    "ahci": ("-device", "ich9-ahci,id=ahci0", "-device", "ide-hd,bus=ahci0.0,drive=volume"),
}
bus = "virtio"


def start(name, image, command, write_log=None, memory="1G"):
    """Boot and run a command. Returns the process and the path of the serial log."""
    system = path_for(name, "os")
    shutil.copyfile(os.path.join(BUILD, "os.img"), system)
    log = path_for(name, "log")
    drive = f"file={image},format=raw,if=none,id=volume"
    if write_log:
        open(write_log, "wb").close()
        drive = (f"driver=blklogwrites,file.driver=file,file.filename={image},"
                 f"log.driver=file,log.filename={write_log},if=none,id=volume")
    args = ["qemu-system-x86_64", "-machine", "pc,acpi=off", "-m", memory, "-no-reboot",
            *machine_arguments,
            "-drive", f"file={system},format=raw,if=ide,index=0", "-drive", drive,
            *BUSES[bus],
            "-display", "none", "-serial", f"file:{log}",
            "-fw_cfg", f'name=opt/fr-os/cmdline,string=init="fs-stress {command}"']
    return subprocess.Popen(args, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                            stderr=subprocess.PIPE, text=True), log


def log_text(log):
    with open(log, encoding="utf-8", errors="replace") as f:
        return f.read()


def run(name, image, command, timeout=240, write_log=None, memory="1G"):
    guest, log = start(name, image, command, write_log, memory)
    try:
        _, errors = guest.communicate(timeout=timeout)
    except subprocess.TimeoutExpired:
        guest.terminate()
        guest.communicate()
        raise Failure(f"'{command}' did not end; see {log}") from None
    text = log_text(log)
    if "fs-stress: PASS" not in text:
        lines = [line for line in text.splitlines() if "fs-stress:" in line or "ext4" in line]
        raise Failure(f"'{command}' failed; see {log}\n" + "\n".join(lines[-6:]) + errors)
    return text


def e2fsck(image, recover):
    """Check a volume. With `recover`, first do what is normal after a crash."""
    if recover:
        done = subprocess.run([sbin("e2fsck"), "-p", image], capture_output=True, text=True)
        if done.returncode not in (0, 1):
            raise Failure(f"e2fsck -p {image}: {done.returncode}\n{done.stdout}{done.stderr}")
    done = subprocess.run([sbin("e2fsck"), "-f", "-n", image], capture_output=True, text=True)
    if done.returncode:
        raise Failure(f"e2fsck {image}: {done.returncode}\n{done.stdout[-3000:]}{done.stderr}")


def layout_case(layout, seed, operations):
    name = f"layout-{layout}"
    image = make_image(name, LAYOUTS[layout])
    run(name, image, f"run {seed} {operations}")
    e2fsck(image, False)
    run(name, image, f"check {seed} {operations}")
    e2fsck(image, False)


def memory_case(seed, operations):
    """The files do not fit into memory."""
    name = f"memory-{seed}"
    image = make_image(name, "")
    run(name, image, f"run {seed} {operations}", memory=SMALL_MEMORY)
    e2fsck(image, False)
    run(name, image, f"check {seed} {operations}", memory=SMALL_MEMORY)


def check_crashed(name, image):
    copy = path_for(name, "copy")
    shutil.copyfile(image, copy)
    e2fsck(copy, True)
    run(name, image, "idle")
    e2fsck(image, False)


def kill_case(seed):
    name = f"kill-{seed}"
    image = make_image(name, "")
    rng = random.Random(seed)
    guest, log = start(name, image, f"crash {seed}")
    deadline = time.time() + 60
    while "fs-stress: started" not in log_text(log) if os.path.exists(log) else True:
        if time.time() > deadline or guest.poll() is not None:
            guest.kill()
            raise Failure(f"did not start; see {log}")
        time.sleep(0.05)
    time.sleep(rng.uniform(0.2, 9))
    guest.kill()
    guest.communicate()
    if "FAIL" in log_text(log):
        raise Failure(f"failed before it was killed; see {log}")
    check_crashed(name, image)


# The log of QEMU's blklogwrites, which is that of the Linux target dm-log-writes.
LOG_MAGIC = 0x6A736677736872
LOG_FLUSH, LOG_DISCARD = 1, 4


def read_write_log(path):
    """Returns (flags, offset, place of the data, length) of each write."""
    writes = []
    with open(path, "rb") as f:
        magic, _, count, sector = struct.unpack("<QQQI", f.read(28))
        if magic != LOG_MAGIC:
            raise Failure(f"{path} is not a log of writes")
        place = sector
        for _ in range(count):
            f.seek(place)
            at, length, flags, _ = struct.unpack("<QQQQ", f.read(32))
            place += sector
            writes.append((flags, at * sector, place, length * sector))
            if not flags & LOG_DISCARD:
                place += length * sector
    return writes


def power_case(seed, moments):
    name = f"power-{seed}"
    image = make_image(name, "")
    before, writes_path = path_for(name, "before"), path_for(name, "writes")
    shutil.copyfile(image, before)
    run(name, image, f"run {seed} 700", write_log=writes_path)
    writes = read_write_log(writes_path)
    rng = random.Random(seed)
    flushes = sum(bool(flags & LOG_FLUSH) for flags, *_ in writes)
    if flushes < 10:
        raise Failure(f"only {flushes} flushes in {len(writes)} writes")

    with open(writes_path, "rb") as log:
        for end in sorted(rng.sample(range(1, len(writes)), moments)):
            shutil.copyfile(before, image)
            last_flush = max((i for i in range(end) if writes[i][0] & LOG_FLUSH), default=0)
            with open(image, "r+b") as disk:
                for i in range(end):
                    flags, offset, place, length = writes[i]
                    if flags & LOG_DISCARD or not length or \
                            (i > last_flush and rng.random() < 0.5):
                        continue
                    log.seek(place)
                    disk.seek(offset)
                    disk.write(log.read(length))
            try:
                check_crashed(name, image)
            except Failure as e:
                raise Failure(f"power failed after write {end} of {len(writes)} "
                              f"(last flush {last_flush}): {e}") from None


def discard_images(name):
    """Keep the logs of a case that has passed, and not its disks."""
    for entry in os.scandir(WORK):
        case, _, suffix = entry.name.partition(".")
        if case == name and suffix != "log" and entry.is_file(follow_symlinks=False):
            os.unlink(entry.path)


def prepare():
    os.makedirs(WORK, exist_ok=True)
    tree = os.path.join(WORK, "tree")
    shutil.copytree(os.path.join(ROOT, "filesystem"), tree, dirs_exist_ok=True)
    shutil.copy2(os.path.join(BUILD, "fs-stress"), os.path.join(tree, "bin", "fs-stress"))


def main():
    global size_mb, bus
    parser = argparse.ArgumentParser(description="Stress the ext4 driver.")
    parser.add_argument("--seed", type=int, default=1)
    parser.add_argument("--operations", type=int, default=3000)
    parser.add_argument("--kills", type=int, default=4)
    parser.add_argument("--powers", type=int, default=2)
    parser.add_argument("--moments", type=int, default=6, help="for each power case")
    parser.add_argument("--layouts", default=",".join(LAYOUTS))
    parser.add_argument("--bus", choices=BUSES, default=bus, help="how the volume is attached")
    parser.add_argument("--jobs", type=int, default=max(1, (os.cpu_count() or 2) // 2))
    parser.add_argument("--emulate", action="store_true", help="do not use KVM")
    parser.add_argument("--cpu", help="as for QEMU's -cpu; 'max,-sse4.2' has no "
                                      "instruction for the checksums")
    parser.add_argument("--size-mb", type=int, default=size_mb, help="of each volume, "
                        "which a layout case fills")
    args = parser.parse_args()
    size_mb, bus = args.size_mb, args.bus
    kvm = not args.emulate and os.access("/dev/kvm", os.R_OK | os.W_OK)
    machine_arguments.extend(["-accel", "kvm" if kvm else "tcg", "-cpu", args.cpu or "max"])
    prepare()

    cases = {}
    for layout in filter(None, args.layouts.split(",")):
        cases[f"layout {layout}"] = (layout_case, layout, args.seed, args.operations)
    cases[f"memory {args.seed}"] = (memory_case, args.seed, args.operations)
    for i in range(args.kills):
        cases[f"kill {args.seed + i}"] = (kill_case, args.seed + i)
    for i in range(args.powers):
        cases[f"power {args.seed + i}"] = (power_case, args.seed + i, args.moments)

    failed = 0
    with concurrent.futures.ThreadPoolExecutor(args.jobs) as pool:
        running = {pool.submit(*case): name for name, case in cases.items()}
        for done in concurrent.futures.as_completed(running):
            try:
                done.result()
                discard_images(running[done].replace(" ", "-"))
                print(f"fs-stress: {running[done]}: ok", flush=True)
            except Failure as e:
                failed += 1
                print(f"fs-stress: {running[done]}: FAIL -- {e}", flush=True)
    print(f"fs-stress: {len(cases) - failed} of {len(cases)} cases passed")
    return 1 if failed else 0


if __name__ == "__main__":
    sys.exit(main())
