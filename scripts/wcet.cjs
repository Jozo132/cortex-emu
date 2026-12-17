'use strict';

const fs = require('node:fs');
const path = require('node:path');
const engine = require('./wcet-engine.cjs');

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
};

const MCU_TIMING_MODELS = {
    stm32c011: {
        calibration: 'silicon-calibrated',
        flashWaitStates: 1,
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
        flashWaitStates: 2,
        takenBranchPenalty: 2,
        callPenalty: 2,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
    },
    stm32f401rc: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 2,
        takenBranchPenalty: 1,
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 2,
        cacheMissProbability: 0.05,
    },
    mm32f0010: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 1,
        takenBranchPenalty: 1,
        callPenalty: 2,
        irqEntryCycles: 16,
        irqExitCycles: 15,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
    },
    rp2350a: {
        calibration: 'datasheet-estimated',
        flashWaitStates: 0,
        takenBranchPenalty: 1,
        callPenalty: 1,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 8,
        cacheMissProbability: 0.05,
    },
    'rp2350-rv': {
        calibration: 'datasheet-estimated',
        architecture: 'riscv32',
        pipelineStages: 3,
        flashWaitStates: 0,
        sramWaitStates: 0,
        takenBranchPenalty: 1,
        callPenalty: 1,
        returnPenalty: 1,
        irqEntryCycles: 3,
        irqExitCycles: 2,
        busContentionPerMemAccess: 0,
        cacheMissPenalty: 8,
        cacheMissProbability: 0.05,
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
    const base = MCU_TIMING_MODELS[mcuId] || {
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
        if (filesz === 0 || fileOff + filesz > buffer.length) continue;
        segments.push({ addr: paddr || vaddr, data: buffer.subarray(fileOff, fileOff + filesz) });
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
            if (name) symbols.push({ name, addr: (value & ~1) >>> 0, size });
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
        const hpUnresolved = ordered.slice(0, i).some(hp =>
            hp.priority < task.priority &&
            (!Number.isFinite(hp.wcetCycles) || hp.wcetCycles == null || !Number.isFinite(hp.periodCycles) || hp.periodCycles == null || hp.periodCycles <= 0 || hp.periodSource === 'inferred-average-unsafe')
        );
        const selfWcetUnresolved = !Number.isFinite(task.wcetCycles) || task.wcetCycles == null;
        const selfPeriodUnresolved = task.periodSource === 'inferred-average-unsafe' || !Number.isFinite(task.periodCycles) || task.periodCycles == null || task.periodCycles <= 0;
        if (selfWcetUnresolved || selfPeriodUnresolved || hpUnresolved) {
            out.push({
                id: task.id,
                priority: task.priority,
                wcetCycles: selfWcetUnresolved ? null : task.wcetCycles,
                responseCycles: null,
                periodCycles: selfPeriodUnresolved ? null : task.periodCycles,
                observedAvgPeriodCycles: task.observedAvgPeriodCycles ?? null,
                periodSource: task.periodSource || (selfPeriodUnresolved ? 'missing' : 'annotated'),
                deadlineCycles: Number.isFinite(deadline) && deadline > 0 ? deadline : null,
                utilizationPct: null,
                schedulable: false,
                rtaStatus: selfWcetUnresolved ? 'unresolved-wcet' : 'unresolved-isr-period',
            });
            continue;
        }
        let r = task.wcetCycles;
        let schedulable = true;
        for (let iter = 0; iter < 100; iter++) {
            let interference = 0;
            for (let j = 0; j < i; j++) {
                const hp = ordered[j];
                if (hp.priority < task.priority && hp.periodCycles > 0) {
                    interference += Math.ceil(r / hp.periodCycles) * hp.wcetCycles;
                }
            }
            const next = task.wcetCycles + interference;
            if (next === r) break;
            r = next;
            if (deadline > 0 && r > deadline) {
                schedulable = false;
                break;
            }
        }
        out.push({
            id: task.id,
            priority: task.priority,
            wcetCycles: task.wcetCycles,
            responseCycles: r,
            periodCycles: task.periodCycles,
            periodSource: task.periodSource || 'annotated',
            deadlineCycles: deadline,
            utilizationPct: deadline > 0 ? Number(((r / deadline) * 100).toFixed(2)) : null,
            schedulable,
            rtaStatus: 'verified',
        });
    }
    return out;
}

