'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');

const wasmPath = path.join(__dirname, '..', 'wasm', 'dist', 'cortex_emu.wasm');
const obsPath = path.join(__dirname, 'hardware', 'rp2350a-peripherals-observations.json');

async function createRp2350() {
    const wasm = fs.readFileSync(wasmPath);
    const env = new Proxy({}, { get: () => () => 0 });
    const { instance } = await WebAssembly.instantiate(wasm, { env });
    const ex = instance.exports;
    if (ex.initialize) ex.initialize();
    const h = ex.cortex_emu_create();
    assert.equal(ex.cortex_emu_configure_rp2350(h, 256 * 1024), 0);
    // Load minimal vector table so reset enters Thumb code at 0x10000010 (WFI loop)
    ex.cortex_emu_load_flash(h, 0, 0x20080000);
    ex.cortex_emu_load_flash(h, 4, 0x10000011);
    ex.cortex_emu_load_flash(h, 16, 0xbf00bf00); // nop; nop
    ex.cortex_emu_load_flash(h, 20, 0xe7fcbf00); // nop; b .-4
    ex.cortex_emu_reset(h);
    return { ex, h };
}

test('RP2350A silicon-calibrated peripherals: SHA256, TRNG, PWM, UART, SPI, I2C, ADC, HSTX, CLOCKS GPOUT0', async () => {
    const obs = JSON.parse(fs.readFileSync(obsPath, 'utf8'));
    const { ex, h } = await createRp2350();
    try {
        const rd = (a) => ex.cortex_emu_read32(h, a) >>> 0;
        const wr = (a, v) => ex.cortex_emu_write32(h, a, v >>> 0);
        const step = (n) => { for (let i = 0; i < n; i++) ex.cortex_emu_step(h); };

        // SYSINFO.CHIP_ID
        assert.equal(rd(0x40000000), Number(obs.chipId));

        // Release resets for ADC(0), HSTX(3), I2C0(4), PWM(16), SHA256(17), SPI0(18), TRNG(25), UART0(26)
        const rstMask = (1 << 0) | (1 << 3) | (1 << 4) | (1 << 16) | (1 << 17) | (1 << 18) | (1 << 25) | (1 << 26);
        wr(0x40020000, rd(0x40020000) & ~rstMask);
        assert.equal(rd(0x40020008) & rstMask, rstMask);

        // 1. SHA256 NIST "abc" test vector
        const abcBlock = [0x80636261, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0x18000000];
        wr(0x400f8000, (1 << 0) | (1 << 12)); // START | BSWAP
        for (const w of abcBlock) {
            assert.ok((rd(0x400f8000) & 2) !== 0, 'WDATA_RDY');
            wr(0x400f8004, w);
        }
        assert.equal(rd(0x400f8000) & 4, 0, 'SUM_VALID not ready immediately');
        step(60);
        assert.ok((rd(0x400f8000) & 4) !== 0, 'SUM_VALID set after ~57 cycles');
        assert.equal(rd(0x400f8008), Number(obs.peripheralObservations.sha256AbcSum0));
        assert.equal(rd(0x400f8024), Number(obs.peripheralObservations.sha256AbcSum7));

        // 2. TRNG
        wr(0x400f0140, 1); // SW_RESET
        wr(0x400f0130, 17); // SAMPLE_CNT1
        wr(0x400f012c, 1); // RND_SOURCE_ENABLE
        assert.equal(rd(0x400f0110), 0);
        step(3400);
        assert.equal(rd(0x400f0110), 1, 'TRNG_VALID set');
        const ehr0 = rd(0x400f0114);
        const ehr5 = rd(0x400f0128);
        assert.ok(ehr0 !== 0 || ehr5 !== 0);
        assert.equal(rd(0x400f0110), obs.peripheralObservations.trngValidAfterEhr5Read, 'TRNG_VALID clears on EHR_DATA5 read');
        wr(0x400f012c, 0);

        // 3. PWM Slice 0 (TOP=999, DIV=1.0, DIV=1.5, PH_CORRECT) + GPIO0 AF4
        wr(0x40028004, 4); // GPIO0 -> F4 (PWM0 A)
        wr(0x40038004, 0x56);
        wr(0x400a8004, 0x10); // DIV=1.0
        wr(0x400a8010, 999);  // TOP=999
        wr(0x400a800c, 500);  // CC_A=500
        wr(0x400a80f4, 1);    // clear INTR
        wr(0x400a8000, 1);    // EN
        step(20);
        assert.ok(rd(0x400a8008) < 500);
        assert.equal((rd(0x40028000) >> 9) & 1, 1, 'PWM0 A high when CTR < 500');
        while (rd(0x400a8008) < 550) step(1);
        assert.equal((rd(0x40028000) >> 9) & 1, 0, 'PWM0 A low when CTR >= 500');
        while (!(rd(0x400a80f4) & 1)) step(1);
        assert.equal(rd(0x400a80f4) & 1, 1, 'PWM0 wrap INTR set');
        wr(0x400a8000, 0);

        // 4. UART0 (PL011) loopback
        wr(0x40070024, 1);    // IBRD=1
        wr(0x40070028, 0);    // FBRD=0
        wr(0x4007002c, 0x70); // 8N1 | FEN
        wr(0x40070030, (1 << 0) | (1 << 7) | (1 << 8) | (1 << 9)); // UARTEN | LBE | TXE | RXE
        wr(0x40070000, Number(obs.peripheralObservations.uart0LoopbackByte));
        step(200);
        assert.equal(rd(0x40070018) & (1 << 4), 0, 'UART0 RXFE clear');
        assert.equal(rd(0x40070000) & 0xff, Number(obs.peripheralObservations.uart0LoopbackByte));

        // 5. SPI0 (PL022) loopback
        wr(0x40080010, 2); // CPSR=2
        wr(0x40080000, 7); // 8-bit, SCR=0
        wr(0x40080004, 3); // LBM | SSE
        wr(0x40080008, Number(obs.peripheralObservations.spi0LoopbackByte));
        step(30);
        assert.ok((rd(0x4008000c) & (1 << 2)) !== 0, 'SPI0 RNE set');
        assert.equal(rd(0x40080008) & 0xff, Number(obs.peripheralObservations.spi0LoopbackByte));

        // 6. I2C0 (DW_apb_i2c) status and TX_ABRT
        wr(0x4009006c, 0);
        wr(0x40090000, 0x63); // MASTER | SS | RESTART | SLAVE_DISABLE
        wr(0x40090004, 0x55);
        wr(0x40090014, 20);
        wr(0x40090018, 20);
        wr(0x4009006c, 1);
        assert.equal(rd(0x40090070), Number(obs.peripheralObservations.i2c0EnabledStatus));
        wr(0x40090010, 0x200 | 0x42); // STOP | data
        step(400);
        assert.ok((rd(0x40090034) & (1 << 6)) !== 0, 'I2C0 TX_ABRT on open bus');
        assert.ok((rd(0x40090080) & 1) !== 0, 'I2C0 ABRT_7B_ADDR_NOACK');

        // 7. ADC single conversion (AIN0 and AIN4 temp sensor)
        wr(0x400a0000, 3); // EN | TS_EN
        assert.ok((rd(0x400a0000) & (1 << 8)) !== 0, 'ADC READY');
        wr(0x400a0000, 3 | (4 << 12) | (1 << 2)); // START_ONCE AIN4
        assert.equal(rd(0x400a0000) & (1 << 8), 0, 'ADC busy during 96-cycle conversion');
        step(100);
        assert.ok((rd(0x400a0000) & (1 << 8)) !== 0, 'ADC READY after 96 cycles');
        assert.equal(rd(0x400a0004), obs.peripheralObservations.adcAin4Temp);

        // 8. HSTX CTRL + FIFO
        wr(0x400c0000, (1 << 28) | (16 << 16) | (2 << 8));
        assert.equal(rd(0x50600000), Number(obs.peripheralObservations.hstxStatEmpty));
        wr(0x50600004, 0x12345678);
        wr(0x50600004, 0x9abcdef0);
        assert.equal(rd(0x50600000), Number(obs.peripheralObservations.hstxStatLevel2));
        wr(0x400c0000, rd(0x400c0000) | 1); // EN
        step(40);
        assert.ok((rd(0x50600000) & (1 << 9)) !== 0, 'HSTX FIFO drained to EMPTY');

        // 9. CLOCKS GPOUT0
        wr(0x40010004, 1200 << 16);
        wr(0x40010000, (1 << 11) | (5 << 5));
        assert.equal(rd(0x40010004), 1200 << 16);
        assert.equal(rd(0x40010000), (1 << 11) | (5 << 5));

        // 10. TrustZone SAU registers (8 regions) + SIO INTERP0
        assert.equal(rd(0xe000edd4), 8, 'SAU_TYPE reports 8 regions');
        wr(0xe000edd8, 0);
        wr(0xe000eddc, 0x20020000);
        wr(0xe000ede0, 0x20020fe1);
        wr(0xe000edd0, 1);
        assert.equal(rd(0xe000edd0), 1);
        assert.equal(rd(0xe000eddc), 0x20020000);
        assert.equal(rd(0xe000ede0), 0x20020fe1);
        wr(0xe000edd0, 0);

        wr(0xd00000ac, (31 << 10)); // INTERP0 CTRL_LANE0
        wr(0xd0000080, 100);        // ACCUM0
        wr(0xd0000088, 23);         // BASE0
        assert.equal(rd(0xd00000a0), 123, 'SIO INTERP0 PEEK_LANE0 == 123');
    } finally {
        ex.cortex_emu_destroy(h);
    }
});
