/*
 * storage.c - USB sticks, disks and card readers.
 *
 * They understand the commands of SCSI. Each goes through the "bulk-only transport": 31 bytes
 * with the command, then the data, then 13 bytes that say how it went.
 *
 * Filesystems call us with a spinlock, so a request is waited for with usb_poll(), and one
 * device does one thing at a time. That lock, or being in the thread of USB before the disks
 * are registered, also keeps requests from each other.
 */
#include <block.h>
#include <byteorder.h>
#include <klog.h>
#include <kstring.h>
#include <ktime.h>
#include <module.h>
#include <uapi/errno.h>
#include <usb.h>
#include <vfs.h>
#include <vmm.h>
#include <wait.h>

MODULE_DESCRIPTION("USB sticks and disks");
MODULE_DEPENDS("usbcore");

KLOG_SUBSYSTEM("usb-storage");

/* --------------------------------------------------------------- SCSI ------ */

enum scsi_command {
    SCSI_TEST_READY = 0x00, SCSI_GET_SENSE = 0x03, SCSI_INQUIRY = 0x12, SCSI_MODE_SENSE = 0x1A,
    SCSI_CAPACITY_10 = 0x25, SCSI_READ_10 = 0x28, SCSI_WRITE_10 = 0x2A, SCSI_FLUSH = 0x35,
    SCSI_READ_16 = 0x88, SCSI_WRITE_16 = 0x8A, SCSI_CAPACITY_16 = 0x9E,
};
#define CAPACITY_16_ACTION      0x10

enum sense {
    SENSE_NOT_READY = 2, SENSE_BAD_REQUEST = 5, SENSE_ATTENTION = 6, SENSE_PROTECTED = 7,
};
#define REASON_NO_MEDIUM        0x3A

struct inquiry {
    u8 kind;                    /* 0 is a disk, and the upper 3 bits if it is there */
    u8 rest[7];
    char vendor[8], product[16], version[4];
};

/* ---------------------------------------------------------- transport ------ */

#define COMMAND_SIGNATURE       0x43425355u
#define STATUS_SIGNATURE        0x53425355u

struct command_block {
    u32 signature, tag, length;
    u8 direction;               /* USB_FROM_DEVICE for data from it */
    u8 unit;
    u8 size;
    u8 command[16];
} __attribute__((packed));

struct status_block {
    u32 signature, tag, left;
    u8 status;
} __attribute__((packed));

_Static_assert(sizeof(struct command_block) == 31 && sizeof(struct status_block) == 13,
               "by the standard");

enum { STATUS_OK, STATUS_FAILED, STATUS_CONFUSED };
enum storage_request { STORAGE_RESET = 0xFF, STORAGE_GET_UNITS = 0xFE };

#define MAX_UNITS               8
#define MAX_TRANSFER            (64u * 1024)    /* some devices fail with more than 120 KiB */
#define TIMEOUT_NS              (20 * NSEC_PER_SEC)     /* a stick can clean up for long */
#define ATTEMPTS                3
#define READY_ATTEMPTS          30
#define READY_PAUSE_US          100000

struct storage {
    struct usb_interface *interface;
    const struct usb_endpoint *in, *out;
    u32 tag;
    unsigned users;             /* the driver, and each disk */
    unsigned unit_count;
    struct unit *units[MAX_UNITS];
    /* For the device, so they are not on the stack. */
    struct command_block command;
    struct status_block status;
    u8 sense[18];
    u8 data[64] __attribute__((aligned(8)));
};

/* A device can have several disks, such as the slots of a card reader. */
struct unit {
    struct block_device block;
    struct storage *storage;
    u8 number;
    bool large;                 /* needs the commands with 64 bits */
    bool protected, no_flush;
};

static void transfer_done(struct usb_transfer *t)
{
    __atomic_store_n((bool *)t->private, true, __ATOMIC_RELEASE);
}

/* Move data and wait for it. Returns the number of bytes or a negative errno. */
static int bulk(struct storage *s, const struct usb_endpoint *endpoint, void *data, u32 length)
{
    struct usb_device *dev = s->interface->device;
    bool done = false;
    struct usb_transfer t = {
        .device = dev, .endpoint = endpoint, .data = data, .length = length,
        .done = transfer_done, .private = &done,
    };
    u64 deadline = ktime_mono_ns() + TIMEOUT_NS;
    int rc = usb_submit(&t);

    if (rc < 0)
        return rc;
    while (!__atomic_load_n(&done, __ATOMIC_ACQUIRE)) {
        if (ktime_mono_ns() > deadline) {
            usb_clear_halt(dev, endpoint);
            return -ETIMEDOUT;
        }
        usb_poll(dev);
        pause_cpu();
    }
    return t.status < 0 ? t.status : (int)t.actual;
}

