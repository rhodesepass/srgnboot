/* SPDX-License-Identifier: GPL-2.0-or-later */
#include <stdbool.h>
#include <string.h>
#include "boot_logo.h"
#include "payload.h"
#include "epass_chip.h"

static uint32_t word(const uint8_t *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static bool unpack(const uint8_t *data, unsigned size, uint32_t *dest)
{
    if (!size || size > LOGO_GZIP_MAX ||
        falcon_gunzip(data, size, dest, LOGO_BYTES) != LOGO_BYTES)
        return false;
    for (unsigned i = 0; i < LOGO_COLORS; ++i)
        if ((dest[i] >> 24) != 0xff)
            return false;
    return true;
}

enum logo_source boot_logo_unpack(const uint8_t *egon, unsigned expected_offset,
                                  unsigned limit, uint32_t *dest)
{
    unsigned gzip_len = word(egon + 0x3c);
    unsigned total = word(egon + 0x10);
    if (gzip_len && gzip_len <= LOGO_GZIP_MAX && expected_offset <= limit &&
        gzip_len <= limit - expected_offset && total <= limit &&
        total == ((expected_offset + gzip_len + 1023u) & ~1023u) &&
        !memcmp(egon + 0x30, "SC8L", 4) && word(egon + 0x34) == expected_offset &&
        word(egon + 0x38) == limit && unpack(egon + expected_offset, gzip_len, dest))
        return LOGO_CUSTOM;
    return gzip_len ? LOGO_BAD : LOGO_EMPTY;
}

static const uint8_t glyphs['z' - '!' + 1][5] = {
    ['!'-'!']={0,0,95,0,0}, ['('-'!']={0,28,34,65,0},
    [')'-'!']={0,65,34,28,0}, ['-'-'!']={8,8,8,8,8},
    ['.'-'!']={0,96,96,0,0}, [':'-'!']={0,54,54,0,0},
    ['0'-'!']={62,81,73,69,62}, ['1'-'!']={0,66,127,64,0},
    ['2'-'!']={98,81,73,73,70}, ['3'-'!']={34,65,73,73,54},
    ['4'-'!']={24,20,18,127,16}, ['5'-'!']={39,69,69,69,57},
    ['6'-'!']={62,73,73,73,50}, ['7'-'!']={1,113,9,5,3},
    ['8'-'!']={54,73,73,73,54}, ['9'-'!']={38,73,73,73,62},
    ['A'-'!']={126,9,9,9,126}, ['B'-'!']={127,73,73,73,54},
    ['C'-'!']={62,65,65,65,34}, ['D'-'!']={127,65,65,34,28},
    ['E'-'!']={127,73,73,65,65}, ['F'-'!']={127,9,9,1,1},
    ['G'-'!']={62,65,73,73,122}, ['H'-'!']={127,8,8,8,127},
    ['I'-'!']={0,65,127,65,0}, ['J'-'!']={32,64,65,63,1}, ['K'-'!']={127,8,20,34,65},
    ['L'-'!']={127,64,64,64,64}, ['M'-'!']={127,2,12,2,127},
    ['N'-'!']={127,4,8,16,127}, ['O'-'!']={62,65,65,65,62},
    ['P'-'!']={127,9,9,9,6}, ['R'-'!']={127,9,25,41,70},
    ['S'-'!']={38,73,73,73,50}, ['T'-'!']={1,1,127,1,1},
    ['U'-'!']={63,64,64,64,63}, ['V'-'!']={31,32,64,32,31},
    ['W'-'!']={63,64,56,64,63}, ['X'-'!']={99,20,8,20,99},
    ['Y'-'!']={3,4,120,4,3},
    ['a'-'!']={32,84,84,84,120}, ['b'-'!']={127,72,68,68,56},
    ['c'-'!']={56,68,68,68,40}, ['d'-'!']={56,68,68,72,127},
    ['e'-'!']={56,84,84,84,24}, ['f'-'!']={8,126,9,1,2},
    ['g'-'!']={12,82,82,82,62}, ['h'-'!']={127,8,4,4,120},
    ['i'-'!']={0,68,125,64,0}, ['k'-'!']={127,16,40,68,0},
    ['l'-'!']={0,65,127,64,0}, ['m'-'!']={124,4,24,4,120},
    ['n'-'!']={124,8,4,4,120}, ['o'-'!']={56,68,68,68,56},
    ['p'-'!']={124,20,20,20,8}, ['r'-'!']={124,8,4,4,8},
    ['s'-'!']={72,84,84,84,36}, ['t'-'!']={4,63,68,64,32},
    ['u'-'!']={60,64,64,32,124}, ['v'-'!']={28,32,64,32,28},
    ['w'-'!']={60,64,48,64,60}, ['x'-'!']={68,40,16,40,68}, ['y'-'!']={12,80,80,80,60},
};

#define MARGIN 24u
#define CHAR_WIDTH 6u
#define LINE_HEIGHT 22u
#define STATUS_Y 224u

/* Each later stage reveals its own strokes by replacing its private black index. */
static const uint32_t text_palette[BOOT_INKS] = {
    0xff000000, 0xffeeeeee, 0xffffe66b, 0xff000000, 0xff000000, 0xff000000
};

static unsigned color_distance(uint32_t a, uint32_t b)
{
    unsigned distance = 0;
    for (unsigned shift = 0; shift < 24; shift += 8) {
        int delta = (int)((a >> shift) & 255) - (int)((b >> shift) & 255);
        distance += delta * delta;
    }
    return distance;
}

static struct boot_screen_colors reserve_text_colors(uint32_t *palette, uint8_t *pixels)
{
    unsigned used[LOGO_COLORS] = {0};
    bool reserved[LOGO_COLORS] = {0};
    bool replaced[LOGO_COLORS] = {0};
    unsigned slots[BOOT_INKS];
    struct boot_screen_colors colors;

    bool missing = false;
    for (unsigned i = 0; i < BOOT_INKS; ++i) {
        slots[i] = LOGO_COLORS;
        for (unsigned j = 0; j < LOGO_COLORS; ++j)
            if (!reserved[j] && palette[j] == text_palette[i]) {
                slots[i] = j;
                reserved[j] = true;
                break;
            }
        missing |= slots[i] == LOGO_COLORS;
    }

    if (missing) {
        for (unsigned i = 0; i < LOGO_WIDTH * LOGO_HEIGHT; ++i)
            ++used[pixels[i]];
    }

    for (unsigned i = 0; i < BOOT_INKS; ++i) {
        if (slots[i] != LOGO_COLORS)
            continue;
        unsigned slot = LOGO_COLORS;
        for (unsigned j = 0; j < LOGO_COLORS; ++j)
            if (!reserved[j] && (slot == LOGO_COLORS || used[j] < used[slot]))
                slot = j;
        slots[i] = slot;
        reserved[slot] = true;
        replaced[slot] = true;
    }

    /* Remap displaced logo colors before installing the reserved inks. */
    uint8_t remap[LOGO_COLORS];
    for (unsigned i = 0; i < LOGO_COLORS; ++i)
        remap[i] = i;
    bool remap_needed = false;
    for (unsigned i = 0; i < BOOT_INKS; ++i) {
        unsigned slot = slots[i];
        colors.index[i] = slot;
        if (replaced[slot] && used[slot]) {
            unsigned best = ~0u;
            for (unsigned j = 0; j < LOGO_COLORS; ++j) {
                if (replaced[j])
                    continue;
                unsigned distance = color_distance(palette[slot], palette[j]);
                if (distance < best) {
                    best = distance;
                    remap[slot] = j;
                }
            }
            remap_needed = true;
        }
        palette[slot] = text_palette[i];
    }
    if (remap_needed)
        for (unsigned i = 0; i < LOGO_WIDTH * LOGO_HEIGHT; ++i)
            pixels[i] = remap[pixels[i]];
    return colors;
}

static unsigned text(uint8_t *pixels, unsigned x, unsigned y, unsigned scale,
                     uint8_t color, const char *str)
{
    for (; *str && x + CHAR_WIDTH * scale <= PANEL_WIDTH; ++str, x += CHAR_WIDTH * scale) {
        unsigned glyph = (unsigned char)*str - '!';
        if (glyph >= sizeof(glyphs) / sizeof(glyphs[0]))
            continue;
        for (unsigned row = 0; row < 7 * scale; ++row) {
            uint8_t *line = pixels + (y + row) * PANEL_WIDTH + x;
            for (unsigned col = 0; col < 5; ++col)
                if (glyphs[glyph][col] & (1u << (row / scale)))
                    memset(line + col * scale, color, scale);
        }
    }
    return x;
}

static unsigned decimal(uint8_t *pixels, unsigned x, unsigned y, uint8_t color, unsigned value)
{
    char digits[11], *p = digits + sizeof(digits) - 1;
    *p = 0;
    do {
        *--p = '0' + value % 10;
        value /= 10;
    } while (value);
    return text(pixels, x, y, 2, color, p);
}

static void right_text(uint8_t *pixels, unsigned y, unsigned scale,
                       uint8_t color, const char *str)
{
    text(pixels, PANEL_WIDTH - MARGIN - strlen(str) * CHAR_WIDTH * scale,
         y, scale, color, str);
}

struct boot_screen_colors boot_screen_draw(uint32_t *palette, enum logo_source source,
                                          const char *revision, unsigned dram_mib,
                                          const char *nand, const uint32_t sid[4])
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    struct boot_screen_colors colors = {{0, 1, 2, 3, 4, 5}};
    if (source == LOGO_CUSTOM) {
        colors = reserve_text_colors(palette, pixels);
        /* The centered destination begins beyond the unpack buffer, so rows can
         * be copied in place before clearing the unused framebuffer. */
        _Static_assert(LOGO_Y * PANEL_WIDTH + LOGO_X >= LOGO_WIDTH * LOGO_HEIGHT,
                       "unpacked Logo must not overlap its centered destination");
        for (unsigned y = 0; y < LOGO_HEIGHT; ++y) {
            uint8_t *row = pixels + (LOGO_Y + y) * PANEL_WIDTH;
            memcpy(row + LOGO_X, pixels + y * LOGO_WIDTH, LOGO_WIDTH);
            memset(row, colors.index[BACKGROUND], LOGO_X);
            memset(row + LOGO_X + LOGO_WIDTH, colors.index[BACKGROUND],
                   PANEL_WIDTH - LOGO_X - LOGO_WIDTH);
        }
        memset(pixels, colors.index[BACKGROUND], LOGO_Y * PANEL_WIDTH);
        memset(pixels + (LOGO_Y + LOGO_HEIGHT) * PANEL_WIDTH, colors.index[BACKGROUND],
               (PANEL_HEIGHT - LOGO_Y - LOGO_HEIGHT) * PANEL_WIDTH);
    } else {
        for (unsigned i = 0; i < LOGO_COLORS; ++i)
            palette[i] = text_palette[BACKGROUND];
        memcpy(palette, text_palette, sizeof(text_palette));
        memset(pixels, colors.index[BACKGROUND], PANEL_WIDTH * PANEL_HEIGHT);
    }
    uint8_t title = colors.index[TITLE], body = colors.index[TEXT];

    unsigned x = text(pixels, MARGIN, 39, 5, title, "ePASS");
    text(pixels, x - 3 * CHAR_WIDTH, 24, 2, title, "next");
    x = text(pixels, x, 59, 2, title, " (r");
    x = text(pixels, x, 59, 2, title, revision + 1);
    text(pixels, x, 59, 2, title, ")");
    right_text(pixels, 24, 3, body, "RHODES");
    right_text(pixels, 49, 2, body, "megatrends");
    right_text(pixels, 71, 2, body, "srgnboot v0.1");
    right_text(pixels, 93, 2, body, "R.I.Eng.Dept 1097");

    x = text(pixels, MARGIN, 100, 2, body, "ddr: DDR2 ");
    x = decimal(pixels, x, 100, body, dram_mib);
    text(pixels, x, 100, 2, body, " MiB");
    x = text(pixels, MARGIN, 122, 2, body, "nand: ");
    text(pixels, x, 122, 2, body, nand);

    char serial[33];
    for (unsigned word = 0; word < 4; ++word)
        for (unsigned nibble = 0; nibble < 8; ++nibble)
            serial[word * 8 + nibble] = "0123456789ABCDEF"[(sid[word] >> (28 - 4 * nibble)) & 15];
    serial[32] = 0;
    unsigned id = sid[0] & 0xffff;
    char id_text[] = " (0x0000)";
    memcpy(id_text + 4, serial + 4, 4);
    x = text(pixels, MARGIN, 79, 2, body, "chip: ");
    x = text(pixels, x, 79, 2, body, epass_chip_name(id));
    text(pixels, x, 79, 2, body, id_text);
    x = text(pixels, MARGIN, 144, 2, body, "SoC efuse: ");
    text(pixels, x, 144, 2, body, serial);

    memset(pixels + BOOT_FOOTER_OFFSET, colors.index[BACKGROUND], BOOT_FOOTER_BYTES);
    const char *names[] = {"srgnboot", "OpenSBI", "Linux", "userspace"};
    const char *messages[] = {"Loading FIT", "Runtime ready", "Kernel online", "Init loaded"};
    const uint8_t inks[] = {title, colors.index[SBI_PENDING], colors.index[LINUX_PENDING],
                            colors.index[USERSPACE_PENDING]};
    for (unsigned i = 0; i < sizeof(inks); ++i) {
        unsigned left = MARGIN + BOOT_SEGMENT_PITCH * i;
        text(pixels, left, BOOT_FOOTER_Y + 4, 2, inks[i], names[i]);
        text(pixels, left, BOOT_FOOTER_Y + 24, 2, inks[i], messages[i]);
        for (unsigned row = 48; row < 54; ++row)
            memset(pixels + (BOOT_FOOTER_Y + row) * PANEL_WIDTH + left,
                   inks[i], i == 0 ? BOOT_SEGMENT_WIDTH / 2 : BOOT_SEGMENT_WIDTH);
        memset(pixels + (BOOT_FOOTER_Y + 55) * PANEL_WIDTH + left, body, BOOT_SEGMENT_WIDTH);
    }
    return colors;
}

