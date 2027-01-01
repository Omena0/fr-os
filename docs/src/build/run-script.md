# run.sh — Running Fr OS under QEMU

`run.sh` boots `build/os.img` (and the second-disk filesystem image
`build/fs.img`) under `qemu-system-x86_64`. It is the script `make run`,
`make check`, and the host-side test harnesses all drive.

## Usage

```sh
./run.sh                                   # interactive, kernel defaults
./run.sh loglevel=0 postloglevel=0         # verbose kernel logging
./run.sh init=hello                        # run a command after boot
./run.sh init="hello arg"                  # values with spaces are quoted
./run.sh --gdb loglevel=2                  # QEMU GDB stub on :1234
RUN_TIMEOUT=15 ./run.sh init=gfx_sound_test
make run RUN_CMD=hello                     # passes init=hello for you
```

Every positional argument is a word of the kernel command line. If
`RUN_CMD` is set in the environment and no `init=`/`autorun=` argument is
given, `init=$RUN_CMD` is appended. The kernel command line is delivered
through QEMU's fw_cfg as the file `opt/fr-os/cmdline`; the kernel prints it
in the boot banner.

### Kernel command-line arguments

| Argument | Meaning |
|---|---|
| `loglevel=N` | Minimum kernel log level while booting: 0 DEBUG (default), 1 INFO, 2 WARN, 3 ERROR, 4 FATAL |
| `keyboard.layout=L` | What is printed on the keys: `us` or `fi` |
| `root=D` | The disk or partition for `/`, such as `/dev/vda1`. Without it, the first whole disk with a filesystem |
| `ro` | Mount that read-only |
| `noapic` | Use the PIC and the old timer, as on a machine without an APIC |
| `postloglevel=N` | Minimum kernel log level once PID 1 is up (default WARN) |
| `init=CMD` | Command for the shell, which init runs once after the banner (alias: `autorun=CMD`) |
| `NAME=V` | With a name in capitals: a variable for init and all programs, such as `PS1` or `TZ` |
| `AUTOLOGIN=U` | The user who is logged in after the start. With nothing after the `=`, it asks |

`CMD` is anything that `sh -c` takes, such as `init='ls / | head -3'`.

## Environment

| Variable | Default | Meaning |
|---|---|---|
| `IMAGE` | `build/os.img` | Boot disk image |
| `FS_IMAGE` | `build/fs.img` | Second disk (root filesystem); omitted if the file is missing. The guest writes to it, and `make` overwrites it when a program or `filesystem/` changes |
| `FS_BUS` | `virtio` | How that disk is connected: `virtio`, `nvme`, `ahci` for SATA, or `ide` for the old ATA driver. With `9p` there is no disk, and the root filesystem is the directory `FS_DIR` |
| `FS_OPTIONS` | unset | More for QEMU's `nvme` or `ide-hd` device, for example `logical_block_size=4096,physical_block_size=4096` |
| `FS_DIR` | `filesystem` | See `FS_BUS`. The guest writes to it |
| `HOST_DIR` | `host` | A directory to share with the guest, which has it at `/host`. Nothing is shared if it does not exist, if this is empty, or with `FS_BUS=9p`. See [host-share.md](../filesystem/host-share.md) |
| `DISKS` | none | Images of more disks, separated by colons. They are virtio disks after the one with the root filesystem: `/dev/vdb`, `/dev/vdc` and so on. `mount /dev/vdb /mnt` in the guest makes the files available |
| `MEM` | `4G` | Guest RAM |
| `SMP` | `1` | Guest CPUs (1 is required; see `sched_init`) |
| `MACHINE` | `pc,acpi=off` | QEMU machine type (ACPI off: the kernel has no ACPI support). `q35,acpi=off` has PCI Express; its IDE disks are on AHCI |
| `LOG` | `build/serial.log` | Serial log destination (and `<LOG>.debug` for port 0xE9) |
| `RUN_TIMEOUT` | unset | Seconds before a bounded non-interactive run stops QEMU; `0` or unset is interactive |
| `DEBUG` | `0` | `1` enables run.sh diagnostics and tails the log |
| `CPU` | `host`, or `max` with TCG | The model for `-cpu`, for example `host,-x2apic` |
| `FORCE_TCG` | unset | Any value pins `-cpu max` (TCG) instead of KVM |
| `HEADLESS` | unset | Any value forces `-display none` |
| `VNC` | unset | A path: show the screen on a VNC server at that Unix socket, and not in a window |
| `GPU` | `virtio`, or `vga` if QEMU does not have it | The graphics card: `virtio`, `vga` for the old one, or `virtio-only` for one that the BIOS cannot use, so nothing is visible until its driver is loaded |
| `AUDIO` | `1` | `0` omits the sound card and its module |
| `INPUT` | `usb` | Keyboard and pointer: `usb` (with a tablet, so the pointer is where that of the host is), `usb-mouse`, `usb-hub` or `ps2` |
| `AUDIO_CARD` | `hda` | The sound card: `hda` or `sb16` |
| `QMP` | unset | The path of a socket for the control protocol of QEMU |
| `HDA_OPTIONS` | unset | More for QEMU's `intel-hda`, for example `msi=off` |
| `AUDIO_BACKEND` | `pa` | QEMU `-audiodev` backend (`pa`, `alsa`, `sdl`, `none`, ...) |
| `RUN_CMD` | unset | Startup command passed as `init=` |
| `BOOT_SMOKE_SERIAL_SOCKET` | unset | Put serial on a unix socket instead of stdio (used by `boot_smoke.py`) |

## Behaviour

- **Accelerator**: KVM with `-cpu host` when `/dev/kvm` is readable and
  writable, otherwise TCG with `-cpu max`. `FORCE_TCG=1` pins TCG.
- **Serial**: one COM1 chardev tees the guest's serial to both stdio and
  `$LOG` via QEMU's `logfile=`. In `BOOT_SMOKE_SERIAL_SOCKET` mode the guest
  serial is a unix socket instead, the guest starts when somebody connects, and
  that program writes the log. QEMU puts a byte in its own log file twice each
  time the reader of a socket is slow.
- **Display**: with `GPU=virtio` the guest follows the size of the window. There is a window only when `HEADLESS` is unset and `DISPLAY` or
  `WAYLAND_DISPLAY` is set. It uses SDL with guest GL disabled
  (`-display sdl,gl=off`); the GTK backend on a Wayland-only session froze
  its own menus while the guest animated. Otherwise `-display none`.
- **Bounded runs** (`RUN_TIMEOUT=N`): QEMU runs in the background. A watchdog
  writes `${LOG}.watchdog` before sending SIGTERM to QEMU, so the marker
  distinguishes a timeout from a clean exit. run.sh then gives QEMU up to
  five seconds to drain the serial chardev before reading the log. A timed
  out run prints `run.sh: stopped after Ns` and exits 0; the serial log is
  the verdict, not the exit code. An empty log prints an error to stderr.
- **Signals**: SIGINT/SIGTERM stop QEMU with SIGTERM (never SIGKILL, which
  truncates the serial log).

SIGKILL is deliberately never used here: QEMU's chardev writes are
asynchronous, and killing it loses the tail of the serial log, which reads
as a hang at the last printed line rather than as a failure.

`qemu-system-x86_64` receives the image drives, an optional sound card, serial
chardev, `-debugcon`, `-device VGA`, the display option, and (when kernel
arguments are present) `-fw_cfg name=opt/fr-os/cmdline,string=...`. Additional
QEMU arguments are not accepted as positionals; everything goes to the kernel.
