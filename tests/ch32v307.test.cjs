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

function findLlvmTool(name) {
    const ext = process.platform === 'win32' ? '.exe' : '';
    try {
        execFileSync(process.platform === 'win32' ? 'where' : 'which', [name + ext], { stdio: 'pipe' });
        return name + ext;
    } catch {
        return null;
    }
}

const CLANG = findLlvmTool('clang');
const LLD = findLlvmTool('ld.lld');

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