function loadMcuDescriptor(mcuId) {
    const matrix = JSON.parse(fs.readFileSync(MATRIX_PATH, 'utf8'));
    const entry = matrix.mcus.find(m => m.id === mcuId);
    if (!entry) throw new Error(`Unknown MCU id "${mcuId}". Available: ${matrix.mcus.map(m => m.id).join(', ')}`);
    return entry;
}

async function analyzeFirmware(options) {
    const wasmPath = options.wasmPath || DEFAULT_WASM;
    const mcu = loadMcuDescriptor(options.mcu || 'stm32c011');
    const maxCycles = options.cycles ?? 200000;
    const clockHz = options.clockHz || mcu.memory.resetClockHz;
    const deadlineUs = options.deadlineUs || 0;

    const firmwareBytes = Buffer.isBuffer(options.firmware) ? options.firmware : fs.readFileSync(options.firmwarePath);
    const wasmBytes = fs.readFileSync(wasmPath);
    const { instance } = await WebAssembly.instantiate(wasmBytes, { env: { cortex_emu_custom_v1: () => 0 } });
    const ex = instance.exports;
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
    if (elf) {
        for (const seg of elf.segments) {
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

    const bootVectors = discoverVectors(ex, handle, flashBase, flashBase, mcu.memory.flashSize, sramBase, mcu.memory.sramSize, mcu.memory.irqCount);
    const vectorTables = new Map([[flashBase, bootVectors]]);
    let activeVtor = flashBase;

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
        ex.cortex_emu_reset(handle);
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
            ex.cortex_emu_reset(handle);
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
    const hybridCtx = {
        range: { start: flashBase, end: (flashBase + mcu.memory.flashSize) >>> 0 },
        dynamicEdges,
        measuredLoops,
        calleeIsrs,
        activeExc: 0,
        loopBounds,
        loopSafetyFactor,
        indirectTargets: options.indirectTargets || null,
        recursionBounds: options.recursionBounds || null,
        maxInsns: options.maxInsns ?? 2048,
        trustObservedLoopBounds: Boolean(options.trustObservedLoopBounds),
        trustDynamicIndirectTargets: Boolean(options.trustDynamicIndirectTargets),
        timing,
        symbols,
        cache: new Map(),
        cfgByEntry,
    };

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

    const activeVectors = vectorTables.get(activeVtor) || bootVectors;
    const mergedVectorMap = new Map();
    for (const v of bootVectors) mergedVectorMap.set(v.exception, v);
    for (const v of activeVectors) mergedVectorMap.set(v.exception, v);
    const vectors = [...mergedVectorMap.values()];

    // Automatic fixed-priority Response-Time Analysis (RTA) from detected ISRs + NVIC priorities.
    // Never infer a conservative minimum interarrival period from observed average frequency.
    const isrPeriods = options.isrPeriods || {};
    const rtaTasks = routines
        .filter(r => r.isIsr && r.exception >= 14 && r.calls > 0)
        .map(r => {
            const rawPrio = isrPriorities.has(r.exception) ? isrPriorities.get(r.exception) : 0;
            const normPrio = core <= CORE_ENUM.CORTEX_EMU_CORE_M0PLUS ? (rawPrio >>> 6) : rawPrio;
            const overridePeriod = isrPeriods[r.name] ?? isrPeriods[String(r.exception)] ?? null;
            const observedAvgPeriodCycles = Math.floor(totalCyclesExecuted / Math.max(1, r.calls));
            const periodCycles = overridePeriod != null ? overridePeriod : null;
            const periodSource = overridePeriod != null ? 'annotated' : 'inferred-average-unsafe';
            const deadlineCycles = deadlineUs > 0 ? Math.round((deadlineUs / 1e6) * clockHz) : periodCycles;
            return {
                id: `${r.name} (EXC ${r.exception})`,
                exception: r.exception,
                priority: normPrio,
                wcetCycles: r.hybridWcetCycles,
                periodCycles,
                observedAvgPeriodCycles,
                periodSource,
                deadlineCycles,
            };
        });
    const rta = computeResponseTimeAnalysis(rtaTasks);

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
    };
}

function formatWcetReport(report) {
    const lines = [
        `# cortex-emu Hybrid WCET Analysis (${report.mcuName}, ${(report.clockHz / 1e6).toFixed(1)} MHz, ${report.cyclesExecuted.toLocaleString('en-US')} cycles, ${report.passesRun} pass${report.passesRun === 1 ? '' : 'es'})`,
        '',
        `- Timing model: \`${report.timingModel.calibration}\` (WS=${report.timingModel.flashWaitStates}, branch=+${report.timingModel.takenBranchPenalty}, call=+${report.timingModel.callPenalty}, IRQ=${report.timingModel.irqEntryCycles}+${report.timingModel.irqExitCycles})`,
        `- Active VTOR: \`${report.activeVtor}\`, Vectors: ${report.vectorsDetected}, Routines: ${report.routines.length}, Loops: ${report.loops.length}, Unbounded loops: ${report.unboundedLoops.length}, Indirect edges: ${report.indirectEdges.length}, Faults: ${report.faults}`,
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
        lines.push('', '## Automatic ISR Response-Time Analysis (RTA)', '', '| ISR | Priority | WCET (cyc) | Response Time (cyc) | Deadline (cyc) | Schedulable |', '| --- | ---: | ---: | ---: | ---: | --- |');
        for (const t of report.rta) {
            const wcet = t.wcetCycles != null ? String(t.wcetCycles) : 'UNBOUNDED';
            const resp = t.responseCycles != null ? String(t.responseCycles) : 'UNRESOLVED';
            const dl = t.deadlineCycles != null ? String(t.deadlineCycles) : 'UNSPECIFIED';
            const sched = t.rtaStatus && t.rtaStatus !== 'verified' ? t.rtaStatus : (t.schedulable ? 'yes' : 'NO');
            lines.push(`| ${t.id} | ${t.priority} | ${wcet} | ${resp} | ${dl} | ${sched} |`);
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
            console.error('Usage: node scripts/wcet.cjs <firmware.elf|firmware.bin> [--symbols <file.elf>] [--mcu stm32c011] [--cycles 200000] [--clock 48000000] [--deadline-us 500] [--sweep] [--stress-func <name|0xaddr>] [--model <file.json>] [--loop-safety 1.0] [--strict] [--json] [--check]');
            process.exit(1);
        }
        let model = {};
        const modelPath = parseArg(args, '--model', null);
        if (modelPath) model = JSON.parse(fs.readFileSync(path.resolve(modelPath), 'utf8'));
        const symbolsPath = parseArg(args, '--symbols', model.symbolsElfPath || null);
        const report = await analyzeFirmware({
            firmwarePath: path.resolve(firmwarePath),
            symbolsElfPath: symbolsPath ? path.resolve(symbolsPath) : undefined,
            mcu: parseArg(args, '--mcu', model.mcu || 'stm32c011'),
            cycles: Number(parseArg(args, '--cycles', String(model.cycles || 200000))),
            clockHz: Number(parseArg(args, '--clock', String(model.clockHz || 0))) || undefined,
            deadlineUs: Number(parseArg(args, '--deadline-us', String(model.deadlineUs || 0))),
            sweep: args.includes('--sweep') || Boolean(model.sweep),
            stressFunc: parseArg(args, '--stress-func', model.stressFunc || null),
            loopBounds: model.loopBounds || {},
            isrPeriods: model.isrPeriods || {},
            loopSafetyFactor: Number(parseArg(args, '--loop-safety', String(model.loopSafetyFactor || 1.0))),
            timingModel: model.timingModel || null,
        });
        if (args.includes('--json')) {
            process.stdout.write(JSON.stringify(report, null, 2) + '\n');
        } else {
            process.stdout.write(formatWcetReport(report));
        }
        if (args.includes('--strict') && report.unboundedLoops.length > 0) {
            for (const u of report.unboundedLoops) {
                console.error(`UNBOUNDED LOOP: ${u.enclosing} (${u.headerPc} <- ${u.branchPc})`);
            }
            process.exit(1);
        }
        if (args.includes('--check') && report.deadlineUs > 0) {
            const violations = report.routines.filter(r => r.hybridWcetUs > report.deadlineUs);
            if (violations.length > 0) {
                for (const v of violations) {
                    console.error(`WCET DEADLINE EXCEEDED: ${v.name} (${v.hybridWcetUs} us > ${report.deadlineUs} us)`);
                }
                process.exit(1);
            }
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
    formatWcetReport,
};
