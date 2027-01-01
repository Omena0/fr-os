# Windows

Fr OS can be built and run in WSL 2, the Linux that comes with Windows. `run.sh` and the Makefile need nothing special for it. This page follows from what they use, and **has not been tried on a Windows computer yet**.

## Setup

In PowerShell, as an administrator, and then restart:

```powershell
wsl --install -d Ubuntu
```

In the Ubuntu window:

```sh
sudo apt-get update
sudo apt-get install -y build-essential e2fsprogs fdisk git python3 qemu-system-x86 qemu-system-gui
sudo usermod -aG kvm "$USER"
```

Close all Ubuntu windows and run `wsl --shutdown`, so that the new group counts. Then:

```sh
git clone https://github.com/Omena0/fr-os.git ~/fr-os
cd ~/fr-os
make -j8 KBD_LAYOUT=fi
./run.sh
```

- Keep the repository in the home directory of Linux, not under `/mnt/c`. That is a lot slower, and does not keep Linux file modes.
- `KBD_LAYOUT` is `fi` or `us`. Without it the build asks Linux for the layout, which does not know the one of Windows.
- To only run a release, unpack its archive in the home directory and start `./run.sh` there.

## Speed

`run.sh` uses `/dev/kvm` if it is there, and emulates the processor otherwise. Everything works either way, but emulation is much slower. `DEBUG=1 ./run.sh` says which one it is.

KVM in WSL needs virtualization to be passed on, which is the default of Windows 11. If `/dev/kvm` is missing, put this into `%UserProfile%\.wslconfig` and run `wsl --shutdown`:

```ini
[wsl2]
nestedVirtualization=true
```

## Window and sound

WSL shows the windows of Linux programs and plays their sound by itself on Windows 11 and recent versions of Windows 10. If there is no window, update it with `wsl --update`. If QEMU complains about sound, use `AUDIO=0 ./run.sh`.

## Without WSL

There is no script for the QEMU that runs on Windows itself. The images in a release would boot with it, but `/host` would be missing: that QEMU cannot share directories over 9P.

## Related Documents

- [run-script.md](run-script.md)
- [qemu-setup.md](qemu-setup.md)
