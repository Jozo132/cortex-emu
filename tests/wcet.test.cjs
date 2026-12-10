'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const {
    analyzeFirmware,
    parseElf32,
    computeResponseTimeAnalysis,
    formatWcetReport,
    getTimingModel,
} = require('../scripts/wcet.cjs');

test('WCET analyzer auto-detects routines, ISRs, loop bounds, and indirect BLX edges', async () => {
    // Minimal Cortex-M0+ firmware image (STM32C011):
    //   0x00: SP = 0x20001800, 0x04: Reset = 0x08000041, 0x3C: SysTick = 0x08000081
    //   0x40 (Reset):
    //     MOVS R0, #5   (2005); BL 0x60  (F000 F80E) -> calls worker (5 iters)
    //     MOVS R0, #12  (200C); LDR R4, =0x08000061 (via MOVS/ADDS or BLX)
    //     For simplicity: BL 0x60 again (12 iters), then BLX R4 to 0x70, then B .
    //   0x60 (worker: loops R0 times, returns via BX LR):
    //     SUBS R0, #1 (3801); BNE 0x60 (D1FD); BX LR (4770)
    //   0x70 (indirect target):
    //     ADDS R1, #1 (3101); BX LR (4770)
    //   0x80 (SysTick ISR):
    //     ADDS R2, #1 (3201); BX LR (4770)
    const image = Buffer.alloc(256, 0);
    image.writeUInt32LE(0x20001800, 0x00);
    image.writeUInt32LE(0x08000041, 0x04);
    image.writeUInt32LE(0x08000081, 0x3c);

    // 0x40: MOVS R0, #5 (2005)
    // 0x42: BL +0x1A -> 0x42 + 4 + 0x1A = 0x60 -> hw1=F000, hw2=F80D
    // 0x46: MOVS R0, #12 (200C)
    // 0x48: BL +0x14 -> 0x48 + 4 + 0x14 = 0x60 -> hw1=F000, hw2=F80A
    // 0x4C: BLX R4 (47A0)
    // 0x4E: B . (E7FE)
    image.writeUInt16LE(0x2005, 0x40);
    image.writeUInt16LE(0xf000, 0x42);
    image.writeUInt16LE(0xf80d, 0x44);
    image.writeUInt16LE(0x200c, 0x46);
    image.writeUInt16LE(0xf000, 0x48);
    image.writeUInt16LE(0xf80a, 0x4a);
    image.writeUInt16LE(0x47a0, 0x4c);
    image.writeUInt16LE(0xe7fe, 0x4e);

    // 0x60: SUBS R0, #1 (3801); BNE 0x60 (D1FD); BX LR (4770)
    image.writeUInt16LE(0x3801, 0x60);
    image.writeUInt16LE(0xd1fd, 0x62);
    image.writeUInt16LE(0x4770, 0x64);

    // 0x70: ADDS R1, #1 (3101); BX LR (4770)
    image.writeUInt16LE(0x3101, 0x70);
    image.writeUInt16LE(0x4770, 0x72);

    // 0x80 (SysTick ISR): ADDS R2, #1 (3201); BX LR (4770)
    image.writeUInt16LE(0x3201, 0x80);
    image.writeUInt16LE(0x4770, 0x82);

    const report = await analyzeFirmware({
        firmware: image,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 400,
        deadlineUs: 500,
        beforeRun(ex, handle) {
            ex.cortex_emu_set_reg(handle, 4, 0x08000071); // indirect BLX target
            ex.cortex_emu_write32(handle, 0xe000e014, 150); // SysTick reload
            ex.cortex_emu_write32(handle, 0xe000e018, 0);
            ex.cortex_emu_write32(handle, 0xe000e010, 7);
        },
    });

    assert.equal(report.faults, 0);
    assert.equal(report.vectorsDetected, 2);

    const worker = report.routines.find(r => r.entryPc === '0x8000060');
    assert.ok(worker, 'worker routine detected');
    assert.equal(worker.calls, 2);
    assert.ok(worker.wcetCycles > worker.bcetCycles, 'WCET > BCET across 5-iter and 12-iter calls');

    const indirectTarget = report.routines.find(r => r.entryPc === '0x8000070');
    assert.ok(indirectTarget, 'indirect BLX target routine detected');
    assert.equal(indirectTarget.calls, 1);

    const systick = report.routines.find(r => r.exception === 15);
    assert.ok(systick && systick.isIsr, 'SysTick ISR detected');
    assert.ok(systick.calls >= 1);

    const loop = report.loops.find(l => l.headerPc === '0x8000060' && l.branchPc === '0x8000062');
    assert.ok(loop, 'worker loop back-edge detected');
    assert.equal(loop.executions, 2);
    assert.equal(loop.minIters, 5);
    assert.equal(loop.maxIters, 12);
    assert.equal(loop.totalIters, 17);

    const edge = report.indirectEdges.find(e => e.srcPc === '0x800004c' && e.dstPc === '0x8000070');
    assert.ok(edge && edge.count === 1, 'BLX R4 indirect edge captured');

    const md = formatWcetReport(report);
    assert.match(md, /Auto-Detected Routines & ISRs/);
    assert.match(md, /Auto-Detected Loops/);
});

