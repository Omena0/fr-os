/*
 * devices.c - loading the drivers of the devices that are there.
 *
 * tools/modules_index.py makes a file from the tables of PCI ids in the modules. Each of
 * its lines has a name and, as hexadecimal numbers, the members of a struct pci_id. There is
 * one in the initrd, for what is needed to get at the root filesystem, and one with the
 * modules in /lib/modules.
 */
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

#define INDEX_NAME "modules.pci"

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

static void load_for_line(char *line)
{
    const char *name = next_word(&line);
    unsigned long number[4];
    struct pci_id id;
    int rc;

    for (int i = 0; i < 4; i++) {
        const char *word = name ? next_word(&line) : NULL;

        if (!word || !kstrtoul(word, &number[i], 16))
            return;
    }
    id = (struct pci_id){ .vendor = (u16)number[0], .device = (u16)number[1],
                          .class_code = (u32)number[2], .class_mask = (u32)number[3] };
    if (!pci_has_free_device(&id))
        return;
    rc = module_request(name);
    if (rc < 0)
        klog(KLOG_ERROR, "%s: error %d", name, -rc);
}

static void load_for_index(const char *text, size_t size)
{
    char line[MODULE_NAME_MAX + 48];
    size_t length = 0;

    for (size_t i = 0; i < size; i++) {
        if (text[i] != '\n') {
            if (length < sizeof(line) - 1)
                line[length++] = text[i];
            continue;
        }
        line[length] = '\0';
        length = 0;
        load_for_line(line);
    }
}

/* Drivers of devices that cannot be found without trying. They are for everything that PCs
 * still have; those for older hardware have to be asked for. */
static const char *const always[] = { "ps2" };

void modules_load_early_devices(void)
{
    size_t size;
    const char *text = initrd_find(INDEX_NAME, &size);

    for (size_t i = 0; i < ARRAY_SIZE(always); i++) {
        int rc = module_request(always[i]);

        if (rc < 0)
            klog(rc == -ENODEV ? KLOG_INFO : KLOG_ERROR, "%s: error %d", always[i], -rc);
    }
    if (text)
        load_for_index(text, size);
}

void modules_load_devices(void)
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
    load_for_index(text, size);
    kfree(text, size);
}
