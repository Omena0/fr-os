#!/usr/bin/env python3
"""
mount_disks.py - mount more disks in the guest, and check on the host what is on them.

    python3 tests/mount_disks.py [IMAGE]

The guest has an ext4 disk, a FrFS disk and one with nothing on it. It is stopped without
a shutdown, so what is on the disks is what umount wrote.

FS_IMAGE has to name a scratch copy of the root image. Exit codes are those of
shell_smoke.py.
"""
import os
import shutil
import subprocess
import sys

import boot_smoke as boot
import shell_smoke as shell
from shell_smoke import Failure

PATH = os.environ.get("PATH", "") + ":/usr/sbin:/sbin"


def tool(*command):
    done = subprocess.run(command, cwd=boot.ROOT, env=os.environ | {"PATH": PATH},
                          capture_output=True, text=True, check=False)
    if done.returncode:
        raise Failure(f"{' '.join(command)}:\n{done.stdout}{done.stderr}")
    return done.stdout


def quiet(guest, line):
    """Run a command that prints nothing when it works."""
    seen = guest.command(line)
    lines = [text for text in seen.split("\n") if text.strip()]
    if len(lines) > 2:      # the command itself and the next prompt
        raise Failure(f"{line!r} printed {seen!r}")


def contents(guest):
    """Files are there while the disk is mounted, and after it is mounted again."""
    quiet(guest, "mkdir /disk")
    guest.command("cat /disk/note", "No such file")
    quiet(guest, "mount /dev/vdb /disk")
    guest.command("cat /disk/note", "\nfrom the host\n")
    quiet(guest, "mkdir /disk/made")
    quiet(guest, "cp /bin/echo /disk/made/echo")
    guest.command("/disk/made/echo it runs", "\nit runs\n")
    guest.command("df /disk", "/disk\n")
    quiet(guest, "umount /disk")
    guest.command("cat /disk/note", "No such file")
    quiet(guest, "mount -t ext4 /dev/vdb /disk")
    guest.command("/disk/made/echo it still runs", "\nit still runs\n")


def busy(guest):
    """A disk in use is not unmounted, and not written past the filesystem."""
    quiet(guest, "cd /disk/made")
    guest.command("umount /disk", "busy")
    quiet(guest, "cd /")
    guest.command("cp /bin/echo /dev/vdb", "busy")
    guest.command("mount /dev/vdd /disk/made", "Invalid argument")
    quiet(guest, "umount /disk")


def read_only(guest):
    quiet(guest, "mount -r /dev/vdb /disk")
    guest.command("touch /disk/early", "Read-only")
    quiet(guest, "mount -o remount,rw /disk")
    quiet(guest, "touch /disk/late")
    quiet(guest, "mount -o remount,ro /disk")
    guest.command("touch /disk/early", "Read-only")
    quiet(guest, "umount /disk")


def places(guest):
    """One disk in two places: it is in use until the last of them is gone."""
    quiet(guest, "mkdir /second")
    quiet(guest, "mount /dev/vdb /disk")
    quiet(guest, "mount -o bind /disk/made /second")
    quiet(guest, "umount /disk")
    quiet(guest, "touch /second/bound")
    quiet(guest, "umount /second")


def frfs(guest):
    quiet(guest, "mount /dev/vdc /disk")
    guest.command("cat /disk/note", "\nfrom the host\n")
    quiet(guest, "cp /bin/echo /disk/echo")
    quiet(guest, "umount /disk")
    quiet(guest, "mount /dev/vdc /disk")
    guest.command("/disk/echo it runs", "\nit runs\n")
    quiet(guest, "umount /disk")


def share(guest):
    """The directory of the host goes and comes back as well."""
    guest.command("cat /host/note", "\nfrom the host\n")
    quiet(guest, "umount /host")
    guest.command("cat /host/note", "No such file")
    quiet(guest, "mount -t 9p host /host")
    guest.command("cat /host/note", "\nfrom the host\n")


CASES = (contents, busy, read_only, places, frfs, share)


def check_ext4(image):
    """umount left nothing to do for the journal, and everything is on the disk."""
    if "needs_recovery" in tool("dumpe2fs", "-h", image):
        raise Failure("the journal was not emptied")
    tool("e2fsck", "-fn", image)
    names = tool("debugfs", "-R", "ls -p /", image) + tool("debugfs", "-R", "ls -p /made", image)
    for name, want in (("note", True), ("late", True), ("echo", True), ("bound", True),
                       ("early", False)):
        if (f"/{name}/" in names) != want:
            raise Failure(f"{name} is {'missing' if want else 'there'}:\n{names}")


def run(image, scratch, allow_tcg):
    source = os.path.join(scratch, "source")
    os.mkdir(source)
    with open(f"{source}/note", "w", encoding="utf-8") as f:
        f.write("from the host\n")
    disks = [os.path.join(scratch, f"{name}.img") for name in ("ext4", "frfs", "empty")]
    tool("python3", "tools/mkext4.py", source, "--out", disks[0], "--size-mb", "16")
    tool("python3", "tools/mkfs.py", source, "--out", disks[1], "--size-mb", "16")
    with open(disks[2], "wb") as f:
        f.truncate(1 << 20)
    os.environ |= {"DISKS": ":".join(disks), "HOST_DIR": source}

    guest = shell.Guest(image, scratch, allow_tcg)
    name = "boot"
    try:
        guest.connect()
        guest.expect("EOF to stop")
        guest.expect("\n" + shell.PROMPT)
        for case in CASES:
            name = case.__name__
            case(guest)
            print(f"mount-disks: {name} ok", flush=True)
    except (Failure, OSError) as exc:
        raise Failure(f"{name} -- {exc}\n  serial log: {guest.log}") from exc
    finally:
        guest.close()
    check_ext4(disks[0])
    tool("python3", "tools/fsck_image.py", disks[1])
    print("mount-disks: the disks are ok", flush=True)


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"mount-disks: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP

    scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"mount-{os.getpid()}")
    os.makedirs(scratch)
    try:
        run(image, scratch, not kvm)
    except (Failure, OSError) as exc:
        print(f"mount-disks: FAIL in {exc}", flush=True)
        return boot.EXIT_FAIL
    shutil.rmtree(scratch)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
