#!/usr/bin/env python3
"""Run src/kernel/drivers/usb/hid/report.c on what keyboards, mice and others send.

The devices of QEMU have simple reports. Those of real ones are numbered, have a bit for each
key, or values of 12 and 16 bits. Damaged descriptions must do no harm, as anybody can plug in
a device, so there are also many of them, with the sanitizers of the compiler.
"""
import os
import subprocess
import sys
import tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
ENODEV, EINVAL = 19, 22

# Reads lines: "d HEX" is a description, "r HEX" a report, "l N" are lights, "f N" tries N
# descriptions that are damaged forms of the last one.
PROGRAM = r"""
#include "hid.h"
#include <stdarg.h>
int printf(const char *, ...); int getchar(void); void *malloc(size_t); void free(void *);
int rand(void); int scanf(const char *, ...); int fflush(void *);
static int quiet;
void keyboard_key(unsigned key, bool down)
{ if (!quiet) printf("%c%u ", down ? '+' : '-', key); }
void pointer_move(s32 dx, s32 dy, s32 wheel, unsigned buttons)
{ if (!quiet) printf("move %d,%d,%d,%u ", dx, dy, wheel, buttons); }
void pointer_place(u32 x, u32 y, u32 mx, u32 my, s32 wheel, unsigned buttons)
{ if (!quiet) printf("place %u/%u,%u/%u,%d,%u ", x, mx, y, my, wheel, buttons); }

static unsigned char last[4096];
static size_t last_size;

static size_t read_hex(unsigned char *to)
{
    unsigned byte; size_t n = 0; char end = 0;
    while (n < 4096 && scanf("%2x%c", &byte, &end) >= 1) {
        to[n++] = (unsigned char)byte;
        if (end == '\n') break;
    }
    return n;
}

static void damage(struct hid *hid)
{
    /* Of the exact size, so that the sanitizer sees any access outside of it. */
    size_t size = last_size - (size_t)rand() % (last_size < 8 ? last_size : 8);
    unsigned char *d = malloc(size), out[HID_MAX_REPORT];
    for (size_t i = 0; i < size; i++) d[i] = last[i];
    for (int i = rand() % 6; i >= 0; i--) d[(size_t)rand() % size] = (unsigned char)rand();
    hid_parse(hid, d, size);
    free(d);
    for (int i = 0; i < 4; i++) {
        size_t n = (size_t)rand() % 65;
        unsigned char *r = malloc(n + !n);
        for (size_t k = 0; k < n; k++) r[k] = (unsigned char)rand();
        if (n) r[0] &= 3;
        hid_input(hid, r, n);
        free(r);
    }
    hid_leds(hid, 7, out);
}

int main(void)
{
    static struct hid hid;
    static unsigned char data[4096];
    char what; int n;
    while (scanf(" %c ", &what) == 1) {
        if (what == 'd') {
            last_size = read_hex(last);
            printf("%d", hid_parse(&hid, last, last_size));
        } else if (what == 'r') {
            size_t size = read_hex(data);
            hid_input(&hid, data, size);
        } else if (what == 'l') {
            scanf("%d", &n);
            size_t size = hid_leds(&hid, (unsigned)n, data);
            for (size_t i = 0; i < size; i++) printf("%02x", data[i]);
        } else {
            scanf("%d", &n);
            for (quiet = 1; n > 0; n--) damage(&hid);
            quiet = 0;
            printf("survived");
        }
        printf("\n");
    }
    return 0;
}
"""

KEYBOARD = """05 01 09 06 a1 01 05 07 19 e0 29 e7 15 00 25 01 75 01 95 08 81 02 95 01 75 08 81 01
95 05 75 01 05 08 19 01 29 05 91 02 95 01 75 03 91 01 95 06 75 08 15 00 26 ff 00 05 07 19 00
2a ff 00 81 00 c0"""

# Report 1 has modifiers and a bit for each of 120 keys, report 2 the keys for the volume.
ALL_KEYS = """05 01 09 06 a1 01 85 01 05 07 19 e0 29 e7 15 00 25 01 75 01 95 08 81 02 19 00 29 77
95 78 81 02 05 08 19 01 29 03 95 03 91 02 95 05 91 01 c0
05 0c 09 01 a1 01 85 02 15 00 26 ff 03 19 00 2a ff 03 75 10 95 01 81 00 c0"""

# 16 buttons, two movements of 16 bits, and a wheel. The second has movements of 12 bits.
MOUSE_16 = """05 01 09 02 a1 01 85 01 09 01 a1 00 05 09 19 01 29 10 15 00 25 01 95 10 75 01 81 02
05 01 16 01 80 26 ff 7f 75 10 95 02 09 30 09 31 81 06 15 81 25 7f 75 08 95 01 09 38 81 06
c0 c0 06 00 ff 09 01 a1 01 85 10 75 08 95 06 15 00 26 ff 00 09 01 81 00 09 01 91 00 c0"""
MOUSE_12 = """05 01 09 02 a1 01 85 02 09 01 a1 00 05 09 19 01 29 08 15 00 25 01 95 08 75 01 81 02
05 01 16 01 f8 26 ff 07 75 0c 95 02 09 30 09 31 81 06 15 81 25 7f 75 08 95 01 09 38 81 06
c0 c0"""

