/* SPDX-License-Identifier: GPL-2.0-or-later */
#include "recovery/platform.h"
#include "recovery/panel.h"
#include "nand.h"
#include "payload.h"
#include "maintenance.h"
#include "boot_logo.h"
#include "touch-io.h"
#ifdef SRGNBOOT_QC_DDR
#include "ch32_flash.h"
#endif
#include <libfdt.h>

#define CCU_BASE 0x02001000UL
#define UART3 0x02500c00UL
#define SID_CHIP_ID 0x03006200UL
#define MBUS_VE_CFG0 (0x03102000UL + 0x210 + 4 * 0x10)
#define MBUS_QOS_HIGHEST (3U << 2)
#define SBI_SCRATCH_NO_BOOT_PRINTS BIT(0)
extern const u8 __logo_append[], __stack_bottom[];
static u64 entry_ticks;
static bool display_ready;
static struct boot_screen_colors screen_colors;

static void uart_divisor(unsigned divisor)
{
    writel(0x83, UART3 + 0x0c);
    writel(divisor, UART3);
    writel(0, UART3 + 0x04);
    writel(3, UART3 + 0x0c);
}

static void uart_init(void)
{
    setbits_le32(CCU_BASE + 0x90c, 0x00080008);
    clrsetbits_le32(0x02000124, 0xff, 0x55);
    uart_divisor(13);
    writel(7, UART3 + 0x08);
}

static void putc_uart(char c)
{
    while (!(readl(UART3 + 0x14) & BIT(5)))
        ;
    writel(c, UART3);
}

static void puts_uart(const char *s)
{
    while (*s)
        putc_uart(*s++);
}

static void number_uart(ulong number, unsigned base)
{
    char digits[24];
    unsigned i = 0;

    do {
        digits[i++] = "0123456789abcdef"[number % base];
        number /= base;
    } while (number);
    while (i)
        putc_uart(digits[--i]);
}

void falcon_payload_mark(const char *name)
{
    u64 us = (counter_ticks() - entry_ticks) / 24;
    puts_uart("FALCON ");
    puts_uart(name);
    puts_uart(" us=");
    number_uart(us, 10);
    puts_uart("\r\n");
}

static void halt(void) __attribute__((noreturn));
static void halt(void)
{
    for (;;)
        __asm__ volatile("wfi");
}

void falcon_fail(const char *stage, int error)
{
    falcon_payload_mark(stage);
    puts_uart("FALCON failed rc=");
    if (error < 0)
        putc_uart('-');
    number_uart(error < 0 ? -(long)error : error, 10);
    puts_uart("\r\n");
    halt();
}

void falcon_trap(ulong cause, ulong pc, ulong value)
{
    puts_uart("FALCON trap cause=");
    number_uart(cause, 16);
    puts_uart(" pc=");
    number_uart(pc, 16);
    puts_uart(" value=");
    number_uart(value, 16);
    puts_uart("\r\n");
    halt();
}

static void cache_enable(void)
{
    __asm__ volatile("csrs 0x7c0,%0\n"
                     "csrw 0x7c2,%1\n"
                     "csrw 0x7c1,%2\n"
                     "csrw 0x7c5,%3"
                     :: "r"(0x638000UL), "r"(0x70013UL),
                        "r"(0x11ffUL), "r"(0x16e30cUL) : "memory");
}

static void cache_publish(void)
{
    /* C906 dcache.ciall + sync.i publish DDR writes to DE2 and the next stage. */
    __asm__ volatile(".long 0x0030000b\n.long 0x01a0000b\nfence.i" ::: "memory");
}

void falcon_touch_status(const char *message, const char *detail)
{
    falcon_payload_mark(message);
    if (display_ready) {
        boot_screen_status((void *)LOGO_PALETTE_ADDR, screen_colors, message, detail);
        cache_publish();
    }
}

