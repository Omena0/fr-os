/*
 * byteorder.h - numbers on disks, in network packets and from devices.
 *
 * A be type says how the number is stored; the compiler does not check it.
 */
#ifndef BYTEORDER_H
#define BYTEORDER_H

#include <types.h>

typedef u16 be16;
typedef u32 be32;
typedef u64 be64;

static inline u16 from_be16(be16 x) { return __builtin_bswap16(x); }
static inline u32 from_be32(be32 x) { return __builtin_bswap32(x); }
static inline u64 from_be64(be64 x) { return __builtin_bswap64(x); }
/* Little-endian ones are the same as ours. This only says that a number is one. */
static inline u16 le16(u16 x) { return x; }
static inline u32 le32(u32 x) { return x; }

static inline be16 to_be16(u16 x) { return __builtin_bswap16(x); }
static inline be32 to_be32(u32 x) { return __builtin_bswap32(x); }
static inline be64 to_be64(u64 x) { return __builtin_bswap64(x); }

#endif