static int reset(struct storage *s)
{
    struct usb_device *dev = s->interface->device;
    int rc = usb_control(dev, USB_TO_DEVICE | USB_CLASS | USB_ON_INTERFACE, STORAGE_RESET, 0,
                         s->interface->number, NULL, 0);

    if (rc >= 0)
        rc = usb_clear_halt(dev, s->in);
    return rc < 0 ? rc : usb_clear_halt(dev, s->out);
}

static int read_status(struct storage *s)
{
    int rc = bulk(s, s->in, &s->status, sizeof(s->status));

    /* It may refuse once, which ends the data. */
    if (rc == -EPIPE && usb_clear_halt(s->interface->device, s->in) >= 0)
        rc = bulk(s, s->in, &s->status, sizeof(s->status));
    if (rc < 0)
        return rc;
    return rc == sizeof(s->status) && le32(s->status.signature) == STATUS_SIGNATURE &&
           le32(s->status.tag) == s->tag && s->status.status < STATUS_CONFUSED ? 0 : -EIO;
}

/* Returns the number of bytes, -EREMOTEIO if the disk says that it failed, or another
 * negative errno if the transport did. */
static int transport(struct storage *s, u8 unit, const u8 *command, u8 size, void *data,
                     u32 length, bool write)
{
    const struct usb_endpoint *endpoint = write ? s->out : s->in;
    int rc, moved = 0;

    s->command = (struct command_block){
        .signature = le32(COMMAND_SIGNATURE), .tag = le32(++s->tag), .length = le32(length),
        .direction = write ? 0 : USB_FROM_DEVICE, .unit = unit, .size = size,
    };
    memcpy(s->command.command, command, size);
    rc = bulk(s, s->out, &s->command, sizeof(s->command));
    if (rc >= 0 && length) {
        moved = bulk(s, endpoint, data, length);
        /* It has less than that, or does not want it. The status says more. */
        rc = moved == -EPIPE ? usb_clear_halt(s->interface->device, endpoint) : MIN(moved, 0);
        moved = MAX(moved, 0);
    }
    if (rc >= 0)
        rc = read_status(s);
    if (rc < 0) {
        reset(s);
        return rc;
    }
    if (s->status.status == STATUS_FAILED)
        return -EREMOTEIO;
    return (int)MIN((u32)moved, length - MIN(le32(s->status.left), length));
}

/* ------------------------------------------------------------ commands ----- */

/* Why the last command failed, as enum sense, or a negative errno. */
static int get_sense(struct unit *u)
{
    struct storage *s = u->storage;
    const u8 command[6] = { SCSI_GET_SENSE, 0, 0, 0, sizeof(s->sense) };
    int rc;

    memset(s->sense, 0, sizeof(s->sense));
    rc = transport(s, u->number, command, sizeof(command), s->sense, sizeof(s->sense), false);
    return rc < 0 ? rc : s->sense[2] & 0xF;
}

/* Returns the number of bytes or a negative errno. */
static int run(struct unit *u, const u8 *command, u8 size, void *data, u32 length, bool write)
{
    int rc = -EIO;

    for (unsigned i = 0; i < ATTEMPTS; i++) {
        int sense;

        rc = transport(u->storage, u->number, command, size, data, length, write);
        if (rc >= 0 || rc == -ENODEV)
            return rc;
        if (rc != -EREMOTEIO)
            continue;
        rc = -EIO;
        sense = get_sense(u);
        switch (sense) {
        case SENSE_BAD_REQUEST:
            return -EOPNOTSUPP;
        case SENSE_PROTECTED:
            return -EROFS;
        case SENSE_NOT_READY:
            if (u->storage->sense[12] == REASON_NO_MEDIUM)
                return -ENODEV;
            break;
        }
    }
    return rc;
}

static void put_be32(u8 *to, u32 value)
{
    value = to_be32(value);
    memcpy(to, &value, sizeof(value));
}

static u32 get_be32(const u8 *from)
{
    u32 value;

    memcpy(&value, from, sizeof(value));
    return from_be32(value);
}

