'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { execFileSync } = require('node:child_process');
const { pathToFileURL } = require('node:url');

const ROOT = path.resolve(__dirname, '..');
const WASM_PATH = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');
const { createMachineDecoder, discoverQingkeVectors, solveHybridFunctionWcet } = require('../scripts/wcet-engine.cjs');
const { getTimingModel, verifyWcetReport } = require('../scripts/wcet.cjs');

let cachedExports = null;
let cachedModule = null;

async function getWasm() {
    if (!cachedExports) {
        const buf = fs.readFileSync(WASM_PATH);
        const { instance } = await WebAssembly.instantiate(buf, { env: { cortex_emu_custom_v1: () => 0 } });
        cachedExports = instance.exports;
    }
    if (!cachedModule) {
        cachedModule = await import(pathToFileURL(path.join(ROOT, 'wasm', 'emu_machine.mjs')).href);
    }
    return { ex: cachedExports, EmuMachine: cachedModule.EmuMachine, EmuWcetProfiler: cachedModule.EmuWcetProfiler };
}

const { CLANG, LLD } = require('./wch-llvm.cjs');

function compileCh32v307Elf(cSource, asmStartup) {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'ch32v307-'));
    try {
        const ldPath = path.join(tmp, 'ch32v307.ld');
        const sPath = path.join(tmp, 'start.S');
        const cPath = path.join(tmp, 'main.c');
        const sObj = path.join(tmp, 'start.o');
        const cObj = path.join(tmp, 'main.o');
        const elfPath = path.join(tmp, 'fw.elf');
        fs.writeFileSync(ldPath, `ENTRY(_start)
MEMORY {
  FLASH (rx)  : ORIGIN = 0x00000000, LENGTH = 256K
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 64K
}
SECTIONS {
  .init : { KEEP(*(.init)) } > FLASH
  .text : { *(.text*) *(.rodata*) } > FLASH
  .data : { *(.data*) } > RAM AT > FLASH
  .bss  : { *(.bss*) *(COMMON) } > RAM
}
`);
        fs.writeFileSync(sPath, asmStartup);
        fs.writeFileSync(cPath, cSource);
        execFileSync(CLANG, ['--target=riscv32', '-march=rv32imacf_zicsr_zifencei_xwchc', '-mabi=ilp32f', '-c', sPath, '-o', sObj], { stdio: 'pipe' });
        execFileSync(CLANG, [
            '--target=riscv32', '-march=rv32imacf_zicsr_zifencei_xwchc', '-mabi=ilp32f', '-Os',
            '-ffreestanding', '-fno-builtin', '-nostdlib', '-c', cPath, '-o', cObj,
        ], { stdio: 'pipe' });
        execFileSync(LLD, ['-T', ldPath, '--gc-sections', sObj, cObj, '-o', elfPath], { stdio: 'pipe' });
        return fs.readFileSync(elfPath);
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
}

test('CH32V307VCT6: QingKe V4F registers (32 GPR + 32 FPR), SRAM/Flash configs, missing Boot ROM fault, fail-closed RV32F decodeMeta', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createCh32v307(ex, 0, 0);
    try {
        // 32 GPRs + 12 sys + 2 QingKe CSRs + 32 FPRs + fcsr = 79
        assert.equal(m.registerCount(0), 79);
        assert.equal(m.read(0, 0x1ffff704, 4), 0x30700518n); // CHIPID
        assert.equal(m.read(0, 0x1ffff7e0, 2), 256n);        // 256 KiB flash

        // Unmapped peripheral faults explicitly
        assert.throws(() => m.read(0, 0x40019000, 4), /Memory read failed: -3/);
        assert.equal(m.write(0, 0x40019000, 4, 1n), -3);

        // Invalid RV32F rounding mode (rm=5 -> funct3=5 in fadd.s) fails closed in decodeMeta
        const badFpu = new Uint8Array(8);
        new DataView(badFpu.buffer).setUint32(0, 0x0020d053, true); // fadd.s with invalid rm=5
        new DataView(badFpu.buffer).setUint32(4, 0x00208053, true); // valid fadd.s rm=0
        m.loadCh32v307Flash(0, badFpu);
        const dec = createMachineDecoder(m, 0);
        assert.equal(dec(0).unresolved, true);
        assert.equal(dec(4).kind, 'fpu');
    } finally {
        m.destroy();
    }

    // Boot from System Bootloader without ROM image -> explicit missing ROM fault
    const mb = EmuMachine.createCh32v307(ex, 1, 1); // 192K Flash / 128K SRAM, boot from System ROM
    try {
        assert.equal(mb.read(0, 0x1ffff7e0, 2), 192n);
        assert.equal(mb.ch32v307BootRomMissing(), false);
        const ev = mb.step();
        assert.equal(ev.outcome, 4);
        assert.equal(ev.fault, 1);
        assert.equal(mb.ch32v307BootRomMissing(), true);
    } finally {
        mb.destroy();
    }
});

