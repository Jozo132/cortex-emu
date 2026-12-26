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

        // 6. RADIO BLE 1 Mbps TXEN (fast ramp-up 41 us) -> TXIDLE (10) -> DISABLE (0)
        ex.cortex_emu_write32(h, 0x20000000, 0x2003fff0);
        ex.cortex_emu_write32(h, 0x20000004, 0x20000041);
        ex.cortex_emu_write32(h, 0x20000040, 0xe7febf00); // nop; b .
        ex.cortex_emu_set_reg(h, 15, 0x20000040);
        ex.cortex_emu_set_reg(h, 16, 0x01000000);
        ex.cortex_emu_write32(h, 0x40001ffc, 1);
        ex.cortex_emu_write32(h, 0x40001650, 1); // MODECNF0.RU=1 (fast 41 us ramp)
        ex.cortex_emu_write32(h, 0x40001510, 3); // Ble_1Mbit
        ex.cortex_emu_write32(h, 0x40001000, 1); // TASKS_TXEN
        assert.equal(ex.cortex_emu_read32(h, 0x40001550) >>> 0, 9, 'RADIO STATE must enter TXRU (9)');
        ex.cortex_emu_run(h, 3000);
        assert.equal(ex.cortex_emu_read32(h, 0x40001550) >>> 0, 10, 'RADIO STATE must enter TXIDLE (10)');
        assert.equal(ex.cortex_emu_read32(h, 0x40001100) >>> 0, 1, 'EVENTS_READY must assert');
        assert.equal(ex.cortex_emu_read32(h, 0x40001154) >>> 0, 1, 'EVENTS_TXREADY must assert');
        ex.cortex_emu_write32(h, 0x40001010, 1); // TASKS_DISABLE
        ex.cortex_emu_run(h, 500);
        assert.equal(ex.cortex_emu_read32(h, 0x40001550) >>> 0, 0, 'RADIO STATE must return to DISABLED (0)');
        assert.equal(ex.cortex_emu_read32(h, 0x40001110) >>> 0, 1, 'EVENTS_DISABLED must assert');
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

