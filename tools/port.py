#!/usr/bin/env python3
"""Build programs from elsewhere for Fr OS. See docs/src/userspace/ports.md.

    tools/port.py list
    tools/port.py build NAME...     and install them in filesystem/
    tools/port.py compile NAME...   without that, as tests/ports.py needs it
    tools/port.py remove NAME...    from filesystem/

A port is a directory ports/NAME/ with a file `port`, which has lines `key = value`, a script
`build`, and patches for the sources, if any, in *.patch. The sources are downloaded once, and
only used if they have the SHA-256 that the port says.
"""
import argparse
import hashlib
import os
import shutil
import subprocess
import sys
import urllib.request

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PORTS = os.path.join(ROOT, "ports")
WORK = os.path.join(ROOT, "build", "ports")
KEYS = {"version", "about", "url", "sha256", "needs"}


class Error(Exception):
    pass


class Port:
    def __init__(self, name):
        self.name = name
        self.directory = os.path.join(PORTS, name)
        self.work = os.path.join(WORK, name)
        self.needs = ""
        path = os.path.join(self.directory, "port")
        if os.path.basename(name) != name or not os.path.isfile(path):
            raise Error("there is no port %s" % name)
        with open(path, encoding="utf-8") as file:
            for line in file:
                key, _, value = (part.strip() for part in line.partition("="))
                if not key or key.startswith("#"):
                    continue
                if key not in KEYS:
                    raise Error("%s: what is %s?" % (path, key))
                setattr(self, key, value.replace("$version", getattr(self, "version", "")))
        missing = [key for key in KEYS if not hasattr(self, key)]
        if missing:
            raise Error("%s has no %s" % (path, ", ".join(sorted(missing))))

    @property
    def archive(self):
        return os.path.join(WORK, "downloads", os.path.basename(self.url))

    @property
    def manifest(self):
        """The files that were installed, one on each line."""
        return os.path.join(self.work, "installed")

    def download(self):
        if not os.path.exists(self.archive):
            print("port: %s: downloading %s" % (self.name, self.url), flush=True)
            os.makedirs(os.path.dirname(self.archive), exist_ok=True)
            request = urllib.request.Request(self.url, headers={"User-Agent": "port"})
            with urllib.request.urlopen(request, timeout=60) as answer, \
                    open(self.archive + ".part", "wb") as file:
                shutil.copyfileobj(answer, file)
            os.replace(self.archive + ".part", self.archive)
        with open(self.archive, "rb") as file:
            found = hashlib.file_digest(file, "sha256").hexdigest()
        if found != self.sha256:
            raise Error("%s has the SHA-256 %s, and not %s" % (self.archive, found, self.sha256))

    def unpack(self):
        """Returns a new directory with the sources, and the patches in them. What was built
        before would be linked with the C library of that time."""
        source = os.path.join(self.work, "source")
        shutil.rmtree(source, ignore_errors=True)
        os.makedirs(source)
        # All archives have one directory with everything in it.
        self.run(["tar", "-xf", self.archive, "-C", source, "--strip-components=1",
                  "--no-same-owner"], source)
        for patch in sorted(os.listdir(self.directory)):
            if patch.endswith(".patch"):
                self.run(["patch", "-p1", "-s", "-i", os.path.join(self.directory, patch)], source)
        return source

    def run(self, command, directory, **variables):
        """Runs it with its output in the log, whose end is shown if it fails."""
        log = os.path.join(self.work, "log")
        with open(log, "a", encoding="utf-8") as file:
            status = subprocess.run(command, cwd=directory, env=os.environ | variables,
                                    stdin=subprocess.DEVNULL, stdout=file, stderr=file).returncode
        if status:
            with open(log, encoding="utf-8", errors="replace") as file:
                sys.stderr.write("".join(file.readlines()[-30:]))
            raise Error("%s: %s failed. All of its output is in %s" % (self.name, command[0], log))

    @property
    def stage(self):
        """The directory with what the port installs, as it was built."""
        return os.path.join(self.work, "stage")

    def build(self):
        for name in self.needs.split():
            Port(name).build()
        self.compile_sources()
        self.install()

    def compile(self):
        for name in self.needs.split():
            Port(name).compile()
        self.compile_sources()

    def compile_sources(self):
        self.download()
        os.makedirs(self.work, exist_ok=True)
        open(os.path.join(self.work, "log"), "w", encoding="utf-8").close()
        source = self.unpack()
        shutil.rmtree(self.stage, ignore_errors=True)
        os.makedirs(self.stage)
        print("port: building %s %s" % (self.name, self.version), flush=True)
        # Libraries and headers for other ports are in `sysroot`.
        self.run(["sh", "-eu", os.path.join(self.directory, "build")], source,
                 CC=os.path.join(ROOT, "tools", "fr-cc"), AR="ar", RANLIB="ranlib",
                 JOBS=str(os.cpu_count()), HOST="x86_64-elf",
                 BUILD="x86_64-pc-linux-gnu", DESTDIR=self.stage, VERSION=self.version,
                 PORT=self.directory, SYSROOT=os.path.join(WORK, "sysroot"))

    def install(self):
        self.remove()
        files = []
        for directory, _, names in os.walk(self.stage):
            for name in names:
                path = os.path.join(directory, name)
                files.append(os.path.relpath(path, self.stage))
                target = os.path.join(ROOT, "filesystem", files[-1])
                os.makedirs(os.path.dirname(target), exist_ok=True)
                shutil.copy2(path, target, follow_symlinks=False)
        with open(self.manifest, "w", encoding="utf-8") as file:
            file.writelines(name + "\n" for name in sorted(files))
        print("port: installed " + (", ".join("/" + name for name in sorted(files)[:5]) or "nothing")
              + (" and %d more" % (len(files) - 5) if len(files) > 5 else ""))

    def remove(self):
        if not os.path.exists(self.manifest):
            return
        with open(self.manifest, encoding="utf-8") as file:
            for name in file.read().splitlines():
                path = os.path.join(ROOT, "filesystem", name)
                if os.path.lexists(path):
                    os.unlink(path)
        os.unlink(self.manifest)


def show_list():
    for name in sorted(os.listdir(PORTS)):
        port = Port(name)
        print("%-10s %-10s %s%s" % (name, port.version, port.about,
                                    " (installed)" if os.path.exists(port.manifest) else ""))


def main():
    parser = argparse.ArgumentParser(description="Build programs from elsewhere for Fr OS.")
    parser.add_argument("action", choices=("list", "build", "compile", "remove"))
    parser.add_argument("names", nargs="*", metavar="NAME")
    options = parser.parse_args()
    try:
        if options.action == "list":
            show_list()
        elif not options.names:
            parser.error("which port?")
        for name in options.names:
            getattr(Port(name), options.action, show_list)()
    except (Error, OSError) as error:
        print("port: %s" % error, file=sys.stderr)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
