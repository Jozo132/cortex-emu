'use strict';

/**
 * General-purpose Context-Sensitive Abstract Interpretation for ARM Thumb-1/Thumb-2 WCET.
 *
 * Implements:
 *   1. 32-bit Interval + Constant abstract domain for r0..r12 and symbolic memory cells.
 *   2. Exact Flash literal-pool resolution (LDR rN, [pc, #imm]) and verified-immutable
 *      memory-cell lookup (e.g. initialized peripheral handle Instance pointers).
 *   3. Branch-condition evaluation (always-taken / never-taken / feasible) and
 *      path-sensitive edge refinement for infeasible-path elimination.
 *   4. Interprocedural argument propagation (r0..r3) across direct calls with
 *      compact context keys for context-sensitive memoization.
 */

const U32_MAX = 0xFFFFFFFF;

function topVal() {
    return { lo: 0, hi: U32_MAX, top: true, memKey: null };
}

function constVal(v, memKey = null) {
    const u = v >>> 0;
    return { lo: u, hi: u, top: false, memKey };
}

function intervalVal(lo, hi, memKey = null) {
    const a = lo >>> 0;
    const b = hi >>> 0;
    if (a > b) return topVal();
    return { lo: a, hi: b, top: a === 0 && b === U32_MAX, memKey };
}

function isConst(v) {
    return Boolean(v && !v.top && v.lo === v.hi);
}

function joinVal(a, b) {
    if (!a || !b || a.top || b.top) return topVal();
    const lo = Math.min(a.lo, b.lo) >>> 0;
    const hi = Math.max(a.hi, b.hi) >>> 0;
    const memKey = a.memKey && a.memKey === b.memKey ? a.memKey : null;
    return intervalVal(lo, hi, memKey);
}

function createInitialState(argRegs = null) {
    const regs = new Array(13);
    for (let i = 0; i < 13; i++) regs[i] = topVal();
    if (argRegs) {
        for (let i = 0; i < 4; i++) {
            if (argRegs[i]) regs[i] = { ...argRegs[i] };
        }
    }
    return {
        regs,
        mem: new Map(), // symbolic memKey (e.g. "0x2000077c" or "r4+0") -> intervalVal
        cmp: null,      // { lhs, rhs, lhsReg, rhsReg, lhsMemKey }
    };
}

function cloneState(st) {
    return {
        regs: st.regs.map(r => ({ ...r })),
        mem: new Map([...st.mem.entries()].map(([k, v]) => [k, { ...v }])),
        cmp: st.cmp ? { ...st.cmp, lhs: { ...st.cmp.lhs }, rhs: { ...st.cmp.rhs } } : null,
    };
}

function stateContextKey(argRegs) {
    if (!argRegs) return '';
    const parts = [];
    for (let i = 0; i < 4; i++) {
        const v = argRegs[i];
        if (!v || v.top) parts.push('*');
        else if (v.lo === v.hi) parts.push('0x' + v.lo.toString(16));
        else parts.push(`[${v.lo.toString(16)}..${v.hi.toString(16)}]`);
    }
    return parts.every(p => p === '*') ? '' : parts.join(',');
}

function toI32(u) {
    return (u | 0);
}

/**
 * Evaluate ARM 4-bit condition code against last cmp (lhs - rhs).
 * Returns 'always', 'never', or 'both'.
 */