test('Response-Time Analysis computes exact fixed-priority preemption bounds', () => {
    const rta = computeResponseTimeAnalysis([
        { id: 'high_isr', priority: 0, wcetCycles: 200, periodCycles: 1000 },
        { id: 'mid_isr', priority: 1, wcetCycles: 300, periodCycles: 2000 },
        { id: 'low_isr', priority: 2, wcetCycles: 600, periodCycles: 5000 },
    ]);
    assert.equal(rta[0].responseCycles, 200);
    assert.equal(rta[1].responseCycles, 500);
    // 600 + ceil(600/1000)*200 + ceil(600/2000)*300 = 1100
    // 600 + ceil(1100/1000)*200 + ceil(1100/2000)*300 = 600 + 400 + 300 = 1300
    assert.equal(rta[2].responseCycles, 1300);
    assert.ok(rta.every(t => t.schedulable));
});

test('Hybrid CFG detects unexercised static loops, applies timing calibration, and supports stress sweeps', async () => {
    // Function at 0x80:
    //   CMP R0, #0 (2800); BEQ 0x90 (D006)
    //   SUBS R0, #1 (3801); BNE 0x84 (D1FD); BX LR (4770)
    //   0x90 (unexercised branch with its own loop):
    //   MOVS R1, #3 (2103); SUBS R1, #1 (3901); BNE 0x92 (D1FD); BX LR (4770)
    const image = Buffer.alloc(256, 0);
    image.writeUInt32LE(0x20001800, 0x00);
    image.writeUInt32LE(0x08000041, 0x04);
    // 0x40: MOVS R0, #4 (2004); BL 0x80 (F000 F81D); B . (E7FE)
    // BL offset: 0x42 + 4 + 0x3A = 0x80 -> 0x3A >> 1 = 0x1D
    image.writeUInt16LE(0x2004, 0x40);
    image.writeUInt16LE(0xf000, 0x42);
    image.writeUInt16LE(0xf81d, 0x44);
    image.writeUInt16LE(0xe7fe, 0x46);

    // 0x80: CMP R0, #0 (2800); BEQ +0x0A -> 0x82 + 4 + 0x0A = 0x90 (D005)
    image.writeUInt16LE(0x2800, 0x80);
    image.writeUInt16LE(0xd005, 0x82);
    // 0x84: SUBS R0, #1 (3801); BNE 0x84 (D1FD); BX LR (4770)
    image.writeUInt16LE(0x3801, 0x84);
    image.writeUInt16LE(0xd1fd, 0x86);
    image.writeUInt16LE(0x4770, 0x88);

    // 0x90: MOVS R1, #3 (2103); SUBS R1, #1 (3901); BNE 0x92 (D1FD); BX LR (4770)
    image.writeUInt16LE(0x2103, 0x90);
    image.writeUInt16LE(0x3901, 0x92);
    image.writeUInt16LE(0xd1fd, 0x94);
    image.writeUInt16LE(0x4770, 0x96);

    // 1. Nominal run exercises R0=4 only -> 0x92 loop is detected as UNBOUNDED in static CFG
    const nominal = await analyzeFirmware({
        firmware: image,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 200,
    });
    assert.equal(nominal.timingModel.calibration, 'silicon-calibrated');
    assert.ok(nominal.unboundedLoops.some(u => u.headerPc === '0x8000092'), 'unexercised static loop flagged as UNBOUNDED');

    // 2. Explicit loopBounds annotation resolves the unbounded loop and increases hybrid WCET
    const annotated = await analyzeFirmware({
        firmware: image,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 200,
        loopBounds: { '0x8000092': 100 },
    });
    assert.equal(annotated.unboundedLoops.length, 0);
    const fnNom = nominal.routines.find(r => r.entryPc === '0x8000080');
    const fnAnn = annotated.routines.find(r => r.entryPc === '0x8000080');
    assert.ok(fnAnn.hybridWcetCycles > fnNom.hybridWcetCycles, 'annotated 100-iter branch dominates hybrid WCET');

    // 3. Automated stimulus sweep + function stress harness exercises both R0=0 (0x92 loop) and R0=64 (0x84 loop)
    const stressed = await analyzeFirmware({
        firmware: image,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 1000,
        sweep: true,
        stressFunc: '0x08000080',
        stressArgs: [[0], [64]],
    });
    assert.equal(stressed.passesRun, 6); // 4 stimulus profiles + 2 stress tuples
    assert.equal(stressed.unboundedLoops.length, 0, 'stress harness discovered the R0=0 loop automatically');
    const loop84 = stressed.loops.find(l => l.headerPc === '0x8000084');
    assert.equal(loop84.maxIters, 64, 'stress harness drove maxIters=64');

    // 4. Per-MCU timing model calibration & user override
    assert.equal(getTimingModel('stm32h743vit6').calibration, 'datasheet-estimated');
    const contended = getTimingModel('stm32c011', { busContentionPerMemAccess: 3 });
    assert.equal(contended.calibration, 'user-model');
    assert.equal(contended.busContentionPerMemAccess, 3);
});

