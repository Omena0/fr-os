/*
 * devices.c - loading the drivers of the devices that are there.
 *
 * tools/modules_index.py makes a file from the tables of ids in the modules. Each of its
 * lines has a bus, a name and, as hexadecimal numbers, the members of a struct pci_id, which
 * are the same for the other buses. There is
 * one in the initrd, for what is needed to get at the root filesystem, and one with the
 * modules in /lib/modules.
 */
#include <export.h>
#include <initrd.h>
#include <klog.h>
#include <kstring.h>
#include <module.h>
#include <pci.h>
#include <types.h>
#include <uapi/errno.h>
#include <vfs.h>
#include <vmm.h>

KLOG_SUBSYSTEM("module");

#define INDEX_NAME "modules.devices"

/* The next word of a line, which gets a NUL at its end. NULL after the last one. */
static char *next_word(char **line)
{
    char *word = *line, *end;

    while (*word == ' ')
        word++;
    if (!*word)
        return NULL;
    for (end = word; *end && *end != ' '; end++)
        ;
    *line = *end ? end + 1 : end;
    *end = '\0';
    return word;
}

/* Whether a module for devices like `id` is needed. */
typedef bool (*wanted_fn)(const struct pci_id *id, const void *arg);

static void load_for_line(char *line, const char *bus, wanted_fn wanted, const void *arg)
{
    const char *line_bus = next_word(&line), *name = next_word(&line);
    unsigned long number[4];
    struct pci_id id;
    int rc;

    if (!name || strcmp(line_bus, bus))
        return;
    for (int i = 0; i < 4; i++) {
        const char *word = next_word(&line);

        if (!word || !kstrtoul(word, &number[i], 16))
            return;
    }
    id = (struct pci_id){ .vendor = (u16)number[0], .device = (u16)number[1],
                          .class_code = (u32)number[2], .class_mask = (u32)number[3] };
    if (!wanted(&id, arg))
        return;
    rc = module_request(name);
    if (rc < 0)
        klog(KLOG_ERROR, "%s: error %d", name, -rc);
}

static void load_for_index(const char *text, size_t size, const char *bus, wanted_fn wanted,
                           const void *arg)
{
    char line[MODULE_NAME_MAX + 56];
    size_t length = 0;

    for (size_t i = 0; i < size; i++) {
        if (text[i] != '\n') {
            if (length < sizeof(line) - 1)
                line[length++] = text[i];
            continue;
        }
        line[length] = '\0';
        length = 0;
        load_for_line(line, bus, wanted, arg);
    }
}

static void load_from_initrd(const char *bus, wanted_fn wanted, const void *arg)
{
    size_t size;
    const char *text = initrd_find(INDEX_NAME, &size);

    if (text)
        load_for_index(text, size, bus, wanted, arg);
}

static void load_from_root(const char *bus, wanted_fn wanted, const void *arg)
{
    struct vfs_path path;
    void *text;
    size_t size;
    int rc;

    if (!vfs_mounted() || vfs_lookup(NULL, MODULE_DIRECTORY "/" INDEX_NAME, true, &path) < 0)
        return;
    rc = vfs_read_all(path.dentry->d_inode, &text, &size);
    vfs_path_put(&path);
    if (rc < 0)
        return;
    load_for_index(text, size, bus, wanted, arg);
    kfree(text, size);
}

/* --------------------------------------------------- devices that plug in -- */

static bool is_for_device(const struct pci_id *id, const void *arg)
{
    const struct device_id *device = arg;

    return (id->vendor == PCI_ANY || id->vendor == device->vendor) &&
           (id->device == PCI_ANY || id->device == device->product) &&
           ((id->class_code ^ device->class_code) & id->class_mask) == 0;
}

void modules_load_for(const char *bus, const struct device_id *device)
{
    load_from_initrd(bus, is_for_device, device);
    load_from_root(bus, is_for_device, device);
}
EXPORT_SYMBOL(modules_load_for);

/* ------------------------------------------------------------- at the boot -- */

static bool is_there(const struct pci_id *id, const void *arg)
{
    (void)arg;
    return pci_has_free_device(id);
}

/* Drivers of devices that cannot be found without trying. They are for everything that PCs
 * still have; those for older hardware have to be asked for. */
static const char *const always[] = { "ps2" };

void modules_load_early_devices(void)
{
    for (size_t i = 0; i < ARRAY_SIZE(always); i++) {
        int rc = module_request(always[i]);

        if (rc < 0)
            klog(rc == -ENODEV ? KLOG_INFO : KLOG_ERROR, "%s: error %d", always[i], -rc);
    }
    load_from_initrd("pci", is_there, NULL);
}

void modules_load_devices(void)
{
    load_from_root("pci", is_there, NULL);
}
