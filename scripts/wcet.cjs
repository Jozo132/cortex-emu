'use strict';

const fs = require('node:fs');
const path = require('node:path');
const engine = require('./wcet-engine.cjs');
const absInt = require('./wcet-absint.cjs');
const stm32f103Timing = require('../coverage/stm32f103-timing.json');

const ROOT = path.resolve(__dirname, '..');
const DEFAULT_WASM = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');
const MATRIX_PATH = path.join(ROOT, 'coverage', 'mcu-matrix.json');

const CORE_ENUM = {
    CORTEX_EMU_CORE_M0: 0,
    CORTEX_EMU_CORE_M0PLUS: 1,
    CORTEX_EMU_CORE_M3: 2,
    CORTEX_EMU_CORE_M4: 3,
    CORTEX_EMU_CORE_M33: 4,
    CORTEX_EMU_CORE_M7: 5,
    CORTEX_EMU_CORE_M55: 6,
    CORTEX_EMU_CORE_M85: 7,
};

const DEVICE_ENUM = {
    CORTEX_EMU_DEVICE_GENERIC: 0,
    CORTEX_EMU_DEVICE_STM32F401: 1,
    CORTEX_EMU_DEVICE_STM32C0: 2,
    CORTEX_EMU_DEVICE_MM32F0010: 3,
    CORTEX_EMU_DEVICE_STM32F103: 4,
    CORTEX_EMU_DEVICE_CUSTOM: 5,
    CORTEX_EMU_DEVICE_RP2350: 6,
    CORTEX_EMU_DEVICE_STM32H743: 7,
    CORTEX_EMU_DEVICE_STM32H723: 8,
    CORTEX_EMU_DEVICE_STM32G431: 9,
    CORTEX_EMU_DEVICE_STM32WB55: 10,
    CORTEX_EMU_DEVICE_AIR105: 11,
    CORTEX_EMU_DEVICE_STM32N657: 12,
    CORTEX_EMU_DEVICE_RA8M1: 13,
    CORTEX_EMU_DEVICE_NRF52840: 14,
    CORTEX_EMU_DEVICE_W600: 15,
};

const MCU_TIMING_MODELS = {
    stm32c011: {
        calibration: 'silicon-calibrated',
        calibrationEvidence: 'tests/hardware/stm32c011-timing-qualification.json',
        calibrationNotes: 'SysTick cycle-counter silicon qualification at 12 MHz (0-WS) and 48 MHz (1-WS) covering CPU ALU/MUL/branch/call, SRAM LDR/STR, 64-bit Flash sequential & strided data reads, APB /1 /2 /4 reads/writes/posted writes, IOPORT, NVIC single/tail-chained/nested/masked interrupts, and DMA1 SRAM contention across 3 calibration + 3 held-out seeds. Static WCET retains conservative worst-case 1-WS Flash envelope without average fetch discounts.',
        qualifiedScope: {
            clockHz: [12000000, 48000000],
            flashWaitStates: [0, 1],
            maxApbDiv: 4,
            sramExecQualified: true,
            flashDataReadQualified: true,
            dmaContentionQualified: true,
        },
        flashWaitStates: 1,
        memoryRegions: [{ start: 0x20000000, end: 0x20001800, fetchWaitStates: 0 }],
        // Unresolved data address: 392 cycles / 32 TIM3 reads at APB /4,
        // rounded up including probe overhead, less the two-cycle LDR base.
        mmioWaitStates: 11,
        takenBranchPenalty: 1,
        callPenalty: 2,
        irqEntryCycles: 16,
        irqExitCycles: 15,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
    },
    stm32f103c8: {
        calibration: 'silicon-calibrated',
        calibrationEvidence: 'tests/hardware/stm32f103c8-timing-qualification.json',
        calibrationNotes: 'DWT_CYCCNT silicon qualification on physical STM32F103C8 (CPUID 0x411FC231, DBGMCU_IDCODE 0x20036410) at 8 MHz (0-WS), 32 MHz (1-WS), and 64 MHz (2-WS) covering CPU ALU/MUL/UMULL/UDIV/branch/call, SRAM LDR/STR/mixed, 64-bit Flash sequential & strided data reads (PRFTBE=0/1), APB2 TIM1/GPIOA (/1) and APB1 TIM2 (/2, /4) reads/writes/isolated writes, NVIC single/tail-chained/nested/masked interrupts, DMA1 32/16/8-bit SRAM contention, and seeded concurrent TIM2+DMA1 workloads across 3 calibration + 3 held-out seeds (204 observations), plus prior Flash/SRAM residency and execution sweeps.',
        qualifiedScope: {
            clockHz: [8000000, 32000000, 64000000],
            flashWaitStates: [0, 1, 2],
            maxApbDiv: 4,
            sramExecQualified: true,
            flashDataReadQualified: true,
            dmaContentionQualified: true,
        },
        executionTimingEvidence: 'coverage/stm32f103-execution-timing.json',
        residencyTimingEvidence: 'coverage/stm32f103-residency-timing.json',
        flashWaitStates: 2,
        memoryRegions: [{ start: 0x20000000, end: 0x20005000, fetchWaitStates: 0, thumb32MinCycles: 2 }],
        mmioWaitStates: Math.max(...stm32f103Timing.cases.map(item => item.modeledCycles)) - 2,
        takenBranchPenalty: 2,
        callPenalty: 2,
        irqEntryCycles: 18,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
    },
    stm32f401rc: {
        calibration: 'partial-silicon-calibration',
        calibrationEvidence: 'docs/stm32f401-timing.md',
        calibrationNotes: '16 MHz HSI SRAM windows only. No average load overlap discount. DMA service, IRQ release, Flash and other clocks remain estimates.',
        flashWaitStates: 2,
        mmioWaitStates: 2,
        takenBranchPenalty: 3, // Include cold halfword entry in the short-loop envelope.
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 2,
        cacheMissProbability: 0.05,
    },
    mm32f0010: {
        calibration: 'silicon-calibrated',
        calibrationEvidence: 'tests/hardware/mm32f0010-timing-qualification.json',
        calibrationNotes: 'SysTick cycle-counter silicon qualification on physical MM32F0010A1T (CPUID 0x410cc200, DEVID 0x8c4350d1) at 8 MHz (0-WS) and 48 MHz (1-WS) covering CPU ALU/MUL/branch/call, SRAM LDR/STR, Flash sequential & strided data reads, APB1 /1 /2 /4 reads/writes (+2 read / +3 write WS at /1), AHB GPIOA, NVIC single/tail-chained/nested/masked interrupts (SYSCFG SRAM remap), and seeded mixed workloads across 3 calibration + 3 held-out seeds (150 observations).',
        qualifiedScope: {
            clockHz: [8000000, 48000000],
            flashWaitStates: [0, 1],
            maxApbDiv: 4,
            sramExecQualified: true,
            flashDataReadQualified: true,
            dmaContentionQualified: false,
        },
        flashWaitStates: 1,
        memoryRegions: [{ start: 0x20000000, end: 0x20000800, fetchWaitStates: 0 }],
        // Cover 174 cycles / 16 strided Flash reads and 109 cycles /
        // 8 isolated TIM3 writes with three NOPs each, including overhead.
        mmioWaitStates: 9,
        takenBranchPenalty: 1,
        callPenalty: 2,
        irqEntryCycles: 18,
        irqExitCycles: 16,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
    },
    rp2350a: {
        calibration: 'silicon-calibrated',
        calibrationEvidence: 'tests/hardware/rp2350a-timing-qualification.json',
        calibrationNotes: 'DWT_CYCCNT dual-core silicon qualification on live RP2350A Rev A2 (CHIP_ID 0x20004927, CPUID 0x411fd210) at 12 MHz XOSC and 150 MHz PLL_SYS covering CPU ALU/MUL/UDIV/branch/call/DSP/FPv5-SP-D16, SRAM/SIO/APB reads (+2 APB WS), XIP QSPI cached hit (0-WS, 11 cyc/8 words) vs uncached 0x14000000 miss (203 cyc/8 words = 25 cyc/word @ 150 MHz QMI clkdiv=2; 289 cyc/8 words @ 12 MHz), NVIC single/tail-chained/nested/FP-active interrupts, PMSAv8 MPU, TrustZone SAU/BLXNS, Core 0+Core 1 SIO FIFO/Doorbell/Spinlock/SRAM contention (+10.6%), DMA, and all 12 peripheral groups across 3 calibration + 3 held-out seeds (186 observations).',
        flashWaitStates: 0,
        sramWaitStates: 0,
        memoryRegions: [{ start: 0x20000000, end: 0x20082000, fetchWaitStates: 0, icache: false }],
        mmioWaitStates: 2,
        takenBranchPenalty: 1,
        callPenalty: 2,
        irqEntryCycles: 17,
        irqExitCycles: 15,
        busContentionPerMemAccess: 0.11,
        cacheMissPenalty: 25,
        cacheMissProbability: 0.05,
    },
    'rp2350-rv': {
        calibration: 'silicon-calibrated',
        calibrationEvidence: 'tests/hardware/rp2350-rv-timing-qualification.json',
        calibrationNotes: 'mcycle dual-core silicon qualification on live RP2350A Rev A2 in Hazard3 RISC-V mode (ARCHSEL=0x3, misa 0x40901105, marchid 0x1b, mimpid 0x86fc4e3f) at 12 MHz XOSC plus 150 MHz PLL_SYS XIP QSPI calibration (0-WS cached hit, 25 cyc/word uncached miss @ QMI clkdiv=2) covering RV32IMAC + Zba/Zbb/Zbs/Zbkb/Zcb/Zcmp/A-ext atomics, SRAM/SIO/APB reads (+2 APB WS), MSIP/MTIP/Xh3irq/ecall traps, Hart 0+Hart 1 SIO FIFO/MSIP/Spinlock/AMOADD.W/SRAM contention (+8.7%), DMA, and all 12 peripheral groups across 3 calibration + 3 held-out seeds (192 observations).',
        architecture: 'riscv32',
        pipelineStages: 3,
        flashWaitStates: 0,
        sramWaitStates: 0,
        memoryRegions: [{ start: 0x20000000, end: 0x20082000, fetchWaitStates: 0, icache: false }],
        mmioWaitStates: 2,
        takenBranchPenalty: 2,
        callPenalty: 2,
        returnPenalty: 2,
        irqEntryCycles: 4,
        irqExitCycles: 3,
        busContentionPerMemAccess: 0.09,
        cacheMissPenalty: 25,
        cacheMissProbability: 0.05,
    },
    ch32v003: {
        calibration: 'partial-silicon-calibration',
        calibrationEvidence: 'coverage/ch32v003-matrix.json',
        calibrationNotes: 'SysTick windows include 32-bit backward branches and aligned word loads. Halfword-offset Flash 0 WS residual and compressed code preclude full calibration.',
        architecture: 'riscv32',
        abi: 'ilp32e',
        processorModel: 'qingke-v2a',
        pipelineStages: 2,
        flashWaitStates: 1,
        sramWaitStates: 2,
        mmioWaitStates: 1,
        takenBranchPenalty: 2,
        callPenalty: 1,
        returnPenalty: 1,
        irqEntryCycles: 4,
        irqExitCycles: 2,
        busContentionPerMemAccess: 0,
        dmaContentionPerMemAccess: 1,
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
        memoryRegions: [
            { name: 'flash_alias', start: 0x00000000, end: 0x00004000, fetchWaitStates: 1 },
            { name: 'flash', start: 0x08000000, end: 0x08004000, fetchWaitStates: 1 },
            { name: 'sram', start: 0x20000000, end: 0x20000800, fetchWaitStates: 0 },
        ],
    },
    esp32c3: {
        calibration: 'datasheet-estimated',
        architecture: 'riscv32',
        abi: 'ilp32',
        processorModel: 'esp32c3',
        pipelineStages: 4,
        flashWaitStates: 0,
        sramWaitStates: 0,
        mmioWaitStates: 2,
        takenBranchPenalty: 2,
        callPenalty: 2,
        returnPenalty: 2,
        irqEntryCycles: 4,
        irqExitCycles: 2,
        busContentionPerMemAccess: 0,
        dmaContentionPerMemAccess: 1,
        cacheMissPenalty: 12,
        cacheMissProbability: 0.05,
        memoryRegions: [
            { name: 'dcache_flash', start: 0x3c000000, end: 0x3c800000, fetchWaitStates: 2 },
            { name: 'dram', start: 0x3fc80000, end: 0x3fce0000, fetchWaitStates: 0 },
            { name: 'rom', start: 0x40000000, end: 0x40060000, fetchWaitStates: 0 },
            { name: 'iram', start: 0x4037c000, end: 0x403e0000, fetchWaitStates: 0 },
            { name: 'icache_flash', start: 0x42000000, end: 0x42800000, fetchWaitStates: 2 },
        ],
    },
    esp8266: {
        calibration: 'datasheet-estimated',
        architecture: 'xtensa',
        abi: 'call0',
        processorModel: 'lx106',
        pipelineStages: 5,
        flashWaitStates: 2,
        sramWaitStates: 0,
        mmioWaitStates: 2,
        takenBranchPenalty: 2,
        callPenalty: 2,
        returnPenalty: 2,
        irqEntryCycles: 6,
        irqExitCycles: 4,
        busContentionPerMemAccess: 0,
        dmaContentionPerMemAccess: 1,
        cacheMissPenalty: 16,
        cacheMissProbability: 0.05,
        memoryRegions: [
            { name: 'dram', start: 0x3ffe8000, end: 0x40000000, fetchWaitStates: 0 },
            { name: 'rom', start: 0x40000000, end: 0x40010000, fetchWaitStates: 0 },
            { name: 'iram', start: 0x40100000, end: 0x40110000, fetchWaitStates: 0 },
            { name: 'icache_flash', start: 0x40200000, end: 0x40600000, fetchWaitStates: 2 },
        ],
    },
    esp32: {
        calibration: 'datasheet-estimated',
        architecture: 'xtensa',
        abi: 'windowed',
        processorModel: 'lx6',
        pipelineStages: 5,
        flashWaitStates: 2,
        sramWaitStates: 0,
        mmioWaitStates: 2,
        takenBranchPenalty: 2,
        callPenalty: 2,
        returnPenalty: 2,
        irqEntryCycles: 8,
        irqExitCycles: 6,
        busContentionPerMemAccess: 0,
        dmaContentionPerMemAccess: 1,
        cacheMissPenalty: 14,
        cacheMissProbability: 0.05,
        memoryRegions: [
            { name: 'dcache_flash', start: 0x3f400000, end: 0x3f800000, fetchWaitStates: 2 },
            { name: 'psram', start: 0x3f800000, end: 0x3fc00000, fetchWaitStates: 3 },
            { name: 'dram', start: 0x3ffae000, end: 0x40000000, fetchWaitStates: 0 },
            { name: 'rom', start: 0x40000000, end: 0x40070000, fetchWaitStates: 0 },
            { name: 'iram', start: 0x40070000, end: 0x400a0000, fetchWaitStates: 0 },
            { name: 'icache_flash', start: 0x400d0000, end: 0x404d0000, fetchWaitStates: 2 },
        ],
    },
    ch32v307: {
        calibration: 'datasheet-estimated',
        architecture: 'riscv32',
        abi: 'ilp32f',
        processorModel: 'qingke-v4f',
        pipelineStages: 3,
        flashWaitStates: 2,
        sramWaitStates: 0,
        mmioWaitStates: 1,
        takenBranchPenalty: 1,
        callPenalty: 1,
        returnPenalty: 1,
        irqEntryCycles: 4,
        irqExitCycles: 2,
        busContentionPerMemAccess: 0,
        dmaContentionPerMemAccess: 1,
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
        memoryRegions: [
            { name: 'flash_alias', start: 0x00000000, end: 0x00048000, fetchWaitStates: 2 },
            { name: 'flash', start: 0x08000000, end: 0x08048000, fetchWaitStates: 2 },
            { name: 'sram', start: 0x20000000, end: 0x20020000, fetchWaitStates: 0 },
        ],
    },
    ch32v208: {
        calibration: 'datasheet-estimated',
        architecture: 'riscv32',
        abi: 'ilp32',
        processorModel: 'qingke-v4c',
        pipelineStages: 3,
        flashWaitStates: 0,
        sramWaitStates: 0,
        mmioWaitStates: 1,
        takenBranchPenalty: 1,
        callPenalty: 1,
        returnPenalty: 1,
        irqEntryCycles: 4,
        irqExitCycles: 2,
        busContentionPerMemAccess: 0,
        dmaContentionPerMemAccess: 1,
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
        memoryRegions: [
            { name: 'flash_alias', start: 0x00000000, end: 0x00020000, fetchWaitStates: 0 },
            { name: 'flash', start: 0x08000000, end: 0x08020000, fetchWaitStates: 0 },
            { name: 'sram', start: 0x20000000, end: 0x20010000, fetchWaitStates: 0 },
        ],
    },
    stm32h743vit6: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 4,
        takenBranchPenalty: 1,
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 6,
        cacheMissProbability: 0.05,
    },
    stm32h723vgt6: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 3,
        takenBranchPenalty: 1,
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 6,
        cacheMissProbability: 0.05,
    },
    stm32g431cb: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 4,
        takenBranchPenalty: 1,
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 2,
        cacheMissProbability: 0.05,
    },
    stm32wb55cg: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 3,
        takenBranchPenalty: 1,
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 2,
        cacheMissProbability: 0.05,
    },
    air105: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 2,
        takenBranchPenalty: 1,
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 6,
        cacheMissProbability: 0.05,
    },
    stm32n657x0: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 0,
        takenBranchPenalty: 1,
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 6,
        cacheMissProbability: 0.05,
    },
    ra8m1: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 3,
        takenBranchPenalty: 1,
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 6,
        cacheMissProbability: 0.05,
    },
};

