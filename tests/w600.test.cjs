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

        ex.cortex_emu_write32(h, 0x40003200, 0x20001340);
        ex.cortex_emu_write32(h, 0x40003204, 0x20001380);
        ex.cortex_emu_write32(h, 0x40003208, (3 << 16) | (1 << 26) | (1 << 20) | 16);
        ex.cortex_emu_write32(h, 0x4000320c, 1);
        for (let i = 0; i < 4; i++)
            assert.equal(ex.cortex_emu_read32(h, 0x20001380 + i * 4) >>> 0, pt[i], 'AES decrypt');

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

        // MD5 uses a little-endian bit length for the same padded "abc".
        ex.cortex_emu_write32(h, 0x20001438, 24);
        ex.cortex_emu_write32(h, 0x2000143c, 0);
        const initial = [0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476];
        initial.forEach((v, i) => ex.cortex_emu_write32(h, 0x40003234 + 4*i, v));
        ex.cortex_emu_write32(h, 0x40003208, (7 << 16) | 64);
        ex.cortex_emu_write32(h, 0x4000320c, 1);
        assert.deepEqual(initial.map((_, i) => ex.cortex_emu_read32(h, 0x40003234 + 4*i) >>> 0),
            [0x98500190, 0xb04fd23c, 0x7d3f96d6, 0x727fe128]);

        // Emulator-only seeded RNG width and state progression.
        ex.cortex_emu_write32(h, 0x40003210, 12345);
        ex.cortex_emu_write32(h, 0x40003208, 3 << 28);
        const first = ex.cortex_emu_read32(h, 0x40003248) >>> 0;
        assert.ok(first > 0xffff);
        assert.notEqual(ex.cortex_emu_read32(h, 0x40003248) >>> 0, first);
        ex.cortex_emu_write32(h, 0x40003208, 2 << 28);
        assert.equal(ex.cortex_emu_read32(h, 0x40003248), first & 0xffff);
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

test('WinnerMicro W600 2.4 GHz Wi-Fi Radio: RF SPI Ch 1/6/11/14, BBP, MEM, 1 us MAC TSF, TX DMA, and virtual-air RX IRQ #6', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 2, 0x08000000, 1024 * 1024, 0x20000000, 288 * 1024, 40000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 15), 0);

        const rfWrite = (val22) => {
            ex.cortex_emu_write32(h, 0x40011408, (val22 << 10) >>> 0);
            ex.cortex_emu_write32(h, 0x40011400, 1);
            for (let i = 0; i < 600 && (ex.cortex_emu_read32(h, 0x40011404) & 0x40000); i++) ex.cortex_emu_step(h);
        };
        const rfRead = (reg) => {
            ex.cortex_emu_write32(h, 0x40011408, ((reg << 27) | 0x04000000) >>> 0);
            ex.cortex_emu_write32(h, 0x40011400, 1);
            for (let i = 0; i < 600 && (ex.cortex_emu_read32(h, 0x40011404) & 0x40000); i++) ex.cortex_emu_step(h);
            return ex.cortex_emu_read32(h, 0x4001140c) >>> 16;
        };

        // 1. RF SPI identity & 2.4 GHz channel tuning (Ch 1, 6, 11, 14)
        ex.cortex_emu_write16(h, 0x20004000, 0xe7fe); // b . loop for stepping
        ex.cortex_emu_set_reg(h, 13, 0x20010000);
        ex.cortex_emu_set_reg(h, 15, 0x20004000);
        ex.cortex_emu_set_reg(h, 16, 0x01000000);

        assert.equal(rfRead(0), 0x0502, 'RF[0] identity must match live silicon');
        for (const [r1, r2] of [[0xa203, 0x3333], [0xa209, 0xdddd], [0xa600, 0x8888], [0xa606, 0x6666]]) {
            rfWrite(0x00020000 | r1);
            rfWrite(0x00040000 | r2);
            assert.equal(rfRead(1), r1);
            assert.equal(rfRead(2), r2);
        }

        // 2. BBP, Wi-Fi MEM, MAC Address & Security Key RAM
        assert.equal(ex.cortex_emu_read32(h, 0x40000a00) >>> 0, 0x58505000);
        assert.equal(ex.cortex_emu_read32(h, 0x40000b00) >>> 0, 0x00040200);
        ex.cortex_emu_write32(h, 0x40000800, 0x20028000);
        ex.cortex_emu_write32(h, 0x40001414, 0x11223344);
        ex.cortex_emu_write32(h, 0x40001800, 0xdeadbeef);
        assert.equal(ex.cortex_emu_read32(h, 0x40000800) >>> 0, 0x20028000);
        assert.equal(ex.cortex_emu_read32(h, 0x40001414) >>> 0, 0x11223344);
        assert.equal(ex.cortex_emu_read32(h, 0x40001800) >>> 0, 0xdeadbeef);

        // 3. 1 us 64-bit MAC TSF counter
        ex.cortex_emu_write32(h, 0x400014b0, 7);
        ex.cortex_emu_write32(h, 0x40001498, 0);
        for (let i = 0; i < 100; i++) ex.cortex_emu_step(h);
        assert.ok((ex.cortex_emu_read32(h, 0x40001498) >>> 0) >= 10, 'MAC TSF must advance at 1 MHz');

        // 4. 802.11 TX DMA descriptor completion
        ex.cortex_emu_write32(h, 0x20028000, 0x80000000);
        ex.cortex_emu_write32(h, 0x40001ed4, 0x20028000);
        ex.cortex_emu_write32(h, 0x40001ed0, 1);
        ex.cortex_emu_write32(h, 0x40001ed8, 1);
        assert.equal(ex.cortex_emu_read32(h, 0x20028000) >>> 0, 0x0000f000, 'TX DMA must clear HW_OWN and write status 0xf000');

        // 5. Virtual-air 802.11 RX injection & SEC_RX_IRQn (#6)
        ex.cortex_emu_write32(h, 0x20029000, 0x80000000);
        ex.cortex_emu_write32(h, 0x40001eec, 0x20029000);
        ex.cortex_emu_write32(h, 0x40001468, 0x00500001);
        ex.cortex_emu_write32(h, 0x40001f00, 64); // inject 64-byte frame
        assert.equal(ex.cortex_emu_read32(h, 0x20029000) >>> 0, 64, 'RX DMA must clear HW_OWN and record injected frame length');
        assert.equal((ex.cortex_emu_read32(h, 0xe000e200) >>> 6) & 1, 1, 'SEC_RX_IRQn (#6) must pend on virtual-air RX');
    } finally {
        ex.cortex_emu_destroy(h);
    }
});

