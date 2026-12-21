'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const absInt = require('../scripts/wcet-absint.cjs');
const engine = require('../scripts/wcet-engine.cjs');

const BASE = 0x08000000;

function makeFlash(words16, extraWords32 = []) {
    const buf = Buffer.alloc(Math.max(0x100, words16.length * 2 + extraWords32.length * 4 + 16), 0);
    for (let i = 0; i < words16.length; i++) buf.writeUInt16LE(words16[i] & 0xFFFF, i * 2);
    for (const [off, val] of extraWords32) buf.writeUInt32LE(val >>> 0, off);
    const read16 = (addr) => {
        const off = (addr >>> 0) - BASE;
        return (off >= 0 && off + 1 < buf.length) ? buf.readUInt16LE(off) : 0;
    };
    return { buf, read16, env: { read16, flashStart: BASE, flashEnd: BASE + buf.length, constMemory: new Map(), hasInterruptsOrDma: false } };
}

function concreteEvalCond(cond, flags) {
    const { N, Z, C, V } = flags;
    switch (cond) {
        case 0x0: return Z === 1;
        case 0x1: return Z === 0;
        case 0x2: return C === 1;
        case 0x3: return C === 0;
        case 0x4: return N === 1;
        case 0x5: return N === 0;
        case 0x6: return V === 1;
        case 0x7: return V === 0;
        case 0x8: return C === 1 && Z === 0;
        case 0x9: return C === 0 || Z === 1;
        case 0xa: return N === V;
        case 0xb: return N !== V;
        case 0xc: return Z === 0 && N === V;
        case 0xd: return Z === 1 || N !== V;
        default: return true;
    }
}

