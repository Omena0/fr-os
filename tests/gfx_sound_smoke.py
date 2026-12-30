#!/usr/bin/env python3
"""Verify gfx_sound_test changes actual QEMU framebuffer pixels."""

import json
from pathlib import Path
import re
import shutil
import socket
import subprocess
import sys
import tempfile
import time


def qmp_connect(path, deadline):
    while time.monotonic() < deadline:
        try:
            sock = socket.socket(socket.AF_UNIX, socket.SOCK_STREAM)
            sock.connect(str(path))
            sock.settimeout(3)
            stream = sock.makefile("rwb", buffering=0)
            stream.readline()  # QMP greeting
            stream.write(b'{"execute":"qmp_capabilities"}\r\n')
            while True:
                reply = json.loads(stream.readline())
                if "return" in reply:
                    return sock, stream
                if "error" in reply:
                    raise RuntimeError(f"QMP negotiation failed: {reply}")
        except (FileNotFoundError, ConnectionRefusedError):
            time.sleep(0.05)
    raise TimeoutError("QEMU QMP socket did not become ready")


def qmp_command(stream, command, arguments=None):
    message = {"execute": command}
    if arguments:
        message["arguments"] = arguments
    stream.write((json.dumps(message) + "\r\n").encode())
    while True:
        reply = json.loads(stream.readline())
        if "return" in reply:
            return reply["return"]
        if "error" in reply:
            raise RuntimeError(f"QMP {command} failed: {reply['error']}")


def read_ppm(path):
    data = path.read_bytes()
    pos = 0

    def token():
        nonlocal pos
        while pos < len(data):
            if data[pos] in b" \t\r\n":
                pos += 1
            elif data[pos] == ord("#"):
                while pos < len(data) and data[pos] not in b"\r\n":
                    pos += 1
            else:
                break
        start = pos
        while pos < len(data) and data[pos] not in b" \t\r\n#":
            pos += 1
        return data[start:pos]

    magic = token()
    width = int(token())
    height = int(token())
    max_value = int(token())
    if magic != b"P6" or max_value != 255:
        raise ValueError(f"unsupported QEMU screenshot format: {magic!r}, max={max_value}")
    if pos >= len(data) or data[pos] not in b" \t\r\n":
        raise ValueError("malformed PPM header")
    if data[pos:pos + 2] == b"\r\n":
        pos += 2
    else:
        pos += 1
    pixels = data[pos:]
    if len(pixels) != width * height * 3:
        raise ValueError(f"truncated PPM: got {len(pixels)} bytes for {width}x{height}")
    return width, height, pixels


def square_x(path):
    width, height, pixels = read_ppm(path)
    y = height // 2
    red = bytes((255, 100, 100))
    row = pixels[y * width * 3:(y + 1) * width * 3]
    xs = [x for x in range(width) if row[x * 3:x * 3 + 3] == red]
    if len(xs) < 20:
        raise AssertionError(f"red square missing from screenshot {path} (found {len(xs)} pixels)")
    return min(xs), max(xs), width, height


def latest_frame(log_path):
    try:
        text = log_path.read_text(errors="replace")
    except FileNotFoundError:
        return -1
    matches = re.findall(r"gfx_sound_test: frame=(\d+) x=(\d+)", text)
    return int(matches[-1][0]) if matches else -1


def wait_for_frame(log_path, frame, process, deadline):
    while time.monotonic() < deadline:
        if latest_frame(log_path) >= frame:
            return
        if process.poll() is not None:
            raise RuntimeError(f"QEMU exited early with status {process.returncode}")
        time.sleep(0.05)
    raise TimeoutError(f"guest did not report rendered frame {frame}")


