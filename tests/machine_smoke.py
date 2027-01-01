#!/usr/bin/env python3
"""Boot machines with different hardware, and check that the kernel uses what there is.

usage: machine_smoke.py [os.img]   (FS_IMAGE is the root filesystem)
"""
import os
import re
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import boot_smoke as boot  # noqa: E402
from shell_smoke import PROMPT, Failure, Guest  # noqa: E402

# Name, words for the kernel, settings of run.sh, and what /proc/interrupts has to have.
# {cpu} is the model that the emulator takes by default.
MACHINES = (
    ("apic", (), {}, (r"IO-APIC +serial", r"APIC +timer")),
    ("apic without x2apic", (), {"CPU": "{cpu},-x2apic"}, (r"IO-APIC +serial", r"APIC +timer")),
    ("apic without deadlines", (), {"CPU": "{cpu},-tsc-deadline"},
     (r"IO-APIC +serial", r"APIC +timer")),
    ("pic", ("noapic",), {}, (r"XT-PIC +serial", r" 0: +\d+ +XT-PIC +timer")),
    ("pic without an apic", (), {"CPU": "{cpu},-apic"},
     (r"XT-PIC +serial", r" 0: +\d+ +XT-PIC +timer")),
)


def ticks(guest):
    return int(re.search(r"\d+: +(\d+) +\S+ +timer", guest.command("cat /proc/interrupts"))[1])


def uptime(guest):
    return float(re.search(r"(\d+\.\d+) \d+\.\d+", guest.command("cat /proc/uptime"))[1])


def check(image, scratch, cpu, name, words, settings, wants):
    disk = os.path.join(scratch, "fs.img")
    shutil.copyfile(os.environ["FS_IMAGE"], disk)
    settings = {key: value.format(cpu=cpu) for key, value in settings.items()}
    guest = Guest(image, scratch, *words, FS_IMAGE=disk, **settings)
    try:
        guest.connect()
        guest.expect("EOF to stop")
        guest.expect("\n" + PROMPT)
        text = guest.command("cat /proc/interrupts")
        for want in wants:
            if not re.search(want, text):
                raise Failure(f"{name}: no {want!r} in\n{text}")
        # 100 ticks in a second of the clock, whatever the host does in the meantime.
        from_ticks, from_time = ticks(guest), uptime(guest)
        guest.command("sleep 1")
        passed, rate = uptime(guest) - from_time, ticks(guest) - from_ticks
        if passed < 1 or not 0.8 < rate / passed / 100 < 1.2:
            raise Failure(f"{name}: {rate} ticks in {passed} s")
    finally:
        guest.close()
    print(f"machine: {name} ok", flush=True)


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"machine: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"machine-{os.getpid()}")
    os.makedirs(scratch)
    try:
        for machine in MACHINES:
            check(image, scratch, "host" if kvm else "max", *machine)
    except (Failure, OSError) as exc:
        print(f"machine: FAIL -- {exc}", flush=True)
        return boot.EXIT_FAIL
    shutil.rmtree(scratch)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