function concreteStepThumb16(hw, regs, flags) {
    const op6 = (hw >>> 10) & 0x3F;
    const op5 = (hw >>> 11) & 0x1F;
    const op4 = (hw >>> 12) & 0x0F;
    const setNZ = (v) => { flags.N = (v >>> 31) & 1; flags.Z = v === 0 ? 1 : 0; };
    const setSub = (a, b) => {
        const ua = a >>> 0, ub = b >>> 0, res = (ua - ub) >>> 0;
        setNZ(res);
        flags.C = ua >= ub ? 1 : 0;
        flags.V = (((ua ^ ub) & (ua ^ res)) >>> 31) & 1;
        return res;
    };
    const setAdd = (a, b) => {
        const ua = a >>> 0, ub = b >>> 0, sum = ua + ub, res = sum >>> 0;
        setNZ(res);
        flags.C = sum > 0xFFFFFFFF ? 1 : 0;
        flags.V = ((~(ua ^ ub) & (ua ^ res)) >>> 31) & 1;
        return res;
    };

    if ((hw & 0xE000) === 0x0000 && op5 !== 3) {
        const sub = (hw >>> 11) & 3, imm5 = (hw >>> 6) & 0x1F, rm = (hw >>> 3) & 7, rd = hw & 7;
        const u = regs[rm] >>> 0;
        if (sub === 0 && imm5 === 0) {
            regs[rd] = u; setNZ(u);
        } else if (sub === 0) {
            flags.C = (u >>> (32 - imm5)) & 1;
            regs[rd] = (u << imm5) >>> 0; setNZ(regs[rd]);
        } else if (sub === 1) {
            const s = imm5 === 0 ? 32 : imm5;
            flags.C = (u >>> (s - 1)) & 1;
            regs[rd] = s === 32 ? 0 : (u >>> s) >>> 0; setNZ(regs[rd]);
        } else {
            const s = imm5 === 0 ? 32 : imm5;
            flags.C = (u >>> (s - 1)) & 1;
            regs[rd] = (s === 32 ? ((u | 0) >> 31) : ((u | 0) >> s)) >>> 0; setNZ(regs[rd]);
        }
        return;
    }
    if (op5 === 0x03) {
        const isImm = ((hw >>> 10) & 1) === 1, isSub = ((hw >>> 9) & 1) === 1;
        const rn = (hw >>> 3) & 7, rd = hw & 7;
        const rhs = isImm ? ((hw >>> 6) & 7) : regs[(hw >>> 6) & 7];
        regs[rd] = isSub ? setSub(regs[rn], rhs) : setAdd(regs[rn], rhs);
        return;
    }
    if ((hw & 0xE000) === 0x2000) {
        const sub = (hw >>> 11) & 3, reg = (hw >>> 8) & 7, imm8 = hw & 0xFF;
        if (sub === 0) { regs[reg] = imm8; setNZ(imm8); }
        else if (sub === 1) { setSub(regs[reg], imm8); }
        else if (sub === 2) { regs[reg] = setAdd(regs[reg], imm8); }
        else { regs[reg] = setSub(regs[reg], imm8); }
        return;
    }
    if (op6 === 0x10) {
        const aluOp = (hw >>> 6) & 0xF, rm = (hw >>> 3) & 7, rdn = hw & 7;
        const a = regs[rdn] >>> 0, b = regs[rm] >>> 0;
        switch (aluOp) {
            case 0x0: regs[rdn] = (a & b) >>> 0; setNZ(regs[rdn]); break;
            case 0x1: regs[rdn] = (a ^ b) >>> 0; setNZ(regs[rdn]); break;
            case 0x8: setNZ((a & b) >>> 0); break;
            case 0x9: regs[rdn] = setSub(0, b); break;
            case 0xA: setSub(a, b); break;
            case 0xB: setAdd(a, b); break;
            case 0xC: regs[rdn] = (a | b) >>> 0; setNZ(regs[rdn]); break;
            case 0xD: regs[rdn] = Math.imul(a, b) >>> 0; setNZ(regs[rdn]); break;
            case 0xE: regs[rdn] = (a & ~b) >>> 0; setNZ(regs[rdn]); break;
            case 0xF: regs[rdn] = (~b) >>> 0; setNZ(regs[rdn]); break;
        }
        return;
    }
    if (op4 === 0xB && (hw & 0xFF00) === 0xB200) {
        const sub = (hw >>> 6) & 3, rm = (hw >>> 3) & 7, rd = hw & 7;
        const u = regs[rm] >>> 0;
        if (sub === 0) regs[rd] = ((u << 16) >> 16) >>> 0;
        else if (sub === 1) regs[rd] = ((u << 24) >> 24) >>> 0;
        else if (sub === 2) regs[rd] = u & 0xFFFF;
        else regs[rd] = u & 0xFF;
    }
}

function checkContainment(absState, concreteRegs, concreteFlags, ctx) {
    for (let r = 0; r < 8; r++) {
        const a = absState.regs[r];
        const c = concreteRegs[r] >>> 0;
        assert.ok(c >= a.lo && c <= a.hi,
            `${ctx}: r${r}=0x${c.toString(16)} outside abstract [0x${a.lo.toString(16)}, 0x${a.hi.toString(16)}]`);
    }
    for (const f of ['N', 'Z', 'C', 'V']) {
        if (absState.flags[f] !== null) {
            assert.equal(absState.flags[f], concreteFlags[f],
                `${ctx}: flag ${f} abstract=${absState.flags[f]} != concrete=${concreteFlags[f]}`);
        }
    }
    for (let cond = 0; cond < 14; cond++) {
        const absRes = absInt.evaluateCondition(cond, absState);
        const concRes = concreteEvalCond(cond, concreteFlags);
        if (absRes === 'always') assert.equal(concRes, true, `${ctx}: cond 0x${cond.toString(16)} predicted ALWAYS but concrete was FALSE`);
        if (absRes === 'never') assert.equal(concRes, false, `${ctx}: cond 0x${cond.toString(16)} predicted NEVER but concrete was TRUE`);
    }
}

