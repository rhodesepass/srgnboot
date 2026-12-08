"""Replay the stage-one wire protocol against the release maintenance FIT."""
import hashlib
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


SRC = Path(__file__).resolve().parents[1]
IMAGES = Path(os.environ.get("IMAGES_DIR", SRC.parents[2] / "output/images"))
HOST = Path(os.environ.get("HOST_DIR", IMAGES.parent / "host"))


@unittest.skipUnless((IMAGES / "u-boot.itb").is_file(), "build the ePass maintenance FIT first")
class MaintenanceTest(unittest.TestCase):
    def test_wire_and_fel_use_the_same_fit(self):
        source = (SRC / "maintenance.c").read_text()
        source = source.replace('#include "recovery/platform.h"', """
#include <assert.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
typedef uint8_t u8;
typedef uint32_t u32;
typedef uint64_t u64;
typedef unsigned long ulong;
static u64 now;
static u64 counter_ticks(void) { return now; }
""")
        source = source[:source.index("static int spi_init(void)")] + """
static int spi_init(void) { return 0; }
static int exchange(void);
static int spi_transfer(const u8 *out, u8 *in);
""" + source[source.index("static bool valid_idle(void)"):]
        source += """
static u8 *image;
static struct fit_info fixture;
static unsigned cursor, packet, duplicates;
static u32 previous;
static int mode, jumps;
static jmp_buf jump;
static struct runtime_frame last_reply;
static int uart_mode;
static unsigned uart_requests;
static const char *screen_command;

static int spi_transfer(const u8 *out, u8 *in) {
    const struct runtime_frame *q = (const void *)out;
    now += 4 * TICKS_PER_MS;
    memcpy(in, &last_reply, sizeof(last_reply));
    if (!q->magic) {
        static const struct runtime_frame zero;
        assert(!memcmp(q, &zero, sizeof(zero)));
        return 0;
    }
    assert(q->magic == RUNTIME_MAGIC && q->version == 1 && q->seq &&
           q->crc == crc32(0, out, offsetof(struct runtime_frame, crc)));
    ++uart_requests;
    last_reply = (struct runtime_frame){ .magic = RUNTIME_MAGIC, .version = 1,
        .seq = q->seq, .op = q->op | 0x80000000u, .epoch = 123 };
    if (q->op == 1) {
        assert(!q->epoch && !q->result_or_length);
    } else {
        assert(q->op == 4 && q->epoch == 123 && q->result_or_length == strlen(q->data));
        if (screen_command) assert(!strcmp(q->data, screen_command));
        else strcpy(last_reply.data, "500000");
        if (!strcmp(q->data, "boot-uart-probe") && uart_mode == 1)
            last_reply.result_or_length = 2;
        if (!strcmp(q->data, "boot-uart-keep") && uart_mode >= 2)
            ++last_reply.seq;
        if (!strcmp(q->data, "boot-uart-default")) {
            strcpy(last_reply.data, "115200");
            if (uart_mode == 3) ++last_reply.epoch;
        }
    }
    last_reply.crc = crc32(0, (const u8 *)&last_reply, offsetof(struct runtime_frame, crc));
    if (uart_mode == 4) last_reply.crc ^= 1;
    return 0;
}

void falcon_fail(const char *why, int error) { (void)why; (void)error; longjmp(jump, 2); }
void falcon_boot_sbi(ulong addr, ulong dtb) {
    assert(addr == UBOOT_ADDR && !fdt_check_header((void *)dtb));
    assert(!memcmp((void *)FALCON_SBI_ADDR,
                   fdt_getprop(image, fdt_path_offset(image, "/images/opensbi"), "data", NULL), 128));
    assert(!memcmp((void *)UBOOT_ADDR,
                   fdt_getprop(image, fdt_path_offset(image, "/images/uboot"), "data", NULL), 128));
    ++jumps;
    longjmp(jump, 1);
}

static int exchange(void) {
    now += ((mode == 3 || mode == 4) ? 600 : 1) * TICKS_PER_MS;
    if (mode == 4) return -ETIMEDOUT;
    if (mode == 3 && packet > 0) return -EBADMSG;
    if (mode == 1 && packet > 0 && previous++ % 2 == 0 && rx.op != END) {
        assert(tx.op == ACK && tx.seq == rx.seq);
        ++duplicates;
        return 0;
    }
    memset(&rx, 0, sizeof(rx));
    if (mode == 0) return 0;
    if (!packet++) {
        rx.op = BEGIN;
        rx.seq = 1; rx.session = 8; rx.length = 40; rx.crc = 10;
        memcpy(rx.data, &fixture.size, 4);
        rx.data[4] = 4;
        memcpy(rx.data + 8, fixture.digest, 32);
        if (mode == 2) rx.data[8] ^= 1;
    } else if (cursor < fixture.size) {
        unsigned n = fixture.size - cursor;
        if (n > sizeof(rx.data)) n = sizeof(rx.data);
        rx.op = DATA; rx.seq = packet; rx.session = 8;
        rx.offset = cursor; rx.length = n; rx.crc = 10 + packet;
        memcpy(rx.data, image + cursor, n); cursor += n;
    } else if (packet == 2 + (fixture.size + 2015) / 2016) {
        rx.op = END; rx.seq = packet; rx.session = 8; rx.offset = cursor; rx.crc = packet;
    }
    return 0;
}

int main(int argc, char **argv) {
    assert(argc == 3);
    void *base = (void *)0x40000000UL;
    assert(mmap(base, 64UL << 20, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == base);
    for (uart_mode = 0; uart_mode <= 4; ++uart_mode) {
        uart_requests = 0;
        int expected[] = {1, 0, 0, -EIO, 0};
        unsigned requests[] = {4, 2, 5, 6, 1};
        assert(falcon_fast_uart() == expected[uart_mode] && uart_requests == requests[uart_mode]);
    }
    for (unsigned lit = 0; lit <= 1; ++lit) {
        screen_command = lit ? "boot-screen-lit" : "boot-screen-unavailable";
        uart_mode = 0;
        uart_requests = 0;
        assert(!falcon_report_boot_screen(lit) && uart_requests == 2);
        uart_mode = 4;
        uart_requests = 0;
        assert(falcon_report_boot_screen(lit) == -ETIMEDOUT && uart_requests == 1);
    }
    screen_command = NULL;
    FILE *f = fopen(argv[1], "rb"); assert(f);
    fseek(f, 0, SEEK_END); fixture.size = ftell(f); rewind(f);
    image = malloc(fixture.size); assert(image && fread(image, 1, fixture.size, f) == fixture.size);
    fclose(f);
    f = fopen(argv[2], "rb"); assert(f && fread(fixture.digest, 1, 32, f) == 32); fclose(f);
    assert(!falcon_ota_boot());
    for (mode = 1; mode <= 4; ++mode) {
        packet = cursor = previous = 0;
        int result = setjmp(jump);
        if (!result) {
            int rc = falcon_ota_boot();
            assert(mode > 1 && rc == (mode == 2 ? -EBADMSG : -ETIMEDOUT));
        } else assert(result == 1 && mode == 1 && duplicates > 10);
    }
    assert(jumps == 1);
    memcpy(FIT_RAM, image, fixture.size);
    memcpy((void *)FEL_FIT_INFO, &fixture, sizeof(fixture));
    memcpy(MSTM_ADDR, "Mostima_", 8);
    if (!setjmp(jump)) falcon_maintenance_fel();
    assert(jumps == 2);
    FIT_RAM[fixture.size / 2] ^= 1;
    if (!setjmp(jump)) falcon_maintenance_fel();
    assert(jumps == 2);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            (work / "replay.c").write_text(source)
            fit = IMAGES / "u-boot.itb"
            (work / "digest").write_bytes(hashlib.sha256(fit.read_bytes()).digest())
            subprocess.run(["cc", "-O2", "-Werror", "-Wall", "-Wextra", "-I", SRC,
                            "-I", HOST / "include", "-L", HOST / "lib", f"-Wl,-rpath,{HOST}/lib",
                            work / "replay.c", SRC / "sha256.c", "-lfdt", "-lz",
                            "-o", work / "replay"], check=True)
            subprocess.run([work / "replay", fit, work / "digest"], check=True)


if __name__ == "__main__":
    unittest.main()