function getTimingModel(mcuId, overrides = null) {
    const base = MCU_TIMING_MODELS[RISCV_MCUS[mcuId]?.id ?? mcuId] || {
        calibration: 'datasheet-estimated',
        flashWaitStates: 1,
        takenBranchPenalty: 1,
        callPenalty: 2,
        irqEntryCycles: 16,
        irqExitCycles: 15,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
    };
    return engine.normalizeTimingModel(base, overrides);
}

function decodeThumbInstruction(read16, pc, timing) {
    const meta = engine.decodeThumbMeta((addr) => read16(addr), pc);
    const cost = engine.evaluateInsnTiming(meta, timing);
    return { ...meta, cycles: cost.cycles, takenExtra: cost.takenExtra };
}

function makeThumbDecoder(read16) {
    return (pc) => engine.decodeThumbMeta((addr) => read16(addr), pc);
}

function buildStaticCfg(read16OrDecoder, entryPc, range, dynamicEdges, timing, symbols = [], maxInsns = 2048) {
    const decodeInsn = read16OrDecoder.length === 1 && typeof read16OrDecoder._isGenericDecoder === 'boolean'
        ? read16OrDecoder
        : makeThumbDecoder(read16OrDecoder);
    return engine.buildStaticCfg(decodeInsn, entryPc, range, dynamicEdges, timing, symbols, maxInsns);
}

function solveHybridFunctionWcet(read16OrDecoder, entryPc, ctx, callStack = new Set()) {
    const decodeInsn = read16OrDecoder && read16OrDecoder._isGenericDecoder
        ? read16OrDecoder
        : makeThumbDecoder(read16OrDecoder);
    return engine.solveHybridFunctionWcet(decodeInsn, entryPc, ctx, callStack);
}

const DEFAULT_STIMULUS_PROFILES = [
    { name: 'nominal', adc: () => 2048, gpio: 0x0000 },
    { name: 'min-low', adc: () => 0, gpio: 0x0000 },
    { name: 'max-high', adc: () => 4095, gpio: 0xffff },
    { name: 'alternating', adc: (ch) => (ch & 1 ? 4095 : 0), gpio: 0x5555 },
];

const DEFAULT_STRESS_ARGS = [
    [0, 0, 0, 0],
    [1, 1, 0, 0],
    [16, 1, 0, 0],
    [64, 3, 0, 0],
    [0x7fffffff, 1, 0, 0],
    [0x80000000, 0xffffffff, 0, 0],
    [0xffffffff, 3, 0, 0],
];

function parseElf32(buffer) {
    if (buffer.length < 52 || buffer.readUInt32LE(0) !== 0x464c457f || buffer[4] !== 1 || buffer[5] !== 1) {
        return null;
    }
    const thumbSymbols = buffer.readUInt16LE(18) === 40; // EM_ARM
    const phoff = buffer.readUInt32LE(28);
    const shoff = buffer.readUInt32LE(32);
    const phentsize = buffer.readUInt16LE(42);
    const phnum = buffer.readUInt16LE(44);
    const shentsize = buffer.readUInt16LE(46);
    const shnum = buffer.readUInt16LE(48);

    const segments = [];
    for (let i = 0; i < phnum; i++) {
        const off = phoff + i * phentsize;
        if (off + 32 > buffer.length) break;
        const type = buffer.readUInt32LE(off);
        if (type !== 1) continue; // PT_LOAD
        const fileOff = buffer.readUInt32LE(off + 4);
        const vaddr = buffer.readUInt32LE(off + 8);
        const paddr = buffer.readUInt32LE(off + 12);
        const filesz = buffer.readUInt32LE(off + 16);
        const memsz = buffer.readUInt32LE(off + 20);
        if (filesz > memsz || fileOff + filesz > buffer.length || memsz === 0) continue;
        segments.push({ addr: paddr || vaddr, data: buffer.subarray(fileOff, fileOff + filesz), memorySize: memsz });
    }

    const sections = [];
    for (let i = 0; i < shnum; i++) {
        const off = shoff + i * shentsize;
        if (off + 40 > buffer.length) break;
        sections.push({
            type: buffer.readUInt32LE(off + 4),
            flags: buffer.readUInt32LE(off + 8),
            addr: buffer.readUInt32LE(off + 12),
            offset: buffer.readUInt32LE(off + 16),
            size: buffer.readUInt32LE(off + 20),
            link: buffer.readUInt32LE(off + 24),
            entsize: buffer.readUInt32LE(off + 36),
        });
    }

    if (segments.length === 0) {
        for (const sec of sections) {
            if (sec.type !== 1 || (sec.flags & 2) === 0 || sec.size === 0 || sec.offset + sec.size > buffer.length) continue;
            segments.push({ addr: sec.addr, data: buffer.subarray(sec.offset, sec.offset + sec.size) });
        }
    }

    const symbols = [];
    for (const sec of sections) {
        if (sec.type !== 2 || !sec.entsize) continue; // SHT_SYMTAB
        const strSec = sections[sec.link];
        if (!strSec || strSec.offset + strSec.size > buffer.length) continue;
        const strTab = buffer.subarray(strSec.offset, strSec.offset + strSec.size);
        for (let pos = sec.offset; pos + 16 <= sec.offset + sec.size && pos + 16 <= buffer.length; pos += sec.entsize) {
            const nameOff = buffer.readUInt32LE(pos);
            const value = buffer.readUInt32LE(pos + 4);
            const size = buffer.readUInt32LE(pos + 8);
            const info = buffer[pos + 12];
            if ((info & 0x0f) !== 2 || value === 0) continue; // STT_FUNC
            let end = nameOff;
            while (end < strTab.length && strTab[end] !== 0) end++;
            const name = strTab.subarray(nameOff, end).toString('utf8');
            if (name) symbols.push({ name, addr: thumbSymbols ? (value & ~1) >>> 0 : value, size });
        }
    }
    symbols.sort((a, b) => a.addr - b.addr);
    return { segments, symbols };
}

function resolveSymbol(symbols, addr) {
    let best = null;
    for (const sym of symbols) {
        if (sym.addr === addr) return sym.name;
        if (sym.addr <= addr && sym.size > 0 && addr < sym.addr + sym.size) best = sym;
    }
    if (best) return `${best.name}+0x${(addr - best.addr).toString(16)}`;
    return `sub_0x${addr.toString(16)}`;
}

function discoverVectors(ex, handle, tableBase, flashBase, flashSize, sramBase, sramSize, irqCount) {
    const vectors = [];
    const total = 16 + irqCount;
    for (let exc = 1; exc < total; exc++) {
        const raw = ex.cortex_emu_read32(handle, (tableBase + exc * 4) >>> 0) >>> 0;
        if (raw === 0 || raw === 0xffffffff || (raw & 1) === 0) continue;
        const addr = (raw & ~1) >>> 0;
        const inFlash = addr >= flashBase && addr < flashBase + flashSize;
        const inSram = addr >= sramBase && addr < sramBase + sramSize;
        if (!inFlash && !inSram) continue;
        vectors.push({ exception: exc, irq: exc >= 16 ? exc - 16 : null, addr });
    }
    return vectors;
}

/**
 * Fixed-priority Response-Time Analysis (RTA):
 *   R_i = C_i + sum_{j in hp(i)} ceil(R_i / T_j) * C_j
 * @param {Array<{id: string, priority: number, wcetCycles: number, periodCycles: number, deadlineCycles?: number}>} tasks
 */
function computeResponseTimeAnalysis(tasks) {
    const ordered = [...tasks].sort((a, b) => a.priority - b.priority);
    const out = [];
    for (let i = 0; i < ordered.length; i++) {
        const task = ordered[i];
        const deadline = task.deadlineCycles ?? task.periodCycles;
        const blocking = task.blockingCycles ?? 0;
        const jitter = task.jitterCycles ?? 0;
        const badPriority = typeof task.priority !== 'number' || !Number.isInteger(task.priority) || task.priority < 0;
        const badBlocking = typeof blocking !== 'number' || !Number.isFinite(blocking) || blocking < 0;
        const badJitter = typeof jitter !== 'number' || !Number.isFinite(jitter) || jitter < 0;
        const badDeadline = typeof deadline !== 'number' || !Number.isFinite(deadline) || deadline <= 0;
        const hpUnresolved = ordered.some((hp, j) => {
            if (j === i || hp.priority > task.priority) return false;
            const hpJitter = hp.jitterCycles ?? 0;
            const hpBlocking = hp.blockingCycles ?? 0;
            const hpDeadline = hp.deadlineCycles ?? hp.periodCycles;
            return (
                hp.wcetClassification === 'unresolved' ||
                typeof hp.priority !== 'number' || !Number.isInteger(hp.priority) || hp.priority < 0 ||
                typeof hpJitter !== 'number' || !Number.isFinite(hpJitter) || hpJitter < 0 ||
                typeof hpBlocking !== 'number' || !Number.isFinite(hpBlocking) || hpBlocking < 0 ||
                typeof hpDeadline !== 'number' || !Number.isFinite(hpDeadline) || hpDeadline <= 0 ||
                !Number.isFinite(hp.wcetCycles) || hp.wcetCycles == null || hp.wcetCycles < 0 ||
                !Number.isFinite(hp.periodCycles) || hp.periodCycles == null || hp.periodCycles <= 0 || hp.periodSource === 'inferred-average-unsafe'
            );
        });
        const selfWcetUnresolved = task.wcetClassification === 'unresolved' || !Number.isFinite(task.wcetCycles) || task.wcetCycles == null || task.wcetCycles < 0;
        const selfPeriodUnresolved = task.periodSource === 'inferred-average-unsafe' || !Number.isFinite(task.periodCycles) || task.periodCycles == null || task.periodCycles <= 0;
        if (badPriority || badBlocking || badJitter || badDeadline || selfWcetUnresolved || selfPeriodUnresolved || hpUnresolved) {
            out.push({
                id: task.id,
                priority: task.priority,
                wcetCycles: selfWcetUnresolved ? null : task.wcetCycles,
                responseCycles: null,
                periodCycles: selfPeriodUnresolved ? null : task.periodCycles,
                observedAvgPeriodCycles: task.observedAvgPeriodCycles ?? null,
                periodSource: task.periodSource || (selfPeriodUnresolved ? 'missing' : 'annotated'),
                deadlineCycles: !badDeadline ? deadline : null,
                utilizationPct: null,
                schedulable: false,
                rtaStatus: badPriority ? 'invalid-priority'
                    : badBlocking ? 'invalid-blocking'
                    : badJitter ? 'invalid-jitter'
                    : selfWcetUnresolved ? 'unresolved-wcet'
                    : selfPeriodUnresolved ? 'unresolved-isr-period'
                    : badDeadline ? 'invalid-deadline'
                    : 'unresolved-higher-priority',
            });
            continue;
        }

        // Necessary sustainability check: total utilization at priority <= task.priority must be <= 100% (WCET-26)
        let bandUtil = 0;
        // A deadline result inherits the assumptions of every interfering task.
        // Plain numeric budgets remain explicit caller-supplied bounds.
        let conditional = false;
        for (let j = 0; j < ordered.length; j++) {
            const other = ordered[j];
            if (other.priority <= task.priority) {
                bandUtil += other.wcetCycles / other.periodCycles;
                if (other.wcetClassification != null && other.wcetClassification !== 'calibrated-bound') {
                    conditional = true;
                }
            }
        }
        if (bandUtil > 1.0 + 1e-12) {
            out.push({
                id: task.id,
                priority: task.priority,
                wcetCycles: task.wcetCycles,
                responseCycles: null,
                periodCycles: task.periodCycles,
                periodSource: task.periodSource || 'annotated',
                deadlineCycles: deadline,
                utilizationPct: Number((bandUtil * 100).toFixed(2)),
                schedulable: false,
                rtaStatus: 'utilization-exceeds-100pct',
            });
            continue;
        }

        // Busy-period Response-Time Analysis supporting arbitrary deadlines (D > T),
        // same-priority peers (non-preemptive FIFO), blocking, and release jitter.
        let worstR = 0;
        let converged = true;
        let schedulable = true;
        const maxJobs = 1000;
        for (let q = 0; q < maxJobs; q++) {
            let w = blocking + (q + 1) * task.wcetCycles;
            let jobConverged = false;
            for (let iter = 0; iter < 100; iter++) {
                if (!Number.isFinite(w) || w > Number.MAX_SAFE_INTEGER) {
                    jobConverged = false;
                    break;
                }
                let interference = 0;
                for (let j = 0; j < ordered.length; j++) {
                    if (j === i) continue;
                    const other = ordered[j];
                    const oj = other.jitterCycles ?? 0;
                    if (other.priority < task.priority) {
                        interference += Math.ceil((w + oj) / other.periodCycles) * other.wcetCycles;
                    } else if (other.priority === task.priority) {
                        // Non-preemptive FIFO peer at same priority: all arrivals up to (q*T_i + J_i) can precede job q
                        interference += (Math.floor((q * task.periodCycles + jitter + oj) / other.periodCycles) + 1) * other.wcetCycles;
                    }
                }
                const next = blocking + (q + 1) * task.wcetCycles + interference;
                const resp = next - q * task.periodCycles + jitter;
                if (resp > deadline) {
                    worstR = Math.max(worstR, resp);
                    schedulable = false;
                    jobConverged = true;
                    break;
                }
                if (next === w) {
                    jobConverged = true;
                    break;
                }
                w = next;
            }
            if (!jobConverged) {
                converged = false;
                break;
            }
            const respQ = w - q * task.periodCycles + jitter;
            if (respQ > worstR) worstR = respQ;
            if (!schedulable) break;
            if (w <= (q + 1) * task.periodCycles) break;
            if (q === maxJobs - 1) {
                converged = false;
            }
        }

        if (!converged) {
            out.push({
                id: task.id,
                priority: task.priority,
                wcetCycles: task.wcetCycles,
                responseCycles: null,
                periodCycles: task.periodCycles,
                periodSource: task.periodSource || 'annotated',
                deadlineCycles: deadline,
                utilizationPct: null,
                schedulable: false,
                rtaStatus: 'non-convergent',
            });
            continue;
        }
        if (worstR > deadline) schedulable = false;
        out.push({
            id: task.id,
            priority: task.priority,
            wcetCycles: task.wcetCycles,
            responseCycles: worstR,
            periodCycles: task.periodCycles,
            periodSource: task.periodSource || 'annotated',
            deadlineCycles: deadline,
            utilizationPct: deadline > 0 ? Number(((worstR / deadline) * 100).toFixed(2)) : null,
            schedulable,
            rtaStatus: conditional ? 'conditional' : 'verified',
        });
    }
    return out;
}