def main():
    if len(sys.argv) != 3:
        print("usage: gfx_sound_smoke.py OS_IMAGE FILESYSTEM_DIR", file=sys.stderr)
        return 2

    os_image = Path(sys.argv[1]).resolve()
    fs_source = Path(sys.argv[2]).resolve()
    if not os_image.is_file():
        print(f"missing OS image: {os_image}", file=sys.stderr)
        return 1
    if not (fs_source / "bin/gfx_sound_test").is_file():
        print("missing filesystem/bin/gfx_sound_test; build the userspace first", file=sys.stderr)
        return 1

    build_dir = Path("build").resolve()
    build_dir.mkdir(exist_ok=True)
    temp_dir = Path(tempfile.mkdtemp(prefix="gfx-sound-smoke-", dir=build_dir))
    fs_root = temp_dir / "filesystem"
    fs_image = temp_dir / "fs.img"
    serial_log = temp_dir / "serial.log"
    qmp_path = temp_dir / "qmp.sock"
    shot_a = temp_dir / "frame-a.ppm"
    shot_b = temp_dir / "frame-b.ppm"
    shutil.copytree(fs_source, fs_root)
    (fs_root / "etc").mkdir(exist_ok=True)
    (fs_root / "etc/autorun").write_text("gfx_sound_test\n")
    subprocess.run([sys.executable, "tools/mkfs.py", str(fs_root), "--out",
                    str(fs_image), "--size-mb", "64"], check=True)

    qemu = shutil.which("qemu-system-x86_64")
    timeout = shutil.which("timeout")
    if not qemu or not timeout:
        print("qemu-system-x86_64 and timeout are required", file=sys.stderr)
        return 77

    qemu_args = [
        timeout, "-s", "TERM", "-k", "2", "30", qemu,
        "-drive", f"file={os_image},format=raw,if=ide,index=0,media=disk",
        "-drive", f"file={fs_image},format=raw,if=ide,index=1,media=disk",
        "-m", "1024", "-smp", "1", "-machine", "pc,acpi=off",
        "-no-reboot", "-cpu", "max", "-device", "VGA", "-display", "none",
        "-audiodev", "none,id=snd0",
        "-device", "sb16,iobase=0x220,irq=5,dma=1,audiodev=snd0",
        "-chardev", f"file,id=ser0,path={serial_log}", "-serial", "chardev:ser0",
        "-qmp", f"unix:{qmp_path},server=on,wait=off",
    ]
    process = subprocess.Popen(qemu_args, stdout=subprocess.DEVNULL,
                               stderr=subprocess.PIPE, text=True)
    sock = None
    try:
        sock, stream = qmp_connect(qmp_path, time.monotonic() + 10)
        wait_for_frame(serial_log, 8, process, time.monotonic() + 15)
        qmp_command(stream, "human-monitor-command",
                    {"command-line": f"screendump {shot_a}"})
        wait_for_frame(serial_log, 40, process, time.monotonic() + 15)
        qmp_command(stream, "human-monitor-command",
                    {"command-line": f"screendump {shot_b}"})
        a = square_x(shot_a)
        b = square_x(shot_b)
        center_a = (a[0] + a[1]) // 2
        center_b = (b[0] + b[1]) // 2
        print(f"screenshot A: square x={a[0]}..{a[1]} in {a[2]}x{a[3]}")
        print(f"screenshot B: square x={b[0]}..{b[1]} in {b[2]}x{b[3]}")
        if abs(center_b - center_a) < 20:
            raise AssertionError(f"visible square did not move: centers {center_a}, {center_b}")
        serial = serial_log.read_text(errors="replace")
        if "sb16_play_start: SUCCESS" not in serial:
            print("warning: SB16 did not report playback start", file=sys.stderr)
        print(f"PASS: framebuffer square moved {center_a} -> {center_b}")
        return 0
    finally:
        if sock:
            try:
                qmp_command(stream, "quit")
            except (OSError, ValueError, RuntimeError):
                pass
            sock.close()
        try:
            process.wait(timeout=3)
        except subprocess.TimeoutExpired:
            process.terminate()
            try:
                process.wait(timeout=3)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        if process.returncode not in (0, 124, -15):
            detail = process.stderr.read() if process.stderr else ""
            if detail:
                print(detail[-2000:], file=sys.stderr)


if __name__ == "__main__":
    raise SystemExit(main())
