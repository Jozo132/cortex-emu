'use strict';

/**
 * General-purpose Context-Sensitive Abstract Interpretation for ARM Thumb-1/Thumb-2 WCET.
 *
 * Implements:
 *   1. 32-bit Interval + Constant abstract domain for r0..r12, explicit APSR flags
 *      (N, Z, C, V), and conservative overlapping-range memory invalidation.
 *   2. Exact Flash literal-pool resolution (LDR rN, [pc, #imm]) and explicitly
 *      declared immutable memory-cell lookup (no heuristic SRAM immutability).
 *   3. Sound branch-condition evaluation (always-taken / never-taken / both) and
 *      path-sensitive edge refinement for infeasible-path elimination.
 *   4. Interprocedural argument propagation (r0..r3) keyed by call-site PC so
 *      multiple calls to the same callee in one basic block stay distinct.
 *   5. Conservative invalidation for unsupported instructions, unknown pointers,
 *      overlapping stores, indirect calls, and interrupt/DMA memory hazards.
 */

const U32_MAX = 0xFFFFFFFF;
const MMIO_START = 0x40000000;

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

function widenVal(prev, next) {
    if (!prev || !next || prev.top || next.top) return topVal();
    const lo = next.lo < prev.lo ? 0 : prev.lo;
    const hi = next.hi > prev.hi ? U32_MAX : prev.hi;
    const memKey = prev.memKey && prev.memKey === next.memKey ? prev.memKey : null;
    return intervalVal(lo, hi, memKey);
}

function topFlags() {
    return { N: null, Z: null, C: null, V: null };
}

function joinFlags(a, b) {
    const fa = a || topFlags();
    const fb = b || topFlags();
    return {
        N: fa.N === fb.N ? fa.N : null,
        Z: fa.Z === fb.Z ? fa.Z : null,
        C: fa.C === fb.C ? fa.C : null,
        V: fa.V === fb.V ? fa.V : null,
    };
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
        flags: topFlags(),
        mem: new Map(), // key -> { addr: number|null, width: number, val: intervalVal }
        cmp: null,      // { lhs, rhs, lhsReg, rhsReg, lhsMemKey } valid ONLY for CMP/SUBS
        nzRel: null,    // { reg, memKey } valid ONLY for N/Z-setting ops (MOVS/TST/etc.)
    };
}

function cloneState(st) {
    const mem = new Map();
    for (const [k, cell] of st.mem.entries()) {
        mem.set(k, { addr: cell.addr, width: cell.width, val: { ...cell.val } });
    }
    return {
        regs: st.regs.map(r => ({ ...r })),
        flags: st.flags ? { ...st.flags } : topFlags(),
        mem,
        cmp: st.cmp ? { ...st.cmp, lhs: { ...st.cmp.lhs }, rhs: { ...st.cmp.rhs } } : null,
        nzRel: st.nzRel ? { ...st.nzRel } : null,
    };
}

function joinState(a, b, widen = false) {
    const regs = new Array(13);
    for (let i = 0; i < 13; i++) {
        regs[i] = widen ? widenVal(a.regs[i], b.regs[i]) : joinVal(a.regs[i], b.regs[i]);
    }
    const mem = new Map();
    for (const [k, ca] of a.mem.entries()) {
        const cb = b.mem.get(k);
        if (cb && ca.addr === cb.addr && ca.width === cb.width) {
            const joined = widen ? widenVal(ca.val, cb.val) : joinVal(ca.val, cb.val);
            if (!joined.top) mem.set(k, { addr: ca.addr, width: ca.width, val: joined });
        }
    }
    return {
        regs,
        flags: joinFlags(a.flags, b.flags),
        mem,
        cmp: null,
        nzRel: null,
    };
}