const { pathToFileURL } = require('node:url');

const RISCV_MCUS = {
    'rp2350-rv': {
        id: 'rp2350-rv',
        architecture: 'riscv32',
        memory: { flashBase: '0x10000000', flashSize: 4 * 1024 * 1024, sramBase: '0x20000000', sramSize: 520 * 1024, resetClockHz: 150000000, irqCount: 52 },
        codeRange: { start: 0x10000000, end: 0x10400000 },
        mtvecReg: 36,
        vectorKind: 'direct',
    },
    ch32v003: {
        id: 'ch32v003',
        architecture: 'riscv32',
        memory: { flashBase: '0x00000000', flashSize: 16384, sramBase: '0x20000000', sramSize: 2048, resetClockHz: 48000000, irqCount: 39 },
        codeRange: { start: 0x00000000, end: 0x08004000 },
        mtvecReg: 20,
        vectorKind: 'qingke',
        vtfCount: 2,
    },
    esp32c3: {
        id: 'esp32c3',
        architecture: 'riscv32',
        memory: { flashBase: '0x42000000', flashSize: 4 * 1024 * 1024, sramBase: '0x3FC80000', sramSize: 384 * 1024, resetClockHz: 160000000, irqCount: 31 },
        codeRange: { start: 0x4037c000, end: 0x42400000 },
        mtvecReg: 36,
        vectorKind: 'esp32c3',
    },
    ch32v307: {
        id: 'ch32v307',
        architecture: 'riscv32',
        memory: { flashBase: '0x00000000', flashSize: 256 * 1024, sramBase: '0x20000000', sramSize: 64 * 1024, resetClockHz: 144000000, irqCount: 104 },
        codeRange: { start: 0x00000000, end: 0x08040000 },
        mtvecReg: 36,
        vectorKind: 'qingke',
        vtfCount: 4,
    },
    ch32v208: {
        id: 'ch32v208',
        architecture: 'riscv32',
        memory: { flashBase: '0x00000000', flashSize: 128 * 1024, sramBase: '0x20000000', sramSize: 64 * 1024, resetClockHz: 144000000, irqCount: 104 },
        codeRange: { start: 0x00000000, end: 0x08020000 },
        mtvecReg: 36,
        vectorKind: 'qingke',
        vtfCount: 4,
    },
    esp8266: {
        id: 'esp8266',
        architecture: 'xtensa',
        memory: { flashBase: '0x40200000', flashSize: 1024 * 1024, sramBase: '0x3FFE8000', sramSize: 96 * 1024, resetClockHz: 80000000, irqCount: 15 },
        codeRange: { start: 0x40100000, end: 0x40600000 },
        mtvecReg: 19, /* VECBASE in Xtensa register table */
        vectorKind: 'xtensa-lx106',
    },
    esp32: {
        id: 'esp32',
        architecture: 'xtensa',
        memory: { flashBase: '0x400D0000', flashSize: 4 * 1024 * 1024, sramBase: '0x3FFAE000', sramSize: 328 * 1024, resetClockHz: 240000000, irqCount: 32 },
        codeRange: { start: 0x40070000, end: 0x404d0000 },
        mtvecReg: 19, /* VECBASE in Xtensa register table */
        vectorKind: 'xtensa-lx6',
    },
};
RISCV_MCUS.ch32v307vct6 = RISCV_MCUS.ch32v307;
RISCV_MCUS.ch32v208wbu6 = RISCV_MCUS.ch32v208;
RISCV_MCUS.esp8266ex = RISCV_MCUS.esp8266;

function loadMcuDescriptor(mcuId) {
    if (RISCV_MCUS[mcuId]) return RISCV_MCUS[mcuId];
    const matrix = JSON.parse(fs.readFileSync(MATRIX_PATH, 'utf8'));
    const entry = matrix.mcus.find(m => m.id === mcuId);
    if (!entry) {
        const all = [...matrix.mcus.map(m => m.id), ...Object.keys(RISCV_MCUS)];
        throw new Error(`Unknown MCU id "${mcuId}". Available: ${all.join(', ')}`);
    }
    return entry;
}

// The machine profiles expose no common scheduler or hardware priority
// numbering. Bind explicit fixed-priority tasks to their own core and context.
function machineTaskRta(tasks, routines, coreCount, invalidRun) {
    if (!Array.isArray(tasks)) throw new TypeError('Expected an array of tasks');
    const groups = Array.from({ length: coreCount }, () => []);
    for (const task of tasks) {
        const core = task?.core ?? 0;
        if (!task || typeof task.id !== 'string' || !task.id || !Number.isInteger(core) ||
            core < 0 || core >= coreCount || !Number.isInteger(task.entryPc) ||
            task.entryPc < 0 || task.entryPc > 0xffffffff ||
            (task.exception != null && (!Number.isInteger(task.exception) || task.exception < 0))) {
            throw new TypeError('Expected named tasks with valid core, entryPc and optional exception');
        }
        const matches = routines.filter(r => r.core === core && Number(r.entryPc) === task.entryPc &&
            (task.exception == null || task.exception === r.exception));
        const routine = !invalidRun && matches.length === 1 ? matches[0] : null;
        groups[core].push({
            ...task,
            wcetCycles: routine?.hybridWcetCycles ?? null,
            wcetClassification: routine?.wcetClassification ?? 'unresolved',
        });
    }
    return groups.flatMap((group, core) => computeResponseTimeAnalysis(group).map(row => ({
        ...row, core, rtaStatus: row.rtaStatus === 'verified' ? 'conditional' : row.rtaStatus,
    })));
}

