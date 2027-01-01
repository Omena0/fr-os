# Versions and Releases

## Version Numbers

A version is a number followed by one uppercase letter, such as `0A` or `3C`. It is not semantic versioning.

| Part | Meaning |
|---|---|
| Number | Major version. `0` is alpha; `1A` is the first full version |
| Letter | Minor or patch version. It starts at `A` for each major version |

`KERNEL_VERSION` in `src/include/version.h` is the only place the version is stored. The kernel banner, `uname -r`, Fr Init and the name of the release archive all come from it. It names the version being worked on, so it changes right after a release, not at the next one.

The syscall ABI has its own version; see [abi-stability.md](../architecture/abi-stability.md).

## Changelog

`changelog.md` in the repository root has one `##` heading per version, newest first. Changes that are not released yet go under `## Unreleased`, grouped by area:

```markdown
# Changelog

## Unreleased

### Filesystem

- Added `fsync`, `fdatasync` and `sync`.

## 0A

One paragraph that sums up the release.

### Kernel

- ...
```

## Making a Release

A release takes two commits. The first one prepares the tree and is an ordinary commit. The second one is empty, so that its message can describe the whole version instead of one change.

1. Prepare: check that `KERNEL_VERSION` is the version to release, and rename `## Unreleased` in `changelog.md` to that version, for example `## 0A`. Commit with a normal subject, such as `changelog: prepare 0A`.
2. Release: make an empty commit with a subject of the form `<version> - <title>`. The body sums up the version:

   ```sh
   git commit --allow-empty -m "0A - First alpha" -m "Boots under QEMU, runs programs from a writable disk, ..."
   ```

3. Push both to `main`.
4. For the next version, set `KERNEL_VERSION` and add an empty `## Unreleased` heading, in another ordinary commit.

The workflow does not require the release commit to be empty, or the heading to be renamed. If a version is released from `## Unreleased`, rename the heading afterwards, or its entries appear again in the next release.

## What the Workflow Does

`.github/workflows/release.yml` looks at every commit in a push to `main`, not only the last one. For each version it finds, it:

1. checks out that commit;
2. checks that `KERNEL_VERSION` matches, and that the changelog has a section for the release. The heading named after the version is used if there is one, otherwise `## Unreleased`. An empty section is an error;
3. runs `make check` and `make dist`;
4. creates the tag (the bare version, such as `0A`) and a GitHub release. The commit subject is the title, the changelog section is the text, and the archive is attached. Major version 0 is marked as a pre-release.

A version that is already released is skipped, so later commits may use the same prefix without changing the release. If several commits in one push name the same version, the last one is released.

If a step fails, nothing is published. Fix the cause in an ordinary commit, then push another empty commit with the same prefix. For a failure that was not caused by the tree, re-run the job.

## Running the Steps Locally

| Command | Description |
|---|---|
| `python3 tools/release.py version` | Print the current version |
| `python3 tools/release.py check 0A` | Check that the tree can be released as `0A` |
| `python3 tools/release.py notes 0A` | Print the release notes |
| `make dist` | Build `build/fr-os-<version>.tar.xz` |
| `make release-test` | Test `tools/release.py`; part of `make check` |

## The Release Archive

The archive holds `run.sh`, `LICENSE.md`, the two disk images under `build/` and an empty `host/`, which is [`/host`](../filesystem/host-share.md) in the running system. It needs only QEMU:

```sh
tar xf fr-os-0A.tar.xz
cd fr-os-0A
./run.sh
```

`make dist` packs a new root filesystem image instead of `build/fs.img`, because the guest writes to that one. The keyboard layout is fixed when the archive is built, and `KBD_LAYOUT` selects it; see [run-script.md](run-script.md) for the options of `run.sh`.