static int move_blocks(struct unit *u, u64 block, u32 count, void *data, bool write)
{
    u32 length = count * BLOCK_SECTOR_SIZE << u->block.block_shift;
    u8 command[16] = { 0 };
    int rc;

    if (u->large) {
        command[0] = write ? SCSI_WRITE_16 : SCSI_READ_16;
        put_be32(command + 2, (u32)(block >> 32));
        put_be32(command + 6, (u32)block);
        put_be32(command + 10, count);
    } else {
        command[0] = write ? SCSI_WRITE_10 : SCSI_READ_10;
        put_be32(command + 2, (u32)block);
        command[7] = (u8)(count >> 8);
        command[8] = (u8)count;
    }
    rc = run(u, command, u->large ? 16 : 10, data, length, write);
    return rc < 0 ? rc : (u32)rc == length ? 0 : -EIO;
}

static int transfer(struct block_device *dev, u64 lba, u32 count, u8 *data, bool write)
{
    struct unit *u = dev->private;

    while (count) {
        u32 n = MIN(count, MAX_TRANSFER / BLOCK_SECTOR_SIZE);
        int rc = move_blocks(u, lba >> dev->block_shift, n >> dev->block_shift, data, write);

        if (rc < 0) {
            klog(KLOG_WARN, "%s: error %d when %s sector %llu", dev->name, -rc,
                 write ? "writing" : "reading", (unsigned long long)lba);
            return -EIO;
        }
        lba += n;
        count -= n;
        data += (size_t)n * BLOCK_SECTOR_SIZE;
    }
    return 0;
}

static int storage_read(struct block_device *dev, u64 lba, u32 count, void *data)
{
    return transfer(dev, lba, count, data, false);
}

static int storage_write(struct block_device *dev, u64 lba, u32 count, const void *data)
{
    return transfer(dev, lba, count, (u8 *)(uintptr_t)data, true);
}

static int storage_flush(struct block_device *dev)
{
    const u8 command[10] = { SCSI_FLUSH };
    struct unit *u = dev->private;
    int rc;

    if (u->no_flush)
        return 0;
    rc = run(u, command, sizeof(command), NULL, 0, false);
    /* Without a cache it does not have to know this. */
    u->no_flush = rc == -EOPNOTSUPP;
    return u->no_flush ? 0 : MIN(rc, 0);
}

/* --------------------------------------------------------------- disks ----- */

/* A disk needs a moment after it was plugged in. */
static int wait_ready(struct unit *u)
{
    const u8 command[6] = { SCSI_TEST_READY };
    int rc = -EIO;

    for (unsigned i = 0; i < READY_ATTEMPTS; i++) {
        rc = run(u, command, sizeof(command), NULL, 0, false);
        if (rc >= 0 || rc == -ENODEV || u->storage->interface->device->gone)
            break;
        wait_sleep_us(READY_PAUSE_US);
    }
    return rc;
}

static int read_capacity(struct unit *u)
{
    const u8 small[10] = { SCSI_CAPACITY_10 };
    const u8 large[16] = { SCSI_CAPACITY_16, CAPACITY_16_ACTION, [13] = 32 };
    u8 *data = u->storage->data;
    u64 last;
    u32 size;
    int rc = run(u, small, sizeof(small), data, 8, false);

    if (rc < 8)
        return rc < 0 ? rc : -EIO;
    last = get_be32(data);
    size = get_be32(data + 4);
    if (last == ~0u) {
        rc = run(u, large, sizeof(large), data, 32, false);
        if (rc < 12)
            return rc < 0 ? rc : -EIO;
        last = (u64)get_be32(data) << 32 | get_be32(data + 4);
        size = get_be32(data + 8);
        u->large = true;
    }
    if (size < BLOCK_SECTOR_SIZE || size > PAGE_SIZE || size & (size - 1)) {
        klog(KLOG_WARN, "blocks of %u bytes, which is not supported", size);
        return -EOPNOTSUPP;
    }
    u->block.block_shift = (u8)__builtin_ctz(size / BLOCK_SECTOR_SIZE);
    u->block.sectors = (last + 1) << u->block.block_shift;
    return 0;
}

static void read_protection(struct unit *u)
{
    const u8 command[6] = { SCSI_MODE_SENSE, 0, 0x3F, 0, 4 };
    u8 *data = u->storage->data;

    if (run(u, command, sizeof(command), data, 4, false) >= 3)
        u->protected = data[2] & 0x80;
}

static void storage_put(struct storage *s)
{
    if (!--s->users)
        kfree(s, sizeof(*s));
}

/* Under vfs_lock(), when nobody uses the disk any more. */
static void unit_release(struct block_device *dev)
{
    struct unit *u = dev->private;

    storage_put(u->storage);
    kfree(u, sizeof(*u));
}

