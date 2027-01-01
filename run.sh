#!/usr/bin/env bash
# Boot the OS image under QEMU. Documentation: docs/src/build/run-script.md
set -euo pipefail
cd "$(dirname "$0")"

DEBUG="${DEBUG:-0}"
IMAGE="${IMAGE:-build/os.img}"
FS_IMAGE="${FS_IMAGE:-build/fs.img}"
FS_BUS="${FS_BUS:-virtio}"
FS_OPTIONS="${FS_OPTIONS:-}"
FS_DIR="${FS_DIR:-filesystem}"
HOST_DIR="${HOST_DIR-host}"
DISKS="${DISKS:-}"
MEM="${MEM:-4G}"
SMP="${SMP:-1}"
MACHINE="${MACHINE:-pc,acpi=off}"
LOG="${LOG:-build/serial.log}"
RUN_TIMEOUT="${RUN_TIMEOUT:-}"
RUN_CMD="${RUN_CMD:-}"
AUDIO="${AUDIO:-1}"
AUDIO_BACKEND="${AUDIO_BACKEND:-pa}"
AUDIO_CARD="${AUDIO_CARD:-hda}"
FORCE_TCG="${FORCE_TCG:-}"
CPU="${CPU:-}"
HEADLESS="${HEADLESS:-}"
HDA_OPTIONS="${HDA_OPTIONS:-}"
BOOT_SMOKE_SERIAL_SOCKET="${BOOT_SMOKE_SERIAL_SOCKET:-}"
QMP="${QMP:-}"
VNC="${VNC:-}"
INPUT="${INPUT:-usb}"
GPU="${GPU:-}"

note() {
    if [ "$DEBUG" = 1 ]; then
        echo "run.sh: $*" >&2
    fi
    return 0
}

mkdir -p build "$(dirname "$LOG")"

qemu_args=(
    -drive "file=${IMAGE},format=raw,if=ide,index=0,media=disk"
    -m "$MEM"
    -smp "$SMP"
    -machine "$MACHINE"
    -no-reboot
)

# Share a directory with the guest, which mounts it at / and the tag, or "root" at /.
share() {
    qemu_args+=(-virtfs "local,path=${2//,/,,},mount_tag=$1,security_model=none,multidevs=remap")
}

if [ "$FS_BUS" = 9p ]; then
    share root "$FS_DIR"
elif [ -n "$HOST_DIR" ] && [ -d "$HOST_DIR" ]; then
    share host "$HOST_DIR"
fi

if [ -f "$FS_IMAGE" ] && [ "$FS_BUS" != 9p ]; then
    fs_drive="file=${FS_IMAGE},format=raw,media=disk"
    case "$FS_BUS" in
        virtio) qemu_args+=(-drive "${fs_drive},if=virtio") ;;
        nvme) qemu_args+=(-drive "${fs_drive},if=none,id=root"
                          -device "nvme,serial=root,drive=root${FS_OPTIONS:+,$FS_OPTIONS}") ;;
        ahci) qemu_args+=(-drive "${fs_drive},if=none,id=root" -device ich9-ahci,id=ahci0
                          -device "ide-hd,bus=ahci0.0,drive=root${FS_OPTIONS:+,$FS_OPTIONS}") ;;
        ide) qemu_args+=(-drive "${fs_drive},if=ide,index=1") ;;
        *) echo "run.sh: FS_BUS has to be virtio, nvme, ahci, ide or 9p" >&2; exit 2 ;;
    esac
fi

# More disks, after the one of the root filesystem.
IFS=: read -ra disks <<< "$DISKS"
for disk in "${disks[@]}"; do
    qemu_args+=(-drive "file=${disk//,/,,},format=raw,media=disk,if=virtio")
done