TABLET = """05 01 09 02 a1 01 09 01 a1 00 05 09 19 01 29 03 15 00 25 01 95 03 75 01 81 02 95 01
75 05 81 01 05 01 09 30 09 31 15 00 26 ff 7f 35 00 46 ff 7f 75 10 95 02 81 02 09 38 15 81
25 7f 35 00 45 00 75 08 95 01 81 06 c0 c0"""

GAMEPAD = """05 01 09 05 a1 01 15 00 26 ff 00 75 08 95 02 09 30 09 31 81 02 05 09 19 01 29 08
25 01 75 01 95 08 81 02 c0"""

A, B, C, SHIFT, RIGHT_ALT, VOLUME_UP = 30, 48, 46, 42, 100, 115


def bits(*numbers):
    return "".join(f"{sum(1 << n % 8 for n in numbers if n // 8 == i):02x} " for i in range(15))


# A name, a description, the result, and lines with what they print.
CASES = (
    ("a keyboard", KEYBOARD, 0, (
        ("r 02 00 04 00 00 00 00 00", f"+{SHIFT} +{A}"),
        ("r 00 00 04 05 00 00 00 00", f"-{SHIFT} +{B}"),
        ("r 00 00 05 00 00 00 00 00", f"-{A}"),         # it moved to another place
        ("r 00 00 01 01 01 01 01 01", ""),              # too many keys
        ("r 00 00", ""),                                # cut off
        ("r 40 00 00 00 00 00 00 00", f"+{RIGHT_ALT} -{B}"),
        ("l 2", "0002"), ("l 5", "0005"))),
    ("a bit for each key", ALL_KEYS, 0, (
        ("r 01 02 " + bits(4, 5, 6), f"+{SHIFT} +{A} +{B} +{C}"),
        ("r 02 e9 00", f"+{VOLUME_UP}"), ("r 02 00 00", f"-{VOLUME_UP}"),
        ("r 01 00 " + bits(5), f"-{SHIFT} -{A} -{C}"),
        ("l 3", "0103"))),
    ("a mouse with 16 bits", MOUSE_16, 0, (
        ("r 01 05 00 2c 01 d4 fe ff", "move 300,-300,-1,5"),
        ("r 01 00 80 00 00 00 00 00", "move 0,0,0,0"),
        ("r 10 01 02 03 04 05 06", ""), ("l 7", ""))),
    ("a mouse with 12 bits", MOUSE_12, 0, (
        ("r 02 01 ff 2f 00 01", "move -1,2,1,1"), ("r 02 00 00 f8 7f 00", "move -2048,2047,0,0"))),
    ("a tablet", TABLET, 0, (
        ("r 01 ff 7f 00 40 00", "place 32767/32767,16384/32767,0,1"),
        ("r 00 ff ff 00 00 ff", "place 32767/32767,0/32767,-1,0"))),
    ("a gamepad", GAMEPAD, -ENODEV, ()),
    ("nothing", "00", -ENODEV, ()),
    ("one that is cut off", "05 01 09 06 a1 01 26 ff", -EINVAL, ()),
)


def main():
    scratch = tempfile.mkdtemp(prefix="hid-report-", dir=os.environ.get("TMPDIR"))
    source, program = os.path.join(scratch, "main.c"), os.path.join(scratch, "main")
    with open(source, "w") as f:
        f.write(PROGRAM)
    hid = f"{ROOT}/src/kernel/drivers/usb/hid"
    subprocess.run([os.environ.get("CC", "gcc"), "-std=gnu11", "-O1", "-g", "-w",
                    "-fsanitize=address,undefined", "-fno-sanitize-recover=all", f"-I{hid}",
                    f"-I{ROOT}/src/kernel/include", f"-I{ROOT}/src/include", "-o", program,
                    source, f"{hid}/report.c"], check=True)
    failed = False
    for name, description, result, steps in CASES:
        lines = ["d " + " ".join(description.split()), *(line.strip() for line, _ in steps),
                 "f 20000"]
        want = [str(result), *(text for _, text in steps), "survived"]
        done = subprocess.run([program], input="\n".join(lines) + "\n", capture_output=True,
                              text=True)
        got = [line.strip() for line in done.stdout.split("\n")[:-1]]
        ok = done.returncode == 0 and got == want
        failed |= not ok
        print(f"hid report: {name} {'ok' if ok else 'FAIL'}")
        if not ok:
            print(f"  wanted {want}\n  got    {got}\n{done.stderr[:2000]}")
    for path in (source, program):
        os.unlink(path)
    os.rmdir(scratch)
    return failed


if __name__ == "__main__":
    sys.exit(main())
