/*
 * disk.h - what an ext4 volume looks like on the disk.
 *
 * All of it is little-endian except the journal, which is big-endian. Names
 * without their prefix are those of the ext4 documentation.
 */
#ifndef EXT4_DISK_H
#define EXT4_DISK_H

#include <byteorder.h>
#include <types.h>

#define EXT4_MAGIC        0xEF53u
#define EXT4_SUPER_OFFSET 1024u

#define EXT4_ROOT_INO     2u
#define EXT4_N_BLOCKS     15

/* Compatible features: an old driver may write the volume. */
#define EXT4_COMPAT_HAS_JOURNAL    0x0004u
#define EXT4_COMPAT_DIR_INDEX      0x0020u
#define EXT4_COMPAT_SPARSE_SUPER2  0x0200u
#define EXT4_COMPAT_ORPHAN_FILE    0x1000u

/* Incompatible features: who does not know one may not mount the volume. */
#define EXT4_INCOMPAT_FILETYPE     0x0002u
#define EXT4_INCOMPAT_RECOVER      0x0004u
#define EXT4_INCOMPAT_EXTENTS      0x0040u
#define EXT4_INCOMPAT_64BIT        0x0080u
#define EXT4_INCOMPAT_FLEX_BG      0x0200u
#define EXT4_INCOMPAT_CSUM_SEED    0x2000u

#define EXT4_INCOMPAT_KNOWN                                                \
    (EXT4_INCOMPAT_FILETYPE | EXT4_INCOMPAT_RECOVER | EXT4_INCOMPAT_EXTENTS | \
     EXT4_INCOMPAT_64BIT | EXT4_INCOMPAT_FLEX_BG | EXT4_INCOMPAT_CSUM_SEED)

/* Read-only compatible: who does not know one may only read the volume. */
#define EXT4_RO_SPARSE_SUPER       0x0001u
#define EXT4_RO_LARGE_FILE         0x0002u
#define EXT4_RO_HUGE_FILE          0x0008u
#define EXT4_RO_GDT_CSUM           0x0010u
#define EXT4_RO_DIR_NLINK          0x0020u
#define EXT4_RO_EXTRA_ISIZE        0x0040u
#define EXT4_RO_METADATA_CSUM      0x0400u
#define EXT4_RO_ORPHAN_PRESENT     0x10000u

#define EXT4_RO_KNOWN                                                      \
    (EXT4_RO_SPARSE_SUPER | EXT4_RO_LARGE_FILE | EXT4_RO_HUGE_FILE |        \
     EXT4_RO_GDT_CSUM | EXT4_RO_DIR_NLINK | EXT4_RO_EXTRA_ISIZE |           \
     EXT4_RO_METADATA_CSUM | EXT4_RO_ORPHAN_PRESENT)

/* super.state and super.flags */
#define EXT4_STATE_VALID    0x0001u
#define EXT4_STATE_ERROR    0x0002u
#define EXT4_FLAG_UNSIGNED_HASH 0x0002u

struct ext4_super {
    u32 inodes_count;
    u32 blocks_count_lo;
    u32 r_blocks_count_lo;
    u32 free_blocks_count_lo;
    u32 free_inodes_count;
    u32 first_data_block;
    u32 log_block_size;
    u32 log_cluster_size;
    u32 blocks_per_group;
    u32 clusters_per_group;
    u32 inodes_per_group;
    u32 mtime;
    u32 wtime;
    u16 mnt_count;
    u16 max_mnt_count;
    u16 magic;
    u16 state;
    u16 errors;
    u16 minor_rev_level;
    u32 lastcheck;
    u32 checkinterval;
    u32 creator_os;
    u32 rev_level;
    u16 def_resuid;
    u16 def_resgid;
    u32 first_ino;
    u16 inode_size;
    u16 block_group_nr;
    u32 feature_compat;
    u32 feature_incompat;
    u32 feature_ro_compat;
    u8 uuid[16];
    char volume_name[16];
    char last_mounted[64];
    u32 algorithm_usage_bitmap;
    u8 prealloc_blocks;
    u8 prealloc_dir_blocks;
    u16 reserved_gdt_blocks;
    u8 journal_uuid[16];
    u32 journal_inum;
    u32 journal_dev;
    u32 last_orphan;
    u32 hash_seed[4];
    u8 def_hash_version;
    u8 jnl_backup_type;
    u16 desc_size;
    u32 default_mount_opts;
    u32 first_meta_bg;
    u32 mkfs_time;
    u32 jnl_blocks[17];
    u32 blocks_count_hi;
    u32 r_blocks_count_hi;
    u32 free_blocks_count_hi;
    u16 min_extra_isize;
    u16 want_extra_isize;
    u32 flags;
    u16 raid_stride;
    u16 mmp_interval;
    u64 mmp_block;
    u32 raid_stripe_width;
    u8 log_groups_per_flex;
    u8 checksum_type;
    u8 encryption_level;
    u8 reserved_pad;
    u64 kbytes_written;
    u8 snapshots_and_errors[0x24c - 0x180];
    u32 backup_bgs[2];
    u8 encryption_and_more[0x270 - 0x254];
    u32 checksum_seed;
    u8 wtime_hi_and_more[0x280 - 0x274];
    u32 orphan_file_inum;
    u32 reserved[94];
    u32 checksum;
} __packed;

