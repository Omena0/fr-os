/*
 * crc.h - checksums.
 *
 * All continue from `crc`, so a checksum can be computed in parts. None inverts
 * the value before or after, which is up to the format that uses it.
 */
#ifndef CRC_H
#define CRC_H

#include <types.h>

u32 crc32c(u32 crc, const void *data, size_t len);     /* Castagnoli */
u32 crc32(u32 crc, const void *data, size_t len);      /* of Ethernet, and of GPT */
u16 crc16(u16 crc, const void *data, size_t len);      /* ANSI */

#endif
