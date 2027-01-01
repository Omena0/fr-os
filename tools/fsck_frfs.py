#!/usr/bin/env python3
"""
fsck_frfs.py - check a FrFS image for consistency.

Walks the tree from the root and compares what it reaches with the metadata:
every block has one owner, both bitmaps match, link counts and block counts are
right, directory records tile their blocks and "." and ".." are correct. It
only reads. Exit status: 0 clean, 1 inconsistent, 2 not a FrFS image.

`make test-runtime` runs it on the image the test suite wrote to, which catches
damage that the kernel's own caches would hide from the tests.
"""

import argparse
import struct
import sys

from mkfs import (BLOCK_SIZE, DIRENT_TYPE_DIR, DIRENT_TYPE_REG, INODE_SIZE,
                  MAGIC, MAX_FILE_BLOCKS, S_IFDIR, S_IFREG, VERSION)

S_IFMT = 0o170000
S_IFLNK = 0o120000
DIRENT_TYPE_LNK = 3
TYPE_OF_MODE = {S_IFREG: DIRENT_TYPE_REG, S_IFDIR: DIRENT_TYPE_DIR,
                S_IFLNK: DIRENT_TYPE_LNK}
INODE_FORMAT = "<HHIIQQII12II"


class Inode:
    def __init__(self, ino, raw):
        fields = struct.unpack_from(INODE_FORMAT, raw)
        self.ino = ino
        self.mode, self.nlink = fields[0:2]
        self.size, self.blocks512 = fields[4:6]
        self.direct = fields[8:20]
        self.indirect = fields[20]

    @property
    def type(self):
        return self.mode & S_IFMT