STATIC_ASSERT(offsetof(struct ext4_super, journal_inum) == 0xe0, "super");
STATIC_ASSERT(offsetof(struct ext4_super, blocks_count_hi) == 0x150, "super");
STATIC_ASSERT(offsetof(struct ext4_super, kbytes_written) == 0x178, "super");
STATIC_ASSERT(offsetof(struct ext4_super, checksum_seed) == 0x270, "super");
STATIC_ASSERT(offsetof(struct ext4_super, orphan_file_inum) == 0x280, "super");
STATIC_ASSERT(offsetof(struct ext4_super, checksum) == 0x3fc, "super");

/* group_desc.flags */
#define EXT4_BG_INODE_UNINIT 0x0001u    /* the inode bitmap was never written */
#define EXT4_BG_BLOCK_UNINIT 0x0002u    /* nor was the block bitmap */

/* Without 64BIT only the first half is there. */
struct ext4_group_desc {
    u32 block_bitmap_lo;
    u32 inode_bitmap_lo;
    u32 inode_table_lo;
    u16 free_blocks_count_lo;
    u16 free_inodes_count_lo;
    u16 used_dirs_count_lo;
    u16 flags;
    u32 exclude_bitmap_lo;
    u16 block_bitmap_csum_lo;
    u16 inode_bitmap_csum_lo;
    u16 itable_unused_lo;
    u16 checksum;
    u32 block_bitmap_hi;
    u32 inode_bitmap_hi;
    u32 inode_table_hi;
    u16 free_blocks_count_hi;
    u16 free_inodes_count_hi;
    u16 used_dirs_count_hi;
    u16 itable_unused_hi;
    u32 exclude_bitmap_hi;
    u16 block_bitmap_csum_hi;
    u16 inode_bitmap_csum_hi;
    u32 reserved;
} __packed;

#define EXT4_DESC_SIZE_32 32u
STATIC_ASSERT(sizeof(struct ext4_group_desc) == 64, "group descriptor");

/* inode.flags */
#define EXT4_FL_IMMUTABLE   0x00000010u
#define EXT4_FL_APPEND      0x00000020u
#define EXT4_FL_INDEX       0x00001000u     /* a directory with a hash tree */
#define EXT4_FL_HUGE_FILE   0x00040000u     /* blocks counts whole blocks */
#define EXT4_FL_EXTENTS     0x00080000u

struct ext4_disk_inode {
    u16 mode;
    u16 uid_lo;
    u32 size_lo;
    u32 atime;
    u32 ctime;
    u32 mtime;
    u32 dtime;          /* or the next inode on the orphan list */
    u16 gid_lo;
    u16 links_count;
    u32 blocks_lo;
    u32 flags;
    u32 version_lo;
    u32 block[EXT4_N_BLOCKS];
    u32 generation;
    u32 file_acl_lo;    /* the block with extended attributes */
    u32 size_hi;
    u32 obso_faddr;
    u16 blocks_hi;
    u16 file_acl_hi;
    u16 uid_hi;
    u16 gid_hi;
    u16 checksum_lo;
    u16 reserved;
    /* The rest is there in inodes of more than 128 bytes, up to extra_isize. */
    u16 extra_isize;
    u16 checksum_hi;
    u32 ctime_extra;
    u32 mtime_extra;
    u32 atime_extra;
    u32 crtime;
    u32 crtime_extra;
    u32 version_hi;
    u32 projid;
} __packed;

#define EXT4_OLD_INODE_SIZE 128u
STATIC_ASSERT(offsetof(struct ext4_disk_inode, extra_isize) == 128, "inode");
STATIC_ASSERT(sizeof(struct ext4_disk_inode) == 160, "inode");

/* --------------------------------------------------------------- extents --- */

#define EXT4_EXTENT_MAGIC    0xF30Au
#define EXT4_EXTENT_DEPTH    5
#define EXT4_EXTENT_LEN_MAX  32768u     /* longer means unwritten, less this */
#define EXT4_UNWRITTEN_MAX   32767u

struct ext4_extent_header {
    u16 magic;
    u16 entries;
    u16 max;
    u16 depth;          /* 0 = the entries are extents, else indexes */
    u32 generation;
} __packed;

struct ext4_extent {
    u32 block;
    u16 len;
    u16 start_hi;
    u32 start_lo;
} __packed;

struct ext4_extent_index {
    u32 block;
    u32 leaf_lo;
    u16 leaf_hi;
    u16 unused;
} __packed;

STATIC_ASSERT(sizeof(struct ext4_extent) == sizeof(struct ext4_extent_index),
              "both kinds of entry have one size");

/* ----------------------------------------------------------- directories --- */

struct ext4_dirent {
    u32 ino;
    u16 rec_len;
    u8 name_len;
    u8 type;
    char name[];
} __packed;