function evaluateCondition(cond, cmp) {
    if (!cmp || !cmp.lhs || !cmp.rhs) return 'both';
    const { lhs, rhs } = cmp;

    // Exact constant evaluation
    if (isConst(lhs) && isConst(rhs)) {
        const a = lhs.lo >>> 0;
        const b = rhs.lo >>> 0;
        const sa = toI32(a);
        const sb = toI32(b);
        let res = null;
        switch (cond) {
            case 0x0: res = (a === b); break;       // EQ
            case 0x1: res = (a !== b); break;       // NE
            case 0x2: res = (a >= b); break;        // CS/HS
            case 0x3: res = (a < b); break;         // CC/LO
            case 0x4: res = (((a - b) | 0) < 0); break;  // MI
            case 0x5: res = (((a - b) | 0) >= 0); break; // PL
            case 0x8: res = (a > b); break;         // HI
            case 0x9: res = (a <= b); break;        // LS
            case 0xa: res = (sa >= sb); break;      // GE
            case 0xb: res = (sa < sb); break;       // LT
            case 0xc: res = (sa > sb); break;       // GT
            case 0xd: res = (sa <= sb); break;      // LE
            default: return 'both';
        }
        return res ? 'always' : 'never';
    }

    // Disjoint unsigned interval evaluation for EQ / NE / HI / LS / CS / CC
    if (!lhs.top && !rhs.top) {
        const disjoint = lhs.hi < rhs.lo || rhs.hi < lhs.lo;
        switch (cond) {
            case 0x0: return disjoint ? 'never' : 'both';  // EQ
            case 0x1: return disjoint ? 'always' : 'both'; // NE
            case 0x2: // CS/HS (a >= b)
                if (lhs.lo >= rhs.hi) return 'always';
                if (lhs.hi < rhs.lo) return 'never';
                return 'both';
            case 0x3: // CC/LO (a < b)
                if (lhs.hi < rhs.lo) return 'always';
                if (lhs.lo >= rhs.hi) return 'never';
                return 'both';
            case 0x8: // HI (a > b)
                if (lhs.lo > rhs.hi) return 'always';
                if (lhs.hi <= rhs.lo) return 'never';
                return 'both';
            case 0x9: // LS (a <= b)
                if (lhs.hi <= rhs.lo) return 'always';
                if (lhs.lo > rhs.hi) return 'never';
                return 'both';
            default:
                return 'both';
        }
    }

    return 'both';
}

/**
 * Refine abstract state along taken or fall-through branch edge.
 */
function refineStateOnBranch(state, cond, taken) {
    const next = cloneState(state);
    const cmp = next.cmp;
    if (!cmp || !cmp.lhs || !cmp.rhs) return next;

    // Effective condition along this edge
    const effCond = taken ? cond : (cond ^ 1);

    // Narrow lhs register and its backing symbolic memory cell when rhs is constant
    if (isConst(cmp.rhs)) {
        const c = cmp.rhs.lo >>> 0;
        let narrowed = null;
        if (effCond === 0x0) { // EQ: lhs == c
            narrowed = constVal(c, cmp.lhsMemKey);
        } else if (effCond === 0x1 && c === 0 && !cmp.lhs.top && cmp.lhs.lo === 0 && cmp.lhs.hi > 0) {
            // NE 0 on [0, hi] -> [1, hi]
            narrowed = intervalVal(1, cmp.lhs.hi, cmp.lhsMemKey);
        } else if (effCond === 0x3 && c > 0) { // CC/LO: lhs < c
            const hi = Math.min(cmp.lhs.hi, (c - 1) >>> 0);
            if (cmp.lhs.lo <= hi) narrowed = intervalVal(cmp.lhs.lo, hi, cmp.lhsMemKey);
        } else if (effCond === 0x9) { // LS: lhs <= c
            const hi = Math.min(cmp.lhs.hi, c);
            if (cmp.lhs.lo <= hi) narrowed = intervalVal(cmp.lhs.lo, hi, cmp.lhsMemKey);
        } else if (effCond === 0x2) { // CS/HS: lhs >= c
            const lo = Math.max(cmp.lhs.lo, c);
            if (lo <= cmp.lhs.hi) narrowed = intervalVal(lo, cmp.lhs.hi, cmp.lhsMemKey);
        } else if (effCond === 0x8 && c < U32_MAX) { // HI: lhs > c
            const lo = Math.max(cmp.lhs.lo, (c + 1) >>> 0);
            if (lo <= cmp.lhs.hi) narrowed = intervalVal(lo, cmp.lhs.hi, cmp.lhsMemKey);
        }
        if (narrowed) {
            if (cmp.lhsReg != null && cmp.lhsReg >= 0 && cmp.lhsReg < 13) {
                next.regs[cmp.lhsReg] = narrowed;
            }
            if (cmp.lhsMemKey) {
                next.mem.set(cmp.lhsMemKey, { ...narrowed, memKey: cmp.lhsMemKey });
            }
        }
    }
    return next;
}

