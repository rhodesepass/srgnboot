/* SPDX-License-Identifier: GPL-2.0-or-later */
#ifndef EPASS_CHIP_H
#define EPASS_CHIP_H

static inline const char *epass_chip_name(unsigned id)
{
    switch (id) {
    case 0x5c00: return "F133-A";
    case 0x5e00: return "D1s";
    /* B5300 原厂 boot0 的 DRAM 初始化（0x27a2c 调用 0x258c2..0x258e4）只接受 0x7400。 */
    case 0x7400: return "F133-B";
    default: return "unknown";
    }
}

#if __STDC_HOSTED__
#include <stdbool.h>
#include <stdio.h>

static inline bool epass_read_chip(char *out, size_t size)
{
    unsigned char sid[4];
    FILE *file = fopen("/sys/bus/nvmem/devices/sunxi-sid0/nvmem", "rb");
    if (!file)
        return false;
    size_t count = fread(sid, 1, sizeof(sid), file);
    fclose(file);
    if (count != sizeof(sid))
        return false;
    unsigned id = (unsigned)sid[1] << 8 | sid[0];
    snprintf(out, size, "%s (0x%04X)", epass_chip_name(id), id);
    return true;
}
#endif

#endif
