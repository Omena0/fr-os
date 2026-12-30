/*
 * fw_cfg.c — read a named fw_cfg file from QEMU (the kernel command line).
 *
 * Port 0x510 is the 16-bit selector, 0x511 the data port. Selecting
 * FW_CFG_FILE_DIR returns a big-endian count followed by 64-byte entries:
 * size (be32), select (be16), reserved (be16), and a 56-byte name. Selecting
 * an entry's select streams its bytes.
 */
#include <fw_cfg.h>
#include <io.h>
#include <kstring.h>

#define FW_CFG_SELECTOR 0x510
#define FW_CFG_DATA     0x511
#define FW_CFG_SIGNATURE 0x0000
#define FW_CFG_FILE_DIR 0x0019

static void fw_select(uint16_t sel)
{
    outw(FW_CFG_SELECTOR, sel);
}

static uint8_t fw_read8(void)
{
    return inb(FW_CFG_DATA);
}

static bool fw_cfg_present(void)
{
    fw_select(FW_CFG_SIGNATURE);
    return fw_read8() == 'Q' && fw_read8() == 'E' &&
           fw_read8() == 'M' && fw_read8() == 'U';
}

static uint32_t fw_read_be32(void)
{
    uint32_t v = 0;

    for (int i = 0; i < 4; i++)
        v = (v << 8) | fw_read8();
    return v;
}

bool fw_cfg_read_file(const char *name, char *out, size_t cap, size_t *out_len)
{
    if (!name || !out || cap == 0 || !fw_cfg_present())
        return false;
    if (out_len)
        *out_len = 0;

    fw_select(FW_CFG_FILE_DIR);
    uint32_t count = fw_read_be32();

    if (count > 4096)
        return false;

    for (uint32_t i = 0; i < count; i++) {
        uint32_t size = fw_read_be32();
        uint16_t select = (uint16_t)((fw_read8() << 8) | fw_read8());
        (void)fw_read8();
        (void)fw_read8();
        char entry[56];

        for (size_t j = 0; j < sizeof(entry); j++)
            entry[j] = (char)fw_read8();

        if (strncmp(entry, name, sizeof(entry)) != 0)
            continue;

        size_t n = 0;

        fw_select(select);
        while (n + 1 < cap && n < size) {
            char c = (char)fw_read8();

            if (c == '\0')
                break;
            out[n++] = c;
        }
        out[n] = '\0';
        if (out_len)
            *out_len = n;
        return true;
    }
    return false;
}