/**
 * Abstractly execute one Thumb-16 or Thumb-32 instruction on `state`.
 * Returns { condBranch?: { cond, target, evalResult } } when instruction is a conditional branch.
 */
function stepThumbAbstract(pc, read16, state, env = {}) {
    const hw = read16(pc) & 0xFFFF;
    const is32 = ((hw & 0xF800) === 0xE800 || (hw & 0xF800) === 0xF000 || (hw & 0xF800) === 0xF800);
    const read32 = (addr) => ((read16(addr) & 0xFFFF) | ((read16(addr + 2) & 0xFFFF) << 16)) >>> 0;
    const inFlash = (addr) => env.flashStart != null && env.flashEnd != null && addr >= env.flashStart && addr < env.flashEnd;

    const lookupMem = (addr, widthBytes) => {
        const key = '0x' + (addr >>> 0).toString(16);
        if (state.mem.has(key)) {
            return { ...state.mem.get(key), memKey: key };
        }
        if (inFlash(addr)) {
            let v = read32(addr);
            if (widthBytes === 1) v &= 0xFF;
            else if (widthBytes === 2) v &= 0xFFFF;
            return constVal(v, key);
        }
        if (env.constMemory && env.constMemory.has(addr >>> 0)) {
            let v = env.constMemory.get(addr >>> 0) >>> 0;
            if (widthBytes === 1) v &= 0xFF;
            else if (widthBytes === 2) v &= 0xFFFF;
            return constVal(v, key);
        }
        if (widthBytes === 1) return intervalVal(0, 0xFF, key);
        if (widthBytes === 2) return intervalVal(0, 0xFFFF, key);
        return { ...topVal(), memKey: key };
    };

    if (is32) {
        const hw2 = read16(pc + 2) & 0xFFFF;
        // BL (direct call): clobber caller-saved r0..r3, r12; preserve callee-saved r4..r11
        if ((hw & 0xF800) === 0xF000 && (hw2 & 0xD000) === 0xD000) {
            const callArgs = [
                { ...state.regs[0] },
                { ...state.regs[1] },
                { ...state.regs[2] },
                { ...state.regs[3] },
            ];
            for (let r = 0; r < 4; r++) state.regs[r] = topVal();
            state.regs[12] = topVal();
            state.cmp = null;
            // Conservative: drop non-immutable SRAM bindings across calls
            for (const [k] of [...state.mem.entries()]) {
                const num = Number.parseInt(k, 16);
                if (!Number.isFinite(num) || !(env.constMemory && env.constMemory.has(num >>> 0))) {
                    state.mem.delete(k);
                }
            }
            return { size: 4, isCall: true, callArgs };
        }
        // Other 32-bit Thumb instructions: conservatively invalidate cmp
        state.cmp = null;
        return { size: 4 };
    }

    // 16-bit Thumb instructions
    const op6 = (hw >>> 10) & 0x3F;
    const op5 = (hw >>> 11) & 0x1F;
    const op4 = (hw >>> 12) & 0x0F;

    // 1. LSLS/LSRS/ASRS Rd, Rm, #imm5 (000 00/01/10)
    if ((hw & 0xE000) === 0x0000 && op5 !== 3) {
        const sub = (hw >>> 11) & 3;
        const imm5 = (hw >>> 6) & 0x1F;
        const rm = (hw >>> 3) & 7;
        const rd = hw & 7;
        const src = state.regs[rm];
        if (sub === 0 && imm5 === 0) {
            // MOVS Rd, Rm
            state.regs[rd] = { ...src };
            state.cmp = { lhs: state.regs[rd], rhs: constVal(0), lhsReg: rd, rhsReg: null, lhsMemKey: src.memKey };
        } else if (isConst(src)) {
            let v = src.lo >>> 0;
            if (sub === 0) v = (v << imm5) >>> 0;
            else if (sub === 1) v = (imm5 === 0 ? 0 : (v >>> imm5)) >>> 0;
            else v = (imm5 === 0 ? ((v | 0) >> 31) : ((v | 0) >> imm5)) >>> 0;
            state.regs[rd] = constVal(v);
            state.cmp = { lhs: state.regs[rd], rhs: constVal(0), lhsReg: rd, rhsReg: null, lhsMemKey: null };
        } else {
            state.regs[rd] = topVal();
            state.cmp = null;
        }
        return { size: 2 };
    }

    // 2. ADDS/SUBS Rd, Rn, Rm/#imm3 (00011)
    if (op5 === 0x03) {
        const isImm = ((hw >>> 10) & 1) === 1;
        const isSub = ((hw >>> 9) & 1) === 1;
        const rn = (hw >>> 3) & 7;
        const rd = hw & 7;
        const lhs = state.regs[rn];
        const rhs = isImm ? constVal((hw >>> 6) & 7) : state.regs[(hw >>> 6) & 7];
        if (isConst(lhs) && isConst(rhs)) {
            const v = isSub ? ((lhs.lo - rhs.lo) >>> 0) : ((lhs.lo + rhs.lo) >>> 0);
            state.regs[rd] = constVal(v);
            state.cmp = { lhs: state.regs[rd], rhs: constVal(0), lhsReg: rd, rhsReg: null, lhsMemKey: null };
        } else {
            state.regs[rd] = topVal();
            state.cmp = null;
        }
        return { size: 2 };
    }

    // 3. MOVS / CMP / ADDS / SUBS Rd/Rn, #imm8 (001xx)
    if ((hw & 0xE000) === 0x2000) {
        const sub = (hw >>> 11) & 3;
        const reg = (hw >>> 8) & 7;
        const imm8 = hw & 0xFF;
        if (sub === 0) { // MOVS Rd, #imm8
            state.regs[reg] = constVal(imm8);
            state.cmp = { lhs: state.regs[reg], rhs: constVal(0), lhsReg: reg, rhsReg: null, lhsMemKey: null };
        } else if (sub === 1) { // CMP Rn, #imm8
            state.cmp = { lhs: { ...state.regs[reg] }, rhs: constVal(imm8), lhsReg: reg, rhsReg: null, lhsMemKey: state.regs[reg].memKey };
        } else if (sub === 2) { // ADDS Rd, #imm8
            if (isConst(state.regs[reg])) state.regs[reg] = constVal((state.regs[reg].lo + imm8) >>> 0);
            else state.regs[reg] = topVal();
            state.cmp = null;
        } else { // SUBS Rd, #imm8
            if (isConst(state.regs[reg])) state.regs[reg] = constVal((state.regs[reg].lo - imm8) >>> 0);
            else state.regs[reg] = topVal();
            state.cmp = null;
        }
        return { size: 2 };
    }

    // 4. ALU register operations (010000)
    if (op6 === 0x10) {
        const aluOp = (hw >>> 6) & 0xF;
        const rm = (hw >>> 3) & 7;
        const rdn = hw & 7;
        const a = state.regs[rdn];
        const b = state.regs[rm];
        if (aluOp === 0xA) { // CMP Rn, Rm
            state.cmp = { lhs: { ...a }, rhs: { ...b }, lhsReg: rdn, rhsReg: rm, lhsMemKey: a.memKey };
        } else if (aluOp === 0x8) { // TST Rn, Rm
            if (isConst(a) && isConst(b)) {
                state.cmp = { lhs: constVal((a.lo & b.lo) >>> 0), rhs: constVal(0), lhsReg: null, rhsReg: null, lhsMemKey: null };
            } else {
                state.cmp = null;
            }
        } else if (isConst(a) && isConst(b)) {
            let v = null;
            if (aluOp === 0x0) v = (a.lo & b.lo) >>> 0;       // ANDS
            else if (aluOp === 0x1) v = (a.lo ^ b.lo) >>> 0;  // EORS
            else if (aluOp === 0x9) v = (-b.lo) >>> 0;        // NEGS
            else if (aluOp === 0xC) v = (a.lo | b.lo) >>> 0;  // ORRS
            else if (aluOp === 0xE) v = (a.lo & ~b.lo) >>> 0; // BICS
            else if (aluOp === 0xF) v = (~b.lo) >>> 0;        // MVNS
            state.regs[rdn] = v != null ? constVal(v) : topVal();
            state.cmp = null;
        } else {
            if (aluOp !== 0xB) state.regs[rdn] = topVal();
            state.cmp = null;
        }
        return { size: 2 };
    }

    // 5. Special data & branch exchange (010001): ADD/CMP/MOV hi-reg, BX/BLX
    if (op6 === 0x11) {
        const sub = (hw >>> 8) & 3;
        const dn = (hw >>> 7) & 1;
        const rm = (hw >>> 3) & 0xF;
        const rdn = (dn << 3) | (hw & 7);
        if (sub === 2) { // MOV Rd, Rm
            if (rdn < 13 && rm < 13) state.regs[rdn] = { ...state.regs[rm] };
            else if (rdn < 13) state.regs[rdn] = topVal();
        } else if (sub === 1) { // CMP Rn, Rm
            if (rdn < 13 && rm < 13) {
                state.cmp = { lhs: { ...state.regs[rdn] }, rhs: { ...state.regs[rm] }, lhsReg: rdn, rhsReg: rm, lhsMemKey: state.regs[rdn].memKey };
            } else {
                state.cmp = null;
            }
        } else if (sub === 0) { // ADD Rd, Rm
            if (rdn < 13) {
                if (rm < 13 && isConst(state.regs[rdn]) && isConst(state.regs[rm])) {
                    state.regs[rdn] = constVal((state.regs[rdn].lo + state.regs[rm].lo) >>> 0);
                } else {
                    state.regs[rdn] = topVal();
                }
            }
        } else if (sub === 3 && ((hw >>> 7) & 1) === 1) { // BLX Rm
            for (let r = 0; r < 4; r++) state.regs[r] = topVal();
            state.regs[12] = topVal();
            state.cmp = null;
        }
        return { size: 2 };
    }

    // 6. LDR Rt, [PC, #imm8*4] (01001) — literal pool constant load!
    if (op5 === 0x09) {
        const rt = (hw >>> 8) & 7;
        const imm8 = hw & 0xFF;
        const litAddr = (((pc + 4) & ~3) + (imm8 << 2)) >>> 0;
        const val = read32(litAddr);
        state.regs[rt] = constVal(val);
        return { size: 2 };
    }

    // 7. STR/LDR immediate word (0110x) & byte (0111x) & halfword (1000x)
    if (op4 === 0x6 || op4 === 0x7 || op4 === 0x8) {
        const isLoad = ((hw >>> 11) & 1) === 1;
        const imm5 = (hw >>> 6) & 0x1F;
        const rn = (hw >>> 3) & 7;
        const rt = hw & 7;
        const width = op4 === 0x6 ? 4 : (op4 === 0x7 ? 1 : 2);
        const offset = imm5 * width;
        const base = state.regs[rn];
        if (isLoad) {
            if (isConst(base)) {
                const addr = (base.lo + offset) >>> 0;
                state.regs[rt] = lookupMem(addr, width);
            } else {
                const symKey = `r${rn}+${offset}`;
                if (state.mem.has(symKey)) {
                    state.regs[rt] = { ...state.mem.get(symKey), memKey: symKey };
                } else {
                    state.regs[rt] = width === 1 ? intervalVal(0, 0xFF, symKey)
                        : (width === 2 ? intervalVal(0, 0xFFFF, symKey) : { ...topVal(), memKey: symKey });
                }
            }
        } else {
            // Store: update exact address or invalidate non-immutable symbolic entries
            if (isConst(base)) {
                const addr = (base.lo + offset) >>> 0;
                const key = '0x' + addr.toString(16);
                let v = { ...state.regs[rt], memKey: key };
                if (width === 1 && isConst(v)) v = constVal(v.lo & 0xFF, key);
                else if (width === 2 && isConst(v)) v = constVal(v.lo & 0xFFFF, key);
                state.mem.set(key, v);
            } else {
                const symKey = `r${rn}+${offset}`;
                state.mem.set(symKey, { ...state.regs[rt], memKey: symKey });
            }
        }
        return { size: 2 };
    }

    // 8. Conditional branch B<cond> (1101 cccc imm8, cond < 14)
    if (op4 === 0xD) {
        const cond = (hw >>> 8) & 0xF;
        if (cond < 14) {
            let imm = (hw & 0xFF) << 1;
            if (imm & 0x100) imm |= 0xFFFFFE00;
            const target = (pc + 4 + (imm | 0)) >>> 0;
            const evalResult = evaluateCondition(cond, state.cmp);
            return { size: 2, condBranch: { cond, target, evalResult } };
        }
        return { size: 2 };
    }

    // 9. PUSH / POP (1011 x10 x) — preserve register tracking conservatively
    if ((hw & 0xF600) === 0xB400) {
        const isPop = ((hw >>> 11) & 1) === 1;
        if (isPop) {
            for (let r = 0; r < 8; r++) {
                if (hw & (1 << r)) state.regs[r] = topVal();
            }
        }
        return { size: 2 };
    }

    // 10. LDR/STR SP-relative (1001x)
    if (op4 === 0x9) {
        const isLoad = ((hw >>> 11) & 1) === 1;
        const rt = (hw >>> 8) & 7;
        if (isLoad) state.regs[rt] = topVal();
        return { size: 2 };
    }

    // 11. UXTB / UXTH / SXTB / SXTH (1011 0010)
    if ((hw & 0xFF00) === 0xB200) {
        const sub = (hw >>> 6) & 3;
        const rm = (hw >>> 3) & 7;
        const rd = hw & 7;
        const src = state.regs[rm];
        if (isConst(src)) {
            let v = src.lo >>> 0;
            if (sub === 2) v = v & 0xFFFF;
            else if (sub === 3) v = v & 0xFF;
            else if (sub === 0) v = ((v << 16) >> 16) >>> 0;
            else v = ((v << 24) >> 24) >>> 0;
            state.regs[rd] = constVal(v);
        } else {
            state.regs[rd] = sub === 3 ? intervalVal(0, 0xFF) : (sub === 2 ? intervalVal(0, 0xFFFF) : topVal());
        }
        return { size: 2 };
    }

    return { size: 2 };
}

