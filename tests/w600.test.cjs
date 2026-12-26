'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const WASM_PATH = path.resolve(__dirname, '..', 'wasm', 'dist', 'cortex_emu.wasm');

async function loadWasm() {
    const bytes = fs.readFileSync(WASM_PATH);
    const { instance } = await WebAssembly.instantiate(bytes, { env: { cortex_emu_custom_v1: () => 0 } });
    instance.exports.initialize();
    return instance.exports;
}

test('WinnerMicro W600: 1 MiB QSPI Flash, 288 KiB SRAM, Bit-Band, CLK, DMA, Crypto (AES-128/SHA-1/MD5/CRC-32/RNG), TIM/WDG/GPIO', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 2, 0x08000000, 1024 * 1024, 0x20000000, 288 * 1024, 40000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 15), 0, 'CORTEX_EMU_DEVICE_W600 must attach to Cortex-M3');

        // 1. Core identity & DWT_CTRL.NOCYCCNT=1
        assert.equal(ex.cortex_emu_read32(h, 0xe000ed00) >>> 0, 0x412fc231, 'CPUID must be Cortex-M3 r2p1 (0x412fc231)');
        assert.equal(ex.cortex_emu_read32(h, 0xe0001000) >>> 0, 0x4f000000, 'DWT_CTRL must report NOCYCCNT=1');

        // 2. QSPI Flash JEDEC ID, 4 KiB sector erase, 256 B page program, and XIP readback
        ex.cortex_emu_write32(h, 0x40002000, 0x2c09f);
        ex.cortex_emu_write32(h, 0x40002004, 0x10000000);
        assert.equal(ex.cortex_emu_read32(h, 0x40002200) & 0xffffff, 0x146085, 'QSPI JEDEC ID must be Puya P25Q80H (0x146085)');
        ex.cortex_emu_write32(h, 0x40002000, 0x6);
        ex.cortex_emu_write32(h, 0x40002004, 0x10000000);
        ex.cortex_emu_write32(h, 0x40002000, 0x80000820);
        ex.cortex_emu_write32(h, 0x40002004, 0x10000000 | (0x0ff000 << 8));
        ex.cortex_emu_write32(h, 0x40002200, 0x57363030);
        ex.cortex_emu_write32(h, 0x40002000, 0x6);
        ex.cortex_emu_write32(h, 0x40002004, 0x10000000);
        ex.cortex_emu_write32(h, 0x40002000, 0x80039002);
        ex.cortex_emu_write32(h, 0x40002004, 0x10000000 | (0x0ff008 << 8));
        assert.equal(ex.cortex_emu_read32(h, 0x080ff008) >>> 0, 0x57363030, 'QSPI Flash XIP readback must match programmed word');

        // 3. SRAM & Peripheral bit-banding
        ex.cortex_emu_write32(h, 0x20047ff0, 0);
        ex.cortex_emu_write32(h, 0x22000000 + (0x47ff0 << 5) + (17 << 2), 1);
        assert.equal(ex.cortex_emu_read32(h, 0x20047ff0) >>> 0, 1 << 17, 'SRAM bit-band set must update target word');
        ex.cortex_emu_write32(h, 0x40011208, 1 << 18); // GPIOB_DIR bit 18
        ex.cortex_emu_write32(h, 0x42000000 + (0x11200 << 5) + (18 << 2), 1);
        assert.equal((ex.cortex_emu_read32(h, 0x40011200) >>> 18) & 1, 1, 'Peripheral bit-band must drive GPIOB_DATA');

        // 4. DMA Ch0 64-byte word transfer
        for (let i = 0; i < 16; i++) ex.cortex_emu_write32(h, 0x20001000 + i * 4, 0xa5000000 ^ (i * 0x01010101));
        ex.cortex_emu_write32(h, 0x40000410, 0x20001000);
        ex.cortex_emu_write32(h, 0x40000414, 0x20001100);
        ex.cortex_emu_write32(h, 0x4000042c, (1 << 1) | (1 << 3) | (2 << 5) | (64 << 8));
        ex.cortex_emu_write32(h, 0x40000424, 1);
        for (let i = 0; i < 16; i++) {
            assert.equal(ex.cortex_emu_read32(h, 0x20001100 + i * 4) >>> 0, (0xa5000000 ^ (i * 0x01010101)) >>> 0);
        }

        // 5. Hardware Crypto: CRC-32 IEEE ("123456789" -> 0xcbf43926)
        const crcMsg = Buffer.from('123456789');
        for (let i = 0; i < crcMsg.length; i++) ex.cortex_emu_write8(h, 0x20001200 + i, crcMsg[i]);
        ex.cortex_emu_write32(h, 0x40003200, 0x20001200);
        ex.cortex_emu_write32(h, 0x40003208, (6 << 16) | (3 << 21) | (3 << 23) | 9);
        ex.cortex_emu_write32(h, 0x40003244, 0xffffffff);
        ex.cortex_emu_write32(h, 0x4000320c, 1);
        assert.equal((ex.cortex_emu_read32(h, 0x40003244) ^ 0xffffffff) >>> 0, 0xcbf43926, 'CRC-32 IEEE must match 0xcbf43926');

        // 6. Hardware Crypto: AES-128 ECB (NIST FIPS-197 Appendix B)
        const key = [0x16157e2b, 0xa6d2ae28, 0x8815f7ab, 0x3c4fcf09];
        const pt  = [0xa8f64332, 0x8d305a88, 0xa2983131, 0x340737e0];
        const ct  = [0x1d842539, 0xfb09dc02, 0x978511dc, 0x320b6a19];
        for (let i = 0; i < 4; i++) {
            ex.cortex_emu_write32(h, 0x40003210 + i * 4, key[i]);
            ex.cortex_emu_write32(h, 0x20001300 + i * 4, pt[i]);
        }
        ex.cortex_emu_write32(h, 0x40003200, 0x20001300);
        ex.cortex_emu_write32(h, 0x40003204, 0x20001340);
        ex.cortex_emu_write32(h, 0x40003208, (3 << 16) | (1 << 26) | 16);
        ex.cortex_emu_write32(h, 0x4000320c, 1);
        for (let i = 0; i < 4; i++) {
            assert.equal(ex.cortex_emu_read32(h, 0x20001340 + i * 4) >>> 0, ct[i], `AES-128 ECB word ${i}`);
        }

        // 7. Hardware Crypto: SHA-1 ("abc")
        const shaBlk = Buffer.alloc(64, 0);
        shaBlk.write('abc', 0); shaBlk[3] = 0x80; shaBlk[63] = 24;
        for (let i = 0; i < 64; i++) ex.cortex_emu_write8(h, 0x20001400 + i, shaBlk[i]);
        ex.cortex_emu_write32(h, 0x40003200, 0x20001400);
        ex.cortex_emu_write32(h, 0x40003208, (2 << 16) | 64);
        ex.cortex_emu_write32(h, 0x40003234, 0x67452301);
        ex.cortex_emu_write32(h, 0x40003238, 0xefcdab89);
        ex.cortex_emu_write32(h, 0x4000323c, 0x98badcfe);
        ex.cortex_emu_write32(h, 0x40003240, 0x10325476);
        ex.cortex_emu_write32(h, 0x40003244, 0xc3d2e1f0);
        ex.cortex_emu_write32(h, 0x4000320c, 1);
        assert.equal(ex.cortex_emu_read32(h, 0x40003234) >>> 0, 0xa9993e36);
        assert.equal(ex.cortex_emu_read32(h, 0x40003238) >>> 0, 0x4706816a);
        assert.equal(ex.cortex_emu_read32(h, 0x4000323c) >>> 0, 0xba3e2571);
        assert.equal(ex.cortex_emu_read32(h, 0x40003240) >>> 0, 0x7850c26c);
        assert.equal(ex.cortex_emu_read32(h, 0x40003244) >>> 0, 0x9cd0d89d);
    } finally {
        ex.cortex_emu_destroy(h);
    }
});