class Checker:
    def __init__(self, image):
        self.image = image
        self.problems = []
        fields = struct.unpack_from("<12I", image)
        (magic, version, block_size, self.total_blocks, self.inode_count,
         inode_size, self.itable, self.ibitmap, self.bbitmap, self.data_start,
         self.root) = fields[:11]
        if (magic, version, block_size, inode_size) != (
                MAGIC, VERSION, BLOCK_SIZE, INODE_SIZE):
            raise ValueError("not a FrFS image")
        if self.total_blocks * BLOCK_SIZE > len(image):
            raise ValueError("the image is shorter than its superblock says")
        self.owner = {}           # block -> ino
        self.names = {}           # ino -> number of names found
        self.subdirs = {}         # ino -> number of subdirectories
        self.inodes = {}          # ino -> Inode, those reached

    def problem(self, text):
        self.problems.append(text)

    def block(self, n):
        return self.image[n * BLOCK_SIZE:(n + 1) * BLOCK_SIZE]

    def read_inode(self, ino):
        off = self.itable * BLOCK_SIZE + (ino - 1) * INODE_SIZE
        return Inode(ino, self.image[off:off + INODE_SIZE])

    def claim(self, inode, block):
        if not self.data_start <= block < self.total_blocks:
            self.problem(f"inode {inode.ino}: block {block} is out of range")
            return False
        if block in self.owner:
            self.problem(f"block {block} belongs to inode {self.owner[block]} "
                         f"and inode {inode.ino}")
            return False
        self.owner[block] = inode.ino
        return True

    def map_blocks(self, inode):
        """Claim the inode's blocks; return {file block index: disk block}."""
        slots = list(inode.direct)
        count = 0
        if inode.indirect and self.claim(inode, inode.indirect):
            count += 1
            slots += struct.unpack("<1024I", self.block(inode.indirect))
        blocks = {i: b for i, b in enumerate(slots)
                  if b and self.claim(inode, b)}
        count += len(blocks)
        if inode.blocks512 != count * (BLOCK_SIZE // 512):
            self.problem(f"inode {inode.ino}: records {inode.blocks512} "
                         f"sectors, uses {count * (BLOCK_SIZE // 512)}")
        limit = (inode.size + BLOCK_SIZE - 1) // BLOCK_SIZE
        if limit > MAX_FILE_BLOCKS:
            self.problem(f"inode {inode.ino}: impossible size {inode.size}")
        # fallocate can reserve blocks past the end of a file.
        if inode.type != S_IFREG and blocks and max(blocks) >= limit:
            self.problem(f"inode {inode.ino}: has blocks past its size "
                         f"({inode.size})")
        return blocks

    def entries(self, inode, blocks):
        for index in range((inode.size + BLOCK_SIZE - 1) // BLOCK_SIZE):
            if index not in blocks:
                self.problem(f"directory {inode.ino}: block {index} missing")
                continue
            data = self.block(blocks[index])
            off = 0
            while off < BLOCK_SIZE:
                room = BLOCK_SIZE - off
                ino, rec_len, name_len, typ = (
                    struct.unpack_from("<IHBB", data, off) if room >= 8
                    else (0, 0, 0, 0))
                if rec_len < 8 + name_len or rec_len % 4 or rec_len > room:
                    self.problem(f"directory {inode.ino}: bad record at "
                                 f"block {index} offset {off}")
                    break
                if ino:
                    yield ino, typ, data[off + 8:off + 8 + name_len]
                off += rec_len

    def walk(self):
        root = self.read_inode(self.root)
        if root.type != S_IFDIR:
            self.problem("the root inode is not a directory")
            return
        self.inodes[self.root] = root
        queue = [(root, self.root)]
        while queue:
            inode, parent = queue.pop()
            blocks = self.map_blocks(inode)
            if inode.type != S_IFDIR:
                continue
            seen = set()
            for ino, typ, name in self.entries(inode, blocks):
                where = f"directory {inode.ino}: entry {name!r}"
                if name in seen:
                    self.problem(f"{where} appears twice")
                seen.add(name)
                if name in (b".", b".."):
                    expected = inode.ino if name == b"." else parent
                    if ino != expected:
                        self.problem(f"{where} is inode {ino}, "
                                     f"expected {expected}")
                    continue
                if not name or b"/" in name or b"\0" in name:
                    self.problem(f"{where} is not a valid name")
                if ino > self.inode_count:
                    self.problem(f"{where}: no such inode {ino}")
                    continue
                child = self.inodes.get(ino)
                if child is None:
                    child = self.inodes[ino] = self.read_inode(ino)
                    queue.append((child, inode.ino))
                elif child.type == S_IFDIR:
                    self.problem(f"{where}: directory {ino} has two names")
                if TYPE_OF_MODE.get(child.type) != typ:
                    self.problem(f"{where}: type {typ}, but inode {ino} has "
                                 f"mode {child.mode:o}")
                self.names[ino] = self.names.get(ino, 0) + 1
                if child.type == S_IFDIR:
                    self.subdirs[inode.ino] = self.subdirs.get(inode.ino, 0) + 1
            if not {b".", b".."} <= seen:
                self.problem(f"directory {inode.ino}: lacks '.' or '..'")

    def check_counts(self):
        for ino, inode in self.inodes.items():
            links = (2 + self.subdirs.get(ino, 0) if inode.type == S_IFDIR
                     else self.names[ino])
            if inode.nlink != links:
                self.problem(f"inode {ino}: link count {inode.nlink}, "
                             f"found {links}")

    def check_bitmap(self, what, block, limit, used):
        bits = self.block(block)
        for i in range(limit):
            marked = bool(bits[i // 8] & (1 << (i % 8)))
            if marked and not used(i):
                self.problem(f"{what} {i} is marked used but unreachable")
            elif used(i) and not marked:
                self.problem(f"{what} {i} is in use but marked free")

    def run(self):
        self.walk()
        self.check_counts()
        self.check_bitmap("inode", self.ibitmap, self.inode_count,
                          lambda i: i in self.inodes)
        self.check_bitmap("block", self.bbitmap, self.total_blocks,
                          lambda b: b < self.data_start or b in self.owner)
        return self.problems


def main():
    ap = argparse.ArgumentParser(description="check a FrFS image")
    ap.add_argument("image")
    args = ap.parse_args()

    with open(args.image, "rb") as f:
        image = f.read()
    try:
        checker = Checker(image)
    except (ValueError, struct.error) as e:
        print(f"fsck: {args.image}: {e}", file=sys.stderr)
        return 2
    problems = checker.run()
    for text in problems:
        print(f"fsck: {text}")
    print(f"fsck: {args.image}: {len(checker.inodes)} inodes, "
          f"{len(checker.owner)} data blocks, {len(problems)} problem(s)")
    return 1 if problems else 0


if __name__ == "__main__":
    sys.exit(main())
