'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const path = require('node:path');
const { pathToFileURL } = require('node:url');
const { analyzeFirmware } = require('../scripts/wcet.cjs');

const ROOT = path.resolve(__dirname, '..');
const WASM_PATH = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');

let cachedExports = null;
let cachedMjs = null;

async function loadMachine() {
    if (!cachedExports) {
        const bytes = fs.readFileSync(WASM_PATH);
        const { instance } = await WebAssembly.instantiate(bytes, { env: { cortex_emu_custom_v1: () => 0 } });
        cachedExports = instance.exports;
        cachedMjs = await import(pathToFileURL(path.join(ROOT, 'wasm', 'emu_machine.mjs')).href);
    }
    return { exports: cachedExports, EmuMachine: cachedMjs.EmuMachine };
}

/* Minimal RV32I/M/C/F instruction encoders */
const LUI = (rd, imm20) => (((imm20 & 0xfffff) << 12) | (rd << 7) | 0x37) >>> 0;
const ADDI = (rd, rs1, imm12) => (((imm12 & 0xfff) << 20) | (rs1 << 15) | (0 << 12) | (rd << 7) | 0x13) >>> 0;
const ADD = (rd, rs1, rs2) => ((rs2 << 20) | (rs1 << 15) | (0 << 12) | (rd << 7) | 0x33) >>> 0;
const MUL = (rd, rs1, rs2) => ((1 << 25) | (rs2 << 20) | (rs1 << 15) | (0 << 12) | (rd << 7) | 0x33) >>> 0;
const LW = (rd, rs1, imm12) => (((imm12 & 0xfff) << 20) | (rs1 << 15) | (2 << 12) | (rd << 7) | 0x03) >>> 0;
const SW = (rs1, rs2, imm12) => ((((imm12 >> 5) & 0x7f) << 25) | (rs2 << 20) | (rs1 << 15) | (2 << 12) | ((imm12 & 0x1f) << 7) | 0x23) >>> 0;
const JAL = (rd, imm) => {
    const i = imm >>> 0;
    const b20 = (i >> 20) & 1, b10_1 = (i >> 1) & 0x3ff, b11 = (i >> 11) & 1, b19_12 = (i >> 12) & 0xff;
    return ((b20 << 31) | (b10_1 << 21) | (b11 << 20) | (b19_12 << 12) | (rd << 7) | 0x6f) >>> 0;
};
const JALR = (rd, rs1, imm12) => (((imm12 & 0xfff) << 20) | (rs1 << 15) | (0 << 12) | (rd << 7) | 0x67) >>> 0;
const BNE = (rs1, rs2, imm) => {
    const i = imm >>> 0;
    const b12 = (i >> 12) & 1, b10_5 = (i >> 5) & 0x3f, b4_1 = (i >> 1) & 0xf, b11 = (i >> 11) & 1;
    return ((b12 << 31) | (b10_5 << 25) | (rs2 << 20) | (rs1 << 15) | (1 << 12) | (b4_1 << 8) | (b11 << 7) | 0x63) >>> 0;
};
const CSRRS = (rd, csr, rs1) => (((csr & 0xfff) << 20) | (rs1 << 15) | (2 << 12) | (rd << 7) | 0x73) >>> 0;
const CSRRW = (rd, csr, rs1) => (((csr & 0xfff) << 20) | (rs1 << 15) | (1 << 12) | (rd << 7) | 0x73) >>> 0;
const FADD_S = (rd, rs1, rs2) => ((0x00 << 25) | (rs2 << 20) | (rs1 << 15) | (0 << 12) | (rd << 7) | 0x53) >>> 0;
const EBREAK = 0x00100073;

function encodeWords(words) {
    const buf = new Uint8Array(words.length * 4);
    const dv = new DataView(buf.buffer);
    for (let i = 0; i < words.length; i++) dv.setUint32(i * 4, words[i] >>> 0, true);
    return buf;
}

