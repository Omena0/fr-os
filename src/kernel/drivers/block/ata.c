/*
 * ata.c - ATA PIO block driver.
 *
 * Two channels, master and slave on each, 28-bit LBA addressing and 512-byte
 * sectors. Transfers are polled, not interrupt-driven: a boot-time filesystem
 * read has no other work to overlap, and polling keeps the driver usable before
 * the interrupt layer is ready. QEMU's IDE controller implements all of this.
 *
 * This is the driver for old hardware: it needs nothing but fixed I/O ports. A
 * virtio disk is much faster, see virtio_blk.c.
 */
#include <block.h>
#include <io.h>
#include <klog.h>
#include <kstring.h>
#include <module.h>
#include <wait.h>
#include <uapi/errno.h>

MODULE_DESCRIPTION("Old disks: ATA with fixed ports and programmed I/O");

KLOG_SUBSYSTEM("ata");

#define ATA_PRIMARY_IO    0x1F0
#define ATA_PRIMARY_CTRL  0x3F6
#define ATA_SECONDARY_IO  0x170
#define ATA_SECONDARY_CTRL 0x376

/* Register offsets from the I/O base. */
#define ATA_REG_DATA   0
#define ATA_REG_ERROR  1
#define ATA_REG_SECCOUNT 2
#define ATA_REG_LBA0   3
#define ATA_REG_LBA1   4
#define ATA_REG_LBA2   5
#define ATA_REG_DRIVE  6
#define ATA_REG_STATUS 7
#define ATA_REG_CMD    7
#define ATA_REG_ALTSTATUS 0

/* Status bits. */
#define ATA_SR_BSY  0x80
#define ATA_SR_DRDY 0x40
#define ATA_SR_DF   0x20
#define ATA_SR_DRQ  0x08
#define ATA_SR_ERR  0x01

/* Commands. */
#define ATA_CMD_READ_PIO  0x20
#define ATA_CMD_WRITE_PIO 0x30
#define ATA_CMD_IDENTIFY  0xEC
#define ATA_CMD_FLUSH     0xE7

#define ATA_MAX_SECTORS   256u    /* per command, 28-bit addressing */

/* How long a drive may be busy. It has to be real time, because what the drive waits
 * for is: a disk that spins up, or under QEMU the disk of the host. Giving up while
 * the drive is still busy makes the commands after this one fail too. ATA allows
 * emptying the write cache to take more than 30 s. */
#define ATA_TIMEOUT_US       (30 * 1000000ull)
#define ATA_FLUSH_TIMEOUT_US (120 * 1000000ull)

struct ata_drive {
    u16 io;
    u16 ctrl;
    u8 slave;
    bool present;
    bool lba48;
    u32 sectors;
};

#define ATA_MAX_DRIVES 4      /* two channels, two drives on each */

static struct block_device ata_devices[ATA_MAX_DRIVES];
static struct ata_drive ata_drives[ATA_MAX_DRIVES];

static int ata_wait_for(struct ata_drive *d, u8 mask, u8 value, u64 timeout_us)
{
    u64 start = rdtsc();
    u64 limit = wait_us_to_tsc(timeout_us);
    u8 status;

    while (((status = inb(d->io + ATA_REG_STATUS)) & mask) != value) {
        if (rdtsc() - start > limit) {
            klog(KLOG_ERROR, "drive at %x timed out, status %x", d->io, status);
            return -EIO;
        }
        io_wait();
    }
    return 0;
}

static int ata_wait(struct ata_drive *d, u8 mask, u8 value)
{
    return ata_wait_for(d, mask, value, ATA_TIMEOUT_US);
}

static void ata_delay400ns(struct ata_drive *d)
{
    (void)inb(d->ctrl + ATA_REG_ALTSTATUS);
    (void)inb(d->ctrl + ATA_REG_ALTSTATUS);
    (void)inb(d->ctrl + ATA_REG_ALTSTATUS);
    (void)inb(d->ctrl + ATA_REG_ALTSTATUS);
}

/* Select the drive and wait for it to stop being busy. */
static int ata_select(struct ata_drive *d, u32 lba)
{
    outb(d->io + ATA_REG_DRIVE,
         0xE0 | (d->slave ? 0x10 : 0) | ((lba >> 24) & 0x0F));
    ata_delay400ns(d);
    return ata_wait(d, ATA_SR_BSY, 0);
}

static int ata_identify(struct ata_drive *d)
{
    u16 id[256];

    outb(d->io + ATA_REG_DRIVE, 0xA0 | (d->slave ? 0x10 : 0));
    ata_delay400ns(d);

    outb(d->io + ATA_REG_SECCOUNT, 0);
    outb(d->io + ATA_REG_LBA0, 0);
    outb(d->io + ATA_REG_LBA1, 0);
    outb(d->io + ATA_REG_LBA2, 0);
    outb(d->io + ATA_REG_CMD, ATA_CMD_IDENTIFY);

    u8 status = inb(d->io + ATA_REG_STATUS);

    if (status == 0 || status == 0xFF)
        return -EIO;              /* no drive on this slot, or no channel */
    if (ata_wait(d, ATA_SR_BSY, 0) < 0)
        return -EIO;
    if (inb(d->io + ATA_REG_LBA1) || inb(d->io + ATA_REG_LBA2))
        return -EIO;              /* not an ATA device */

    if (ata_wait(d, ATA_SR_DRQ, ATA_SR_DRQ) < 0)
        return -EIO;

    insw(d->io + ATA_REG_DATA, id, 256);

    d->lba48 = (id[83] & 0x0400) != 0;
    u32 sectors = ((u32)id[61] << 16) | id[60];

    d->sectors = sectors;
    d->present = sectors > 0;
    return d->present ? 0 : -1;
}