function stateChanged(prev, next) {
    for (let i = 0; i < 13; i++) {
        if (prev.regs[i].lo !== next.regs[i].lo || prev.regs[i].hi !== next.regs[i].hi || prev.regs[i].top !== next.regs[i].top) return true;
    }
    const pf = prev.flags || topFlags();
    const nf = next.flags || topFlags();
    if (pf.N !== nf.N || pf.Z !== nf.Z || pf.C !== nf.C || pf.V !== nf.V) return true;
    if (prev.mem.size !== next.mem.size) return true;
    for (const [k, ca] of prev.mem.entries()) {
        const cb = next.mem.get(k);
        if (!cb || ca.addr !== cb.addr || ca.width !== cb.width ||
            ca.val.lo !== cb.val.lo || ca.val.hi !== cb.val.hi || ca.val.top !== cb.val.top) return true;
    }
    return false;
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
 * Signed interval bounds for an unsigned 32-bit interval, or null if the
 * unsigned interval straddles the 0x7FFFFFFF -> 0x80000000 sign boundary.
 */
function signedRange(v) {
    if (!v || v.top) return null;
    if (v.hi <= 0x7FFFFFFF) return { lo: v.lo | 0, hi: v.hi | 0 };
    if (v.lo >= 0x80000000) return { lo: v.lo | 0, hi: v.hi | 0 };
    return null;
}

/**
 * Evaluate ARM 4-bit condition code against abstract APSR flags and optional CMP relation.
 * Returns 'always', 'never', or 'both'.
 *
 * Only returns 'always' or 'never' when conservatively guaranteed for ALL concrete
 * states represented by (flags, cmp).
 */
function evaluateCondition(cond, cmpOrState, maybeCmp = null) {
    let flags = null;
    let cmp = null;
    if (cmpOrState && ('flags' in cmpOrState || 'N' in cmpOrState)) {
        if ('flags' in cmpOrState) {
            flags = cmpOrState.flags;
            cmp = cmpOrState.cmp;
        } else {
            flags = cmpOrState;
            cmp = maybeCmp;
        }
    } else {
        // Legacy call signature: evaluateCondition(cond, cmp)
        cmp = cmpOrState;
    }

    // 1. Exact APSR flag evaluation (sound for all flag-setting instructions)
    if (flags) {
        const { N, Z, C, V } = flags;
        switch (cond) {
            case 0x0: if (Z !== null) return Z === 1 ? 'always' : 'never'; break; // EQ
            case 0x1: if (Z !== null) return Z === 0 ? 'always' : 'never'; break; // NE
            case 0x2: if (C !== null) return C === 1 ? 'always' : 'never'; break; // CS/HS
            case 0x3: if (C !== null) return C === 0 ? 'always' : 'never'; break; // CC/LO
            case 0x4: if (N !== null) return N === 1 ? 'always' : 'never'; break; // MI
            case 0x5: if (N !== null) return N === 0 ? 'always' : 'never'; break; // PL
            case 0x6: if (V !== null) return V === 1 ? 'always' : 'never'; break; // VS
            case 0x7: if (V !== null) return V === 0 ? 'always' : 'never'; break; // VC
            case 0x8: // HI: C==1 && Z==0
                if (C === 1 && Z === 0) return 'always';
                if (C === 0 || Z === 1) return 'never';
                break;
            case 0x9: // LS: C==0 || Z==1
                if (C === 0 || Z === 1) return 'always';
                if (C === 1 && Z === 0) return 'never';
                break;
            case 0xa: // GE: N == V
                if (N !== null && V !== null) return N === V ? 'always' : 'never';
                break;
            case 0xb: // LT: N != V
                if (N !== null && V !== null) return N !== V ? 'always' : 'never';
                break;
            case 0xc: // GT: Z==0 && N==V
                if (Z === 1) return 'never';
                if (N !== null && V !== null) {
                    if (N !== V) return 'never';
                    if (Z === 0) return 'always';
                }
                break;
            case 0xd: // LE: Z==1 || N!=V
                if (Z === 1) return 'always';
                if (N !== null && V !== null) {
                    if (N !== V) return 'always';
                    if (Z === 0) return 'never';
                }
                break;
            default:
                return 'both';
        }
    }

    // 2. Relational CMP/SUBS interval evaluation (only when cmp is still valid)
    if (!cmp || !cmp.lhs || !cmp.rhs) return 'both';
    const { lhs, rhs } = cmp;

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
            case 0x6: res = ((((a ^ b) & (a ^ ((a - b) >>> 0))) >>> 31) === 1); break; // VS
            case 0x7: res = ((((a ^ b) & (a ^ ((a - b) >>> 0))) >>> 31) === 0); break; // VC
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
            case 0xa: // GE (signed)
            case 0xb: // LT (signed)
            case 0xc: // GT (signed)
            case 0xd: { // LE (signed)
                const sl = signedRange(lhs);
                const sr = signedRange(rhs);
                if (!sl || !sr) return 'both';
                if (cond === 0xa) {
                    if (sl.lo >= sr.hi) return 'always';
                    if (sl.hi < sr.lo) return 'never';
                } else if (cond === 0xb) {
                    if (sl.hi < sr.lo) return 'always';
                    if (sl.lo >= sr.hi) return 'never';
                } else if (cond === 0xc) {
                    if (sl.lo > sr.hi) return 'always';
                    if (sl.hi <= sr.lo) return 'never';
                } else {
                    if (sl.hi <= sr.lo) return 'always';
                    if (sl.lo > sr.hi) return 'never';
                }
                return 'both';
            }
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
    const effCond = taken ? cond : (cond ^ 1);

    // Refine N/Z-only relation (e.g. after MOVS Rd, Rm) for EQ/NE 0 only
    if (!next.cmp && next.nzRel && (effCond === 0x0 || effCond === 0x1)) {
        const reg = next.nzRel.reg;
        if (reg != null && reg >= 0 && reg < 13) {
            const cur = next.regs[reg];
            let narrowed = null;
            if (effCond === 0x0) narrowed = constVal(0, next.nzRel.memKey);
            else if (!cur.top && cur.lo === 0 && cur.hi > 0) narrowed = intervalVal(1, cur.hi, next.nzRel.memKey);
            if (narrowed) next.regs[reg] = narrowed;
        }
        return next;
    }

    const cmp = next.cmp;
    if (!cmp || !cmp.lhs || !cmp.rhs) return next;

    // Narrow lhs register when rhs is constant (only if lhsReg was not overwritten since CMP)
    if (isConst(cmp.rhs)) {
        const c = cmp.rhs.lo >>> 0;
        let narrowed = null;
        if (effCond === 0x0) { // EQ: lhs == c
            narrowed = constVal(c, cmp.lhsMemKey);
        } else if (effCond === 0x1 && c === 0 && !cmp.lhs.top && cmp.lhs.lo === 0 && cmp.lhs.hi > 0) {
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
            if (cmp.lhsMemKey && next.mem.has(cmp.lhsMemKey)) {
                const cell = next.mem.get(cmp.lhsMemKey);
                next.mem.set(cmp.lhsMemKey, { ...cell, val: { ...narrowed, memKey: cmp.lhsMemKey } });
            }
        }
    }
    return next;
}

function writeReg(state, rd, val) {
    if (rd < 0 || rd >= 13) return;
    state.regs[rd] = val;
    if (state.cmp) {
        if (state.cmp.lhsReg === rd) state.cmp.lhsReg = null;
        if (state.cmp.rhsReg === rd) state.cmp.rhsReg = null;
    }
    if (state.nzRel && state.nzRel.reg === rd) {
        state.nzRel = null;
    }
}

function setNZ(state, val, reg = null) {
    if (isConst(val)) {
        state.flags.N = (val.lo >>> 31) & 1;
        state.flags.Z = val.lo === 0 ? 1 : 0;
    } else if (!val.top) {
        state.flags.N = val.hi < 0x80000000 ? 0 : (val.lo >= 0x80000000 ? 1 : null);
        state.flags.Z = val.lo > 0 ? 0 : null;
    } else {
        state.flags.N = null;
        state.flags.Z = null;
    }
    // Preserve C and V! Clear CMP relation since N/Z were overwritten.
    state.cmp = null;
    state.nzRel = reg != null ? { reg, memKey: val.memKey || null } : null;
}

function setNZCV_Sub(state, lhs, rhs, lhsReg = null, rhsReg = null, lhsMemKey = null) {
    if (isConst(lhs) && isConst(rhs)) {
        const ua = lhs.lo >>> 0;
        const ub = rhs.lo >>> 0;
        const res = (ua - ub) >>> 0;
        state.flags.N = (res >>> 31) & 1;
        state.flags.Z = res === 0 ? 1 : 0;
        state.flags.C = ua >= ub ? 1 : 0;
        state.flags.V = (((ua ^ ub) & (ua ^ res)) >>> 31) & 1;
    } else {
        state.flags.N = null;
        state.flags.Z = (!lhs.top && !rhs.top && (lhs.hi < rhs.lo || rhs.hi < lhs.lo)) ? 0 : null;
        state.flags.C = (!lhs.top && !rhs.top)
            ? (lhs.lo >= rhs.hi ? 1 : (lhs.hi < rhs.lo ? 0 : null))
            : null;
        state.flags.V = null;
    }
    state.cmp = { lhs: { ...lhs }, rhs: { ...rhs }, lhsReg, rhsReg, lhsMemKey };
    state.nzRel = null;
}

function setNZCV_Add(state, lhs, rhs) {
    if (isConst(lhs) && isConst(rhs)) {
        const ua = lhs.lo >>> 0;
        const ub = rhs.lo >>> 0;
        const sum = ua + ub;
        const res = sum >>> 0;
        state.flags.N = (res >>> 31) & 1;
        state.flags.Z = res === 0 ? 1 : 0;
        state.flags.C = sum > U32_MAX ? 1 : 0;
        state.flags.V = ((~(ua ^ ub) & (ua ^ res)) >>> 31) & 1;
    } else {
        state.flags.N = null;
        state.flags.Z = null;
        state.flags.C = (!lhs.top && !rhs.top && (lhs.hi + rhs.hi) <= U32_MAX) ? 0 : null;
        state.flags.V = null;
    }
    state.cmp = null;
    state.nzRel = null;
}

function invalidateAllMutableMemory(state) {
    state.mem.clear();
    if (state.cmp) state.cmp.lhsMemKey = null;
    if (state.nzRel) state.nzRel.memKey = null;
}

function invalidateAllState(state) {
    for (let i = 0; i < 13; i++) state.regs[i] = topVal();
    state.flags = topFlags();
    state.cmp = null;
    state.nzRel = null;
    state.mem.clear();
}

function isVolatileAddress(addr, width, env) {
    const start = addr >>> 0;
    const end = start + width;
    if (start >= MMIO_START) return true;
    if (env.volatileRanges && Array.isArray(env.volatileRanges)) {
        for (const r of env.volatileRanges) {
            if (start < r.end && end > r.start) return true;
        }
    }
    return false;
}

function invalidateOverlappingMemory(state, addr, width) {
    const start = addr >>> 0;
    const end = start + width;
    for (const [k, cell] of [...state.mem.entries()]) {
        if (cell.addr === null) {
            // Symbolic address could alias any concrete store
            state.mem.delete(k);
        } else if (cell.addr < end && (cell.addr + cell.width) > start) {
            state.mem.delete(k);
            if (state.cmp && state.cmp.lhsMemKey === k) state.cmp.lhsMemKey = null;
            if (state.nzRel && state.nzRel.memKey === k) state.nzRel.memKey = null;
        }
    }
}

function storeMemory(state, base, offset, width, val, env) {
    if (isConst(base)) {
        const addr = (base.lo + offset) >>> 0;
        invalidateOverlappingMemory(state, addr, width);
        // Never cache volatile/MMIO/DMA/ISR-hazard stores or stores overlapping explicit constMemory
        if (env.hasInterruptsOrDma || isVolatileAddress(addr, width, env)) return;
        if (env.constMemory && env.constMemory.has(addr)) return;
        const key = '0x' + addr.toString(16);
        let stored = { ...val, memKey: key };
        if (width === 1) {
            if (isConst(stored)) stored = constVal(stored.lo & 0xFF, key);
            else stored = intervalVal(0, 0xFF, key);
        } else if (width === 2) {
            if (isConst(stored)) stored = constVal(stored.lo & 0xFFFF, key);
            else stored = intervalVal(0, 0xFFFF, key);
        }
        state.mem.set(key, { addr, width, val: stored });
    } else {
        // Unknown pointer store: conservatively invalidate ALL mutable memory
        invalidateAllMutableMemory(state);
    }
}

function loadMemory(state, addr, width, signed, read16, inFlash, env) {
    const uAddr = addr >>> 0;
    const key = '0x' + uAddr.toString(16);
    const signExt = (v) => {
        if (!signed) return v >>> 0;
        if (width === 1) return ((v << 24) >> 24) >>> 0;
        if (width === 2) return ((v << 16) >> 16) >>> 0;
        return v >>> 0;
    };
    const readBytesFlash = () => {
        const raw = ((read16(uAddr) & 0xFFFF) | ((read16(uAddr + 2) & 0xFFFF) << 16)) >>> 0;
        const masked = width === 1 ? (raw & 0xFF) : (width === 2 ? (raw & 0xFFFF) : raw);
        return signExt(masked);
    };
    const fallbackRange = () => {
        if (!signed && width === 1) return intervalVal(0, 0xFF, key);
        if (!signed && width === 2) return intervalVal(0, 0xFFFF, key);
        return { ...topVal(), memKey: key };
    };

    // 1. Flash ROM is always immutable
    if (inFlash(uAddr) && inFlash((uAddr + width - 1) >>> 0)) {
        return constVal(readBytesFlash(), key);
    }

    // 2. Explicitly declared immutable memory (auditable provenance)
    if (env.constMemory && width === 4 && env.constMemory.has(uAddr)) {
        return constVal(env.constMemory.get(uAddr) >>> 0, key);
    }

    // 3. Interrupt/DMA hazard or volatile address: cannot trust cached mutable SRAM
    if (env.hasInterruptsOrDma || isVolatileAddress(uAddr, width, env)) {
        return fallbackRange();
    }

    // 4. Cached mutable memory: only hit on exact address & width match
    const cell = state.mem.get(key);
    if (cell && cell.addr === uAddr && cell.width === width) {
        if (signed && isConst(cell.val)) return constVal(signExt(cell.val.lo), key);
        if (!signed) return { ...cell.val, memKey: key };
    }
    return fallbackRange();
}

/**
 * Abstractly execute one Thumb-16 or Thumb-32 instruction on `state`.
 * Returns { size, isCall?, callArgs?, condBranch? }.
 */
function stepThumbAbstract(pc, read16, state, env = {}) {
    const hw = read16(pc) & 0xFFFF;
    const is32 = ((hw & 0xF800) === 0xE800 || (hw & 0xF800) === 0xF000 || (hw & 0xF800) === 0xF800);
    const inFlash = (addr) => env.flashStart != null && env.flashEnd != null && addr >= env.flashStart && addr < env.flashEnd;
    const read32 = (addr) => ((read16(addr) & 0xFFFF) | ((read16(addr + 2) & 0xFFFF) << 16)) >>> 0;

    if (is32) {
        const hw2 = read16(pc + 2) & 0xFFFF;

        // BL (direct call): clobber caller-saved r0..r3, r12, flags, and all mutable memory
        if ((hw & 0xF800) === 0xF000 && (hw2 & 0xD000) === 0xD000) {
            const callArgs = [
                { ...state.regs[0] },
                { ...state.regs[1] },
                { ...state.regs[2] },
                { ...state.regs[3] },
            ];
            for (let r = 0; r < 4; r++) writeReg(state, r, topVal());
            writeReg(state, 12, topVal());
            state.flags = topFlags();
            state.cmp = null;
            state.nzRel = null;
            invalidateAllMutableMemory(state);
            return { size: 4, isCall: true, callArgs };
        }

        // B.W (unconditional 32-bit branch): no state change
        if ((hw & 0xF800) === 0xF000 && (hw2 & 0xD000) === 0x9000) {
            return { size: 4 };
        }

        // B<cond>.W (conditional 32-bit branch, cond < 14)
        if ((hw & 0xF800) === 0xF000 && (hw2 & 0xD000) === 0x8000) {
            const cond = (hw >>> 6) & 0xF;
            if (cond < 14) {
                const s = (hw >>> 10) & 1;
                const j1 = (hw2 >>> 13) & 1;
                const j2 = (hw2 >>> 11) & 1;
                let imm = (s << 20) | (j2 << 19) | (j1 << 18) | ((hw & 0x3F) << 12) | ((hw2 & 0x7FF) << 1);
                if (s) imm |= 0xFFE00000;
                const target = (pc + 4 + (imm | 0)) >>> 0;
                const evalResult = evaluateCondition(cond, state);
                return { size: 4, condBranch: { cond, target, evalResult } };
            }
        }

        // MOVW Rd, #imm16 (T3 encoding: 11110 i 100100 imm4 | 0 imm3 Rd imm8)
        if ((hw & 0xFBF0) === 0xF240 && (hw2 & 0x8000) === 0) {
            const i = (hw >>> 10) & 1;
            const imm4 = hw & 0xF;
            const imm3 = (hw2 >>> 12) & 7;
            const rd = (hw2 >>> 8) & 0xF;
            const imm8 = hw2 & 0xFF;
            const imm16 = (imm4 << 12) | (i << 11) | (imm3 << 8) | imm8;
            writeReg(state, rd, constVal(imm16));
            return { size: 4 };
        }

        // MOVT Rd, #imm16 (T1 encoding: 11110 i 101100 imm4 | 0 imm3 Rd imm8)
        if ((hw & 0xFBF0) === 0xF2C0 && (hw2 & 0x8000) === 0) {
            const i = (hw >>> 10) & 1;
            const imm4 = hw & 0xF;
            const imm3 = (hw2 >>> 12) & 7;
            const rd = (hw2 >>> 8) & 0xF;
            const imm8 = hw2 & 0xFF;
            const imm16 = (imm4 << 12) | (i << 11) | (imm3 << 8) | imm8;
            if (rd < 13 && isConst(state.regs[rd])) {
                writeReg(state, rd, constVal((((imm16 << 16) | (state.regs[rd].lo & 0xFFFF)) >>> 0)));
            } else {
                writeReg(state, rd, topVal());
            }
            return { size: 4 };
        }

        // Any other Thumb-32 instruction: conservatively invalidate ALL registers, flags, and mutable memory
        invalidateAllState(state);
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
            // MOVS Rd, Rm: sets N, Z; preserves C, V
            const res = { ...src };
            writeReg(state, rd, res);
            setNZ(state, res, rd);
        } else if (isConst(src)) {
            const u = src.lo >>> 0;
            let v;
            let carry;
            if (sub === 0) {
                v = (u << imm5) >>> 0;
                carry = (u >>> (32 - imm5)) & 1;
            } else if (sub === 1) {
                const shift = imm5 === 0 ? 32 : imm5;
                v = shift === 32 ? 0 : (u >>> shift) >>> 0;
                carry = (u >>> (shift - 1)) & 1;
            } else {
                const shift = imm5 === 0 ? 32 : imm5;
                v = (shift === 32 ? ((u | 0) >> 31) : ((u | 0) >> shift)) >>> 0;
                carry = (u >>> (shift - 1)) & 1;
            }
            const res = constVal(v);
            writeReg(state, rd, res);
            setNZ(state, res, rd);
            state.flags.C = carry; // shift > 0 updates C, preserves V
        } else {
            let res = topVal();
            if (!src.top) {
                if (sub === 0 && src.hi <= (U32_MAX >>> imm5)) {
                    res = intervalVal((src.lo << imm5) >>> 0, (src.hi << imm5) >>> 0);
                } else if (sub === 1) {
                    res = imm5 === 0 ? constVal(0) : intervalVal(src.lo >>> imm5, src.hi >>> imm5);
                }
            }
            writeReg(state, rd, res);
            setNZ(state, res, rd);
            state.flags.C = null; // shift > 0 clobbers C, preserves V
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
        let res;
        if (isConst(lhs) && isConst(rhs)) {
            res = constVal(isSub ? ((lhs.lo - rhs.lo) >>> 0) : ((lhs.lo + rhs.lo) >>> 0));
        } else if (!lhs.top && !rhs.top) {
            if (isSub && lhs.lo >= rhs.hi) res = intervalVal(lhs.lo - rhs.hi, lhs.hi - rhs.lo);
            else if (!isSub && (lhs.hi + rhs.hi) <= U32_MAX) res = intervalVal(lhs.lo + rhs.lo, lhs.hi + rhs.hi);
            else res = topVal();
        } else {
            res = topVal();
        }
        writeReg(state, rd, res);
        if (isSub) setNZCV_Sub(state, lhs, rhs, null, null, null);
        else setNZCV_Add(state, lhs, rhs);
        return { size: 2 };
    }

    // 3. MOVS / CMP / ADDS / SUBS Rd/Rn, #imm8 (001xx)
    if ((hw & 0xE000) === 0x2000) {
        const sub = (hw >>> 11) & 3;
        const reg = (hw >>> 8) & 7;
        const imm8 = hw & 0xFF;
        if (sub === 0) { // MOVS Rd, #imm8: sets N, Z; PRESERVES C, V!
            const res = constVal(imm8);
            writeReg(state, reg, res);
            setNZ(state, res, reg);
        } else if (sub === 1) { // CMP Rn, #imm8
            const lhs = state.regs[reg];
            setNZCV_Sub(state, lhs, constVal(imm8), reg, null, lhs.memKey);
        } else if (sub === 2) { // ADDS Rd, #imm8
            const lhs = state.regs[reg];
            const rhs = constVal(imm8);
            let res;
            if (isConst(lhs)) res = constVal((lhs.lo + imm8) >>> 0);
            else if (!lhs.top && (lhs.hi + imm8) <= U32_MAX) res = intervalVal(lhs.lo + imm8, lhs.hi + imm8);
            else res = topVal();
            writeReg(state, reg, res);
            setNZCV_Add(state, lhs, rhs);
        } else { // SUBS Rd, #imm8
            const lhs = state.regs[reg];
            const rhs = constVal(imm8);
            let res;
            if (isConst(lhs)) res = constVal((lhs.lo - imm8) >>> 0);
            else if (!lhs.top && lhs.lo >= imm8) res = intervalVal(lhs.lo - imm8, lhs.hi - imm8);
            else res = topVal();
            writeReg(state, reg, res);
            setNZCV_Sub(state, lhs, rhs, null, null, null);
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
        switch (aluOp) {
            case 0x0: { // ANDS: N, Z; preserve C, V
                let res = topVal();
                if (isConst(a) && isConst(b)) res = constVal((a.lo & b.lo) >>> 0);
                else if (isConst(b)) res = intervalVal(0, Math.min(a.hi, b.lo));
                else if (isConst(a)) res = intervalVal(0, Math.min(b.hi, a.lo));
                writeReg(state, rdn, res);
                setNZ(state, res, rdn);
                break;
            }
            case 0x1: { // EORS: N, Z; preserve C, V
                const res = (isConst(a) && isConst(b)) ? constVal((a.lo ^ b.lo) >>> 0) : topVal();
                writeReg(state, rdn, res);
                setNZ(state, res, rdn);
                break;
            }
            case 0x2: // LSLS Rdn, Rm
            case 0x3: // LSRS Rdn, Rm
            case 0x4: // ASRS Rdn, Rm
            case 0x7: { // RORS Rdn, Rm
                if (isConst(a) && isConst(b)) {
                    const u = a.lo >>> 0;
                    const s = b.lo & 0xFF;
                    let v = u;
                    let carry = state.flags.C;
                    if (s > 0) {
                        if (aluOp === 0x2) {
                            v = s >= 32 ? 0 : (u << s) >>> 0;
                            carry = s > 32 ? 0 : ((u >>> (32 - s)) & 1);
                        } else if (aluOp === 0x3) {
                            v = s >= 32 ? 0 : (u >>> s) >>> 0;
                            carry = s > 32 ? 0 : ((u >>> (s - 1)) & 1);
                        } else if (aluOp === 0x4) {
                            v = s >= 32 ? (((u | 0) >> 31) >>> 0) : (((u | 0) >> s) >>> 0);
                            carry = s >= 32 ? ((u >>> 31) & 1) : ((u >>> (s - 1)) & 1);
                        } else {
                            const r = s & 31;
                            v = r === 0 ? u : (((u >>> r) | (u << (32 - r))) >>> 0);
                            carry = (v >>> 31) & 1;
                        }
                    }
                    const res = constVal(v);
                    writeReg(state, rdn, res);
                    setNZ(state, res, rdn);
                    state.flags.C = carry;
                } else {
                    writeReg(state, rdn, topVal());
                    setNZ(state, topVal(), rdn);
                    state.flags.C = null;
                }
                break;
            }
            case 0x5: { // ADCS
                if (isConst(a) && isConst(b) && state.flags.C !== null) {
                    const sum = (a.lo >>> 0) + (b.lo >>> 0) + state.flags.C;
                    const res = sum >>> 0;
                    writeReg(state, rdn, constVal(res));
                    state.flags.N = (res >>> 31) & 1;
                    state.flags.Z = res === 0 ? 1 : 0;
                    state.flags.C = sum > U32_MAX ? 1 : 0;
                    state.flags.V = ((~((a.lo >>> 0) ^ (b.lo >>> 0)) & ((a.lo >>> 0) ^ res)) >>> 31) & 1;
                    state.cmp = null;
                    state.nzRel = null;
                } else {
                    writeReg(state, rdn, topVal());
                    state.flags = topFlags();
                    state.cmp = null;
                    state.nzRel = null;
                }
                break;
            }
            case 0x6: { // SBCS
                if (isConst(a) && isConst(b) && state.flags.C !== null) {
                    const ua = a.lo >>> 0;
                    const ub = b.lo >>> 0;
                    const sum = ua + ((~ub) >>> 0) + state.flags.C;
                    const res = sum >>> 0;
                    writeReg(state, rdn, constVal(res));
                    state.flags.N = (res >>> 31) & 1;
                    state.flags.Z = res === 0 ? 1 : 0;
                    state.flags.C = sum > U32_MAX ? 1 : 0;
                    state.flags.V = (((ua ^ ub) & (ua ^ res)) >>> 31) & 1;
                    state.cmp = null;
                    state.nzRel = null;
                } else {
                    writeReg(state, rdn, topVal());
                    state.flags = topFlags();
                    state.cmp = null;
                    state.nzRel = null;
                }
                break;
            }
            case 0x8: { // TST Rn, Rm: sets N, Z; preserves C, V; does not write Rn
                const res = (isConst(a) && isConst(b)) ? constVal((a.lo & b.lo) >>> 0) : topVal();
                setNZ(state, res, null);
                break;
            }
            case 0x9: { // RSBS Rd, Rn, #0 (NEGS)
                const res = isConst(b) ? constVal((0 - b.lo) >>> 0) : topVal();
                writeReg(state, rdn, res);
                setNZCV_Sub(state, constVal(0), b, null, null, null);
                break;
            }
            case 0xA: // CMP Rn, Rm
                setNZCV_Sub(state, a, b, rdn, rm, a.memKey);
                break;
            case 0xB: // CMN Rn, Rm
                setNZCV_Add(state, a, b);
                break;
            case 0xC: { // ORRS: N, Z; preserve C, V
                const res = (isConst(a) && isConst(b)) ? constVal((a.lo | b.lo) >>> 0) : topVal();
                writeReg(state, rdn, res);
                setNZ(state, res, rdn);
                break;
            }
            case 0xD: { // MULS: N, Z; preserve C, V
                const res = (isConst(a) && isConst(b)) ? constVal(Math.imul(a.lo, b.lo) >>> 0) : topVal();
                writeReg(state, rdn, res);
                setNZ(state, res, rdn);
                break;
            }
            case 0xE: { // BICS: N, Z; preserve C, V
                const res = (isConst(a) && isConst(b)) ? constVal((a.lo & ~b.lo) >>> 0) : topVal();
                writeReg(state, rdn, res);
                setNZ(state, res, rdn);
                break;
            }
            case 0xF: { // MVNS: N, Z; preserve C, V
                const res = isConst(b) ? constVal((~b.lo) >>> 0) : topVal();
                writeReg(state, rdn, res);
                setNZ(state, res, rdn);
                break;
            }
        }
        return { size: 2 };
    }

    // 5. Special data & branch exchange (010001): ADD/CMP/MOV hi-reg, BX/BLX
    if (op6 === 0x11) {
        const sub = (hw >>> 8) & 3;
        const dn = (hw >>> 7) & 1;
        const rm = (hw >>> 3) & 0xF;
        const rdn = (dn << 3) | (hw & 7);
        if (sub === 2) { // MOV Rd, Rm (does not touch flags)
            if (rdn < 13) {
                writeReg(state, rdn, rm < 13 ? { ...state.regs[rm] } : topVal());
            }
        } else if (sub === 1) { // CMP Rn, Rm
            if (rdn < 13 && rm < 13) {
                setNZCV_Sub(state, state.regs[rdn], state.regs[rm], rdn, rm, state.regs[rdn].memKey);
            } else {
                state.flags = topFlags();
                state.cmp = null;
                state.nzRel = null;
            }
        } else if (sub === 0) { // ADD Rd, Rm (does not touch flags)
            if (rdn < 13) {
                if (rm < 13 && isConst(state.regs[rdn]) && isConst(state.regs[rm])) {
                    writeReg(state, rdn, constVal((state.regs[rdn].lo + state.regs[rm].lo) >>> 0));
                } else {
                    writeReg(state, rdn, topVal());
                }
            }
        } else if (sub === 3 && ((hw >>> 7) & 1) === 1) { // BLX Rm (indirect call)
            for (let r = 0; r < 4; r++) writeReg(state, r, topVal());
            writeReg(state, 12, topVal());
            state.flags = topFlags();
            state.cmp = null;
            state.nzRel = null;
            invalidateAllMutableMemory(state);
        }
        return { size: 2 };
    }

    // 6. LDR Rt, [PC, #imm8*4] (01001) — Flash literal pool load
    if (op5 === 0x09) {
        const rt = (hw >>> 8) & 7;
        const imm8 = hw & 0xFF;
        const litAddr = (((pc + 4) & ~3) + (imm8 << 2)) >>> 0;
        if (inFlash(litAddr) && inFlash((litAddr + 3) >>> 0)) {
            writeReg(state, rt, constVal(read32(litAddr)));
        } else {
            writeReg(state, rt, topVal());
        }
        return { size: 2 };
    }

    // 7. Register-offset STR/LDR (0101xxx): STR, STRH, STRB, LDRSB, LDR, LDRH, LDRB, LDRSH
    if (op4 === 0x5) {
        const sub = (hw >>> 9) & 7;
        const rm = (hw >>> 6) & 7;
        const rn = (hw >>> 3) & 7;
        const rt = hw & 7;
        const base = state.regs[rn];
        const idx = state.regs[rm];
        if (sub <= 2) {
            // STR (0), STRH (1), STRB (2)
            const width = sub === 0 ? 4 : (sub === 1 ? 2 : 1);
            if (isConst(base) && isConst(idx)) {
                storeMemory(state, base, idx.lo, width, state.regs[rt], env);
            } else {
                invalidateAllMutableMemory(state);
            }
        } else {
            // LDRSB (3), LDR (4), LDRH (5), LDRB (6), LDRSH (7)
            const width = sub === 4 ? 4 : ((sub === 5 || sub === 7) ? 2 : 1);
            const signed = (sub === 3 || sub === 7);
            if (isConst(base) && isConst(idx)) {
                const addr = (base.lo + idx.lo) >>> 0;
                writeReg(state, rt, loadMemory(state, addr, width, signed, read16, inFlash, env));
            } else {
                const val = (!signed && width === 1) ? intervalVal(0, 0xFF)
                    : ((!signed && width === 2) ? intervalVal(0, 0xFFFF) : topVal());
                writeReg(state, rt, val);
            }
        }
        return { size: 2 };
    }

    // 8. STR/LDR immediate word (0110x) & byte (0111x) & halfword (1000x)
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
                writeReg(state, rt, loadMemory(state, addr, width, false, read16, inFlash, env));
            } else {
                const val = width === 1 ? intervalVal(0, 0xFF)
                    : (width === 2 ? intervalVal(0, 0xFFFF) : topVal());
                writeReg(state, rt, val);
            }
        } else {
            storeMemory(state, base, offset, width, state.regs[rt], env);
        }
        return { size: 2 };
    }

    // 9. LDR/STR SP-relative (1001x)
    if (op4 === 0x9) {
        const isLoad = ((hw >>> 11) & 1) === 1;
        const rt = (hw >>> 8) & 7;
        if (isLoad) writeReg(state, rt, topVal());
        else invalidateAllMutableMemory(state); // stack pointer unknown; could alias pointer to stack
        return { size: 2 };
    }

    // 10. ADR Rd, label (10100) / ADD Rd, SP, #imm8*4 (10101)
    if (op4 === 0xA) {
        const isSp = ((hw >>> 11) & 1) === 1;
        const rd = (hw >>> 8) & 7;
        const imm8 = hw & 0xFF;
        if (!isSp) {
            const addr = (((pc + 4) & ~3) + (imm8 << 2)) >>> 0;
            writeReg(state, rd, constVal(addr));
        } else {
            writeReg(state, rd, topVal());
        }
        return { size: 2 };
    }

    // 11. Miscellaneous 16-bit instructions (1011)
    if (op4 === 0xB) {
        // ADD/SUB SP, #imm7*4 (1011 0000)
        if ((hw & 0xFF00) === 0xB000) return { size: 2 };

        // CBZ / CBNZ (1011 x0x1): branch if Rn == 0 / Rn != 0 (does not touch flags)
        if ((hw & 0xF500) === 0xB100) {
            const isNonZero = ((hw >>> 11) & 1) === 1;
            const i = (hw >>> 9) & 1;
            const imm5 = (hw >>> 3) & 0x1F;
            const rn = hw & 7;
            const target = (pc + 4 + ((i << 6) | (imm5 << 1))) >>> 0;
            const v = state.regs[rn];
            let evalResult = 'both';
            if (isConst(v)) evalResult = ((v.lo !== 0) === isNonZero) ? 'always' : 'never';
            else if (!v.top && v.lo > 0) evalResult = isNonZero ? 'always' : 'never';
            return { size: 2, condBranch: { cond: isNonZero ? 0x1 : 0x0, target, evalResult, cbzReg: rn } };
        }

        // SXTH / SXTB / UXTH / UXTB (1011 0010)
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
                writeReg(state, rd, constVal(v));
            } else {
                writeReg(state, rd, sub === 3 ? intervalVal(0, 0xFF) : (sub === 2 ? intervalVal(0, 0xFFFF) : topVal()));
            }
            return { size: 2 };
        }

        // PUSH / POP (1011 x10 x)
        if ((hw & 0xF600) === 0xB400) {
            const isPop = ((hw >>> 11) & 1) === 1;
            if (isPop) {
                for (let r = 0; r < 8; r++) {
                    if (hw & (1 << r)) writeReg(state, r, topVal());
                }
            }
            return { size: 2 };
        }

        // CPSIE / CPSID (1011 0110)
        if ((hw & 0xFFE8) === 0xB660) {
            invalidateAllMutableMemory(state);
            return { size: 2 };
        }

        // REV / REV16 / REVSH (1011 1010)
        if ((hw & 0xFF00) === 0xBA00) {
            const rd = hw & 7;
            writeReg(state, rd, topVal());
            return { size: 2 };
        }

        // BKPT (1011 1110)
        if ((hw & 0xFF00) === 0xBE00) return { size: 2 };

        // Hints: NOP/YIELD/WFE/WFI/SEV (1011 1111 xxxx 0000)
        if ((hw & 0xFF0F) === 0xBF00) return { size: 2 };

        // IT block or other misc instruction: conservatively invalidate all state
        invalidateAllState(state);
        return { size: 2 };
    }

    // 12. STMIA / LDMIA (1100 0/1 Rn reglist)
    if (op4 === 0xC) {
        const isLoad = ((hw >>> 11) & 1) === 1;
        const rn = (hw >>> 8) & 7;
        const list = hw & 0xFF;
        let count = 0;
        for (let r = 0; r < 8; r++) if (list & (1 << r)) count++;
        if (isLoad) {
            for (let r = 0; r < 8; r++) {
                if (list & (1 << r)) writeReg(state, r, topVal());
            }
            if (!(list & (1 << rn))) {
                const base = state.regs[rn];
                writeReg(state, rn, isConst(base) ? constVal((base.lo + count * 4) >>> 0) : topVal());
            }
        } else {
            invalidateAllMutableMemory(state);
            const base = state.regs[rn];
            writeReg(state, rn, isConst(base) ? constVal((base.lo + count * 4) >>> 0) : topVal());
        }
        return { size: 2 };
    }

    // 13. Conditional branch B<cond> (1101 cccc imm8, cond < 14), UDF (14), SVC (15)
    if (op4 === 0xD) {
        const cond = (hw >>> 8) & 0xF;
        if (cond < 14) {
            let imm = (hw & 0xFF) << 1;
            if (imm & 0x100) imm |= 0xFFFFFE00;
            const target = (pc + 4 + (imm | 0)) >>> 0;
            const evalResult = evaluateCondition(cond, state);
            return { size: 2, condBranch: { cond, target, evalResult } };
        }
        if (cond === 15) { // SVC: clobber caller-saved, flags, mutable memory
            for (let r = 0; r < 4; r++) writeReg(state, r, topVal());
            writeReg(state, 12, topVal());
            state.flags = topFlags();
            state.cmp = null;
            state.nzRel = null;
            invalidateAllMutableMemory(state);
        }
        return { size: 2 };
    }

    // 14. Unconditional branch B (11100 imm11)
    if (op5 === 0x1C) {
        return { size: 2 };
    }

    // Fallback for any unrecognized instruction: conservatively invalidate all state
    invalidateAllState(state);
    return { size: 2 };
}