function buildMinimalSectionOnlyElf({ progbitsAddr, progbitsData, symbols }) {
    // 52-byte ELF32 header, phnum=0, 4 sections: NULL, .text (SHT_PROGBITS|SHF_ALLOC), .symtab, .strtab
    const strChunks = [Buffer.from([0])];
    const symEntries = [Buffer.alloc(16, 0)];
    let strOff = 1;
    for (const s of symbols) {
        const nameBuf = Buffer.from(s.name + '\0', 'utf8');
        strChunks.push(nameBuf);
        const entry = Buffer.alloc(16, 0);
        entry.writeUInt32LE(strOff, 0);
        entry.writeUInt32LE(s.addr | 1, 4);
        entry.writeUInt32LE(s.size, 8);
        entry[12] = 0x12; // STB_GLOBAL | STT_FUNC
        entry.writeUInt16LE(1, 14);
        symEntries.push(entry);
        strOff += nameBuf.length;
    }
    const strtab = Buffer.concat(strChunks);
    const symtab = Buffer.concat(symEntries);
    const textOff = 64;
    const symOff = textOff + progbitsData.length;
    const strOffFile = symOff + symtab.length;
    const shoff = (strOffFile + strtab.length + 3) & ~3;
    const out = Buffer.alloc(shoff + 4 * 40, 0);

    out.writeUInt32LE(0x464c457f, 0);
    out[4] = 1; out[5] = 1; out[6] = 1;
    out.writeUInt16LE(2, 16);
    out.writeUInt16LE(40, 18);
    out.writeUInt32LE(1, 20);
    out.writeUInt32LE(0, 28); // phoff = 0 (section-only)
    out.writeUInt32LE(shoff, 32);
    out.writeUInt16LE(52, 40);
    out.writeUInt16LE(0, 42);
    out.writeUInt16LE(0, 44); // phnum = 0
    out.writeUInt16LE(40, 46);
    out.writeUInt16LE(4, 48);

    progbitsData.copy(out, textOff);
    symtab.copy(out, symOff);
    strtab.copy(out, strOffFile);

    // Section 1: .text (SHT_PROGBITS=1, SHF_ALLOC=2)
    const sh1 = shoff + 40;
    out.writeUInt32LE(1, sh1 + 4);
    out.writeUInt32LE(6, sh1 + 8);
    out.writeUInt32LE(progbitsAddr, sh1 + 12);
    out.writeUInt32LE(textOff, sh1 + 16);
    out.writeUInt32LE(progbitsData.length, sh1 + 20);

    // Section 2: .symtab (SHT_SYMTAB=2, link=3, entsize=16)
    const sh2 = shoff + 80;
    out.writeUInt32LE(2, sh2 + 4);
    out.writeUInt32LE(symOff, sh2 + 16);
    out.writeUInt32LE(symtab.length, sh2 + 20);
    out.writeUInt32LE(3, sh2 + 24);
    out.writeUInt32LE(16, sh2 + 36);

    // Section 3: .strtab (SHT_STRTAB=3)
    const sh3 = shoff + 120;
    out.writeUInt32LE(3, sh3 + 4);
    out.writeUInt32LE(strOffFile, sh3 + 16);
    out.writeUInt32LE(strtab.length, sh3 + 20);
    return out;
}

