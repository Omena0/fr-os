#!/usr/bin/env python3
"""
host_share.py - share directories of the host with the guest, and use them on both sides.

    python3 tests/host_share.py [IMAGE]

Two machines at the same time, both through run.sh:

  share   HOST_DIR is mounted at /host. The host changes files while the guest uses
          them, and the other way round. This is done at the shell prompt.
  root    FS_BUS=9p, so the root filesystem is a directory. build/fs-stress compares
          random operations with a model.

FS_IMAGE has to name a scratch copy of the root image. Exit codes are those of
shell_smoke.py.
"""
import concurrent.futures
import hashlib
import os
import shutil
import stat
import subprocess
import sys

import boot_smoke as boot
import shell_smoke as shell
from shell_smoke import Failure

OPERATIONS = 1500


def write(path, text, mode=0o644):
    with open(path, "w", encoding="utf-8") as f:
        f.write(text)
    os.chmod(path, mode)


def replace(path, text):
    """As editors and compilers do it: a new file takes over the name."""
    write(path + ".new", text)
    os.rename(path + ".new", path)


def need(condition, what):
    if not condition:
        raise Failure(what)


def contents(guest, share):
    """What the host writes is there at once, however it does it."""
    write(f"{share}/note", "first version\n")
    guest.command("cat /host/note", "\nfirst version\n")
    write(f"{share}/note", "the second one is longer\n")
    guest.command("cat /host/note", "\nthe second one is longer\n")
    replace(f"{share}/note", "third\n")
    guest.command("cat /host/note", "\nthird\n")
    os.unlink(f"{share}/note")
    guest.command("cat /host/note", "No such file or directory")
    os.mkdir(f"{share}/note")
    write(f"{share}/note/inside", "a directory now\n")
    guest.command("cat /host/note/inside", "\na directory now\n")


def from_guest(guest, share):
    """And what the guest does is there for the host."""
    data = os.urandom(3_000_000)
    with open(f"{share}/big", "wb") as f:
        f.write(data)
    os.chmod(f"{share}/big", 0o750)
    guest.command("mkdir /host/made")
    guest.command("cp /host/big /tmp/big")
    guest.command("cp /tmp/big /host/made/copy")
    with open(f"{share}/made/copy", "rb") as f:
        need(hashlib.sha256(f.read()).digest() == hashlib.sha256(data).digest(),
             "the copy differs")
    need(os.stat(f"{share}/made/copy").st_mode & 0o777 == 0o750, "cp lost the mode")
    guest.command("rm /host/big")
    need(not os.path.exists(f"{share}/big"), "rm did not remove the file")
    guest.command("rm /host/made")
    need(os.path.exists(f"{share}/made/copy"), "rm removed a directory")
    guest.command("touch /host/touched")
    need(os.path.getsize(f"{share}/touched") == 0, "touch wrote something")


def programs(guest, share):
    """A new build of a program runs without a reboot."""
    for name, want in (("echo", "\none two\n"), ("true", "\n"), ("echo", "\none two\n")):
        shutil.copy(f"filesystem/bin/{name}", f"{share}/program.new")
        os.rename(f"{share}/program.new", f"{share}/program")
        seen = guest.command("/host/program one two", want)
        need(("\none two\n" in shell.plain(seen)) == (name == "echo"),
             f"an old build ran instead of {name}")


def directories(guest, share):
    """The host moves and replaces a directory that the guest is in."""
    os.makedirs(f"{share}/work/deep")
    write(f"{share}/work/deep/old", "old\n")
    guest.command("cd /host/work/deep")
    guest.command("ls", "\nold\n")
    os.rename(f"{share}/work", f"{share}/moved")
    guest.command("ls /host/work", "No such file or directory")
    guest.command("cat /host/moved/deep/old", "\nold\n")
    os.makedirs(f"{share}/work/deep")
    write(f"{share}/work/deep/new", "new\n")
    seen = shell.plain(guest.command("ls /host/work/deep", "\nnew\n"))
    need("\nold\n" not in seen, "the old directory is still there")
    guest.command("cd /host/work/deep")
    guest.command("pwd", "\n/host/work/deep\n")
    guest.command("cat new", "\nnew\n")
    guest.command("cd /")