test('P0-1: Thumb-16 register-offset LDR/LDRB/LDRH/LDRSB/LDRSH never retains stale register constants', () => {
    // movs r0, #42 (0x202A)
    // ldr  r0, [r1, r2] (0x5888: 0101 100 010 001 000)
    // ldrb r3, [r1, r2] (0x5C8B: 0101 110 010 001 011)
    // ldrh r4, [r1, r2] (0x5A8C: 0101 101 010 001 100)
    // ldrsb r5, [r1, r2] (0x568D: 0101 011 010 001 101)
    const { read16, env } = makeFlash([0x202A, 0x5888, 0x5C8B, 0x5A8C, 0x568D]);
    const st = absInt.createInitialState();
    st.regs[3] = absInt.constVal(99);
    st.regs[4] = absInt.constVal(99);
    st.regs[5] = absInt.constVal(99);

    absInt.stepThumbAbstract(BASE + 0, read16, st, env);
    assert.equal(st.regs[0].lo, 42);
    assert.equal(st.regs[0].hi, 42);

    absInt.stepThumbAbstract(BASE + 2, read16, st, env);
    assert.equal(st.regs[0].top, true, 'LDR r0, [r1, r2] with unknown base/index must invalidate r0 to top');

    absInt.stepThumbAbstract(BASE + 4, read16, st, env);
    assert.equal(st.regs[3].lo, 0);
    assert.equal(st.regs[3].hi, 0xFF, 'LDRB r3, [r1, r2] must widen to [0, 0xFF], not retain 99');

    absInt.stepThumbAbstract(BASE + 6, read16, st, env);
    assert.equal(st.regs[4].lo, 0);
    assert.equal(st.regs[4].hi, 0xFFFF, 'LDRH r4, [r1, r2] must widen to [0, 0xFFFF], not retain 99');

    absInt.stepThumbAbstract(BASE + 8, read16, st, env);
    assert.equal(st.regs[5].top, true, 'LDRSB r5, [r1, r2] must widen to top, not retain 99');
});

test('P0-2: Thumb-32 MOVW, MOVT, and unsupported 32-bit instructions never retain stale constants', () => {
    // movs r0, #1          (0x2001)
    // movw r0, #0x1234     (hw=0xF241, hw2=0x2034: imm4=1, i=0, imm3=2, rd=0, imm8=0x34)
    // movt r0, #0xABCD     (hw=0xF2CA, hw2=0x30CD: imm4=A, i=1->0xF6CA? let's encode 0xABCD: imm4=0xA, i=1 (bit11=1 -> 0x0800), imm3=3 (0x3000), imm8=0xCD -> hw=0xF6CA, hw2=0x30CD)
    // unsupported 32-bit   (hw=0xF8D1, hw2=0x0000 -> LDR.W r0, [r1, #0])
    const { read16, env } = makeFlash([0x2001, 0xF241, 0x2034, 0xF6CA, 0x30CD, 0xF8D1, 0x0000]);
    const st = absInt.createInitialState();

    absInt.stepThumbAbstract(BASE + 0, read16, st, env);
    assert.equal(st.regs[0].lo, 1);

    absInt.stepThumbAbstract(BASE + 2, read16, st, env);
    assert.equal(st.regs[0].lo, 0x1234);
    assert.equal(st.regs[0].hi, 0x1234, 'MOVW r0, #0x1234 must set r0=0x1234');

    absInt.stepThumbAbstract(BASE + 6, read16, st, env);
    assert.equal(st.regs[0].lo, 0xABCD1234);
    assert.equal(st.regs[0].hi, 0xABCD1234, 'MOVT r0, #0xABCD must update upper halfword to 0xABCD1234');

    absInt.stepThumbAbstract(BASE + 10, read16, st, env);
    assert.equal(st.regs[0].top, true, 'Unsupported Thumb-32 instruction must conservatively invalidate state');
});

