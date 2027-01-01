#!/usr/bin/env python3
"""Play tones on each sound card, and measure what QEMU records.

usage: sound_smoke.py [os.img]   (FS_IMAGE is the root filesystem)
"""
import array
import os
import shutil
import sys

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import boot_smoke as boot  # noqa: E402
from shell_smoke import PROMPT, Failure, Guest  # noqa: E402

# The name for run.sh, and the module that drives it (None if it is built in).
CARDS = (("sb16", "sb16"),)
# Hertz, and the rate that the program writes at. 10000 is one that no card has.
TONES = ((440, 22050), (1000, 44100), (300, 10000))
LENGTH = 0.5


def longest_tone(path):
    """The frequency and the length of the longest sound in a WAV file."""
    with open(path, "rb") as f:
        header = f.read(44)
        data = f.read()
    channels = int.from_bytes(header[22:24], "little")
    rate = int.from_bytes(header[24:28], "little")
    samples = array.array("h", data[:len(data) // (2 * channels) * 2 * channels])[::channels]
    best, start, last = (0, 0, 0), None, 0
    for i, value in enumerate(samples):
        if abs(value) > 2000:
            start = i if start is None else start
            last = i
        elif start is not None and i - last > rate // 50:
            best = max(best, (last - start, start, last))
            start = None
    length, start, last = best
    ups = sum(samples[i - 1] < 0 <= samples[i] for i in range(start + 1, last + 1))
    return ups * rate / max(length, 1), length / rate


def check(image, scratch, card, module):
    for hertz, rate in TONES:
        wav = os.path.join(scratch, f"{card}-{hertz}.wav")
        disk = os.path.join(scratch, "fs.img")
        shutil.copyfile(os.environ["FS_IMAGE"], disk)
        guest = Guest(image, scratch, AUDIO="1", AUDIO_CARD=card, FS_IMAGE=disk,
                      AUDIO_BACKEND=f"wav,path={wav}")
        try:
            guest.connect()
            guest.expect("EOF to stop")
            guest.expect("\n" + PROMPT)
            if module:
                guest.command(f"rmmod {module}")
                guest.command("beep", "No such device")
                guest.command(f"insmod {module}")
            guest.command(f"beep -f {hertz} -l {int(LENGTH * 1000)} -r {rate}")
        finally:
            guest.close()
        heard, length = longest_tone(wav)
        if abs(heard - hertz) > hertz * 0.02 or abs(length - LENGTH) > 0.05:
            raise Failure(f"{card}: {hertz} Hz for {LENGTH} s at {rate} became "
                          f"{heard:.1f} Hz for {length:.2f} s")
    print(f"sound: {card} ok", flush=True)


def main(argv):
    image = os.path.join(boot.ROOT, argv[1] if len(argv) > 1 else "build/os.img")
    allow_tcg = os.environ.get("BOOT_SMOKE_ALLOW_TCG", "") not in ("", "0")
    qemu, why = boot.which_qemu()
    kvm, kvm_why = boot.kvm_expected()
    if not qemu or not (kvm or allow_tcg):
        print(f"sound: SKIP -- {why if not qemu else kvm_why}")
        return boot.EXIT_SKIP
    scratch = os.path.join(boot.scratch_dir(boot.ROOT), f"sound-{os.getpid()}")
    os.makedirs(scratch)
    try:
        for card, module in CARDS:
            check(image, scratch, card, module)
    except (Failure, OSError) as exc:
        print(f"sound: FAIL -- {exc}", flush=True)
        return boot.EXIT_FAIL
    shutil.rmtree(scratch)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