test('CH32V307VCT6 LLVM-compiled RV32IMACF + Xwchc firmware: FPU, 104-IRQ PFIC + VTF + 64-bit SysTick, DMA2, ADC, DAC, CAN, ETH, CRC, WCET', { skip: !CLANG || !LLD }, async () => {
    const { ex, EmuMachine, EmuWcetProfiler } = await getWasm();

    const startup = `
.section .init,"ax",@progbits
.global _start
.align 2
_start:
    j reset_entry
    .space 44                /* 1..11 */
    .word systick_handler    /* 12: SysTick */
    .space 228               /* 13..69 */
    .word tim6_handler       /* 70: TIM6 (IRQ > 63 tests 128-IRQ PFIC!) */

.text
reset_entry:
    li sp, 0x20010000
    /* Enable FPU (mstatus.FS = 01 at bits [14:13]) + MIE */
    li a0, 0x00002008
    csrs mstatus, a0
    /* Enable HPE + nesting in INTSYSCR */
    li a0, 0x03
    csrw 0x804, a0
    /* mtvec mode 3 address table at 0x0 */
    li a0, 0x00000003
    csrw mtvec, a0
    jal ra, main
1:  j 1b

systick_handler:
    li a0, 0xE000F004
    sw zero, 0(a0)
    li a1, 0x20000040
    lw a2, 0(a1)
    addi a2, a2, 1
    sw a2, 0(a1)
    mret

tim6_handler:
    li a0, 0x40001010
    sw zero, 0(a0)
    li a1, 0x20000044
    lw a2, 0(a1)
    addi a2, a2, 1
    sw a2, 0(a1)
    mret
`;

    const cCode = `
#include <stdint.h>
static volatile uint32_t *const RES = (volatile uint32_t *)0x20000000u;

__attribute__((noinline))
static float fpu_work(float a, float b, float c) {
    return (a * b) + (c / 2.0f);
}

int main(void) {
    /* 1. Hardware RV32F floating-point arithmetic */
    float r = fpu_work(3.5f, 4.0f, 10.0f); /* 14.0 + 5.0 = 19.0f (0x41980000) */
    union { float f; uint32_t u; } conv = { .f = r };
    RES[0] = conv.u;

    /* 2. Enable PFIC SysTick (IRQ 12) and TIM6 (IRQ 70 -> IENR3 bit 6 at 0xE000E108) */
    *(volatile uint32_t *)0xE000E100u = (1u << 12);
    *(volatile uint32_t *)0xE000E108u = (1u << (70u - 64u));
    /* Configure 64-bit SysTick cmp = 30, HCLK, auto-reload, STIE */
    *(volatile uint32_t *)0xE000F010u = 30u;
    *(volatile uint32_t *)0xE000F014u = 0u;
    *(volatile uint32_t *)0xE000F000u = 0x0Fu;
    /* Configure TIM6 ARR = 25, UIE, CEN */
    *(volatile uint32_t *)0x4000102Cu = 25u;
    *(volatile uint32_t *)0x4000100Cu = 1u;
    *(volatile uint32_t *)0x40001000u = 1u;
    while (*(volatile uint32_t *)0x20000040u == 0u || *(volatile uint32_t *)0x20000044u == 0u) {}

    /* 3. GPIOA PA5 output */
    *(volatile uint32_t *)0x40010800u = 0x44344444u;
    *(volatile uint32_t *)0x40010810u = (1u << 5);

    /* 4. DMA2 Ch1 M2M copy (2 words) */
    volatile uint32_t *src = (volatile uint32_t *)0x20000200u;
    volatile uint32_t *dst = (volatile uint32_t *)0x20000220u;
    src[0] = 0xCAFE1234u; src[1] = 0xBEEF5678u;
    *(volatile uint32_t *)0x40020410u = (uint32_t)src;
    *(volatile uint32_t *)0x40020414u = (uint32_t)dst;
    *(volatile uint32_t *)0x4002040Cu = 2u;
    *(volatile uint32_t *)0x40020408u = (1u << 14) | (2u << 10) | (2u << 8) | (1u << 7) | (1u << 6) | 1u;
    RES[1] = dst[0] ^ dst[1];

    /* 5. ADC1 12-bit ch 3 + DAC ch 1 */
    *(volatile uint32_t *)0x40012434u = 3u;
    *(volatile uint32_t *)0x40012408u = (1u << 22) | 1u;
    RES[2] = *(volatile uint32_t *)0x4001244Cu;
    *(volatile uint32_t *)0x40007408u = 0x0ABCu;

    /* 6. CAN1 loopback + ETH MDIO PHY read + IEEE CRC-32 + USART1 */
    *(volatile uint32_t *)0x40006588u = 0x11223344u;
    *(volatile uint32_t *)0x40006580u = (0x123u << 21) | 1u; /* TXRQ */
    RES[3] = *(volatile uint32_t *)0x400065B8u; /* RXMDLR */

    *(volatile uint32_t *)0x40028010u = 1u; /* MDIO read PHY */
    RES[4] = *(volatile uint32_t *)0x40028014u; /* Expect 0x782D */

    *(volatile uint32_t *)0x40023008u = 1u; /* CRC reset */
    *(volatile uint32_t *)0x40023000u = 0x12345678u;
    RES[5] = *(volatile uint32_t *)0x40023000u;

    *(volatile uint32_t *)0x40013804u = 'V';
    RES[6] = *(volatile uint32_t *)0x40013804u;

    RES[7] = 0x50415353u; /* PASS */
    for (;;) {}
}
`;

    const elf = compileCh32v307Elf(cCode, startup);
    const m = EmuMachine.createCh32v307(ex, 0, 0);
    const prof = new EmuWcetProfiler(ex);
    try {
        const info = m.loadElf(elf, 2);
        m.resetCpu(0, Number(info.entry));
        m.ch32v307SetAdcChannel(0, 3, 1650);
        m.ch32v307UartPushRx(0, 0x57); // 'W'
        prof.attach(m);

        const snap = m.snapshot();
        m.run(20000n);

        assert.equal(m.read(0, 0x20000000, 4), 0x41980000n); // 19.0f via hardware RV32F!
        assert.ok(m.read(0, 0x20000040, 4) >= 1n, '64-bit SysTick ISR ran');
        assert.ok(m.read(0, 0x20000044, 4) >= 1n, 'High IRQ 70 (TIM6) routed through 128-IRQ PFIC!');
        assert.equal(m.ch32v307GetGpioOutput(0) & (1 << 5), 1 << 5);
        assert.equal(m.read(0, 0x20000004, 4), BigInt((0xcafe1234 ^ 0xbeef5678) >>> 0)); // DMA2 M2M
        const adc = Number(m.read(0, 0x20000008, 4));
        assert.ok(adc >= 2046 && adc <= 2049, `ADC1 expected ~2048, got ${adc}`);
        assert.equal(m.ch32v307GetDacOutput(0), 0xabc);
        assert.equal(m.read(0, 0x2000000c, 4), 0x11223344n); // CAN1 loopback
        assert.equal(m.read(0, 0x20000010, 4), 0x782dn);     // ETH PHY MDIO
        assert.ok(m.read(0, 0x20000014, 4) !== 0xffffffffn); // CRC-32 computed
        assert.equal(m.ch32v307UartPopTx(0), 'V'.charCodeAt(0));
        assert.equal(m.read(0, 0x20000018, 4), 0x57n);       // USART1 RX
        assert.equal(m.read(0, 0x2000001c, 4), 0x50415353n); // PASS

        // Verify WCET profiler & QingKe 104-IRQ vector discovery
        assert.ok(prof.routines().length >= 2);
        const readMem = (a, w) => Number(m.read(0, a, w));
        const mtvec = Number(m.readRegister(0, 36));
        const vecs = discoverQingkeVectors(readMem, mtvec, { irqCount: 104 });
        assert.ok(vecs.some((v) => v.irq === 70), 'discoverQingkeVectors finds TIM6 IRQ 70 in mode-3 address table');

        // Snapshot/restore deterministic replay
        assert.equal(m.restore(snap), 0);
        m.releaseSnapshot(snap);
        assert.equal(m.read(0, 0x2000001c, 4), 0n);
        m.run(20000n);
        assert.equal(m.read(0, 0x2000001c, 4), 0x50415353n);

        // Static/hybrid WCET using ch32v307 timing model + fail-closed --require-calibrated
        const dec = createMachineDecoder(m, 0);
        const timing = getTimingModel('ch32v307');
        // Write a tiny 2-insn leaf function in SRAM to bound statically
        m.write(0, 0x20000500, 4, 0x80824575n); // c.li a0, 29; c.ret
        const res = solveHybridFunctionWcet(dec, 0x20000500, {
            range: { start: 0x20000500, end: 0x20000504 },
            dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(), activeExc: 0,
            loopBounds: {}, loopSafetyFactor: 1.0, timing, symbols: [], cache: new Map(),
        });
        assert.ok(Number.isFinite(res.wcetCycles) && res.wcetCycles > 0);
        const gate = verifyWcetReport({
            faults: 0, clockHz: 144000000, deadlineUs: 100, unboundedLoops: [], validationErrors: [],
            timingModel: timing,
            routines: [{ name: 'v4f_fn', entryPc: '0x20000500', hybridWcetCycles: res.wcetCycles, hybridWcetUs: res.wcetCycles / 144, wcetClassification: 'estimated-bound', unresolvedReasons: [], unsafeAssumptions: [] }],
            rta: [],
        }, { strict: false, requireCalibratedTiming: true });
        assert.equal(gate.ok, false, 'ch32v307 datasheet-estimated timing must fail closed under --require-calibrated');
    } finally {
        prof.destroy();
        m.destroy();
    }
});

