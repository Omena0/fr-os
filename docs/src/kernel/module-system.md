# Kernel Modules

A module is a part of the kernel in a file of its own, `/lib/modules/<name>.ko`. It can be loaded while the system runs, and removed again. Drivers and filesystems that not everybody needs are modules.

The code is in `src/kernel/module/`, and `src/kernel/include/module.h` is what a module includes.

## Using Modules

| Command | What it does |
|---|---|
| `lsmod` | List the modules in the kernel, from `/proc/modules` |
| `insmod name [parameter=value]...` | Load a module of `/lib/modules`, or a file |
| `rmmod name` | Remove it |
| `modinfo name` | What it is, what it needs and its parameters |

On the command line of the kernel, `modules=a,b` loads modules at boot, and `<module>.<parameter>=<value>` sets a parameter. That also works for a driver that is built in.

`mount -t <type>` loads the module of that name when the kernel does not know the type.

These parts of Fr OS are modules, because they are for old hardware or volumes:

| Module | |
|---|---|
| `ahci` | SATA disks, `/dev/sda` and so on. Loaded when there is such a controller |
| `ata` | IDE disks, `/dev/hda` to `/dev/hdd` |
| `frfs` | The FrFS filesystem |
| `hda` | Intel High Definition Audio. Loaded when there is such a device |
| `nvme` | NVM Express disks, `/dev/nvme0n1` and so on. Loaded when there is such a controller |
| `virtiogpu` | The graphics card of virtual machines |
| `ps2` | PS/2 keyboard and mouse. Always loaded |
| `usbcore`, `xhci`, `usbhid` | [USB](../drivers/usb.md), with keyboards, mice and tablets |
| `usbstorage` | USB sticks and disks |
| `sb16` | The Sound Blaster 16 |

`run.sh` asks for the ones that the machine needs. When no driver finds a root filesystem, the kernel tries `frfs` and `ata` from the initrd.

## Writing One

```c
#include <module.h>

MODULE_DESCRIPTION("An example");

static u32 speed = 10;
MODULE_PARAM(speed, "how fast it goes");

static int example_init(void)
{
    return speed ? 0 : -EINVAL;
}

static void example_exit(void)
{
}

module_init(example_init);
module_exit(example_exit);
```

The same source can be built into the kernel. The init function then runs at boot, in the order of `bus_initcall()`, `fs_initcall()` and `module_init()`. In a module, the three are the same.

- The init function returns 0 or a negative errno. `-ENODEV` means that there is no such hardware. After an error nothing may be left of it: the memory is freed.
- The exit function undoes everything. A module without one cannot be removed.
- `MODULE_DEPENDS("a,b")` names the modules whose symbols it uses. They are loaded first, and stay as long as this one.
- A parameter is a `bool`, `int`, `u32` or an array of `char`.

In the Makefile, a module is a name in `MODULES` with its sources in `MODULE_SRC_<name>`. `make BUILTIN="name"` links it into the kernel. The build stops when a module needs a symbol that nothing exports.

## Symbols

A module can use what has `EXPORT_SYMBOL()` after its definition, in the kernel or in a module that it depends on. Anything else is an error when it is loaded, and the log has the name.

## Staying While It Is in Use

The kernel counts who uses a module, and `delete_module` is `EBUSY` while the count is not 0. What a module registers has an `owner`, which is `THIS_MODULE`:

| What | In use while |
|---|---|
| `struct file_ops` | a file with them is open |
| `struct fs_type` | a filesystem of the type is mounted |
| `struct block_device` | the disk is mounted, or open in `/dev` |
| `struct audio_device` | it plays |
| The module itself | another module depends on it |

## System Calls

| Number | Call | |
|---|---|---|
| 257 | `init_module(image, size, params)` | Load from memory |
| 258 | `finit_module(fd, params, flags)` | Load from a file. `flags` has to be 0 |
| 259 | `delete_module(name, flags)` | Remove. It never waits |

| Error | Meaning |
|---|---|
| `ENOEXEC` | Not a module, or built for another kernel |
| `ENOENT` | It needs a symbol or a module that is not there, or there is no such parameter |
| `EEXIST` | It is loaded already |
| `ELOOP` | It needs itself |
| `EINVAL` | A parameter has a bad value |
| `EBUSY` | It is in use, or cannot be removed |

Anything else is what the init function returned.

## How It Works

**The file** is a relocatable object (`ld -r`). `.modinfo` has the texts that `modinfo` shows.

**The kernel it is for.** The build puts a digest of all headers and compiler flags into the kernel and into each module. A module with another digest is refused. So a structure can change without a thought for old modules, and every module has to be rebuilt with the kernel.

**The memory** is between `0xFFFFFFFFC0000000` and `0xFFFFFFFFE0000000`, less than 2 GiB from the kernel, so that both call each other directly. Code can be executed and not written, constants only be read, and data not be executed.

**Loading** is one at a time. An init function may ask for another module with `module_request()`.

**The initrd** can have modules too, and is looked at before `/lib/modules`. That is how the driver for the root filesystem can be one.

## Not There Yet

- Any process can load a module, because there are no users and capabilities. It will need `CAP_SYS_MODULE`.
- Signatures.
- Loading a driver when its device is found.

## Related Documents

- [overview.md](overview.md)
- [drivers/pci.md](../drivers/pci.md)
- [filesystem/procfs.md](../filesystem/procfs.md)
