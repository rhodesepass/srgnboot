/* SPDX-License-Identifier: GPL-2.0-or-later */
#define _GNU_SOURCE
#include <assert.h>
#include <libfdt.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <zlib.h>
#include "nand.h"
#include "payload.h"

static const char *identity;
static bool corrupt_sbi;
static bool corrupt_screen, missing_mixer;
static int panel_stops;

void epass_panel_stop(void)
{
	++panel_stops;
}

int falcon_touch_check(const void *fit)
{
	assert(fdt_path_offset(fit, "/images/touch-fr4") >= 0);
	return 0;
}

static void damage_display_fit(void *fit)
{
	int len;
	int node = fdt_path_offset(fit, corrupt_screen ? "/images/fdt-screen-boe_035" :
							 "/images/fdt-base-n0.5");
	char *image = fdt_getprop_w(fit, node, "data", &len);
	assert(image && len > 0);
	if (corrupt_screen) {
		image[0] ^= 1;
		return;
	}
	/* Keep a valid DTB with a different mixer path. The screen can initialize
	 * but the firmware's direct IOVA mapping cannot be handed to Linux. */
	void *dt = malloc(len);
	assert(dt);
	memcpy(dt, image, len);
	int mixer = fdt_path_offset(dt, "/soc/mixer@5100000");
	assert(mixer >= 0 && !fdt_set_name(dt, mixer, "other@5100000"));
	memcpy(image, dt, len);
	free(dt);
	int hash = fdt_subnode_offset(fit, node, "hash");
	fdt32_t *sum = fdt_getprop_w(fit, hash, "value", NULL);
	assert(sum);
	fdt32_st(sum, crc32(0, (Bytef *)image, len));
}

int falcon_nand_read(unsigned base, unsigned span, unsigned offset, void *dst, unsigned size)
{
	assert(offset <= span && size <= span - offset);
	if (base == 0x140000) {
		memset(dst, 0xff, size);
		memcpy(dst, identity, strlen(identity));
		return 0;
	}
	const bool sbi = base == 0x40000;
	assert(sbi || base == 0x160000);
	const bool kernel = !sbi && offset >= 0x100000;
	FILE *f = fopen(sbi ? "opensbi.itb" : kernel ? "kernel.itb" : "dtbs.itb", "rb");
	assert(f);
	assert(!fseek(f, kernel ? offset - 0x100000 : offset, SEEK_SET));
	assert(fread(dst, 1, size, f) == size);
	assert(!fclose(f));
	if (!sbi && !kernel && offset == 2048 && (corrupt_screen || missing_mixer))
		damage_display_fit((char *)dst - offset);
	if (sbi && corrupt_sbi && offset == 2048)
		((unsigned char *)dst)[0] ^= 1;
	return 0;
}

static void image_matches(const char *path, unsigned long address)
{
	unsigned char buf[8192];
	FILE *f = fopen(path, "rb");
	assert(f);
	size_t count;
	while ((count = fread(buf, 1, sizeof(buf), f))) {
		assert(!memcmp(buf, (void *)address, count));
		address += count;
	}
	assert(!ferror(f));
	assert(!fclose(f));
}

