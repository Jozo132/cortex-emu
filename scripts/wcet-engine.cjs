'use strict';

const absInt = require('./wcet-absint.cjs');

/**
 * Architecture-independent static & hybrid WCET analysis engine.
 *
 * Separates:
 *   1. Instruction & control-flow metadata decoding (per architecture or via C backend `decode_meta`)
 *   2. Processor-specific timing models (pipeline, cache, memory latency, DMA, multicore contention)
 *   3. Static CFG, dominator-based natural loop analysis, and call-graph construction (with recursion detection)
 *   4. Explicit WCET provenance classification (measured, calibrated-bound, estimated-bound, conditional-bound, unresolved)
 */

const INSN_CLASS = Object.freeze({
    ALU: 0,
    MUL_DIV: 1,
    FPU: 2,
    LOAD: 3,
    STORE: 4,
    LOAD_MULTI: 5,
    STORE_MULTI: 6,
    BRANCH: 7,
    COND_BRANCH: 8,
    INDIRECT_BRANCH: 9,
    CALL: 10,
    INDIRECT_CALL: 11,
    RETURN: 12,
    EXCEPTION_RETURN: 13,
    SYSTEM: 14,
});

const INSN_CLASS_NAMES = Object.freeze([
    'alu',
    'mul_div',
    'fpu',
    'load',
    'store',
    'load_multi',
    'store_multi',
    'branch',
    'cond_branch',
    'indirect_branch',
    'call',
    'indirect_call',
    'return',
    'exception_return',
    'system',
    'table_branch',
]);

const INSN_FLAG = Object.freeze({
    FALLS_THROUGH: 1,
    HAS_TARGET: 2,
    CONDITIONAL: 4,
    MEMORY: 8,
    INDIRECT: 16,
    PRIVILEGED: 32,
    HW_LOOP: 64,
});

function popcount16(v) {
    let c = 0;
    let x = v & 0xffff;
    while (x) {
        c += x & 1;
        x >>>= 1;
    }
    return c;
}

function signExtend(val, bits) {
    const shift = 32 - bits;
    return (val << shift) >> shift;
}

/* ── Processor-specific timing model evaluation ────────────────────────── */

function normalizeTimingModel(base = {}, overrides = null) {
    const merged = {
        calibration: 'datasheet-estimated',
        flashWaitStates: 0,
        sramWaitStates: 0,
        mmioWaitStates: 0,
        takenBranchPenalty: 1,
        callPenalty: 1,
        returnPenalty: 0,
        irqEntryCycles: 12,
        irqExitCycles: 12,
        busContentionPerMemAccess: 0,
        dmaContentionPerMemAccess: 0,
        dmaBandwidthFraction: 0,
        dmaBurstPenalty: 0,
        multicoreContentionPerMemAccess: 0,
        activeCores: 1,
        sharedBusContentionPenalty: 0,
        cacheMode: 'worst-case',
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
        icacheMissPenalty: null,
        icacheMissProbability: null,
        dcacheMissPenalty: 0,
        dcacheMissProbability: 0,
        pipelineStages: 3,
        fetchWaitMultiplier: 1,
        memoryRegions: null,
        ...base,
    };
    if (overrides) {
        Object.assign(merged, overrides);
        merged.calibration = overrides.calibration || 'user-model';
    }
    return merged;
}

function effectiveMemContention(timing) {
    const probabilistic = timing.cacheMode === 'probabilistic';
    const dmaBurst = timing.dmaBurstPenalty || 0;
    const dma = (timing.dmaContentionPerMemAccess || 0) +
        (dmaBurst > 0 ? (probabilistic ? ((timing.dmaBandwidthFraction || 0) * dmaBurst) : ((timing.dmaBandwidthFraction || 0) > 0 ? dmaBurst : 0)) : 0);
    const mc = (timing.multicoreContentionPerMemAccess || 0) +
        ((timing.activeCores || 1) > 1 ? (timing.sharedBusContentionPenalty || 0) : 0);
    const dcachePen = timing.dcacheMissPenalty || 0;
    const dcache = dcachePen > 0
        ? (probabilistic ? dcachePen * (timing.dcacheMissProbability || 0) : dcachePen)
        : 0;
    const memWait = Math.max(timing.sramWaitStates || 0, timing.mmioWaitStates || 0);
    return (timing.busContentionPerMemAccess || 0) + dma + mc + dcache + memWait;
}

function effectiveIcachePenalty(timing) {
    const pen = timing.icacheMissPenalty != null ? timing.icacheMissPenalty : (timing.cacheMissPenalty || 0);
    if (pen <= 0) return 0;
    if (timing.cacheMode === 'probabilistic') {
        const prob = timing.icacheMissProbability != null ? timing.icacheMissProbability : (timing.cacheMissProbability || 0);
        return pen * prob;
    }
    /* Conservative worst-case cache bound: assume instruction fetch miss on every access. */
    return pen;
}

function validateTimingModel(timing) {
    const errors = [];
    const nonNegFields = [
        'flashWaitStates', 'sramWaitStates', 'mmioWaitStates',
        'takenBranchPenalty', 'callPenalty', 'returnPenalty',
        'irqEntryCycles', 'irqExitCycles',
        'busContentionPerMemAccess', 'dmaContentionPerMemAccess', 'dmaBurstPenalty',
        'multicoreContentionPerMemAccess', 'sharedBusContentionPenalty',
        'cacheMissPenalty', 'dcacheMissPenalty', 'fetchWaitMultiplier',
    ];
    for (const f of nonNegFields) {
        const v = timing[f];
        if (v != null && (typeof v !== 'number' || !Number.isFinite(v) || v < 0)) {
            errors.push({ kind: 'invalid-timing-parameter', field: f, value: v, detail: `Timing parameter "${f}" must be a finite nonnegative number` });
        }
    }
    if (timing.icacheMissPenalty != null && (typeof timing.icacheMissPenalty !== 'number' || !Number.isFinite(timing.icacheMissPenalty) || timing.icacheMissPenalty < 0)) {
        errors.push({ kind: 'invalid-timing-parameter', field: 'icacheMissPenalty', value: timing.icacheMissPenalty, detail: 'Timing parameter "icacheMissPenalty" must be a finite nonnegative number' });
    }
    for (const pf of ['cacheMissProbability', 'icacheMissProbability', 'dcacheMissProbability', 'dmaBandwidthFraction']) {
        const v = timing[pf];
        if (v != null && (typeof v !== 'number' || !Number.isFinite(v) || v < 0 || v > 1)) {
            errors.push({ kind: 'invalid-timing-parameter', field: pf, value: v, detail: `Timing parameter "${pf}" must be in [0, 1]` });
        }
    }
    for (const intF of ['activeCores', 'pipelineStages']) {
        const v = timing[intF];
        if (v != null && (typeof v !== 'number' || !Number.isInteger(v) || v < 1)) {
            errors.push({ kind: 'invalid-timing-parameter', field: intF, value: v, detail: `Timing parameter "${intF}" must be a positive integer` });
        }
    }
    if (timing.memoryRegions != null) {
        if (!Array.isArray(timing.memoryRegions)) {
            errors.push({ kind: 'invalid-timing-parameter', field: 'memoryRegions', value: timing.memoryRegions, detail: 'memoryRegions must be an array' });
        } else {
            for (let i = 0; i < timing.memoryRegions.length; i++) {
                const reg = timing.memoryRegions[i];
                if (!reg || typeof reg !== 'object' || typeof reg.start !== 'number' || typeof reg.end !== 'number' ||
                    !Number.isFinite(reg.start) || !Number.isFinite(reg.end) || reg.start < 0 || reg.end <= reg.start ||
                    [reg.fetchWaitStates, reg.thumb32MinCycles].some(value => value != null && (!Number.isFinite(value) || value < 0))) {
                    errors.push({ kind: 'invalid-timing-parameter', field: `memoryRegions[${i}]`, value: reg, detail: `memoryRegions[${i}] must have 0 <= start < end and nonnegative finite timing values` });
                }
            }
        }
    }
    return errors;
}

function validateAnnotations({ loopBounds = {}, recursionBounds = null, isrPeriods = null, timing = null, clockHz = null, loopSafetyFactor = null, maxInsns = null } = {}) {
    const errors = [];
    if (loopBounds && typeof loopBounds === 'object') {
        for (const [k, v] of Object.entries(loopBounds)) {
            if (typeof v !== 'number' || !Number.isInteger(v) || v < 1 || v > Number.MAX_SAFE_INTEGER) {
                errors.push({ kind: 'invalid-loop-bound', key: k, value: v, detail: `Loop bound "${k}" must be a positive safe integer` });
            }
        }
    }
    if (recursionBounds && typeof recursionBounds === 'object') {
        for (const [k, v] of Object.entries(recursionBounds)) {
            if (typeof v !== 'number' || !Number.isInteger(v) || v < 1 || v > Number.MAX_SAFE_INTEGER) {
                errors.push({ kind: 'invalid-recursion-bound', key: k, value: v, detail: `Recursion bound "${k}" must be a positive safe integer` });
            }
        }
    }
    if (isrPeriods && typeof isrPeriods === 'object') {
        for (const [k, v] of Object.entries(isrPeriods)) {
            if (typeof v !== 'number' || !Number.isInteger(v) || v < 1 || v > Number.MAX_SAFE_INTEGER) {
                errors.push({ kind: 'invalid-isr-period', key: k, value: v, detail: `ISR period "${k}" must be a positive safe integer` });
            }
        }
    }
    if (clockHz != null && (typeof clockHz !== 'number' || !Number.isFinite(clockHz) || clockHz <= 0)) {
        errors.push({ kind: 'invalid-clock-hz', value: clockHz, detail: 'clockHz must be a finite positive number' });
    }
    if (loopSafetyFactor != null && (typeof loopSafetyFactor !== 'number' || !Number.isFinite(loopSafetyFactor) || loopSafetyFactor < 1.0)) {
        errors.push({ kind: 'invalid-loop-safety-factor', value: loopSafetyFactor, detail: 'loopSafetyFactor must be a finite number >= 1.0' });
    }
    if (maxInsns != null && (typeof maxInsns !== 'number' || !Number.isInteger(maxInsns) || maxInsns < 1)) {
        errors.push({ kind: 'invalid-max-insns', value: maxInsns, detail: 'maxInsns must be a positive integer' });
    }
    if (timing) errors.push(...validateTimingModel(timing));
    return errors;
}

function safeAdd(a, b) {
    if (!Number.isFinite(a) || !Number.isFinite(b)) return Infinity;
    const s = a + b;
    return s > Number.MAX_SAFE_INTEGER ? Infinity : s;
}

function safeMul(a, b) {
    if (!Number.isFinite(a) || !Number.isFinite(b)) return Infinity;
    const p = a * b;
    return p > Number.MAX_SAFE_INTEGER ? Infinity : p;
}

/**
 * Evaluate processor-specific cycle cost for a decoded instruction metadata record.
 * Instruction semantics (kind, memOps, baseCycles) are strictly independent of the timing model.
 */
function evaluateInsnTiming(meta, timing) {
    if (meta.kind === 'unknown' || meta.unresolved) {
        return {
            cycles: Infinity,
            takenExtra: 0,
            unresolved: true,
        };
    }
    const region = Array.isArray(timing.memoryRegions) ? timing.memoryRegions.find(reg => meta.pc >= reg.start && meta.pc < reg.end) : null;
    const icache = (region && region.icache === false) ? 0 : effectiveIcachePenalty(timing);
    const memContention = effectiveMemContention(timing);
    const fetchExtra = region ? region.fetchWaitStates || 0 : (timing.fetchWaitMultiplier ?? 1) * (timing.flashWaitStates || 0);
    const memOps = meta.memOps || 0;
    const base = Math.max(meta.baseCycles || 1, meta.size === 4 ? region?.thumb32MinCycles || 0 : 0);

    switch (meta.kind) {
        case 'branch':
        case INSN_CLASS.BRANCH:
            return {
                cycles: base + (timing.takenBranchPenalty || 0) + icache + fetchExtra,
                takenExtra: 0,
            };
        case 'cond_branch':
        case INSN_CLASS.COND_BRANCH:
            return {
                cycles: base + icache + fetchExtra,
                takenExtra: 2 + (timing.takenBranchPenalty || 0),
            };
        case 'table_branch':
        case 'indirect_branch':
        case INSN_CLASS.INDIRECT_BRANCH:
            return {
                cycles: base + (timing.takenBranchPenalty || 0) + icache + fetchExtra,
                takenExtra: 0,
            };
        case 'call':
        case INSN_CLASS.CALL:
        case 'indirect_call':
        case INSN_CLASS.INDIRECT_CALL:
            return {
                cycles: base + (timing.callPenalty || 0) + icache + fetchExtra,
                takenExtra: 0,
            };
        case 'return':
        case INSN_CLASS.RETURN:
        case 'exception_return':
        case INSN_CLASS.EXCEPTION_RETURN:
            return {
                cycles: base + memOps * memContention + (timing.takenBranchPenalty || 0) + (timing.returnPenalty || 0) + icache + fetchExtra,
                takenExtra: 0,
            };
        case 'load':
        case 'store':
        case 'load_multi':
        case 'store_multi':
        case 'mem':
        case INSN_CLASS.LOAD:
        case INSN_CLASS.STORE:
        case INSN_CLASS.LOAD_MULTI:
        case INSN_CLASS.STORE_MULTI:
            return {
                cycles: base + Math.max(1, memOps) * memContention + icache + fetchExtra,
                takenExtra: 0,
            };
        case 'fpu':
        case INSN_CLASS.FPU:
            if (timing.fpuCycles != null && Number.isFinite(timing.fpuCycles) && timing.fpuCycles > 0) {
                return {
                    cycles: timing.fpuCycles + memOps * memContention + icache + fetchExtra,
                    takenExtra: 0,
                };
            }
            if (timing.allowUnverifiedFpu) {
                return {
                    cycles: base + memOps * memContention + icache + fetchExtra,
                    takenExtra: 0,
                };
            }
            return {
                cycles: Infinity,
                takenExtra: 0,
                unresolved: true,
                unresolvedKind: 'unverified-fpu-timing',
            };
        case 'system':
        case INSN_CLASS.SYSTEM:
            if (meta.systemTrap && !timing.allowUnboundedSystemInsns) {
                return {
                    cycles: Infinity,
                    takenExtra: 0,
                    unresolved: true,
                    unresolvedKind: 'unbounded-system-instruction',
                };
            }
            return {
                cycles: base + memOps * memContention + icache + fetchExtra,
                takenExtra: 0,
            };
        default:
            return {
                cycles: base + memOps * memContention + icache + fetchExtra,
                takenExtra: 0,
            };
    }
}

/* ── Architecture metadata decoders (semantics only, zero timing) ──────── */