test('WCET prevents false loop inflation on shared epilogues, tail-calls, section-only ELFs, VTOR, RTA, and onTick', async () => {
    // Shared epilogue & tail-call test:
    //   0x40 (main): calls 0x60 10 times in a loop, then B .
    //   0x60 (shared_epilogue_fn, size 16):
    //     0x60: CMP R0, #0 (2800); BNE 0x66 (D101)
    //     0x64: BX LR (4770)  <-- shared epilogue at lower address!
    //     0x66: ADDS R1, #1 (3101); B 0x64 (E7FD) <-- backward branch to epilogue (NOT a loop!)
    //   0x80 (helper_tail, size 8): ADDS R2, #1 (3201); BX LR (4770)
    //   0xA0 (tail_caller, size 8): B 0x80 (E7EE) <-- backward tail-call outside func bounds!
    const image = Buffer.alloc(0x1200, 0);
    image.writeUInt32LE(0x20001800, 0x00);
    image.writeUInt32LE(0x08000041, 0x04);
    // Relocated vector table at 0x08001000 (VTOR = 0x08001000)
    image.writeUInt32LE(0x20001800, 0x1000);
    image.writeUInt32LE(0x08000041, 0x1004);
    image.writeUInt32LE(0x080000c1, 0x103c); // SysTick ISR at 0x080000C0

    // 0x40: MOVS R3, #10 (230A)
    // 0x42: MOVS R0, #1  (2001)
    // 0x44: BL 0x60      -> 0x44 + 4 + 0x18 = 0x60 -> hw1=F000, hw2=F80C
    // 0x48: BL 0xA0      -> 0x48 + 4 + 0x54 = 0xA0 -> hw1=F000, hw2=F82A
    // 0x4C: SUBS R3, #1  (3B01); BNE 0x42 (D1F9 -> 0x4E + 4 - 14 = 0x44? Let's compute: 0x4E + 4 + (-16) = 0x42 -> -8 = 0xF8 -> D1F8)
    // 0x50: B .          (E7FE)
    image.writeUInt16LE(0x230a, 0x40);
    image.writeUInt16LE(0x2001, 0x42);
    image.writeUInt16LE(0xf000, 0x44);
    image.writeUInt16LE(0xf80c, 0x46);
    image.writeUInt16LE(0xf000, 0x48);
    image.writeUInt16LE(0xf82a, 0x4a);
    image.writeUInt16LE(0x3b01, 0x4c);
    image.writeUInt16LE(0xd1f8, 0x4e);
    image.writeUInt16LE(0xe7fe, 0x50);

    // 0x60 (shared_epilogue_fn):
    // 0x60: CMP R0, #0 (2800); BNE 0x66 (D100: 0x62 + 4 + 0 = 0x66)
    // 0x64: BX LR (4770)
    // 0x66: ADDS R1, #1 (3101); B 0x64 (E7FC: 0x68 + 4 - 8 = 0x64 -> -4 = 0x7FC)
    image.writeUInt16LE(0x2800, 0x60);
    image.writeUInt16LE(0xd100, 0x62);
    image.writeUInt16LE(0x4770, 0x64);
    image.writeUInt16LE(0x3101, 0x66);
    image.writeUInt16LE(0xe7fc, 0x68);

    // 0x80 (helper_tail): ADDS R2, #1 (3201); BX LR (4770)
    image.writeUInt16LE(0x3201, 0x80);
    image.writeUInt16LE(0x4770, 0x82);

    // 0xA0 (tail_caller): B 0x80 (0xA0 + 4 - 0x24 = 0x80 -> -18 = 0x7EE -> E7EE)
    image.writeUInt16LE(0xe7ee, 0xa0);

    // 0xC0 (SysTick ISR): ADDS R5, #1 (3501); BX LR (4770)
    image.writeUInt16LE(0x3501, 0xc0);
    image.writeUInt16LE(0x4770, 0xc2);

    const sectionElf = buildMinimalSectionOnlyElf({
        progbitsAddr: 0x08000000,
        progbitsData: image,
        symbols: [
            { name: 'shared_epilogue_fn', addr: 0x08000060, size: 16 },
            { name: 'helper_tail', addr: 0x08000080, size: 8 },
            { name: 'tail_caller', addr: 0x080000a0, size: 4 },
            { name: 'SysTick_Handler', addr: 0x080000c0, size: 8 },
        ],
    });

    // Verify section-only ELF parser extracts SHT_PROGBITS segment & symbols
    const parsed = parseElf32(sectionElf);
    assert.ok(parsed && parsed.segments.length === 1 && parsed.symbols.length === 4);

    let tickCallbacks = 0;
    const report = await analyzeFirmware({
        firmware: image,
        symbolsElf: sectionElf,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 600,
        tickIntervalCycles: 150,
        beforeRun(ex, handle) {
            ex.cortex_emu_write32(handle, 0xe000ed08, 0x08001000); // relocate VTOR
            ex.cortex_emu_write32(handle, 0xe000ed20, 0x40000000); // SysTick prio 1 (0x40 >> 6)
            ex.cortex_emu_write32(handle, 0xe000e014, 149);        // SysTick reload 150 cycles
            ex.cortex_emu_write32(handle, 0xe000e018, 0);
            ex.cortex_emu_write32(handle, 0xe000e010, 7);
        },
        onTick(ex, handle, elapsed) {
            tickCallbacks++;
            assert.ok(elapsed > 0);
        },
    });

    assert.equal(report.faults, 0);
    assert.ok(tickCallbacks >= 3, 'onTick stimulus callback invoked periodically');
    assert.equal(report.activeVtor, '0x8001000', 'relocated VTOR discovered');
    assert.equal(report.vectorsDetected, 2, 'vectors discovered from relocated VTOR');

    const epilogueFn = report.routines.find(r => r.name === 'shared_epilogue_fn');
    assert.ok(epilogueFn && epilogueFn.calls === 10, 'shared_epilogue_fn called 10 times');
    assert.ok(epilogueFn.hybridWcetCycles < 30, `shared epilogue must not inflate hybrid WCET (got ${epilogueFn.hybridWcetCycles})`);

    const epilogueLoop = report.loops.find(l => l.branchPc === '0x8000068');
    if (epilogueLoop) {
        assert.equal(epilogueLoop.maxIters, 1, 'shared epilogue backward branch must reset per call (maxIters=1, not 10)');
    }

    const tailCaller = report.routines.find(r => r.name === 'tail_caller');
    assert.ok(tailCaller && tailCaller.hybridWcetCycles < 30, `tail_caller must not inflate hybrid WCET (got ${tailCaller?.hybridWcetCycles})`);

    assert.ok(Array.isArray(report.rta) && report.rta.length >= 1, 'automatic ISR RTA populated');
    const systickRta = report.rta.find(t => t.id.includes('SysTick_Handler'));
    assert.ok(systickRta && systickRta.priority === 1 && systickRta.schedulable, 'SysTick RTA includes NVIC priority');
});