int main(int argc, char **argv)
{
	assert(argc == 2 && !chdir(argv[1]));
	assert(mmap((void *)FALCON_SBI_ADDR, 64 << 20, PROT_READ | PROT_WRITE,
		    MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == (void *)FALCON_SBI_ADDR);
	identity = "device_rev=n0.5\r\nscreen=boe_035\nextracmd=example=1";
	bool display;
	struct falcon_boot_info info;
	falcon_prefetch_kernel();
	assert(!falcon_read_identity(&display) && display && !falcon_load(display, &info));
	assert(info.display_active && info.dt_fit_bytes && info.sbi_fit_bytes && info.kernel_fit_bytes);
	assert(!strcmp(falcon_board_revision(), "n0.5"));
	image_matches("fw_dynamic.bin", FALCON_SBI_ADDR);
	image_matches("Image", FALCON_KERNEL_ADDR);
	void *dt = (void *)FALCON_DTB_ADDR;
	int chosen = fdt_path_offset(dt, "/chosen");
	assert(fdt_getprop(dt, chosen, "srgn,keep-boot-display", NULL));
	const char *args = fdt_getprop(dt, chosen, "bootargs", NULL);
	assert(args && strstr(args, "root=ubi0:rootfs") && strstr(args, " example=1"));
	void *fast = falcon_fast_console_tree();
	assert(fast && fast != dt && !fdt_check_full(fast, fdt_totalsize(fast)));
	int fast_chosen = fdt_path_offset(fast, "/chosen");
	const char *fast_args = fdt_getprop(fast, fast_chosen, "bootargs", NULL);
	assert(strstr(fast_args, "console=ttyS3,500000n8") && strstr(fast_args, " example=1"));
	assert(!strcmp(fdt_getprop(fast, fast_chosen, "stdout-path", NULL), "serial3:500000n8"));
	assert(fdt32_ld(fdt_getprop(fast, fdt_path_offset(fast, "serial3"),
				   "current-speed", NULL)) == 500000);
	assert(strstr(args, "console=ttyS3,115200n8"));
	assert(!strcmp(fdt_getprop(dt, chosen, "stdout-path", NULL), "serial3:115200n8"));
	int region = fdt_path_offset(dt, "/reserved-memory/splash-fb@43a00000");
	int fb = fdt_path_offset(dt, "/chosen/framebuffer@43a01000");
	int mixer = fdt_path_offset(dt, "/soc/mixer@5100000");
	assert(region >= 0 && fb >= 0 && mixer >= 0);
	assert(!fdt_node_check_compatible(dt, fb, "rhodesisland,epass-c8-framebuffer"));
	assert(fdt_node_check_compatible(dt, fb, "simple-framebuffer") == 1);
	int len;
	const fdt32_t *reg = fdt_getprop(dt, fb, "reg", &len);
	assert(reg && len == 16 && fdt32_ld(reg) == 0x43a01000 &&
	       fdt32_ld(reg + 1) == 720u * 1280 &&
	       fdt32_ld(reg + 2) == 0x43a00c00 && fdt32_ld(reg + 3) == 256 * 4);
	assert(fdt32_ld(fdt_getprop(dt, fb, "stride", NULL)) == 720);
	assert(!strcmp(fdt_getprop(dt, fb, "format", NULL), "c8"));
	assert(fdt32_ld(fdt_getprop(dt, mixer, "srgn,boot-framebuffer", NULL)) ==
	       fdt_get_phandle(dt, fb));
	assert(fdt32_ld(fdt_getprop(dt, fb, "memory-region", NULL)) ==
	       fdt_get_phandle(dt, region));
	const fdt64_t *premap = fdt_getprop(dt, mixer, "sunxi-iova-premap", &len);
	assert(premap && len == 16 && fdt64_ld(premap) == 0x43a00000 &&
	       fdt64_ld(premap + 1) == 0xe2000);
	assert(fdt_path_offset(dt, "/soc/timer@14000000") >= 0);

	identity = "extracmd=console=ttyS3,9600n8\n";
	assert(!falcon_read_identity(&display) && !falcon_load(false, &info) && !falcon_fast_console_tree());
	identity = "screen=unfitted\n";
	assert(!falcon_read_identity(&display) && !display && !falcon_load(display, &info));
	chosen = fdt_path_offset(dt, "/chosen");
	assert(!fdt_getprop(dt, chosen, "srgn,keep-boot-display", NULL));
	assert(!strstr(fdt_getprop(dt, chosen, "bootargs", NULL), "example=1"));
	identity = "";
	assert(!falcon_read_identity(&display) && display && !falcon_load(false, &info));
	chosen = fdt_path_offset(dt, "/chosen");
	assert(!fdt_getprop(dt, chosen, "srgn,keep-boot-display", NULL));
	assert(fdt_path_offset(dt, "/reserved-memory/splash-fb@43a00000") < 0 && !panel_stops);
	corrupt_screen = true;
	assert(!falcon_read_identity(&display) && display && !falcon_load(display, &info));
	assert(panel_stops == 1 && !info.display_active);
	assert(fdt_path_offset(dt, "/reserved-memory/splash-fb@43a00000") < 0);
	corrupt_screen = false;
	missing_mixer = true;
	assert(!falcon_read_identity(&display) && display && !falcon_load(display, &info));
	assert(panel_stops == 2);
	assert(fdt_path_offset(dt, "/reserved-memory/splash-fb@43a00000") < 0);
	assert(fdt_path_offset(dt, "/soc/other@5100000") >= 0);
	missing_mixer = false;
	identity = "device_rev=bad\n";
	assert(falcon_read_identity(&display) < 0);
	identity = "interface=unknown\n";
	assert(!falcon_read_identity(&display) && falcon_load(display, &info) < 0);
	identity = "";
	corrupt_sbi = true;
	assert(!falcon_read_identity(&display) && display && falcon_load(display, &info) == -17);
	puts("Falcon payload, identity, overlays, headless boot and CRC checks passed");
}