async function analyzeRiscvFirmware(options, mcu, firmwareBytes, ex) {
    const { EmuMachine, EmuWcetProfiler } = await import(pathToFileURL(path.join(ROOT, 'wasm', 'emu_machine.mjs')).href);
    const maxCycles = options.cycles ?? 200000;
    const clockHz = options.clockHz || mcu.memory.resetClockHz;
    const deadlineUs = options.deadlineUs || 0;
    const timing = getTimingModel(mcu.id, options.timingModel || null);
    const bootFromRom = options.esp8266RomPath != null;

    let m;
    if (mcu.id === 'rp2350-rv') m = EmuMachine.createRp2350Rv(ex);
    else if (mcu.id === 'ch32v003') m = EmuMachine.createCh32v003(ex, 0, 0);
    else if (mcu.id === 'esp32c3') m = EmuMachine.createEsp32c3(ex, 4 * 1024 * 1024);
    else if (mcu.id === 'esp8266') {
        const flashSize = bootFromRom
            ? Math.max(mcu.memory.flashSize, Math.ceil(firmwareBytes.length / 65536) * 65536)
            : mcu.memory.flashSize;
        m = EmuMachine.createEsp8266(ex, flashSize, clockHz === 160000000 ? 160000000 : 80000000);
    }
    else if (mcu.id === 'esp32') m = EmuMachine.createEsp32(ex, 2, 4 * 1024 * 1024, 0, clockHz);
    else if (mcu.id === 'ch32v208') m = EmuMachine.createCh32v208(ex, 0);
    else m = EmuMachine.createCh32v307(ex, 0, 0);

    const prof = new EmuWcetProfiler(ex);
    try {
        const elf = parseElf32(firmwareBytes);
        const archCode = mcu.architecture === 'xtensa' ? 3 : 2;
        let symbols = elf ? elf.symbols : [];
        if (options.symbolsElf || options.symbolsElfPath) {
            const symBytes = Buffer.isBuffer(options.symbolsElf) ? options.symbolsElf : fs.readFileSync(options.symbolsElfPath);
            const symElf = parseElf32(symBytes);
            if (symElf && symElf.symbols.length > 0) symbols = symElf.symbols;
        }
        let entry = Number.parseInt(mcu.memory.flashBase, 16) >>> 0;
        if (bootFromRom) {
            m.loadEsp8266Rom(fs.readFileSync(options.esp8266RomPath));
            m.loadEsp8266Flash(0, firmwareBytes);
            if (options.esp8266IdentityPath) {
                const { otp, flashJedecId } = JSON.parse(fs.readFileSync(options.esp8266IdentityPath, 'utf8'));
                m.esp8266SetIdentity(otp, flashJedecId);
            }
            entry = Number(m.readRegister(0, 16));
        } else if (elf) {
            const info = m.loadElf(new Uint8Array(firmwareBytes), archCode);
            entry = Number(info.entry) >>> 0;
        } else if ((mcu.id === 'esp32c3' || mcu.id === 'esp8266' || mcu.id === 'esp32') && firmwareBytes.length >= 24 && firmwareBytes[0] === 0xe9) {
            const info = m.loadEspImage(new Uint8Array(firmwareBytes), archCode);
            entry = Number(info.entry) >>> 0;
        } else if (mcu.id === 'ch32v003') {
            m.loadCh32Flash(0, new Uint8Array(firmwareBytes));
        } else if (mcu.id === 'ch32v307') {
            m.loadCh32v307Flash(0, new Uint8Array(firmwareBytes));
        } else if (mcu.id === 'ch32v208') {
            m.loadCh32v208Flash(0, new Uint8Array(firmwareBytes));
        } else if (mcu.id === 'esp32c3') {
            m.loadEsp32c3Flash(0, new Uint8Array(firmwareBytes));
        } else if (mcu.id === 'esp8266') {
            m.loadEsp8266Flash(0, new Uint8Array(firmwareBytes));
        } else if (mcu.id === 'esp32') {
            m.loadEsp32Flash(0, new Uint8Array(firmwareBytes));
        } else {
            throw new Error(`Unsupported raw binary format for ${mcu.id}; provide an ELF32 or ESP image`);
        }

        m.resetCpu(0, entry);
        prof.attach(m);

        let totalFaults = 0;
        let firstBootFault = null;
        const bootUart = [];
        const targetTime = BigInt(maxCycles);
        while (m.time() < targetTime) {
            const ev = m.step();
            if (bootFromRom) {
                for (let byte; (byte = m.esp8266UartPopTx(0)) >= 0;) {
                    if (bootUart.length < 16384) bootUart.push(byte);
                }
                while (m.esp8266UartPopTx(1) >= 0) { /* Drain the second UART as well. */ }
            }
            if (ev.outcome === 4 || (bootFromRom && ev.fault)) { // EMU_EXCEPTION or backend fault
                totalFaults++;
                if (bootFromRom) {
                    const address = Number(ev.address);
                    const opcode = [];
                    for (let i = 0; i < (ev.length || 3); i++) {
                        try { opcode.push(Number(m.read(0, address + i, 1))); } catch { break; }
                    }
                    firstBootFault = {
                        pc: '0x' + address.toString(16),
                        opcode: Buffer.from(opcode).toString('hex'),
                        exception: ev.exception,
                        fault: ev.fault,
                        excvaddr: '0x' + m.readRegister(0, 22).toString(16),
                    };
                    break;
                }
            }
        }
        const totalCyclesExecuted = Number(m.time());

        const readMemForCore = (coreId) => (addr, width) => {
            try { return Number(m.read(coreId, addr >>> 0, width)); } catch { return 0; }
        };
        const isValidCode = (a) => (a >= mcu.codeRange.start && a < mcu.codeRange.end) ||
            (bootFromRom && a >= 0x40000000 && a < 0x40010000);
        const maxProbeCores = (mcu.id === 'esp32' || mcu.id === 'rp2350-rv') ? 2 : 1;
        const activeVtors = {};
        const vectors = [];
        for (let c = 0; c < maxProbeCores; c++) {
            let vtor;
            try {
                vtor = Number(m.readRegister(c, mcu.mtvecReg)) >>> 0;
            } catch {
                break;
            }
            activeVtors[c] = '0x' + vtor.toString(16);
            const readMem = readMemForCore(c);
            let coreVectors = [];
            if (mcu.vectorKind === 'qingke') {
                const vtfIdr = readMem(0xe000e060, 4);
                const vtfAddrs = [];
                for (let k = 0; k < (mcu.vtfCount || 2); k++) vtfAddrs.push(readMem(0xe000e080 + k * 4, 4));
                coreVectors = engine.discoverQingkeVectors(readMem, vtor, {
                    irqCount: mcu.memory.irqCount,
                    vtfIdr,
                    vtfAddrs,
                    isValidCodeAddr: isValidCode,
                });
            } else if (mcu.vectorKind === 'esp32c3') {
                const enabledMask = readMem(0x600c2104, 4);
                coreVectors = engine.discoverEsp32c3Vectors(readMem, vtor, { enabledMask, isValidCodeAddr: isValidCode });
            } else if (mcu.vectorKind === 'xtensa-lx106' || mcu.vectorKind === 'xtensa-lx6') {
                coreVectors = engine.discoverXtensaVectors(vtor, { isLx6: mcu.vectorKind === 'xtensa-lx6', isValidCodeAddr: isValidCode });
            }
            for (const v of coreVectors) vectors.push({ ...v, core: c });
        }
        const mtvec = Number(m.readRegister(0, mcu.mtvecReg)) >>> 0;

        const decodersByCore = new Map();
        const getDecoderForCore = (coreId) => {
            if (!decodersByCore.has(coreId)) decodersByCore.set(coreId, engine.createMachineDecoder(m, coreId));
            return decodersByCore.get(coreId);
        };
        const loopBounds = options.loopBounds || {};
        const validationErrors = engine.validateAnnotations({
            timing,
            loopBounds,
            recursionBounds: options.recursionBounds || null,
            indirectTargets: options.indirectTargets || null,
            loopSafetyFactor: options.loopSafetyFactor ?? 1.0,
            maxInsns: options.maxInsns ?? 2048,
            clockHz,
        });

        const profRoutines = prof.routines();
        const profLoops = prof.loops();
        const profEdges = prof.edges();
        const profOverflows = prof.overflows();
        if (profOverflows > 0) {
            validationErrors.push({ kind: "profiler-capacity-exceeded", detail: `${profOverflows} profiling events were dropped` });
        }
        const dynamicEdges = profEdges.map(e => ({ core: e.core ?? 0, srcPcNum: e.srcPc >>> 0, dstPcNum: e.dstPc >>> 0, count: e.count }));
        const measuredLoopsByCore = new Map();
        const measuredLoopsAll = [];
        for (const l of profLoops) {
            const coreId = l.core ?? 0;
            const rec = {
                core: coreId,
                branchPc: l.branchPc >>> 0,
                targetPc: l.targetPc >>> 0,
                executions: l.executions,
                minIters: l.minIters,
                maxIters: l.maxIters,
                totalIters: l.totalIters,
            };
            if (!measuredLoopsByCore.has(coreId)) measuredLoopsByCore.set(coreId, new Map());
            measuredLoopsByCore.get(coreId).set(`${rec.branchPc}:${rec.targetPc}`, rec);
            measuredLoopsAll.push(rec);
        }

        const routineEntries = new Map();
        for (const r of profRoutines) {
            const coreId = r.core ?? 0;
            const key = `${coreId}:${r.entryPc >>> 0}:${r.exception}`;
            routineEntries.set(key, {
                core: coreId,
                entryPcNum: r.entryPc >>> 0,
                excNum: r.exception,
                calls: r.calls,
                bcetCycles: r.bcetCycles,
                wcetCycles: r.wcetCycles,
                maxSelfCycles: r.maxSelfCycles,
                totalCycles: r.totalCycles,
            });
        }
        const requestedEntryPoints = [];
        const missingEntryPoints = [];
        for (const req of options.entryPoints || []) {
            requestedEntryPoints.push(String(req));
            let addr = null;
            if (typeof req === 'number') addr = req >>> 0;
            else if (typeof req === 'string' && /^0x[0-9a-f]+$/i.test(req)) addr = Number.parseInt(req, 16) >>> 0;
            else {
                const sym = symbols.find(s => s.name === req);
                if (sym) addr = sym.addr >>> 0;
            }
            if (addr == null) {
                missingEntryPoints.push(String(req));
                continue;
            }
            const key = `0:${addr}:0`;
            if (!routineEntries.has(key)) {
                routineEntries.set(key, { core: 0, entryPcNum: addr, excNum: 0, calls: 0, bcetCycles: 0, wcetCycles: 0, maxSelfCycles: 0, totalCycles: 0 });
            }
        }
        if (routineEntries.size === 0) {
            routineEntries.set(`0:${entry}:0`, { core: 0, entryPcNum: entry, excNum: 0, calls: 0, bcetCycles: 0, wcetCycles: 0, maxSelfCycles: 0, totalCycles: 0 });
        }

        const cfgByEntry = new Map();
        const cacheByCore = new Map();
        const routines = [];
        const unboundedMap = new Map();
        const entryPcs = new Set();
        for (const r of routineEntries.values()) {
            const coreId = r.core ?? 0;
            entryPcs.add(r.entryPcNum);
            if (!cacheByCore.has(coreId)) cacheByCore.set(coreId, new Map());
            const coreDynamicEdges = dynamicEdges.filter(e => e.core === coreId);
            const hybridCtx = {
                range: mcu.codeRange,
                dynamicEdges: coreDynamicEdges,
                measuredLoops: measuredLoopsByCore.get(coreId) || new Map(),
                calleeIsrs: new Map(),
                activeExc: r.excNum,
                loopBounds,
                recursionBounds: options.recursionBounds || null,
                indirectTargets: options.indirectTargets || null,
                loopSafetyFactor: options.loopSafetyFactor ?? 1.0,
                maxInsns: options.maxInsns ?? 2048,
                trustObservedLoopBounds: Boolean(options.trustObservedLoopBounds),
                trustDynamicIndirectTargets: Boolean(options.trustDynamicIndirectTargets),
                allowObservedIsrSpecialization: Boolean(options.allowObservedIsrSpecialization),
                timing,
                symbols,
                cache: cacheByCore.get(coreId),
                cfgByEntry,
            };
            const hybrid = engine.solveHybridFunctionWcet(getDecoderForCore(coreId), r.entryPcNum, hybridCtx);
            const isrOverhead = r.excNum > 0 ? (timing.irqEntryCycles + timing.irqExitCycles) : 0;
            const rawStatic = Number.isFinite(hybrid.wcetCycles) ? (hybrid.wcetCycles + isrOverhead) : null;
            const hybridCycles = rawStatic != null ? Math.max(r.wcetCycles, rawStatic) : null;
            for (const u of hybrid.unboundedLoops) unboundedMap.set(`${coreId}:${u.branchPc}:${u.headerPc}`, { ...u, core: coreId });
            const classification = engine.classifyWcetBound({
                calibration: timing.calibration,
                unboundedLoops: hybrid.unboundedLoops,
                unresolvedReasons: hybrid.unresolvedReasons,
                assumptions: hybrid.assumptions,
                isConditional: hybrid.isConditional,
            });
            const maxUs = Number(((r.wcetCycles / clockHz) * 1e6).toFixed(3));
            const hybridUs = hybridCycles != null ? Number(((hybridCycles / clockHz) * 1e6).toFixed(3)) : null;
            routines.push({
                core: coreId,
                name: engine.resolveSymbol(symbols, r.entryPcNum),
                entryPc: '0x' + r.entryPcNum.toString(16),
                exception: r.excNum,
                isIsr: r.excNum > 0,
                calls: r.calls,
                bcetCycles: r.bcetCycles,
                wcetCycles: r.wcetCycles,
                measuredWcetCycles: r.wcetCycles,
                staticEstimateCycles: rawStatic,
                hybridWcetCycles: hybridCycles,
                maxSelfCycles: r.maxSelfCycles,
                avgCycles: r.calls > 0 ? Number((r.totalCycles / r.calls).toFixed(1)) : 0,
                wcetUs: maxUs,
                hybridWcetUs: hybridUs,
                deadlinePct: (deadlineUs > 0 && hybridUs != null) ? Number(((hybridUs / deadlineUs) * 100).toFixed(2)) : null,
                wcetClassification: classification,
                assumptions: hybrid.assumptions,
                unsafeAssumptions: hybrid.unsafeAssumptions || [],
                unresolvedReasons: hybrid.unresolvedReasons,
            });
        }
        routines.sort((a, b) => (b.hybridWcetCycles ?? Infinity) - (a.hybridWcetCycles ?? Infinity));

        const callGraph = engine.buildCallGraph(entryPcs, cfgByEntry, dynamicEdges, mcu.codeRange, symbols);
        const summary = {
            calibrated: routines.filter(r => r.wcetClassification === 'calibrated-bound').length,
            estimated: routines.filter(r => r.wcetClassification === 'estimated-bound').length,
            conditional: routines.filter(r => r.wcetClassification === 'conditional-bound').length,
            unresolved: routines.filter(r => r.wcetClassification === 'unresolved').length,
        };
        const loops = measuredLoopsAll.map(l => ({
            core: l.core,
            enclosing: engine.resolveSymbol(symbols, l.targetPc),
            headerPc: '0x' + l.targetPc.toString(16),
            branchPc: '0x' + l.branchPc.toString(16),
            executions: l.executions,
            minIters: l.minIters,
            maxIters: l.maxIters,
            totalIters: l.totalIters,
            boundSource: (loopBounds['0x' + l.targetPc.toString(16)] != null || loopBounds['0x' + l.branchPc.toString(16)] != null)
                ? 'annotated'
                : 'measured',
        })).sort((a, b) => b.maxIters - a.maxIters);

        const analyzedIsrContexts = new Set(routines.filter(r => r.isIsr).map(r => `${r.core}:${r.exception}:${Number.parseInt(r.entryPc, 16) >>> 0}`));
        const disabledVectors = new Set(Array.isArray(options.disabledVectors) ? options.disabledVectors.map(Number) : []);
        const unexercisedVectors = vectors
            .filter(v => !disabledVectors.has(v.exception) && !analyzedIsrContexts.has(`${v.core ?? 0}:${v.exception}:${v.addr >>> 0}`))
            .map(v => ({ core: v.core ?? 0, exception: v.exception, addr: '0x' + (v.addr >>> 0).toString(16), name: engine.resolveSymbol(symbols, v.addr >>> 0), source: v.source }));

        return {
            mcu: mcu.id,
            architecture: mcu.architecture,
            clockHz,
            timingModel: timing,
            cyclesExecuted: totalCyclesExecuted,
            deadlineUs,
            faults: totalFaults,
            ...(bootFromRom ? { boot: {
                entry: '0x' + entry.toString(16),
                firstFault: firstBootFault,
                uart0: Buffer.from(bootUart).toString('latin1'),
            } } : {}),
            activeVtor: '0x' + mtvec.toString(16),
            activeVtors,
            vectorsDetected: vectors.length,
            routines,
            loops,
            unboundedLoops: [...unboundedMap.values()],
            indirectEdges: dynamicEdges.map(e => ({
                from: engine.resolveSymbol(symbols, e.srcPcNum),
                srcPc: '0x' + e.srcPcNum.toString(16),
                to: engine.resolveSymbol(symbols, e.dstPcNum),
                dstPc: '0x' + e.dstPcNum.toString(16),
                count: e.count,
            })),
            callGraph,
            summary,
            rta: machineTaskRta(options.tasks ?? [], routines, maxProbeCores,
                totalFaults !== 0 || validationErrors.length !== 0),
            validationErrors,
            coverage: {
                detectedVectors: vectors.length,
                analyzedRoutines: routines.length,
                unexercisedVectors,
                requestedEntryPoints,
                missingEntryPoints,
            },
        };
    } finally {
        prof.destroy();
        m.destroy();
    }
}

async function analyzeN76e003Firmware(options, firmware, ex) {
    const { EmuMachine, EmuWcetProfiler } = await import('../wasm/emu_machine.mjs');
    const clockHz = options.clockHz ?? 16000000;
    const maxCycles = options.cycles ?? 200000;
    if (!Number.isSafeInteger(maxCycles) || maxCycles <= 0) throw new RangeError('Invalid N76E003 cycle budget');
    const tasks = options.tasks ?? [];
    if (!Array.isArray(tasks) || tasks.some(task =>
        !task || typeof task.id !== 'string' || !Number.isInteger(task.entryPc) || task.entryPc < 0 ||
        task.entryPc >= firmware.length)) throw new TypeError('Expected tasks with named APROM entry addresses');
    const machine = EmuMachine.createN76e003(ex, firmware, clockHz);
    const profiler = new EmuWcetProfiler(ex);
    try {
        profiler.attach(machine);
        const status = machine.run(BigInt(maxCycles));
        const timingModel = {
            takenBranchPenalty: 0, callPenalty: 0, flashWaitStates: 0,
            irqEntryCycles: 4, irqExitCycles: 0,
            ...options.timingModel,
            timerIrqReleaseDelayCycles: 6,
            timerIrqDefaultBlockingCycles: 11,
            calibration: 'partial-silicon-calibration',
            calibrationEvidence: 'coverage/n76e003-timing.json',
            calibrationNotes: 'N76E003 opcode timing and internal Timer 0/1 modes 0–2 are measured on one fixture. ' +
                'Isolated Timer 0–3 overflow measurements through RETI cover 256 cases with up to three clocks ' +
                'of foreground blocking. RTA allows six clocks for release, including one extra for Timer 2. ' +
                'The default eleven clocks of blocking are an assumption. Include masking, control writes and ' +
                'nonpreemptible work in the blocking bound. Restart carry can shorten the first Timer 3 interval. ' +
                'ADC settling, live clock changes and arbitrary interrupt interference are outside this calibration.',
        };
        const requested = [0, ...(options.entryPoints ?? []), ...tasks.map(task => task.entryPc)];
        const report = engine.analyzeMachineProfile({
            machine, profiler, clockHz, timingModel,
            codeRange: { start: 0, end: firmware.length },
            loopBounds: options.loopBounds,
            entryPoints: [...new Set(requested)],
            maxInsns: options.maxInsns,
            deadlineUs: options.deadlineUs,
        });
        // Sticky device flag survives a switch back to the initial clock.
        const clockChanged = machine.read(0, 0x10281, 1) !== 0n;
        const flashChanged = machine.read(0, 0x10284, 1) !== 0n;
        if (clockChanged || flashChanged) {
            const reasons = [];
            if (clockChanged) reasons.push({ kind: 'variable-sysclk',
                detail: 'N76E003 SYSCLK changed during profiling. Fixed-frequency time and response bounds are unavailable.' });
            if (flashChanged) reasons.push({ kind: 'aprom-modified',
                detail: 'N76E003 APROM changed during profiling. Measured IAP stalls do not bound self-modifying code.' });
            report.validationErrors.push(...reasons);
            for (const routine of report.routines) {
                routine.wcetUs = routine.hybridWcetUs = routine.deadlinePct = null;
                routine.hybridWcetCycles = null;
                routine.wcetClassification = 'unresolved';
                routine.unresolvedReasons = [...(routine.unresolvedReasons ?? []), ...reasons];
            }
            report.summary = { calibrated: 0, estimated: 0, conditional: 0, unresolved: report.routines.length };
        }
        const timerVectors = new Set([0x0b, 0x1b, 0x2b, 0x83]);
        const timerIsrs = report.routines.filter(r => r.isIsr && timerVectors.has(Number(r.entryPc)));
        const tasksWithBounds = tasks.map(task => {
            const timer = timerVectors.has(task.entryPc);
            const routine = (timer ? timerIsrs : report.routines).find(r => Number(r.entryPc) === task.entryPc);
            const jitter = task.jitterCycles ?? 0;
            const latency = timer ? {
                jitterCycles: Number.isFinite(jitter) && jitter >= 0 ? jitter + timingModel.timerIrqReleaseDelayCycles : jitter,
                blockingCycles: task.blockingCycles ?? timingModel.timerIrqDefaultBlockingCycles,
            } : {};
            return { ...task, ...latency, periodSource: 'annotated', wcetCycles: status || clockChanged || flashChanged ? null : routine?.hybridWcetCycles,
                wcetClassification: status || clockChanged || flashChanged ? 'unresolved' : routine?.wcetClassification ?? 'unresolved' };
        });
        const rta = computeResponseTimeAnalysis(tasksWithBounds).map(result =>
            result.rtaStatus === 'verified' ? { ...result, rtaStatus: 'conditional' } : result);
        return { ...report, mcu: 'n76e003', architecture: 'mcs51', cyclesExecuted: Number(machine.time()),
            deadlineUs: options.deadlineUs ?? 0, faults: status ? 1 : 0, executionStatus: status,
            vectorsDetected: new Set(timerIsrs.map(r => r.entryPc)).size, rta };
    } finally {
        profiler.detach(machine);
        profiler.destroy();
        machine.destroy();
    }
}