test('P0-3: MOVS preserves C and V flags instead of fabricating carry=1', () => {
    // cmp  r1, r2   (r1=1, r2=5 -> C=0, N=1, Z=0, V=0)
    // movs r0, #1   (sets N=0, Z=0; MUST PRESERVE C=0, V=0!)
    // bcs  +4       (cond=0x2: C==1 -> MUST evaluate to 'never', NOT 'always'!)
    const { read16, env } = makeFlash([0x4291, 0x2001, 0xD202]);
    const st = absInt.createInitialState([absInt.topVal(), absInt.constVal(1), absInt.constVal(5), absInt.topVal()]);
    absInt.stepThumbAbstract(BASE + 0, read16, st, env);
    assert.equal(st.flags.C, 0);
    absInt.stepThumbAbstract(BASE + 2, read16, st, env);
    assert.equal(st.flags.C, 0, 'MOVS must preserve C=0 from prior CMP');
    assert.equal(st.flags.N, 0);
    assert.equal(st.flags.Z, 0);
    const br = absInt.stepThumbAbstract(BASE + 4, read16, st, env);
    assert.equal(br.condBranch.evalResult, 'never', 'BCS after CMP(1,5) + MOVS #1 must be never taken');

    // Also when C is unknown before MOVS, BCS must be 'both' (never fabricated as 'always')
    const stUnk = absInt.createInitialState();
    absInt.stepThumbAbstract(BASE + 2, read16, stUnk, env);
    assert.equal(stUnk.flags.C, null, 'MOVS with unknown C must keep C=null');
    assert.equal(absInt.evaluateCondition(0x2, stUnk), 'both', 'BCS after MOVS with unknown C must be both');
    assert.equal(absInt.evaluateCondition(0x3, stUnk), 'both', 'BCC after MOVS with unknown C must be both');
    assert.equal(absInt.evaluateCondition(0x8, stUnk), 'both', 'BHI after MOVS with unknown C must be both');
    assert.equal(absInt.evaluateCondition(0x9, stUnk), 'both', 'BLS after MOVS with unknown C must be both');
});

test('P0-4: Multiple calls to the same callee in one basic block keep distinct call-site argument contexts', () => {
    const timing = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });
    // 0x00 caller:
    //   0x00: movs r0, #1     (0x2001) -> calls worker(1) -> takes EXPENSIVE branch!
    //   0x02: bl   0x20       (0xF000 0xF80D)
    //   0x06: movs r0, #0     (0x2000) -> calls worker(0) -> takes CHEAP branch!
    //   0x08: bl   0x20       (0xF000 0xF80A)
    //   0x0C: bx   lr         (0x4770)
    // 0x20 worker(r0):
    //   0x20: cmp  r0, #0     (0x2800)
    //   0x22: beq  0x34       (0xD007 -> pc+4=0x26, +14 = 0x34)
    //   0x24..0x32: 8x nop    (0x46C0)
    //   0x34: bx   lr         (0x4770)
    const words = new Array(0x20).fill(0x46C0);
    words[0] = 0x2001;
    words[1] = 0xF000; words[2] = 0xF80D;
    words[3] = 0x2000;
    words[4] = 0xF000; words[5] = 0xF80A;
    words[6] = 0x4770;
    words[16] = 0x2800; // 0x20
    words[17] = 0xD007; // 0x22 -> 0x34
    for (let i = 18; i < 26; i++) words[i] = 0x46C0;
    words[26] = 0x4770; // 0x34

    const { read16, env } = makeFlash(words);
    const decodeInsn = (pc) => engine.decodeThumbMeta(read16, pc);
    const ctx = {
        arch: 'arm',
        range: { start: BASE, end: BASE + 0x40 },
        dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing,
        symbols: [
            { name: 'caller', addr: BASE, size: 0x10 },
            { name: 'worker', addr: BASE + 0x20, size: 0x18 },
        ],
        cache: new Map(),
        absInt: env,
    };

    const resBoth = engine.solveHybridFunctionWcet(decodeInsn, BASE, ctx);
    // worker(1) = cmp(1)+beq_nt(1)+8*nop(8)+bx(1) = 11 cyc
    // worker(0) = cmp(1)+beq_t(1)+bx(1) = 3 cyc
    // caller body = 5 insns = 5 cyc -> total = 19 cyc.
    // Under the OLD bug (keyed by calleePc), the 2nd call (r0=0) overwrote the 1st call (r0=1),
    // giving BOTH calls worker(0) = 3 cyc -> 5 + 3 + 3 = 11 cyc (an 8-cycle UNDERESTIMATION!).
    assert.ok(resBoth.wcetCycles >= 19,
        `caller with worker(1) then worker(0) must include expensive worker(1) (got ${resBoth.wcetCycles} cyc, expected >= 19)`);
});