enum {
    EXT4_FT_UNKNOWN, EXT4_FT_REG, EXT4_FT_DIR, EXT4_FT_CHR, EXT4_FT_BLK,
    EXT4_FT_FIFO, EXT4_FT_SOCK, EXT4_FT_LNK,
    EXT4_FT_CSUM = 0xDE,
};

/* A record that looks unused, at the end of a block with a checksum. */
struct ext4_dirent_tail {
    u32 zero;
    u16 rec_len;
    u8 zero_len;
    u8 type;            /* EXT4_FT_CSUM */
    u32 checksum;
} __packed;

/* The first entry has no hash, and the two counts are in its place. */
struct ext4_dx_entry {
    union {
        u32 hash;
        struct {
            u16 limit;
            u16 count;
        };
    };
    u32 block;
} __packed;

/* In the first block of an indexed directory, behind "." and "..". */
struct ext4_dx_info {
    u32 zero;
    u8 hash_version;
    u8 info_length;
    u8 levels;
    u8 flags;
} __packed;

#define EXT4_DX_INFO_OFFSET 24u
#define EXT4_DX_ROOT_OFFSET (EXT4_DX_INFO_OFFSET + 8u)
#define EXT4_DX_NODE_OFFSET 8u
#define EXT4_DX_LEVELS      2           /* without the LARGEDIR feature */

struct ext4_dx_tail {
    u32 reserved;
    u32 checksum;
} __packed;

enum {
    EXT4_HASH_LEGACY, EXT4_HASH_HALF_MD4, EXT4_HASH_TEA,
    EXT4_HASH_UNSIGNED = 3,             /* is added to the ones above */
};

/* -------------------------------------------------- extended attributes --- */

#define EXT4_XATTR_MAGIC 0xEA020000u

struct ext4_xattr_header {
    u32 magic;
    u32 refcount;
    u32 blocks;
    u32 hash;
    u32 checksum;
    u32 reserved[3];
} __packed;

/* --------------------------------------------------------- orphan file ----- */

#define EXT4_ORPHAN_MAGIC 0x0B10CA04u

/* At the end of each block of the file. The rest is inode numbers, or 0. */
struct ext4_orphan_tail {
    u32 magic;
    u32 checksum;
} __packed;

/* --------------------------------------------------------------- journal --- */

#define JBD_MAGIC 0xC03B3998u

enum {
    JBD_DESCRIPTOR = 1, JBD_COMMIT, JBD_SUPER_V1, JBD_SUPER_V2, JBD_REVOKE,
};

struct jbd_header {
    be32 magic;
    be32 type;
    be32 sequence;
} __packed;

#define JBD_INCOMPAT_REVOKE  0x01u
#define JBD_INCOMPAT_64BIT   0x02u
#define JBD_INCOMPAT_CSUM_V3 0x10u
#define JBD_INCOMPAT_KNOWN \
    (JBD_INCOMPAT_REVOKE | JBD_INCOMPAT_64BIT | JBD_INCOMPAT_CSUM_V3)

#define JBD_CHECKSUM_CRC32C 4

struct jbd_super {
    struct jbd_header header;
    be32 block_size;
    be32 max_len;           /* blocks in the journal, this one included */
    be32 first;             /* first block of the log */
    be32 sequence;          /* of the first transaction in the log */
    be32 start;             /* where that is, or 0 if the log is empty */
    be32 error;
    be32 feature_compat;
    be32 feature_incompat;
    be32 feature_ro_compat;
    u8 uuid[16];
    be32 users;
    be32 dynsuper;
    be32 max_transaction;
    be32 max_trans_data;
    u8 checksum_type;
    u8 padding2[3];
    be32 fast_commit_blocks;
    be32 head;
    u32 padding[40];
    be32 checksum;
    u8 user_ids[768];
} __packed;

STATIC_ASSERT(offsetof(struct jbd_super, checksum) == 0xfc, "journal super");
STATIC_ASSERT(sizeof(struct jbd_super) == 1024, "journal super");

#define JBD_TAG_ESCAPE    1u    /* the block began with the magic; it is zeroed */
#define JBD_TAG_SAME_UUID 2u    /* no UUID follows */
#define JBD_TAG_LAST      8u

/* With CSUM_V3. Without, the checksum is not there and the two halves of the
 * block number are around 16 unused bits and 16 bits of flags. */
struct jbd_tag3 {
    be32 block;
    be32 flags;
    be32 block_hi;
    be32 checksum;
} __packed;

struct jbd_tag {
    be32 block;
    be16 checksum;
    be16 flags;
    be32 block_hi;          /* only with 64BIT */
} __packed;

struct jbd_revoke_header {
    struct jbd_header header;
    be32 count;             /* bytes in use, this header included */
} __packed;

struct jbd_commit {
    struct jbd_header header;
    u8 checksum_type;
    u8 checksum_size;
    u8 padding[2];
    be32 checksum[8];
    be64 seconds;
    be32 nanoseconds;
} __packed;

#endif