if [ "$AUDIO" = 1 ]; then
    qemu_args+=(-audiodev "${AUDIO_BACKEND},id=snd0")
    case "$AUDIO_CARD" in
        hda) qemu_args+=(-device "intel-hda${HDA_OPTIONS:+,$HDA_OPTIONS}"
                         -device hda-output,audiodev=snd0) ;;
        sb16) qemu_args+=(-device sb16,iobase=0x220,irq=5,dma=1,audiodev=snd0) ;;
        *) echo "run.sh: AUDIO_CARD has to be hda or sb16" >&2; exit 2 ;;
    esac
fi

# The PS/2 keyboard and mouse of the machine are always there. QEMU gives keys and movements
# to the USB ones if it has them.
case "$INPUT" in
    usb) qemu_args+=(-device qemu-xhci,id=usb -device usb-kbd -device usb-tablet) ;;
    usb-mouse) qemu_args+=(-device qemu-xhci,id=usb -device usb-kbd -device usb-mouse) ;;
    usb-hub) qemu_args+=(-device qemu-xhci,id=usb -device usb-hub,port=1
                         -device usb-kbd,port=1.1 -device usb-mouse,port=1.2) ;;
    ps2) ;;
    *) echo "run.sh: INPUT has to be usb, usb-mouse, usb-hub or ps2" >&2; exit 2 ;;
esac

if [ -n "$FORCE_TCG" ]; then
    qemu_args+=(-cpu "${CPU:-max}")
    note "FORCE_TCG=1, using TCG emulation"
elif [ -r /dev/kvm ] && [ -w /dev/kvm ]; then
    qemu_args+=(-enable-kvm -cpu "${CPU:-host}")
    note "using KVM; FORCE_TCG=1 to compare under emulation"
else
    qemu_args+=(-cpu "${CPU:-max}")
    note "/dev/kvm not usable, falling back to TCG emulation"
fi

if [ -n "$BOOT_SMOKE_SERIAL_SOCKET" ]; then
    qemu_args+=(
        -chardev "socket,id=ser0,path=${BOOT_SMOKE_SERIAL_SOCKET},server=on,wait=on"
        -serial chardev:ser0
    )
else
    qemu_args+=(
        -chardev "stdio,id=ser0,signal=off,mux=on,logfile=${LOG}"
        -serial chardev:ser0
    )
fi

qemu_args+=(
    -debugcon "file:${LOG%.log}.debug"
)

# Some distributions have the better card in a package of its own.
if [ -z "$GPU" ]; then
    GPU=virtio
    if ! qemu-system-x86_64 -device virtio-vga,help >/dev/null 2>&1; then
        note "this QEMU has no virtio-vga"
        GPU=vga
    fi
fi

# The BIOS can use all but the last one, which shows nothing before its driver is loaded.
case "$GPU" in
    virtio) qemu_args+=(-device virtio-vga) ;;
    vga) qemu_args+=(-device VGA) ;;
    virtio-only) qemu_args+=(-vga none -device virtio-gpu-pci) ;;
    *) echo "run.sh: GPU has to be virtio, vga or virtio-only" >&2; exit 2 ;;
esac

if [ -n "$QMP" ]; then
    qemu_args+=(-qmp "unix:${QMP},server=on,wait=off")
fi

if [ -n "$VNC" ]; then
    qemu_args+=(-display "vnc=unix:${VNC}")
elif [ -n "$HEADLESS" ]; then
    qemu_args+=(-display none)
elif [ -n "${DISPLAY:-}${WAYLAND_DISPLAY:-}" ]; then
    # The gtk backend on a Wayland-only session froze its own window until the
    # guest exited; SDL with guest GL off updates live.
    qemu_args+=(-display sdl,gl=off)
else
    qemu_args+=(-display none)
fi

# Drivers for old hardware are modules, which the kernel loads when it is told to.
modules=()
if [ "$AUDIO" = 1 ] && [ "$AUDIO_CARD" = sb16 ]; then
    modules+=(sb16)
fi
if [ "$FS_BUS" = ide ]; then
    modules+=(ata)
