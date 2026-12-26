/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <assert.h>
#include <string.h>
#include "recovery/platform.h"

static u32 ccr;
static u64 ticks;
static unsigned delay;
static void wait_cs(unsigned us)
{
    assert(us >= 80);
    ticks += 24 * us;
    delay += us;
}

#undef readl
#undef writel
#define readl(addr) (ccr)
#define writel(value,addr) (ccr=(value))
#define counter_ticks() (ticks)
#define udelay(us) wait_cs(us)
#include "../logo_spi.c"

static u8 asset[LOGO_GZIP_MAX], dest[LOGO_GZIP_MAX + 1];
static unsigned count, page, polls, reads[33], reports, slow;
static unsigned need_meta, previous_page;
static bool active;
static const char *last;
enum inject { NONE, BAD_MAGIC, STUCK, LOST_FIRST, CORRUPT, IO_ERROR, OLD_HEADER,
              META_CRC, STALE, WRONG_HEADER, LOST_LAST, LOST_PADDING,
              CHANGE_DURING_RETRY, BAD_END_CRC, DURATION };
static enum inject fault;

void falcon_payload_mark(const char *tag)
{
    ++reports;
    last = tag;
}

int spi_bytes(const u8 *out, u8 *in, unsigned n)
{
    assert(delay >= 80 && (ccr == 0 || ccr == 256));
    if (fault == DURATION)
        ticks += 24000 * 2;
    memset(in, 0xff, n);
    if (out[0] == 0x13) {
        assert(n == 4);
        page = (out[1] << 16 | out[2] << 8 | out[3]) - 0x200;
        if (page == 0) {
            if (reads[0])
                assert(delay >= 480);
            if (ccr)
                ++slow;
            need_meta = 0;
            active = true;
        } else {
            assert(active && !need_meta && page <= 32 && page <= DIV_ROUND_UP(count, PAGE));
            previous_page = page;
        }
        ++reads[page];
        polls = 0;
        if (fault == IO_ERROR) {
            delay = 0;
            return -1;
        }
    } else if (out[0] == 0x0f) {
        assert(n == 3 && out[1] == 0xc0 && !out[2]);
        in[2] = ++polls < 3 || fault == STUCK;
    } else {
        assert(n == 2052 && !memcmp(out, "\x0b\0\0\0", 4) && polls == 3);
        if (!page) {
            memcpy(in + 4, fault == BAD_MAGIC ? "XXXX" : "LOG1", 4);
            memcpy(in + 8, &count, 4);
            u32 crc = crc32(0, asset, min(count, sizeof(asset)));
            if (fault == BAD_END_CRC || (fault == CHANGE_DURING_RETRY && reads[0] == 2))
                crc ^= 1;
            memcpy(in + 12, &crc, 4);
        } else {
            unsigned pos = (page - 1) * PAGE;
            memcpy(in + 4, asset + pos, min(PAGE, count - pos));
            if (pos + PAGE >= count)
                active = false;
        }
        u32 prefix = ((0x80u | page) << 24) | (crc32(0, in + 4, PAGE) & 0xffffu);
        memcpy(in, &prefix, 4);
        if (fault == OLD_HEADER)
            memcpy(in, "\xff\xff\0\xff", 4);
        if (!page && fault == META_CRC && reads[0] == 1)
            in[8] ^= 1;
        if (page && (fault == CORRUPT ||
            (fault == LOST_FIRST && !ccr && page == 2) ||
            (fault == LOST_LAST && !active && reads[page] == 1) ||
            (fault == CHANGE_DURING_RETRY && page == 2 && reads[page] == 1))) {
            in[4] ^= 1;
            need_meta = 1;
        }
        if (page && !active && fault == LOST_PADDING && reads[page] == 1)
            in[2051] ^= 1;
        if (page == 2 && fault == STALE && reads[page] <= 2) {
            in[3] = 0x81;
            need_meta = 1;
        }
        if (page && fault == WRONG_HEADER) {
            in[2] = 1;
            need_meta = 1;
        }
    }
    delay = 0;
    return 0;
}

static void exercise(unsigned bytes, enum inject error, enum logo_source expect)
{
    struct boot_logo_data info = {1234, 5678};
    memset(dest, 0xa5, sizeof(dest));
    count = bytes;
    fault = error;
    ccr = 0x1001;
    reports = ticks = delay = slow = need_meta = previous_page = 0;
    memset(reads, 0, sizeof(reads));
    last = NULL;
    active = false;
    assert(boot_logo_read(dest, &info) == expect);
    assert(ccr == 0x1001 && !delay && ticks < 24000 * 280);
    if (error == NONE && expect != LOGO_BAD)
        assert(!reports && reads[0] == 1 && !slow);
    else
        assert(reports);
    if (expect == LOGO_CUSTOM) {
        assert(info.length == bytes && info.crc == crc32(0, asset, bytes));
        assert(!memcmp(asset, dest, bytes) && dest[bytes] == 0xa5);
        assert(previous_page == DIV_ROUND_UP(bytes, PAGE));
    } else {
        assert(!info.length && !info.crc);
    }
}

int main(void)
{
    for (unsigned i = 0; i < sizeof(asset); ++i)
        asset[i] = i ^ (i >> 8);
    exercise(0, NONE, LOGO_EMPTY);
    exercise(17, NONE, LOGO_BAD);
    exercise(18, NONE, LOGO_CUSTOM);
    exercise(PAGE, NONE, LOGO_CUSTOM);
    exercise(PAGE+1, NONE, LOGO_CUSTOM);
    exercise(6749, NONE, LOGO_CUSTOM);
    exercise(LOGO_GZIP_MAX, NONE, LOGO_CUSTOM);
    exercise(LOGO_GZIP_MAX+1, NONE, LOGO_BAD);
    exercise(8197, BAD_MAGIC, LOGO_BAD);
    exercise(8197, STUCK, LOGO_BAD);
    assert(reads[0] == 6 && !strcmp(last, "logo-busy"));
    exercise(8197, LOST_FIRST, LOGO_CUSTOM);
    assert(reads[1] == 2 && reads[2] == 4 && slow == 1);
    exercise(8197, CORRUPT, LOGO_BAD);
    assert(!strcmp(last, "logo-page-crc"));
    exercise(8197, IO_ERROR, LOGO_BAD);
    assert(reads[0] == 6 && !strcmp(last, "logo-cmd-io"));
    exercise(8197, OLD_HEADER, LOGO_BAD);
    assert(!strcmp(last, "logo-page-ack"));
    exercise(8197, META_CRC, LOGO_CUSTOM);
    assert(reads[0] == 2 && !slow);
    exercise(8197, STALE, LOGO_CUSTOM);
    assert(reads[0] == 3 && reads[1] == 1 && reads[2] == 3 && !slow);
    exercise(8197, WRONG_HEADER, LOGO_BAD);
    assert(!strcmp(last, "logo-page-ack"));
    exercise(6749, LOST_LAST, LOGO_CUSTOM);
    assert(reads[0] == 2 && reads[4] == 2 && !slow);
    exercise(6749, LOST_PADDING, LOGO_CUSTOM);
    assert(reads[4] == 2);
    exercise(8197, CHANGE_DURING_RETRY, LOGO_CUSTOM);
    assert(!strcmp(last, "logo-changed") && slow == 1 && reads[1] == 2);
    exercise(8197, BAD_END_CRC, LOGO_BAD);
    assert(reads[0] == 2 && !strcmp(last, "logo-image-crc"));
    exercise(LOGO_GZIP_MAX, DURATION, LOGO_BAD);
    assert(!strcmp(last, "logo-timeout"));
    return 0;
}
