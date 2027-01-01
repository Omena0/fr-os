/*
 * crc.h - checksums.
 *
 * Both continue from `crc`, so a checksum can be computed in parts. Neither inverts
 * the value before or after, which is up to the format that uses it.
 */
#ifndef CRC_H
#define CRC_H

#include <types.h>

u32 crc32c(u32 crc, const void *data, size_t len);     /* Castagnoli */
u16 crc16(u16 crc, const void *data, size_t len);      /* ANSI */

#endif
