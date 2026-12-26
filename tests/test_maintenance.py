"""Exercise the runtime SPI commands and the self-extracting eGON layout."""
import gzip
import importlib.util
import shutil
import struct
import os
from pathlib import Path
import subprocess
import tempfile
import unittest


SRC = Path(__file__).resolve().parents[1]
IMAGES = Path(os.environ.get("IMAGES_DIR", SRC.parents[1] / "buildroot-next/output/images"))
HOST = Path(os.environ.get("HOST_DIR", IMAGES.parent / "host"))


class MaintenanceTest(unittest.TestCase):
    def test_bridge_packer(self):
        spec = importlib.util.spec_from_file_location("egon", SRC / "boot-common/recovery/egon.py")
        egon = importlib.util.module_from_spec(spec)
        spec.loader.exec_module(egon)
        bridge = bytearray(64)
        bridge[12:20], bridge[24:28], bridge[32:36] = b"EPBRG001", b"WEB1", b"RSC1"
        for index in (0, 4, 8, 20, 28):
            bridge[index] = 0x6f
        image = bytearray(0x1e000)
        egon.add_rescue(image, 4097, bridge)
        magic, offset, stored, raw = struct.unpack_from("<4sIII", image, 64)
        self.assertEqual((magic, offset, raw), (b"RVB1", 4100, 64))
        self.assertEqual(gzip.decompress(image[offset:offset+stored]), bridge)
        with self.assertRaises(ValueError):
            egon.add_rescue(bytearray(0x1e000), 0x1dfff, bridge)
        with self.assertRaises(ValueError):
            egon.add_rescue(bytearray(0x1e000), 4097, bridge + bytes(32768))
        for index in (12, 24, 28, 32):
            invalid = bridge.copy()
            invalid[index] ^= 1
            with self.assertRaises(ValueError):
                egon.add_rescue(bytearray(0x1e000), 4097, invalid)

    def test_pack(self):
        build = Path(os.environ.get("OUT_DIR", SRC / "build"))
        image = (build / "srgnboot.bin").read_bytes()
        bridge = os.environ.get("BRIDGE_IMAGE")
        self.assertEqual(len(image) % 1024, 0)
        self.assertLessEqual(len(image), 120 * 1024)
        self.assertEqual(struct.unpack_from("<4sIII", image, 48),
                         (b"SC8S" if bridge else b"SC8L", len(image), 120 * 1024, 0))
        start = image.index(b"\x1f\x8b\x08", len((build / "srgnboot.raw").read_bytes()) + 96)
        size, = struct.unpack_from("<I", image, start - 4)
        self.assertEqual(gzip.decompress(image[start:start+size]), (build / "payload.bin").read_bytes())
        if bridge:
            magic, offset, stored, raw = struct.unpack_from("<4sIII", image, 64)
            self.assertEqual(magic, b"RVB1")
            self.assertEqual(offset, (start + size + 3) & ~3)
            payload = gzip.decompress(image[offset:offset+stored])
            self.assertEqual(payload, Path(bridge).read_bytes())
            self.assertEqual(raw, len(payload))
            self.assertEqual(payload[32:36], b"RSC1")
            for j in (0, 4, 8, 20, 28):
                self.assertEqual(payload[j], 0x6f)
            self.assertFalse(any(image[offset+stored:]))
        else:
            self.assertEqual(len(image), 56 * 1024)

    def test_mode_selection(self):
        text = (SRC / "main.c").read_text()
        code = text[text.index("static bool rescue_requested("):text.index("static void rescue_start(")]
        code = '#include "payload.h"\n#include <assert.h>\n' + code + r"""
int main(void) {
    assert(!rescue_requested("model=rescue_reason=boot_failed\ncharge=1\n"));
    assert(!rescue_requested("extracmd=rescue_reason=ota_pending\n"));
    assert(!rescue_requested("rescue_reason=\n"));
    assert(!rescue_requested("rescue_reason="));
    assert(rescue_requested("platform=srgncity\nrescue_reason=ota_pending\nboot_attempts=0\n"));
    assert(rescue_requested("rescue_reason=manual\n"));
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            test = Path(temp) / "mode"
            subprocess.run(["cc", "-std=c11", "-Wall", "-Werror", "-I", SRC, "-x", "c", "-", "-o", test],
                           input=code, text=True, check=True)
            subprocess.run([test], check=True)

    @unittest.skipUnless(shutil.which("qemu-riscv64"), "requires RISC-V user emulation")
    def test_riscv_unpack(self):
        build = Path(os.environ.get("OUT_DIR", SRC / "build"))
        cross = os.environ.get("CROSS_COMPILE", str(HOST / "bin/riscv64-linux-"))
        rows = subprocess.check_output([cross + "nm", "--defined-only", build / "srgnboot.elf"], text=True)
        symbols = {name: int(value, 16) for value, _, name in
                   (line.split(maxsplit=2) for line in rows.splitlines())}
        cases = [((build / "payload.bin").read_bytes(), [])]
        if os.environ.get("BRIDGE_IMAGE"):
            cases.append((Path(os.environ["BRIDGE_IMAGE"]).read_bytes(), ["-DTEST_RESCUE"]))
        for data, flags in cases:
            self.verify_riscv(cross, build, symbols, data, flags)

    def verify_riscv(self, cross, build, symbols, data, flags):
        with tempfile.TemporaryDirectory() as temp:
            test = Path(temp) / "unpack"
            subprocess.run([cross + "gcc", "-nostdlib", "-static", "-no-pie", "-mno-relax",
                            "-Wl,-Ttext=0x1000000,--section-start=.sram=0x20000,--build-id=none",
                            "-Wl,--section-start=.arena=0x42a00000,--section-start=.ddr=0x43000000",
                            "-Wa,-I," + str(build), f"-DTEST_SIZE={len(data)}",
                            f"-DTEST_GP={symbols['__global_pointer$']}",
                            f"-DTEST_PACKED={symbols['__packed']}",
                            f"-DTEST_UNPACK={symbols['falcon_gunzip']}",
                            *flags, SRC / "tests/unpack.S", "-o", test], check=True)
            self.assertEqual(subprocess.check_output(["qemu-riscv64", test]), data)

    def test_runtime(self):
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
static jmp_buf powered_off;
static int power_step;
static void mdelay(unsigned ms) {
    if (power_step < 0) {
        assert(ms == 50);
        now += ms * 24000;
        return;
    }
    assert(ms == 400);
    if (power_step == 5) longjmp(powered_off, 1);
    assert(power_step == 3 || power_step == 4);
}
""")
        source = source[:source.index("int falcon_spi_init")] + """
static int spi_transfer(const u8 *out, u8 *in);
""" + source[source.index("#define RUNTIME_MAGIC"):]
        main = (SRC / "main.c").read_text()
        handoff = main[main.index("    if (bmc_boot) {", main.index("    display_ready = start_display(")):
                       main.index("    int touch_rc =")]
        source += """
static struct runtime_frame last_reply;
static int uart_mode;
static unsigned uart_requests;
static const char *screen_command;
enum loss { DROP_GET, DROP_COMMAND, DROP_ACK };
static enum loss loss;
static unsigned drop_count, queries, delivered, warnings;
static jmp_buf stopped;

void falcon_fail(const char *stage, int rc) {
    assert(!strcmp(stage, "charge-handoff") && rc < 0);
    longjmp(stopped, 1);
}
void falcon_payload_mark(const char *stage) {
    assert(!strcmp(stage, "bmc-screen-unacknowledged"));
    ++warnings;
}
static bool can_load(bool bmc_boot, bool charging, bool display_ready) {
    int rc;
    if (setjmp(stopped)) return false;
""" + handoff + """
    return true;
}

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
    if (power_step >= 0) {
        /* Lost GET, fresh GET, then only CHARGE_DONE, even after a lost
         * reply and a response from a different epoch. */
        assert(power_step < 5 && q->op == (power_step < 2 ? 1u : 9u));
        assert(q->epoch == (q->op == 1 ? 0u : 123u));
        for (size_t i = offsetof(struct runtime_frame, result_or_length);
             i < offsetof(struct runtime_frame, crc); ++i) assert(!out[i]);
        if (power_step == 2) ++last_reply.seq;
        if (power_step == 3) ++last_reply.epoch;
        ++power_step;
    } else if (q->op == 1 && q->epoch == 0x47524843u) {
        assert(!q->result_or_length);
        last_reply.reserved[1] = 22;
        last_reply.reserved[3] = 73;
    } else if (q->op == 1) {
        assert(!q->epoch && !q->result_or_length);
        if (screen_command && ++queries <= drop_count && loss == DROP_GET)
            return -EIO;
    } else {
        assert(q->op == 4 && q->epoch == 123 && q->result_or_length == strlen(q->data));
        if (screen_command) {
            assert(!strcmp(q->data, screen_command));
            if (queries <= drop_count && loss == DROP_COMMAND) return -EIO;
            ++delivered;
            if (queries <= drop_count && loss == DROP_ACK) ++last_reply.seq;
        }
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

int main(void) {
    void *base = (void *)0x40000000UL;
    assert(mmap(base, 64UL << 20, PROT_READ | PROT_WRITE,
                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0) == base);
    power_step = -1;
    unsigned flags, soc;
    assert(ChargeSample(&flags, &soc) && flags == 22 && soc == 73);
    uart_mode = 4;
    assert(!ChargeSample(&flags, &soc));
    power_step = 0;
    ChargeDone();  /* GET CRC still invalid: no shutdown was requested. */
    assert(power_step == 1);
    uart_mode = 0;
    if (!setjmp(powered_off)) ChargeDone();
    assert(power_step == 5);
    power_step = -1;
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
        uart_mode = 0;
        for (loss = DROP_GET; loss <= DROP_ACK; ++loss) {
            for (drop_count = 0; drop_count <= 8; ++drop_count) {
                queries = delivered = warnings = 0;
                bool load = can_load(true, true, lit);
                assert(load == (drop_count < 8) && !warnings);
                assert(queries == (load ? drop_count + 1 : 8));
                assert(delivered == (loss == DROP_ACK ? queries : (unsigned)load));
                printf("charge lit=%u loss=%d dropped=%u attempts=%u delivered=%u load=%d\\n",
                       lit, loss, drop_count, queries, delivered, load);
            }
        }
        queries = delivered = warnings = 0;
        loss = DROP_COMMAND;
        assert(can_load(true, false, lit) && queries == 1 && warnings == 1);
        assert(can_load(false, false, lit) && queries == 1 && warnings == 1);
        drop_count = 0;
    }
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as temp:
            work = Path(temp)
            (work / "replay.c").write_text(source)
            subprocess.run(["cc", "-O2", "-Werror", "-Wall", "-Wextra", "-I", SRC,
                            "-I", HOST / "include", "-L", HOST / "lib", f"-Wl,-rpath,{HOST}/lib",
                            "-ffunction-sections", "-Wl,--gc-sections", "-I", SRC / "boot-common",
                            work / "replay.c", "-lz",
                            "-o", work / "replay"], check=True)
            subprocess.run([work / "replay"], check=True)


if __name__ == "__main__":
    unittest.main()