static struct unit *unit_find(struct storage *s, u8 number)
{
    const u8 command[6] = { SCSI_INQUIRY, 0, 0, 0, sizeof(struct inquiry) };
    const struct inquiry *inquiry = (const void *)s->data;
    struct unit *u = kmalloc_zeroed(sizeof(*u));
    int rc;

    if (!u)
        return NULL;
    u->storage = s;
    u->number = number;
    rc = run(u, command, sizeof(command), s->data, sizeof(*inquiry), false);
    if (rc >= 0 && inquiry->kind != 0)
        rc = -ENODEV;           /* a CD drive, for example */
    if (rc >= 0)
        klog(KLOG_INFO, "%s: %.8s %.16s", s->interface->device->name, inquiry->vendor,
             inquiry->product);
    if (rc >= 0)
        rc = wait_ready(u);
    if (rc >= 0)
        rc = read_capacity(u);
    if (rc < 0) {
        klog(KLOG_INFO, "%s: no disk in unit %u: error %d", s->interface->device->name, number,
             -rc);
        kfree(u, sizeof(*u));
        return NULL;
    }
    read_protection(u);
    u->block.owner = THIS_MODULE;
    u->block.prefix = "sd";
    u->block.read = storage_read;
    u->block.write = u->protected ? NULL : storage_write;
    u->block.flush = storage_flush;
    u->block.release = unit_release;
    u->block.private = u;
    return u;
}

/* -------------------------------------------------------------- driver ----- */

static int start(struct storage *s)
{
    struct usb_interface *i = s->interface;
    u8 *last = s->data;
    unsigned count = 1;
    int rc;

    for (unsigned n = 0; n < i->endpoint_count; n++) {
        const struct usb_endpoint *e = &i->endpoints[n];

        if (e->type == USB_BULK)
            *(e->address & USB_FROM_DEVICE ? &s->in : &s->out) = e;
    }
    if (!s->in || !s->out)
        return -ENODEV;
    rc = usb_open(i->device, s->in);
    if (rc == 0)
        rc = usb_open(i->device, s->out);
    if (rc < 0)
        return rc;
    /* With only one it does not have to know this. */
    if (usb_control(i->device, USB_FROM_DEVICE | USB_CLASS | USB_ON_INTERFACE,
                    STORAGE_GET_UNITS, 0, i->number, last, 1) == 1)
        count = MIN(*last + 1u, (unsigned)MAX_UNITS);
    /* Nobody can use the first one before the last one was asked. */
    for (unsigned n = 0; n < count; n++) {
        struct unit *u = unit_find(s, (u8)n);

        if (u)
            s->units[s->unit_count++] = u;
    }
    return s->unit_count ? 0 : -ENODEV;
}

static void stop(struct storage *s)
{
    if (s->in)
        usb_close(s->interface->device, s->in);
    if (s->out)
        usb_close(s->interface->device, s->out);
}

static int storage_probe(struct usb_interface *interface)
{
    struct storage *s = kmalloc_zeroed(sizeof(*s));
    unsigned found;
    int rc;

    if (!s)
        return -ENOMEM;
    s->interface = interface;
    s->users = 1;
    rc = start(s);
    if (rc < 0) {
        stop(s);
        storage_put(s);
        return rc;
    }
    interface->driver_data = s;
    found = s->unit_count;
    s->unit_count = 0;
    s->users += found;
    for (unsigned i = 0; i < found; i++) {
        struct unit *u = s->units[i];

        if (block_register(&u->block) == 0)
            s->units[s->unit_count++] = u;
        else
            unit_release(&u->block);
    }
    return 0;
}

static void storage_remove(struct usb_interface *interface)
{
    struct storage *s = interface->driver_data;

    /* After this no request runs, and the disks may be used until later. */
    for (unsigned i = 0; i < s->unit_count; i++)
        block_disconnect(&s->units[i]->block);
    stop(s);
    for (unsigned i = 0; i < s->unit_count; i++)
        block_unregister(&s->units[i]->block);
    vfs_lock();
    storage_put(s);
    vfs_unlock();
}

static const struct usb_id ids[] = {
    { .vendor = USB_ANY, .product = USB_ANY, .class_code = 0x080650, .class_mask = 0xFFFFFF },
    { 0 },
};
MODULE_USB_TABLE(ids);

static struct usb_driver driver = {
    .name = "usb-storage", .ids = ids, .probe = storage_probe, .remove = storage_remove,
};

static int storage_init(void)
{
    usb_register_driver(&driver);
    return 0;
}

static void storage_exit(void)
{
    usb_unregister_driver(&driver);
}

module_init(storage_init);
module_exit(storage_exit);