async function analyzeBl2028nFirmware(options, firmware, ex) {
    const { EmuMachine, EmuWcetProfiler } = await import('../wasm/emu_machine.mjs');
    const timing = options.timingModel ?? {};
    const scenario = timing.bl2028nScenario;
    const timerProfile = timing.bl2028nTimerProfile ?? 'nominal';
    if (!['nominal', 'cuco-z6-n'].includes(timerProfile))
        throw new RangeError('Invalid BL2028N timer profile');
    const clockHz = options.clockHz ?? (scenario ? 80000000 : 120000000);
    const budget = options.cycles ?? 200000;
    const start = options.loadAddress ?? (scenario ? 0x3fe000 : 0x10000);
    const entry = options.entryPc ?? start;
    const entryAddr = entry & ~1;
    const thumbEntry = (entry & 1) !== 0;
    const end = start + firmware.length;
    if (![clockHz, budget, start, entry].every(Number.isSafeInteger) || clockHz <= 0 ||
        clockHz > 0xffffffff || budget <= 0 || start < 0 || start % 4 || (!thumbEntry && entry % 4) ||
        entryAddr < start || entryAddr >= end || (scenario ? start < 0x3f0000 || end > 0x400000 : end > 0x210000))
        throw new RangeError('Invalid BL2028N image or timing budget');
    if (scenario && (!['first-pass', 'warm'].includes(scenario) || clockHz !== 80000000)) {
        throw new RangeError('Expected an 80 MHz BL2028N instruction RAM scenario');
    }
    const dataScope = timing.bl2028nDataScope;
    if (dataScope != null && (!scenario || !['fixed-flash', 'sequential-flash', 'gpio', 'mmio', 'itcm', 'sram'].includes(dataScope))) {
        throw new RangeError('Invalid BL2028N data scope');
    }
    const waits = {
        flashWaitStates: timing.flashWaitStates ?? 0, sramWaitStates: timing.sramWaitStates ?? 0,
        mmioWaitStates: timing.mmioWaitStates ?? 0, dmaContentionCycles: timing.dmaContentionPerMemAccess ?? 0,
    };
    if (Object.values(waits).some(n => !Number.isInteger(n) || n < 0 || n > 65535)) {
        throw new RangeError('Invalid BL2028N bus delays');
    }
    const tasks = options.tasks ?? [];
    ex.initialize();
    const machine = EmuMachine.createBl2028n(ex, clockHz, entry);
    const profiler = new EmuWcetProfiler(ex);
    try {
        for (let i = 0; i < firmware.length; i++) machine.write(0, start + i, 1, BigInt(firmware[i]));
        if (scenario) machine.setBl2028nTiming(scenario);
        machine.setBl2028nTimerProfile(timerProfile);
        machine.setBusTiming(waits);
        profiler.attach(machine);
        let fault = null;
        let parked = false;
        let unboundedEvent = null;
        while (machine.time() < budget) {
            const event = machine.step();
            if (event.fault || event.address < start || event.address >= end) {
                fault = Number(event.address);
                break;
            }
            if (event.outcome !== 0) {
                unboundedEvent = { kind: 'unbounded-event',
                    detail: 'No wait or exception bound at 0x' + event.address.toString(16) };
                break;
            }
            if (event.length !== 4 && event.length !== 2) {
                fault = Number(event.address);
                break;
            }
            if (event.nextAddress === event.address) {
                // Unconditional ARM B . (0xeafffffe) or Thumb B . (0xe7fe) marks the harness terminator.
                parked = event.length === 4
                    ? machine.read(0, Number(event.address), 4) === 0xeafffffen
                    : machine.read(0, Number(event.address), 2) === 0xe7fen;
                if (!parked) unboundedEvent = { kind: 'unbounded-control-flow',
                    detail: 'Unresolved self-transfer at 0x' + event.address.toString(16) };
                break;
            }
        }
        // The instruction RAM calibration bounds neither the oscillator nor the
        // time a timer request can remain busy. An observed poll count is not
        // an upper bound, even if a loop annotation makes the CFG finite.
        const timerBanks = machine.bl2028nTimerAccesses();
        const timerModel = {
            bl2028nTimerProfile: timerProfile,
            bl2028nTimerBankHz: [26000000, timerProfile === 'cuco-z6-n' ? 29012 : 32000],
            bl2028nTimerAccessMask: timerBanks,
            bl2028nTimerBounds: 'unqualified',
        };
        // Static decoding lacks effective addresses. Charge every memory operation
        // for the largest modeled delay, including a possible first flash read.
        const cold = scenario === 'first-pass';
        const allowance = cold && !dataScope ? 265 : cold && dataScope === 'sequential-flash' ? 15 :
            dataScope === 'sram' || dataScope === 'itcm' || dataScope === 'fixed-flash' ? 0 : 3;
        const calibration = scenario ? {
            calibration: 'partial-silicon-calibration',
            calibrationEvidence: 'coverage/bl2028n-timing.json',
            calibrationNotes: 'Instruction RAM loops only. Assumed 80 MHz. Static analysis uses a uniform data-access allowance. No interrupt, DMA or flash-fetch bounds.',
            bl2028nScenario: scenario,
            bl2028nDataScope: dataScope,
            busContentionPerMemAccess: allowance,
        } : { calibration: 'uncalibrated' };
        const report = engine.analyzeMachineProfile({
            machine, profiler, clockHz, codeRange: { start, end },
            timingModel: { ...waits, dmaContentionPerMemAccess: waits.dmaContentionCycles,
                ...calibration, ...timerModel, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 },
            entryPoints: [...new Set([...(options.entryPoints ?? []), ...tasks.map(task => task.entryPc)])],
            loopBounds: options.loopBounds, maxInsns: options.maxInsns, deadlineUs: options.deadlineUs,
        });
        for (const routine of report.routines) {
            routine.core = 0;
            if (!dataScope || routine.hybridWcetCycles == null) continue;
            // This is a workload assertion, not a proof of address or cache residency.
            routine.assumptions.push('data-scope:' + dataScope);
            if (cold && dataScope === 'fixed-flash') {
                routine.assumptions.push('one-flash-start-per-activation');
                routine.staticEstimateCycles += 266;
                routine.hybridWcetCycles = Math.max(routine.staticEstimateCycles, routine.wcetCycles);
                routine.hybridWcetUs = Number((routine.hybridWcetCycles * 1e6 / clockHz).toFixed(3));
                if (options.deadlineUs > 0) routine.deadlinePct = Number((routine.hybridWcetUs * 100 / options.deadlineUs).toFixed(2));
            }
        }
        if (!parked || timerBanks) {
            const reason = parked ? {
                kind: 'unqualified-timer',
                detail: 'BL2028N timer bank access observed. Clock drift and latch latency lack silicon bounds.',
            } : unboundedEvent ?? (fault === null
                ? { kind: 'execution-budget', detail: 'BL2028N cycle budget exhausted before reaching a terminal branch' }
                : { kind: 'execution-fault', detail: 'Unsupported execution at 0x' + fault.toString(16) });
            if (reason.kind !== 'unqualified-timer') report.validationErrors.push(reason);
            for (const routine of report.routines) {
                routine.staticEstimateCycles = null;
                routine.wcetUs = routine.hybridWcetUs = routine.deadlinePct = routine.hybridWcetCycles = null;
                routine.wcetClassification = 'unresolved';
                routine.unresolvedReasons = [...(routine.unresolvedReasons ?? []), reason];
            }
            report.summary = { calibrated: 0, estimated: 0, conditional: 0, unresolved: report.routines.length };
        }
        return { ...report, mcu: 'bl2028n', arch: 'armv5te', architecture: 'armv5te', cyclesExecuted: Number(machine.time()),
            deadlineUs: options.deadlineUs ?? 0, faults: Number(fault !== null), vectorsDetected: 0,
            rta: machineTaskRta(tasks, report.routines, 1, !parked || !!timerBanks) };
    } finally {
        profiler.detach(machine);
        profiler.destroy();
        machine.destroy();
    }
}

