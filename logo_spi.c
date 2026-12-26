/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <zlib.h>
#include "recovery/platform.h"
#include "maintenance.h"
#include "payload.h"
#include "boot_logo.h"

#define SPI0_CCR 0x04025024UL
#define LOGO_META_PAGE 0x200u
#define PAGE 2048u

static u8 request[4 + PAGE];
static u32 reply[1 + PAGE / 4];
enum fault { VALID, COMMAND, STATUS, BUSY, DATA, ACK, PAGE_CRC, META, CHANGED, IMAGE_CRC, EXPIRED };

static void report(enum fault fault)
{
    static const char *const labels[] = {
        [COMMAND] = "logo-cmd-io", [STATUS] = "logo-status-io", [BUSY] = "logo-busy",
        [DATA] = "logo-data-io", [ACK] = "logo-page-ack", [PAGE_CRC] = "logo-page-crc",
        [META] = "logo-meta", [CHANGED] = "logo-changed", [IMAGE_CRC] = "logo-image-crc",
        [EXPIRED] = "logo-timeout",
    };
    falcon_payload_mark(labels[fault]);
}

static bool transfer(u8 command, u32 param, unsigned n)
{
    request[0] = command;
    request[1] = param >> 16;
    request[2] = param >> 8;
    request[3] = param;
    /* The C3 must rearm slave DMA between every pair of chip selects. */
    udelay(80);
    return spi_bytes(request, (u8 *)reply, n) == 0;
}

static enum fault read_page(unsigned page)
{
    if (!transfer(0x13, LOGO_META_PAGE + page, 4))
        return COMMAND;
    u64 start = counter_ticks();
    do {
        if (!transfer(0x0f, 0xc00000, 3))
            return STATUS;
        if (((u8 *)reply)[2] & 1)
            continue;
        if (!transfer(0x0b, 0, sizeof(reply)))
            return DATA;
        if (reply[0] >> 16 != ((0x80u | page) << 8))
            return ACK;
        if ((uint16_t)reply[0] != (uint16_t)crc32(0, (u8 *)(reply + 1), PAGE))
            return PAGE_CRC;
        return VALID;
    } while (counter_ticks() - start < 24000 * 5);
    return BUSY;
}

static enum fault read_meta(void)
{
    enum fault fault = read_page(0);
    if (fault)
        return fault;
    if (reply[1] != 0x31474f4c || reply[2] > LOGO_GZIP_MAX ||
        (reply[2] && reply[2] < 18))
        return META;
    return VALID;
}

static enum fault read_checked(unsigned page, const struct boot_logo_data *info, u64 deadline)
{
    for (unsigned attempt = 0; ; ++attempt) {
        if (counter_ticks() >= deadline)
            return EXPIRED;
        enum fault fault = VALID;
        if (attempt) {
            udelay(attempt == 1 ? 400 : 1200);
            if (page) {
                /* Even a corrupt final page may have released the C3's view. */
                fault = read_meta();
                if (!fault && (reply[2] != info->length || reply[3] != info->crc))
                    return CHANGED;
            }
        }
        if (!fault)
            fault = page ? read_page(page) : read_meta();
        if (!fault || attempt == 2)
            return fault;
        if (!attempt)
            report(fault);
    }
}

static enum fault fetch(u8 *buffer, struct boot_logo_data *info, u64 deadline)
{
    enum fault fault = read_checked(0, NULL, deadline);
    if (fault)
        return fault;
    unsigned length = reply[2], expected = reply[3];
    struct boot_logo_data current = {length, expected};
    for (unsigned pos = 0; pos < length; pos += PAGE) {
        fault = read_checked(1 + pos / PAGE, &current, deadline);
        if (fault)
            return fault;
        memcpy(buffer + pos, reply + 1, min(length - pos, PAGE));
    }
    if (length && crc32(0, buffer, length) != expected)
        return IMAGE_CRC;
    *info = current;
    return VALID;
}

enum logo_source boot_logo_read(u8 *buffer, struct boot_logo_data *info)
{
    *info = (struct boot_logo_data){0};
    u64 deadline = counter_ticks() + 24000 * 180;
    /* Restore the runtime clock before the boot-screen and CH32 requests. */
    u32 saved = readl(SPI0_CCR);
    writel(0, SPI0_CCR);
    enum fault fault = fetch(buffer, info, deadline);
    if (fault && counter_ticks() < deadline) {
        report(fault);
        udelay(2000);
        writel(1 << 8, SPI0_CCR);
        fault = fetch(buffer, info, deadline);
    }
    writel(saved, SPI0_CCR);
    if (fault) {
        report(fault);
        return LOGO_BAD;
    }
    return info->length ? LOGO_CUSTOM : LOGO_EMPTY;
}
