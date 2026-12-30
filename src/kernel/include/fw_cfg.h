/*
 * fw_cfg.h — QEMU fw_cfg access for the kernel command line.
 */
#ifndef FW_CFG_H
#define FW_CFG_H

#include <types.h>

/* Read a named fw_cfg file into `out` (NUL-terminated). Returns true if the
 * file exists; *out_len gets the number of bytes copied. */
bool fw_cfg_read_file(const char *name, char *out, size_t cap, size_t *out_len);

#endif /* FW_CFG_H */