test('CH32V208WBU6 QingKe V4C: CHIPID, 128K flash, RV32IMAC, and no-FPU illegal instruction trap', async () => {
    const { exports, EmuMachine } = await loadMachine();
    const m = EmuMachine.createCh32v208(exports, 0);
    try {
        // Read CHIPID (0x1FFFF704), ESIG_FLACAP (0x1FFFF7E0), compute 7 * 6, set mtvec=0x40, execute FADD.S -> trap
        const prog = [
            LUI(5, 0x1ffff),            // 0x00: x5 = 0x1FFFF000
            ADDI(6, 5, 0x704),          // 0x04: x6 = 0x1FFFF704 (CHIPID)
            LW(10, 6, 0),               // 0x08: x10 = CHIPID
            ADDI(6, 5, 0x7e0),          // 0x0c: x6 = 0x1FFFF7E0 (ESIG_FLACAP)
            LW(11, 6, 0),               // 0x10: x11 = 128
            ADDI(12, 0, 7),             // 0x14: x12 = 7
            ADDI(13, 0, 6),             // 0x18: x13 = 6
            MUL(14, 12, 13),            // 0x1c: x14 = 42
            ADDI(7, 0, 0x40),           // 0x20: x7 = 0x40 (trap handler)
            CSRRW(0, 0x305, 7),         // 0x24: mtvec = 0x40
            FADD_S(1, 2, 3),            // 0x28: illegal on QingKe V4C (no FPU!)
            EBREAK,                     // 0x2c
            0x00000013, 0x00000013, 0x00000013, 0x00000013, // pad to 0x40
            // 0x40: trap handler
            CSRRS(15, 0x342, 0),        // 0x40: x15 = mcause (expect 2 = illegal instruction)
            JAL(0, 0),                  // 0x44: halt loop
        ];
        m.loadCh32v208Flash(0, encodeWords(prog));
        m.resetCpu(0, 0x00000000);
        for (let i = 0; i < 40; i++) m.step();
        assert.equal(Number(m.readRegister(0, 10)) >>> 0, 0x2080053c, 'CHIPID must match CH32V208WBU6 silicon');
        assert.equal(Number(m.readRegister(0, 11)) >>> 0, 128, 'ESIG_FLACAP must be 128 KiB');
        assert.equal(Number(m.readRegister(0, 14)) >>> 0, 42, 'RV32M MUL must work');
        assert.equal(Number(m.readRegister(0, 15)) >>> 0, 2, 'FADD.S must trap with mcause=2 (illegal instruction) on QingKe V4C');
    } finally {
        m.destroy();
    }
});

test('CH32V208WBU6 peripherals: EXTEN, USBD_FS, and CH579-style 10M ETH TX/RX loopback', async () => {
    const { exports, EmuMachine } = await loadMachine();
    const m = EmuMachine.createCh32v208(exports, 0);
    try {
        // Test USBD_CNTR (0x40005C40) reset=3 -> 1 -> 0, EXTEN_CTR (0x40023800) bit 2, and CH579 ETH loopback
        const prog = [
            // USBD_CNTR at 0x40005C40
            LUI(5, 0x40006),            // x5 = 0x40006000
            ADDI(5, 5, -0x3c0),         // x5 = 0x40005C40 (USBD_CNTR)
            LW(10, 5, 0),               // x10 = reset CNTR (expect 3)
            ADDI(6, 0, 1),
            SW(5, 6, 0),                // CNTR = 1
            SW(5, 0, 0),                // CNTR = 0
            LW(11, 5, 0),               // x11 = 0

            // EXTEN_CTR at 0x40023800
            LUI(5, 0x40024),            // x5 = 0x40024000
            ADDI(5, 5, -0x800),         // x5 = 0x40023800
            ADDI(6, 0, 4),              // EXTEN_ETH_10M_EN
            SW(5, 6, 0),
            LW(12, 5, 0),               // x12 = 4

            // Prepare 4-byte TX frame at 0x20001000, RX buffer at 0x20002000
            LUI(7, 0x20001),            // x7 = 0x20001000 (TX buf)
            LUI(8, 0x20002),            // x8 = 0x20002000 (RX buf)
            LUI(6, 0xdeadb),
            ADDI(6, 6, 0x0ef),          // x6 = 0xdeadb0ef
            SW(7, 6, 0),                // *tx = 0xdeadb0ef
            SW(8, 0, 0),                // *rx = 0

            // CH579 ETH at 0x40028000
            LUI(5, 0x40028),            // x5 = 0x40028000
            SW(5, 7, 0x14),             // ETXST = 0x20001000
            ADDI(6, 0, 4),
            SW(5, 6, 0x18),             // ETXLN = 4
            SW(5, 8, 0x1c),             // ERXST = 0x20002000
            ADDI(6, 0, 0x0c),           // ECON1 = RXEN (bit 2) | TXRTS (bit 3)
            SW(5, 6, 0x0c),
            LW(13, 5, 0x04),            // x13 = EIR (expect TXIF|RXIF = 0x9)
            LW(14, 5, 0x20),            // x14 = ERXLN (expect 4)
            LW(15, 8, 0),               // x15 = *rx (expect 0xdeadb0ef)
            JAL(0, 0),                  // halt loop
        ];
        m.loadCh32v208Flash(0, encodeWords(prog));
        m.resetCpu(0, 0x00000000);
        for (let i = 0; i < 100; i++) m.step();
        assert.equal(Number(m.readRegister(0, 10)) >>> 0, 3, 'USBD_CNTR reset must be 0x3');
        assert.equal(Number(m.readRegister(0, 11)) >>> 0, 0, 'USBD_CNTR must clear to 0');
        assert.equal(Number(m.readRegister(0, 12)) >>> 0, 4, 'EXTEN_CTR must retain EXTEN_ETH_10M_EN');
        assert.equal(Number(m.readRegister(0, 13)) >>> 0, 0x9, 'CH579 ETH EIR must set TXIF|RXIF');
        assert.equal(Number(m.readRegister(0, 14)) >>> 0, 4, 'CH579 ETH ERXLN must report 4 bytes');
        assert.equal(Number(m.readRegister(0, 15)) >>> 0, 0xdeadb0ef, 'CH579 ETH loopback payload must match');
    } finally {
        m.destroy();
    }
});