test('Shared multi-ISR dispatcher specializes callback WCET per ISR context for accurate RTA', async () => {
    // Two ISRs:
    //   IRQ 16 (EXC 32, prio 1, HeavyTimer_IRQ): MOVS R0, #1; BL shared_dispatch; POP/BX
    //   IRQ 22 (EXC 38, prio 3, LightTick_IRQ):  MOVS R0, #2; BL shared_dispatch; POP/BX
    //   shared_dispatch (0x100): PUSH {LR}; BL shared_callback; POP {PC}
    //   shared_callback (0x120):
    //     PUSH {LR}; CMP R0, #1; BNE 0x12E; BL heavy_work; POP {PC};
    //     0x12E: BL light_tick; POP {PC}
    //   heavy_work (0x160): MOVS R1, #80; SUBS R1, #1; BNE 0x162; BX LR
    //   light_tick (0x180): ADDS R2, #1; BX LR
    const image = Buffer.alloc(0x200, 0);
    image.writeUInt32LE(0x20001800, 0x00);
    image.writeUInt32LE(0x080000c1, 0x04); // Reset at 0xC0
    image.writeUInt32LE(0x080000d1, (16 + 16) * 4); // IRQ 16 -> 0xD0
    image.writeUInt32LE(0x080000e1, (16 + 22) * 4); // IRQ 22 -> 0xE0

    // 0xC0 (Reset): B . (E7FE)
    image.writeUInt16LE(0xe7fe, 0xc0);

    // 0xD0 (HeavyTimer_IRQ): PUSH {LR} (B500); MOVS R0, #1 (2001); BL 0x100 (0xD4+4+0x28=0x100 -> F000 F814); POP {PC} (BD00)
    image.writeUInt16LE(0xb500, 0xd0);
    image.writeUInt16LE(0x2001, 0xd2);
    image.writeUInt16LE(0xf000, 0xd4);
    image.writeUInt16LE(0xf814, 0xd6);
    image.writeUInt16LE(0xbd00, 0xd8);

    // 0xE0 (LightTick_IRQ): PUSH {LR} (B500); MOVS R0, #2 (2002); BL 0x100 (0xE4+4+0x18=0x100 -> F000 F80C); POP {PC} (BD00)
    image.writeUInt16LE(0xb500, 0xe0);
    image.writeUInt16LE(0x2002, 0xe2);
    image.writeUInt16LE(0xf000, 0xe4);
    image.writeUInt16LE(0xf80c, 0xe6);
    image.writeUInt16LE(0xbd00, 0xe8);

    // 0x100 (shared_dispatch): PUSH {LR} (B500); BL 0x120 (0x102+4+0x1A=0x120 -> F000 F80D); POP {PC} (BD00)
    image.writeUInt16LE(0xb500, 0x100);
    image.writeUInt16LE(0xf000, 0x102);
    image.writeUInt16LE(0xf80d, 0x104);
    image.writeUInt16LE(0xbd00, 0x106);

    // 0x120 (shared_callback):
    //   0x120: PUSH {LR} (B500)
    //   0x122: CMP R0, #1 (2801)
    //   0x124: BNE 0x12E (0x124+4+6=0x12E -> D103)
    //   0x126: BL 0x160 (0x126+4+0x36=0x160 -> F000 F81B)
    //   0x12A: POP {PC} (BD00)
    //   0x12C: NOP (46C0)
    //   0x12E: BL 0x180 (0x12E+4+0x4E=0x180 -> F000 F827)
    //   0x132: POP {PC} (BD00)
    image.writeUInt16LE(0xb500, 0x120);
    image.writeUInt16LE(0x2801, 0x122);
    image.writeUInt16LE(0xd103, 0x124);
    image.writeUInt16LE(0xf000, 0x126);
    image.writeUInt16LE(0xf81b, 0x128);
    image.writeUInt16LE(0xbd00, 0x12a);
    image.writeUInt16LE(0x46c0, 0x12c);
    image.writeUInt16LE(0xf000, 0x12e);
    image.writeUInt16LE(0xf827, 0x130);
    image.writeUInt16LE(0xbd00, 0x132);

    // 0x160 (heavy_work): MOVS R1, #80 (2150); SUBS R1, #1 (3901); BNE 0x162 (D1FD); BX LR (4770)
    image.writeUInt16LE(0x2150, 0x160);
    image.writeUInt16LE(0x3901, 0x162);
    image.writeUInt16LE(0xd1fd, 0x164);
    image.writeUInt16LE(0x4770, 0x166);

    // 0x180 (light_tick): ADDS R2, #1 (3201); BX LR (4770)
    image.writeUInt16LE(0x3201, 0x180);
    image.writeUInt16LE(0x4770, 0x182);

    const symElf = buildMinimalSectionOnlyElf({
        progbitsAddr: 0x08000000,
        progbitsData: image,
        symbols: [
            { name: 'HeavyTimer_IRQ', addr: 0x080000d0, size: 16 },
            { name: 'LightTick_IRQ', addr: 0x080000e0, size: 16 },
            { name: 'shared_dispatch', addr: 0x08000100, size: 16 },
            { name: 'shared_callback', addr: 0x08000120, size: 32 },
            { name: 'heavy_work', addr: 0x08000160, size: 16 },
            { name: 'light_tick', addr: 0x08000180, size: 8 },
        ],
    });

    let tickIdx = 0;
    const report = await analyzeFirmware({
        firmware: image,
        symbolsElf: symElf,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 4000,
        tickIntervalCycles: 500,
        isrPeriods: { HeavyTimer_IRQ: 1000, LightTick_IRQ: 1000 },
        beforeRun(ex, handle) {
            ex.cortex_emu_write32(handle, 0xe000e100, (1 << 16) | (1 << 22));
            ex.cortex_emu_write32(handle, 0xe000e410, 0x00000040); // IRQ 16 prio 1
            ex.cortex_emu_write32(handle, 0xe000e414, 0x00c00000); // IRQ 22 prio 3
        },
        onTick(ex, handle) {
            tickIdx++;
            if (tickIdx === 1 || tickIdx === 4) ex.cortex_emu_trigger_irq(handle, 16);
            if (tickIdx === 2 || tickIdx === 5) ex.cortex_emu_trigger_irq(handle, 22);
        },
    });

    assert.equal(report.faults, 0);
    const heavy = report.routines.find(r => r.name === 'HeavyTimer_IRQ');
    const light = report.routines.find(r => r.name === 'LightTick_IRQ');
    assert.ok(heavy && light, 'both ISRs profiled');
    assert.ok(heavy.hybridWcetCycles > 300, `HeavyTimer_IRQ includes heavy_work (${heavy.hybridWcetCycles})`);
    assert.ok(light.hybridWcetCycles < 120, `LightTick_IRQ must not inherit heavy_work (${light.hybridWcetCycles})`);

    const lightRta = report.rta.find(t => t.id.includes('LightTick_IRQ'));
    assert.ok(lightRta && lightRta.schedulable, 'LightTick_IRQ is schedulable after context-sensitive callback specialization');
});
