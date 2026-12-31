#!/usr/bin/env python3
"""Tests for tools/release.py, and for this tree's version and changelog."""
import sys
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
sys.dont_write_bytecode = True
sys.path.insert(0, str(ROOT / "tools"))

import release  # noqa: E402

CHANGELOG = """
# Changelog

## Unreleased

### Kernel

- New.

## 1B

Summary.

```
## not a heading
```

## 1A

Initial release.
"""


def push(*subjects):
    return {"commits": [{"id": f"sha{i}", "message": s}
                        for i, s in enumerate(subjects)]}


class Versions(unittest.TestCase):
    def test_accepted(self):
        for text in ("0A", "1A", "12Z"):
            self.assertEqual(release.parse_version(text), text)

    def test_rejected(self):
        for text in ("", "A", "1", "1a", "01A", "1AB", "0.1.0", "v1A", "1A\n"):
            with self.assertRaises(release.ReleaseError, msg=repr(text)):
                release.parse_version(text)

    def test_only_major_zero_is_a_prerelease(self):
        self.assertTrue(release.is_prerelease("0C"))
        self.assertFalse(release.is_prerelease("1A"))
        self.assertFalse(release.is_prerelease("10A"))


class Notes(unittest.TestCase):
    def test_version_heading_wins(self):
        self.assertEqual(release.release_notes(CHANGELOG, "1A"),
                         "## 1A\n\nInitial release.\n")

    def test_falls_back_to_unreleased(self):
        for text in (CHANGELOG, CHANGELOG.replace("Unreleased", "unreleased")):
            self.assertEqual(release.release_notes(text, "1C"),
                             "## 1C\n\n### Kernel\n\n- New.\n")

    def test_code_fences_are_not_headings(self):
        self.assertIn("## not a heading",
                      release.release_notes(CHANGELOG, "1B"))

    def test_missing_empty_and_duplicate_sections_fail(self):
        for text in ("# Changelog\n\n## 1A\n\nOld.\n",
                     "## Unreleased\n\n## 1A\n\nOld.\n",
                     "## 1B\n\nOne.\n\n## 1B\n\nTwo.\n"):
            with self.assertRaises(release.ReleaseError):
                release.release_notes(text, "1B")


class Find(unittest.TestCase):
    def test_subjects(self):
        found = release.find_releases(push(
            "0A - First alpha\n\n1A - only in the body",
            "fs: mention 2A - in passing", "0B- no", "0b - no", "0C -"))
        self.assertEqual(found, [{"version": "0A", "sha": "sha0",
                                  "title": "0A - First alpha",
                                  "prerelease": True}])

    def test_last_commit_of_a_version_wins(self):
        found = release.find_releases(push("1A - one", "1B - two", "1A - three"))
        self.assertEqual([(r["version"], r["sha"]) for r in found],
                         [("1B", "sha1"), ("1A", "sha2")])

    def test_released_versions_are_left_alone(self):
        self.assertEqual(
            release.find_releases(push("1A - changelog typo"), ["1A"]), [])

    def test_push_without_commits(self):
        self.assertEqual(release.find_releases({"commits": []}), [])


class Tree(unittest.TestCase):
    def test_check_rejects_another_version(self):
        with self.assertRaises(release.ReleaseError):
            release.check_release('#define KERNEL_VERSION "1A"\n', CHANGELOG, "1B")

    def test_this_tree(self):
        release.header_version(release.VERSION_HEADER.read_text())
        self.assertTrue(release.sections(release.CHANGELOG.read_text()))


if __name__ == "__main__":
    unittest.main()
