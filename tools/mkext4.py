#!/usr/bin/env python3
"""
mkext4.py - build an ext4 image from a directory tree.

mkfs.ext4 and debugfs (e2fsprogs) do the work, and neither needs root. Like
mkfs.py does for FrFS, this gives everything to root, sets plain permissions that
do not depend on the umask of whoever builds, and leaves out .gitkeep files.
"""

import argparse
import os
import shutil
import subprocess
import sys
import tempfile

import permissions


def tool(name):
    # Distributions put these in sbin, which is not in everybody's PATH.
    path = shutil.which(name, path=os.environ.get("PATH", "") + ":/usr/sbin:/sbin")
    if not path:
        sys.exit(f"mkext4: {name} not found; install e2fsprogs, or use FS_TYPE=frfs")
    return path


def staged(source, target):
    """Copy the tree with the permissions of the image. Returns the paths in it."""
    paths = ["/"]
    os.chmod(target, 0o755)
    for directory, subdirs, files in os.walk(source):
        subdirs.sort()
        inside = os.path.relpath(directory, source)
        for name in subdirs:
            path = os.path.normpath(os.path.join(inside, name))
            os.mkdir(os.path.join(target, path), 0o755)
            paths.append("/" + path)
        for name in sorted(files):
            if name == ".gitkeep":
                continue
            path = os.path.normpath(os.path.join(inside, name))
            copy = os.path.join(target, path)
            shutil.copy2(os.path.join(source, path), copy)
            executable = os.stat(copy).st_mode & 0o111
            os.chmod(copy, 0o755 if executable else 0o644)
            paths.append("/" + path)
    return paths


def main():
    parser = argparse.ArgumentParser(description="Build an ext4 image.")
    parser.add_argument("source")
    parser.add_argument("--out", required=True)
    parser.add_argument("--size-mb", type=int, default=64)
    parser.add_argument("--options", default="", help="more arguments for mkfs.ext4")
    args = parser.parse_args()

    mkfs, debugfs = tool("mkfs.ext4"), tool("debugfs")
    partial = args.out + ".partial"
    with tempfile.TemporaryDirectory(dir=os.path.dirname(args.out) or ".") as tree:
        paths = staged(args.source, tree)
        directories = {p for p in paths if os.path.isdir(tree + p)}
        with open(partial, "wb") as image:
            image.truncate(args.size_mb * 1024 * 1024)
        subprocess.run(
            [mkfs, "-q", "-F", "-L", "fr-os", "-b", "4096", "-m", "0",
             "-E", "root_owner=0:0", "-d", tree, *args.options.split(), partial],
            check=True)
    owners = ""
    special = permissions.read()
    for path in paths:
        mode, user, group = special.get(path, (None, 0, 0))
        owners += f'sif "{path}" uid {user}\nsif "{path}" gid {group}\n'
        if mode is not None:
            kind = 0o040000 if path in directories else 0o100000
            owners += f'sif "{path}" mode 0{kind | mode:o}\n'
    done = subprocess.run([debugfs, "-w", "-f", "-", partial], input=owners, text=True,
                          capture_output=True, check=True)
    errors = [line for line in done.stderr.splitlines() if not line.startswith("debugfs ")]
    if errors:
        sys.exit("mkext4: debugfs: " + "\n".join(errors))
    os.replace(partial, args.out)
    print(f"mkext4: {args.out}: ext4, {args.size_mb} MiB, {len(paths)} files")


if __name__ == "__main__":
    main()