/* Issue a transfer command for up to ATA_MAX_SECTORS sectors. */
static int ata_command(struct ata_drive *d, u8 cmd, u32 lba, u32 count)
{
    if (ata_select(d, lba) < 0)
        return -EIO;
    outb(d->io + ATA_REG_SECCOUNT, (u8)count);      /* 0 means 256 */
    outb(d->io + ATA_REG_LBA0, (u8)lba);
    outb(d->io + ATA_REG_LBA1, (u8)(lba >> 8));
    outb(d->io + ATA_REG_LBA2, (u8)(lba >> 16));
    outb(d->io + ATA_REG_CMD, cmd);
    return 0;
}

static int ata_result(struct ata_drive *d)
{
    return inb(d->io + ATA_REG_STATUS) & (ATA_SR_ERR | ATA_SR_DF) ? -EIO : 0;
}

/* Wait for the drive to finish; fail if it reports an error. */
static int ata_wait_idle(struct ata_drive *d)
{
    return ata_wait(d, ATA_SR_BSY, 0) < 0 ? -EIO : ata_result(d);
}

/* Wait until the drive wants the next sector moved. */
static int ata_wait_data(struct ata_drive *d)
{
    if (ata_wait_idle(d) < 0)
        return -EIO;
    return ata_wait(d, ATA_SR_DRQ, ATA_SR_DRQ);
}

static int ata_read(struct block_device *dev, u64 lba, u32 count, void *buf)
{
    struct ata_drive *d = dev->private;
    u8 *p = buf;

    while (count) {
        u32 n = count > ATA_MAX_SECTORS ? ATA_MAX_SECTORS : count;

        if (ata_command(d, ATA_CMD_READ_PIO, (u32)lba, n) < 0)
            return -EIO;
        for (u32 i = 0; i < n; i++, p += BLOCK_SECTOR_SIZE) {
            if (ata_wait_data(d) < 0)
                return -EIO;
            insw(d->io + ATA_REG_DATA, p, BLOCK_SECTOR_SIZE / 2);
        }
        lba += n;
        count -= n;
    }
    return 0;
}

static int ata_write(struct block_device *dev, u64 lba, u32 count, const void *buf)
{
    struct ata_drive *d = dev->private;
    const u8 *p = buf;

    while (count) {
        u32 n = count > ATA_MAX_SECTORS ? ATA_MAX_SECTORS : count;

        if (ata_command(d, ATA_CMD_WRITE_PIO, (u32)lba, n) < 0)
            return -EIO;
        for (u32 i = 0; i < n; i++, p += BLOCK_SECTOR_SIZE) {
            if (ata_wait_data(d) < 0)
                return -EIO;
            outsw(d->io + ATA_REG_DATA, p, BLOCK_SECTOR_SIZE / 2);
        }
        if (ata_wait_idle(d) < 0)
            return -EIO;
        lba += n;
        count -= n;
    }
    return 0;
}

static int ata_flush(struct block_device *dev)
{
    struct ata_drive *d = dev->private;

    if (ata_select(d, 0) < 0)
        return -EIO;
    outb(d->io + ATA_REG_CMD, ATA_CMD_FLUSH);
    if (ata_wait_for(d, ATA_SR_BSY, 0, ATA_FLUSH_TIMEOUT_US) < 0)
        return -EIO;
    return ata_result(d);
}

static int ata_init(void)
{
    static const struct {
        u16 io;
        u16 ctrl;
        const char *name;
    } channels[2] = {
        { ATA_PRIMARY_IO, ATA_PRIMARY_CTRL, "hda" },
        { ATA_SECONDARY_IO, ATA_SECONDARY_CTRL, "hdc" },
    };

    int found = 0;

    for (int ch = 0; ch < 2; ch++) {
        for (int unit = 0; unit < 2; unit++) {
            struct ata_drive *d = &ata_drives[ch * 2 + unit];
            struct block_device *b = &ata_devices[ch * 2 + unit];

            d->io = channels[ch].io;
            d->ctrl = channels[ch].ctrl;
            d->slave = (u8)unit;
            d->present = false;
            d->sectors = 0;
            if (ata_identify(d) < 0)
                continue;

            b->owner = THIS_MODULE;
            b->name = unit ? (ch == 0 ? "hdb" : "hdd")
                           : channels[ch].name;
            b->sectors = d->sectors;
            b->read = ata_read;
            b->write = ata_write;
            b->flush = ata_flush;
            b->private = d;
            if (block_register(b) == 0)
                found++;
        }
    }
    return found ? 0 : -ENODEV;
}

static void ata_exit(void)
{
    for (int i = 0; i < ATA_MAX_DRIVES; i++)
        if (ata_devices[i].node)
            block_unregister(&ata_devices[i]);
}

module_init(ata_init);
module_exit(ata_exit);