test('CH32V307VCT6: SPI1, I2C2 master state machine, WWDG, and IWDG timeout resets', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createCh32v307(ex, 0, 0);
    try {
        // SPI1 TXE/RXNE/DATAR
        m.write(0, 0x40013000, 4, 0x035cn);
        m.write(0, 0x4001300c, 4, 0x9fn);
        assert.equal(Number(m.read(0, 0x40013008, 4)) & 3, 3);
        assert.equal(Number(m.read(0, 0x4001300c, 4)), 0x9f);
        assert.equal(Number(m.read(0, 0x40013008, 4)) & 3, 2);

        // I2C2 START -> SB -> ADDR -> STAR1/STAR2 clear -> STOP
        m.write(0, 0x40005800, 4, 0x0101n);
        assert.equal(Number(m.read(0, 0x40005814, 4)) & 1, 1);
        m.write(0, 0x40005810, 4, 0xa0n);
        assert.equal(Number(m.read(0, 0x40005814, 4)) & 2, 2);
        assert.equal(Number(m.read(0, 0x40005818, 4)) & 7, 7);
        assert.equal(Number(m.read(0, 0x40005814, 4)) & 2, 0);
        m.write(0, 0x40005800, 4, 0x0201n);
        assert.equal(Number(m.read(0, 0x40005818, 4)) & 3, 0);

        // WWDG immediate reset (WDGA=1, T<0x40) sets RCC_RSTSCKR.WWDGRSTF (bit 30)
        m.write(0, 0x40002c00, 4, 0x80n);
        assert.equal(Boolean(Number(m.read(0, 0x40021024, 4)) & (1 << 30)), true);

        // IWDG timeout reset sets RCC_RSTSCKR.IWDGRSTF (bit 29)
        m.write(0, 0x40003000, 4, 0x5555n);
        m.write(0, 0x40003004, 4, 0n);
        m.write(0, 0x40003008, 4, 1n);
        m.write(0, 0x40003000, 4, 0xaaaan);
        m.write(0, 0x40003000, 4, 0xccccn);
        m.run(m.time() + 5000n);
        assert.equal(Boolean(Number(m.read(0, 0x40021024, 4)) & (1 << 29)), true);
    } finally {
        m.destroy();
    }
});