async function analyzeFirmware(options) {
    const wasmPath = options.wasmPath || DEFAULT_WASM;
    const target = options.mcu?.toLowerCase();
    if (target === 'n76e003' || target === 'bl2028n') {
        const firmware = Buffer.isBuffer(options.firmware) ? options.firmware : fs.readFileSync(options.firmwarePath);
        const { instance } = await WebAssembly.instantiate(fs.readFileSync(wasmPath), { env: { cortex_emu_custom_v1: () => 0 } });
        return target === 'bl2028n' ? analyzeBl2028nFirmware(options, firmware, instance.exports)
            : analyzeN76e003Firmware(options, firmware, instance.exports);
    }
    const mcu = loadMcuDescriptor(options.mcu || 'stm32c011');
    if (options.esp8266RomPath != null && mcu.id !== 'esp8266') {
        throw new Error('ESP8266 ROM boot requires --mcu esp8266');
    }
    if (options.esp8266IdentityPath && !options.esp8266RomPath) {
        throw new Error('ESP8266 identity requires --esp8266-rom');
    }
    const maxCycles = options.cycles ?? 200000;
    const clockHz = options.clockHz || mcu.memory.resetClockHz;
    const deadlineUs = options.deadlineUs || 0;

    const firmwareBytes = Buffer.isBuffer(options.firmware) ? options.firmware : fs.readFileSync(options.firmwarePath);
    const wasmBytes = fs.readFileSync(wasmPath);
    const { instance } = await WebAssembly.instantiate(wasmBytes, { env: { cortex_emu_custom_v1: () => 0 } });
    const ex = instance.exports;
    if (mcu.architecture === 'riscv32' || mcu.architecture === 'xtensa') {
        return analyzeRiscvFirmware(options, mcu, firmwareBytes, ex);
    }
    ex.initialize();

    const handle = ex.cortex_emu_create();
    const core = CORE_ENUM[mcu.coreEnum];
    const device = DEVICE_ENUM[mcu.deviceEnum];
    const flashBase = Number.parseInt(mcu.memory.flashBase, 16) >>> 0;
    const sramBase = Number.parseInt(mcu.memory.sramBase, 16) >>> 0;

    if (device === DEVICE_ENUM.CORTEX_EMU_DEVICE_RP2350) {
        if (ex.cortex_emu_configure_rp2350(handle, mcu.memory.flashSize) !== 0) throw new Error('RP2350 configure failed');
    } else if (mcu.memory.flashSize > 524288 || mcu.memory.sramSize > 131072) {
        if (ex.cortex_emu_configure_memory(handle, core, flashBase, mcu.memory.flashSize, sramBase, mcu.memory.sramSize, clockHz) !== 0 ||
            ex.cortex_emu_set_device(handle, device) !== 0) {
            throw new Error(`Extended memory configure/select failed for ${mcu.id}`);
        }
    } else {
        ex.cortex_emu_configure(handle, core, flashBase, mcu.memory.flashSize, sramBase, mcu.memory.sramSize, clockHz);
        if (device === DEVICE_ENUM.CORTEX_EMU_DEVICE_MM32F0010) {
            if (!ex.cortex_emu_set_mm32f0010(handle, 1)) throw new Error('MM32F0010 select failed');
        } else if (ex.cortex_emu_set_device(handle, device) !== 0) {
            throw new Error(`Device select failed for ${mcu.id}`);
        }
    }

    const elf = parseElf32(firmwareBytes);
    let symbols = elf ? elf.symbols : [];
    if (options.symbolsElf || options.symbolsElfPath) {
        const symBytes = Buffer.isBuffer(options.symbolsElf) ? options.symbolsElf : fs.readFileSync(options.symbolsElfPath);
        const symElf = parseElf32(symBytes);
        if (symElf && symElf.symbols.length > 0) symbols = symElf.symbols;
    }
    const sramSegments = [];
    if (elf) {
        for (const seg of elf.segments) {
            const memorySize = seg.memorySize ?? seg.data.length;
            if (seg.addr >= sramBase && seg.addr + memorySize <= sramBase + mcu.memory.sramSize) {
                sramSegments.push(seg);
                continue;
            }
            if (seg.addr < flashBase || seg.addr + seg.data.length > flashBase + mcu.memory.flashSize) continue;
            const baseOff = seg.addr - flashBase;
            for (let i = 0; i < seg.data.length; i += 4) {
                let word = 0;
                for (let b = 0; b < 4 && i + b < seg.data.length; b++) word |= seg.data[i + b] << (b * 8);
                ex.cortex_emu_load_flash(handle, baseOff + i, word >>> 0);
            }
        }
    } else {
        for (let i = 0; i < firmwareBytes.length && i + 4 <= mcu.memory.flashSize; i += 4) {
            let word = 0;
            for (let b = 0; b < 4 && i + b < firmwareBytes.length; b++) word |= firmwareBytes[i + b] << (b * 8);
            ex.cortex_emu_load_flash(handle, i, word >>> 0);
        }
    }

    const timing = getTimingModel(mcu.id, options.timingModel || null);
    const loopBounds = options.loopBounds || {};
    const loopSafetyFactor = options.loopSafetyFactor ?? 1.0;

    function loadSramSegments() {
        for (const segment of sramSegments) {
            const memorySize = segment.memorySize ?? segment.data.length;
            for (let i = 0; i < memorySize; i++) {
                ex.cortex_emu_write8(handle, segment.addr + i, segment.data[i] ?? 0);
            }
        }
    }

    // A standalone SRAM image needs a usable vector table and stack just
    // like a Flash image. Only select the SRAM table when no Flash image
    // was supplied and the vector targets belong to the loaded image.
    const sramVectors = sramSegments.find(seg => seg.addr === sramBase && seg.data.length >= 8);
    const hasFlashImage = elf && elf.segments.some(seg => seg.addr >= flashBase && seg.addr < flashBase + mcu.memory.flashSize);
    const initialSp = sramVectors?.data.readUInt32LE(0);
    const resetVector = sramVectors?.data.readUInt32LE(4);
    const startInSram = !hasFlashImage && sramVectors && initialSp > sramBase &&
        initialSp <= sramBase + mcu.memory.sramSize && (initialSp & 7) === 0 && (resetVector & 1) !== 0 &&
        sramSegments.some(seg => resetVector - 1 >= seg.addr && resetVector - 1 < seg.addr + seg.data.length);
    function resetFirmware() {
        ex.cortex_emu_reset(handle);
        loadSramSegments();
        if (startInSram) {
            ex.cortex_emu_write32(handle, 0xe000ed08, sramBase);
            ex.cortex_emu_set_reg(handle, 13, initialSp);
            ex.cortex_emu_set_reg(handle, 15, resetVector & ~1);
            ex.cortex_emu_set_reg(handle, 16, 0x01000000);
        }
    }
    loadSramSegments();
    const bootVtor = startInSram ? sramBase : flashBase;
    const bootVectors = discoverVectors(ex, handle, bootVtor, flashBase, mcu.memory.flashSize, sramBase, mcu.memory.sramSize, mcu.memory.irqCount);
    const vectorTables = new Map([[bootVtor, bootVectors]]);
    let activeVtor = bootVtor;

    const routineMap = new Map();
    const loopMap = new Map();
    const edgeMap = new Map();
    const calleeIsrs = new Map();
    let totalCyclesExecuted = 0;
    let totalFaults = 0;
    let passesRun = 0;

    function mergeProfilerState() {
        const rCount = ex.cortex_emu_wcet_routine_count(handle) >>> 0;
        for (let i = 0; i < rCount; i++) {
            const entryPc = ex.cortex_emu_wcet_routine_get(handle, i, 0) >>> 0;
            const callCount = ex.cortex_emu_wcet_routine_get(handle, i, 1) >>> 0;
            const minCycles = ex.cortex_emu_wcet_routine_get(handle, i, 2) >>> 0;
            const maxCyclesR = ex.cortex_emu_wcet_routine_get(handle, i, 3) >>> 0;
            const maxSelfCycles = ex.cortex_emu_wcet_routine_get(handle, i, 4) >>> 0;
            const totalLo = ex.cortex_emu_wcet_routine_get(handle, i, 5) >>> 0;
            const totalHi = ex.cortex_emu_wcet_routine_get(handle, i, 6) >>> 0;
            const excNum = ex.cortex_emu_wcet_routine_get(handle, i, 7) >>> 0;
            const totalCycles = totalHi * 0x100000000 + totalLo;
            const key = `${entryPc}:${excNum}`;
            const existing = routineMap.get(key);
            if (!existing) {
                routineMap.set(key, {
                    entryPcNum: entryPc,
                    excNum,
                    calls: callCount,
                    bcetCycles: minCycles,
                    wcetCycles: maxCyclesR,
                    maxSelfCycles,
                    totalCycles,
                });
            } else {
                existing.calls += callCount;
                if (minCycles < existing.bcetCycles) existing.bcetCycles = minCycles;
                if (maxCyclesR > existing.wcetCycles) existing.wcetCycles = maxCyclesR;
                if (maxSelfCycles > existing.maxSelfCycles) existing.maxSelfCycles = maxSelfCycles;
                existing.totalCycles += totalCycles;
            }
        }

        const lCount = ex.cortex_emu_wcet_loop_count(handle) >>> 0;
        for (let i = 0; i < lCount; i++) {
            const branchPc = ex.cortex_emu_wcet_loop_get(handle, i, 0) >>> 0;
            const targetPc = ex.cortex_emu_wcet_loop_get(handle, i, 1) >>> 0;
            const execs = ex.cortex_emu_wcet_loop_get(handle, i, 2) >>> 0;
            const minIters = ex.cortex_emu_wcet_loop_get(handle, i, 3) >>> 0;
            const maxIters = ex.cortex_emu_wcet_loop_get(handle, i, 4) >>> 0;
            const totalIters = ex.cortex_emu_wcet_loop_get(handle, i, 5) >>> 0;
            const key = `${branchPc}:${targetPc}`;
            const existing = loopMap.get(key);
            if (!existing) {
                loopMap.set(key, { branchPc, targetPc, executions: execs, minIters, maxIters, totalIters });
            } else {
                existing.executions += execs;
                if (minIters > 0 && (existing.minIters === 0 || minIters < existing.minIters)) existing.minIters = minIters;
                if (maxIters > existing.maxIters) existing.maxIters = maxIters;
                existing.totalIters += totalIters;
            }
        }

        const eCount = ex.cortex_emu_wcet_edge_count(handle) >>> 0;
        for (let i = 0; i < eCount; i++) {
            const srcPc = ex.cortex_emu_wcet_edge_get(handle, i, 0) >>> 0;
            const dstPc = ex.cortex_emu_wcet_edge_get(handle, i, 1) >>> 0;
            const count = ex.cortex_emu_wcet_edge_get(handle, i, 2) >>> 0;
            const key = `${srcPc}:${dstPc}`;
            const existing = edgeMap.get(key);
            if (!existing) edgeMap.set(key, { srcPcNum: srcPc, dstPcNum: dstPc, count });
            else existing.count += count;
        }

        if (typeof ex.cortex_emu_wcet_isr_callee_count === 'function') {
            const icCount = ex.cortex_emu_wcet_isr_callee_count(handle) >>> 0;
            for (let i = 0; i < icCount; i++) {
                const exc = ex.cortex_emu_wcet_isr_callee_get(handle, i, 0) >>> 0;
                const calleePc = ex.cortex_emu_wcet_isr_callee_get(handle, i, 1) >>> 0;
                if (!calleeIsrs.has(calleePc)) calleeIsrs.set(calleePc, new Set());
                calleeIsrs.get(calleePc).add(exc);
            }
        }
    }

    const profiles = options.sweep
        ? (Array.isArray(options.stimulusProfiles) && options.stimulusProfiles.length ? options.stimulusProfiles : DEFAULT_STIMULUS_PROFILES)
        : [null];

    const isrPriorities = new Map();
    const tickInterval = Math.max(1, options.tickIntervalCycles ?? 1000);

    for (const profile of profiles) {
        resetFirmware();
        const faultsBefore = ex.cortex_emu_get_fault_count(handle) >>> 0;
        ex.cortex_emu_set_wcet_enabled(handle, 1);
        if (profile) {
            if (typeof ex.cortex_emu_set_adc_channel_value === 'function') {
                for (let ch = 0; ch < 16; ch++) ex.cortex_emu_set_adc_channel_value(handle, ch, profile.adc(ch));
            }
            if (typeof ex.cortex_emu_set_gpio_input === 'function') {
                for (let port = 0; port < 3; port++) ex.cortex_emu_set_gpio_input(handle, port, profile.gpio);
            }
        }
        if (typeof options.beforeRun === 'function') options.beforeRun(ex, handle, profile);

        if (typeof options.onTick === 'function') {
            let elapsed = 0;
            while (elapsed < maxCycles) {
                const chunk = Math.min(tickInterval, maxCycles - elapsed);
                const ran = ex.cortex_emu_run(handle, chunk) >>> 0;
                elapsed += ran;
                totalCyclesExecuted += ran;
                options.onTick(ex, handle, elapsed, profile);
                if (ran === 0) break;
            }
        } else {
            totalCyclesExecuted += ex.cortex_emu_run(handle, maxCycles) >>> 0;
        }

        // Discover relocated VTOR vector table after boot
        const vtor = ex.cortex_emu_read32(handle, 0xe000ed08) >>> 0;
        if (vtor !== 0 && vtor !== flashBase &&
            ((vtor >= flashBase && vtor < flashBase + mcu.memory.flashSize) ||
             (vtor >= sramBase && vtor < sramBase + mcu.memory.sramSize))) {
            activeVtor = vtor;
            if (!vectorTables.has(vtor)) {
                vectorTables.set(vtor, discoverVectors(ex, handle, vtor, flashBase, mcu.memory.flashSize, sramBase, mcu.memory.sramSize, mcu.memory.irqCount));
            }
        }

        // Sample programmed NVIC / SCB priorities for detected ISRs
        const shpr3 = ex.cortex_emu_read32(handle, 0xe000ed20) >>> 0;
        isrPriorities.set(15, (shpr3 >>> 24) & 0xff);
        isrPriorities.set(14, (shpr3 >>> 16) & 0xff);
        for (let irq = 0; irq < mcu.memory.irqCount; irq++) {
            const ipr = ex.cortex_emu_read32(handle, (0xe000e400 + (irq & ~3)) >>> 0) >>> 0;
            isrPriorities.set(16 + irq, (ipr >>> ((irq & 3) * 8)) & 0xff);
        }

        totalFaults += (ex.cortex_emu_get_fault_count(handle) >>> 0) - faultsBefore;
        mergeProfilerState();
        passesRun++;
    }

    // Optional targeted function stress harness across corner-case argument tuples
    if (options.stressFunc != null) {
        let targetPc = null;
        if (typeof options.stressFunc === 'number') {
            targetPc = (options.stressFunc & ~1) >>> 0;
        } else if (/^0x[0-9a-f]+$/i.test(options.stressFunc)) {
            targetPc = (Number.parseInt(options.stressFunc, 16) & ~1) >>> 0;
        } else {
            const sym = symbols.find(s => s.name === options.stressFunc);
            if (!sym) throw new Error(`stressFunc symbol not found: ${options.stressFunc}`);
            targetPc = sym.addr;
        }
        const stressArgs = options.stressArgs || DEFAULT_STRESS_ARGS;
        const stressBudget = options.stressBudget || Math.min(maxCycles, 50000);
        const sentinelPc = (flashBase + 4) >>> 0; // Reset vector slot (never executed as code)
        for (const tuple of stressArgs) {
            resetFirmware();
            const faultsBefore = ex.cortex_emu_get_fault_count(handle) >>> 0;
            ex.cortex_emu_set_wcet_enabled(handle, 1);
            if (typeof options.beforeRun === 'function') options.beforeRun(ex, handle, { name: 'stress', tuple });
            ex.cortex_emu_clear_breakpoints(handle);
            ex.cortex_emu_add_breakpoint(handle, sentinelPc);
            ex.cortex_emu_set_reg(handle, 15, targetPc);
            ex.cortex_emu_set_reg(handle, 14, (sentinelPc | 1) >>> 0);
            for (let r = 0; r < 4; r++) ex.cortex_emu_set_reg(handle, r, (tuple[r] ?? 0) >>> 0);
            const startCyc = Number(ex.cortex_emu_get_total_cycles(handle));
            const ran = ex.cortex_emu_run(handle, stressBudget) >>> 0;
            const elapsed = Number(ex.cortex_emu_get_total_cycles(handle)) - startCyc;
            totalCyclesExecuted += ran;
            totalFaults += (ex.cortex_emu_get_fault_count(handle) >>> 0) - faultsBefore;
            mergeProfilerState();
            // Record the top-level stressed function's own inclusive timing directly
            const key = `${targetPc}:0`;
            const existing = routineMap.get(key);
            if (!existing) {
                routineMap.set(key, {
                    entryPcNum: targetPc, excNum: 0, calls: 1,
                    bcetCycles: elapsed, wcetCycles: elapsed, maxSelfCycles: elapsed, totalCycles: elapsed,
                });
            } else {
                existing.calls++;
                if (elapsed < existing.bcetCycles) existing.bcetCycles = elapsed;
                if (elapsed > existing.wcetCycles) existing.wcetCycles = elapsed;
                existing.totalCycles += elapsed;
            }
            passesRun++;
        }
    }

    const dynamicEdges = [...edgeMap.values()];
    const measuredLoops = new Map();
    for (const [k, l] of loopMap.entries()) {
        if (l.maxIters > 0) measuredLoops.set(k, l.maxIters);
    }

    // Hybrid Static CFG + Dynamic Loop/Edge Merger
    const read16 = (addr) => ex.cortex_emu_read16(handle, addr >>> 0) & 0xffff;
    const cfgByEntry = new Map();
    const validationErrors = engine.validateAnnotations({
        loopBounds,
        recursionBounds: options.recursionBounds || null,
        isrPeriods: options.isrPeriods || null,
        timing,
        clockHz,
        loopSafetyFactor,
        maxInsns: options.maxInsns ?? 2048,
    });
    const execRanges = [
        { start: flashBase, end: (flashBase + mcu.memory.flashSize) >>> 0 },
    ];
    if (mcu.memory.sramSize > 0) {
        execRanges.push({ start: sramBase, end: (sramBase + mcu.memory.sramSize) >>> 0 });
    }
    const activeVectors = vectorTables.get(activeVtor) || bootVectors;
    const mergedVectorMap = new Map();
    for (const v of bootVectors) mergedVectorMap.set(v.exception, v);
    for (const v of activeVectors) mergedVectorMap.set(v.exception, v);
    const vectors = [...mergedVectorMap.values()];

    const constMemory = options.disableAbstractInterpretation
        ? new Map()
        : absInt.buildConstMemoryMap(read16, options.constMemory || null);
    const isArmArch = !mcu.arch || mcu.arch === 'arm';
    const absIntEnv = (options.disableAbstractInterpretation || !isArmArch)
        ? null
        : {
            read16,
            flashStart: flashBase,
            flashEnd: (flashBase + mcu.memory.flashSize) >>> 0,
            constMemory,
            hasInterruptsOrDma: options.hasInterruptsOrDma !== false,
            volatileRanges: Array.isArray(options.volatileRanges) ? options.volatileRanges : null,
        };
    const hybridCtx = {
        arch: mcu.arch || 'arm',
        range: {
            start: flashBase,
            end: (flashBase + mcu.memory.flashSize) >>> 0,
            ranges: execRanges,
        },
        dynamicEdges,
        measuredLoops,
        calleeIsrs,
        isrCallees: options.isrCallees || null,
        activeExc: 0,
        loopBounds,
        loopSafetyFactor,
        indirectTargets: options.indirectTargets || null,
        recursionBounds: options.recursionBounds || null,
        maxInsns: options.maxInsns ?? 2048,
        trustObservedLoopBounds: Boolean(options.trustObservedLoopBounds),
        trustDynamicIndirectTargets: Boolean(options.trustDynamicIndirectTargets),
        allowObservedIsrSpecialization: Boolean(options.allowObservedIsrSpecialization),
        absInt: absIntEnv,
        timing,
        symbols,
        cache: new Map(),
        cfgByEntry,
    };

    const requestedEntryPoints = Array.isArray(options.entryPoints) ? [...options.entryPoints] : [];
    const missingEntryPoints = [];
    for (const ep of requestedEntryPoints) {
        let addr = null;
        if (typeof ep === 'number' && Number.isInteger(ep) && ep >= 0) addr = (ep & ~1) >>> 0;
        else if (typeof ep === 'string' && /^0x[0-9a-f]+$/i.test(ep)) addr = (Number.parseInt(ep, 16) & ~1) >>> 0;
        else if (typeof ep === 'string') {
            const sym = symbols.find(s => s.name === ep);
            if (sym) addr = sym.addr;
        }
        if (addr == null || !engine.findContainingRange(addr, hybridCtx.range)) {
            missingEntryPoints.push(String(ep));
        } else {
            const vecMatches = vectors.filter(v => v.addr === addr && v.exception >= 14);
            if (vecMatches.length > 0) {
                for (const vm of vecMatches) {
                    const key = `${addr}:${vm.exception}`;
                    if (!routineMap.has(key)) {
                        routineMap.set(key, {
                            entryPcNum: addr, excNum: vm.exception, calls: 0,
                            bcetCycles: 0, wcetCycles: 0, maxSelfCycles: 0, totalCycles: 0,
                        });
                    }
                }
            } else if (![...routineMap.values()].some(r => r.entryPcNum === addr)) {
                routineMap.set(`${addr}:0`, {
                    entryPcNum: addr, excNum: 0, calls: 0,
                    bcetCycles: 0, wcetCycles: 0, maxSelfCycles: 0, totalCycles: 0,
                });
            }
        }
    }

    const unboundedMap = new Map();
    const routines = [];
    const entryPcs = [];
    for (const r of routineMap.values()) {
        entryPcs.push(r.entryPcNum);
        hybridCtx.activeExc = r.excNum;
        const hybrid = solveHybridFunctionWcet(read16, r.entryPcNum, hybridCtx);
        const isrOverhead = r.excNum > 0 ? (timing.irqEntryCycles + timing.irqExitCycles) : 0;
        const rawStatic = Number.isFinite(hybrid.wcetCycles) ? (hybrid.wcetCycles + isrOverhead) : null;
        const staticEstimateCycles = rawStatic;
        const hybridCycles = rawStatic != null ? Math.max(r.wcetCycles, rawStatic) : null;
        for (const u of hybrid.unboundedLoops) unboundedMap.set(`${u.branchPc}:${u.headerPc}`, u);
        const classification = engine.classifyWcetBound({
            calibration: timing.calibration,
            unboundedLoops: hybrid.unboundedLoops,
            unresolvedReasons: hybrid.unresolvedReasons,
            assumptions: hybrid.assumptions,
            isConditional: hybrid.isConditional,
        });
        const maxUs = Number(((r.wcetCycles / clockHz) * 1e6).toFixed(3));
        const hybridUs = hybridCycles != null ? Number(((hybridCycles / clockHz) * 1e6).toFixed(3)) : null;
        routines.push({
            name: resolveSymbol(symbols, r.entryPcNum),
            entryPc: '0x' + r.entryPcNum.toString(16),
            exception: r.excNum,
            isIsr: r.excNum > 0,
            calls: r.calls,
            bcetCycles: r.bcetCycles,
            wcetCycles: r.wcetCycles,
            measuredWcetCycles: r.wcetCycles,
            staticEstimateCycles,
            hybridWcetCycles: hybridCycles,
            maxSelfCycles: r.maxSelfCycles,
            avgCycles: r.calls > 0 ? Number((r.totalCycles / r.calls).toFixed(1)) : 0,
            wcetUs: maxUs,
            hybridWcetUs: hybridUs,
            deadlinePct: (deadlineUs > 0 && hybridUs != null) ? Number(((hybridUs / deadlineUs) * 100).toFixed(2)) : null,
            wcetClassification: classification,
            assumptions: hybrid.assumptions,
            unsafeAssumptions: hybrid.unsafeAssumptions || [],
            unresolvedReasons: hybrid.unresolvedReasons,
        });
    }
    routines.sort((a, b) => (b.hybridWcetCycles ?? Infinity) - (a.hybridWcetCycles ?? Infinity));

    const callGraph = engine.buildCallGraph(entryPcs, cfgByEntry, dynamicEdges, hybridCtx.range, symbols);
    const summary = {
        calibrated: routines.filter(r => r.wcetClassification === 'calibrated-bound').length,
        estimated: routines.filter(r => r.wcetClassification === 'estimated-bound').length,
        conditional: routines.filter(r => r.wcetClassification === 'conditional-bound').length,
        unresolved: routines.filter(r => r.wcetClassification === 'unresolved').length,
    };

    const loops = [...loopMap.values()].map(l => ({
        enclosing: resolveSymbol(symbols, l.targetPc),
        headerPc: '0x' + l.targetPc.toString(16),
        branchPc: '0x' + l.branchPc.toString(16),
        executions: l.executions,
        minIters: l.minIters,
        maxIters: l.maxIters,
        totalIters: l.totalIters,
        boundSource: (loopBounds['0x' + l.targetPc.toString(16)] != null || loopBounds['0x' + l.branchPc.toString(16)] != null)
            ? 'annotated'
            : 'measured',
    })).sort((a, b) => b.maxIters - a.maxIters);

    const unboundedLoops = [...unboundedMap.values()];

    const indirectEdges = dynamicEdges.map(e => ({
        from: resolveSymbol(symbols, e.srcPcNum),
        srcPc: '0x' + e.srcPcNum.toString(16),
        to: resolveSymbol(symbols, e.dstPcNum),
        dstPc: '0x' + e.dstPcNum.toString(16),
        count: e.count,
    }));

    // Automatic fixed-priority Response-Time Analysis (RTA) from ALL detected/requested ISRs + NVIC priorities.
    // Never infer a conservative minimum interarrival period from observed average frequency.
    const isrPeriods = options.isrPeriods || {};
    const disabledVectors = new Set(Array.isArray(options.disabledVectors) ? options.disabledVectors.map(Number) : []);
    const rtaTasks = routines
        .filter(r => r.isIsr && r.exception >= 14 && !disabledVectors.has(r.exception))
        .map(r => {
            const rawPrio = isrPriorities.has(r.exception) ? isrPriorities.get(r.exception) : 0;
            const normPrio = core <= CORE_ENUM.CORTEX_EMU_CORE_M0PLUS ? (rawPrio >>> 6) : rawPrio;
            const overridePeriod = isrPeriods[r.name] ?? isrPeriods[String(r.exception)] ?? null;
            const observedAvgPeriodCycles = r.calls > 0 ? Math.floor(totalCyclesExecuted / r.calls) : null;
            const periodCycles = overridePeriod != null ? overridePeriod : null;
            const periodSource = overridePeriod != null ? 'annotated' : 'inferred-average-unsafe';
            const deadlineCycles = deadlineUs > 0 ? Math.floor((deadlineUs / 1e6) * clockHz) : periodCycles;
            return {
                id: `${r.name} (EXC ${r.exception})`,
                exception: r.exception,
                priority: normPrio,
                wcetCycles: r.hybridWcetCycles,
                wcetClassification: r.wcetClassification,
                periodCycles,
                observedAvgPeriodCycles,
                periodSource,
                deadlineCycles,
            };
        });
    const rta = computeResponseTimeAnalysis(rtaTasks);

    const analyzedIsrContexts = new Set(
        routines
            .filter(r => r.isIsr && r.exception >= 14)
            .map(r => `${r.exception}:${Number.parseInt(r.entryPc, 16) >>> 0}`)
    );
    const unexercisedVectors = vectors
        .filter(v => v.exception >= 14 && !disabledVectors.has(v.exception) && !analyzedIsrContexts.has(`${v.exception}:${v.addr}`))
        .map(v => ({ exception: v.exception, addr: '0x' + v.addr.toString(16), name: resolveSymbol(symbols, v.addr) }));

    ex.cortex_emu_destroy(handle);

    return {
        mcu: mcu.id,
        mcuName: mcu.name,
        clockHz,
        timingModel: timing,
        passesRun,
        cyclesExecuted: totalCyclesExecuted,
        deadlineUs,
        faults: totalFaults,
        activeVtor: '0x' + activeVtor.toString(16),
        vectorsDetected: vectors.length,
        routines,
        loops,
        unboundedLoops,
        indirectEdges,
        callGraph,
        summary,
        rta,
        validationErrors,
        coverage: {
            detectedVectors: vectors.length,
            analyzedRoutines: routines.length,
            unexercisedVectors,
            requestedEntryPoints,
            missingEntryPoints,
        },
    };
}