def links(guest, share):
    """Links are followed by the guest, so they do not lead out of the share."""
    write(f"{share}/target", "through a link\n")
    os.symlink("target", f"{share}/relative")
    os.symlink("/proc/version", f"{share}/outside")
    guest.command("cat /host/relative", "\nthrough a link\n")
    guest.command("cat /host/outside", "\nFr Core version ")


def listings(guest, share):
    """More names than fit in one answer of the server."""
    os.mkdir(f"{share}/many")
    names = [f"{'n' * 40}{i:04}" for i in range(700)]
    for name in names:
        write(f"{share}/many/{name}", "")
    seen = shell.plain(guest.command("ls /host/many"))
    for name in names[::50] + names[-1:]:
        need(name in seen, f"{name} is missing in the list")


def pipes(guest, share):
    """A pipe has its name on the host, but what goes through it stays in the guest."""
    guest.command("mkfifo /host/pipe")
    need(stat.S_ISFIFO(os.stat(f"{share}/pipe").st_mode), "the host has no pipe")
    guest.command("echo through a pipe >/host/pipe & cat /host/pipe", "\nthrough a pipe\n")
    guest.command("rm /host/pipe")


CASES = (contents, from_guest, programs, directories, links, listings, pipes)


def share_machine(image, scratch):
    # A comma in the path has a meaning for QEMU, if run.sh does not take care.
    share = os.path.join(scratch, "share, with a comma")
    os.mkdir(share)
    os.environ["HOST_DIR"] = share
    guest = shell.Guest(image, scratch)
    name = "boot"
    try:
        guest.connect()
        guest.wait_for_shell()
        for case in CASES:
            name = case.__name__
            case(guest, share)
            print(f"host-share: {name} ok", flush=True)
    except (Failure, OSError) as exc:
        raise Failure(f"{name} -- {exc}\n  serial log: {guest.log}") from exc
    finally:
        guest.close()


def root_machine(image, scratch):
    root = os.path.join(scratch, "root")
    shutil.copytree(os.path.join(boot.ROOT, "filesystem"), root)
    shutil.copy2(os.path.join(boot.ROOT, "build", "fs-stress"), f"{root}/bin/fs-stress")
    system, log = os.path.join(scratch, "root.img"), os.path.join(scratch, "root.log")
    shutil.copyfile(image, system)
    env = os.environ | {
        "IMAGE": system, "LOG": log, "HEADLESS": "1", "AUDIO": "0", "RUN_TIMEOUT": "150",
        "TMPDIR": scratch, "FS_BUS": "9p", "FS_DIR": root,
    }
    subprocess.run(["./run.sh", f"init=fs-stress share 1 {OPERATIONS}"], cwd=boot.ROOT,
                   env=env, stdin=subprocess.DEVNULL, stdout=subprocess.DEVNULL,
                   stderr=subprocess.PIPE, check=False)
    with open(log, encoding="utf-8", errors="replace") as f:
        text = f.read()
    if "fs-stress: PASS" not in text:
        raise Failure(f"root -- see {log}\n{text[-600:]}")
    need(os.listdir(f"{root}/stress"), "root -- nothing was written to the directory")
    print("host-share: root ok", flush=True)


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"host-share: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP

    scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"share-{os.getpid()}")
    os.makedirs(scratch)
    failed = False
    with concurrent.futures.ThreadPoolExecutor() as pool:
        for done in [pool.submit(machine, image, scratch)
                     for machine in (share_machine, root_machine)]:
            try:
                done.result()
            except (Failure, OSError) as exc:
                print(f"host-share: FAIL in {exc}", flush=True)
                failed = True
    if failed:
        return boot.EXIT_FAIL
    shutil.rmtree(scratch)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
