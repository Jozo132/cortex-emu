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

test('Nordic nRF52840: 1 MiB Flash, 256 KiB SRAM, FICR/UICR, GPIO P0/P1, ECB AES-128, SAADC, NVMC, RADIO', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 3, 0x00000000, 1024 * 1024, 0x20000000, 256 * 1024, 64000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 14), 0, 'CORTEX_EMU_DEVICE_NRF52840 must attach to Cortex-M4');

        // 1. FICR & UICR identity
        assert.equal(ex.cortex_emu_read32(h, 0x10000100) >>> 0, 0x52840, 'FICR.INFO.PART must be 0x52840');
        assert.equal(ex.cortex_emu_read32(h, 0x1000010c) >>> 0, 256, 'FICR.INFO.RAM must be 256 KiB');
        assert.equal(ex.cortex_emu_read32(h, 0x10000110) >>> 0, 1024, 'FICR.INFO.FLASH must be 1024 KiB');
        assert.equal(ex.cortex_emu_read32(h, 0x1000120c) >>> 0, 0xfffffffe, 'UICR.NFCPINS must report GPIO mode');

        // 2. CLOCK HFXO start
        ex.cortex_emu_write32(h, 0x40000000, 1);
        assert.equal(ex.cortex_emu_read32(h, 0x40000100) >>> 0, 1, 'EVENTS_HFCLKSTARTED must assert');
        assert.equal(ex.cortex_emu_read32(h, 0x4000040c) >>> 0, 0x10001, 'HFCLKSTAT must report Xtal running');

        // 3. GPIO P0.31 & P1.15
        ex.cortex_emu_write32(h, 0x5000077c, 1); // P0.31 OUT
        ex.cortex_emu_write32(h, 0x50000a3c, 1); // P1.15 OUT
        ex.cortex_emu_write32(h, 0x50000508, 1 << 31);
        ex.cortex_emu_write32(h, 0x50000808, 1 << 15);
        assert.equal((ex.cortex_emu_read32(h, 0x50000510) >>> 31) & 1, 1, 'P0.31 IN must read high');
        assert.equal((ex.cortex_emu_read32(h, 0x50000810) >>> 15) & 1, 1, 'P1.15 IN must read high');

        // 4. ECB hardware AES-128 (NIST FIPS-197 Appendix B)
        const ecbBase = 0x20001000;
        const keyAndPt = [
            0x16157e2b, 0xa6d2ae28, 0x8815f7ab, 0x3c4fcf09,
            0xa8f64332, 0x8d305a88, 0xa2983131, 0x340737e0,
        ];
        for (let i = 0; i < keyAndPt.length; i++) ex.cortex_emu_write32(h, ecbBase + i * 4, keyAndPt[i] >>> 0);
        ex.cortex_emu_write32(h, 0x4000e504, ecbBase);
        ex.cortex_emu_write32(h, 0x4000e000, 1);
        assert.equal(ex.cortex_emu_read32(h, 0x4000e100) >>> 0, 1, 'ECB EVENTS_ENDECB must assert');
        assert.equal(ex.cortex_emu_read32(h, ecbBase + 32) >>> 0, 0x1d842539);
        assert.equal(ex.cortex_emu_read32(h, ecbBase + 36) >>> 0, 0xfb09dc02);
        assert.equal(ex.cortex_emu_read32(h, ecbBase + 40) >>> 0, 0x978511dc);
        assert.equal(ex.cortex_emu_read32(h, ecbBase + 44) >>> 0, 0x320b6a19);

        // 5. NVMC Flash erase & write on page 0x00080000
        ex.cortex_emu_write32(h, 0x4001e504, 2); // EEN
        ex.cortex_emu_write32(h, 0x4001e50c, 0x00080000);
        assert.equal(ex.cortex_emu_read32(h, 0x00080000) >>> 0, 0xffffffff);
        ex.cortex_emu_write32(h, 0x4001e504, 1); // WEN
        ex.cortex_emu_write32(h, 0x00080000, 0x52840ace);
        ex.cortex_emu_write32(h, 0x4001e504, 0); // REN
        assert.equal(ex.cortex_emu_read32(h, 0x00080000) >>> 0, 0x52840ace);

        // 6. RADIO BLE 1 Mbps TXEN -> TXIDLE (10) -> DISABLE (0)
        ex.cortex_emu_write32(h, 0x40001ffc, 1);
        ex.cortex_emu_write32(h, 0x40001510, 3);
        ex.cortex_emu_write32(h, 0x40001000, 1);
        assert.equal(ex.cortex_emu_read32(h, 0x40001550) >>> 0, 10, 'RADIO STATE must enter TXIDLE (10)');
        ex.cortex_emu_write32(h, 0x40001010, 1);
        assert.equal(ex.cortex_emu_read32(h, 0x40001550) >>> 0, 0, 'RADIO STATE must return to DISABLED (0)');
    } finally {
        ex.cortex_emu_destroy(h);
    }
});