/**
 * Run abstract interpretation over a single basic block starting at `blockAddr`
 * with incoming `entryState`, returning:
 *   - `outState`: state after the block
 *   - `callArgsByTarget`: Map<targetPc, argRegs> for direct calls inside the block
 *   - `prunedTargets`: Set<targetPc> of provably infeasible outgoing branch targets
 *   - `edgeStates`: Map<targetPc, refinedState> for feasible outgoing edges
 */
function analyzeBlockAbstract(block, read16, entryState, env = {}) {
    const st = cloneState(entryState);
    const callArgsByTarget = new Map();
    const prunedTargets = new Set();
    const edgeStates = new Map();

    const insnPcs = block.insnPcs || [];
    for (let i = 0; i < insnPcs.length; i++) {
        const pc = insnPcs[i];
        const info = stepThumbAbstract(pc, read16, st, env);
        if (info.isCall && info.callArgs && block.callTargetByPc && block.callTargetByPc.has(pc)) {
            callArgsByTarget.set(block.callTargetByPc.get(pc), info.callArgs);
        }
        if (info.condBranch) {
            const { cond, target, evalResult } = info.condBranch;
            const fallThrough = (pc + info.size) >>> 0;
            if (evalResult === 'always') {
                prunedTargets.add(fallThrough);
                edgeStates.set(target, refineStateOnBranch(st, cond, true));
            } else if (evalResult === 'never') {
                prunedTargets.add(target);
                edgeStates.set(fallThrough, refineStateOnBranch(st, cond, false));
            } else {
                edgeStates.set(target, refineStateOnBranch(st, cond, true));
                edgeStates.set(fallThrough, refineStateOnBranch(st, cond, false));
            }
        }
    }

    return { outState: st, callArgsByTarget, prunedTargets, edgeStates };
}

