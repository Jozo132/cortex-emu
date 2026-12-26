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
