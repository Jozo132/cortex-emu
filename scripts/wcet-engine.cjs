'use strict';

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
]);

const INSN_FLAG = Object.freeze({
    FALLS_THROUGH: 1,
    HAS_TARGET: 2,
    CONDITIONAL: 4,
    MEMORY: 8,
    INDIRECT: 16,
    PRIVILEGED: 32,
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
        cacheMissPenalty: 0,
        cacheMissProbability: 0,
        icacheMissPenalty: null,
        icacheMissProbability: null,
        dcacheMissPenalty: 0,
        dcacheMissProbability: 0,
        pipelineStages: 3,
        fetchWaitMultiplier: 0,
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
    const dma = (timing.dmaContentionPerMemAccess || 0) +
        ((timing.dmaBandwidthFraction || 0) * (timing.dmaBurstPenalty || 0));
    const mc = (timing.multicoreContentionPerMemAccess || 0) +
        ((timing.activeCores || 1) > 1 ? (timing.sharedBusContentionPenalty || 0) : 0);
    const dcache = (timing.dcacheMissPenalty || 0) * (timing.dcacheMissProbability || 0);
    const sram = timing.sramWaitStates || 0;
    return (timing.busContentionPerMemAccess || 0) + dma + mc + dcache + sram;
}

function effectiveIcachePenalty(timing) {
    const pen = timing.icacheMissPenalty != null ? timing.icacheMissPenalty : (timing.cacheMissPenalty || 0);
    const prob = timing.icacheMissProbability != null ? timing.icacheMissProbability : (timing.cacheMissProbability || 0);
    return pen * prob;
}

function regionFetchLatency(pc, timing) {
    if (Array.isArray(timing.memoryRegions)) {
        for (const reg of timing.memoryRegions) {
            if (pc >= reg.start && pc < reg.end) return reg.fetchWaitStates || 0;
        }
    }
    return (timing.fetchWaitMultiplier || 0) * (timing.flashWaitStates || 0);
}

/**
 * Evaluate processor-specific cycle cost for a decoded instruction metadata record.
 * Instruction semantics (kind, memOps, baseCycles) are strictly independent of the timing model.
 */
function evaluateInsnTiming(meta, timing) {
    const icache = effectiveIcachePenalty(timing);
    const memContention = effectiveMemContention(timing);
    const fetchExtra = regionFetchLatency(meta.pc, timing);
    const memOps = meta.memOps || 0;
    const base = meta.baseCycles || 1;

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
        return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }

    const hw2 = readMem((pc + 2) >>> 0, 2) & 0xffff;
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
    if (((hw & 0xfff0) === 0xfb90 || (hw & 0xfff0) === 0xfbb0) && (hw2 & 0xf0f0) === 0xf0f0) {
        return { pc, size, kind: 'mul_div', nextPc, fallsThrough: true, memOps: 0, baseCycles: 12 };
    }
    if ((hw & 0xfe00) === 0xf800 || (hw & 0xfe00) === 0xe800 || (hw & 0xff00) === 0xed00) {
        const isLoad = (hw & 0x0010) !== 0;
        return { pc, size, kind: isLoad ? 'load' : 'store', nextPc, fallsThrough: true, memOps: 1, baseCycles: 2 };
    }
    return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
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
        // Zcb loads/stores/mul
        if (q === 0 && funct3 === 4) {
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
        return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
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
    // SYSTEM (MRET=0x30200073, SRET=0x10200073, URET=0x00200073)
    if (opcode === 0x73) {
        if (funct3 === 0 && ((insn >>> 20) === 0x302 || (insn >>> 20) === 0x102 || (insn >>> 20) === 0x002)) {
            return { pc, size, kind: 'exception_return', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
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
    return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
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
        return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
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
            const sub = (insn >>> 4) & 0x0f;
            if (sub === 0 && ((insn >>> 8) & 0x0f) === 0) {
                const sn = (insn >>> 12) & 0x0f;
                if (sn === 2 || sn === 3) return { pc, size, kind: 'return', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
            }
            if (sub === 0 && ((insn >>> 8) & 0x0f) === 3) {
                return { pc, size, kind: 'exception_return', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
            }
            if (sub === 0 && ((insn >>> 12) & 0x0f) === 0x0a) {
                return { pc, size, kind: 'indirect_branch', nextPc, fallsThrough: false, memOps: 0, baseCycles: 1 };
            }
            if (sub === 0 && (((insn >>> 12) & 0x0c) === 0x0c)) {
                return { pc, size, kind: 'indirect_call', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
            }
        }
    }
    // Conditional branches (op0=7, or op0=6 with n!=0)
    if (op0 === 7 || (op0 === 6 && ((b0 >>> 4) & 3) !== 0)) {
        const imm = op0 === 7 ? signExtend((insn >>> 16) & 0xff, 8) : signExtend((insn >>> 12) & 0xfff, 12);
        const target = (pc + imm + 4) >>> 0;
        return { pc, size, kind: 'cond_branch', target, nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
    }
    // Loads / Stores (op0=2)
    if (op0 === 2) {
        const r = (insn >>> 12) & 0x0f;
        const isStore = r === 4 || r === 5 || r === 6;
        return { pc, size, kind: isStore ? 'store' : 'load', nextPc, fallsThrough: true, memOps: 1, baseCycles: 1 };
    }
    return { pc, size, kind: 'alu', nextPc, fallsThrough: true, memOps: 0, baseCycles: 1 };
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
        const m = machine.decodeMeta(core, pc);
        const kind = INSN_CLASS_NAMES[m.kind] || 'alu';
        return {
            pc: Number(m.address),
            size: m.length,
            kind,
            flags: m.flags,
            target: Number(m.target),
            nextPc: Number(m.nextAddress),
            fallsThrough: Boolean(m.flags & INSN_FLAG.FALLS_THROUGH),
            memOps: m.memOps,
            baseCycles: m.baseCycles || 1,
        };
    };
}

/* ── Generic Static CFG, Dominators, Natural Loops & Call Graph ────────── */

function resolveFunctionBounds(symbols, entryPc, range) {
    if (!Array.isArray(symbols) || symbols.length === 0) return range;
    for (let i = 0; i < symbols.length; i++) {
        const sym = symbols[i];
        if (sym.addr <= entryPc && sym.size > 0 && entryPc < sym.addr + sym.size) {
            return { start: Math.max(range.start, sym.addr), end: Math.min(range.end, sym.addr + sym.size) };
        }
        if (sym.addr === entryPc && sym.size === 0) {
            const next = symbols[i + 1];
            const end = next && next.addr > entryPc ? Math.min(range.end, next.addr) : range.end;
            return { start: entryPc, end };
        }
    }
    return range;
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

/**
 * Architecture-independent static CFG builder.
 * `decodeInsn(pc)` returns common metadata `{ pc, size, kind, target, nextPc, fallsThrough, memOps, baseCycles }`.
 */
function buildStaticCfg(decodeInsn, entryPc, range, dynamicEdges, timing, symbols = [], maxInsns = 2048) {
    const funcRange = resolveFunctionBounds(symbols, entryPc, range);
    const insns = new Map();
    const leaders = new Set([entryPc]);
    const worklist = [entryPc];
    const inFunc = (addr) => addr >= funcRange.start && addr < funcRange.end;
    const inCode = (addr) => addr >= range.start && addr < range.end;

    while (worklist.length > 0 && insns.size < maxInsns) {
        let pc = worklist.pop();
        while (inFunc(pc) && !insns.has(pc) && insns.size < maxInsns) {
            const meta = decodeInsn(pc);
            if (!meta || !meta.size) break;
            const cost = evaluateInsnTiming(meta, timing);
            const inst = { ...meta, cycles: cost.cycles, takenExtra: cost.takenExtra };
            insns.set(pc, inst);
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
            if (inst.kind === 'indirect_branch') {
                for (const edge of dynamicEdges) {
                    if (edge.srcPcNum === pc && inFunc(edge.dstPcNum)) {
                        leaders.add(edge.dstPcNum);
                        worklist.push(edge.dstPcNum);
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
        const indirectCalls = [];
        const indirectBranches = [];
        const tailCalls = [];
        let lastInst = null;
        while (insns.has(pc)) {
            if (pc !== start && leaders.has(pc)) break;
            const inst = insns.get(pc);
            cycles += inst.cycles;
            if (inst.kind === 'call') calls.push(inst.target);
            if (inst.kind === 'indirect_call') indirectCalls.push(pc);
            lastInst = inst;
            if (
                inst.kind === 'branch' ||
                inst.kind === 'cond_branch' ||
                inst.kind === 'return' ||
                inst.kind === 'exception_return' ||
                inst.kind === 'indirect_branch'
            ) break;
            pc = inst.nextPc;
        }
        const rawEdges = [];
        if (lastInst) {
            if (lastInst.kind === 'branch') {
                if (insns.has(lastInst.target)) {
                    rawEdges.push({ branchPc: lastInst.pc, target: lastInst.target, extra: 0 });
                } else if (!inFunc(lastInst.target) && inCode(lastInst.target)) {
                    calls.push(lastInst.target);
                    tailCalls.push(lastInst.target);
                }
            } else if (lastInst.kind === 'cond_branch') {
                if (insns.has(lastInst.target)) {
                    rawEdges.push({ branchPc: lastInst.pc, target: lastInst.target, extra: lastInst.takenExtra });
                } else if (!inFunc(lastInst.target) && inCode(lastInst.target)) {
                    calls.push(lastInst.target);
                    tailCalls.push(lastInst.target);
                }
                if (insns.has(lastInst.nextPc)) rawEdges.push({ branchPc: lastInst.pc, target: lastInst.nextPc, extra: 0 });
            } else if (lastInst.kind === 'indirect_branch') {
                let matched = 0;
                for (const edge of dynamicEdges) {
                    if (edge.srcPcNum === lastInst.pc) {
                        matched++;
                        if (insns.has(edge.dstPcNum)) rawEdges.push({ branchPc: lastInst.pc, target: edge.dstPcNum, extra: 0 });
                        else if (!inFunc(edge.dstPcNum) && inCode(edge.dstPcNum)) {
                            calls.push(edge.dstPcNum);
                            tailCalls.push(edge.dstPcNum);
                        }
                    }
                }
                if (matched === 0) indirectBranches.push(lastInst.pc);
            } else if (lastInst.fallsThrough && insns.has(lastInst.nextPc)) {
                rawEdges.push({ branchPc: lastInst.pc, target: lastInst.nextPc, extra: 0 });
            }
        }
        blocks.set(start, { start, cycles, calls, indirectCalls, indirectBranches, tailCalls, rawEdges, succs: [], backEdges: [] });
    }

    const { dom, preds } = computeDominators(entryPc, blocks);
    for (const [start, blk] of blocks.entries()) {
        const domSet = dom.get(start) || new Set();
        for (const edge of blk.rawEdges) {
            if (domSet.has(edge.target)) {
                blk.backEdges.push({
                    branchPc: edge.branchPc,
                    targetPc: edge.target,
                    extra: edge.extra,
                    body: collectNaturalLoopBody(edge.target, start, preds),
                });
            } else {
                blk.succs.push({ target: edge.target, extra: edge.extra });
            }
        }
    }
    return { entryPc, blocks, insnCount: insns.size, funcRange };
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
                if (callee >= range.start && callee < range.end) {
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
                    if (edge.srcPcNum === srcPc && edge.dstPcNum >= range.start && edge.dstPcNum < range.end) {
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

function solveHybridFunctionWcet(decodeInsn, entryPc, ctx, callStack = new Set()) {
    const activeExc = ctx.activeExc || 0;
    const cacheKey = `${entryPc}:${activeExc}`;
    if (ctx.cache.has(cacheKey)) return ctx.cache.get(cacheKey);
    if (callStack.has(entryPc)) {
        return {
            wcetCycles: 0,
            unboundedLoops: [],
            unresolvedReasons: [{ kind: 'recursion', pc: '0x' + entryPc.toString(16), detail: 'Recursive call cycle detected' }],
            assumptions: [],
            isConditional: false,
            blocksAnalyzed: 0,
        };
    }

    callStack.add(entryPc);
    const cfg = buildStaticCfg(decodeInsn, entryPc, ctx.range, ctx.dynamicEdges, ctx.timing, ctx.symbols);
    if (ctx.cfgByEntry) ctx.cfgByEntry.set(entryPc, cfg);
    const isSharedDispatcher = activeExc > 0 && ctx.calleeIsrs && (ctx.calleeIsrs.get(entryPc)?.size || 0) >= 2;
    const memo = new Map();
    const visiting = new Set();
    const unboundedLoops = [];
    const unresolvedReasons = [];
    const assumptions = new Set();
    let isConditional = false;

    if (ctx.timing.calibration) assumptions.add(`timing-model:${ctx.timing.calibration}`);
    if ((ctx.timing.cacheMissProbability || 0) > 0 || (ctx.timing.icacheMissProbability || 0) > 0 || (ctx.timing.dcacheMissProbability || 0) > 0) {
        assumptions.add('cache:probabilistic-miss-rate');
        isConditional = true;
    }
    if ((ctx.timing.dmaContentionPerMemAccess || 0) > 0 || (ctx.timing.dmaBandwidthFraction || 0) > 0) {
        assumptions.add('contention:dma-modeled');
        isConditional = true;
    }
    if ((ctx.timing.multicoreContentionPerMemAccess || 0) > 0 || ((ctx.timing.activeCores || 1) > 1 && (ctx.timing.sharedBusContentionPenalty || 0) > 0)) {
        assumptions.add('contention:multicore-modeled');
        isConditional = true;
    }

    function calleeBelongsToOtherIsr(callee) {
        if (!isSharedDispatcher) return false;
        const seenIn = ctx.calleeIsrs.get(callee);
        return Boolean(seenIn && seenIn.size > 0 && !seenIn.has(activeExc));
    }

    function blockLongest(blockAddr) {
        if (memo.has(blockAddr)) return memo.get(blockAddr);
        if (visiting.has(blockAddr)) return 0;
        const blk = cfg.blocks.get(blockAddr);
        if (!blk) return 0;
        visiting.add(blockAddr);

        let cost = blk.cycles;
        for (const callee of blk.calls) {
            if (callee >= ctx.range.start && callee < ctx.range.end) {
                if (calleeBelongsToOtherIsr(callee)) continue;
                const sub = solveHybridFunctionWcet(decodeInsn, callee, ctx, callStack);
                cost += sub.wcetCycles;
                for (const u of sub.unboundedLoops) unboundedLoops.push(u);
                for (const r of sub.unresolvedReasons) unresolvedReasons.push(r);
                for (const a of sub.assumptions) assumptions.add(a);
                if (sub.isConditional) isConditional = true;
            }
        }
        for (const srcPc of blk.indirectCalls) {
            let maxIndirect = 0;
            let resolvedCount = 0;
            for (const edge of ctx.dynamicEdges) {
                if (edge.srcPcNum === srcPc && edge.dstPcNum >= ctx.range.start && edge.dstPcNum < ctx.range.end) {
                    if (calleeBelongsToOtherIsr(edge.dstPcNum)) continue;
                    resolvedCount++;
                    assumptions.add('indirect-call:dynamic-observed');
                    isConditional = true;
                    const sub = solveHybridFunctionWcet(decodeInsn, edge.dstPcNum, ctx, callStack);
                    if (sub.wcetCycles > maxIndirect) maxIndirect = sub.wcetCycles;
                    for (const u of sub.unboundedLoops) unboundedLoops.push(u);
                    for (const r of sub.unresolvedReasons) unresolvedReasons.push(r);
                    for (const a of sub.assumptions) assumptions.add(a);
                    if (sub.isConditional) isConditional = true;
                }
            }
            if (resolvedCount === 0) {
                unresolvedReasons.push({
                    kind: 'unresolved-indirect-call',
                    pc: '0x' + srcPc.toString(16),
                    detail: 'No dynamic or annotated targets for indirect call',
                });
            }
            cost += maxIndirect;
        }
        for (const srcPc of blk.indirectBranches || []) {
            unresolvedReasons.push({
                kind: 'unresolved-indirect-branch',
                pc: '0x' + srcPc.toString(16),
                detail: 'No dynamic or annotated targets for indirect branch',
            });
        }

        // Apply loop bounds only for verified natural loops (targetPc dominates blockAddr)
        for (const be of blk.backEdges) {
            const key = `${be.branchPc}:${be.targetPc}`;
            const hexBranch = '0x' + be.branchPc.toString(16);
            const hexTarget = '0x' + be.targetPc.toString(16);
            let iters = null;
            if (ctx.loopBounds[hexTarget] != null) {
                iters = ctx.loopBounds[hexTarget];
                assumptions.add(`loop-bound:annotated(${hexTarget}=${iters})`);
                isConditional = true;
            } else if (ctx.loopBounds[hexBranch] != null) {
                iters = ctx.loopBounds[hexBranch];
                assumptions.add(`loop-bound:annotated(${hexBranch}=${iters})`);
                isConditional = true;
            } else if (ctx.measuredLoops.has(key)) {
                iters = Math.ceil(ctx.measuredLoops.get(key) * ctx.loopSafetyFactor);
                if (ctx.loopSafetyFactor !== 1.0) {
                    assumptions.add(`loop-safety-factor:${ctx.loopSafetyFactor}`);
                    isConditional = true;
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
                iters = 1;
            }
            if (iters > 1) {
                let bodyCost = be.extra;
                for (const addr of be.body) {
                    const b = cfg.blocks.get(addr);
                    if (b) bodyCost += b.cycles;
                }
                cost += bodyCost * (iters - 1);
            }
        }

        let bestSucc = 0;
        for (const s of blk.succs) {
            const val = s.extra + blockLongest(s.target);
            if (val > bestSucc) bestSucc = val;
        }

        visiting.delete(blockAddr);
        const total = Math.ceil(cost + bestSucc);
        memo.set(blockAddr, total);
        return total;
    }

    const wcetCycles = blockLongest(entryPc);
    callStack.delete(entryPc);
    const result = {
        wcetCycles,
        unboundedLoops,
        unresolvedReasons,
        assumptions: [...assumptions],
        isConditional,
        blocksAnalyzed: cfg.blocks.size,
    };
    ctx.cache.set(cacheKey, result);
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
    symbols = [],
    deadlineUs = 0,
}) {
    const timing = normalizeTimingModel(timingModel || {});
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
        activeExc: 0,
        loopBounds,
        loopSafetyFactor,
        timing,
        symbols,
        cache: new Map(),
        cfgByEntry,
    };

    const unboundedMap = new Map();
    const routines = [];
    const entryPcs = [];
    for (const r of rawRoutines) {
        entryPcs.push(r.entryPc);
        ctx.activeExc = r.exception;
        const hybrid = solveHybridFunctionWcet(decodeInsn, r.entryPc, ctx);
        const isrOverhead = r.isIsr ? (timing.irqEntryCycles + timing.irqExitCycles) : 0;
        const staticEstimateCycles = hybrid.wcetCycles + isrOverhead;
        const hybridCycles = Math.max(r.wcetCycles, staticEstimateCycles);
        for (const u of hybrid.unboundedLoops) unboundedMap.set(`${u.branchPc}:${u.headerPc}`, u);
        const classification = classifyWcetBound({
            calibration: timing.calibration,
            unboundedLoops: hybrid.unboundedLoops,
            unresolvedReasons: hybrid.unresolvedReasons,
            assumptions: hybrid.assumptions,
            isConditional: hybrid.isConditional,
        });
        const maxUs = Number(((r.wcetCycles / clockHz) * 1e6).toFixed(3));
        const hybridUs = Number(((hybridCycles / clockHz) * 1e6).toFixed(3));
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
            deadlinePct: deadlineUs > 0 ? Number(((hybridUs / deadlineUs) * 100).toFixed(2)) : null,
            wcetClassification: classification,
            assumptions: hybrid.assumptions,
            unresolvedReasons: hybrid.unresolvedReasons,
        });
    }
    routines.sort((a, b) => b.hybridWcetCycles - a.hybridWcetCycles);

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
    };
}

module.exports = {
    INSN_CLASS,
    INSN_CLASS_NAMES,
    INSN_FLAG,
    normalizeTimingModel,
    effectiveMemContention,
    effectiveIcachePenalty,
    evaluateInsnTiming,
    decodeThumbMeta,
    decodeRiscv32Meta,
    decodeXtensaMeta,
    registerArchDecoder,
    getArchDecoder,
    createMachineDecoder,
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