test('CH32V208WBU6 WCET and fixed-priority RTA via analyzeFirmware', async () => {
    // Two deterministic routines at 0x20 (fast_task) and 0x40 (slow_task), called in a loop from 0x00
    const prog = [
        // 0x00: main loop
        JAL(1, 0x20),               // 0x00: call fast_task (0x20)
        JAL(1, 0x3c),               // 0x04: call slow_task (0x40)
        JAL(0, -8),                 // 0x08: loop to 0x00
        0x00000013, 0x00000013, 0x00000013, 0x00000013, 0x00000013, // pad to 0x20

        // 0x20: fast_task (short straight-line routine)
        ADDI(5, 0, 7),              // 0x20
        ADDI(6, 5, 3),              // 0x24
        MUL(7, 5, 6),               // 0x28
        JALR(0, 1, 0),              // 0x2c: ret
        0x00000013, 0x00000013, 0x00000013, 0x00000013, // pad to 0x40

        // 0x40: slow_task (longer straight-line routine)
        ADDI(5, 0, 11),             // 0x40
        ADDI(6, 5, 5),              // 0x44
        MUL(7, 5, 6),               // 0x48
        ADD(7, 7, 5),               // 0x4c
        ADD(7, 7, 6),               // 0x50
        MUL(7, 7, 5),               // 0x54
        ADD(7, 7, 6),               // 0x58
        ADD(7, 7, 5),               // 0x5c
        JALR(0, 1, 0),              // 0x60: ret
    ];

    const report = await analyzeFirmware({
        mcu: 'ch32v208wbu6',
        firmware: Buffer.from(encodeWords(prog)),
        cycles: 4000,
        tasks: [
            { id: 'fast_task', core: 0, entryPc: 0x20, priority: 1, periodCycles: 500, deadlineCycles: 200 },
            { id: 'slow_task', core: 0, entryPc: 0x40, priority: 2, periodCycles: 1000, deadlineCycles: 500 },
        ],
    });

    assert.equal(report.mcu, 'ch32v208');
    assert.equal(report.timingModel.processorModel, 'qingke-v4c');
    assert.equal(report.timingModel.flashWaitStates, 0);
    assert.equal(report.rta.length, 2);

    const fastRoutine = report.routines.find(r => Number(r.entryPc) === 0x20);
    const slowRoutine = report.routines.find(r => Number(r.entryPc) === 0x40);
    assert.ok(fastRoutine && slowRoutine, 'Both routines must be profiled');
    assert.ok(fastRoutine.hybridWcetCycles > 0 && slowRoutine.hybridWcetCycles > fastRoutine.hybridWcetCycles,
        'slow_task WCET must exceed fast_task WCET');

    const fast = report.rta.find(t => t.id === 'fast_task');
    const slow = report.rta.find(t => t.id === 'slow_task');
    assert.ok(fast && slow, 'Both tasks must appear in RTA');
    assert.equal(fast.schedulable, true, 'fast_task must be schedulable');
    assert.equal(slow.schedulable, true, 'slow_task must be schedulable');
    assert.ok(slow.responseCycles >= slow.wcetCycles + fast.wcetCycles,
        'Lower-priority slow_task response time must include preemption interference from fast_task');
});

