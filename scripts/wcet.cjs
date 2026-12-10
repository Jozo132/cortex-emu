'use strict';

const fs = require('node:fs');
const path = require('node:path');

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
    if (!overrides) return { ...base };
    return { ...base, ...overrides, calibration: overrides.calibration || 'user-model' };
}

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

function decodeThumbInstruction(read16, pc, timing) {
    const hw = read16(pc) & 0xffff;
    const is32 = (hw >> 11) >= 0x1d;
    const size = is32 ? 4 : 2;
    const nextPc = (pc + size) >>> 0;
    const cachePenalty = timing.cacheMissPenalty * timing.cacheMissProbability;
    const baseMem = 2 + timing.busContentionPerMemAccess;

    if (!is32) {
        // B <imm11> (unconditional)
        if ((hw & 0xf800) === 0xe000) {
            const target = (pc + 4 + (signExtend(hw & 0x7ff, 11) << 1)) >>> 0;
            return { pc, size, kind: 'branch', target, cycles: 3 + timing.takenBranchPenalty + cachePenalty, fallsThrough: false };
        }
        // B<cond> <imm8>
        if ((hw & 0xf000) === 0xd000 && ((hw >> 8) & 0xf) < 14) {
            const target = (pc + 4 + (signExtend(hw & 0xff, 8) << 1)) >>> 0;
            return {
                pc, size, kind: 'cond_branch', target, nextPc,
                cycles: 1 + cachePenalty,
                takenExtra: 2 + timing.takenBranchPenalty,
                fallsThrough: true,
            };
        }
        // CBZ / CBNZ
        if ((hw & 0xf500) === 0xb100) {
            const imm = (((hw >> 9) & 1) << 6) | (((hw >> 3) & 0x1f) << 1);
            const target = (pc + 4 + imm) >>> 0;
            return {
                pc, size, kind: 'cond_branch', target, nextPc,
                cycles: 1 + cachePenalty,
                takenExtra: 2 + timing.takenBranchPenalty,
                fallsThrough: true,
            };
        }
        // BX Rm
        if ((hw & 0xff87) === 0x4700) {
            const rm = (hw >> 3) & 0xf;
            if (rm === 14) {
                return { pc, size, kind: 'return', cycles: 3 + timing.takenBranchPenalty + cachePenalty, fallsThrough: false };
            }
            return { pc, size, kind: 'indirect_branch', cycles: 3 + timing.takenBranchPenalty + cachePenalty, fallsThrough: false };
        }
        // BLX Rm
        if ((hw & 0xff87) === 0x4780) {
            return { pc, size, kind: 'indirect_call', nextPc, cycles: 3 + timing.callPenalty + cachePenalty, fallsThrough: true };
        }
        // POP {reglist, PC}
        if ((hw & 0xfe00) === 0xbc00) {
            const n = popcount16(hw & 0x1ff);
            const isRet = (hw & 0x0100) !== 0;
            return {
                pc, size, kind: isRet ? 'return' : 'mem',
                cycles: 1 + n * (1 + timing.busContentionPerMemAccess) + (isRet ? 2 + timing.takenBranchPenalty : 0) + cachePenalty,
                fallsThrough: !isRet,
            };
        }
        // PUSH {reglist, LR}
        if ((hw & 0xfe00) === 0xb400) {
            const n = popcount16(hw & 0x1ff);
            return { pc, size, kind: 'mem', nextPc, cycles: 1 + n * (1 + timing.busContentionPerMemAccess) + cachePenalty, fallsThrough: true };
        }
        // LDMIA / STMIA
        if ((hw & 0xf000) === 0xc000) {
            const n = Math.max(1, popcount16(hw & 0xff));
            return { pc, size, kind: 'mem', nextPc, cycles: 1 + n * (1 + timing.busContentionPerMemAccess) + cachePenalty, fallsThrough: true };
        }
        // Load / Store single (LDR/STR immediate, register, literal, SP-relative)
        const top4 = hw >> 12;
        if (top4 === 5 || top4 === 6 || top4 === 7 || top4 === 8 || top4 === 9 || (hw & 0xf800) === 0x4800) {
            return { pc, size, kind: 'mem', nextPc, cycles: baseMem + cachePenalty, fallsThrough: true };
        }
        return { pc, size, kind: 'alu', nextPc, cycles: 1 + cachePenalty, fallsThrough: true };
    }

    // 32-bit Thumb-2 instruction
    const hw2 = read16((pc + 2) >>> 0) & 0xffff;
    // BL <imm24>
    if ((hw & 0xf800) === 0xf000 && (hw2 & 0xd000) === 0xd000) {
        const s = (hw >> 10) & 1;
        const j1 = (hw2 >> 13) & 1;
        const j2 = (hw2 >> 11) & 1;
        const i1 = ~(j1 ^ s) & 1;
        const i2 = ~(j2 ^ s) & 1;
        const imm = (s << 24) | (i1 << 23) | (i2 << 22) | ((hw & 0x3ff) << 12) | ((hw2 & 0x7ff) << 1);
        const target = (pc + 4 + signExtend(imm, 25)) >>> 0;
        return { pc, size, kind: 'call', target, nextPc, cycles: 4 + timing.callPenalty + cachePenalty, fallsThrough: true };
    }
    // B.W <imm24>
    if ((hw & 0xf800) === 0xf000 && (hw2 & 0xd000) === 0x9000) {
        const s = (hw >> 10) & 1;
        const j1 = (hw2 >> 13) & 1;
        const j2 = (hw2 >> 11) & 1;
        const i1 = ~(j1 ^ s) & 1;
        const i2 = ~(j2 ^ s) & 1;
        const imm = (s << 24) | (i1 << 23) | (i2 << 22) | ((hw & 0x3ff) << 12) | ((hw2 & 0x7ff) << 1);
        const target = (pc + 4 + signExtend(imm, 25)) >>> 0;
        return { pc, size, kind: 'branch', target, cycles: 3 + timing.takenBranchPenalty + cachePenalty, fallsThrough: false };
    }
    // B<cond>.W <imm20>
    if ((hw & 0xf800) === 0xf000 && (hw2 & 0xd000) === 0x8000 && ((hw >> 6) & 0xf) < 14) {
        const s = (hw >> 10) & 1;
        const j1 = (hw2 >> 13) & 1;
        const j2 = (hw2 >> 11) & 1;
        const imm = (s << 20) | (j2 << 19) | (j1 << 18) | ((hw & 0x3f) << 12) | ((hw2 & 0x7ff) << 1);
        const target = (pc + 4 + signExtend(imm, 21)) >>> 0;
        return {
            pc, size, kind: 'cond_branch', target, nextPc,
            cycles: 1 + cachePenalty,
            takenExtra: 2 + timing.takenBranchPenalty,
            fallsThrough: true,
        };
    }
    // LDMIA.W / POP.W with PC
    if ((hw & 0xffd0) === 0xe890) {
        const n = Math.max(1, popcount16(hw2));
        const isRet = (hw2 & 0x8000) !== 0;
        return {
            pc, size, kind: isRet ? 'return' : 'mem', nextPc,
            cycles: 1 + n * (1 + timing.busContentionPerMemAccess) + (isRet ? 2 + timing.takenBranchPenalty : 0) + cachePenalty,
            fallsThrough: !isRet,
        };
    }
    // SDIV / UDIV
    if (((hw & 0xfff0) === 0xfb90 || (hw & 0xfff0) === 0xfbb0) && (hw2 & 0xf0f0) === 0xf0f0) {
        return { pc, size, kind: 'alu', nextPc, cycles: 12 + cachePenalty, fallsThrough: true };
    }
    // Load / Store 32-bit
    if ((hw & 0xfe00) === 0xf800 || (hw & 0xfe00) === 0xe800 || (hw & 0xff00) === 0xed00) {
        return { pc, size, kind: 'mem', nextPc, cycles: baseMem + cachePenalty, fallsThrough: true };
    }
    return { pc, size, kind: 'alu', nextPc, cycles: 1 + cachePenalty, fallsThrough: true };
}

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
            let inter = new Set(dom.get(ps[0]));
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

