#!/usr/bin/env python3
"""Release bookkeeping: which commits are releases, and what their notes say.

The scheme and the release procedure are in docs/src/build/releases.md. The
release workflow (.github/workflows/release.yml) is the main caller, and every
command also works by hand:

    release.py version            print the version in src/include/version.h
    release.py check 0A           fail unless the tree can be released as 0A
    release.py notes 0A           print the release notes for 0A
    release.py find EVENT.json    list the release commits of a push event
"""
import argparse
import json
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
CHANGELOG = ROOT / "changelog.md"
VERSION_HEADER = ROOT / "src/include/version.h"

UNRELEASED = "Unreleased"

VERSION_PATTERN = r"(?:0|[1-9][0-9]*)[A-Z]"
VERSION_RE = re.compile(VERSION_PATTERN)
RELEASE_SUBJECT_RE = re.compile(rf"({VERSION_PATTERN}) - \S.*")
VERSION_DEFINE_RE = re.compile(r'^#define KERNEL_VERSION "([^"]*)"', re.M)
HEADING_RE = re.compile(r"## +(.*?)[ #]*")
FENCE_RE = re.compile(r" {0,3}(```|~~~)")


class ReleaseError(Exception):
    """The tree or the request cannot be released as asked."""


def parse_version(text):
    if not VERSION_RE.fullmatch(text):
        raise ReleaseError(
            f"{text!r} is not a version: expected a number and one uppercase "
            f"letter, like 0A or 12C")
    return text


def is_prerelease(version):
    """Major version 0 is alpha."""
    return version[:-1] == "0"


def header_version(header):
    match = VERSION_DEFINE_RE.search(header)
    if not match:
        raise ReleaseError("version.h does not define KERNEL_VERSION")
    return parse_version(match.group(1))


def sections(changelog):
    """Map each level-2 heading to its body, in file order."""
    found = {}
    body = None
    fence = None
    for line in changelog.splitlines():
        marker = FENCE_RE.match(line)
        if marker and fence in (None, marker.group(1)):
            fence = None if fence else marker.group(1)
        heading = None if fence else HEADING_RE.fullmatch(line)
        if heading:
            name = heading.group(1)
            if name in found:
                raise ReleaseError(f"changelog.md has two '## {name}' headings")
            body = found[name] = []
        elif body is not None:
            body.append(line)
    return {name: "\n".join(lines).strip() for name, lines in found.items()}


def release_notes(changelog, version):
    """The section named after the version, or else the unreleased one."""
    found = sections(changelog)
    body = found.get(version)
    if body is None:
        body = next((text for name, text in found.items()
                     if name.lower() == UNRELEASED.lower()), None)
    if body is None:
        raise ReleaseError(
            f"changelog.md has neither a '## {version}' nor a "
            f"'## {UNRELEASED}' heading")
    if not body:
        raise ReleaseError(f"the changelog section for {version} is empty")
    return f"## {version}\n\n{body}\n"


def check_release(header, changelog, version):
    current = header_version(header)
    if current != version:
        raise ReleaseError(
            f"src/include/version.h says {current}, not {version}: set "
            f"KERNEL_VERSION, then push another '{version} - ' commit")
    release_notes(changelog, version)


def find_releases(event, released=()):
    """The releases a push asks for, oldest first.

    When several commits of one push name the same version, the last one wins.
    A version that is already released is left alone, so a follow-up commit
    with the same prefix does not move a published tag.
    """
    wanted = {}
    for commit in event.get("commits", []):
        # Not distinct: the commit was already pushed to another branch. It can
        # still be new to this one, so it counts.
        subject = commit["message"].split("\n", 1)[0].strip()
        match = RELEASE_SUBJECT_RE.fullmatch(subject)
        if not match or match.group(1) in released:
            continue
        version = match.group(1)
        wanted.pop(version, None)
        wanted[version] = {
            "version": version,
            "sha": commit["id"],
            "title": subject,
            "prerelease": is_prerelease(version),
        }
    return list(wanted.values())


def main():
    parser = argparse.ArgumentParser(
        description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    commands = parser.add_subparsers(dest="command", required=True)
    commands.add_parser("version")
    for name in ("check", "notes"):
        commands.add_parser(name).add_argument("version")
    find = commands.add_parser("find")
    find.add_argument("event", type=Path, help="push event payload (JSON)")
    find.add_argument("--released", default="",
                      help="whitespace-separated versions to leave out")
    args = parser.parse_args()

    try:
        if args.command == "version":
            print(header_version(VERSION_HEADER.read_text()))
        elif args.command == "check":
            check_release(VERSION_HEADER.read_text(), CHANGELOG.read_text(),
                          parse_version(args.version))
        elif args.command == "notes":
            print(release_notes(CHANGELOG.read_text(),
                                parse_version(args.version)), end="")
        else:
            event = json.loads(args.event.read_text())
            print(json.dumps(find_releases(event, args.released.split())))
    except (ReleaseError, OSError) as error:
        print(f"release.py: {error}", file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
