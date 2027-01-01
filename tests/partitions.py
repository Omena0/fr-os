#!/usr/bin/env python3
"""Disks with partitions, and the root filesystem on one.

usage: partitions.py [os.img]   (FS_IMAGE is the root filesystem)
"""
import os
import shutil
import subprocess
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import boot_smoke as boot  # noqa: E402
from mount_disks import PATH, quiet, tool  # noqa: E402
from shell_smoke import PROMPT, Failure, Guest  # noqa: E402

SECTOR = 512
MIB = 1024 * 1024


def divide(path, table, size):
    with open(path, "wb") as f:
        f.truncate(size)
    done = subprocess.run(["sfdisk", "-q", path], input=table, text=True, capture_output=True,
                          env=os.environ | {"PATH": PATH}, check=False)
    if done.returncode:
        raise Failure(f"sfdisk: {done.stderr}")


def put(path, start, content):
    """Copy a file into a disk, from a sector on."""
    with open(content, "rb") as source, open(path, "r+b") as disk:
        disk.seek(start * SECTOR)
        shutil.copyfileobj(source, disk)


def volume(scratch, name):
    """An ext4 volume of 8 MiB, with its name in a file."""
    path, tree = os.path.join(scratch, name + ".ext4"), os.path.join(scratch, "tree")
    os.makedirs(tree, exist_ok=True)
    with open(os.path.join(tree, "note"), "w") as f:
        f.write(f"this is {name}\n")
    tool("mkfs.ext4", "-q", "-F", "-d", tree, path, "8M")
    return path


def boot_guest(image, scratch, *words, **settings):
    guest = Guest(image, scratch, *words, **settings)
    guest.connect()
    guest.expect("EOF to stop")
    guest.expect("\n" + PROMPT)
    return guest


def tables(image, scratch):
    """vdb has an MBR, vdc a GPT, and vdd a GPT whose first table is damaged."""
    mbr, gpt, damaged = (os.path.join(scratch, n) for n in ("mbr", "gpt", "damaged"))
    divide(mbr, "label: dos\nstart=2048, size=16384\nstart=18432, size=40960, type=5\n"
                "start=20480, size=16384, type=83\n", 40 * MIB)
    for part, start in (("one", 2048), ("five", 20480)):
        put(mbr, start, volume(scratch, part))
    for path, name in ((gpt, "good"), (damaged, "backup")):
        divide(path, "label: gpt\nstart=2048, size=16384\nstart=20480, size=16384\n", 24 * MIB)
        put(path, 20480, volume(scratch, name))
    with open(damaged, "r+b") as f:
        f.seek(2 * SECTOR + 40)         # the last sector of the first partition
        f.write(b"\xff")
    disk = os.path.join(scratch, "fs.img")
    shutil.copyfile(os.environ["FS_IMAGE"], disk)
    guest = boot_guest(image, scratch, FS_IMAGE=disk, DISKS=f"{mbr}:{gpt}:{damaged}")
    try:
        seen = guest.command("cat /proc/partitions").split()
        names = [word for word in seen if word.startswith("vd")]
        want = ["vda", "vdb", "vdb1", "vdb5", "vdc", "vdc1", "vdc2", "vdd", "vdd1", "vdd2"]
        if names != want:
            raise Failure(f"the partitions are {names}")
        quiet(guest, "mkdir /part")
        quiet(guest, "mkdir /other")
        for name, note in (("vdb1", "one"), ("vdb5", "five"), ("vdc2", "good"),
                           ("vdd2", "backup")):
            quiet(guest, f"mount /dev/{name} /part")
            guest.command("cat /part/note", f"\nthis is {note}\n")
            quiet(guest, "cp /bin/echo /part/echo")
            quiet(guest, "umount /part")
        # A disk is in use when a partition of it is, but another partition is not.
        quiet(guest, "mount /dev/vdb1 /part")
        guest.command("cp /bin/echo /dev/vdb", "busy")
        guest.command("cp /bin/echo /dev/vdb1", "busy")
        quiet(guest, "mount /dev/vdb5 /other")
        guest.command("/other/echo it runs", "\nit runs\n")
        quiet(guest, "umount /other")
        quiet(guest, "umount /part")
    finally:
        guest.close()
    for path, starts in ((mbr, (2048, 20480)), (gpt, (20480,)), (damaged, (20480,))):
        for start in starts:
            part = os.path.join(scratch, "part")
            with open(path, "rb") as source, open(part, "wb") as f:
                source.seek(start * SECTOR)
                f.write(source.read(8 * MIB))
            tool("e2fsck", "-fn", part)


def root(image, scratch):
    """A partition is the root only if somebody says so."""
    disk, size = os.path.join(scratch, "root"), os.path.getsize(os.environ["FS_IMAGE"])
    divide(disk, f"label: gpt\nstart=2048, size={size // SECTOR}\n", size + 4 * MIB)
    put(disk, 2048, os.environ["FS_IMAGE"])
    guest = boot_guest(image, scratch, "root=/dev/vda1", FS_IMAGE=disk)
    try:
        guest.command("cat /proc/mounts", "/dev/vda1 / ext4 rw")
        quiet(guest, "cp /bin/echo /written")
    finally:
        guest.close()
    guest = boot_guest(image, scratch, "root=vda1", "ro", FS_IMAGE=disk)
    try:
        guest.command("cat /proc/mounts", "/dev/vda1 / ext4 ro")
        guest.command("touch /new", "Read-only")
    finally:
        guest.close()
    with open(disk, "rb") as f:
        before = f.read()
    guest = boot_guest(image, scratch, FS_IMAGE=disk)
    try:
        # There are only the programs of the initrd.
        seen = guest.command("ls /bin")
        if "showkey" in seen:
            raise Failure("a partition was mounted that nobody asked for")
    finally:
        guest.close()
    with open(disk, "rb") as f:
        if f.read() != before:
            raise Failure("a partition was written that nobody asked for")


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"partitions: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"partitions-{os.getpid()}")
    os.makedirs(scratch)
    try:
        for case in (tables, root):
            case(image, scratch)
            print(f"partitions: {case.__name__} ok", flush=True)
    except (Failure, OSError) as exc:
        print(f"partitions: FAIL -- {exc}", flush=True)
        return boot.EXIT_FAIL
    shutil.rmtree(scratch)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