/**
 * Run abstract interpretation over a single basic block starting at `block.start`
 * with incoming `entryState`, returning:
 *   - `outState`: state after the block
 *   - `callArgsByCallSite`: Map<callSitePc, argRegs> for direct calls inside the block
 *   - `prunedTargets`: Set<targetPc> of provably infeasible outgoing branch targets
 *   - `edgeStates`: Map<targetPc, refinedState> for feasible outgoing edges
 */
function analyzeBlockAbstract(block, read16, entryState, env = {}) {
    const st = cloneState(entryState);
    const callArgsByCallSite = new Map();
    const prunedTargets = new Set();
    const edgeStates = new Map();

    const insnPcs = block.insnPcs || [];
    for (let i = 0; i < insnPcs.length; i++) {
        const pc = insnPcs[i];
        const preCallArgs = (block.callTargetByPc && block.callTargetByPc.has(pc))
            ? [{ ...st.regs[0] }, { ...st.regs[1] }, { ...st.regs[2] }, { ...st.regs[3] }]
            : null;
        const info = stepThumbAbstract(pc, read16, st, env);
        if (block.callTargetByPc && block.callTargetByPc.has(pc)) {
            callArgsByCallSite.set(pc, info.callArgs || preCallArgs);
        }
        if (info.condBranch) {
            const { cond, target, evalResult, cbzReg } = info.condBranch;
            const fallThrough = (pc + info.size) >>> 0;
            const refine = (taken) => {
                if (cbzReg != null) {
                    const next = cloneState(st);
                    const isZeroEdge = (cond === 0x0) ? taken : !taken;
                    if (isZeroEdge) next.regs[cbzReg] = constVal(0);
                    else if (!next.regs[cbzReg].top && next.regs[cbzReg].lo === 0 && next.regs[cbzReg].hi > 0) {
                        next.regs[cbzReg] = intervalVal(1, next.regs[cbzReg].hi);
                    }
                    return next;
                }
                return refineStateOnBranch(st, cond, taken);
            };
            if (evalResult === 'always') {
                prunedTargets.add(fallThrough);
                edgeStates.set(target, refine(true));
            } else if (evalResult === 'never') {
                prunedTargets.add(target);
                edgeStates.set(fallThrough, refine(false));
            } else {
                edgeStates.set(target, refine(true));
                edgeStates.set(fallThrough, refine(false));
            }
        }
    }

    return { outState: st, callArgsByCallSite, prunedTargets, edgeStates };
}