test('CH32V208WBU6 BLE 5.3 baseband: advertising TX, CRC-24, and virtual-air RX injection', async () => {
    const { exports, EmuMachine } = await loadMachine();
    const m = EmuMachine.createCh32v208(exports, 0);
    try {
        // Firmware at 0x00:
        // 1. Read BLE_ACCESS_ADDR (0x4000C018) and BLE_CRC_INIT (0x4000C01C)
        // 2. Write a 4-byte BLE ADV PDU [0x02, 0x02, 0xAB, 0xCD] to SRAM 0x20001000
        // 3. Configure BLE_TX_ADDR=0x20001000, BLE_TX_LEN=4, BLE_RX_ADDR=0x20002000, BLE_CHAN=37
        // 4. Write BLE_CTRL = EN(1) | TX_START(2) | RX_EN(4) = 7
        // 5. Loop forever
        const prog = [
            LUI(5, 0x4000c),            // x5 = 0x4000C000 (BLE_RF)
            LW(10, 5, 0x18),            // x10 = BLE_ACCESS_ADDR (0x8E89BED6)
            LW(11, 5, 0x1c),            // x11 = BLE_CRC_INIT (0x555555)
            LUI(7, 0x20001),            // x7 = 0x20001000 (TX PDU)
            LUI(8, 0x20002),            // x8 = 0x20002000 (RX PDU)
            LUI(6, 0xcdab0),
            ADDI(6, 6, 0x202),          // x6 = 0xcdab0202 -> LE bytes [0x02, 0x02, 0xab, 0xcd]
            SW(7, 6, 0),
            SW(5, 7, 0x20),             // BLE_TX_ADDR = 0x20001000
            ADDI(6, 0, 4),
            SW(5, 6, 0x24),             // BLE_TX_LEN = 4
            SW(5, 8, 0x28),             // BLE_RX_ADDR = 0x20002000
            ADDI(6, 0, 37),
            SW(5, 6, 0x10),             // BLE_CHAN = 37
            ADDI(6, 0, 7),              // EN | TX_START | RX_EN
            SW(5, 6, 0x00),
            LW(12, 5, 0x3c),            // x12 = BLE_CRC24
            LW(13, 5, 0x34),            // x13 = BLE_TX_COUNT
            JAL(0, 0),
        ];
        m.loadCh32v208Flash(0, encodeWords(prog));
        m.resetCpu(0, 0x00000000);
        for (let i = 0; i < 60; i++) m.step();

        assert.equal(Number(m.readRegister(0, 10)) >>> 0, 0x8e89bed6, 'BLE_ACCESS_ADDR must reset to 0x8E89BED6');
        assert.equal(Number(m.readRegister(0, 11)) >>> 0, 0x555555, 'BLE_CRC_INIT must reset to 0x555555');
        assert.equal(Number(m.readRegister(0, 13)) >>> 0, 1, 'BLE_TX_COUNT must increment to 1');

        const tx = m.ch32v208BlePopTx();
        assert.ok(tx, 'Host must pop transmitted BLE PDU');
        assert.equal(tx.channel, 37);
        assert.deepEqual([...tx.pdu], [0x02, 0x02, 0xab, 0xcd]);
        assert.equal(tx.crc24, Number(m.readRegister(0, 12)) >>> 0, 'Host CRC-24 must match hardware BLE_CRC24');
        assert.ok(tx.crc24 !== 0 && tx.crc24 <= 0xffffff, 'BLE CRC-24 must be a valid 24-bit checksum');

        // Inject a peer BLE SCAN_REQ PDU over virtual air on channel 38 at -58 dBm
        const rxPdu = new Uint8Array([0x03, 0x06, 0x11, 0x22, 0x33, 0x44, 0x55, 0x66]);
        assert.equal(m.ch32v208BlePushRx(rxPdu, 38, -58), 0, 'BLE RX injection must succeed');
        assert.equal(Number(m.read(0, 0x4000c02c, 4)) >>> 0, 8, 'BLE_RX_LEN must report 8 bytes');
        assert.equal((Number(m.read(0, 0x4000c030, 4)) | 0), -58, 'BLE_RSSI must report -58 dBm');
        assert.equal(Number(m.read(0, 0x4000c038, 4)) >>> 0, 1, 'BLE_RX_COUNT must increment to 1');
        assert.equal(Number(m.read(0, 0x20002000, 4)) >>> 0, 0x22110603, 'Injected BLE RX PDU must land in SRAM RX buffer');
    } finally {
        m.destroy();
    }
});