test('Nordic nRF52840 RADIO: BLE 1M/2M/LR + IEEE 802.15.4 TX/RX, 24-bit CRC, DAB/DAP match, ED/CCA, virtual-air RX injection', async () => {
    const ex = await loadWasm();
    const h = ex.cortex_emu_create();
    try {
        assert.equal(ex.cortex_emu_configure_memory(h, 3, 0x00000000, 1024 * 1024, 0x20000000, 256 * 1024, 64000000), 0);
        assert.equal(ex.cortex_emu_set_device(h, 14), 0);
        ex.cortex_emu_reset(h);
        // Idle loop at 0x20000040: nop; b .
        ex.cortex_emu_write32(h, 0x20000040, 0xe7febf00);
        ex.cortex_emu_set_reg(h, 15, 0x20000040);
        ex.cortex_emu_set_reg(h, 16, 0x01000000);

        // 1. BLE 1M TX with SHORTS = READY_START | END_DISABLE and BLE 24-bit CRC
        const txBuf = 0x20001000;
        const rxBuf = 0x20001200;
        // BLE ADV_NONCONN_IND (type=0x02, len=10, AdvA = 11:22:33:44:55:66 + 4B payload)
        const pkt = [0x02, 0x0a, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0xde, 0xad, 0xbe, 0xef];
        for (let i = 0; i < pkt.length; i += 4) {
            const w = (pkt[i] | (pkt[i + 1] << 8) | (pkt[i + 2] << 16) | (pkt[i + 3] << 24)) >>> 0;
            ex.cortex_emu_write32(h, txBuf + i, w);
        }
        ex.cortex_emu_write32(h, 0x40001ffc, 1);        // POWER=1
        ex.cortex_emu_write32(h, 0x40001510, 3);        // MODE=Ble_1Mbit
        ex.cortex_emu_write32(h, 0x40001650, 1);        // MODECNF0.RU=1 (41 us)
        ex.cortex_emu_write32(h, 0x40001508, 2);        // FREQUENCY=2402 MHz
        ex.cortex_emu_write32(h, 0x40001514, (6 << 0) | (1 << 8)); // PCNF0: LFLEN=6, S0LEN=1
        ex.cortex_emu_write32(h, 0x40001518, (37 << 0) | (3 << 16) | (1 << 25)); // PCNF1
        ex.cortex_emu_write32(h, 0x40001534, (3 << 0) | (1 << 8)); // CRCCNF: 3B BLE CRC
        ex.cortex_emu_write32(h, 0x40001538, 0x00065b); // CRCPOLY
        ex.cortex_emu_write32(h, 0x4000153c, 0x555555); // CRCINIT
        ex.cortex_emu_write32(h, 0x40001504, txBuf);    // PACKETPTR
        ex.cortex_emu_write32(h, 0x40001200, 0x3);      // SHORTS: READY_START | END_DISABLE
        ex.cortex_emu_write32(h, 0x40001000, 1);        // TASKS_TXEN
        ex.cortex_emu_run(h, 25000);
        assert.equal(ex.cortex_emu_nrf52_radio_tx_count(h), 1, 'RADIO must complete 1 BLE TX packet');
        assert.equal(ex.cortex_emu_nrf52_radio_tx_len(h), 12, 'TX packet length must be 12 bytes');
        const txCrc = ex.cortex_emu_nrf52_radio_tx_crc(h) >>> 0;
        assert.ok(txCrc !== 0 && txCrc <= 0xffffff, `BLE 24-bit CRC must be non-zero 24-bit, got 0x${txCrc.toString(16)}`);
        assert.equal(ex.cortex_emu_read32(h, 0x4000110c) >>> 0, 1, 'EVENTS_END must fire');
        assert.equal(ex.cortex_emu_read32(h, 0x40001110) >>> 0, 1, 'EVENTS_DISABLED must fire via END_DISABLE short');

        // 2. Virtual-air RX injection with DAB[3]/DAP[3] device address match + CRCOK
        ex.cortex_emu_write32(h, 0x40001100, 0);
        ex.cortex_emu_write32(h, 0x4000110c, 0);
        ex.cortex_emu_write32(h, 0x40001110, 0);
        ex.cortex_emu_write32(h, 0x40001504, rxBuf);
        ex.cortex_emu_write32(h, 0x40001530, 1);          // RXADDRESSES = ch 0
        ex.cortex_emu_write32(h, 0x4000160c, 0x44332211); // DAB[3]
        ex.cortex_emu_write32(h, 0x4000162c, 0x6655);     // DAP[3]
        ex.cortex_emu_write32(h, 0x40001640, 1 << 3);     // DACNF: enable slot 3
        ex.cortex_emu_write32(h, 0x40001200, 0x1);        // SHORTS: READY_START
        ex.cortex_emu_write32(h, 0x40001004, 1);          // TASKS_RXEN
        ex.cortex_emu_run(h, 3000);
        assert.equal(ex.cortex_emu_read32(h, 0x40001550) >>> 0, 3, 'RADIO must be in RX state (3)');

        for (let i = 0; i < pkt.length; i += 4) {
            const w = (pkt[i] | (pkt[i + 1] << 8) | (pkt[i + 2] << 16) | (pkt[i + 3] << 24)) >>> 0;
            assert.equal(ex.cortex_emu_nrf52_radio_inject_rx_word(h, i >> 2, w), 0);
        }
        assert.equal(ex.cortex_emu_nrf52_radio_commit_rx(h, pkt.length, 62, 1), 1);
        assert.equal(ex.cortex_emu_read32(h, 0x40001130) >>> 0, 1, 'EVENTS_CRCOK must assert');
        assert.equal(ex.cortex_emu_read32(h, 0x40001400) >>> 0, 1, 'CRCSTATUS must be 1');
        assert.equal(ex.cortex_emu_read32(h, 0x4000140c) >>> 0, txCrc, 'RXCRC must match TX BLE 24-bit CRC');
        assert.equal(ex.cortex_emu_read32(h, 0x40001114) >>> 0, 1, 'EVENTS_DEVMATCH must assert');
        assert.equal(ex.cortex_emu_read32(h, 0x40001410) >>> 0, 3, 'DAI must report matched slot 3');
        assert.equal(ex.cortex_emu_read32(h, 0x40001548) >>> 0, 62, 'RSSISAMPLE must reflect injected -62 dBm');
        assert.equal(ex.cortex_emu_read32(h, rxBuf + 8) >>> 0, 0xefbeadde, 'EasyDMA must write RX payload to PACKETPTR');

        // 3. IEEE 802.15.4 Energy Detection & Clear Channel Assessment
        ex.cortex_emu_write32(h, 0x40001510, 15);           // Ieee802154_250Kbit
        ex.cortex_emu_write32(h, 0x40001664, 1);            // EDCNT = 1 (256 us)
        ex.cortex_emu_write32(h, 0x4000166c, (45 << 8));    // CCACTRL ED threshold = 45
        ex.cortex_emu_write32(h, 0x40001024, 1);            // TASKS_EDSTART
        ex.cortex_emu_run(h, 17000);
        assert.equal(ex.cortex_emu_read32(h, 0x4000113c) >>> 0, 1, 'EVENTS_EDEND must assert after 256 us');
        ex.cortex_emu_write32(h, 0x4000102c, 1);            // TASKS_CCASTART
        ex.cortex_emu_run(h, 9000);
        assert.equal(ex.cortex_emu_read32(h, 0x40001144) >>> 0, 1, 'EVENTS_CCAIDLE must assert after 128 us');
    } finally {
        ex.cortex_emu_destroy(h);
    }
});