test('P0-5: Memory aliasing, partial-width stores, unknown pointers, indirect calls, and ISR/DMA hazards', () => {
    // 0x00: str  r1, [r0, #0]  (0x6001)  [0x20000000] = 0x11223344
    // 0x02: strb r2, [r0, #1]  (0x7042)  [0x20000001] = 0x99 -> MUST invalidate 32-bit word at 0x20000000!
    // 0x04: ldr  r3, [r0, #0]  (0x6803)  MUST NOT return stale 0x11223344!
    // 0x06: str  r1, [r0, #4]  (0x6041)  [0x20000004] = 0x11223344
    // 0x08: str  r2, [r4, #0]  (0x6022)  unknown pointer r4 -> MUST invalidate [0x20000004]!
    // 0x0A: ldr  r5, [r0, #4]  (0x6845)  MUST be top!
    // 0x0C: str  r1, [r0, #8]  (0x6081)  [0x20000008] = 0x11223344
    // 0x0E: blx  r6            (0x47B0)  indirect call -> MUST invalidate [0x20000008]!
    // 0x10: ldr  r5, [r0, #8]  (0x6885)  MUST be top!
    const { read16, env } = makeFlash([0x6001, 0x7042, 0x6803, 0x6041, 0x6022, 0x6845, 0x6081, 0x47B0, 0x6885]);
    const st = absInt.createInitialState([absInt.constVal(0x20000000), absInt.constVal(0x11223344), absInt.constVal(0x99), absInt.topVal()]);
    absInt.stepThumbAbstract(BASE + 0x00, read16, st, env);
    absInt.stepThumbAbstract(BASE + 0x02, read16, st, env);
    absInt.stepThumbAbstract(BASE + 0x04, read16, st, env);
    assert.equal(st.regs[3].top, true, 'Overlapping STRB to +1 must invalidate word at +0');

    absInt.stepThumbAbstract(BASE + 0x06, read16, st, env);
    absInt.stepThumbAbstract(BASE + 0x08, read16, st, env);
    absInt.stepThumbAbstract(BASE + 0x0A, read16, st, env);
    assert.equal(st.regs[5].top, true, 'Store through unknown pointer must invalidate all mutable memory');

    absInt.stepThumbAbstract(BASE + 0x0C, read16, st, env);
    absInt.stepThumbAbstract(BASE + 0x0E, read16, st, env);
    absInt.stepThumbAbstract(BASE + 0x10, read16, st, env);
    assert.equal(st.regs[5].top, true, 'Indirect call BLX must invalidate all mutable memory');

    // Interrupt/DMA hazard mode: even direct STR followed immediately by LDR must not assume SRAM constancy
    const envIrq = { ...env, hasInterruptsOrDma: true };
    const stIrq = absInt.createInitialState([absInt.constVal(0x20000000), absInt.constVal(0x12345678), absInt.topVal(), absInt.topVal()]);
    absInt.stepThumbAbstract(BASE + 0x00, read16, stIrq, envIrq);
    absInt.stepThumbAbstract(BASE + 0x04, read16, stIrq, envIrq);
    assert.equal(stIrq.regs[3].top, true, 'With interrupt/DMA memory hazard enabled, SRAM loads must not assume constancy');

    // Heuristic SRAM immutability inference removed
    const noHeuristic = absInt.buildConstMemoryMap(read16, null);
    assert.equal(noHeuristic.size, 0, 'buildConstMemoryMap must not infer SRAM immutability without explicit declaration');
});

