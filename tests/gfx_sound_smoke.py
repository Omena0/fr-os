#!/usr/bin/env python3
"""Verify gfx_sound_test changes actual QEMU framebuffer pixels."""

import json
import os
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


def capture_frame(stream, qmp_path, shot, deadline):
    sock = None
    try:
        sock, stream = qmp_connect(qmp_path, deadline)
        qmp_command(stream, "human-monitor-command",
                    {"command-line": f"screendump {shot}"})
    finally:
        if sock:
            sock.close()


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

    # Reproduce run.sh's accelerator/audio so the observed pixels match an
    # interactive session. Default to TCG (headless CI); GFX_SMOKE_KVM=1 uses
    # KVM like run.sh.
    machine_args = ["-cpu", "max", "-audiodev", "none,id=snd0"]
    if os.environ.get("GFX_SMOKE_KVM") == "1":
        machine_args = ["-enable-kvm", "-cpu", "host", "-audiodev", "none,id=snd0"]

    qemu_args = [
        timeout, "-s", "TERM", "-k", "2", "30", qemu,
        "-drive", f"file={os_image},format=raw,if=ide,index=0,media=disk",
        "-drive", f"file={fs_image},format=raw,if=ide,index=1,media=disk",
        "-m", "1024", "-smp", "1", "-machine", "pc,acpi=off",
        "-no-reboot", *machine_args, "-device", "VGA", "-display", "none",
        "-device", "sb16,iobase=0x220,irq=5,dma=1,audiodev=snd0",
        "-chardev", f"file,id=ser0,path={serial_log}", "-serial", "chardev:ser0",
        "-qmp", f"unix:{qmp_path},server=on,wait=off",
    ]
    process = subprocess.Popen(qemu_args, stdout=subprocess.DEVNULL,
                               stderr=subprocess.PIPE, text=True)
    sock = None
    try:
        wait_for_frame(serial_log, 4, process, time.monotonic() + 20)
        deadline = time.monotonic() + 15
        centers = []
        target_frame = 8
        for i in range(6):
            shot = temp_dir / f"frame-{i}.ppm"
            wait_for_frame(serial_log, target_frame, process, deadline)
            capture_frame(None, qmp_path, shot, time.monotonic() + 10)
            x_min, x_max, width, height = square_x(shot)
            center = (x_min + x_max) // 2
            centers.append(center)
            print(f"screenshot {i}: square x={x_min}..{x_max} center={center} width={width} height={height}")
            target_frame += 12
        if len({round(c / 20) * 20 for c in centers}) <= 1:
            raise AssertionError(f"square did not move persistently: centers={centers}")
        movement = max(centers) - min(centers)
        print(f"PASS: square moved persistently over {len(centers)} frames, range {min(centers)}..{max(centers)}")
        serial = serial_log.read_text(errors="replace")
        if "sb16_play_start: SUCCESS" not in serial:
            print("warning: SB16 did not report playback start", file=sys.stderr)
        return 0
    finally:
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