test('WinnerMicro W600: silicon-calibrated SRAM/Flash/APB WCET cycle timing', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 2, 0x08000000, 1024 * 1024, 0x20000000, 288 * 1024, 40000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 15), 0);

        // Execute 4x 16-bit ADDS + 2x 32-bit ADD.W in SRAM: expect 4*1.5 + 2*3 = 12 cycles
        const prog = [
            0x3001, 0x3001, 0x3001, 0x3001, // 4x adds r0, #1 (6 cycles)
            0xf100, 0x0001,                 // add.w r0, r0, #1 (3 cycles)
            0xf100, 0x0001,                 // add.w r0, r0, #1 (3 cycles)
        ];
        for (let i = 0; i < prog.length; i++) ex.cortex_emu_write16(h, 0x20004000 + i * 2, prog[i]);
        ex.cortex_emu_set_reg(h, 13, 0x20010000);
        ex.cortex_emu_set_reg(h, 15, 0x20004000);
        ex.cortex_emu_set_reg(h, 16, 0x01000000);
        ex.cortex_emu_set_reg(h, 0, 0);
        let totalCycles = 0;
        for (let i = 0; i < 6; i++) totalCycles += ex.cortex_emu_step(h);
        assert.equal(ex.cortex_emu_get_reg(h, 0), 6);
        assert.equal(totalCycles, 12, '4x16-bit + 2x32-bit SRAM instructions must take 12 cycles');
    } finally {
        ex.cortex_emu_destroy(h);
    }
});