/**
 * Auto-detect verified-immutable peripheral handle Instance pointers in SRAM.
 * A 32-bit SRAM cell `addr` is included only if:
 *   1. Its post-init value lies in the STM32/Cortex-M peripheral MMIO range (0x40000000..0x5FFFFFFF).
 *   2. It is explicitly listed in `immutableAddrs` OR referenced as the base address of a
 *      global handle struct passed directly from an ISR vector wrapper (e.g. `LDR r0, [pc, #imm]`).
 */
function buildConstMemoryMap(read16, explicitConstMemory = null, sramBase = 0x20000000, sramSize = 0, isrEntryPcs = []) {
    const map = new Map();
    if (explicitConstMemory && typeof explicitConstMemory === 'object') {
        for (const [k, v] of Object.entries(explicitConstMemory)) {
            const addr = Number.parseInt(k, 16) >>> 0;
            if (Number.isFinite(addr)) map.set(addr, v >>> 0);
        }
    }
    if (!read16 || sramSize <= 0 || !Array.isArray(isrEntryPcs) || isrEntryPcs.length === 0) {
        return map;
    }
    const read32 = (addr) => ((read16(addr) & 0xFFFF) | ((read16(addr + 2) & 0xFFFF) << 16)) >>> 0;
    const sramEnd = (sramBase + sramSize) >>> 0;

    // Scan each ISR entry wrapper's first 8 instructions for `LDR r0, [pc, #imm]` loading a
    // peripheral handle pointer in SRAM whose first word (offset 0, e.g. htim->Instance) is a
    // valid MMIO peripheral base address (0x40000000..0x5FFFFFFF).
    for (const entryPc of isrEntryPcs) {
        let pc = entryPc >>> 0;
        for (let step = 0; step < 8; step++) {
            const hw = read16(pc) & 0xFFFF;
            if (((hw >>> 11) & 0x1F) === 0x09) { // LDR Rt, [PC, #imm8*4]
                const imm8 = hw & 0xFF;
                const litAddr = (((pc + 4) & ~3) + (imm8 << 2)) >>> 0;
                const ptr = read32(litAddr);
                if (ptr >= sramBase && (ptr + 4) <= sramEnd && (ptr & 3) === 0) {
                    const firstWord = read32(ptr);
                    if (firstWord >= 0x40000000 && firstWord < 0x60000000 && (firstWord & 0xFF) === 0) {
                        if (!map.has(ptr)) map.set(ptr, firstWord);
                    }
                }
            }
            const is32 = ((hw & 0xF800) === 0xE800 || (hw & 0xF800) === 0xF000 || (hw & 0xF800) === 0xF800);
            pc = (pc + (is32 ? 4 : 2)) >>> 0;
        }
    }
    return map;
}

module.exports = {
    topVal,
    constVal,
    intervalVal,
    isConst,
    joinVal,
    createInitialState,
    cloneState,
    stateContextKey,
    evaluateCondition,
    refineStateOnBranch,
    stepThumbAbstract,
    analyzeBlockAbstract,
    buildConstMemoryMap,
};