/**
 * Conservatively return bitmask of registers r0..r12 potentially written by a
 * Thumb-16 instruction, or -1 for any instruction with complex/unknown writes.
 */
function writtenRegsMaskThumb16(hw) {
    const is32 = ((hw & 0xF800) === 0xE800 || (hw & 0xF800) === 0xF000 || (hw & 0xF800) === 0xF800);
    if (is32) return -1;
    const op6 = (hw >>> 10) & 0x3F;
    const op5 = (hw >>> 11) & 0x1F;
    const op4 = (hw >>> 12) & 0x0F;
    if ((hw & 0xE000) === 0x0000) return 1 << (hw & 7); // LSL/LSR/ASR/ADD/SUB imm3/reg
    if ((hw & 0xE000) === 0x2000) {
        const sub = (hw >>> 11) & 3;
        return sub === 1 ? 0 : (1 << ((hw >>> 8) & 7)); // CMP writes no reg; MOV/ADD/SUB writes Rd
    }
    if (op6 === 0x10) {
        const aluOp = (hw >>> 6) & 0xF;
        return (aluOp === 0x8 || aluOp === 0xA || aluOp === 0xB) ? 0 : (1 << (hw & 7));
    }
    if (op6 === 0x11) {
        const sub = (hw >>> 8) & 3;
        if (sub === 1) return 0; // CMP hi
        if (sub === 3) return ((hw >>> 7) & 1) ? -1 : 0; // BLX clobbers caller-saved, BX writes none
        const dn = (hw >>> 7) & 1;
        const rdn = (dn << 3) | (hw & 7);
        return rdn < 13 ? (1 << rdn) : 0;
    }
    if (op5 === 0x09) return 1 << ((hw >>> 8) & 7); // LDR literal
    if (op4 === 0x5) return (((hw >>> 9) & 7) <= 2) ? 0 : (1 << (hw & 7)); // reg-offset STR/LDR
    if (op4 === 0x6 || op4 === 0x7 || op4 === 0x8) return ((hw >>> 11) & 1) ? (1 << (hw & 7)) : 0;
    if (op4 === 0x9) return ((hw >>> 11) & 1) ? (1 << ((hw >>> 8) & 7)) : 0;
    if (op4 === 0xA) return 1 << ((hw >>> 8) & 7);
    if (op4 === 0xB) {
        if ((hw & 0xFF00) === 0xB000) return 0; // ADD/SUB SP
        if ((hw & 0xFF00) === 0xB200 || (hw & 0xFF00) === 0xBA00) return 1 << (hw & 7);
        if ((hw & 0xFE00) === 0xB400) return 0; // PUSH
        if ((hw & 0xFF0F) === 0xBF00 || (hw & 0xFF00) === 0xBE00) return 0; // NOP/BKPT
        return -1;
    }
    if (op4 === 0xD) return ((hw >>> 8) & 0xF) < 14 ? 0 : -1;
    if (op5 === 0x1C) return 0; // B
    return -1;
}