void falcon_boot_sbi(ulong next_addr, ulong dtb)
{
    const struct {
        ulong magic, version, next_addr, next_mode, options, boot_hart;
    } fw = { 0x4942534f, 2, next_addr, 1,
             next_addr == FALCON_KERNEL_ADDR ? SBI_SCRATCH_NO_BOOT_PRINTS : 0, 0 };
    typedef void (*sbi_entry)(ulong, ulong, const void *);
    const volatile ulong *p = (const volatile ulong *)__stack_bottom;
    extern const u8 __stack_top[];
    while ((uintptr_t)p < (uintptr_t)__stack_top && *p == ~0UL)
        ++p;
    if ((uintptr_t)p == (uintptr_t)__stack_bottom)
        falcon_fail("stack-exhausted", -1);
    puts_uart("FALCON stack high-water bytes=");
    number_uart((uintptr_t)__stack_top - (uintptr_t)p, 10);
    puts_uart("\r\n");
    cache_publish();
    falcon_payload_mark("opensbi");
    ((sbi_entry)FALCON_SBI_ADDR)(0, dtb, &fw);
    falcon_fail("opensbi-returned", -1);
}

static ulong try_dram_init(void)
{
    clrsetbits_le32(CCU_BASE, 0xff << 8, 0x29 << 8);
    return epass_enable_periph_pll() ? recovery_dram_init() : 0;
}

static ulong dram_init(void)
{
    ulong size = try_dram_init();
    if (size != 64UL * 1024 * 1024)
        falcon_fail("dram-failed", -1);
    return size;
}

void falcon_dram_for_fel(void)
{
    uart_init();
#ifdef SRGNBOOT_QC_DDR
    if (readl(0x20050) == 0x5143544b) {
        ulong mxstatus, mhint;
        /* The WCH single-wire pulse widths include GPIO/instruction latency.
         * Cached SRAM at PLL_CPU / 2 (504 MHz) matches the R0.5 bridge. */
        u32 riscv_clock = readl(CCU_BASE + 0xd00);
        clrsetbits_le32(CCU_BASE + 0xd00, (7u << 24) | 31u, (5u << 24) | 1u);
        __asm__ volatile("csrr %0, 0x7c0\ncsrr %1, 0x7c5" : "=r"(mxstatus), "=r"(mhint));
        cache_enable();
        unsigned rc=ch32_start_ram((const uint32_t *)0x41000000UL,readl(0x20054),
                                   (struct ch32_ram_diagnostic *)0x41002040UL);
        if (!rc && !falcon_touch_ram_ready((uint8_t *)0x41002000UL)) rc=8;
        cache_publish();
        __asm__ volatile("csrw 0x7c1, zero\ncsrw 0x7c0, %0\ncsrw 0x7c5, %1\nfence.i"
                         :: "r"(mxstatus), "r"(mhint) : "memory");
        writel(riscv_clock, CCU_BASE + 0xd00);
        writel(rc,0x20054);
        writel(0x544b444e,0x20050);
        return;
    }
    /* Reserved eGON header words are visible to FEL even without working DDR. */
    ulong size = try_dram_init();
    writel(size, 0x20044);
    writel(0x51434452, 0x20040);
#else
    entry_ticks = counter_ticks();
    dram_init();
    falcon_payload_mark("fel-ddr-ready");
#endif
}

static bool start_display(unsigned dram_mib)
{
    const uintptr_t egon = 0x20000;
    u32 *palette = (void *)LOGO_PALETTE_ADDR;
    enum logo_source source = boot_logo_unpack((const void *)egon, (uintptr_t)__logo_append - egon,
                                               (uintptr_t)__stack_bottom - egon, palette);
    u32 sid[4];
    for (unsigned i = 0; i < sizeof(sid) / sizeof(sid[0]); ++i)
        sid[i] = readl(SID_CHIP_ID + i * sizeof(sid[0]));
    screen_colors = boot_screen_draw(palette, source, falcon_board_revision(), dram_mib,
                                     falcon_nand_model(), sid);
    falcon_payload_mark(source == LOGO_CUSTOM ? "logo-custom-c8" :
                        source == LOGO_BAD ? "logo-bad-bios-c8" : "logo-bios-c8");
    cache_publish();
    if (!epass_panel_start_c8(LOGO_FB_ADDR, palette, falcon_prefetch_kernel)) {
        falcon_payload_mark("panel-failed");
        return false;
    }
    falcon_payload_mark("backlight");
    return true;
}