function buildStaticCfg(read16, entryPc, range, dynamicEdges, timing, symbols = [], maxInsns = 2048) {
    const funcRange = resolveFunctionBounds(symbols, entryPc, range);
    const insns = new Map();
    const leaders = new Set([entryPc]);
    const worklist = [entryPc];
    const inFunc = (addr) => addr >= funcRange.start && addr + 2 <= funcRange.end;
    const inFlash = (addr) => addr >= range.start && addr + 2 <= range.end;

    while (worklist.length > 0 && insns.size < maxInsns) {
        let pc = worklist.pop();
        while (inFunc(pc) && !insns.has(pc) && insns.size < maxInsns) {
            const inst = decodeThumbInstruction(read16, pc, timing);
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
            if (inst.kind === 'return') break;
            if (inst.kind === 'indirect_branch') {
                for (const edge of dynamicEdges) {
                    if (edge.srcPcNum === pc && inFunc(edge.dstPcNum)) {
                        leaders.add(edge.dstPcNum);
                        worklist.push(edge.dstPcNum);
                    }
                }
                break;
            }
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
        let lastInst = null;
        while (insns.has(pc)) {
            if (pc !== start && leaders.has(pc)) break;
            const inst = insns.get(pc);
            cycles += inst.cycles;
            if (inst.kind === 'call') calls.push(inst.target);
            if (inst.kind === 'indirect_call') indirectCalls.push(pc);
            lastInst = inst;
            if (inst.kind === 'branch' || inst.kind === 'cond_branch' || inst.kind === 'return' || inst.kind === 'indirect_branch') break;
            pc = inst.nextPc;
        }
        const rawEdges = [];
        if (lastInst) {
            if (lastInst.kind === 'branch') {
                if (insns.has(lastInst.target)) {
                    rawEdges.push({ branchPc: lastInst.pc, target: lastInst.target, extra: 0 });
                } else if (!inFunc(lastInst.target) && inFlash(lastInst.target)) {
                    calls.push(lastInst.target); // Out-of-function tail-call
                }
            } else if (lastInst.kind === 'cond_branch') {
                if (insns.has(lastInst.target)) {
                    rawEdges.push({ branchPc: lastInst.pc, target: lastInst.target, extra: lastInst.takenExtra });
                } else if (!inFunc(lastInst.target) && inFlash(lastInst.target)) {
                    calls.push(lastInst.target);
                }
                if (insns.has(lastInst.nextPc)) rawEdges.push({ branchPc: lastInst.pc, target: lastInst.nextPc, extra: 0 });
            } else if (lastInst.kind === 'indirect_branch') {
                for (const edge of dynamicEdges) {
                    if (edge.srcPcNum === lastInst.pc) {
                        if (insns.has(edge.dstPcNum)) rawEdges.push({ branchPc: lastInst.pc, target: edge.dstPcNum, extra: 0 });
                        else if (!inFunc(edge.dstPcNum) && inFlash(edge.dstPcNum)) calls.push(edge.dstPcNum);
                    }
                }
            } else if (lastInst.fallsThrough && insns.has(lastInst.nextPc)) {
                rawEdges.push({ branchPc: lastInst.pc, target: lastInst.nextPc, extra: 0 });
            }
        }
        blocks.set(start, { start, cycles, calls, indirectCalls, rawEdges, succs: [], backEdges: [] });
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

function solveHybridFunctionWcet(read16, entryPc, ctx, callStack = new Set()) {
    const activeExc = ctx.activeExc || 0;
    const cacheKey = `${entryPc}:${activeExc}`;
    if (ctx.cache.has(cacheKey)) return ctx.cache.get(cacheKey);
    if (callStack.has(entryPc)) return { wcetCycles: 0, unboundedLoops: [], blocksAnalyzed: 0 };

    callStack.add(entryPc);
    const cfg = buildStaticCfg(read16, entryPc, ctx.range, ctx.dynamicEdges, ctx.timing, ctx.symbols);
    const isSharedDispatcher = activeExc > 0 && ctx.calleeIsrs && (ctx.calleeIsrs.get(entryPc)?.size || 0) >= 2;
    const memo = new Map();
    const visiting = new Set();
    const unboundedLoops = [];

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
                const sub = solveHybridFunctionWcet(read16, callee, ctx, callStack);
                cost += sub.wcetCycles;
                for (const u of sub.unboundedLoops) unboundedLoops.push(u);
            }
        }
        for (const srcPc of blk.indirectCalls) {
            let maxIndirect = 0;
            for (const edge of ctx.dynamicEdges) {
                if (edge.srcPcNum === srcPc && edge.dstPcNum >= ctx.range.start && edge.dstPcNum < ctx.range.end) {
                    if (calleeBelongsToOtherIsr(edge.dstPcNum)) continue;
                    const sub = solveHybridFunctionWcet(read16, edge.dstPcNum, ctx, callStack);
                    if (sub.wcetCycles > maxIndirect) maxIndirect = sub.wcetCycles;
                    for (const u of sub.unboundedLoops) unboundedLoops.push(u);
                }
            }
            cost += maxIndirect;
        }

        // Apply loop bounds only for verified natural loops (targetPc dominates blockAddr)
        for (const be of blk.backEdges) {
            const key = `${be.branchPc}:${be.targetPc}`;
            const hexBranch = '0x' + be.branchPc.toString(16);
            const hexTarget = '0x' + be.targetPc.toString(16);
            let iters = null;
            if (ctx.loopBounds[hexTarget] != null) iters = ctx.loopBounds[hexTarget];
            else if (ctx.loopBounds[hexBranch] != null) iters = ctx.loopBounds[hexBranch];
            else if (ctx.measuredLoops.has(key)) iters = Math.ceil(ctx.measuredLoops.get(key) * ctx.loopSafetyFactor);
            else {
                unboundedLoops.push({
                    enclosing: resolveSymbol(ctx.symbols, be.targetPc),
                    headerPc: hexTarget,
                    branchPc: hexBranch,
                    boundSource: 'UNBOUNDED',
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
    const result = { wcetCycles, unboundedLoops, blocksAnalyzed: cfg.blocks.size };
    ctx.cache.set(cacheKey, result);
    return result;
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
            deadlineCycles: deadline,
            utilizationPct: deadline > 0 ? Number(((r / deadline) * 100).toFixed(2)) : null,
            schedulable,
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
    const hybridCtx = {
        range: { start: flashBase, end: (flashBase + mcu.memory.flashSize) >>> 0 },
        dynamicEdges,
        measuredLoops,
        calleeIsrs,
        activeExc: 0,
        loopBounds,
        loopSafetyFactor,
        timing,
        symbols,
        cache: new Map(),
    };

    const unboundedMap = new Map();
    const routines = [];
    for (const r of routineMap.values()) {
        hybridCtx.activeExc = r.excNum;
        const hybrid = solveHybridFunctionWcet(read16, r.entryPcNum, hybridCtx);
        const isrOverhead = r.excNum > 0 ? (timing.irqEntryCycles + timing.irqExitCycles) : 0;
        const hybridCycles = Math.max(r.wcetCycles, hybrid.wcetCycles + isrOverhead);
        for (const u of hybrid.unboundedLoops) unboundedMap.set(`${u.branchPc}:${u.headerPc}`, u);
        const maxUs = Number(((r.wcetCycles / clockHz) * 1e6).toFixed(3));
        const hybridUs = Number(((hybridCycles / clockHz) * 1e6).toFixed(3));
        routines.push({
            name: resolveSymbol(symbols, r.entryPcNum),
            entryPc: '0x' + r.entryPcNum.toString(16),
            exception: r.excNum,
            isIsr: r.excNum > 0,
            calls: r.calls,
            bcetCycles: r.bcetCycles,
            wcetCycles: r.wcetCycles,
            hybridWcetCycles: hybridCycles,
            maxSelfCycles: r.maxSelfCycles,
            avgCycles: r.calls > 0 ? Number((r.totalCycles / r.calls).toFixed(1)) : 0,
            wcetUs: maxUs,
            hybridWcetUs: hybridUs,
            deadlinePct: deadlineUs > 0 ? Number(((hybridUs / deadlineUs) * 100).toFixed(2)) : null,
        });
    }
    routines.sort((a, b) => b.hybridWcetCycles - a.hybridWcetCycles);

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

    // Automatic fixed-priority Response-Time Analysis (RTA) from detected ISRs + NVIC priorities
    const isrPeriods = options.isrPeriods || {};
    const rtaTasks = routines
        .filter(r => r.isIsr && r.exception >= 14 && r.calls > 0)
        .map(r => {
            const rawPrio = isrPriorities.has(r.exception) ? isrPriorities.get(r.exception) : 0;
            const normPrio = core <= CORE_ENUM.CORTEX_EMU_CORE_M0PLUS ? (rawPrio >>> 6) : rawPrio;
            const overridePeriod = isrPeriods[r.name] ?? isrPeriods[String(r.exception)] ?? null;
            const periodCycles = overridePeriod != null
                ? overridePeriod
                : Math.max(r.hybridWcetCycles, Math.floor(totalCyclesExecuted / Math.max(1, r.calls)));
            const deadlineCycles = deadlineUs > 0 ? Math.round((deadlineUs / 1e6) * clockHz) : periodCycles;
            return {
                id: `${r.name} (EXC ${r.exception})`,
                exception: r.exception,
                priority: normPrio,
                wcetCycles: r.hybridWcetCycles,
                periodCycles,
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
        rta,
    };
}

function formatWcetReport(report) {
    const lines = [
        `# cortex-emu Hybrid WCET Analysis (${report.mcuName}, ${(report.clockHz / 1e6).toFixed(1)} MHz, ${report.cyclesExecuted.toLocaleString('en-US')} cycles, ${report.passesRun} pass${report.passesRun === 1 ? '' : 'es'})`,
        '',
        `- Timing model: \`${report.timingModel.calibration}\` (WS=${report.timingModel.flashWaitStates}, branch=+${report.timingModel.takenBranchPenalty}, call=+${report.timingModel.callPenalty}, IRQ=${report.timingModel.irqEntryCycles}+${report.timingModel.irqExitCycles})`,
        `- Active VTOR: \`${report.activeVtor}\`, Vectors: ${report.vectorsDetected}, Routines: ${report.routines.length}, Loops: ${report.loops.length}, Unbounded loops: ${report.unboundedLoops.length}, Indirect edges: ${report.indirectEdges.length}, Faults: ${report.faults}`,
        '',
        '## Auto-Detected Routines & ISRs',
        '',
        '| Routine | Entry | Kind | Calls | BCET (cyc) | Measured WCET (cyc) | Hybrid WCET (cyc) | Hybrid WCET (us) |',
        '| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |',
    ];
    for (const r of report.routines) {
        lines.push(`| ${r.name} | \`${r.entryPc}\` | ${r.isIsr ? `EXC ${r.exception}` : 'func'} | ${r.calls} | ${r.bcetCycles} | ${r.wcetCycles} | ${r.hybridWcetCycles} | ${r.hybridWcetUs.toFixed(2)} |`);
    }
    if (report.rta && report.rta.length > 0) {
        lines.push('', '## Automatic ISR Response-Time Analysis (RTA)', '', '| ISR | Priority | WCET (cyc) | Response Time (cyc) | Deadline (cyc) | Schedulable |', '| --- | ---: | ---: | ---: | ---: | --- |');
        for (const t of report.rta) {
            lines.push(`| ${t.id} | ${t.priority} | ${t.wcetCycles} | ${t.responseCycles} | ${t.deadlineCycles} | ${t.schedulable ? 'yes' : 'NO'} |`);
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
    analyzeFirmware,
    parseElf32,
    decodeThumbInstruction,
    buildStaticCfg,
    solveHybridFunctionWcet,
    getTimingModel,
    computeResponseTimeAnalysis,
    formatWcetReport,
};