function clobbersFlagsThumb16(hw) {
    const op6 = (hw >>> 10) & 0x3F;
    const op4 = (hw >>> 12) & 0x0F;
    if ((hw & 0xE000) === 0x0000 || (hw & 0xE000) === 0x2000 || op6 === 0x10) return true;
    if (op6 === 0x11 && ((hw >>> 8) & 3) === 1) return true;
    if (op4 === 0xD && ((hw >>> 8) & 0xF) >= 14) return true;
    return false;
}

/**
 * Generic, architecture-pure Thumb-16 structural loop-bound prover.
 *
 * Proves conservative upper bounds for natural loops with:
 *   1. Call-site / operand-bounded countdown loops (SUBS rK, #step; BNE/BGT/BHI)
 *   2. Call-site / operand-bounded count-up loops (ADDS rK, #step; CMP rK, #lim/rLim; BCC/BLS/BNE/BLT)
 *   3. Generic bit-width-bounded shift / restoring-division loops (LSRS/LSLS rK, rK, #s; BNE/BCS)
 *
 * Returns Map<`${branchPc}:${targetPc}`, { bound: number, reason: string }>.
 */
function inferLoopBounds(cfg, read16, preLoopStates) {
    const proven = new Map();
    if (!cfg || !cfg.loopsByHeader || !read16) return proven;

    for (const [headerPc, bes] of cfg.loopsByHeader.entries()) {
        if (!Array.isArray(bes) || bes.length !== 1) continue;
        const be = bes[0];
        const body = be.body;
        if (!body) continue;
        const latch = cfg.blocks.get(be.backNode);
        if (!latch || !latch.insnPcs || latch.insnPcs.length < 2) continue;

        const brHw = read16(be.branchPc) & 0xFFFF;
        if (((brHw >>> 12) & 0xF) !== 0xD) continue; // must be B<cond>
        const cond = (brHw >>> 8) & 0xF;
        if (cond >= 14) continue;

        // Collect write counts for r0..r7 across all instructions in the loop body
        const writeCount = new Int32Array(8);
        let hasUnknownOrCall = false;
        let hasCall = false;
        for (const bAddr of body) {
            const b = cfg.blocks.get(bAddr);
            if (!b || !b.insnPcs) { hasUnknownOrCall = true; break; }
            if ((b.calls && b.calls.length > 0) || (b.indirectCalls && b.indirectCalls.length > 0)) {
                hasCall = true;
            }
            for (const pc of b.insnPcs) {
                const hw = read16(pc) & 0xFFFF;
                const mask = writtenRegsMaskThumb16(hw);
                if (mask < 0) {
                    // Calls (BL) are 32-bit; allow callee-saved r4..r7 if only BL
                    const isBl = (hw & 0xF800) === 0xF000 && ((read16(pc + 2) & 0xD000) === 0xD000);
                    if (isBl) {
                        for (let r = 0; r < 4; r++) writeCount[r] += 2;
                    } else {
                        hasUnknownOrCall = true;
                        break;
                    }
                } else {
                    for (let r = 0; r < 8; r++) {
                        if (mask & (1 << r)) writeCount[r]++;
                    }
                }
            }
            if (hasUnknownOrCall) break;
        }
        if (hasUnknownOrCall) continue;

        const preSt = preLoopStates ? preLoopStates.get(headerPc) : null;
        const key = `${be.branchPc}:${be.targetPc}`;
        const insns = latch.insnPcs;
        const brIdx = insns.length - 1;

        // Find the last flag-setting instruction before the branch in the latch block
        let flagIdx = -1;
        for (let i = brIdx - 1; i >= 0; i--) {
            const hw = read16(insns[i]) & 0xFFFF;
            if (clobbersFlagsThumb16(hw)) { flagIdx = i; break; }
        }
        if (flagIdx < 0) continue;
        const flagHw = read16(insns[flagIdx]) & 0xFFFF;

        // Pattern 1: Generic bit-shift / restoring-division loop: LSLS/LSRS rK, rK, #s; BNE/BCS
        if ((flagHw & 0xF000) === 0x0000) {
            const sub = (flagHw >>> 11) & 1; // 0 = LSLS, 1 = LSRS
            const imm5 = (flagHw >>> 6) & 0x1F;
            const rm = (flagHw >>> 3) & 7;
            const rd = flagHw & 7;
            const shift = sub === 1 ? (imm5 === 0 ? 32 : imm5) : imm5;
            if (rd === rm && shift > 0 && writeCount[rd] === 1 && (!hasCall || rd >= 4)) {
                if (cond === 0x1 || cond === 0x2) { // BNE (rK != 0) or BCS (carry out)
                    let maxBits = 32;
                    if (sub === 1 && preSt && !preSt.regs[rd].top && preSt.regs[rd].hi > 0) {
                        maxBits = 32 - Math.clz32(preSt.regs[rd].hi >>> 0);
                    }
                    const bound = Math.max(1, Math.ceil(maxBits / shift));
                    proven.set(key, {
                        bound,
                        reason: `bit-shift(r${rd},${sub ? 'LSRS' : 'LSLS'}#${shift},bits<=${maxBits})`,
                    });
                    continue;
                }
            }
        }

        // Pattern 2: Countdown loop: SUBS rK, #step (or SUBS rK, rK, #imm3); BNE / BGT / BHI
        let subReg = -1, subStep = 0;
        if ((flagHw & 0xF800) === 0x3800) { // SUBS rK, #imm8
            subReg = (flagHw >>> 8) & 7;
            subStep = flagHw & 0xFF;
        } else if ((flagHw & 0xFE00) === 0x1E00) { // SUBS Rd, Rn, #imm3
            const rd = flagHw & 7, rn = (flagHw >>> 3) & 7;
            if (rd === rn) { subReg = rd; subStep = (flagHw >>> 6) & 7; }
        }
        if (subReg >= 0 && subStep > 0 && writeCount[subReg] === 1 && (!hasCall || subReg >= 4) && preSt) {
            const init = preSt.regs[subReg];
            if (!init.top && init.hi > 0) {
                const safeBne = (cond === 0x1 && init.lo >= 1 && (subStep === 1 || (init.lo === init.hi && (init.hi % subStep) === 0)));
                const safeBgt = (cond === 0xC && init.hi <= 0x7FFFFFFF);
                const safeBhi = (cond === 0x8 && init.lo >= subStep);
                if (safeBne || safeBgt || safeBhi) {
                    const bound = Math.max(1, Math.ceil(init.hi / subStep));
                    proven.set(key, {
                        bound,
                        reason: `countdown(r${subReg} in [${init.lo}..${init.hi}], step=${subStep})`,
                    });
                    continue;
                }
            }
        }

        // Pattern 3: Count-up loop: ADDS rK, #step; CMP rK, #lim / CMP rK, rLim; BCC / BLS / BNE / BLT
        let cmpReg = -1, limHi = null;
        if ((flagHw & 0xF800) === 0x2800) { // CMP rK, #imm8
            cmpReg = (flagHw >>> 8) & 7;
            limHi = flagHw & 0xFF;
        } else if ((flagHw & 0xFFC0) === 0x4280) { // CMP rK, rLim
            cmpReg = flagHw & 7;
            const rLim = (flagHw >>> 3) & 7;
            if (writeCount[rLim] === 0 && (!hasCall || rLim >= 4) && preSt && !preSt.regs[rLim].top) {
                limHi = preSt.regs[rLim].hi;
            }
        }
        if (cmpReg >= 0 && limHi !== null && writeCount[cmpReg] === 1 && (!hasCall || cmpReg >= 4) && preSt) {
            const init = preSt.regs[cmpReg];
            // Locate the ADDS rK, #step immediately preceding CMP in the latch block
            let addStep = 0;
            for (let i = flagIdx - 1; i >= 0; i--) {
                const ahw = read16(insns[i]) & 0xFFFF;
                if ((ahw & 0xF800) === 0x3000 && ((ahw >>> 8) & 7) === cmpReg) {
                    addStep = ahw & 0xFF; break;
                }
                if ((ahw & 0xFE00) === 0x1C00 && (ahw & 7) === cmpReg && ((ahw >>> 3) & 7) === cmpReg) {
                    addStep = (ahw >>> 6) & 7; break;
                }
            }
            if (addStep > 0 && !init.top && limHi <= U32_MAX - addStep) {
                const safeBcc = (cond === 0x3);
                const safeBls = (cond === 0x9);
                const safeBlt = (cond === 0xB && limHi <= 0x7FFFFFFF - addStep && init.hi <= 0x7FFFFFFF);
                const safeBne = (cond === 0x1 && addStep === 1 && init.hi <= limHi);
                if (safeBcc || safeBls || safeBlt || safeBne) {
                    const span = Math.max(0, limHi - init.lo + (safeBls ? 1 : 0));
                    const bound = Math.max(1, Math.ceil(span / addStep));
                    proven.set(key, {
                        bound,
                        reason: `countup(r${cmpReg} in [${init.lo}..${init.hi}] -> <=${limHi}, step=${addStep})`,
                    });
                    continue;
                }
            }
        }
    }

    return proven;
}

/**
 * Build an explicitly declared immutable memory map with auditable provenance.
 *
 * Heuristic SRAM immutability inference is intentionally disabled: only addresses
 * explicitly declared in `explicitConstMemory` are included.
 */
function buildConstMemoryMap(_read16, explicitConstMemory = null) {
    const map = new Map();
    if (explicitConstMemory instanceof Map) {
        for (const [k, v] of explicitConstMemory.entries()) {
            const addr = Number(k) >>> 0;
            if (Number.isFinite(addr)) map.set(addr, v >>> 0);
        }
    } else if (explicitConstMemory && typeof explicitConstMemory === 'object') {
        for (const [k, v] of Object.entries(explicitConstMemory)) {
            const addr = Number.parseInt(k, 16) >>> 0;
            if (Number.isFinite(addr)) map.set(addr, v >>> 0);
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
    widenVal,
    topFlags,
    joinFlags,
    createInitialState,
    cloneState,
    joinState,
    stateChanged,
    stateContextKey,
    evaluateCondition,
    refineStateOnBranch,
    stepThumbAbstract,
    analyzeBlockAbstract,
    inferLoopBounds,
    buildConstMemoryMap,
};