/**
 * Fail-closed verification gate for WCET reports (used by CLI --strict / --check and programmatic CI).
 * Never lets unresolved (null) WCETs, invalid annotations, missing entry points, or unverified RTA pass.
 */
const VALID_WCET_CLASSIFICATIONS = new Set(['calibrated-bound', 'estimated-bound', 'conditional-bound', 'unresolved']);

function verifyWcetReport(report, { strict = false, checkDeadline = false, checkRta = false, requireCalibratedTiming = false, allowUnexercisedVectors = false } = {}) {
    const errors = [];
    if (!report || typeof report !== 'object' || !Array.isArray(report.routines) || !Array.isArray(report.rta)) {
        return { ok: false, verdict: 'INCONCLUSIVE', errors: ['INVALID REPORT SCHEMA: report must contain routines and rta arrays'] };
    }
    if (report.routines.length === 0) {
        errors.push('EMPTY ANALYSIS SCOPE: no routines analyzed');
    }
    // Validate routine and RTA entry schemas (WCET-32)
    for (let i = 0; i < report.routines.length; i++) {
        const r = report.routines[i];
        if (!r || typeof r !== 'object' || typeof r.name !== 'string' || !r.name) {
            errors.push(`INVALID REPORT SCHEMA: routines[${i}] missing valid name`);
            continue;
        }
        if (r.hybridWcetCycles !== null && (typeof r.hybridWcetCycles !== 'number' || !Number.isFinite(r.hybridWcetCycles) || r.hybridWcetCycles < 0)) {
            errors.push(`INVALID REPORT SCHEMA: routines[${i}] (${r.name}) has invalid hybridWcetCycles (${r.hybridWcetCycles})`);
        }
        if (!VALID_WCET_CLASSIFICATIONS.has(r.wcetClassification)) {
            errors.push(`INVALID REPORT SCHEMA: routines[${i}] (${r.name}) has missing or invalid wcetClassification (${r.wcetClassification})`);
        }
    }
    for (let i = 0; i < report.rta.length; i++) {
        const t = report.rta[i];
        if (!t || typeof t !== 'object' || typeof t.schedulable !== 'boolean' || typeof t.rtaStatus !== 'string') {
            errors.push(`INVALID REPORT SCHEMA: rta[${i}] missing valid schedulable/rtaStatus`);
        } else if (t.rtaStatus === 'verified' && (typeof t.responseCycles !== 'number' || !Number.isFinite(t.responseCycles) || t.responseCycles < 0)) {
            errors.push(`INVALID REPORT SCHEMA: rta[${i}] (${t.id}) verified with invalid responseCycles (${t.responseCycles})`);
        }
    }
    if (report.faults > 0) {
        errors.push(`CPU faults observed during profiling: ${report.faults}`);
    }
    if (report.timingModel?.bl2028nTimerAccessMask) {
        errors.push('UNQUALIFIED TIMER: BL2028N timer clock and latch latency bounds are missing');
    }
    for (const ve of report.validationErrors || []) {
        errors.push(`INVALID ANNOTATION (${ve.kind}): ${ve.detail}`);
    }
    if (report.coverage && report.coverage.missingEntryPoints && report.coverage.missingEntryPoints.length > 0) {
        for (const ep of report.coverage.missingEntryPoints) {
            errors.push(`MISSING ENTRY POINT: ${ep}`);
        }
    }
    const checkUnsafeAssumptions = (r, modeLabel) => {
        const unsafe = (r && Array.isArray(r.unsafeAssumptions) && r.unsafeAssumptions.length > 0)
            ? r.unsafeAssumptions
            : (r && Array.isArray(r.assumptions) ? r.assumptions.filter(a => typeof a === 'string' && a.startsWith('unsafe-opt-in:')) : []);
        for (const ua of unsafe) {
            errors.push(`UNSAFE ASSUMPTION IN ${modeLabel}: ${r.name} (${r.entryPc}) [${ua}]`);
        }
    };
    if (requireCalibratedTiming) {
        if (!report.timingModel || report.timingModel.calibration !== 'silicon-calibrated') {
            errors.push(`UNCALIBRATED TIMING MODEL: calibration=${report.timingModel?.calibration || 'unknown'}`);
        } else if (report.timingModel.qualifiedScope) {
            const scope = report.timingModel.qualifiedScope;
            if (Array.isArray(scope.clockHz) && report.clockHz != null && !scope.clockHz.includes(report.clockHz)) {
                errors.push(`UNQUALIFIED CLOCK CONFIGURATION: clockHz=${report.clockHz} not in qualified set [${scope.clockHz.join(', ')}]`);
            }
            if (Array.isArray(scope.flashWaitStates) && report.timingModel.flashWaitStates != null && !scope.flashWaitStates.includes(report.timingModel.flashWaitStates)) {
                errors.push(`UNQUALIFIED FLASH WAIT STATES: flashWaitStates=${report.timingModel.flashWaitStates} not in qualified set [${scope.flashWaitStates.join(', ')}]`);
            }
            if (report.timingModel.cacheMode === 'probabilistic') {
                errors.push('UNQUALIFIED CACHE MODE: probabilistic cache modeling is rejected under calibrated timing gate');
            }
        }
    }
    if (strict) {
        if (!allowUnexercisedVectors && report.coverage && Array.isArray(report.coverage.unexercisedVectors)) {
            for (const v of report.coverage.unexercisedVectors) {
                errors.push(`UNEXERCISED INTERRUPT VECTOR: ${v.name} (EXC ${v.exception}, ${v.addr})`);
            }
        }
        for (const u of report.unboundedLoops || []) {
            errors.push(`UNBOUNDED LOOP: ${u.enclosing} (${u.headerPc} <- ${u.branchPc})`);
        }
        for (const r of report.routines) {
            if (!r || typeof r !== 'object') continue;
            if (r.wcetClassification === 'unresolved' || r.hybridWcetCycles == null) {
                const reasons = (r.unresolvedReasons || []).map(x => x.kind).join(', ') || 'unbounded';
                errors.push(`UNRESOLVED WCET: ${r.name} (${r.entryPc}) [${reasons}]`);
            }
            checkUnsafeAssumptions(r, 'STRICT MODE');
        }
        for (const t of report.rta) {
            if (!t || t.rtaStatus !== 'verified' || !t.schedulable) {
                const label = report.timingModel?.bl2028nTimerAccessMask && t?.rtaStatus === 'unresolved-wcet'
                    ? 'RTA UNRESOLVED' : 'RTA FAILED';
                errors.push(`${label}: ${t?.id} [${t?.rtaStatus || 'unschedulable'}]`);
            }
        }
    }
    if (checkDeadline) {
        if (typeof report.deadlineUs !== 'number' || !Number.isFinite(report.deadlineUs) || report.deadlineUs <= 0) {
            errors.push('INVALID DEADLINE: checkDeadline requires a positive finite deadlineUs');
        } else {
            const hasClock = typeof report.clockHz === 'number' && Number.isFinite(report.clockHz) && report.clockHz > 0;
            for (const r of report.routines) {
                if (!r || typeof r !== 'object') continue;
                // Reject unsafe opt-in assumptions even when --check is run without --strict (WCET-33)
                if (!strict) checkUnsafeAssumptions(r, 'DEADLINE CHECK');
                if (r.hybridWcetCycles == null || r.wcetClassification === 'unresolved') {
                    errors.push(`WCET DEADLINE INCONCLUSIVE (UNRESOLVED): ${r.name} (${r.entryPc}) cannot be verified against ${report.deadlineUs} us deadline`);
                } else if (hasClock) {
                    // Exact unrounded cycle comparison (WCET-28): hybridWcetCycles * 1e6 > deadlineUs * clockHz
                    if (r.hybridWcetCycles * 1e6 > report.deadlineUs * report.clockHz) {
                        const exactUs = (r.hybridWcetCycles / report.clockHz) * 1e6;
                        errors.push(`WCET DEADLINE EXCEEDED: ${r.name} (${exactUs} us > ${report.deadlineUs} us)`);
                    }
                } else if (r.hybridWcetUs == null || r.hybridWcetUs > report.deadlineUs) {
                    errors.push(`WCET DEADLINE EXCEEDED: ${r.name} (${r.hybridWcetUs} us > ${report.deadlineUs} us)`);
                }
            }
        }
    }
    if (checkRta) {
        for (const t of report.rta) {
            if (!t || t.rtaStatus !== 'verified' || !t.schedulable) {
                errors.push(`RTA FAILED: ${t?.id} [${t?.rtaStatus || 'unschedulable'}]`);
            }
        }
    }
    const hasHardFail = errors.some(e => e.startsWith('WCET DEADLINE EXCEEDED') || e.startsWith('CPU faults') || e.startsWith('INVALID ANNOTATION') || e.startsWith('INVALID REPORT SCHEMA') || e.startsWith('RTA FAILED'));
    const verdict = errors.length === 0 ? 'PASS' : (hasHardFail ? 'FAIL' : 'INCONCLUSIVE');
    return { ok: errors.length === 0, verdict, errors };
}