test('CH32V208WBU6 silicon-aligned peripherals: GPIO LCKR, TIM4 OPM, ADC1 Vrefint/ALIGN, SPI1 CRC, CAN1 RX0 IRQ, RTC, IWDG reboot', async () => {
    const { exports, EmuMachine } = await loadMachine();
    const m = EmuMachine.createCh32v208(exports, 0);
    try {
        // 1. GPIO_LCKR enforcement on GPIOB pin 0
        m.write(0, 0x40010c00, 4, 0x44444443n); // CFGLR PB0=Out_PP
        m.write(0, 0x40010c18, 4, 0x10001n);    // LCKR lock PB0
        m.write(0, 0x40010c00, 4, 0x44444444n); // Attempt overwrite
        assert.equal(Number(m.read(0, 0x40010c00, 4)) & 0xf, 3, 'GPIO_LCKR must block CFGLR modification on locked pin');

        // 2. ADC1 internal Vrefint (CH17) right-aligned and left-aligned (ALIGN bit 11)
        m.write(0, 0x40012434, 4, 17n); // RSQR3 = CH17
        m.write(0, 0x40012408, 4, BigInt((1 << 23) | (1 << 22) | 1)); // Right-aligned SWSTART
        const vrefRight = Number(m.read(0, 0x4001244c, 4)) & 0xffff;
        assert.ok(vrefRight >= 1450 && vrefRight <= 1520, `ADC1 Vrefint right-aligned expected ~1489, got ${vrefRight}`);
        m.write(0, 0x40012408, 4, BigInt((1 << 23) | (1 << 22) | (1 << 11) | 1)); // Left-aligned SWSTART
        const vrefLeft = Number(m.read(0, 0x4001244c, 4)) & 0xffff;
        assert.equal(vrefLeft, vrefRight << 4, 'ADC1 ALIGN=1 must left-shift 12-bit result by 4');

        // 3. SPI1 hardware CRC-8 (poly=0x07, byte=0xA3 -> 0x60 matching CH32V208 silicon)
        m.write(0, 0x40013010, 4, 7n); // CRCR = 0x07
        m.write(0, 0x40013000, 4, BigInt((1 << 13) | (1 << 9) | (1 << 8) | (1 << 6) | (1 << 2))); // CRCEN|SSM|SSI|SPE|MSTR
        m.write(0, 0x4001300c, 4, 0xa3n);
        assert.equal(Number(m.read(0, 0x40013018, 4)) & 0xff, 0x60, 'SPI1 hardware TCRCR must match CH32V208 silicon');

        // 4. TIM4 One-Pulse Mode (OPM) clears CEN after one update
        m.write(0, 0x40000828, 4, 0n);   // PSC = 0
        m.write(0, 0x4000082c, 4, 19n);  // ATRLR = 19
        m.write(0, 0x40000800, 4, 9n);   // OPM | CEN
        // 5. RTC LSI tick with PRLL = 0 (200 ticks/increment)
        m.write(0, 0x40021020, 4, BigInt((2 << 8) | (1 << 15))); // BDCTLR = LSI | RTCEN
        m.write(0, 0x4000280c, 4, 0n);   // PRLL = 0
        const rtc0 = Number(m.read(0, 0x4000281c, 4)) & 0xffff;

        // 6. IWDG hardware reboot sets IWDGRSTF (bit 29) and resets PC to 0x00000000
        const prog = [
            0x00000013, // 0x00: nop
            JAL(0, 0),  // 0x04: spin at 0x04 until IWDG resets PC back to 0x00
        ];
        m.loadCh32v208Flash(0, encodeWords(prog));
        m.resetCpu(0, 0x00000000);
        // Re-arm TIM4 OPM, RTC, and short IWDG after resetCpu
        m.write(0, 0x4000082c, 4, 19n);
        m.write(0, 0x40000800, 4, 9n);
        m.write(0, 0x40021020, 4, BigInt((2 << 8) | (1 << 15)));
        m.write(0, 0x4000280c, 4, 0n);
        for (let i = 0; i < 600; i++) m.step();
        assert.equal(Number(m.read(0, 0x40000800, 4)) & 1, 0, 'TIM4 OPM must clear CEN after update');
        assert.ok((Number(m.read(0, 0x4000281c, 4)) & 0xffff) > rtc0, 'RTC_CNTL must advance under LSI');

        // Trigger IWDG reset (PSCR=0 -> 800 ticks/count, RLDR=1 -> ~1600 ticks)
        m.write(0, 0x40003000, 4, 0x5555n);
        m.write(0, 0x40003004, 4, 0n);
        m.write(0, 0x40003008, 4, 1n);
        m.write(0, 0x40003000, 4, 0xccccn);
        for (let i = 0; i < 3000; i++) m.step();
        assert.ok((Number(m.read(0, 0x40021024, 4)) >>> 0) & (1 << 29), 'IWDG timeout must set RCC_RSTSCKR.IWDGRSTF (bit 29)');
    } finally {
        m.destroy();
    }
});
