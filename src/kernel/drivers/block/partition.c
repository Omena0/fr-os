/*
 * partition.c - the parts that a disk is divided into, by an MBR or a GPT.
 *
 * Each is a block device of its own that passes everything on to the disk. Whoever uses one
 * uses the disk, so they stay until nobody uses any of them.
 */
#include <block.h>
#include <byteorder.h>
#include <crc.h>
#include <devfs.h>
#include <klog.h>
#include <kprintf.h>
#include <kstring.h>
#include <uapi/device.h>
#include <uapi/errno.h>
#include <vmm.h>

KLOG_SUBSYSTEM("block");

#define MAX_PARTITIONS (DEV_DISK_MINORS - 1)

/* ---------------------------------------------------------------- MBR ------ */

struct mbr_entry {
    u8 active;                  /* 0x80 or 0 */
    u8 first_chs[3];
    u8 type;                    /* 0 is none */
    u8 last_chs[3];
    u32 first, count;           /* in blocks */
} __attribute__((packed));

struct mbr {
    u8 code[446];
    struct mbr_entry entries[4];
    u16 signature;
} __attribute__((packed));

_Static_assert(sizeof(struct mbr) == BLOCK_SECTOR_SIZE, "it is the first sector");

#define MBR_SIGNATURE           0xAA55
#define MBR_ENTRIES             4
#define TYPE_IS_EXTENDED(t)     ((t) == 0x05 || (t) == 0x0F || (t) == 0x85)
#define TYPE_GPT                0xEE    /* covers the disk, for programs that know no GPT */

/* ---------------------------------------------------------------- GPT ------ */

struct gpt_header {
    char signature[8];
    u32 revision, size, crc, reserved;
    u64 self, other, first_usable, last_usable;
    u8 disk_guid[16];
    u64 entries;                /* where they are */
    u32 entry_count, entry_size, entries_crc;
} __attribute__((packed));

struct gpt_entry {
    u8 type[16];                /* all zero if it is not used */
    u8 guid[16];
    u64 first, last, attributes;
    u16 name[36];
} __attribute__((packed));

#define GPT_SIGNATURE           "EFI PART"
#define GPT_MAX_ENTRIES_BYTES   (64u * 1024)

/* ---------------------------------------------------------- partitions ----- */

static bool name_ends_with_digit(const char *name)
{
    char last = name[strlen(name) - 1];

    return last >= '0' && last <= '9';
}

/* `first` and `count` are in blocks of the disk, and come from it. */
static void add(struct block_device *disk, unsigned number, u64 first, u64 count)
{
    struct block_device *p;
    u64 blocks = disk->sectors >> disk->block_shift;

    if (!number || number > MAX_PARTITIONS || !count || first >= blocks ||
        count > blocks - first) {
        klog(KLOG_WARN, "%s: partition %u is ignored", disk->name, number);
        return;
    }
    p = kmalloc_zeroed(sizeof(*p));
    if (!p)
        return;
    ksnprintf(p->made_name, sizeof(p->made_name), "%s%s%u", disk->name,
              name_ends_with_digit(disk->name) ? "p" : "", number);
    p->name = p->made_name;
    p->owner = disk->owner;
    p->disk = disk;
    p->number = number;
    p->first = first << disk->block_shift;
    p->sectors = count << disk->block_shift;
    p->write = disk->write;
    if (block_add_node(p) < 0) {
        kfree(p, sizeof(*p));
        return;
    }
    list_add_tail(&p->partitions, &disk->partitions);
    klog(KLOG_INFO, "%s: %llu sectors from %llu", p->name, (unsigned long long)p->sectors,
         (unsigned long long)p->first);
}

static int read_block(struct block_device *disk, u64 block, void *data, size_t size)
{
    return block_read(disk, block << disk->block_shift, (u32)(size / BLOCK_SECTOR_SIZE), data);
}

/* A chain of tables, each with one partition and the place of the next table. */
static void read_extended(struct block_device *disk, struct mbr *mbr, u32 start, u32 size)
{
    u64 table = start;

    for (unsigned number = MBR_ENTRIES + 1; number <= MAX_PARTITIONS; number++) {
        const struct mbr_entry *e = mbr->entries;

        if (read_block(disk, table, mbr, sizeof(*mbr)) < 0 ||
            le16(mbr->signature) != MBR_SIGNATURE)
            return;
        if (e[0].type && le32(e[0].count))
            add(disk, number, table + le32(e[0].first), le32(e[0].count));
        if (!TYPE_IS_EXTENDED(e[1].type) || !le32(e[1].first) || le32(e[1].first) >= size)
            return;
        table = (u64)start + le32(e[1].first);
    }
}

