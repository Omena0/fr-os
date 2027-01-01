/*
 * crc.c - checksums. See crc.h.
 */
#include <cpu_features.h>
#include <crc.h>

#define CRC32C_POLYNOMIAL 0x82F63B78u       /* bits reversed */
#define CRC32_POLYNOMIAL  0xEDB88320u       /* bits reversed */
#define CRC16_POLYNOMIAL  0xA001u           /* bits reversed */

static u32 crc32c_bytes(u32 crc, const u8 *p, size_t len)
{
    static u32 table[256];

    /* Entry 0 is 0. The last one is not, and is written last. */
    if (!table[255]) {
        for (u32 i = 0; i < 256; i++) {
            u32 value = i;

            for (int bit = 0; bit < 8; bit++)
                value = (value >> 1) ^ (value & 1 ? CRC32C_POLYNOMIAL : 0);
            table[i] = value;
        }
    }
    while (len--)
        crc = (crc >> 8) ^ table[(u8)(crc ^ *p++)];
    return crc;
}

u32 crc32c(u32 crc, const void *data, size_t len)
{
    const u8 *p = data;
    u64 value = crc;

    if (!cpu_has(CPU_FEATURE_SSE4_2))
        return crc32c_bytes(crc, p, len);

    for (; len >= sizeof(u64); len -= sizeof(u64), p += sizeof(u64))
        __asm__("crc32q %1, %0" : "+r"(value) : "m"(*(const u64 *)p));
    crc = (u32)value;
    for (; len; len--, p++)
        __asm__("crc32b %1, %0" : "+r"(crc) : "m"(*p));
    return crc;
}

u32 crc32(u32 crc, const void *data, size_t len)
{
    const u8 *p = data;

    while (len--) {
        crc ^= *p++;
        for (int bit = 0; bit < 8; bit++)
            crc = (crc >> 1) ^ (crc & 1 ? CRC32_POLYNOMIAL : 0);
    }
    return crc;
}

u16 crc16(u16 crc, const void *data, size_t len)
{
    const u8 *p = data;

    while (len--) {
        crc ^= *p++;
        for (int bit = 0; bit < 8; bit++)
            crc = (u16)((crc >> 1) ^ (crc & 1 ? CRC16_POLYNOMIAL : 0));
    }
    return crc;
}