function formatWcetReport(report) {
    const lines = [
        `# cortex-emu Hybrid WCET Analysis (${report.mcuName ?? report.mcu}, ${(report.clockHz / 1e6).toFixed(1)} MHz, ${report.cyclesExecuted.toLocaleString('en-US')} cycles, ${report.passesRun ?? 1} pass${(report.passesRun ?? 1) === 1 ? '' : 'es'})`,
        '',
        `- Timing model: \`${report.timingModel.calibration}\` (WS=${report.timingModel.flashWaitStates}, branch=+${report.timingModel.takenBranchPenalty}, call=+${report.timingModel.callPenalty}, IRQ=${report.timingModel.irqEntryCycles}+${report.timingModel.irqExitCycles})`,
        ...(report.timingModel.calibrationNotes ? [
            `- Timing scope: ${report.timingModel.calibrationNotes}`,
            `- MMIO estimate: +${report.timingModel.mmioWaitStates} cycles per memory operation. Evidence: \`${report.timingModel.calibrationEvidence}\`.`,
        ] : []),
        ...(report.timingModel.bl2028nTimerProfile ? [
            `- Timer profile: ${report.timingModel.bl2028nTimerProfile}, bank rates ${report.timingModel.bl2028nTimerBankHz.join(' / ')} Hz. Clock and latch bounds unqualified.`,
            ...(report.timingModel.bl2028nTimerAccessMask ? ['- Timer access observed. WCET and response times are unresolved.'] : []),
        ] : []),
        ...(report.timingModel.executionTimingEvidence ? [`- Execution timing evidence: \`${report.timingModel.executionTimingEvidence}\`.`] : []),
        ...(report.timingModel.residencyTimingEvidence ? [`- Code residency timing evidence: \`${report.timingModel.residencyTimingEvidence}\`.`] : []),
        `- ${report.activeVtor ? `Active vector base: \`${report.activeVtor}\`, ` : ''}Vectors: ${report.vectorsDetected}, Routines: ${report.routines.length}, Loops: ${report.loops.length}, Unbounded loops: ${report.unboundedLoops.length}, Indirect edges: ${report.indirectEdges.length}, Faults: ${report.faults}`,
        ...(report.boot ? [`- ROM boot entry: \`${report.boot.entry}\``] : []),
        ...(report.boot?.firstFault ? [`- First boot fault: \`${report.boot.firstFault.pc}\` (opcode \`${report.boot.firstFault.opcode}\`, cause ${report.boot.firstFault.exception}, EXCVADDR \`${report.boot.firstFault.excvaddr}\`)`] : []),
        ...(report.summary ? [`- Bound provenance: calibrated=${report.summary.calibrated}, estimated=${report.summary.estimated}, conditional=${report.summary.conditional}, unresolved=${report.summary.unresolved}`] : []),
        '',
        '## Auto-Detected Routines & ISRs',
        '',
        '| Routine | Entry | Kind | Calls | BCET (cyc) | Measured WCET (cyc) | Hybrid WCET (cyc) | Hybrid WCET (us) | Provenance |',
        '| --- | --- | --- | ---: | ---: | ---: | ---: | ---: | --- |',
    ];
    for (const r of report.routines) {
        const hybCyc = r.hybridWcetCycles != null ? String(r.hybridWcetCycles) : 'UNBOUNDED';
        const hybUs = r.hybridWcetUs != null ? r.hybridWcetUs.toFixed(2) : 'UNBOUNDED';
        lines.push(`| ${r.name} | \`${r.entryPc}\` | ${r.isIsr ? `EXC ${r.exception}` : 'func'} | ${r.calls} | ${r.bcetCycles} | ${r.wcetCycles} | ${hybCyc} | ${hybUs} | ${r.wcetClassification || 'measured'} |`);
    }
    if (report.rta && report.rta.length > 0) {
        lines.push('', '## Response-Time Analysis (RTA)', '', '| Task | Priority | WCET (cyc) | Response Time (cyc) | Deadline (cyc) | Schedulable |', '| --- | ---: | ---: | ---: | ---: | --- |');
        for (const t of report.rta) {
            const wcet = t.wcetCycles != null ? String(t.wcetCycles) : 'UNBOUNDED';
            const resp = t.responseCycles != null ? String(t.responseCycles) : 'UNRESOLVED';
            const dl = t.deadlineCycles != null ? String(t.deadlineCycles) : 'UNSPECIFIED';
            const sched = t.rtaStatus && t.rtaStatus !== 'verified' ? t.rtaStatus : (t.schedulable ? 'yes' : 'NO');
            lines.push(`| ${t.core == null ? '' : 'CPU ' + t.core + ' / '}${t.id} | ${t.priority} | ${wcet} | ${resp} | ${dl} | ${sched} |`);
        }
    }
    if (report.loops.length > 0) {
        lines.push('', '## Auto-Detected Loops', '', '| Enclosing | Header | Back-Edge | Execs | Min Iters | Max Iters | Bound Source |', '| --- | --- | --- | ---: | ---: | ---: | --- |');
        for (const l of report.loops) {
            lines.push(`| ${l.enclosing} | \`${l.headerPc}\` | \`${l.branchPc}\` | ${l.executions} | ${l.minIters} | ${l.maxIters} | ${l.boundSource} |`);
        }
    }
    if (report.unboundedLoops.length > 0) {
        lines.push('', '## Unbounded Static Loops (Needs Stimulus or Annotation)', '', '| Enclosing | Header | Back-Edge | Status |', '| --- | --- | --- | --- |');
        for (const u of report.unboundedLoops) {
            lines.push(`| ${u.enclosing} | \`${u.headerPc}\` | \`${u.branchPc}\` | ${u.boundSource} |`);
        }
    }
    if (report.indirectEdges.length > 0) {
        lines.push('', '## Indirect Call / Branch Edges', '', '| Caller | Source PC | Callee | Target PC | Count |', '| --- | --- | --- | --- | ---: |');
        for (const e of report.indirectEdges) {
            lines.push(`| ${e.from} | \`${e.srcPc}\` | ${e.to} | \`${e.dstPc}\` | ${e.count} |`);
        }
    }
    return lines.join('\n') + '\n';
}

function parseArg(args, flag, fallback) {
    const idx = args.indexOf(flag);
    return idx >= 0 && idx + 1 < args.length ? args[idx + 1] : fallback;
}

if (require.main === module) {
    (async () => {
        const args = process.argv.slice(2);
        const firmwarePath = args.find(a => !a.startsWith('-'));
        if (!firmwarePath) {
            console.error('Usage: node scripts/wcet.cjs <firmware.elf|firmware.bin> [--symbols <file.elf>] [--mcu stm32c011] [--esp8266-rom <rom.bin>] [--esp8266-identity <identity.json>] [--cycles 200000] [--clock 48000000] [--deadline-us 500] [--sweep] [--stress-func <name|0xaddr>] [--model <file.json>] [--loop-safety 1.0] [--strict] [--json] [--check]');
            process.exit(1);
        }
        let model = {};
        const modelPath = parseArg(args, '--model', null);
        if (modelPath) model = JSON.parse(fs.readFileSync(path.resolve(modelPath), 'utf8'));
        const symbolsPath = parseArg(args, '--symbols', model.symbolsElfPath || null);
        const esp8266RomPath = parseArg(args, '--esp8266-rom', null);
        if (args.includes('--esp8266-rom') && (!esp8266RomPath || esp8266RomPath.startsWith('-'))) {
            throw new Error('--esp8266-rom requires a ROM image path');
        }
        const esp8266IdentityPath = parseArg(args, '--esp8266-identity', null);
        if (args.includes('--esp8266-identity') && (!esp8266IdentityPath || esp8266IdentityPath.startsWith('-'))) {
            throw new Error('--esp8266-identity requires an identity JSON path');
        }
        const report = await analyzeFirmware({
            firmwarePath: path.resolve(firmwarePath),
            symbolsElfPath: symbolsPath ? path.resolve(symbolsPath) : undefined,
            esp8266RomPath,
            esp8266IdentityPath,
            mcu: parseArg(args, '--mcu', model.mcu || 'stm32c011'),
            cycles: Number(parseArg(args, '--cycles', String(model.cycles || 200000))),
            clockHz: Number(parseArg(args, '--clock', String(model.clockHz || 0))) || undefined,
            deadlineUs: Number(parseArg(args, '--deadline-us', String(model.deadlineUs || 0))),
            sweep: args.includes('--sweep') || Boolean(model.sweep),
            stressFunc: parseArg(args, '--stress-func', model.stressFunc || null),
            loopBounds: model.loopBounds || {},
            recursionBounds: model.recursionBounds || null,
            indirectTargets: model.indirectTargets || null,
            isrCallees: model.isrCallees || null,
            isrPeriods: model.isrPeriods || {},
            disabledVectors: model.disabledVectors || null,
            entryPoints: model.entryPoints || null,
            tasks: model.tasks,
            loadAddress: model.loadAddress,
            entryPc: model.entryPc,
            maxInsns: model.maxInsns ?? 2048,
            trustObservedLoopBounds: Boolean(model.trustObservedLoopBounds),
            trustDynamicIndirectTargets: Boolean(model.trustDynamicIndirectTargets),
            allowObservedIsrSpecialization: Boolean(model.allowObservedIsrSpecialization),
            disableAbstractInterpretation: args.includes('--disable-absint') || args.includes('--no-absint') || Boolean(model.disableAbstractInterpretation),
            constMemory: model.constMemory || null,
            loopSafetyFactor: Number(parseArg(args, '--loop-safety', String(model.loopSafetyFactor || 1.0))),
            timingModel: model.timingModel || null,
        });
        if (args.includes('--json')) {
            process.stdout.write(JSON.stringify(report, null, 2) + '\n');
        } else {
            process.stdout.write(formatWcetReport(report));
        }
        const gate = verifyWcetReport(report, {
            strict: args.includes('--strict'),
            checkDeadline: args.includes('--check'),
            checkRta: args.includes('--strict'),
            requireCalibratedTiming: args.includes('--require-calibrated') || Boolean(model.requireCalibratedTiming),
        });
        if (!gate.ok) {
            for (const msg of gate.errors) console.error(msg);
            process.exit(1);
        }
    })().catch((err) => {
        console.error(err);
        process.exit(1);
    });
}

module.exports = {
    ...engine,
    analyzeFirmware,
    parseElf32,
    decodeThumbInstruction,
    buildStaticCfg,
    solveHybridFunctionWcet,
    getTimingModel,
    MCU_TIMING_MODELS,
    computeResponseTimeAnalysis,
    verifyWcetReport,
    formatWcetReport,
};