/* The first sector of a filesystem can have the same signature, with code or text where the
 * table would be. */
static bool mbr_is_valid(const struct block_device *disk, const struct mbr *mbr)
{
    u64 blocks = disk->sectors >> disk->block_shift;
    bool any = false;

    if (le16(mbr->signature) != MBR_SIGNATURE)
        return false;
    for (unsigned i = 0; i < MBR_ENTRIES; i++) {
        const struct mbr_entry *e = &mbr->entries[i];

        if (e->active & 0x7F || (e->type && (!le32(e->first) || le32(e->first) >= blocks)))
            return false;
        any |= e->type != 0;
    }
    return any;
}

static void read_mbr(struct block_device *disk, struct mbr *mbr)
{
    struct mbr_entry entries[MBR_ENTRIES];

    memcpy(entries, mbr->entries, sizeof(entries));
    for (unsigned i = 0; i < MBR_ENTRIES; i++)
        if (entries[i].type && !TYPE_IS_EXTENDED(entries[i].type))
            add(disk, i + 1, le32(entries[i].first), le32(entries[i].count));
    for (unsigned i = 0; i < MBR_ENTRIES; i++)
        if (TYPE_IS_EXTENDED(entries[i].type)) {
            read_extended(disk, mbr, le32(entries[i].first), le32(entries[i].count));
            return;
        }
}

static u32 checksum(const void *data, size_t size)
{
    return ~crc32(~0u, data, size);
}

/* Use the table whose header is at `at`. Returns false if it is damaged. */
static bool read_gpt(struct block_device *disk, u64 at)
{
    static const u8 unused[16];
    u8 sector[BLOCK_SECTOR_SIZE];
    struct gpt_header h;
    size_t size, whole;
    u32 crc;
    u8 *entries;
    bool ok;

    if (read_block(disk, at, sector, sizeof(sector)) < 0)
        return false;
    memcpy(&h, sector, sizeof(h));
    if (memcmp(h.signature, GPT_SIGNATURE, sizeof(h.signature)) || h.self != at ||
        h.size < sizeof(h) || h.size > sizeof(sector))
        return false;
    crc = h.crc;
    memset(sector + offsetof(struct gpt_header, crc), 0, sizeof(h.crc));
    if (checksum(sector, h.size) != crc || h.entry_size < sizeof(struct gpt_entry) ||
        h.entry_size % 8 || !h.entry_count || h.entry_size > GPT_MAX_ENTRIES_BYTES ||
        h.entry_count > GPT_MAX_ENTRIES_BYTES / h.entry_size)
        return false;
    size = (size_t)h.entry_count * h.entry_size;
    whole = ALIGN_UP(size, (size_t)BLOCK_SECTOR_SIZE);
    entries = kmalloc(whole);
    if (!entries)
        return false;
    ok = h.entries < disk->sectors >> disk->block_shift &&
         read_block(disk, h.entries, entries, whole) == 0 &&
         checksum(entries, size) == h.entries_crc;
    for (u32 i = 0; ok && i < h.entry_count; i++) {
        const struct gpt_entry *e = (const void *)(entries + (size_t)i * h.entry_size);

        if (memcmp(e->type, unused, sizeof(unused)))
            add(disk, i + 1, e->first, e->last >= e->first ? e->last - e->first + 1 : 0);
    }
    kfree(entries, whole);
    return ok;
}

void block_add_partitions(struct block_device *disk)
{
    struct mbr *mbr = kmalloc(sizeof(*mbr));
    bool is_gpt = false;

    if (!mbr)
        return;
    if (read_block(disk, 0, mbr, sizeof(*mbr)) == 0 && mbr_is_valid(disk, mbr)) {
        for (unsigned i = 0; i < MBR_ENTRIES; i++)
            is_gpt |= mbr->entries[i].type == TYPE_GPT;
        if (!is_gpt)
            read_mbr(disk, mbr);
        else if (!read_gpt(disk, 1) &&
                 !read_gpt(disk, (disk->sectors >> disk->block_shift) - 1))
            klog(KLOG_ERROR, "%s: both partition tables are damaged", disk->name);
    }
    kfree(mbr, sizeof(*mbr));
}

void block_disconnect_partitions(struct block_device *disk)
{
    struct block_device *p;

    list_for_each_entry(p, &disk->partitions, partitions) {
        p->gone = true;
        devfs_remove(p->node);
        p->node = NULL;
    }
}

void block_free_partitions(struct block_device *disk)
{
    struct block_device *p, *next;

    list_for_each_entry_safe(p, next, &disk->partitions, partitions)
        kfree(p, sizeof(*p));
    list_init(&disk->partitions);
}