test('W600 RSA Montgomery commands, shared QSPI data and IRQ 38', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 2, 0x08000000, 1048576, 0x20000000, 288 * 1024, 40000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 15), 0);
        const read = addr => ex.cortex_emu_read32(h, addr) >>> 0;
        const write = (addr, x) => ex.cortex_emu_write32(h, addr, x);
        const A = 0x40002200, B = A + 256, M = B + 256, D = M + 256, C = D + 256;
        for (const n of [4, 8, 16, 32, 64]) {
            const R = 1n << BigInt(32 * n);
            function put(addr, x) {
                for (let i = 0; i < n; i++, x >>= 32n) write(addr + 4*i, Number(x & 0xffffffffn));
            }
            function run(cmd, addr, expected) {
                assert.equal(read(0xe000e204) & 64, 0);
                write(C, cmd);
                assert.equal(read(C), (cmd & 12) | 1);
                assert.equal(read(0xe000e204) & 64, 64);
                for (let i = 0; i < n; i++, expected >>= 32n)
                    assert.equal(read(addr + 4*i), Number(expected & 0xffffffffn), 'word ' + i);
                write(C, 0);
                write(0xe000e284, 64);
                assert.equal(read(C), 0);
            }
            write(C + 8, n);
            write(C + 4, 1);
            put(M, R - 1n);
            put(A, 3n);
            put(B, 5n);
            run(0x24, D, 15n);
            run(0x20, A, 225n);
            run(0x2c, D, 50625n);
            run(0x28, A, 253125n);

            // With M = R - 59, Montgomery one is 59.
            write(C + 4, 2693454067);
            put(M, R - 59n);
            put(A, R - 62n);
            put(B, 59n);
            run(0x24, D, R - 62n);
            put(A, R - 118n);
            run(0x2c, D, 59n);
        }
    } finally {
        ex.cortex_emu_destroy(h);
    }
});