test('Section 2: Exhaustive abstract-vs-concrete comparison across signed/unsigned boundaries and all 14 conditions', () => {
    const domain = [0, 1, 2, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFF];
    const insns = [
        0x1840, // adds r0, r0, r1
        0x1A40, // subs r0, r0, r1
        0x4288, // cmp  r0, r1
        0x42C8, // cmn  r0, r1
        0x4248, // negs r0, r1
        0x4008, // ands r0, r1
        0x4048, // eors r0, r1
        0x4308, // orrs r0, r1
        0x4348, // muls r0, r1
        0x4388, // bics r0, r1
        0x43C8, // mvns r0, r1
        0x4208, // tst  r0, r1
        0x2005, // movs r0, #5
        0x0048, // lsls r0, r1, #1
        0x0848, // lsrs r0, r1, #1
        0x1048, // asrs r0, r1, #1
        0xB248, // sxtb r0, r1
        0xB2C8, // uxtb r0, r1
        0xB208, // sxth r0, r1
        0xB288, // uxth r0, r1
    ];

    let checks = 0;
    for (const hw of insns) {
        const { read16, env } = makeFlash([hw]);
        for (const a of domain) {
            for (const b of domain) {
                for (const initC of [0, 1]) {
                    for (const initV of [0, 1]) {
                        const cRegs = [a, b, 0, 0, 0, 0, 0, 0];
                        const cFlags = { N: 0, Z: 0, C: initC, V: initV };
                        concreteStepThumb16(hw, cRegs, cFlags);

                        const aSt = absInt.createInitialState([absInt.constVal(a), absInt.constVal(b), absInt.constVal(0), absInt.constVal(0)]);
                        aSt.flags = { N: 0, Z: 0, C: initC, V: initV };
                        absInt.stepThumbAbstract(BASE, read16, aSt, env);

                        checkContainment(aSt, cRegs, cFlags, `hw=0x${hw.toString(16)} a=0x${a.toString(16)} b=0x${b.toString(16)} C=${initC} V=${initV}`);
                        checks++;
                    }
                }
            }
        }
    }
    assert.ok(checks >= 2800, `Ran ${checks} exhaustive abstract-vs-concrete transfer checks`);
});

test('Section 2: 500 randomized Thumb instruction sequences preserve abstract soundness and zero false branch prunings', () => {
    let seed = 0xC011CAFE;
    const rand = () => { seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0; return seed; };
    const pick = (arr) => arr[rand() % arr.length];
    const vals = [0, 1, 2, 3, 7, 15, 0x7F, 0x80, 0xFF, 0x7FFFFFFF, 0x80000000, 0xFFFFFFFE, 0xFFFFFFFF];

    const genInsn = () => {
        const rd = rand() % 4, rn = rand() % 4, rm = rand() % 4;
        const kind = rand() % 11;
        if (kind === 0) return 0x2000 | (rd << 8) | (rand() & 0xFF); // MOVS Rd, #imm8
        if (kind === 1) return 0x2800 | (rd << 8) | (rand() & 0xFF); // CMP Rd, #imm8
        if (kind === 2) return 0x3000 | (rd << 8) | (rand() & 0xFF); // ADDS Rd, #imm8
        if (kind === 3) return 0x3800 | (rd << 8) | (rand() & 0xFF); // SUBS Rd, #imm8
        if (kind === 4) return 0x1800 | (rm << 6) | (rn << 3) | rd;  // ADDS Rd, Rn, Rm
        if (kind === 5) return 0x1A00 | (rm << 6) | (rn << 3) | rd;  // SUBS Rd, Rn, Rm
        if (kind === 6) return 0x4280 | (rm << 3) | rn;              // CMP Rn, Rm
        if (kind === 7) return 0x4000 | (pick([0, 1, 8, 9, 10, 11, 12, 13, 14, 15]) << 6) | (rm << 3) | rd;
        if (kind === 8) return (pick([0, 1, 2]) << 11) | ((rand() & 0x1F) << 6) | (rm << 3) | rd; // shifts
        if (kind === 9) return 0xB200 | ((rand() & 3) << 6) | (rm << 3) | rd; // UXTB/SXTB/UXTH/SXTH
        return 0x1C00 | ((rand() & 7) << 6) | (rn << 3) | rd; // ADDS Rd, Rn, #imm3
    };

    for (let trial = 0; trial < 500; trial++) {
        const len = 4 + (rand() % 5);
        const seq = Array.from({ length: len }, genInsn);
        const { read16, env } = makeFlash(seq);

        // Build abstract intervals containing 2 concrete samples each
        const c1 = [pick(vals), pick(vals), pick(vals), pick(vals), 0, 0, 0, 0];
        const c2 = [pick(vals), pick(vals), pick(vals), pick(vals), 0, 0, 0, 0];
        const initAbs = [];
        for (let r = 0; r < 4; r++) {
            const lo = Math.min(c1[r], c2[r]) >>> 0;
            const hi = Math.max(c1[r], c2[r]) >>> 0;
            initAbs.push(absInt.intervalVal(lo, hi));
        }

        const f1 = { N: rand() & 1, Z: rand() & 1, C: rand() & 1, V: rand() & 1 };
        const f2 = { N: rand() & 1, Z: rand() & 1, C: rand() & 1, V: rand() & 1 };
        const aSt = absInt.createInitialState(initAbs);
        aSt.flags = absInt.joinFlags(f1, f2);

        for (let i = 0; i < len; i++) {
            concreteStepThumb16(seq[i], c1, f1);
            concreteStepThumb16(seq[i], c2, f2);
            absInt.stepThumbAbstract(BASE + i * 2, read16, aSt, env);
            checkContainment(aSt, c1, f1, `trial=${trial} step=${i} sample=1`);
            checkContainment(aSt, c2, f2, `trial=${trial} step=${i} sample=2`);
        }
    }
});

