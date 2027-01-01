#!/usr/bin/env python3
"""Plug USB disks into the guest and pull them out, and check on the host what is on them.

usage: usb_disks.py [os.img]   (FS_IMAGE is the root filesystem)
"""
import os
import re
import shutil
import sys
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import boot_smoke as boot  # noqa: E402
from input_smoke import Monitor  # noqa: E402
from mount_disks import quiet, tool  # noqa: E402
from shell_smoke import PROMPT, Failure, Guest  # noqa: E402

TIMEOUT = 15


class Disks:
    def __init__(self, guest, monitor, scratch):
        self.guest, self.monitor, self.scratch = guest, monitor, scratch
        self.count = 0
        self.nodes = {}

    def make(self, name, *options):
        """An ext4 volume with a file."""
        path, tree = os.path.join(self.scratch, name), os.path.join(self.scratch, "tree")
        os.makedirs(tree, exist_ok=True)
        with open(os.path.join(tree, "note"), "w") as f:
            f.write("from the host\n")
        tool("mkfs.ext4", "-q", "-F", "-d", tree, *options, path, "16M")
        return path

    def plug(self, path, read_only=False, errors=None, **settings):
        """Returns the name of the device for QEMU, when the guest has found it."""
        self.count += 1
        name, node = f"stick{self.count}", f"node{self.count}"
        before = self.names()
        file = {"driver": "file", "filename": path}
        if errors:
            file = {"driver": "blkdebug", "image": file, "inject-error": errors}
        self.monitor.command("blockdev-add", **{
            "node-name": node, "driver": "raw", "read-only": read_only, "file": file})
        self.monitor.command("device_add", driver="usb-storage", id=name, bus="usb.0",
                             drive=node, **settings)
        self.nodes[name] = node
        self.wait(lambda: self.names() != before, "a disk that was plugged in was not found")
        return name

    def pull(self, name):
        before = self.guest.command("lsusb").count("usb-storage")
        self.monitor.command("device_del", id=name)
        self.wait(lambda: self.guest.command("lsusb").count("usb-storage") < before,
                  "a disk that was pulled out is still there")

        def closed():
            try:
                self.monitor.command("blockdev-del", **{"node-name": self.nodes[name]})
            except Failure:
                return False
            return True
        self.wait(closed, "QEMU keeps the disk")

    def names(self):
        return set(re.findall(r"\bsd[a-z]\b", self.guest.command("ls /dev")))

    @staticmethod
    def wait(test, what):
        deadline = time.time() + TIMEOUT
        while not test():
            if time.time() > deadline:
                raise Failure(what)
            time.sleep(0.1)


def files(disks):
    """What is written is there after the disk was somewhere else."""
    guest, path = disks.guest, disks.make("files.img")
    stick = disks.plug(path)
    quiet(guest, "mount /dev/sda /usb")
    guest.command("cat /usb/note", "\nfrom the host\n")
    quiet(guest, "cp /bin/paint /usb/paint")
    quiet(guest, "umount /usb")
    disks.pull(stick)
    tool("e2fsck", "-fn", path)
    copy = os.path.join(disks.scratch, "paint")
    tool("debugfs", "-R", f"dump /paint {copy}", path)
    with open(copy, "rb") as a, open(os.path.join(boot.ROOT, "filesystem/bin/paint"), "rb") as b:
        if a.read() != b.read():
            raise Failure("the file on the disk is not what was copied")
    stick = disks.plug(path)
    quiet(guest, "mount /dev/sda /usb")
    quiet(guest, "cp /usb/paint /tmp/paint")
    quiet(guest, "umount /usb")
    disks.pull(stick)


def in_use(disks):
    """Pulled out while it is mounted: errors, and nothing else."""
    guest = disks.guest
    stick = disks.plug(disks.make("used.img"))
    quiet(guest, "mount /dev/sda /usb")
    guest.command("rmmod usbstorage", "busy")
    disks.pull(stick)
    guest.command("cat /usb/note", "/usb/note: ")
    guest.command("cp /bin/echo /usb/echo", "/usb/echo: ")
    # Another one is not taken for it.
    other = disks.plug(disks.make("other.img"))
    if disks.names() != {"sdb"}:
        raise Failure(f"the second disk is {disks.names()}")
    guest.command("umount /usb")
    quiet(guest, "mount /dev/sdb /usb")
    guest.command("cat /usb/note", "\nfrom the host\n")
    quiet(guest, "umount /usb")
    disks.pull(other)


def large_blocks(disks):
    guest, path = disks.guest, disks.make("large.img", "-b", "4096")
    stick = disks.plug(path, logical_block_size=4096, physical_block_size=4096)
    quiet(guest, "mount /dev/sda /usb")
    guest.command("cat /usb/note", "\nfrom the host\n")
    quiet(guest, "cp /bin/echo /usb/echo")
    guest.command("/usb/echo it runs", "\nit runs\n")
    quiet(guest, "umount /usb")
    disks.pull(stick)
    tool("e2fsck", "-fn", path)


def protected(disks):
    guest = disks.guest
    stick = disks.plug(disks.make("protected.img"), read_only=True)
    quiet(guest, "mount /dev/sda /usb")
    guest.command("cat /usb/note", "\nfrom the host\n")
    guest.command("touch /usb/new", "Read-only")
    quiet(guest, "umount /usb")
    disks.pull(stick)


def errors(disks):
    """A read that fails once is tried again."""
    guest = disks.guest
    stick = disks.plug(disks.make("errors.img"),
                       errors=[{"event": "none", "iotype": "read", "sector": 2, "once": True}])
    quiet(guest, "mount /dev/sda /usb")
    guest.command("cat /usb/note", "\nfrom the host\n")
    quiet(guest, "umount /usb")
    disks.pull(stick)


CASES = (("files", files), ("pulled out while in use", in_use), ("large blocks", large_blocks),
         ("write protection", protected), ("read errors", errors))


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"usb disks: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"usb-{os.getpid()}")
    os.makedirs(scratch)
    disk, qmp = os.path.join(scratch, "fs.img"), os.path.join(scratch, "qmp")
    shutil.copyfile(os.environ["FS_IMAGE"], disk)
    guest = Guest(image, scratch, FS_IMAGE=disk, QMP=qmp)
    name = "start"
    try:
        guest.connect()
        guest.expect("EOF to stop")
        guest.expect("\n" + PROMPT)
        quiet(guest, "mkdir /usb")
        disks = Disks(guest, Monitor(qmp), scratch)
        for name, case in CASES:
            case(disks)
            print(f"usb disks: {name} ok", flush=True)
    except (Failure, OSError) as exc:
        print(f"usb disks: {name}: FAIL -- {exc}", flush=True)
        return boot.EXIT_FAIL
    finally:
        guest.close()
    shutil.rmtree(scratch)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
