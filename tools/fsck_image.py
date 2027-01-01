#!/usr/bin/env python3
"""
fsck_image.py - check a filesystem image that the guest has written.

Exits with 0 if it is consistent. FrFS is checked by fsck_frfs.py, and ext4 by
e2fsck. The guest is usually stopped without unmounting, so the journal of an ext4
volume is replayed first, as the next mount would do. That changes the image; the
check itself does not. A volume without a journal is only checked.
"""

import os
import shutil
import subprocess
import sys

EXT4_MAGIC_OFFSET = 1024 + 0x38
EXT4_MAGIC = b"\x53\xef"


def main():
    if len(sys.argv) != 2:
        sys.exit("usage: fsck_image.py IMAGE")
    image = sys.argv[1]
    with open(image, "rb") as f:
        f.seek(EXT4_MAGIC_OFFSET)
        is_ext4 = f.read(2) == EXT4_MAGIC
    if not is_ext4:
        here = os.path.dirname(os.path.abspath(__file__))
        return subprocess.call([sys.executable, os.path.join(here, "fsck_frfs.py"), image])

    e2fsck = shutil.which("e2fsck", path=os.environ.get("PATH", "") + ":/usr/sbin:/sbin")
    if not e2fsck:
        sys.exit("fsck_image: e2fsck not found; install e2fsprogs")
    for what, options in (("journal", ["-y", "-E", "journal_only"]), ("check", ["-f", "-n"])):
        done = subprocess.run([e2fsck, *options, image], capture_output=True, text=True)
        # 1 = it changed something, which is what replaying the journal does.
        if done.returncode not in ((0, 1) if what == "journal" else (0,)):
            print(done.stdout + done.stderr, end="")
            print(f"fsck: {image}: {what} FAILED ({done.returncode})")
            return 1
    print("fsck: " + done.stdout.strip().splitlines()[-1])
    return 0


if __name__ == "__main__":
    sys.exit(main())