test('P0-6: Architecture isolation ensures ARM absint does not run on RISC-V or Xtensa CFGs', () => {
    const timing = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });
    let read16Called = false;
    const fakeAbsInt = { read16: () => { read16Called = true; return 0; }, flashStart: 0, flashEnd: 0x100 };
    const decodeRv = (pc) => ({ pc, size: 4, kind: 'return', nextPc: pc + 4, fallsThrough: false, memOps: 0, baseCycles: 1 });
    const res = engine.solveHybridFunctionWcet(decodeRv, 0x100, {
        arch: 'riscv32',
        range: { start: 0x100, end: 0x200 },
        dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing,
        symbols: [{ name: 'rv_fn', addr: 0x100, size: 4 }],
        cache: new Map(),
        absInt: fakeAbsInt,
    });
    assert.equal(read16Called, false, 'ARM abstract interpreter must never run on riscv32 backend');
    assert.equal(res.wcetCycles, 1);
});

test('Section 4: Configuration- and execution-scope-aware calibrated timing gate rejects unqualified clock/wait-state configs', () => {
    const wcet = require('../scripts/wcet.cjs');
    const baseModel = wcet.getTimingModel('stm32c011');
    const mkReport = (clockHz, flashWaitStates) => ({
        clockHz,
        deadlineUs: 500,
        faults: 0,
        timingModel: { ...baseModel, flashWaitStates },
        routines: [{ name: 'fn', entryPc: '0x8000100', hybridWcetCycles: 100, wcetClassification: 'calibrated-bound', assumptions: [] }],
        rta: [],
        unboundedLoops: [],
    });

    assert.equal(wcet.verifyWcetReport(mkReport(48000000, 1), { requireCalibratedTiming: true }).ok, true, '48 MHz 1-WS is qualified');
    assert.equal(wcet.verifyWcetReport(mkReport(12000000, 0), { requireCalibratedTiming: true }).ok, true, '12 MHz 0-WS is qualified');

    const badClock = wcet.verifyWcetReport(mkReport(24000000, 1), { requireCalibratedTiming: true });
    assert.equal(badClock.ok, false, 'Unqualified 24 MHz clock must be rejected');
    assert.ok(badClock.errors.some(e => e.includes('UNQUALIFIED CLOCK CONFIGURATION')));

    const badWs = wcet.verifyWcetReport(mkReport(48000000, 2), { requireCalibratedTiming: true });
    assert.equal(badWs.ok, false, 'Unqualified 2-WS Flash latency must be rejected');
    assert.ok(badWs.errors.some(e => e.includes('UNQUALIFIED FLASH WAIT STATES')));
});