test('CH32V307VCT6: ETH MAC+DMA TX/RX descriptor ring loopback and IRQ', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createCh32v307(ex, 0, 0);
    try {
        const TX_DESC = 0x20001000, RX_DESC = 0x20001100, TX_BUF = 0x20001200, RX_BUF = 0x20001300;
        const frame = Buffer.alloc(60, 0);
        Buffer.from([0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0x02, 0x30, 0x70, 0x00, 0x00, 0x01, 0x88, 0xb5]).copy(frame, 0);
        for (let i = 14; i < 60; i++) frame[i] = (0xa0 + i) & 0xff;
        for (let i = 0; i < frame.length; i += 4) m.write(0, TX_BUF + i, 4, BigInt(frame.readUInt32LE(i)));

        m.write(0, TX_DESC + 0, 4, 0xf0200000n);
        m.write(0, TX_DESC + 4, 4, BigInt(frame.length));
        m.write(0, TX_DESC + 8, 4, BigInt(TX_BUF));
        m.write(0, TX_DESC + 12, 4, BigInt(TX_DESC));

        m.write(0, RX_DESC + 0, 4, 0x80000000n);
        m.write(0, RX_DESC + 4, 4, BigInt((1 << 15) | 256));
        m.write(0, RX_DESC + 8, 4, BigInt(RX_BUF));
        m.write(0, RX_DESC + 12, 4, BigInt(RX_DESC));

        m.write(0, 0x40029000, 4, 1n);
        m.write(0, 0x4002900c, 4, BigInt(RX_DESC));
        m.write(0, 0x40029010, 4, BigInt(TX_DESC));
        m.write(0, 0x40028000, 4, BigInt((1 << 12) | (1 << 11) | (1 << 3) | (1 << 2)));
        m.write(0, 0x4002901c, 4, BigInt((1 << 16) | (1 << 6) | 1));
        m.write(0, 0x40029018, 4, BigInt((1 << 13) | (1 << 1)));
        m.write(0, 0x40029004, 4, 0n);

        assert.equal((Number(m.read(0, TX_DESC, 4)) >>> 0) & 0x80000000, 0);
        assert.equal((Number(m.read(0, RX_DESC, 4)) >>> 0) & 0x80000000, 0);
        assert.equal((Number(m.read(0, 0x40029014, 4)) >>> 0) & 0x10041, 0x10041);
        const rx = Buffer.alloc(60);
        for (let i = 0; i < 60; i += 4) rx.writeUInt32LE(Number(m.read(0, RX_BUF + i, 4)) >>> 0, i);
        assert.deepEqual(rx, frame);
    } finally {
        m.destroy();
    }
});