fi

# Positional arguments are kernel command-line words. --gdb is the one run.sh
# option: it adds QEMU's GDB stub. Values that need it are quoted for the
# kernel's cmdline parser.
kernel_cmd=""
for arg in "$@"; do
    case "$arg" in
        --gdb)
            qemu_args+=(-s -S)
            continue
            ;;
    esac
    if [[ "$arg" == *=* && "${arg#*=}" == *[\ \"\\]* ]]; then
        value="${arg#*=}"
        value="${value//\\/\\\\}"
        arg="${arg%%=*}=\"${value//\"/\\\"}\""
    fi
    kernel_cmd="${kernel_cmd:+$kernel_cmd }$arg"
done

if [ -n "$RUN_CMD" ] && [[ "$kernel_cmd" != *"init="* && "$kernel_cmd" != *"autorun="* ]]; then
    kernel_cmd="${kernel_cmd:+$kernel_cmd }init=\"$RUN_CMD\""
fi
if [ ${#modules[@]} -gt 0 ] && [[ "$kernel_cmd" != *"modules="* ]]; then
    kernel_cmd="${kernel_cmd:+$kernel_cmd }modules=$(IFS=,; echo "${modules[*]}")"
fi
if [ -n "$kernel_cmd" ]; then
    # QEMU ends an option at a comma, unless there are two of them.
    qemu_args+=(-fw_cfg "name=opt/fr-os/cmdline,string=${kernel_cmd//,/,,}")
fi

if [ -z "$RUN_TIMEOUT" ] || [ "$RUN_TIMEOUT" = 0 ]; then
    exec qemu-system-x86_64 "${qemu_args[@]}"
fi

watchdog_marker="${LOG}.watchdog"
rm -f "$watchdog_marker"
qemu-system-x86_64 "${qemu_args[@]}" &
qemu_pid=$!
watchdog_pid=""

cleanup() {
    if [ -n "$watchdog_pid" ]; then
        kill "$watchdog_pid" 2>/dev/null || true
        watchdog_pid=""
    fi
    if [ -n "$qemu_pid" ]; then
        kill -TERM "$qemu_pid" 2>/dev/null || true
    fi
    return 0
}
trap 'cleanup; exit 130' INT
trap 'cleanup; exit 143' TERM
trap cleanup EXIT

if [ "$RUN_TIMEOUT" -gt 0 ] 2>/dev/null; then
    # A sleep that outlives this script would keep its output open.
    ( sleep "$RUN_TIMEOUT" &
      sleep_pid=$!
      trap 'kill "$sleep_pid" 2>/dev/null; exit' TERM
      wait "$sleep_pid"
      : > "$watchdog_marker"
      kill -TERM "$qemu_pid" 2>/dev/null || true ) &
    watchdog_pid=$!
fi

if wait "$qemu_pid"; then
    status=0
else
    status=$?
fi

timed_out=0
if [ -e "$watchdog_marker" ]; then
    timed_out=1
fi

# Give QEMU a bounded window to flush the chardev before reading the log.
for _ in $(seq 1 50); do
    kill -0 "$qemu_pid" 2>/dev/null || break
    sleep 0.1
done
cleanup
wait "$qemu_pid" 2>/dev/null || true
qemu_pid=""

if [ ! -s "$LOG" ]; then
    echo "run.sh: $LOG is empty -- the guest produced no serial output at all," >&2
    echo "        which usually means it died before stage2's first print" >&2
    echo "        (check that the image is the one you just built)" >&2
elif [ "$DEBUG" = 1 ]; then
    note "---- $LOG (last 40 lines) ----"
    tail -n 40 "$LOG" >&2
    note "---- end of log, $(wc -l < "$LOG") lines total ----"
fi

if [ "$timed_out" -eq 1 ]; then
    echo "run.sh: stopped after ${RUN_TIMEOUT}s" >&2
    exit 0
fi
exit "$status"