function decodeThumbMeta(readMem, pc) {
    const hw = readMem(pc, 2) & 0xffff;
    const is32 = (hw >> 11) >= 0x1d;
    const size = is32 ? 4 : 2;
    const nextPc = (pc + size) >>> 0;

    if (!is32) {
        if ((hw & 0xf800) === 0xe000) {
            const target = (pc + 4 + (signExtend(hw & 0x7ff, 11) << 1)) >>> 0;
            return { pc, size, kind: 'branch', target, nextPc, fallsThrough: false, memOps: 0, baseCycles: 3 };
        }
        if ((hw & 0xf000) === 0xd000 && ((hw >> 8) & 0xf) < 14) {
            const target = (pc + 4 + (signExtend(hw & 0xff, 8) << 1)) >>> 0;
            return { pc, size, kind: 'cond_branch', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        if ((hw & 0xf500) === 0xb100) {
            const imm = (((hw >> 9) & 1) << 6) | (((hw >> 3) & 0x1f) << 1);
            const target = (pc + 4 + imm) >>> 0;
            return { pc, size, kind: 'cond_branch', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        if ((hw & 0xff87) === 0x4700) {
            const rm = (hw >> 3) & 0xf;
            return { pc, size, kind: rm === 14 ? 'return' : 'indirect_branch', nextPc, fallsThrough: false, memOps: 0, baseCycles: 3 };
        }
        // MOV PC, Rm (0x4687..0x46FF with Rd=15) / ADD PC, Rm (0x4487..0x44FF with Rd=15)
        if ((hw & 0xff87) === 0x4687 || (hw & 0xff87) === 0x4487) {
            const rm = (hw >> 3) & 0xf;
            return { pc, size, kind: ((hw & 0xff87) === 0x4687 && rm === 14) ? 'return' : 'indirect_branch', nextPc, fallsThrough: false, memOps: 0, baseCycles: 3 };
        }
        if ((hw & 0xff87) === 0x4780) {
            return { pc, size, kind: 'indirect_call', nextPc, fallsThrough: true, memOps: 0, baseCycles: 3 };
        }
        if ((hw & 0xfe00) === 0xbc00) {
            const n = popcount16(hw & 0x1ff);
            const isRet = (hw & 0x0100) !== 0;
            return {
                pc, size, kind: isRet ? 'return' : 'load_multi', nextPc,
                fallsThrough: !isRet, memOps: n, baseCycles: 1 + n + (isRet ? 2 : 0),
            };
        }
        if ((hw & 0xfe00) === 0xb400) {
            const n = popcount16(hw & 0x1ff);
            return { pc, size, kind: 'store_multi', nextPc, fallsThrough: true, memOps: n, baseCycles: 1 + n };
        }
        if ((hw & 0xf000) === 0xc000) {
            const n = Math.max(1, popcount16(hw & 0xff));
            return { pc, size, kind: (hw & 0x0800) ? 'load_multi' : 'store_multi', nextPc, fallsThrough: true, memOps: n, baseCycles: 1 + n };
        }
        const top4 = hw >> 12;
        if (top4 === 5 || top4 === 6 || top4 === 7 || top4 === 8 || top4 === 9 || (hw & 0xf800) === 0x4800) {
            const isLoad = (hw & 0xf800) === 0x4800 || (top4 === 5 && ((hw >> 9) & 7) >= 3) ||
                (top4 >= 6 && top4 <= 9 && ((hw >> 11) & 1) !== 0);
            return { pc, size, kind: isLoad ? 'load' : 'store', nextPc, fallsThrough: true, memOps: 1, baseCycles: 2 };
        }
        // Known 16-bit Thumb ALU / shift / add / sub / mov / cmp / ADR / SP-adjust / SXTH / REV / IT / NOP / hints / SVC / CPS
        if (
            top4 <= 3 || // LSL/LSR/ASR/ADD/SUB/MOV/CMP immediate/reg
            (hw & 0xfc00) === 0x4000 || // Data-processing register (AND..MVN)
            (hw & 0xfc00) === 0x4400 || // Special data instructions (ADD/CMP/MOV high regs)
            top4 === 0xa || // ADR / ADD (SP plus imm)
            (hw & 0xff00) === 0xb000 || // ADD/SUB SP, #imm
            (hw & 0xff00) === 0xb200 || // SXTH/SXTB/UXTH/UXTB
            (hw & 0xff00) === 0xba00 || // REV/REV16/REVSH
            (hw & 0xffe8) === 0xb660 || // CPSIE/CPSID
            (hw & 0xff00) === 0xbf00 || // IT / NOP / YIELD / WFE / WFI / SEV
            (hw & 0xff00) === 0xdf00 || // SVC
            (hw & 0xff00) === 0xbe00    // BKPT
        ) {
            if ((hw & 0xffc0) === 0x4340) {
                return { pc, size, kind: 'mul_div', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
            }
            if ((hw & 0xff00) === 0xdf00 || (hw & 0xff00) === 0xbe00 || hw === 0xbf20 || hw === 0xbf30) {
                return { pc, size, kind: 'system', systemTrap: true, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
            }
            if ((hw & 0xff00) === 0xbf00 || (hw & 0xffe8) === 0xb660) {
                return { pc, size, kind: 'system', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
            }
            return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        return { pc, size, kind: 'unknown', unresolved: true, nextPc, fallsThrough: true, memOps: 0, baseCycles: null };
    }

    const hw2 = readMem((pc + 2) >>> 0, 2) & 0xffff;
    if (hw === 0xf3af && hw2 === 0x8000) { // NOP.W
        return { pc, size, kind: 'system', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    if ((hw & 0xf800) === 0xf000 && (hw2 & 0xd000) === 0xd000) {
        const s = (hw >> 10) & 1, j1 = (hw2 >> 13) & 1, j2 = (hw2 >> 11) & 1;
        const i1 = ~(j1 ^ s) & 1, i2 = ~(j2 ^ s) & 1;
        const imm = (s << 24) | (i1 << 23) | (i2 << 22) | ((hw & 0x3ff) << 12) | ((hw2 & 0x7ff) << 1);
        const target = (pc + 4 + signExtend(imm, 25)) >>> 0;
        return { pc, size, kind: 'call', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 4 };
    }
    if ((hw & 0xf800) === 0xf000 && (hw2 & 0xd000) === 0x9000) {
        const s = (hw >> 10) & 1, j1 = (hw2 >> 13) & 1, j2 = (hw2 >> 11) & 1;
        const i1 = ~(j1 ^ s) & 1, i2 = ~(j2 ^ s) & 1;
        const imm = (s << 24) | (i1 << 23) | (i2 << 22) | ((hw & 0x3ff) << 12) | ((hw2 & 0x7ff) << 1);
        const target = (pc + 4 + signExtend(imm, 25)) >>> 0;
        return { pc, size, kind: 'branch', target, nextPc, fallsThrough: false, memOps: 0, baseCycles: 3 };
    }
    if ((hw & 0xf800) === 0xf000 && (hw2 & 0xd000) === 0x8000 && ((hw >> 6) & 0xf) < 14) {
        const s = (hw >> 10) & 1, j1 = (hw2 >> 13) & 1, j2 = (hw2 >> 11) & 1;
        const imm = (s << 20) | (j2 << 19) | (j1 << 18) | ((hw & 0x3f) << 12) | ((hw2 & 0x7ff) << 1);
        const target = (pc + 4 + signExtend(imm, 21)) >>> 0;
        return { pc, size, kind: 'cond_branch', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    if ((hw & 0xffd0) === 0xe890) {
        const n = Math.max(1, popcount16(hw2));
        const isRet = (hw2 & 0x8000) !== 0;
        return {
            pc, size, kind: isRet ? 'return' : 'load_multi', nextPc,
            fallsThrough: !isRet, memOps: n, baseCycles: 1 + n + (isRet ? 2 : 0),
        };
    }
    if ((hw & 0xffd0) === 0xe900 || (hw & 0xffd0) === 0xe880) {
        const n = Math.max(1, popcount16(hw2));
        return { pc, size, kind: 'store_multi', nextPc, fallsThrough: true, memOps: n, baseCycles: 1 + n };
    }
    if (((hw & 0xfff0) === 0xfb90 || (hw & 0xfff0) === 0xfbb0) && (hw2 & 0xf0f0) === 0xf0f0) {
        return { pc, size, kind: 'mul_div', nextPc, fallsThrough: true, memOps: 0, baseCycles: 12 };
    }
    if ((hw & 0xff00) === 0xfb00) {
        return { pc, size, kind: 'mul_div', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    if ((hw & 0xfff0) === 0xe8d0 && (hw2 & 0xffe0) === 0xf000) {
        // TBB / TBH table branch: statically decode PC-relative switch tables when a preceding range guard exists
        const rn = hw & 0xf;
        const rm = hw2 & 0xf;
        const isHalfword = (hw2 & 0x0010) !== 0;
        if (rn === 15) {
            let maxIndex = null;
            for (let back = 2; back <= 12 && maxIndex == null; back += 2) {
                const probePc = pc - back;
                if (probePc < 0) break;
                const prev = readMem(probePc);
                if (prev == null) break;
                if (rm <= 7 && (prev & 0xff00) === (0x2800 | (rm << 8))) {
                    const imm = prev & 0xff;
                    if (imm <= 255) maxIndex = imm;
                } else if (back >= 4) {
                    const p1 = readMem(probePc);
                    const p2 = readMem(probePc + 2);
                    if (p1 != null && p2 != null && (p1 & 0xfbff) === (0xf1b0 | rm) && (p2 & 0x8f00) === 0x0f00) {
                        const iBit = (p1 >> 10) & 1;
                        const imm3 = (p2 >> 12) & 7;
                        const imm8 = p2 & 0xff;
                        if (((iBit << 3) | imm3) === 0 && imm8 <= 255) maxIndex = imm8;
                    }
                }
            }
            if (maxIndex != null && maxIndex >= 0 && maxIndex <= 255) {
                const tableBase = pc + 4;
                const targetSet = new Set();
                let valid = true;
                for (let idx = 0; idx <= maxIndex; idx++) {
                    let entry;
                    if (isHalfword) {
                        entry = readMem(tableBase + idx * 2);
                    } else {
                        const word16 = readMem(tableBase + (idx & ~1));
                        entry = word16 == null ? null : ((idx & 1) ? ((word16 >> 8) & 0xff) : (word16 & 0xff));
                    }
                    if (entry == null) { valid = false; break; }
                    targetSet.add((tableBase + entry * 2) >>> 0);
                }
                if (valid && targetSet.size > 0) {
                    return {
                        pc, size, kind: 'table_branch', tableTargets: [...targetSet],
                        nextPc, fallsThrough: false, memOps: 1, baseCycles: 3,
                    };
                }
            }
        }
        return { pc, size, kind: 'indirect_branch', nextPc, fallsThrough: false, memOps: 1, baseCycles: 3 };
    }
    if ((hw & 0xfe00) === 0xf800 || (hw & 0xfe00) === 0xe800 || (hw & 0xff00) === 0xed00) {
        const isLoad = (hw & 0x0010) !== 0;
        const rt = (hw2 >> 12) & 0xf;
        if (isLoad && (hw & 0xfe00) === 0xf800 && rt === 15) {
            // LDR.W PC, [...] changes control flow (indirect branch)
            return { pc, size, kind: 'indirect_branch', nextPc, fallsThrough: false, memOps: 1, baseCycles: 3 };
        }
        return { pc, size, kind: isLoad ? 'load' : 'store', nextPc, fallsThrough: true, memOps: 1, baseCycles: 2 };
    }
    // Known 32-bit Thumb data-processing (modified imm, plain imm, shifted reg, reg) & barriers/MRS/MSR & VFP
    if (
        ((hw & 0xf800) === 0xf000 && (hw2 & 0x8000) === 0x0000) || // Data processing (modified/plain imm)
        ((hw & 0xfe00) === 0xea00 && (hw2 & 0x8000) === 0x0000) || // Data processing (shifted reg)
        ((hw & 0xff00) === 0xfa00 && (hw2 & 0xf000) === 0xf000)    // Data processing (register)
    ) {
        return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    if ((hw & 0xfff0) === 0xf3b0 || (hw & 0xfff0) === 0xf380 || (hw & 0xfff0) === 0xf3e0) {
        return { pc, size, kind: 'system', nextPc, fallsThrough: true, memOps: 0, baseCycles: 2 };
    }
    if ((hw & 0xff00) === 0xee00) {
        return { pc, size, kind: 'fpu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 2 };
    }
    return { pc, size, kind: 'unknown', unresolved: true, nextPc, fallsThrough: true, memOps: 0, baseCycles: null };
}

/**
 * RV32I/M/A/F/C instruction metadata decoder (2-byte compressed + 4-byte standard).
 * Semantics only — timing is evaluated separately by the processor timing model.
 */
function decodeRiscv32Meta(readMem, pc) {
    const hw = readMem(pc, 2) & 0xffff;
    const isCompressed = (hw & 0x3) !== 0x3;
    const size = isCompressed ? 2 : 4;
    const nextPc = (pc + size) >>> 0;

    if (isCompressed) {
        const q = hw & 0x3;
        const funct3 = (hw >> 13) & 0x7;
        // C.J (q=1, funct3=5) and C.JAL (q=1, funct3=1)
        if (q === 1 && (funct3 === 5 || funct3 === 1)) {
            const imm =
                (((hw >> 12) & 1) << 11) | (((hw >> 8) & 1) << 10) | (((hw >> 9) & 3) << 8) |
                (((hw >> 6) & 1) << 7) | (((hw >> 7) & 1) << 6) | (((hw >> 2) & 1) << 5) |
                (((hw >> 11) & 1) << 4) | (((hw >> 3) & 7) << 1);
            const target = (pc + signExtend(imm, 12)) >>> 0;
            const isCall = funct3 === 1;
            return { pc, size, kind: isCall ? 'call' : 'branch', target, nextPc, fallsThrough: isCall, memOps: 0, baseCycles: 1 };
        }
        // C.BEQZ (q=1, funct3=6) / C.BNEZ (q=1, funct3=7)
        if (q === 1 && (funct3 === 6 || funct3 === 7)) {
            const imm =
                (((hw >> 12) & 1) << 8) | (((hw >> 5) & 3) << 6) | (((hw >> 2) & 1) << 5) |
                (((hw >> 10) & 3) << 3) | (((hw >> 3) & 3) << 1);
            const target = (pc + signExtend(imm, 9)) >>> 0;
            return { pc, size, kind: 'cond_branch', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        // C.JR / C.JALR (q=2, funct3=4, rs2=0)
        if (q === 2 && funct3 === 4 && ((hw >> 2) & 0x1f) === 0) {
            const rs1 = (hw >> 7) & 0x1f;
            const bit12 = (hw >> 12) & 1;
            if (rs1 !== 0) {
                if (bit12 === 0) {
                    return { pc, size, kind: rs1 === 1 ? 'return' : 'indirect_branch', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
                }
                return { pc, size, kind: 'indirect_call', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
            }
            return { pc, size, kind: 'system', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        // Zcmp: CM.PUSH / CM.POP / CM.POPRETZ / CM.POPRET
        if (q === 2 && (hw & 0xf803) === 0xb802) {
            const sub = (hw >> 8) & 7;
            const rlist = (hw >> 4) & 0xf;
            if (rlist >= 4) {
                const n = rlist === 15 ? 13 : (rlist - 3);
                if (sub === 0) return { pc, size, kind: 'store_multi', nextPc, fallsThrough: true, memOps: n, baseCycles: n };
                if (sub === 2) return { pc, size, kind: 'load_multi', nextPc, fallsThrough: true, memOps: n, baseCycles: n };
                if (sub === 4 || sub === 6) return { pc, size, kind: 'return', nextPc, fallsThrough: false, memOps: n, baseCycles: n + 1 };
            }
        }
        // WCH XW / Xwchc compressed byte/halfword loads & stores
        // C.LBU (q=0, funct3=1), C.SB (q=0, funct3=5), C.LHU (q=2, funct3=1), C.SH (q=2, funct3=5)
        if ((q === 0 || q === 2) && (funct3 === 1 || funct3 === 5)) {
            const isStore = funct3 === 5;
            return { pc, size, kind: isStore ? 'store' : 'load', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
        }
        // XW SP-relative (q=0, funct3=4, bits[12:11]==00): C.LBUSP/C.LHUSP (sub 0,1) / C.SBSP/C.SHSP (sub 2,3)
        // and Zcb loads/stores (q=0, funct3=4, sub 0..3)
        if (q === 0 && funct3 === 4) {
            if (((hw >> 11) & 3) === 0) {
                const xwSub = (hw >> 5) & 3;
                return { pc, size, kind: xwSub < 2 ? 'load' : 'store', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
            }
            const sub = (hw >> 10) & 7;
            if (sub <= 1) return { pc, size, kind: 'load', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
            if (sub === 2 || sub === 3) return { pc, size, kind: 'store', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
        }
        if (q === 1 && funct3 === 4 && ((hw >> 10) & 3) === 3 && ((hw >> 12) & 1) === 1 && ((hw >> 5) & 3) === 2) {
            return { pc, size, kind: 'mul_div', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        // Compressed loads/stores (q=0 funct3=2,3,6,7; q=2 funct3=2,3,6,7)
        if ((q === 0 || q === 2) && (funct3 === 2 || funct3 === 3 || funct3 === 6 || funct3 === 7)) {
            const isStore = funct3 >= 6;
            return { pc, size, kind: isStore ? 'store' : 'load', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
        }
        // Known compressed ALU / immediate / shift / stack-adjust / mv / add / Zcmp mv
        if (
            (hw !== 0 && q === 0 && funct3 === 0) || // C.ADDI4SPN
            (q === 1 && (funct3 === 0 || funct3 === 2 || funct3 === 3 || funct3 === 4)) || // C.NOP/ADDI/LI/ADDI16SP/LUI/SRLI/SRAI/ANDI/SUB/XOR/OR/AND/Zcb
            (q === 2 && (funct3 === 0 || funct3 === 4 || (funct3 === 5 && ((hw & 0xfc63) === 0xac22 || (hw & 0xfc63) === 0xac62)))) // C.SLLI/C.MV/C.ADD/CM.MV*
        ) {
            return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        return { pc, size, kind: 'unknown', unresolved: true, nextPc, fallsThrough: true, memOps: 0, baseCycles: null };
    }

    const insn = ((readMem((pc + 2) >>> 0, 2) & 0xffff) << 16) | hw;
    const opcode = insn & 0x7f;
    const rd = (insn >>> 7) & 0x1f;
    const funct3 = (insn >>> 12) & 0x7;
    const rs1 = (insn >>> 15) & 0x1f;
    const funct7 = (insn >>> 25) & 0x7f;

    // JAL
    if (opcode === 0x6f) {
        const imm =
            (((insn >>> 31) & 1) << 20) | (((insn >>> 12) & 0xff) << 12) |
            (((insn >>> 20) & 1) << 11) | (((insn >>> 21) & 0x3ff) << 1);
        const target = (pc + signExtend(imm, 21)) >>> 0;
        const isCall = rd === 1 || rd === 5;
        return { pc, size, kind: isCall ? 'call' : 'branch', target, nextPc, fallsThrough: isCall, memOps: 0, baseCycles: 1 };
    }
    // JALR
    if (opcode === 0x67) {
        if (rd === 0 && (rs1 === 1 || rs1 === 5)) {
            return { pc, size, kind: 'return', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
        }
        if (rd === 1 || rd === 5) {
            return { pc, size, kind: 'indirect_call', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        return { pc, size, kind: 'indirect_branch', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
    }
    // BRANCH
    if (opcode === 0x63) {
        const imm =
            (((insn >>> 31) & 1) << 12) | (((insn >>> 7) & 1) << 11) |
            (((insn >>> 25) & 0x3f) << 5) | (((insn >>> 8) & 0xf) << 1);
        const target = (pc + signExtend(imm, 13)) >>> 0;
        return { pc, size, kind: 'cond_branch', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    // LOAD / LOAD-FP
    if (opcode === 0x03 || opcode === 0x07) {
        return { pc, size, kind: 'load', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
    }
    // STORE / STORE-FP
    if (opcode === 0x23 || opcode === 0x27) {
        return { pc, size, kind: 'store', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
    }
    // AMO (A-ext)
    if (opcode === 0x2f) {
        return { pc, size, kind: 'load', nextPc, fallsThrough: true, memOps: 2, baseCycles: 2 };
    }
    // SYSTEM (MRET=0x30200073, SRET=0x10200073, URET=0x00200073; ECALL/EBREAK/WFI are trapping/halting)
    if (opcode === 0x73) {
        if (funct3 === 0 && ((insn >>> 20) === 0x302 || (insn >>> 20) === 0x102 || (insn >>> 20) === 0x002)) {
            return { pc, size, kind: 'exception_return', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
        }
        if (funct3 === 0 && (insn === 0x00000073 || insn === 0x00100073 || insn === 0x10500073)) {
            return { pc, size, kind: 'system', systemTrap: true, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        return { pc, size, kind: 'system', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    // M-extension (MUL / DIV)
    if (opcode === 0x33 && funct7 === 0x01) {
        return { pc, size, kind: 'mul_div', nextPc, fallsThrough: true, memOps: 0, baseCycles: funct3 >= 4 ? 16 : 1 };
    }
    // F-extension FP arithmetic
    if (opcode === 0x53 || opcode === 0x43 || opcode === 0x47 || opcode === 0x4b || opcode === 0x4f) {
        return { pc, size, kind: 'fpu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 2 };
    }
    // Known RV32I / bitmanip / fence / Hazard3 custom-0 ALU opcodes
    if (opcode === 0x37 || opcode === 0x17 || opcode === 0x13 || opcode === 0x33 || opcode === 0x0f || opcode === 0x0b) {
        return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    return { pc, size, kind: 'unknown', unresolved: true, nextPc, fallsThrough: true, memOps: 0, baseCycles: null };
}

/**
 * Xtensa LX106 / LX6 instruction metadata decoder (2-byte narrow + 3-byte standard).
 */
function decodeXtensaMeta(readMem, pc) {
    const b0 = readMem(pc, 1) & 0xff;
    const b1 = readMem((pc + 1) >>> 0, 1) & 0xff;
    const op0 = b0 & 0x0f;
    const isNarrow = op0 >= 8 && op0 <= 15;
    const size = isNarrow ? 2 : 3;
    const nextPc = (pc + size) >>> 0;

    if (isNarrow) {
        const hw = b0 | (b1 << 8);
        // RET.N (0xF00D) / RETW.N (0xF01D)
        if (hw === 0xf00d || hw === 0xf01d) {
            return { pc, size, kind: 'return', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
        }
        // BEQZ.N / BNEZ.N (op0=0xC, t[3:2]=0..3 -> 0x8C..0xFC)
        if (op0 === 0x0c && ((b0 >>> 4) & 0x08) !== 0) {
            const imm6 = (((b0 >>> 4) & 0x3) << 4) | ((b1 >>> 4) & 0xf);
            const target = (pc + 4 + imm6) >>> 0;
            return { pc, size, kind: 'cond_branch', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        // L32I.N (op0=0x8) / S32I.N (op0=0x9)
        if (op0 === 0x08 || op0 === 0x09) {
            return { pc, size, kind: op0 === 0x08 ? 'load' : 'store', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
        }
        // Known Xtensa narrow ALU / MOV.N / ADD.N / ADDI.N / MOVI.N / NOP.N (op0=0xA, 0xB, 0xC, 0xD)
        if (op0 === 0x0a || op0 === 0x0b || op0 === 0x0c || op0 === 0x0d) {
            return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
        return { pc, size, kind: 'unknown', unresolved: true, nextPc, fallsThrough: true, memOps: 0, baseCycles: null };
    }

    const b2 = readMem((pc + 2) >>> 0, 1) & 0xff;
    const insn = b0 | (b1 << 8) | (b2 << 16);
    // CALL0 / CALL4 / CALL8 / CALL12 (op0=5)
    if (op0 === 5) {
        const offset = signExtend(insn >>> 6, 18);
        const target = (((pc & ~3) + (offset << 2) + 4)) >>> 0;
        return { pc, size, kind: 'call', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    // J (op0=6, n=0)
    if (op0 === 6 && ((b0 >>> 4) & 3) === 0) {
        const offset = signExtend(insn >>> 6, 18);
        const target = (pc + offset + 4) >>> 0;
        return { pc, size, kind: 'branch', target, nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
    }
    // CALLX / JX / RET / RETW / RFE / RFI (op0=0)
    if (op0 === 0) {
        const op1 = (insn >>> 16) & 0x0f;
        const op2 = (insn >>> 20) & 0x0f;
        if (op1 === 0 && op2 === 0) {
            const t = (insn >>> 4) & 0x0f;
            const source = (insn >>> 8) & 0x0f;
            const r = (insn >>> 12) & 0x0f;
            if (r === 0 && (t === 8 || t === 9)) {
                return { pc, size, kind: 'return', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
            }
            if ((r === 1 && ((t === 0 && [1, 2, 3].includes(source)) ||
                            (t === 1 && [0, 1, 2, 4, 5].includes(source)))) ||
                (r === 3 && ((t === 0 && [0, 2, 4, 5].includes(source)) || t === 1))) {
                return { pc, size, kind: 'exception_return', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
            }
            if (r === 0 && t === 10) {
                return { pc, size, kind: 'indirect_branch', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
            }
            if (r === 0 && t >= 12) {
                return { pc, size, kind: 'indirect_call', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
            }
        }
    }
    // LOOP / LOOPNEZ / LOOPGTZ (op0=6, n=3, m=1, r=8/9/10 -> LBEG=nextPc, LEND=pc+imm8+4)
    if (op0 === 6 && ((b0 >>> 4) & 0x0f) === 7) {
        const r = (insn >>> 12) & 0x0f;
        if (r === 8 || r === 9 || r === 10) {
            const imm8 = (insn >>> 16) & 0xff;
            const target = (pc + imm8 + 4) >>> 0;
            const flags = INSN_FLAG.FALLS_THROUGH | INSN_FLAG.HAS_TARGET | INSN_FLAG.HW_LOOP | (r !== 8 ? INSN_FLAG.CONDITIONAL : 0);
            return { pc, size, kind: 'alu', hwLoop: true, flags, target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
        }
    }
    // SI zero-comparisons use a signed 12-bit displacement. Other SI
    // comparisons and B-format branches use a signed 8-bit displacement.
    const n = (b0 >>> 4) & 3, m = b0 >>> 6, r = (insn >>> 12) & 15;
    if (op0 === 6 && n === 3 && m === 0) {
        return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 }; // ENTRY
    }
    if (op0 === 7 || (op0 === 6 && (n === 1 || n === 2 || (n === 3 && (m >= 2 || r <= 1))))) {
        const imm = op0 === 6 && n === 1 ? signExtend((insn >>> 12) & 0xfff, 12) : signExtend(b2, 8);
        const target = (pc + imm + 4) >>> 0;
        return { pc, size, kind: 'cond_branch', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    // Loads / Stores (op0=2)
    if (op0 === 2) {
        const r = (insn >>> 12) & 0x0f;
        const isStore = r === 4 || r === 5 || r === 6;
        return { pc, size, kind: isStore ? 'store' : 'load', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
    }
    // Known Xtensa 24-bit ALU/system op0 encodings (0=QRST, 1=L32R, 3=LSCI, 4=MAC16)
    if (op0 === 0 || op0 === 1 || op0 === 3 || op0 === 4) {
        return { pc, size, kind: op0 === 1 ? 'load' : 'alu', nextPc, fallsThrough: true, memOps: op0 === 1 ? 1 : 0, baseCycles: 1 };
    }
    return { pc, size, kind: 'unknown', unresolved: true, nextPc, fallsThrough: true, memOps: 0, baseCycles: null };
}

const ARCH_DECODERS = new Map([
    ['cortex-m', decodeThumbMeta],
    ['arm', decodeThumbMeta],
    ['riscv32', decodeRiscv32Meta],
    ['riscv', decodeRiscv32Meta],
    ['xtensa', decodeXtensaMeta],
]);

function registerArchDecoder(archId, decoder) {
    if (typeof archId !== 'string' || typeof decoder !== 'function') {
        throw new TypeError('registerArchDecoder requires (archId: string, decoder: Function)');
    }
    ARCH_DECODERS.set(archId, decoder);
}

function getArchDecoder(archId) {
    const dec = ARCH_DECODERS.get(archId);
    if (!dec) throw new Error(`Unknown architecture decoder "${archId}". Registered: ${[...ARCH_DECODERS.keys()].join(', ')}`);
    return dec;
}

/**
 * Create a static instruction metadata decoder backed directly by a C CPU backend
 * via `EmuMachine.decodeMeta(core, addr)`.
 */
function createMachineDecoder(machine, core = 0) {
    return function decodeFromMachine(pc) {
        let m;
        try {
            m = machine.decodeMeta(core, pc);
        } catch {
            return {
                pc: Number(pc),
                size: 0,
                kind: 'unknown',
                unresolved: true,
                flags: 0,
                target: 0,
                nextPc: Number(pc),
                fallsThrough: false,
                memOps: 0,
                baseCycles: null,
            };
        }
        const kind = Object.prototype.hasOwnProperty.call(INSN_CLASS_NAMES, m.kind) ? INSN_CLASS_NAMES[m.kind] : null;
        if (!kind || !Number.isFinite(m.baseCycles) || m.baseCycles <= 0 || !m.length) {
            return {
                pc: Number(m.address ?? pc),
                size: m.length || 0,
                kind: 'unknown',
                unresolved: true,
                flags: m.flags || 0,
                target: Number(m.target || 0),
                nextPc: Number(m.nextAddress || pc),
                fallsThrough: false,
                memOps: 0,
                baseCycles: null,
            };
        }
        return {
            pc: Number(m.address),
            size: m.length,
            kind,
            flags: m.flags,
            hwLoop: Boolean(m.flags & INSN_FLAG.HW_LOOP),
            systemTrap: Boolean(m.systemTrap),
            target: Number(m.target),
            nextPc: Number(m.nextAddress),
            fallsThrough: Boolean(m.flags & INSN_FLAG.FALLS_THROUGH),
            memOps: m.memOps,
            baseCycles: m.baseCycles,
        };
    };
}

/* ── Generic Static CFG, Dominators, Natural Loops & Call Graph ────────── */

function findContainingRange(addr, range) {
    if (!range) return null;
    if (Array.isArray(range.ranges) && range.ranges.length > 0) {
        for (const r of range.ranges) {
            if (addr >= r.start && addr < r.end) return r;
        }
        return null;
    }
    return (addr >= range.start && addr < range.end) ? range : null;
}

function resolveFunctionBounds(symbols, entryPc, range) {
    const activeRange = findContainingRange(entryPc, range) || range;
    if (!Array.isArray(symbols) || symbols.length === 0) return activeRange;
    for (let i = 0; i < symbols.length; i++) {
        const sym = symbols[i];
        if (sym.addr <= entryPc && sym.size > 0 && entryPc < sym.addr + sym.size) {
            return { start: Math.max(activeRange.start, sym.addr), end: Math.min(activeRange.end, sym.addr + sym.size) };
        }
        if (sym.addr === entryPc && sym.size === 0) {
            const next = symbols[i + 1];
            const end = next && next.addr > entryPc ? Math.min(activeRange.end, next.addr) : activeRange.end;
            return { start: entryPc, end };
        }
    }
    return activeRange;
}

function resolveSymbol(symbols, addr) {
    if (!Array.isArray(symbols)) return `sub_0x${addr.toString(16)}`;
    let best = null;
    for (const sym of symbols) {
        if (sym.addr === addr) return sym.name;
        if (sym.addr <= addr && sym.size > 0 && addr < sym.addr + sym.size) best = sym;
    }
    if (best) return `${best.name}+0x${(addr - best.addr).toString(16)}`;
    return `sub_0x${addr.toString(16)}`;
}

function computeDominators(entryPc, blocks) {
    const nodes = [...blocks.keys()];
    const preds = new Map(nodes.map(n => [n, []]));
    for (const [u, blk] of blocks.entries()) {
        for (const edge of blk.rawEdges) {
            if (preds.has(edge.target)) preds.get(edge.target).push(u);
        }
    }
    const all = new Set(nodes);
    const dom = new Map();
    for (const n of nodes) dom.set(n, n === entryPc ? new Set([entryPc]) : new Set(all));

    let changed = true;
    while (changed) {
        changed = false;
        for (const n of nodes) {
            if (n === entryPc) continue;
            const ps = preds.get(n);
            if (ps.length === 0) continue;
            const inter = new Set(dom.get(ps[0]));
            for (let i = 1; i < ps.length; i++) {
                const d = dom.get(ps[i]);
                for (const x of [...inter]) {
                    if (!d.has(x)) inter.delete(x);
                }
            }
            inter.add(n);
            const cur = dom.get(n);
            if (inter.size !== cur.size) {
                dom.set(n, inter);
                changed = true;
            }
        }
    }
    return { dom, preds };
}

function collectNaturalLoopBody(header, backNode, preds) {
    const body = new Set([header]);
    if (backNode === header) return body;
    const stack = [backNode];
    body.add(backNode);
    while (stack.length > 0) {
        const cur = stack.pop();
        for (const p of preds.get(cur) || []) {
            if (!body.has(p)) {
                body.add(p);
                stack.push(p);
            }
        }
    }
    return body;
}

function resolveAnnotatedIndirectTargets(indirectTargets, srcPc, range, symbols, dynamicEdges) {
    if (!indirectTargets) return null;
    const hex = '0x' + srcPc.toString(16);
    let list = indirectTargets[hex] !== undefined ? indirectTargets[hex] : indirectTargets[srcPc];
    if (list == null) {
        const symName = resolveSymbol(symbols, srcPc);
        const baseSym = symName ? symName.split('+')[0] : null;
        if (baseSym && !baseSym.startsWith('sub_0x')) {
            if (indirectTargets[baseSym] !== undefined) list = indirectTargets[baseSym];
            else if (indirectTargets['symbol:' + baseSym] !== undefined) list = indirectTargets['symbol:' + baseSym];
        }
    }
    if (list == null && indirectTargets['*'] !== undefined) {
        list = indirectTargets['*'];
    }
    if (list == null) return null;
    if (!Array.isArray(list) || list.length === 0) {
        return { invalid: true, detail: `Annotated indirectTargets["${hex}"] must be a non-empty array` };
    }
    const targets = [];
    let boundedCycles = null;
    for (const t of list) {
        if (typeof t === 'string' && /^bounded:\d+$/i.test(t)) {
            const c = Number.parseInt(t.slice(8), 10);
            if (!Number.isSafeInteger(c) || c < 1) {
                return { invalid: true, detail: `Annotated bounded indirect target "${t}" at ${hex} must be >= 1 cycle` };
            }
            boundedCycles = boundedCycles == null ? c : Math.max(boundedCycles, c);
            continue;
        }
        if (t && typeof t === 'object' && typeof t.boundedCycles === 'number') {
            const c = t.boundedCycles;
            if (!Number.isSafeInteger(c) || c < 1) {
                return { invalid: true, detail: `Annotated boundedCycles (${c}) at ${hex} must be >= 1` };
            }
            boundedCycles = boundedCycles == null ? c : Math.max(boundedCycles, c);
            continue;
        }
        let addr = null;
        if (typeof t === 'number' && Number.isInteger(t) && t >= 0) addr = t >>> 0;
        else if (typeof t === 'string' && /^0x[0-9a-f]+$/i.test(t)) addr = Number.parseInt(t, 16) >>> 0;
        else if (typeof t === 'string' && Array.isArray(symbols)) {
            const sym = symbols.find(s => s.name === t);
            if (sym) addr = sym.addr;
        }
        if (addr == null || !findContainingRange(addr, range)) {
            return { invalid: true, detail: `Annotated indirect target "${t}" at ${hex} is unresolvable or outside analyzed code range` };
        }
        targets.push(addr);
    }
    if (boundedCycles == null) {
        for (const edge of dynamicEdges || []) {
            if (edge.srcPcNum === srcPc && !targets.includes(edge.dstPcNum)) {
                return {
                    invalid: true,
                    contradicted: true,
                    detail: `Observed indirect target 0x${edge.dstPcNum.toString(16)} at ${hex} contradicts annotated indirectTargets`,
                };
            }
        }
    }
    return { invalid: false, targets, boundedCycles };
}

/**
 * Architecture-independent static CFG builder.
 * `decodeInsn(pc)` returns common metadata `{ pc, size, kind, target, nextPc, fallsThrough, memOps, baseCycles }`.
 */
function buildStaticCfg(decodeInsn, entryPc, range, dynamicEdges, timing, symbols = [], maxInsns = 2048, indirectTargets = null) {
    const funcRange = resolveFunctionBounds(symbols, entryPc, range);
    const insns = new Map();
    const leaders = new Set([entryPc]);
    const worklist = [entryPc];
    const unknownInsns = [];
    const invalidIndirectBranches = [];
    const hwLoopLatches = new Map(); /* LEND -> Set<LBEG> for Xtensa LOOP/LOOPNEZ/LOOPGTZ */
    let truncated = false;
    const inFunc = (addr) => addr >= funcRange.start && addr < funcRange.end;
    const inCode = (addr) => findContainingRange(addr, range) != null;
    // An undecoded fall-through inside the function already has a truncation
    // or decode error. Treating it as a tail call restarts the instruction budget.
    const crossesBoundary = addr => !inFunc(addr) && inCode(addr);

    while (worklist.length > 0) {
        if (insns.size >= maxInsns) {
            truncated = true;
            break;
        }
        let pc = worklist.pop();
        while (inFunc(pc) && !insns.has(pc)) {
            if (insns.size >= maxInsns) {
                truncated = true;
                break;
            }
            const meta = decodeInsn(pc);
            if (!meta || !meta.size) {
                unknownInsns.push({ pc, kind: 'decoder-failure' });
                break;
            }
            const cost = evaluateInsnTiming(meta, timing);
            const inst = {
                ...meta,
                cycles: cost.cycles,
                takenExtra: cost.takenExtra,
                unresolved: Boolean(meta.unresolved || cost.unresolved),
                unresolvedKind: cost.unresolvedKind || (meta.kind === 'unknown' ? 'unknown-instruction' : null),
            };
            insns.set(pc, inst);
            if (inst.kind === 'unknown' || inst.unresolved) {
                unknownInsns.push({ pc, kind: inst.unresolvedKind || 'unknown-instruction' });
            }
            if (inst.hwLoop || (inst.flags & INSN_FLAG.HW_LOOP)) {
                if (inst.target > inst.nextPc) {
                    if (!hwLoopLatches.has(inst.target)) hwLoopLatches.set(inst.target, new Set());
                    hwLoopLatches.get(inst.target).add(inst.nextPc);
                    if (inFunc(inst.nextPc)) {
                        leaders.add(inst.nextPc);
                        worklist.push(inst.nextPc);
                    }
                    if (inFunc(inst.target)) {
                        leaders.add(inst.target);
                        worklist.push(inst.target);
                    }
                    break;
                } else {
                    /* Direct WSR/XSR modification of LBEG/LEND/LCOUNT: dynamic loop bounds cannot be reconstructed statically */
                    unknownInsns.push({ pc, kind: 'dynamic-hw-loop-register' });
                }
            }
            if (inst.kind === 'branch') {
                if (inFunc(inst.target)) {
                    leaders.add(inst.target);
                    worklist.push(inst.target);
                }
                break;
            }
            if (inst.kind === 'cond_branch') {
                if (inFunc(inst.target)) {
                    leaders.add(inst.target);
                    worklist.push(inst.target);
                }
                if (inFunc(inst.nextPc)) {
                    leaders.add(inst.nextPc);
                    worklist.push(inst.nextPc);
                }
                break;
            }
            if (inst.kind === 'return' || inst.kind === 'exception_return') break;
            if (inst.kind === 'table_branch') {
                for (const dst of inst.tableTargets || []) {
                    if (inFunc(dst)) {
                        leaders.add(dst);
                        worklist.push(dst);
                    }
                }
                break;
            }
            if (inst.kind === 'indirect_branch') {
                const annotated = resolveAnnotatedIndirectTargets(indirectTargets, pc, range, symbols, dynamicEdges);
                if (annotated) {
                    if (annotated.invalid) {
                        invalidIndirectBranches.push({ pc, contradicted: Boolean(annotated.contradicted), detail: annotated.detail });
                    } else {
                        for (const dst of annotated.targets) {
                            if (inFunc(dst)) {
                                leaders.add(dst);
                                worklist.push(dst);
                            }
                        }
                    }
                } else {
                    for (const edge of dynamicEdges) {
                        if (edge.srcPcNum === pc && inFunc(edge.dstPcNum)) {
                            leaders.add(edge.dstPcNum);
                            worklist.push(edge.dstPcNum);
                        }
                    }
                }
                break;
            }
            if (!inst.fallsThrough) break;
            pc = inst.nextPc;
        }
    }

    const sortedLeaders = [...leaders].filter(addr => insns.has(addr)).sort((a, b) => a - b);
    const blocks = new Map();
    for (const start of sortedLeaders) {
        let pc = start;
        let cycles = 0;
        const calls = [];
        const callSites = [];
        const insnPcs = [];
        const callTargetByPc = new Map();
        const indirectCalls = [];
        const indirectBranches = [];
        const dynamicOnlyIndirectBranches = [];
        const tailCalls = [];
        const blockUnknownInsns = [];
        let lastInst = null;
        while (insns.has(pc)) {
            if (pc !== start && leaders.has(pc)) break;
            const inst = insns.get(pc);
            insnPcs.push(pc);
            if (inst.kind === 'unknown' || inst.unresolved) {
                blockUnknownInsns.push(pc);
            }
            cycles += inst.cycles;
            if (inst.kind === 'call') {
                calls.push(inst.target);
                callSites.push({ pc, target: inst.target, extra: 0 });
                callTargetByPc.set(pc, inst.target);
            }
            if (inst.kind === 'indirect_call') indirectCalls.push(pc);
            lastInst = inst;
            if (
                inst.kind === 'branch' ||
                inst.kind === 'cond_branch' ||
                inst.kind === 'return' ||
                inst.kind === 'exception_return' ||
                inst.kind === 'table_branch' ||
                inst.kind === 'indirect_branch' ||
                inst.hwLoop ||
                (inst.flags & INSN_FLAG.HW_LOOP)
            ) break;
            pc = inst.nextPc;
        }
        const rawEdges = [];
        const outOfRangeTargets = [];
        if (lastInst) {
            if (lastInst.hwLoop || (lastInst.flags & INSN_FLAG.HW_LOOP)) {
                if (insns.has(lastInst.nextPc)) {
                    rawEdges.push({ branchPc: lastInst.pc, target: lastInst.nextPc, extra: 0 });
                } else if (crossesBoundary(lastInst.nextPc)) {
                    calls.push(lastInst.nextPc);
                    tailCalls.push(lastInst.nextPc);
                    callSites.push({ target: lastInst.nextPc, extra: 0 });
                } else if (!inCode(lastInst.nextPc)) {
                    outOfRangeTargets.push({ srcPc: lastInst.pc, target: lastInst.nextPc, kind: 'out-of-range-fallthrough' });
                }
                if ((lastInst.flags & INSN_FLAG.CONDITIONAL) && lastInst.target > lastInst.nextPc) {
                    if (insns.has(lastInst.target)) {
                        rawEdges.push({ branchPc: lastInst.pc, target: lastInst.target, extra: 0 });
                    } else if (!inFunc(lastInst.target) && inCode(lastInst.target)) {
                        calls.push(lastInst.target);
                        tailCalls.push(lastInst.target);
                        callSites.push({ target: lastInst.target, extra: 0 });
                    } else if (!inCode(lastInst.target)) {
                        outOfRangeTargets.push({ srcPc: lastInst.pc, target: lastInst.target, kind: 'out-of-range-branch' });
                    }
                }
            } else if (lastInst.kind === 'branch') {
                if (insns.has(lastInst.target)) {
                    rawEdges.push({ branchPc: lastInst.pc, target: lastInst.target, extra: 0 });
                } else if (!inFunc(lastInst.target) && inCode(lastInst.target)) {
                    calls.push(lastInst.target);
                    tailCalls.push(lastInst.target);
                    callSites.push({ pc: lastInst.pc, target: lastInst.target, extra: 0 });
                    callTargetByPc.set(lastInst.pc, lastInst.target);
                } else if (!inCode(lastInst.target)) {
                    outOfRangeTargets.push({ srcPc: lastInst.pc, target: lastInst.target, kind: 'out-of-range-branch' });
                }
            } else if (lastInst.kind === 'cond_branch') {
                if (insns.has(lastInst.target)) {
                    rawEdges.push({ branchPc: lastInst.pc, target: lastInst.target, extra: lastInst.takenExtra });
                } else if (!inFunc(lastInst.target) && inCode(lastInst.target)) {
                    calls.push(lastInst.target);
                    tailCalls.push(lastInst.target);
                    callSites.push({ target: lastInst.target, extra: lastInst.takenExtra });
                } else if (!inCode(lastInst.target)) {
                    outOfRangeTargets.push({ srcPc: lastInst.pc, target: lastInst.target, kind: 'out-of-range-branch' });
                }
                if (insns.has(lastInst.nextPc)) {
                    rawEdges.push({ branchPc: lastInst.pc, target: lastInst.nextPc, extra: 0 });
                } else if (crossesBoundary(lastInst.nextPc)) {
                    calls.push(lastInst.nextPc);
                    tailCalls.push(lastInst.nextPc);
                    callSites.push({ target: lastInst.nextPc, extra: 0 });
                } else if (!inCode(lastInst.nextPc)) {
                    outOfRangeTargets.push({ srcPc: lastInst.pc, target: lastInst.nextPc, kind: 'out-of-range-fallthrough' });
                }
                /* Implicit Xtensa hardware-loop back-edge when a conditional branch ends at LEND */
                if (hwLoopLatches.has(lastInst.nextPc)) {
                    for (const lbeg of hwLoopLatches.get(lastInst.nextPc)) {
                        if (lbeg <= lastInst.pc && insns.has(lbeg)) {
                            rawEdges.push({ branchPc: lastInst.pc, target: lbeg, extra: 0 });
                        }
                    }
                }
            } else if (lastInst.kind === 'table_branch') {
                for (const dst of lastInst.tableTargets || []) {
                    if (insns.has(dst)) rawEdges.push({ branchPc: lastInst.pc, target: dst, extra: 0 });
                    else if (!inFunc(dst) && inCode(dst)) {
                        calls.push(dst);
                        tailCalls.push(dst);
                        callSites.push({ target: dst, extra: 0 });
                    } else if (!inCode(dst)) {
                        outOfRangeTargets.push({ srcPc: lastInst.pc, target: dst, kind: 'out-of-range-table-branch' });
                    }
                }
            } else if (lastInst.kind === 'indirect_branch') {
                const annotated = resolveAnnotatedIndirectTargets(indirectTargets, lastInst.pc, range, symbols, dynamicEdges);
                if (annotated) {
                    if (!annotated.invalid) {
                        if (annotated.boundedCycles != null) {
                            cycles = safeAdd(cycles, annotated.boundedCycles);
                        }
                        for (const dst of annotated.targets) {
                            if (insns.has(dst)) rawEdges.push({ branchPc: lastInst.pc, target: dst, extra: 0 });
                            else if (!inFunc(dst) && inCode(dst)) {
                                calls.push(dst);
                                tailCalls.push(dst);
                                callSites.push({ target: dst, extra: 0 });
                            } else if (!inCode(dst)) {
                                outOfRangeTargets.push({ srcPc: lastInst.pc, target: dst, kind: 'out-of-range-indirect-branch' });
                            }
                        }
                    }
                } else {
                    let matched = 0;
                    for (const edge of dynamicEdges) {
                        if (edge.srcPcNum === lastInst.pc) {
                            matched++;
                            if (insns.has(edge.dstPcNum)) rawEdges.push({ branchPc: lastInst.pc, target: edge.dstPcNum, extra: 0 });
                            else if (!inFunc(edge.dstPcNum) && inCode(edge.dstPcNum)) {
                                calls.push(edge.dstPcNum);
                                tailCalls.push(edge.dstPcNum);
                                callSites.push({ target: edge.dstPcNum, extra: 0 });
                            } else if (!inCode(edge.dstPcNum)) {
                                outOfRangeTargets.push({ srcPc: lastInst.pc, target: edge.dstPcNum, kind: 'out-of-range-indirect-branch' });
                            }
                        }
                    }
                    if (matched === 0) indirectBranches.push(lastInst.pc);
                    else dynamicOnlyIndirectBranches.push(lastInst.pc);
                }
            } else if (lastInst.fallsThrough) {
                if (insns.has(lastInst.nextPc)) {
                    rawEdges.push({ branchPc: lastInst.pc, target: lastInst.nextPc, extra: 0 });
                } else if (crossesBoundary(lastInst.nextPc)) {
                    // Cross-function fall-through across symbol boundary (WCET-30)
                    calls.push(lastInst.nextPc);
                    tailCalls.push(lastInst.nextPc);
                    callSites.push({ target: lastInst.nextPc, extra: 0 });
                } else if (!inCode(lastInst.nextPc)) {
                    outOfRangeTargets.push({ srcPc: lastInst.pc, target: lastInst.nextPc, kind: 'out-of-range-fallthrough' });
                }
                // Reconstruct implicit Xtensa hardware loop back-edges (LEND -> LBEG)
                if (hwLoopLatches.has(lastInst.nextPc)) {
                    for (const lbeg of hwLoopLatches.get(lastInst.nextPc)) {
                        if (lbeg <= lastInst.pc && insns.has(lbeg)) {
                            rawEdges.push({ branchPc: lastInst.pc, target: lbeg, extra: 0 });
                        }
                    }
                }
            }
        }
        blocks.set(start, {
            start, cycles, calls, callSites, insnPcs, callTargetByPc, indirectCalls, indirectBranches, dynamicOnlyIndirectBranches,
            outOfRangeTargets, tailCalls, unknownInsns: blockUnknownInsns, rawEdges, succs: [], backEdges: [],
        });
    }

    const { dom, preds } = computeDominators(entryPc, blocks);
    const loopsByHeader = new Map();
    for (const [start, blk] of blocks.entries()) {
        const domSet = dom.get(start) || new Set();
        for (const edge of blk.rawEdges) {
            if (domSet.has(edge.target)) {
                const be = {
                    branchPc: edge.branchPc,
                    targetPc: edge.target,
                    backNode: start,
                    extra: edge.extra,
                    body: collectNaturalLoopBody(edge.target, start, preds),
                };
                blk.backEdges.push(be);
                if (!loopsByHeader.has(edge.target)) loopsByHeader.set(edge.target, []);
                loopsByHeader.get(edge.target).push(be);
            } else {
                blk.succs.push({ branchPc: edge.branchPc, target: edge.target, extra: edge.extra });
            }
        }
    }
    return { entryPc, blocks, loopsByHeader, insnCount: insns.size, funcRange, truncated, maxInsns, unknownInsns, invalidIndirectBranches };
}

/**
 * Build a static + dynamically-augmented call graph across analyzed functions,
 * identifying direct calls, indirect calls, tail-calls, unresolved indirect sites,
 * and recursive cycles.
 */
function buildCallGraph(entryPcs, cfgByEntry, dynamicEdges, range, symbols = []) {
    const nodes = new Map();
    const edges = [];
    const unresolvedIndirectCalls = [];
    const ensureNode = (pc) => {
        if (!nodes.has(pc)) {
            nodes.set(pc, { entryPc: '0x' + pc.toString(16), entryPcNum: pc, name: resolveSymbol(symbols, pc), callees: new Set() });
        }
        return nodes.get(pc);
    };

    for (const entryPc of entryPcs) {
        const cfg = cfgByEntry.get(entryPc);
        if (!cfg) continue;
        const caller = ensureNode(entryPc);
        for (const blk of cfg.blocks.values()) {
            for (const callee of blk.calls) {
                if (findContainingRange(callee, range)) {
                    ensureNode(callee);
                    caller.callees.add(callee);
                    edges.push({
                        callerPc: '0x' + entryPc.toString(16),
                        calleePc: '0x' + callee.toString(16),
                        kind: blk.tailCalls.includes(callee) ? 'tail' : 'direct',
                    });
                }
            }
            for (const srcPc of blk.indirectCalls) {
                let found = 0;
                for (const edge of dynamicEdges) {
                    if (edge.srcPcNum === srcPc && findContainingRange(edge.dstPcNum, range)) {
                        found++;
                        ensureNode(edge.dstPcNum);
                        caller.callees.add(edge.dstPcNum);
                        edges.push({
                            callerPc: '0x' + entryPc.toString(16),
                            calleePc: '0x' + edge.dstPcNum.toString(16),
                            kind: 'indirect-dynamic',
                            sitePc: '0x' + srcPc.toString(16),
                        });
                    }
                }
                if (found === 0) {
                    unresolvedIndirectCalls.push({
                        callerPc: '0x' + entryPc.toString(16),
                        sitePc: '0x' + srcPc.toString(16),
                    });
                }
            }
        }
    }

    // Cycle / recursion detection via DFS coloring
    const color = new Map(); // 0=unvisited, 1=visiting, 2=done
    const recursiveFunctions = new Set();
    function dfs(u) {
        color.set(u, 1);
        const node = nodes.get(u);
        if (node) {
            for (const v of node.callees) {
                const c = color.get(v) || 0;
                if (c === 1) {
                    recursiveFunctions.add(u);
                    recursiveFunctions.add(v);
                } else if (c === 0) {
                    dfs(v);
                }
            }
        }
        color.set(u, 2);
    }
    for (const pc of nodes.keys()) {
        if ((color.get(pc) || 0) === 0) dfs(pc);
    }

    return {
        nodes: [...nodes.values()].map(n => ({
            entryPc: n.entryPc,
            name: n.name,
            callees: [...n.callees].map(c => '0x' + c.toString(16)),
        })),
        edges,
        recursiveFunctions: [...recursiveFunctions].map(pc => '0x' + pc.toString(16)),
        unresolvedIndirectCalls,
    };
}

/**
 * Classify a routine's WCET bound provenance explicitly.
 * Distinguishes:
 *   - 'unresolved'        : unbounded loop, unresolved indirect target, or recursion
 *   - 'conditional-bound' : resolved, but depends on annotations, safety factor, dynamic indirect edges, or probabilistic cache/contention
 *   - 'calibrated-bound'  : resolved using silicon-calibrated timing with deterministic bounds
 *   - 'estimated-bound'   : resolved using datasheet-estimated or user-modeled timing
 */
function classifyWcetBound({
    calibration,
    unboundedLoops = [],
    unresolvedReasons = [],
    assumptions = [],
    isConditional = false,
}) {
    if (unboundedLoops.length > 0 || unresolvedReasons.length > 0) {
        return 'unresolved';
    }
    if (isConditional) {
        return 'conditional-bound';
    }
    if (calibration === 'silicon-calibrated') {
        return 'calibrated-bound';
    }
    return 'estimated-bound';
}

function solveHybridFunctionWcet(decodeInsn, entryPc, ctx, callStack = new Set(), callDepth = new Map(), entryArgs = null) {
    const activeExc = ctx.activeExc || 0;
    const hexEntry = '0x' + entryPc.toString(16);
    const curDepth = callDepth.get(entryPc) || 0;
    const maxRecDepth = ctx.recursionBounds
        ? (ctx.recursionBounds[hexEntry] ?? ctx.recursionBounds[resolveSymbol(ctx.symbols, entryPc)] ?? null)
        : null;
    if (maxRecDepth != null && (typeof maxRecDepth !== 'number' || !Number.isInteger(maxRecDepth) || maxRecDepth < 1 || maxRecDepth > Number.MAX_SAFE_INTEGER)) {
        return {
            wcetCycles: Infinity,
            unboundedLoops: [],
            unresolvedReasons: [{ kind: 'invalid-recursion-bound', pc: hexEntry, detail: `Annotated recursion bound (${maxRecDepth}) at ${hexEntry} must be a positive safe integer` }],
            assumptions: [],
            isConditional: false,
            blocksAnalyzed: 0,
        };
    }
    const isTopLevel = callStack.size === 0;
    const argKey = entryArgs ? absInt.stateContextKey(entryArgs) : '';
    const cacheKey = argKey ? `${entryPc}:${activeExc}:${argKey}` : `${entryPc}:${activeExc}`;
    if (isTopLevel && ctx.cache.has(cacheKey)) return ctx.cache.get(cacheKey);
    if (callStack.has(entryPc)) {
        if (maxRecDepth != null && curDepth < maxRecDepth) {
            /* Bounded recursion: unroll up to annotated maxRecDepth */
        } else if (maxRecDepth != null && curDepth >= maxRecDepth) {
            return {
                wcetCycles: 0,
                unboundedLoops: [],
                unresolvedReasons: [],
                assumptions: [`recursion-bound:annotated(${hexEntry}=${maxRecDepth})`],
                isConditional: true,
                blocksAnalyzed: 0,
            };
        } else {
            return {
                wcetCycles: Infinity,
                unboundedLoops: [],
                unresolvedReasons: [{ kind: 'recursion', pc: hexEntry, detail: 'Unbounded recursive call cycle detected; provide recursionBounds annotation for a finite bound' }],
                assumptions: [],
                isConditional: false,
                blocksAnalyzed: 0,
            };
        }
    }

    callStack.add(entryPc);
    callDepth.set(entryPc, curDepth + 1);
    const maxInsns = ctx.maxInsns ?? 2048;
    const cfg = buildStaticCfg(decodeInsn, entryPc, ctx.range, ctx.dynamicEdges, ctx.timing, ctx.symbols, maxInsns, ctx.indirectTargets || null);
    if (ctx.cfgByEntry) ctx.cfgByEntry.set(entryPc, cfg);
    const isSharedDispatcher = activeExc > 0 && ctx.calleeIsrs && (ctx.calleeIsrs.get(entryPc)?.size || 0) >= 2;
    const memo = new Map();
    const bestNextBlock = new Map();
    const visiting = new Set();
    const unboundedLoops = [];
    const unresolvedReasons = [];
    const assumptions = new Set();
    let isConditional = false;

    // Context-sensitive forward abstract interpretation over the function CFG
    // (ARM Thumb-only: interval + constant propagation + infeasible-branch pruning).
    // Uses monotone widening to guarantee sound post-fixpoint convergence; if the
    // safety step budget is ever exceeded, fails closed by discarding all pruned
    // edges and call-site argument specializations for this function.
    const absCallArgs = new Map();    // blockAddr -> Map<callSitePc, argRegs>
    const absPrunedEdges = new Map(); // blockAddr -> Set<targetPc>
    const absLoopBounds = new Map();  // `${branchPc}:${targetPc}` -> { bound, reason }
    const absPrunedCount = { count: 0 };
    const absArchOk = !ctx.arch || ctx.arch === 'arm';
    if (absArchOk && ctx.absInt && typeof ctx.absInt.read16 === 'function' && cfg.blocks.has(entryPc)) {
        if (ctx.absInt.constMemory && ctx.absInt.constMemory.size > 0) {
            assumptions.add(`absint:explicit-const-memory(${ctx.absInt.constMemory.size})`);
        }
        const inStates = new Map();
        const preLoopStates = new Map();
        const visits = new Map();
        const worklist = [entryPc];
        const initEntrySt = absInt.createInitialState(entryArgs);
        inStates.set(entryPc, initEntrySt);
        if (cfg.loopsByHeader && cfg.loopsByHeader.has(entryPc)) {
            preLoopStates.set(entryPc, absInt.cloneState(initEntrySt));
        }

        const maxSteps = Math.max(64, cfg.blocks.size * 32);
        let steps = 0;
        let converged = true;

        while (worklist.length > 0) {
            if (++steps > maxSteps) {
                converged = false;
                break;
            }
            const bAddr = worklist.shift();
            const vCount = (visits.get(bAddr) || 0) + 1;
            visits.set(bAddr, vCount);
            const blk = cfg.blocks.get(bAddr);
            if (!blk) continue;
            const curSt = inStates.get(bAddr);
            const res = absInt.analyzeBlockAbstract(blk, ctx.absInt.read16, curSt, ctx.absInt);
            absCallArgs.set(bAddr, res.callArgsByCallSite);
            absPrunedEdges.set(bAddr, res.prunedTargets);

            const allSuccs = [...blk.succs, ...blk.backEdges.map(be => ({ target: be.targetPc }))];
            for (const s of allSuccs) {
                if (res.prunedTargets.has(s.target)) continue;
                const edgeSt = res.edgeStates.get(s.target) || res.outState;
                const tgtBes = cfg.loopsByHeader ? cfg.loopsByHeader.get(s.target) : null;
                if (tgtBes && tgtBes.length > 0 && !tgtBes.some(be => be.body && be.body.has(bAddr))) {
                    const prevPre = preLoopStates.get(s.target);
                    preLoopStates.set(s.target, prevPre ? absInt.joinState(prevPre, edgeSt, false) : absInt.cloneState(edgeSt));
                }
                if (!inStates.has(s.target)) {
                    inStates.set(s.target, absInt.cloneState(edgeSt));
                    worklist.push(s.target);
                } else {
                    const prev = inStates.get(s.target);
                    const succVisits = visits.get(s.target) || 0;
                    const isLoopHdr = Boolean(tgtBes && tgtBes.length > 0);
                    const useWiden = succVisits >= (isLoopHdr ? 2 : 3);
                    const joined = absInt.joinState(prev, edgeSt, useWiden);
                    if (absInt.stateChanged(prev, joined)) {
                        inStates.set(s.target, joined);
                        worklist.push(s.target);
                    }
                }
            }
        }

        if (!converged) {
            // Fail-closed: never retain a partial/unconverged abstract fixpoint
            absCallArgs.clear();
            absPrunedEdges.clear();
            assumptions.add(`absint:fixpoint-fallback-top(${hexEntry})`);
        } else {
            const inferred = absInt.inferLoopBounds(cfg, ctx.absInt.read16, preLoopStates);
            for (const [k, v] of inferred.entries()) absLoopBounds.set(k, v);
        }
    }

    if (ctx.timing.calibration) assumptions.add(`timing-model:${ctx.timing.calibration}`);
    const hasIcache = (ctx.timing.icacheMissPenalty != null ? ctx.timing.icacheMissPenalty : (ctx.timing.cacheMissPenalty || 0)) > 0;
    const hasDcache = (ctx.timing.dcacheMissPenalty || 0) > 0;
    if (hasIcache || hasDcache) {
        if (ctx.timing.cacheMode === 'probabilistic') {
            assumptions.add('cache:probabilistic-miss-rate');
            unresolvedReasons.push({
                kind: 'probabilistic-cache-model',
                pc: hexEntry,
                detail: 'Probabilistic cache miss rate does not establish a conservative worst-case upper bound',
            });
            isConditional = true;
        } else {
            assumptions.add('cache:worst-case-always-miss');
        }
    }
    if ((ctx.timing.dmaContentionPerMemAccess || 0) > 0 || (ctx.timing.dmaBandwidthFraction || 0) > 0 || (ctx.timing.dmaBurstPenalty || 0) > 0) {
        assumptions.add('contention:dma-modeled');
        isConditional = true;
    }
    if ((ctx.timing.multicoreContentionPerMemAccess || 0) > 0 || ((ctx.timing.activeCores || 1) > 1 && (ctx.timing.sharedBusContentionPenalty || 0) > 0)) {
        assumptions.add('contention:multicore-modeled');
        isConditional = true;
    }
    if (cfg.truncated) {
        unresolvedReasons.push({
            kind: 'cfg-truncated',
            pc: hexEntry,
            detail: `Static CFG traversal reached instruction limit (${cfg.maxInsns}); analysis is incomplete`,
        });
    }
    for (const unk of cfg.unknownInsns || []) {
        const unkPc = typeof unk === 'number' ? unk : unk.pc;
        const unkKind = (typeof unk === 'object' && unk.kind) ? unk.kind : 'unknown-instruction';
        unresolvedReasons.push({
            kind: unkKind,
            pc: '0x' + unkPc.toString(16),
            detail: unkKind === 'unverified-fpu-timing'
                ? 'Floating-point instruction timing is unverified; provide explicit timingModel.fpuCycles'
                : unkKind === 'unbounded-system-instruction'
                    ? 'System trap/sleep instruction (SVC/WFI/ECALL/EBREAK) has no conservative static bound'
                    : 'Unrecognized instruction encoding; conservative cost cannot be assumed',
        });
    }

    const timingErrors = validateTimingModel(ctx.timing);
    for (const te of timingErrors) unresolvedReasons.push(te);
    for (const invIb of cfg.invalidIndirectBranches || []) {
        unresolvedReasons.push({
            kind: invIb.contradicted ? 'annotation-contradicted' : 'invalid-indirect-target',
            pc: '0x' + invIb.pc.toString(16),
            detail: invIb.detail,
        });
    }
    const unsafeAssumptions = new Set();
    if (ctx.trustObservedLoopBounds) unsafeAssumptions.add('unsafe-opt-in:trustObservedLoopBounds');
    if (ctx.trustDynamicIndirectTargets) unsafeAssumptions.add('unsafe-opt-in:trustDynamicIndirectTargets');
    if (ctx.allowObservedIsrSpecialization) unsafeAssumptions.add('unsafe-opt-in:allowObservedIsrSpecialization');
    if (ctx.timing.allowUnboundedSystemInsns) unsafeAssumptions.add('unsafe-opt-in:allowUnboundedSystemInsns');
    if (ctx.timing.allowUnverifiedFpu) unsafeAssumptions.add('unsafe-opt-in:allowUnverifiedFpu');
    for (const ua of unsafeAssumptions) assumptions.add(ua);

    function calleeBelongsToOtherIsr(callee) {
        if (activeExc <= 0) return false;
        // Explicit user-supplied ISR callee allow-list annotation
        if (ctx.isrCallees && (ctx.isrCallees[activeExc] || ctx.isrCallees[String(activeExc)])) {
            const list = ctx.isrCallees[activeExc] || ctx.isrCallees[String(activeExc)];
            if (Array.isArray(list)) {
                const resolved = list.map(t => {
                    if (typeof t === 'number') return t >>> 0;
                    if (/^0x[0-9a-f]+$/i.test(t)) return Number.parseInt(t, 16) >>> 0;
                    const sym = Array.isArray(ctx.symbols) ? ctx.symbols.find(s => s.name === t) : null;
                    return sym ? sym.addr : null;
                }).filter(v => v != null);
                assumptions.add(`isr-callees:annotated(exc=${activeExc})`);
                isConditional = true;
                return !resolved.includes(callee);
            }
        }
        // Observed-only specialization is unsafe by default and requires explicit opt-in
        if (!ctx.allowObservedIsrSpecialization || !isSharedDispatcher) return false;
        const seenIn = ctx.calleeIsrs.get(callee);
        if (seenIn && seenIn.size > 0 && !seenIn.has(activeExc)) {
            assumptions.add(`isr-callees:observed-specialization(exc=${activeExc})`);
            isConditional = true;
            return true;
        }
        return false;
    }

    function getAnnotatedIndirectTargets(srcPc) {
        return resolveAnnotatedIndirectTargets(ctx.indirectTargets, srcPc, ctx.range, ctx.symbols, ctx.dynamicEdges);
    }

    const blockDirectCostMemo = new Map();
    const backEdgeItersMemo = new Map();

    function resolveBackEdgeIters(be) {
        const key = `${be.branchPc}:${be.targetPc}`;
        if (backEdgeItersMemo.has(key)) return backEdgeItersMemo.get(key);
        const hexBranch = '0x' + be.branchPc.toString(16);
        const hexTarget = '0x' + be.targetPc.toString(16);
        let iters = null;
        let annRaw = ctx.loopBounds[hexTarget] != null ? ctx.loopBounds[hexTarget]
            : (ctx.loopBounds[hexBranch] != null ? ctx.loopBounds[hexBranch] : null);
        if (annRaw == null) {
            const symName = resolveSymbol(ctx.symbols, be.targetPc);
            const baseSym = symName ? symName.split('+')[0] : null;
            if (baseSym && !baseSym.startsWith('sub_0x')) {
                if (ctx.loopBounds[baseSym] != null) annRaw = ctx.loopBounds[baseSym];
                else if (ctx.loopBounds['symbol:' + baseSym] != null) annRaw = ctx.loopBounds['symbol:' + baseSym];
            }
        }
        if (annRaw == null && ctx.loopBounds['*'] != null) {
            annRaw = ctx.loopBounds['*'];
        }
        if (annRaw != null) {
            if (typeof annRaw !== 'number' || !Number.isInteger(annRaw) || annRaw < 1 || annRaw > Number.MAX_SAFE_INTEGER) {
                unresolvedReasons.push({
                    kind: 'invalid-loop-bound',
                    pc: hexTarget,
                    detail: `Annotated loop bound (${annRaw}) at ${hexTarget} must be a positive safe integer`,
                });
                iters = Infinity;
            } else {
                const observed = ctx.measuredLoops.has(key) ? ctx.measuredLoops.get(key) : 0;
                if (observed > annRaw) {
                    unresolvedReasons.push({
                        kind: 'annotation-contradicted',
                        pc: hexTarget,
                        detail: `Observed loop iterations (${observed}) at ${hexTarget} exceed annotated loopBound (${annRaw})`,
                    });
                    iters = Infinity;
                } else {
                    iters = annRaw;
                    assumptions.add(`loop-bound:annotated(${hexTarget}=${iters})`);
                    isConditional = true;
                }
            }
        } else if (absLoopBounds.has(key)) {
            const proven = absLoopBounds.get(key);
            const observed = ctx.measuredLoops.has(key) ? ctx.measuredLoops.get(key) : 0;
            if (observed > proven.bound) {
                unresolvedReasons.push({
                    kind: 'annotation-contradicted',
                    pc: hexTarget,
                    detail: `Observed loop iterations (${observed}) at ${hexTarget} exceed absint-proven bound (${proven.bound}, ${proven.reason})`,
                });
                iters = Infinity;
            } else {
                iters = proven.bound;
                assumptions.add(`loop-bound:absint-proven(${hexTarget}=${iters},${proven.reason})`);
            }
        } else if (ctx.measuredLoops.has(key)) {
            const observed = ctx.measuredLoops.get(key);
            iters = Math.ceil(observed * ctx.loopSafetyFactor);
            assumptions.add(`loop-bound:observed-dynamic-only(${hexTarget}=${observed})`);
            if (ctx.loopSafetyFactor !== 1.0) {
                assumptions.add(`loop-safety-factor:${ctx.loopSafetyFactor}`);
            }
            if (ctx.trustObservedLoopBounds) {
                isConditional = true;
            } else {
                unresolvedReasons.push({
                    kind: 'unproven-loop-bound',
                    pc: hexTarget,
                    observedMaxIters: observed,
                    detail: `Loop ${hexBranch} -> ${hexTarget} relies on dynamically observed max (${observed}); provide explicit loopBounds annotation for a conservative upper bound`,
                });
            }
        } else {
            unboundedLoops.push({
                enclosing: resolveSymbol(ctx.symbols, be.targetPc),
                headerPc: hexTarget,
                branchPc: hexBranch,
                boundSource: 'UNBOUNDED',
            });
            unresolvedReasons.push({
                kind: 'unbounded-loop',
                pc: hexTarget,
                detail: `Loop back-edge ${hexBranch} -> ${hexTarget} has no measured or annotated bound`,
            });
            iters = Infinity;
        }
        backEdgeItersMemo.set(key, iters);
        return iters;
    }

    function blockOwnAndCallCost(blockAddr) {
        if (blockDirectCostMemo.has(blockAddr)) return blockDirectCostMemo.get(blockAddr);
        const blk = cfg.blocks.get(blockAddr);
        if (!blk) return 0;
        let cost = blk.cycles;
        for (const oor of blk.outOfRangeTargets || []) {
            unresolvedReasons.push({
                kind: oor.kind,
                pc: '0x' + oor.srcPc.toString(16),
                targetPc: '0x' + oor.target.toString(16),
                detail: `Control-flow target 0x${oor.target.toString(16)} lies outside analyzed code range`,
            });
            cost = Infinity;
        }
        const callSites = blk.callSites || blk.calls.map(target => ({ target, extra: 0 }));
        for (const site of callSites) {
            const callee = site.target;
            if (!findContainingRange(callee, ctx.range)) {
                unresolvedReasons.push({
                    kind: 'out-of-range-call',
                    pc: '0x' + callee.toString(16),
                    detail: `Direct call target 0x${callee.toString(16)} lies outside analyzed code range`,
                });
                cost = Infinity;
                continue;
            }
            if (calleeBelongsToOtherIsr(callee)) continue;
            const calleeArgs = (site.pc != null ? absCallArgs.get(blockAddr)?.get(site.pc) : null) || null;
            const sub = solveHybridFunctionWcet(decodeInsn, callee, ctx, callStack, callDepth, calleeArgs);
            cost = safeAdd(cost, safeAdd(site.extra || 0, sub.wcetCycles));
            for (const u of sub.unboundedLoops) unboundedLoops.push(u);
            for (const r of sub.unresolvedReasons) unresolvedReasons.push(r);
            for (const a of sub.assumptions) assumptions.add(a);
            if (sub.isConditional) isConditional = true;
        }
        for (const srcPc of blk.indirectCalls) {
            const hexSrc = '0x' + srcPc.toString(16);
            const annotated = getAnnotatedIndirectTargets(srcPc);
            let maxIndirect = 0;
            let resolvedCount = 0;
            if (annotated) {
                if (annotated.invalid) {
                    unresolvedReasons.push({
                        kind: annotated.contradicted ? 'annotation-contradicted' : 'invalid-indirect-target',
                        pc: hexSrc,
                        detail: annotated.detail,
                    });
                    maxIndirect = Infinity;
                    resolvedCount = 1;
                } else {
                    assumptions.add(
                        annotated.boundedCycles != null
                            ? `indirect-call:annotated-bound(${hexSrc}=${annotated.boundedCycles})`
                            : `indirect-call:annotated(${hexSrc})`,
                    );
                    isConditional = true;
                    if (annotated.boundedCycles != null) {
                        resolvedCount++;
                        if (annotated.boundedCycles > maxIndirect) maxIndirect = annotated.boundedCycles;
                    }
                    for (const dst of annotated.targets) {
                        if (calleeBelongsToOtherIsr(dst)) continue;
                        resolvedCount++;
                        const sub = solveHybridFunctionWcet(decodeInsn, dst, ctx, callStack, callDepth);
                        if (sub.wcetCycles > maxIndirect) maxIndirect = sub.wcetCycles;
                        for (const u of sub.unboundedLoops) unboundedLoops.push(u);
                        for (const r of sub.unresolvedReasons) unresolvedReasons.push(r);
                        for (const a of sub.assumptions) assumptions.add(a);
                        if (sub.isConditional) isConditional = true;
                    }
                }
            } else {
                for (const edge of ctx.dynamicEdges) {
                    if (edge.srcPcNum === srcPc) {
                        if (!findContainingRange(edge.dstPcNum, ctx.range)) {
                            unresolvedReasons.push({
                                kind: 'out-of-range-indirect-target',
                                pc: hexSrc,
                                targetPc: '0x' + edge.dstPcNum.toString(16),
                                detail: `Observed indirect call target 0x${edge.dstPcNum.toString(16)} lies outside analyzed code range`,
                            });
                            maxIndirect = Infinity;
                            resolvedCount++;
                            continue;
                        }
                        if (calleeBelongsToOtherIsr(edge.dstPcNum)) continue;
                        resolvedCount++;
                        assumptions.add(`indirect-call:dynamic-observed(${hexSrc})`);
                        const sub = solveHybridFunctionWcet(decodeInsn, edge.dstPcNum, ctx, callStack, callDepth);
                        if (sub.wcetCycles > maxIndirect) maxIndirect = sub.wcetCycles;
                        for (const u of sub.unboundedLoops) unboundedLoops.push(u);
                        for (const r of sub.unresolvedReasons) unresolvedReasons.push(r);
                        for (const a of sub.assumptions) assumptions.add(a);
                        if (sub.isConditional) isConditional = true;
                    }
                }
                if (resolvedCount > 0 && !ctx.trustDynamicIndirectTargets) {
                    unresolvedReasons.push({
                        kind: 'incomplete-indirect-call',
                        pc: hexSrc,
                        detail: 'Indirect call targets inferred from dynamic observation only; provide explicit indirectTargets annotation for a conservative upper bound',
                    });
                } else if (resolvedCount > 0) {
                    isConditional = true;
                }
            }
            if (resolvedCount === 0) {
                unresolvedReasons.push({
                    kind: 'unresolved-indirect-call',
                    pc: hexSrc,
                    detail: 'No dynamic or annotated targets for indirect call',
                });
                maxIndirect = Infinity;
            }
            cost = safeAdd(cost, maxIndirect);
        }
        for (const srcPc of blk.indirectBranches || []) {
            unresolvedReasons.push({
                kind: 'unresolved-indirect-branch',
                pc: '0x' + srcPc.toString(16),
                detail: 'No dynamic or annotated targets for indirect branch',
            });
            cost = Infinity;
        }
        for (const srcPc of blk.dynamicOnlyIndirectBranches || []) {
            const hexSrc = '0x' + srcPc.toString(16);
            assumptions.add(`indirect-branch:dynamic-observed(${hexSrc})`);
            if (!ctx.trustDynamicIndirectTargets) {
                unresolvedReasons.push({
                    kind: 'incomplete-indirect-branch',
                    pc: hexSrc,
                    detail: 'Indirect branch targets inferred from dynamic observation only; provide explicit indirectTargets annotation for a conservative upper bound',
                });
            } else {
                isConditional = true;
            }
        }
        blockDirectCostMemo.set(blockAddr, cost);
        return cost;
    }

    /**
     * Exact worst-case single-iteration cost of natural loop (header -> ... -> backNode)
     * restricted to `bodySet`, including all called functions, intra-loop taken-branch penalties,
     * and strictly nested inner loops (multiplied by their full iteration counts).
     */
    const loopIterCostMemo = new Map();
    function computeLoopIterationCost(header, backNode, bodySet, backExtra) {
        const lkey = `${header}:${backNode}`;
        if (loopIterCostMemo.has(lkey)) return loopIterCostMemo.get(lkey);
        const dpMemo = new Map();
        const dpVisiting = new Set();

        function dp(addr) {
            if (dpMemo.has(addr)) return dpMemo.get(addr);
            if (dpVisiting.has(addr)) {
                unresolvedReasons.push({
                    kind: 'irreducible-cfg-cycle',
                    pc: '0x' + addr.toString(16),
                    detail: `Irreducible control-flow cycle detected inside loop at 0x${addr.toString(16)}`,
                });
                return Infinity;
            }
            const b = cfg.blocks.get(addr);
            if (!b) {
                unresolvedReasons.push({
                    kind: 'missing-cfg-block',
                    pc: '0x' + addr.toString(16),
                    detail: `Missing CFG block at 0x${addr.toString(16)}`,
                });
                return Infinity;
            }
            dpVisiting.add(addr);

            let c = blockOwnAndCallCost(addr);
            // Include strictly inner nested loops attached to their header `addr`
            if (addr !== header && cfg.loopsByHeader && cfg.loopsByHeader.has(addr)) {
                const innerBes = cfg.loopsByHeader.get(addr).filter(ib => bodySet.has(ib.backNode));
                const hexInnerHeader = '0x' + addr.toString(16);
                const hasInnerHeaderAnn = ctx.loopBounds && ctx.loopBounds[hexInnerHeader] != null;
                if (hasInnerHeaderAnn && innerBes.length > 1) {
                    const innerIters = resolveBackEdgeIters(innerBes[0]);
                    if (innerIters === Infinity) {
                        c = Infinity;
                    } else if (innerIters > 1) {
                        let maxIterCost = 0;
                        for (const innerBe of innerBes) {
                            const ic = computeLoopIterationCost(addr, innerBe.backNode, innerBe.body, innerBe.extra);
                            if (ic > maxIterCost) maxIterCost = ic;
                        }
                        c = safeAdd(c, safeMul(maxIterCost, innerIters - 1));
                    }
                } else {
                    for (const innerBe of innerBes) {
                        const innerIters = resolveBackEdgeIters(innerBe);
                        if (innerIters === Infinity) {
                            c = Infinity;
                        } else if (innerIters > 1) {
                            const innerCost = computeLoopIterationCost(addr, innerBe.backNode, innerBe.body, innerBe.extra);
                            c = safeAdd(c, safeMul(innerCost, innerIters - 1));
                        }
                    }
                }
            }

            if (addr === backNode) {
                dpVisiting.delete(addr);
                dpMemo.set(addr, c);
                return c;
            }

            let bestPathToBack = -1;
            for (const s of b.succs) {
                if (!bodySet.has(s.target)) continue;
                const sub = dp(s.target);
                if (sub >= 0) {
                    const cand = safeAdd(s.extra, sub);
                    if (cand > bestPathToBack) bestPathToBack = cand;
                }
            }
            dpVisiting.delete(addr);
            const res = bestPathToBack >= 0 ? safeAdd(c, bestPathToBack) : -1;
            dpMemo.set(addr, res);
            return res;
        }

        const pathCost = dp(header);
        const total = pathCost >= 0 ? safeAdd(pathCost, backExtra) : Infinity;
        loopIterCostMemo.set(lkey, total);
        return total;
    }

    function blockLongest(blockAddr) {
        if (memo.has(blockAddr)) return memo.get(blockAddr);
        if (visiting.has(blockAddr)) {
            unresolvedReasons.push({
                kind: 'irreducible-cfg-cycle',
                pc: '0x' + blockAddr.toString(16),
                detail: `Irreducible control-flow cycle detected at 0x${blockAddr.toString(16)}; conservative bound cannot be computed`,
            });
            return Infinity;
        }
        const blk = cfg.blocks.get(blockAddr);
        if (!blk) {
            unresolvedReasons.push({
                kind: 'missing-cfg-block',
                pc: '0x' + blockAddr.toString(16),
                detail: `Missing CFG block at 0x${blockAddr.toString(16)}`,
            });
            return Infinity;
        }
        visiting.add(blockAddr);

        let cost = blockOwnAndCallCost(blockAddr);

        // Attach natural loop repetition costs at the loop HEADER so all feasible
        // loop exits (including early exits from the header or intermediate blocks)
        // conservatively include all prior loop iterations (WCET-20).
        // When a bound is annotated on the header PC itself and multiple back-edges
        // target that header (e.g. if/else branches sharing one loop counter), total
        // back-edge traversals are bounded by (iters - 1) * max(iterCost).
        if (cfg.loopsByHeader && cfg.loopsByHeader.has(blockAddr)) {
            const bes = cfg.loopsByHeader.get(blockAddr);
            const hexHeader = '0x' + blockAddr.toString(16);
            const hasHeaderAnn = ctx.loopBounds && ctx.loopBounds[hexHeader] != null;
            if (hasHeaderAnn && bes.length > 1) {
                const iters = resolveBackEdgeIters(bes[0]);
                if (iters === Infinity) {
                    cost = Infinity;
                } else if (iters > 1) {
                    let maxIterCost = 0;
                    for (const be of bes) {
                        const ic = computeLoopIterationCost(blockAddr, be.backNode, be.body, be.extra);
                        if (ic > maxIterCost) maxIterCost = ic;
                    }
                    cost = safeAdd(cost, safeMul(maxIterCost, iters - 1));
                }
            } else {
                for (const be of bes) {
                    const iters = resolveBackEdgeIters(be);
                    if (iters === Infinity) {
                        cost = Infinity;
                    } else if (iters > 1) {
                        const iterCost = computeLoopIterationCost(blockAddr, be.backNode, be.body, be.extra);
                        cost = safeAdd(cost, safeMul(iterCost, iters - 1));
                    }
                }
            }
        }
        const pruned = absPrunedEdges.get(blockAddr);
        let bestSucc = 0;
        let bestSuccTarget = null;
        for (const s of blk.succs) {
            if (pruned && pruned.has(s.target)) {
                absPrunedCount.count++;
                assumptions.add(`absint:pruned-infeasible-branch(0x${blockAddr.toString(16)}->0x${s.target.toString(16)})`);
                continue;
            }
            const val = safeAdd(s.extra, blockLongest(s.target));
            if (val > bestSucc) {
                bestSucc = val;
                bestSuccTarget = s.target;
            }
        }
        if (bestSuccTarget != null) bestNextBlock.set(blockAddr, bestSuccTarget);

        visiting.delete(blockAddr);
        const sum = safeAdd(cost, bestSucc);
        const total = Number.isFinite(sum) ? Math.ceil(sum) : Infinity;
        memo.set(blockAddr, total);
        return total;
    }

    // Detect non-dominating back-edges explicitly bounded via loopBounds[branchPc]
    // (e.g. libgcc Thumb-1 unrolled restoring division __udivsi3 / __divsi3).
    // Unannotated irreducible cycles still fail closed with irreducible-cfg-cycle.
    const irrEdges = [];
    const irrEdgeIndex = new Map();
    if (ctx.loopBounds && typeof ctx.loopBounds === 'object') {
        for (const [start, blk] of cfg.blocks.entries()) {
            for (const s of blk.succs) {
                if (s.branchPc == null || s.target > s.branchPc) continue;
                const hexBranch = '0x' + s.branchPc.toString(16);
                if (ctx.loopBounds[hexBranch] != null) {
                    const ann = Number(ctx.loopBounds[hexBranch]);
                    if (Number.isFinite(ann) && ann >= 1) {
                        const iters = Math.max(1, Math.ceil(ann * ctx.loopSafetyFactor));
                        const maxTakes = iters - 1;
                        if (maxTakes <= 64) {
                            const key = `${start}:${s.branchPc}:${s.target}`;
                            if (!irrEdgeIndex.has(key)) {
                                irrEdgeIndex.set(key, irrEdges.length);
                                irrEdges.push({ start, branchPc: s.branchPc, target: s.target, iters, maxTakes });
                                assumptions.add(`irreducible-loop-annotated:${hexBranch}->0x${s.target.toString(16)}=${iters}`);
                            }
                        }
                    }
                }
            }
        }
    }

    function blockLongestBounded(blockAddr, rem, bMemo, bVisiting) {
        const key = `${blockAddr}|${rem.join(',')}`;
        if (bMemo.has(key)) return bMemo.get(key);
        if (bVisiting.has(key)) {
            unresolvedReasons.push({
                kind: 'irreducible-cfg-cycle',
                pc: '0x' + blockAddr.toString(16),
                detail: `Irreducible control-flow cycle detected at 0x${blockAddr.toString(16)}; conservative bound cannot be computed`,
            });
            return Infinity;
        }
        const blk = cfg.blocks.get(blockAddr);
        if (!blk) {
            unresolvedReasons.push({
                kind: 'missing-cfg-block',
                pc: '0x' + blockAddr.toString(16),
                detail: `Missing CFG block at 0x${blockAddr.toString(16)}`,
            });
            return Infinity;
        }
        bVisiting.add(key);

        let cost = blockOwnAndCallCost(blockAddr);

        if (cfg.loopsByHeader && cfg.loopsByHeader.has(blockAddr)) {
            const bes = cfg.loopsByHeader.get(blockAddr);
            const hexHeader = '0x' + blockAddr.toString(16);
            const hasHeaderAnn = ctx.loopBounds && ctx.loopBounds[hexHeader] != null;
            if (hasHeaderAnn && bes.length > 1) {
                const iters = resolveBackEdgeIters(bes[0]);
                if (iters === Infinity) {
                    cost = Infinity;
                } else if (iters > 1) {
                    let maxIterCost = 0;
                    for (const be of bes) {
                        const ic = computeLoopIterationCost(blockAddr, be.backNode, be.body, be.extra);
                        if (ic > maxIterCost) maxIterCost = ic;
                    }
                    cost = safeAdd(cost, safeMul(maxIterCost, iters - 1));
                }
            } else {
                for (const be of bes) {
                    const iters = resolveBackEdgeIters(be);
                    if (iters === Infinity) {
                        cost = Infinity;
                    } else if (iters > 1) {
                        const iterCost = computeLoopIterationCost(blockAddr, be.backNode, be.body, be.extra);
                        cost = safeAdd(cost, safeMul(iterCost, iters - 1));
                    }
                }
            }
        }

        const pruned = absPrunedEdges.get(blockAddr);
        let bestSucc = 0;
        for (const s of blk.succs) {
            if (pruned && pruned.has(s.target)) {
                absPrunedCount.count++;
                assumptions.add(`absint:pruned-infeasible-branch(0x${blockAddr.toString(16)}->0x${s.target.toString(16)})`);
                continue;
            }
            const eIdx = s.branchPc != null ? irrEdgeIndex.get(`${blockAddr}:${s.branchPc}:${s.target}`) : undefined;
            if (eIdx !== undefined) {
                if (rem[eIdx] > 0) {
                    const nextRem = rem.slice();
                    nextRem[eIdx] -= 1;
                    const val = safeAdd(s.extra, blockLongestBounded(s.target, nextRem, bMemo, bVisiting));
                    if (val > bestSucc) bestSucc = val;
                }
            } else {
                const val = safeAdd(s.extra, blockLongestBounded(s.target, rem, bMemo, bVisiting));
                if (val > bestSucc) bestSucc = val;
            }
        }

        bVisiting.delete(key);
        const sum = safeAdd(cost, bestSucc);
        const total = Number.isFinite(sum) ? Math.ceil(sum) : Infinity;
        bMemo.set(key, total);
        return total;
    }

    const hasFatalCfgError = cfg.truncated || timingErrors.length > 0 || (cfg.invalidIndirectBranches && cfg.invalidIndirectBranches.length > 0) || (cfg.unknownInsns && cfg.unknownInsns.length > 0);
    const rawWcet = irrEdges.length > 0
        ? blockLongestBounded(entryPc, irrEdges.map(e => e.maxTakes), new Map(), new Set())
        : blockLongest(entryPc);
    const wcetCycles = hasFatalCfgError ? Infinity : rawWcet;
    callDepth.set(entryPc, curDepth);
    if (curDepth === 0) callStack.delete(entryPc);
    const dedupedUnresolved = [];
    const seenUnresolved = new Set();
    for (const u of unresolvedReasons) {
        const key = `${u.kind}|${u.pc || ''}|${u.callee || ''}|${u.detail || ''}`;
        if (!seenUnresolved.has(key)) {
            seenUnresolved.add(key);
            dedupedUnresolved.push(u);
        }
    }
    const witnessBlocks = [];
    if (Number.isFinite(wcetCycles) && irrEdges.length === 0) {
        let cur = entryPc;
        const seenW = new Set();
        while (cur != null && !seenW.has(cur) && witnessBlocks.length < 256) {
            seenW.add(cur);
            const blk = cfg.blocks.get(cur);
            if (!blk) break;
            witnessBlocks.push({
                pc: '0x' + cur.toString(16),
                selfCycles: blk.cycles,
                callees: (blk.calls || []).map(c => resolveSymbol(ctx.symbols, c)),
            });
            cur = bestNextBlock.get(cur);
        }
    }
    const result = {
        wcetCycles,
        unboundedLoops,
        unresolvedReasons: dedupedUnresolved,
        assumptions: [...assumptions],
        unsafeAssumptions: [...unsafeAssumptions],
        isConditional,
        blocksAnalyzed: cfg.blocks.size,
        cfgTruncated: cfg.truncated,
        prunedBranches: absPrunedCount.count,
        pathWitness: witnessBlocks,
    };
    if (isTopLevel) ctx.cache.set(cacheKey, result);
    return result;
}

/**
 * Run architecture-independent hybrid WCET analysis against any EmuMachine + EmuWcetProfiler.
 * Uses either `machine.decodeMeta(core, pc)` or a registered architecture decoder.
 */
function analyzeMachineProfile({
    machine,
    profiler,
    core = 0,
    arch = null,
    clockHz = 1000000,
    codeRange,
    timingModel = null,
    loopBounds = {},
    loopSafetyFactor = 1.0,
    indirectTargets = null,
    recursionBounds = null,
    isrCallees = null,
    entryPoints = null,
    maxInsns = 2048,
    trustObservedLoopBounds = false,
    trustDynamicIndirectTargets = false,
    allowObservedIsrSpecialization = false,
    symbols = [],
    deadlineUs = 0,
}) {
    const timing = normalizeTimingModel(timingModel || {});
    const validationErrors = validateAnnotations({ loopBounds, recursionBounds, timing, clockHz, loopSafetyFactor, maxInsns });
    const decodeInsn = arch
        ? ((pc) => getArchDecoder(arch)((addr, width) => Number(machine.read(core, addr, width)), pc))
        : createMachineDecoder(machine, core);

    const rawRoutines = profiler.routines().filter(r => r.core === core);
    const rawLoops = profiler.loops().filter(l => l.core === core);
    const rawEdges = profiler.edges().filter(e => e.core === core);
    const coreStats = profiler.coreStats(core);

    const dynamicEdges = rawEdges.map(e => ({ srcPcNum: e.srcPc, dstPcNum: e.dstPc, count: e.count }));
    const measuredLoops = new Map();
    for (const l of rawLoops) {
        if (l.maxIters > 0) measuredLoops.set(`${l.branchPc}:${l.targetPc}`, l.maxIters);
    }

    const cfgByEntry = new Map();
    const ctx = {
        range: codeRange,
        dynamicEdges,
        measuredLoops,
        calleeIsrs: new Map(),
        isrCallees,
        activeExc: 0,
        loopBounds,
        loopSafetyFactor,
        indirectTargets,
        recursionBounds,
        maxInsns,
        trustObservedLoopBounds,
        trustDynamicIndirectTargets,
        allowObservedIsrSpecialization,
        timing,
        symbols,
        cache: new Map(),
        cfgByEntry,
    };

    const analyzedSet = new Set(rawRoutines.map(r => r.entryPc));
    const missingEntryPoints = [];
    const requestedEntryPoints = Array.isArray(entryPoints) ? [...entryPoints] : [];
    const extraRoutines = [];
    for (const ep of requestedEntryPoints) {
        let addr = null;
        if (typeof ep === 'number' && Number.isInteger(ep) && ep >= 0) addr = ep >>> 0;
        else if (typeof ep === 'string' && /^0x[0-9a-f]+$/i.test(ep)) addr = Number.parseInt(ep, 16) >>> 0;
        else if (typeof ep === 'string') {
            const sym = symbols.find(s => s.name === ep);
            if (sym) addr = sym.addr;
        }
        if (addr == null || !findContainingRange(addr, codeRange)) {
            missingEntryPoints.push(String(ep));
        } else if (!analyzedSet.has(addr)) {
            analyzedSet.add(addr);
            extraRoutines.push({
                entryPc: addr, core, exception: 0, isIsr: false,
                calls: 0, bcetCycles: 0, wcetCycles: 0, maxSelfCycles: 0, totalCycles: 0,
            });
        }
    }

    const unboundedMap = new Map();
    const routines = [];
    const entryPcs = [];
    for (const r of [...rawRoutines, ...extraRoutines]) {
        entryPcs.push(r.entryPc);
        ctx.activeExc = r.exception;
        const hybrid = solveHybridFunctionWcet(decodeInsn, r.entryPc, ctx);
        const isrOverhead = r.isIsr ? (timing.irqEntryCycles + timing.irqExitCycles) : 0;
        const rawStatic = Number.isFinite(hybrid.wcetCycles) ? (hybrid.wcetCycles + isrOverhead) : null;
        const staticEstimateCycles = rawStatic;
        const hybridCycles = rawStatic != null ? Math.max(r.wcetCycles, rawStatic) : null;
        for (const u of hybrid.unboundedLoops) unboundedMap.set(`${u.branchPc}:${u.headerPc}`, u);
        const classification = classifyWcetBound({
            calibration: timing.calibration,
            unboundedLoops: hybrid.unboundedLoops,
            unresolvedReasons: hybrid.unresolvedReasons,
            assumptions: hybrid.assumptions,
            isConditional: hybrid.isConditional,
        });
        const maxUs = Number(((r.wcetCycles / clockHz) * 1e6).toFixed(3));
        const hybridUs = hybridCycles != null ? Number(((hybridCycles / clockHz) * 1e6).toFixed(3)) : null;
        routines.push({
            name: resolveSymbol(symbols, r.entryPc),
            entryPc: '0x' + r.entryPc.toString(16),
            exception: r.exception,
            isIsr: r.isIsr,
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

    const callGraph = buildCallGraph(entryPcs, cfgByEntry, dynamicEdges, codeRange, symbols);
    const summary = {
        calibrated: routines.filter(r => r.wcetClassification === 'calibrated-bound').length,
        estimated: routines.filter(r => r.wcetClassification === 'estimated-bound').length,
        conditional: routines.filter(r => r.wcetClassification === 'conditional-bound').length,
        unresolved: routines.filter(r => r.wcetClassification === 'unresolved').length,
    };

    return {
        arch: arch || 'machine-backend',
        core,
        clockHz,
        timingModel: timing,
        coreStats,
        routines,
        loops: rawLoops.map(l => ({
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
        })),
        unboundedLoops: [...unboundedMap.values()],
        indirectEdges: dynamicEdges.map(e => ({
            from: resolveSymbol(symbols, e.srcPcNum),
            srcPc: '0x' + e.srcPcNum.toString(16),
            to: resolveSymbol(symbols, e.dstPcNum),
            dstPc: '0x' + e.dstPcNum.toString(16),
            count: e.count,
        })),
        callGraph,
        summary,
        validationErrors,
        coverage: {
            analyzedRoutines: routines.length,
            requestedEntryPoints,
            missingEntryPoints,
        },
    };
}

/**
 * Discover QingKe V2A/V3/V4 interrupt vectors from mtvec (modes 0..3) and PFIC VTF channels.
 * Mode 3 (MODE1=1, MODE0=1) is an address table of 32-bit handler pointers at base + 4*irq.
 * Active VTF channels override the vector table entry for their configured IRQ id.
 */
function discoverQingkeVectors(readMem, mtvec, { irqCount = 39, vtfIdr = 0, vtfAddrs = [], isValidCodeAddr = null } = {}) {
    const base = (mtvec & ~3) >>> 0;
    const mode = mtvec & 3;
    const vectors = [];
    const seen = new Map();
    const valid = (addr) => {
        const clean = (addr & ~1) >>> 0;
        if (clean === 0) return false;
        return typeof isValidCodeAddr === 'function' ? Boolean(isValidCodeAddr(clean)) : true;
    };
    for (let k = 0; k < vtfAddrs.length; k++) {
        const raw = vtfAddrs[k] >>> 0;
        if (!(raw & 1)) continue;
        const irq = (vtfIdr >>> (8 * k)) & 0xff;
        const addr = (raw & ~1) >>> 0;
        if (irq < irqCount && valid(addr)) {
            seen.set(irq, { exception: irq, irq, addr, source: `vtf${k}` });
        }
    }
    if (mode === 3 || mode === 1) {
        for (let irq = 2; irq < irqCount; irq++) {
            if (seen.has(irq)) continue;
            const slot = (base + 4 * irq) >>> 0;
            const addr = mode === 3 ? ((readMem(slot, 4) >>> 0) & ~1) >>> 0 : slot;
            if (valid(addr)) {
                seen.set(irq, { exception: irq, irq, addr, source: mode === 3 ? 'mtvec-addr-table' : 'mtvec-vectored' });
            }
        }
    } else {
        const addr = mode === 2 ? ((readMem(base, 4) >>> 0) & ~1) >>> 0 : base;
        if (valid(addr)) {
            seen.set(0, { exception: 0, irq: 0, addr, source: mode === 2 ? 'mtvec-direct-addr' : 'mtvec-direct' });
        }
    }
    for (const entry of seen.values()) vectors.push(entry);
    vectors.sort((a, b) => a.irq - b.irq);
    return vectors;
}

/**
 * Discover ESP32-C3 vectored interrupt entries from mtvec (mode 1: base + 4*irq for CPU IRQs 1..31).
 */
function discoverEsp32c3Vectors(readMem, mtvec, { enabledMask = 0xfffffffe, isValidCodeAddr = null } = {}) {
    const base = (mtvec & ~3) >>> 0;
    const mode = mtvec & 3;
    const vectors = [];
    const valid = (addr) => (typeof isValidCodeAddr === 'function' ? Boolean(isValidCodeAddr(addr >>> 0)) : true);
    if (mode === 1) {
        for (let irq = 1; irq < 32; irq++) {
            if (!((enabledMask >>> irq) & 1)) continue;
            const slot = (base + 4 * irq) >>> 0;
            const meta = decodeRiscv32Meta(readMem, slot);
            const target = meta && meta.kind === 'branch' && meta.target ? (meta.target >>> 0) : slot;
            if (valid(target)) {
                vectors.push({ exception: irq, irq, slot, addr: target, source: 'esp32c3-mtvec-vectored' });
            }
        }
    } else if (valid(base)) {
        vectors.push({ exception: 0, irq: 0, slot: base, addr: base, source: 'esp32c3-mtvec-direct' });
    }
    return vectors;
}

/**
 * Discover Xtensa VECBASE-relative exception and interrupt vectors for LX106 (CALL0) or LX6 (Windowed).
 */
function discoverXtensaVectors(vecbase, { isLx6 = false, isValidCodeAddr = null } = {}) {
    const base = (vecbase & ~0x3ff) >>> 0;
    const valid = (addr) => (typeof isValidCodeAddr === 'function' ? Boolean(isValidCodeAddr(addr >>> 0)) : true);
    const table = isLx6
        ? [
              [0x000, 'WindowOverflow4'], [0x040, 'WindowUnderflow4'],
              [0x080, 'WindowOverflow8'], [0x0c0, 'WindowUnderflow8'],
              [0x100, 'WindowOverflow12'], [0x140, 'WindowUnderflow12'],
              [0x180, 'Level2Interrupt'], [0x1c0, 'Level3Interrupt'],
              [0x200, 'Level4Interrupt'], [0x240, 'Level5Interrupt'],
              [0x280, 'DebugException'], [0x2c0, 'NMIException'],
              [0x300, 'KernelException'], [0x340, 'UserException'],
              [0x3c0, 'DoubleException'],
          ]
        : [
              [0x010, 'DebugException'], [0x020, 'NMIException'],
              [0x030, 'KernelException'], [0x050, 'UserException'],
              [0x070, 'DoubleException'],
          ];
    const vectors = [];
    for (let i = 0; i < table.length; i++) {
        const [off, name] = table[i];
        const addr = (base + off) >>> 0;
        if (valid(addr)) {
            vectors.push({ exception: i, irq: i, name, slot: addr, addr, source: isLx6 ? 'xtensa-lx6-vecbase' : 'xtensa-lx106-vecbase' });
        }
    }
    return vectors;
}

module.exports = {
    INSN_CLASS,
    INSN_CLASS_NAMES,
    INSN_FLAG,
    normalizeTimingModel,
    validateTimingModel,
    validateAnnotations,
    effectiveMemContention,
    effectiveIcachePenalty,
    evaluateInsnTiming,
    decodeThumbMeta,
    decodeRiscv32Meta,
    decodeXtensaMeta,
    discoverQingkeVectors,
    discoverEsp32c3Vectors,
    discoverXtensaVectors,
    registerArchDecoder,
    getArchDecoder,
    createMachineDecoder,
    findContainingRange,
    resolveFunctionBounds,
    resolveSymbol,
    computeDominators,
    collectNaturalLoopBody,
    buildStaticCfg,
    buildCallGraph,
    classifyWcetBound,
    solveHybridFunctionWcet,
    analyzeMachineProfile,
};