test('CH32V307VCT6: ETH MAC address filter, chained 4-desc ring wrap, RBUS recovery, MDIO PHY', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createCh32v307(ex, 0, 0);
    try {
        // MDIO PHY write/read
        m.write(0, 0x40028014, 4, 0x1000n);
        m.write(0, 0x40028010, 4, BigInt((1 << 11) | (0 << 6) | 3)); // write BCR
        m.write(0, 0x40028010, 4, BigInt((1 << 11) | (0 << 6) | 1)); // read BCR
        assert.equal(Number(m.read(0, 0x40028014, 4)) & 0xffff, 0x1000);
        m.write(0, 0x40028010, 4, BigInt((1 << 11) | (1 << 6) | 1)); // read BSR
        assert.equal(Number(m.read(0, 0x40028014, 4)) & 0xffff, 0x782d);

        // Configure MACA0 = 02:30:70:00:00:01 (strict filter: MACFFR = 0)
        m.write(0, 0x40028044, 4, 0x00703002n);
        m.write(0, 0x40028040, 4, 0x00000100n);
        m.write(0, 0x40028004, 4, 0n);

        // 4-descriptor chained TX and RX rings
        const TXD = 0x20002000, RXD = 0x20002100, TXB = 0x20002200, RXB = 0x20002600;
        for (let i = 0; i < 4; i++) {
            m.write(0, TXD + i * 16 + 0, 4, BigInt(1 << 20)); // TCH
            m.write(0, TXD + i * 16 + 8, 4, BigInt(TXB + i * 128));
            m.write(0, TXD + i * 16 + 12, 4, BigInt(TXD + ((i + 1) % 4) * 16));

            m.write(0, RXD + i * 16 + 0, 4, 0x80000000n); // OWN
            m.write(0, RXD + i * 16 + 4, 4, BigInt((1 << 14) | 128)); // RCH | 128
            m.write(0, RXD + i * 16 + 8, 4, BigInt(RXB + i * 128));
            m.write(0, RXD + i * 16 + 12, 4, BigInt(RXD + ((i + 1) % 4) * 16));
        }
        m.write(0, 0x40029000, 4, 1n);
        m.write(0, 0x4002900c, 4, BigInt(RXD));
        m.write(0, 0x40029010, 4, BigInt(TXD));
        m.write(0, 0x40028000, 4, BigInt((1 << 12) | (1 << 11) | (1 << 3) | (1 << 2)));
        m.write(0, 0x4002901c, 4, BigInt((1 << 16) | (1 << 6) | 1));
        m.write(0, 0x40029018, 4, BigInt((1 << 13) | (1 << 1)));

        const sendFrame = (slot, dstMac, tag) => {
            const f = Buffer.alloc(60, tag);
            Buffer.from(dstMac).copy(f, 0);
            for (let i = 0; i < 60; i += 4) m.write(0, TXB + slot * 128 + i, 4, BigInt(f.readUInt32LE(i)));
            m.write(0, TXD + slot * 16 + 4, 4, 60n);
            m.write(0, TXD + slot * 16 + 0, 4, 0xb0100000n); // OWN | LS | FS | TCH
            m.write(0, 0x40029004, 4, 0n);
        };

        // 1. Non-matching unicast -> filtered out (RX desc 0 stays OWN)
        sendFrame(0, [0x02, 0x99, 0x99, 0x99, 0x99, 0x99], 0x11);
        assert.equal(((Number(m.read(0, RXD, 4)) >>> 0) & 0x80000000) >>> 0, 0x80000000);

        // 2. Send 4 matching frames to fill all 4 RX descriptors, then 5th triggers RBUS
        sendFrame(1, [0x02, 0x30, 0x70, 0x00, 0x00, 0x01], 0x22);
        sendFrame(2, [0xff, 0xff, 0xff, 0xff, 0xff, 0xff], 0x33);
        sendFrame(3, [0x02, 0x30, 0x70, 0x00, 0x00, 0x01], 0x44);
        sendFrame(0, [0xff, 0xff, 0xff, 0xff, 0xff, 0xff], 0x55);
        for (let i = 0; i < 4; i++) assert.equal((Number(m.read(0, RXD + i * 16, 4)) >>> 0) & 0x80000000, 0);
        // 5th frame with no free RX desc -> RBUS (bit 7)
        sendFrame(1, [0xff, 0xff, 0xff, 0xff, 0xff, 0xff], 0x66);
        assert.equal(Boolean(Number(m.read(0, 0x40029014, 4)) & (1 << 7)), true);

        // Return RX desc 0 to DMA, DMARPDR clears RBUS, 6th frame wraps and succeeds
        m.write(0, RXD, 4, 0x80000000n);
        m.write(0, 0x40029008, 4, 0n);
        assert.equal(Boolean(Number(m.read(0, 0x40029014, 4)) & (1 << 7)), false);
        sendFrame(2, [0x02, 0x30, 0x70, 0x00, 0x00, 0x01], 0x77);
        assert.equal((Number(m.read(0, RXD, 4)) >>> 0) & 0x80000000, 0);
        assert.equal(Number(m.read(0, RXB + 16, 4)) & 0xff, 0x77);
        // W1C clears DMASR and ETH IRQ
        m.write(0, 0x40029014, 4, 0x10041n);
        assert.equal(Number(m.read(0, 0x40029014, 4)) & 0x10041, 0);
    } finally {
        m.destroy();
    }
});