test('Section 5: Call-site-specific loop bounds and generic bit-shift/division loop recognition', () => {
    const timing = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });
    // 0x00 caller_small: movs r0, #4 (0x2004); bl 0x20 (0xF000 0xF80D); bx lr (0x4770)
    // 0x10 caller_large: movs r0, #20 (0x2014); bl 0x20 (0xF000 0xF805); bx lr (0x4770)
    // 0x20 countdown(r0):
    //   0x20: nop          (0x46C0)
    //   0x22: subs r0, #1  (0x3801)
    //   0x24: bne  0x20    (0xD1FC -> pc+4=0x28, -8 = 0x20)
    //   0x26: bx   lr      (0x4770)
    // 0x30 shift_div_loop(r2):
    //   0x30: nop          (0x46C0)
    //   0x32: lsrs r2, r2, #8 (0x0A12 -> 00001 01000 010 010)
    //   0x34: bne  0x30    (0xD1FC)
    //   0x36: bx   lr      (0x4770)
    const words = new Array(0x20).fill(0x46C0);
    words[0] = 0x2004; words[1] = 0xF000; words[2] = 0xF80D; words[3] = 0x4770;
    words[8] = 0x2014; words[9] = 0xF000; words[10] = 0xF805; words[11] = 0x4770;
    words[16] = 0x46C0; words[17] = 0x3801; words[18] = 0xD1FC; words[19] = 0x4770;
    words[24] = 0x46C0; words[25] = 0x0A12; words[26] = 0xD1FC; words[27] = 0x4770;

    const { read16, env } = makeFlash(words);
    const decodeInsn = (pc) => engine.decodeThumbMeta(read16, pc);
    const ctx = {
        arch: 'arm',
        range: { start: BASE, end: BASE + 0x40 },
        dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing,
        symbols: [
            { name: 'caller_small', addr: BASE + 0x00, size: 0x10 },
            { name: 'caller_large', addr: BASE + 0x10, size: 0x10 },
            { name: 'countdown', addr: BASE + 0x20, size: 0x10 },
            { name: 'shift_div_loop', addr: BASE + 0x30, size: 0x10 },
        ],
        cache: new Map(),
        absInt: env,
    };

    const resSmall = engine.solveHybridFunctionWcet(decodeInsn, BASE + 0x00, ctx);
    const resLarge = engine.solveHybridFunctionWcet(decodeInsn, BASE + 0x10, ctx);
    assert.equal(resSmall.unresolvedReasons.length, 0, 'caller_small loop bound must be proven automatically');
    assert.equal(resLarge.unresolvedReasons.length, 0, 'caller_large loop bound must be proven automatically');
    assert.ok(resSmall.wcetCycles < resLarge.wcetCycles,
        `caller_small (${resSmall.wcetCycles} cyc) must be strictly tighter than caller_large (${resLarge.wcetCycles} cyc)`);
    assert.ok(resSmall.assumptions.some(a => a.includes('loop-bound:absint-proven') && a.includes('=4,countdown')),
        'caller_small must record auditable absint-proven bound=4');
    assert.ok(resLarge.assumptions.some(a => a.includes('loop-bound:absint-proven') && a.includes('=20,countdown')),
        'caller_large must record auditable absint-proven bound=20');

    const resDiv = engine.solveHybridFunctionWcet(decodeInsn, BASE + 0x30, ctx);
    assert.equal(resDiv.unresolvedReasons.length, 0, 'bit-shift division loop must be proven automatically without annotations');
    assert.ok(resDiv.assumptions.some(a => a.includes('loop-bound:absint-proven') && a.includes('=4,bit-shift')),
        'LSRS #8 loop must prove bound <= 4 from 32-bit width');
    assert.ok(Number.isFinite(resDiv.wcetCycles) && resDiv.wcetCycles > 0);
});