test('Nordic nRF52840: silicon-calibrated Cortex-M4F cycle timing (SRAM System bus, Code RAM, Flash ICACHE, SDIV, VSQRT/VDIV)', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 3, 0x00000000, 1024 * 1024, 0x20000000, 256 * 1024, 64000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 14), 0);
        ex.cortex_emu_reset(h);
        // Enable FPU (CPACR CP10/CP11 full access)
        ex.cortex_emu_write32(h, 0xe000ed88, 0x00f00000);

        // Write a tiny Thumb-2 sequence to SRAM (0x20000100, aliased to Code RAM 0x00800100):
        //   add.w r0, r0, #1   (f100 0001)
        //   sdiv  r1, r1, r2   (fb91 f1f2)
        //   vsqrt.f32 s0, s0   (eeb1 0ac0)
        //   vdiv.f32  s0, s0, s1 (ee80 0a20)
        //   bkpt #0            (be00)
        const insns = [0xf100, 0x0001, 0xfb91, 0xf1f2, 0xeeb1, 0x0ac0, 0xee80, 0x0a20, 0xbe00, 0xbf00];
        for (let i = 0; i < insns.length; i += 2) {
            ex.cortex_emu_write32(h, 0x20000100 + i * 2, (insns[i] | (insns[i + 1] << 16)) >>> 0);
        }

        // Run from SRAM (0x20000100, System bus): add.w = 2 cyc, sdiv(123456789/7) = 11 cyc, vsqrt = 14 cyc, vdiv = 14 cyc
        ex.cortex_emu_set_reg(h, 0, 1);
        ex.cortex_emu_set_reg(h, 1, 123456789);
        ex.cortex_emu_set_reg(h, 2, 7);
        ex.cortex_emu_set_reg(h, 15, 0x20000100);
        ex.cortex_emu_set_reg(h, 16, 0x01000000);
        assert.equal(ex.cortex_emu_step(h), 2, 'SRAM 32-bit add.w must take 2 cycles on System bus');
        const sdivCyc = ex.cortex_emu_step(h);
        assert.ok(sdivCyc >= 10 && sdivCyc <= 12, `SDIV(123456789/7) expected 10-12 cycles, got ${sdivCyc}`);
        assert.equal(ex.cortex_emu_step(h), 14, 'VSQRT.F32 must take 14 cycles');
        assert.equal(ex.cortex_emu_step(h), 14, 'VDIV.F32 must take 14 cycles');

        // Run same add.w from Code RAM alias (0x00800100, ICode bus): 0-wait 1 cycle
        ex.cortex_emu_set_reg(h, 15, 0x00800100);
        assert.equal(ex.cortex_emu_step(h), 1, 'Code RAM (0x00800000) 32-bit add.w must take 1 cycle on ICode bus');
    } finally {
        ex.cortex_emu_destroy(h);
    }
});