test('W600 BBP live head, frozen I/Q aperture and DMA0 source addressing', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    const read = addr => ex.cortex_emu_read32(h, addr) >>> 0;
    const write = (addr, value) => ex.cortex_emu_write32(h, addr, value);
    const ctrl = 0x40000b08, window = 0x4001c000, dest = 0x20010000;
    function dma(source, increment) {
        write(0x40000410, source);
        write(0x40000414, dest);
        write(0x4000042c, increment ? 0x1000ca : 0x1000c8);
        write(0x40000424, 1);
        assert.equal(read(0x40000424) & 1, 0);
        assert.equal(read(0x40000404) & 3, 3);
        write(0x40000404, 3);
        return Array.from({length: 1024}, (_, i) => read(dest + 4*i));
    }
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 2, 0x08000000, 1048576, 0x20000000, 288*1024, 80000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 15), 0);
        write(0x40000710, 0x80020212);
        write(0x20008000, 0x12345678);
        write(ctrl, 0x01ffe000);
        let previous;
        for (const inc of [false, true]) {
            write(ctrl, 0x11ffe000);
            const early = dma(window, inc);
            const tail = early[1023];
            assert.equal(early.findLastIndex(x => x !== tail) + 1, inc ? 270 : 272);
            assert.equal(new Set(dma(window, true)).size, 1);
            assert.equal(read(window), tail);
            write(ctrl, 0x15ffe000);
            const frozen = dma(window, true);
            assert.equal(frozen[1023], tail);
            assert.ok(frozen.every(v => v < 0x100000));
            assert.ok(new Set(frozen).size > 1000);
            assert.notDeepEqual(frozen, previous);
            assert.deepEqual(dma(window, true), frozen);
            assert.ok(dma(window, false).every(v => v === frozen[0]));
            assert.ok(dma(window + 4092, false).every(v => v === tail));
            assert.equal(dma(0x20008000, true)[0], 0x12345678);
            previous = frozen;
        }
        // Advance the same head by executing code, independently of DMA.
        ex.cortex_emu_write16(h, 0x20004000, 0xe7fe);
        ex.cortex_emu_set_reg(h, 15, 0x20004000);
        ex.cortex_emu_set_reg(h, 16, 0x01000000);
        write(ctrl, 0x11ffe000);
        const first = read(window);
        for (let i=0; i<16; i++) ex.cortex_emu_step(h);
        assert.notEqual(read(window), first);
        write(ctrl, 0x15ffe000);
        assert.equal(read(window), first);
        assert.equal(read(window+4092), previous[1023], 'old tail survives partial capture');
        write(ctrl, 0x11ffe000);
        for (let i=0; i<2048; i++) ex.cortex_emu_step(h);
        const held = read(window);
        write(ctrl, 0x15ffe000);
        assert.equal(read(window + 4092), held);
        for (let bit=13;bit<=24;bit++) {
            write(ctrl,0x11ffe000 ^ (1<<bit));
            const live=dma(window,false);
            assert.equal(live.findLastIndex(x=>x!==live[1023])+1,272);
            write(ctrl,0x15ffe000 ^ (1<<bit));
            assert.equal(read(window+4092),live[1023]);
        }
        // A fixed-source read samples the moving head in groups of four.
        for (const [div, first, stride, plateau] of [
            [1,9,15,272], [2,5,12,340], [3,4,11,372], [4,3,10,408],
            [5,3,10,408], [6,3,10,408], [7,3,9,454]
        ]) {
            write(0x40000710, 0x80020002 | (div<<4) | (div<<9));
            for (const special of [0, 0x80000000]) {
                write(0x400014e0, special);
                write(ctrl, 0x11ffe000 | special);
                const live = dma(window, false);
                write(ctrl, 0x15ffe000 | special);
                assert.equal(live.findLastIndex(x => x !== live[1023]) + 1, plateau);
                for (let i=0; i<1024; i++) {
                    const pos = Math.min(1023, first + stride*Math.floor(i/4) + 2*(i%4));
                    assert.equal(live[i], read(window+4*pos));
                }
            }
        }
    } finally {
        ex.cortex_emu_destroy(h);
    }
});