void falcon_main(u64 start, unsigned entry_mode)
{
    entry_ticks = start;
    uart_init();
#ifdef SRGNBOOT_QC_DDR
    if (entry_mode == 2) {
        cache_enable();
        falcon_boot_sbi(FALCON_KERNEL_ADDR, FALCON_DTB_ADDR);
    }
#endif
    if (entry_mode == 1) {
        cache_enable();
        falcon_maintenance_fel();
    }
    falcon_payload_mark("entry");
    unsigned dram_mib = dram_init() >> 20;
    cache_enable();
    falcon_payload_mark("ddr");

    /* SPI-NAND BROM stamps the media nibble, including for backup copies.
     * A direct FEL write keeps the packaged zero; its ESP SPI slave is paused. */
    bool bmc_boot = (*(volatile u8 *)0x20028 & 0xf) == 4;
    if (bmc_boot) {
        int rc = falcon_ota_boot();
        if (rc)
            falcon_fail("ota-failed", rc);
    }
    int rc = falcon_nand_init();
    if (rc)
        falcon_fail("nand-init-failed", rc);
    falcon_payload_mark("nand-quad");
    bool boot_display;
    rc = falcon_read_identity(&boot_display);
    if (rc)
        falcon_fail("bootenv-failed", rc);
    display_ready = boot_display && start_display(dram_mib);
    if (bmc_boot && falcon_report_boot_screen(display_ready))
        falcon_payload_mark("bmc-screen-unacknowledged");
    struct falcon_boot_info info;
    rc = falcon_load(display_ready, &info);
    if (rc)
        falcon_fail("load-failed", rc);
    /* D1s MBUS port 4 serves the VE. Only CFG0[3:2] sets its QoS class. */
    setbits_le32(MBUS_VE_CFG0, MBUS_QOS_HIGHEST);
    void *fast = bmc_boot ? falcon_fast_console_tree() : NULL;
    u32 lsr;
    if (fast && !readl_poll_timeout(UART3 + 0x14, lsr, lsr & BIT(6), 10000)) {
        int state = falcon_fast_uart();
        if (state > 0) {
            uart_divisor(3);
            memcpy((void *)FALCON_DTB_ADDR, fast, fdt_totalsize(fast));
            falcon_payload_mark("uart-500000");
        } else if (state < 0) {
            /* Same D1 soft reset as OpenSBI. BROM starts a new BMC boot epoch. */
            writel(0x16aa0000, 0x020500b8UL);
            writel(0x16aa0001, 0x020500a8UL);
            halt();
        }
    }
    if (info.display_active) {
        void *dt = (void *)FALCON_DTB_ADDR;
        int fb = fdt_path_offset(dt, "/chosen/framebuffer@43a01000");
        const fdt32_t progress[] = {
            cpu_to_fdt32(BOOT_FOOTER_OFFSET), cpu_to_fdt32(BOOT_FOOTER_BYTES),
            cpu_to_fdt32(screen_colors.index[SBI_PENDING]),
            cpu_to_fdt32(screen_colors.index[LINUX_PENDING]),
            cpu_to_fdt32(screen_colors.index[TITLE]),
        };
        fdt32_t userspace = cpu_to_fdt32(screen_colors.index[USERSPACE_PENDING]);
        if (fdt_setprop_inplace(dt, fb, "srgn,boot-progress", progress, sizeof(progress)) ||
            fdt_setprop_inplace(dt, fb, "srgn,userspace-ink", &userspace, sizeof(userspace)))
            falcon_payload_mark("progress-handoff-skipped");
        boot_screen_handoff((void *)LOGO_PALETTE_ADDR, screen_colors, &info, FALCON_SBI_ADDR);
    }
    falcon_boot_sbi(FALCON_KERNEL_ADDR, FALCON_DTB_ADDR);
}