void boot_screen_handoff(uint32_t *palette, struct boot_screen_colors colors,
                         const struct falcon_boot_info *info, uint32_t sbi_entry)
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    uint8_t body = colors.index[TEXT];
    const unsigned y = 166;
    unsigned x = text(pixels, MARGIN, y, 2, body, "FIT: DT ");
    x = decimal(pixels, x, y, body, (info->dt_fit_bytes + 1023) / 1024);
    x = text(pixels, x, y, 2, body, " KiB  OpenSBI ");
    x = decimal(pixels, x, y, body, (info->sbi_fit_bytes + 1023) / 1024);
    x = text(pixels, x, y, 2, body, " KiB  kernel ");
    x = decimal(pixels, x, y, body, (info->kernel_fit_bytes + 1023) / 1024);
    text(pixels, x, y, 2, body, " KiB");

    char address[] = "(0x00000000)";
    for (unsigned i = 0; i < 8; ++i)
        address[3 + i] = "0123456789ABCDEF"[(sbi_entry >> (28 - 4 * i)) & 15];
    x = text(pixels, MARGIN, y + LINE_HEIGHT, 2, body, "Jump to OpenSBI ");
    text(pixels, x, y + LINE_HEIGHT, 2, body, address);

    for (unsigned row = 24; row < 38; ++row)
        memset(pixels + (BOOT_FOOTER_Y + row) * PANEL_WIDTH + MARGIN,
               colors.index[BACKGROUND], BOOT_SEGMENT_WIDTH);
    text(pixels, MARGIN, BOOT_FOOTER_Y + 24, 2, colors.index[TITLE], "FIT loaded");
    for (unsigned row = 48; row < 54; ++row)
        memset(pixels + (BOOT_FOOTER_Y + row) * PANEL_WIDTH + MARGIN + BOOT_SEGMENT_WIDTH / 2,
               colors.index[TITLE], BOOT_SEGMENT_WIDTH / 2);
}

void boot_screen_status(uint32_t *palette, struct boot_screen_colors colors,
                        const char *message, const char *detail)
{
    uint8_t *pixels = (void *)(palette + LOGO_COLORS);
    memset(pixels + (STATUS_Y - 4) * PANEL_WIDTH, colors.index[BACKGROUND],
           PANEL_WIDTH * 2 * LINE_HEIGHT);
    text(pixels, MARGIN, STATUS_Y, 2, colors.index[TEXT], message);
    if (detail)
        text(pixels, MARGIN, STATUS_Y + LINE_HEIGHT, 2, colors.index[TEXT], detail);
}