test('W600 wrapped DMA: SRAM, bounded reload and paired BBP rearm', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    const r = a => ex.cortex_emu_read32(h, a) >>> 0;
    const w = (a,v) => ex.cortex_emu_write32(h, a, v);
    const src = 0x20001000, dst = 0x20002000, dma = 0x40000400;
    const ctrl = 0x40000b08, on = 0x11ffe000, hold = 0x15ffe000, iq = 0x4001c000;
    function wait() {
        for (let i=0; i<100000 && ((r(dma+36)|r(dma+84))&1); i++) ex.cortex_emu_step(h);
        assert.equal((r(dma+36)|r(dma+84))&1, 0);
    }
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 2, 0x08000000, 1048576, 0x20000000, 288*1024, 80000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 15), 0);
        w(0x40000710, 0x80020212);
        ex.cortex_emu_write16(h, 0x20004000, 0xe7fe);
        ex.cortex_emu_set_reg(h, 15, 0x20004000);
        ex.cortex_emu_set_reg(h, 16, 0x01000000);
        for (let i=0; i<64; i++) w(src+4*i, 256+i);
        w(dst+64, 0xdeadbeef);
        w(dma+16,src); w(dma+20,dst);
        w(dma+24,src); w(dma+28,dst);
        w(dma+32,(64<<16)|32);
        for (const flags of [0x5a,0x5e]) {
            w(dma+44,0x10000|flags); w(dma+36,1); wait();
            assert.equal(r(dma+48),256);
            assert.equal(r(dma+56),dst);
            for (let i=0;i<16;i++) assert.equal(r(dst+4*i),256+(flags===0x5a?48+i:i%8));
            assert.equal(r(dst+64),0xdeadbeef);
        }
        w(dma+44,0x1005f); w(dma+36,1);
        for (let i=0;i<1024;i++) ex.cortex_emu_step(h);
        assert.ok(r(dma+48)>256);
        assert.equal(r(dma+36),1);
        w(dma+36,2);
        const stopped=r(dma+48);
        for (let i=0;i<32;i++) ex.cortex_emu_step(h);
        assert.equal(r(dma+48),stopped);
        assert.equal(r(dma+36),0);
        w(dma+16,iq); w(dma+32,2048<<16);
        w(dma+64,src); w(dma+68,ctrl); w(dma+72,src);
        // Two HOLD writes at the end expose frozen word zero on the last read.
        for(let i=0;i<64;i++) w(src+4*i,i>=62?hold:on);
        w(dma+80,256); w(dma+44,0x200058); w(dma+92,0x200046);
        w(ctrl,on); w(dma+36,1); w(dma+84,1); wait();
        assert.equal(r(ctrl),hold);
        assert.equal(r(dst+511*4),r(iq));
        for (const [readBurst,writeBurst,period,pulse] of [
            [0,0,64,false],[0,0,64,true],[0,0,128,true],[128,128,64,true],[0,128,128,true]
        ]) {
            for(let i=0;i<period;i++) w(src+4*i,pulse&&i===0?hold:on);
            w(dma+80,4*period);
            w(dma+44,0x200058|readBurst);
            const bytes = readBurst===writeBurst?8192:32768;
            w(dma+92,(bytes<<8)|0x46|writeBurst);
            w(ctrl,hold); w(ctrl,on);
            w(dma+36,1); w(dma+84,1); wait();
            assert.equal(r(dma+48),8192);
            assert.equal(r(dma+96),bytes);
            assert.equal(r(dma+56),dst);
            assert.equal(r(ctrl),on);
            w(ctrl,hold);
            const data=Array.from({length:512},(_,i)=>r(dst+i*4));
            if(!pulse) {
                assert.ok(data.every(x=>x===r(iq+4092)));
            } else if(readBurst) {
                for(let i=0;i<60;i++)
                    assert.equal(data[452+i],r(iq+4*(7+30*(i>>2)+2*(i%4))));
            } else if(writeBurst) {
                assert.ok(new Set(data).size>500);
                assert.equal(data[481],r(iq+4*7));
            } else {
                const offset=512-period+2;
                for(let i=0;i<period-2;i++)
                    assert.equal(data[offset+i],r(iq+4*Math.min(1023,1+13*i)));
            }
        }
    } finally {
        ex.cortex_emu_destroy(h);
    }
});

test('W600 UART host input is visible through the polled RX window', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 2, 0x08000000, 1048576, 0x20000000, 288*1024, 80000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 15), 0);
        const base = 0x40010800;
        const count = () => (ex.cortex_emu_read32(h, base+28) >> 6) & 31;
        for (let i=0;i<32;i++) ex.cortex_emu_uart_receive(h,0,i);
        assert.equal(count(),31);
        for (let i=0;i<31;i++) assert.equal(ex.cortex_emu_read32(h,base+48),i);
        assert.equal(count(),0);
        ex.cortex_emu_uart_receive(h,0,0xff);
        ex.cortex_emu_uart_receive(h,0,0xaa);
        assert.equal(ex.cortex_emu_read32(h,base+48),255);
        ex.cortex_emu_write32(h,base+12,2);
        assert.equal(count(),0);
    } finally {
        ex.cortex_emu_destroy(h);
    }
});
