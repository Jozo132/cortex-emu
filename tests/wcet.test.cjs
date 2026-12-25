'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const {
    analyzeFirmware,
    parseElf32,
    computeResponseTimeAnalysis,
        verifyWcetReport,
    formatWcetReport,
    getTimingModel,
} = require('../scripts/wcet.cjs');

test('N76E003 uses native instruction metadata for bounded WCET and annotated RTA', async () => {
    // LCALL 5, idle loop, MOV R0,#4, DJNZ R0,7, RET.
    const firmware = Buffer.from([0x12, 0, 5, 0x80, 0xfe, 0x78, 4, 0xd8, 0xfe, 0x22]);
    const options = { mcu: 'n76e003', firmware, cycles: 200,
        tasks: [{ id: 'job', entryPc: 5, priority: 0, periodCycles: 64 }] };
    const bounded = await analyzeFirmware({ ...options, loopBounds: { '0x7': 4 } });
    assert.equal(bounded.faults, 0);
    const job = bounded.routines.find(r => r.entryPc === '0x5');
    assert.equal(job.measuredWcetCycles, 23);
    assert.ok(job.hybridWcetCycles >= 23);
    assert.equal(bounded.rta[0].responseCycles, job.hybridWcetCycles);
    assert.equal(bounded.rta[0].rtaStatus, 'conditional');
    assert.equal(bounded.timingModel.calibration, 'partial-silicon-calibration');

    const unresolved = await analyzeFirmware(options);
    assert.equal(unresolved.rta[0].rtaStatus, 'unresolved-wcet');
    assert.equal(unresolved.rta[0].responseCycles, null);
});

test('N76E003 Timer 0/1 WCET and RTA include hardware entry and release delay', async () => {
    const firmware = Buffer.alloc(0x40);
    firmware.set([0x02, 0x00, 0x20]); // LJMP main
    firmware.set([0xc2, 0x8c, 0x32], 0x0b); // CLR TR0; RETI
    firmware.set([0xc2, 0x8e, 0x32], 0x1b); // CLR TR1; RETI
    firmware.set([
        0x75, 0x8e, 0x18, // Both timers clocked by SYSCLK
        0x75, 0x89, 0x11, // Mode 1
        0x75, 0x8c, 0xff, 0x75, 0x8a, 0xf0, // Timer 0 overflows after 16 clocks
        0x75, 0x8d, 0xff, 0x75, 0x8b, 0xe5, // Timer 1 overflows during Timer 0 entry
        0x75, 0xb8, 0x02, // Timer 0 higher priority
        0x75, 0xa8, 0x8a, // Enable Timer 0/1 interrupts
        0x43, 0x88, 0x50, // Start both timers
        0x80, 0xfe,       // Idle loop
    ], 0x20);
    const tasks = [
        { id: 'timer0', entryPc: 0x0b, priority: 0, periodCycles: 64 },
        { id: 'timer1', entryPc: 0x1b, priority: 1, periodCycles: 128 },
    ];
    const options = { mcu: 'n76e003', firmware, cycles: 300, tasks };
    const report = await analyzeFirmware(options);
    assert.equal(report.faults, 0);
    assert.equal(report.vectorsDetected, 2);
    const isrs = report.routines.filter(routine => routine.isIsr);
    assert.equal(isrs.length, 2);
    for (const isr of isrs) {
        assert.equal(isr.measuredWcetCycles, 13);
        assert.equal(isr.hybridWcetCycles, 13);
    }
    assert.deepEqual(report.rta.map(x => [x.wcetCycles, x.responseCycles, x.rtaStatus]),
        [[13, 30, 'conditional'], [13, 43, 'conditional']]);

    const disabled = Buffer.from(firmware);
    disabled[0x37] = 0x82; // Clear ET1, leaving its vector unexercised.
    const unresolved = await analyzeFirmware({ ...options, firmware: disabled });
    assert.equal(unresolved.vectorsDetected, 1);
    assert.equal(unresolved.rta[1].rtaStatus, 'unresolved-wcet');
    assert.equal(unresolved.rta[1].responseCycles, null);
});

test('N76E003 treats Timer 2 and 3 as interrupt tasks only when dispatched', async () => {
    for (const [vector, control, low, enable, mask, start] of [
        [0x2b, 0xc8, 0xcc, 0x9b, 0x80, 4], [0x83, 0xc4, 0xc5, 0x9c, 2, 8],
    ]) {
        const firmware = Buffer.alloc(0xc0);
        firmware.set([2, 0, 0x90]);
        firmware.set([0x75, control, 0, 0xc2, 0x8c, 0x32], vector); // Stop tested timer and reference, RETI
        firmware.set([0x75, low, 0xf0, 0x75, low + 1, 0xff, 0x75, enable, mask,
            0x75, 0xa8, 0x80, 0x75, control, start, 0x80, 0xfe], 0x90);
        const options = { mcu: 'n76e003', firmware, cycles: 200,
            tasks: [{ id: 'timer', entryPc: vector, priority: 0, periodCycles: 128 }] };
        const report = await analyzeFirmware(options);
        assert.equal(report.vectorsDetected, 1);
        assert.equal(report.rta[0].rtaStatus, 'conditional');
        assert.equal(report.rta[0].wcetCycles, 16);
        assert.equal(report.rta[0].responseCycles, 33);
        firmware[0x98] = 0;
        assert.equal((await analyzeFirmware(options)).rta[0].rtaStatus, 'unresolved-wcet');
    }
});

test('N76E003 isolated response covers silicon through RETI with bounded foreground blocking', async () => {
    const evidence = require('../coverage/n76e003-timing.json').throughReti;
    for (const [timer, vector] of evidence.vectors.entries()) {
        const firmware = Buffer.alloc(256);
        firmware.set([2, 0, 0xb0]);
        const stop = [[0xc2, 0x8c], [0xc2, 0x8e], [0x75, 0xc8, 0], [0x75, 0xc4, 0]][timer];
        // Same handler as the bench. Redirect the stacked PC to a common landing pad.
        firmware.set([...stop, 0x75, 0x63, 0xa0, 0x75, 0x64, 0, 0x32], vector);
        firmware.set([0xc2, timer === 0 ? 0x8e : 0x8c, 0x80, 0xfe], 0xa0);
        const low = [0x8a, 0x8b, 0xcc, 0xc5][timer];
        const high = low + (timer < 2 ? 2 : 1);
        const enable = timer < 2 ? [] : [0x75, timer === 2 ? 0x9b : 0x9c, timer === 2 ? 0x80 : 2];
        const start = timer < 2 ? [0x75, 0x88, 0x50] : [0xd2, 0x8c, 0x75, timer === 2 ? 0xc8 : 0xc4, timer === 2 ? 4 : 8];
        firmware.set([0x75, 0x81, 0x62, 0x75, 0x89, 0x11, 0x75, 0x8e, 0x18,
            0x75, low, 0xe8, 0x75, high, 0xff, ...enable, 0x75, 0xa8, [0x82, 0x88, 0x80, 0x80][timer],
            ...start, ...Array(16).fill(0xa4)], 0xb0);
        const report = await analyzeFirmware({ mcu: 'n76e003', firmware, cycles: 200,
            tasks: [{ id: 'timer', entryPc: vector, priority: 0, periodCycles: 128, blockingCycles: 3 }] });
        const [row] = report.rta;
        assert.equal(report.faults, 0);
        assert.equal(row.rtaStatus, 'conditional');
        assert.equal(row.wcetCycles, evidence.serviceCycles[timer]);
        assert.equal(row.responseCycles, evidence.conditionalResponseCycles[timer]);
        assert.ok(row.responseCycles >= evidence.maxRawResidual[timer] - evidence.instrumentationCycles[timer]);
    }
});

test('N76E003 invalidates time bounds after temporary SYSCLK division', async () => {
    const firmware = Buffer.from([0x75, 0x95, 2, 0x75, 0x95, 0, 0x12, 0, 11, 0x80, 0xfe, 0x22]);
    const report = await analyzeFirmware({ mcu: 'n76e003', firmware, cycles: 100,
        tasks: [{ id: 'job', entryPc: 11, priority: 0, periodCycles: 64 }] });
    assert.equal(report.faults, 0);
    assert.ok(report.validationErrors.some(error => error.kind === 'variable-sysclk'));
    assert.ok(report.routines.every(r => r.hybridWcetUs === null && r.wcetUs === null));
    assert.ok(report.routines.some(r => r.unresolvedReasons.some(reason => reason.kind === 'variable-sysclk')));
    assert.equal(report.rta[0].responseCycles, null);
});

test('N76E003 APROM programming blocks fixed-image WCET and response bounds', async () => {
    const unlock = [0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55];
    const firmware = Buffer.from([...unlock, 0x75, 0x9f, 1, ...unlock, 0x75, 0xa5, 1,
        0x75, 0xa7, 0x43, 0x75, 0xaf, 0x21, ...unlock, 0x75, 0xa4, 1, 0x80, 0xfe]);
    const report = await analyzeFirmware({ mcu: 'n76e003', firmware, cycles: 500,
        tasks: [{ id: 'flash', entryPc: 0, priority: 0, periodCycles: 1000 }] });
    assert.equal(report.faults, 0);
    assert.ok(report.validationErrors.some(error => error.kind === 'aprom-modified'));
    assert.equal(report.rta[0].rtaStatus, 'unresolved-wcet');
});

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

test('STM32F103 WCET uses the measured timer envelope and keeps partial timing explicit', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const timing = getTimingModel('stm32f103c8');
    assert.equal(timing.calibration, 'partial-silicon-calibration');
    assert.equal(timing.mmioWaitStates, 8);
    assert.equal(timing.irqEntryCycles, 18);
    assert.equal(timing.irqExitCycles, 12);
    assert.equal(engine.classifyWcetBound({ calibration: timing.calibration }), 'estimated-bound');
    const instruction = engine.decodeThumbMeta(() => 0x6801, 0x20000800); // LDR r1,[r0]
    assert.equal(engine.evaluateInsnTiming(instruction, timing).cycles, 10);
    assert.equal(engine.evaluateInsnTiming({ ...instruction, pc: 0x08000000 }, timing).cycles, 12);
    const wide = engine.decodeThumbMeta(address => address === 0x20000800 ? 0xf3af : 0x8000, 0x20000800);
    assert.equal(wide.size, 4);
    assert.equal(engine.evaluateInsnTiming(wide, timing).cycles, 2);
    assert.equal(getTimingModel('stm32f103c8', { mmioWaitStates: 16 }).mmioWaitStates, 16);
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

    // 1. Nominal run without abstract interpretation exercises R0=4 only -> 0x92 loop is flagged as UNBOUNDED in static CFG
    const nominal = await analyzeFirmware({
        firmware: image,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 200,
        disableAbstractInterpretation: true,
    });
    assert.equal(nominal.timingModel.calibration, 'silicon-calibrated');
    assert.ok(nominal.unboundedLoops.some(u => u.headerPc === '0x8000092'), 'unexercised static loop flagged as UNBOUNDED');

    // 1b. With abstract interpretation enabled, MOVS R1, #3 proves the 0x92 countdown bound (=3) automatically
    const proven = await analyzeFirmware({
        firmware: image,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 200,
    });
    assert.ok(!proven.unboundedLoops.some(u => u.headerPc === '0x8000092'), 'abstract interpretation proves MOVS R1,#3 countdown loop automatically');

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
    assert.equal(fnNom.hybridWcetCycles, null, 'unbounded loop yields null (unbounded) hybrid WCET, not a finite underestimate');
    assert.equal(fnNom.wcetClassification, 'unresolved');
    assert.ok(fnAnn.hybridWcetCycles > 0, 'annotated 100-iter branch produces finite hybrid WCET');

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

test('STM32F103 WCET loads Flash and SRAM images at their link addresses on every pass', async () => {
    for (const base of [0x08000000, 0x20000000]) {
        const image = Buffer.alloc(0x70);
        image.writeUInt32LE(0x20005000, 0);
        image.writeUInt32LE(base + 0x41, 4);
        image.writeUInt32LE(0xf80ef000, 0x40); // BL to base + 0x60
        image.writeUInt16LE(0xe7fe, 0x44);     // B .
        image.writeUInt32LE(0x8000f3af, 0x60); // NOP.W
        image.writeUInt16LE(0x4770, 0x64);     // BX LR
        let firmware = buildMinimalSectionOnlyElf({
            progbitsAddr: base,
            progbitsData: image,
            symbols: [{ name: 'routine', addr: base + 0x60, size: 6 }],
        });
        if (base === 0x20000000) {
            const phoff = firmware.length;
            firmware = Buffer.concat([firmware, Buffer.alloc(32)]);
            firmware.writeUInt32LE(phoff, 28);
            firmware.writeUInt16LE(32, 42);
            firmware.writeUInt16LE(1, 44);
            firmware.writeUInt32LE(1, phoff);
            firmware.writeUInt32LE(64, phoff + 4);
            firmware.writeUInt32LE(base, phoff + 8);
            firmware.writeUInt32LE(base, phoff + 12);
            firmware.writeUInt32LE(image.length, phoff + 16);
            firmware.writeUInt32LE(image.length + 4, phoff + 20);
            firmware.writeUInt32LE(5, phoff + 24);
        }
        const report = await analyzeFirmware({
            firmware,
            mcu: 'stm32f103c8',
            cycles: 90,
            sweep: true,
            beforeRun(ex, handle) {
                if (base === 0x20000000) {
                    assert.equal(ex.cortex_emu_read32(handle, base + image.length), 0);
                    ex.cortex_emu_write32(handle, base + image.length, 0xdeadbeef);
                }
            },
        });
        assert.equal(report.faults, 0);
        assert.equal(report.activeVtor, '0x' + base.toString(16));
        const routine = report.routines.find(item => item.name === 'routine');
        assert.equal(routine.calls, 4);
        assert.ok(routine.hybridWcetCycles >= routine.wcetCycles);
        assert.equal(verifyWcetReport(report, { strict: true, requireCalibratedTiming: true }).ok, false);
    }
});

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
        isrPeriods: { SysTick_Handler: 150 },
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
    assert.ok(tailCaller && tailCaller.hybridWcetCycles < 50, `tail_caller must not inflate hybrid WCET (got ${tailCaller?.hybridWcetCycles})`);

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
    const baseOpts = {
        firmware: image,
        symbolsElf: symElf,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 4000,
        tickIntervalCycles: 500,
        loopBounds: { '0x8000162': 80 },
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
    };

    // Without abstract interpretation or explicit isrCallees, LightTick_IRQ conservatively includes heavy_work (WCET-12)
    const conservative = await analyzeFirmware({ ...baseOpts, disableAbstractInterpretation: true });
    assert.equal(conservative.faults, 0);
    const lightCons = conservative.routines.find(r => r.name === 'LightTick_IRQ');
    assert.ok(lightCons && lightCons.hybridWcetCycles > 300, 'context-insensitive conservative analysis does not exclude statically reachable heavy_work');

    // With default context-sensitive abstract interpretation (no isrCallees needed), LightTick_IRQ proves r0!=1 and specializes automatically
    tickIdx = 0;
    const autoSpec = await analyzeFirmware(baseOpts);
    assert.equal(autoSpec.faults, 0);
    const lightAuto = autoSpec.routines.find(r => r.name === 'LightTick_IRQ');
    assert.ok(lightAuto && lightAuto.hybridWcetCycles < lightCons.hybridWcetCycles, `context-sensitive abstract interpretation specializes LightTick_IRQ automatically (${lightAuto?.hybridWcetCycles})`);

    // With explicit isrCallees annotation (even with abstract interpretation disabled), LightTick_IRQ specializes cleanly and RTA reports conditional schedulability
    tickIdx = 0;
    const report = await analyzeFirmware({
        ...baseOpts,
        disableAbstractInterpretation: true,
        isrCallees: { 38: ['shared_dispatch', 'shared_callback', 'light_tick'] },
    });

    assert.equal(report.faults, 0);
    const heavy = report.routines.find(r => r.name === 'HeavyTimer_IRQ');
    const light = report.routines.find(r => r.name === 'LightTick_IRQ');
    assert.ok(heavy && light, 'both ISRs profiled');
    assert.ok(heavy.hybridWcetCycles > 300, `HeavyTimer_IRQ includes heavy_work (${heavy.hybridWcetCycles})`);
    assert.ok(light.hybridWcetCycles === lightAuto.hybridWcetCycles, `LightTick_IRQ specializes with explicit isrCallees (${light.hybridWcetCycles})`);

    const lightRta = report.rta.find(t => t.id.includes('LightTick_IRQ'));
    assert.ok(lightRta && lightRta.schedulable && lightRta.rtaStatus === 'conditional', 'LightTick_IRQ is schedulable after annotated callback specialization');
});

test('Architecture-independent static CFG, call graph, and loop analysis work for RISC-V (RV32I+C) and Xtensa (2/3-byte)', () => {
    const engine = require('../scripts/wcet-engine.cjs');

    // ── RISC-V RV32I + RV32C mixed 2-byte / 4-byte image ──
    // 0x0000 (main):
    //   0x0000: JAL ra, +0x10 (callee at 0x0010) -> imm=0x10 -> 0x010000EF (4B)
    //   0x0004: C.JR ra (return: q=2, funct3=4, rs1=1, rs2=0, bit12=0 -> 0x8082) (2B)
    // 0x0010 (callee):
    //   0x0010: LW a1, 0(a0) -> 0x00052583 (4B, load)
    //   0x0014: C.BNEZ a0, -4 (branch back to 0x0010: imm=-4 -> bit8=1,bit7:6=3,bit5=1,bit4:3=3,bit2:1=2 -> 0xFD75) (2B)
    //   0x0016: JALR x0, 0(ra) -> 0x00008067 (4B, return)
    // 0x0020 (trap_handler):
    //   0x0020: MRET -> 0x30200073 (4B, exception_return)
    const rvBuf = Buffer.alloc(64, 0);
    rvBuf.writeUInt32LE(0x010000ef, 0x00);
    rvBuf.writeUInt16LE(0x8082, 0x04);
    rvBuf.writeUInt32LE(0x00052583, 0x10);
    rvBuf.writeUInt16LE(0xfd75, 0x14);
    rvBuf.writeUInt32LE(0x00008067, 0x16);
    rvBuf.writeUInt32LE(0x30200073, 0x20);

    const readRv = (addr, width) => (width === 1 ? rvBuf[addr] : rvBuf.readUInt16LE(addr));
    const rvDecode = (pc) => engine.decodeRiscv32Meta(readRv, pc);
    const rvBaseTiming = engine.normalizeTimingModel({
        calibration: 'datasheet-estimated',
        takenBranchPenalty: 1,
        callPenalty: 1,
    });

    const mretMeta = rvDecode(0x20);
    assert.equal(mretMeta.kind, 'exception_return');
    assert.equal(mretMeta.size, 4);

    const rvCfgByEntry = new Map();
    const rvCtx = {
        range: { start: 0, end: 64 },
        dynamicEdges: [],
        measuredLoops: new Map(),
        calleeIsrs: new Map(),
        activeExc: 0,
        loopBounds: { '0x10': 10 },
        loopSafetyFactor: 1.0,
        timing: rvBaseTiming,
        symbols: [
            { name: 'rv_main', addr: 0x00, size: 6 },
            { name: 'rv_callee', addr: 0x10, size: 10 },
        ],
        cache: new Map(),
        cfgByEntry: rvCfgByEntry,
    };

    const rvRes = engine.solveHybridFunctionWcet(rvDecode, 0x00, rvCtx);
    assert.equal(rvRes.unboundedLoops.length, 0);
    assert.ok(rvRes.wcetCycles > 20, `RV32 mixed 2/4-byte WCET computed (${rvRes.wcetCycles})`);

    const rvCg = engine.buildCallGraph([0x00, 0x10], rvCfgByEntry, [], rvCtx.range, rvCtx.symbols);
    assert.equal(rvCg.edges.length, 1);
    assert.equal(rvCg.edges[0].callerPc, '0x0');
    assert.equal(rvCg.edges[0].calleePc, '0x10');
    assert.equal(rvCg.recursiveFunctions.length, 0);

    // ── Processor-specific timing separation (DMA + multicore + cache + memory latency) ──
    const rvContendedTiming = engine.normalizeTimingModel(rvBaseTiming, {
        calibration: 'user-model',
        dmaContentionPerMemAccess: 2,
        multicoreContentionPerMemAccess: 3,
        dcacheMissPenalty: 10,
        dcacheMissProbability: 0.2,
        icacheMissPenalty: 8,
        icacheMissProbability: 0.1,
        memoryRegions: [{ start: 0, end: 64, fetchWaitStates: 1 }],
    });
    const rvContendedCtx = { ...rvCtx, timing: rvContendedTiming, cache: new Map() };
    const rvContendedRes = engine.solveHybridFunctionWcet(rvDecode, 0x00, rvContendedCtx);
    assert.ok(
        rvContendedRes.wcetCycles > rvRes.wcetCycles + 50,
        `DMA/multicore/cache/region latency must increase WCET (${rvRes.wcetCycles} -> ${rvContendedRes.wcetCycles})`
    );
    assert.ok(rvContendedRes.assumptions.includes('contention:dma-modeled'));
    assert.ok(rvContendedRes.assumptions.includes('contention:multicore-modeled'));
    assert.ok(rvContendedRes.assumptions.includes('cache:worst-case-always-miss'));

    // ── Xtensa mixed 2-byte narrow (.n) + 3-byte standard image ──
    // 0x0000: CALL0 +0x10 -> offset = (0x10 - 0x00 - 4) >> 2 = 3 -> (3 << 6) | 5 = 0x0000C5 (3B)
    // 0x0003: RET.N -> 0xF00D (2B)
    // 0x0010: L32I.N (op0=0x8 -> 0x0008, 2B)
    // 0x0012: RET.N -> 0xF00D (2B)
    const xtBuf = Buffer.alloc(64, 0);
    xtBuf[0] = 0xc5; xtBuf[1] = 0x00; xtBuf[2] = 0x00;
    xtBuf.writeUInt16LE(0xf00d, 3);
    xtBuf.writeUInt16LE(0x0008, 0x10);
    xtBuf.writeUInt16LE(0xf00d, 0x12);

    const readXt = (addr, width) => (width === 1 ? xtBuf[addr] : xtBuf.readUInt16LE(addr));
    const xtDecode = (pc) => engine.decodeXtensaMeta(readXt, pc);
    assert.equal(xtDecode(0x00).size, 3);
    assert.equal(xtDecode(0x00).kind, 'call');
    assert.equal(xtDecode(0x00).target, 0x10);
    assert.equal(xtDecode(0x03).size, 2);
    assert.equal(xtDecode(0x03).kind, 'return');

    const xtCtx = {
        range: { start: 0, end: 64 },
        dynamicEdges: [],
        measuredLoops: new Map(),
        calleeIsrs: new Map(),
        activeExc: 0,
        loopBounds: {},
        loopSafetyFactor: 1.0,
        timing: rvBaseTiming,
        symbols: [
            { name: 'xt_main', addr: 0x00, size: 5 },
            { name: 'xt_leaf', addr: 0x10, size: 4 },
        ],
        cache: new Map(),
        cfgByEntry: new Map(),
    };
    const xtRes = engine.solveHybridFunctionWcet(xtDecode, 0x00, xtCtx);
    assert.equal(xtRes.unboundedLoops.length, 0);
    assert.ok(xtRes.wcetCycles >= 6, `Xtensa 2/3-byte WCET computed (${xtRes.wcetCycles})`);
});

test('Explicit WCET provenance distinguishes calibrated, estimated, conditional, and unresolved bounds (including recursion & indirect calls)', () => {
    const engine = require('../scripts/wcet-engine.cjs');

    // Synthetic decoder with:
    //   0x10: recursive_fn -> calls 0x10 (recursion!)
    //   0x20: indirect_fn  -> indirect_call (no dynamic targets!)
    //   0x30: clean_fn     -> alu + return
    const prog = new Map([
        [0x10, { pc: 0x10, size: 4, kind: 'call', target: 0x10, nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x14, { pc: 0x14, size: 2, kind: 'return', nextPc: 0x16, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x20, { pc: 0x20, size: 4, kind: 'indirect_call', nextPc: 0x24, fallsThrough: true, memOps: 0, baseCycles: 2 }],
        [0x24, { pc: 0x24, size: 2, kind: 'return', nextPc: 0x26, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x30, { pc: 0x30, size: 2, kind: 'alu', nextPc: 0x32, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x32, { pc: 0x32, size: 2, kind: 'return', nextPc: 0x34, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const decode = (pc) => prog.get(pc);
    const symbols = [
        { name: 'recursive_fn', addr: 0x10, size: 6 },
        { name: 'indirect_fn', addr: 0x20, size: 6 },
        { name: 'clean_fn', addr: 0x30, size: 4 },
    ];
    const makeCtx = (calibration, extra = {}) => ({
        range: { start: 0, end: 0x100 },
        dynamicEdges: [],
        measuredLoops: new Map(),
        calleeIsrs: new Map(),
        activeExc: 0,
        loopBounds: {},
        loopSafetyFactor: 1.0,
        timing: engine.normalizeTimingModel({ calibration, ...extra }),
        symbols,
        cache: new Map(),
        cfgByEntry: new Map(),
    });

    // 1. Recursive function -> unresolved
    const recCtx = makeCtx('silicon-calibrated');
    const recRes = engine.solveHybridFunctionWcet(decode, 0x10, recCtx);
    assert.equal(engine.classifyWcetBound({ calibration: 'silicon-calibrated', ...recRes }), 'unresolved');
    assert.ok(recRes.unresolvedReasons.some(r => r.kind === 'recursion'));
    const recCg = engine.buildCallGraph([0x10], recCtx.cfgByEntry, [], recCtx.range, symbols);
    assert.deepEqual(recCg.recursiveFunctions, ['0x10']);

    // 2. Unresolved indirect call -> unresolved
    const indCtx = makeCtx('silicon-calibrated');
    const indRes = engine.solveHybridFunctionWcet(decode, 0x20, indCtx);
    assert.equal(engine.classifyWcetBound({ calibration: 'silicon-calibrated', ...indRes }), 'unresolved');
    assert.ok(indRes.unresolvedReasons.some(r => r.kind === 'unresolved-indirect-call'));

    // 3. Clean function with silicon-calibrated model -> calibrated-bound
    const calCtx = makeCtx('silicon-calibrated');
    const calRes = engine.solveHybridFunctionWcet(decode, 0x30, calCtx);
    assert.equal(engine.classifyWcetBound({ calibration: 'silicon-calibrated', ...calRes }), 'calibrated-bound');

    // 4. Clean function with datasheet-estimated model -> estimated-bound
    const estCtx = makeCtx('datasheet-estimated');
    const estRes = engine.solveHybridFunctionWcet(decode, 0x30, estCtx);
    assert.equal(engine.classifyWcetBound({ calibration: 'datasheet-estimated', ...estRes }), 'estimated-bound');

    // 5. Clean function with DMA contention -> conditional-bound
    const condCtx = makeCtx('silicon-calibrated', { dmaContentionPerMemAccess: 2 });
    const condRes = engine.solveHybridFunctionWcet(decode, 0x30, condCtx);
    assert.equal(engine.classifyWcetBound({ calibration: 'silicon-calibrated', ...condRes }), 'conditional-bound');
});

test('WCET soundness: conservative upper-bound guarantees across all 9 underestimation hazards', async () => {
    const engine = require('../scripts/wcet-engine.cjs');

    // 1. Worst-case cache penalty (not miss-probability average) + flash wait states applied by default
    const baseTiming = engine.normalizeTimingModel({ flashWaitStates: 0, cacheMissPenalty: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });
    const wsTiming = engine.normalizeTimingModel({ flashWaitStates: 3, cacheMissPenalty: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });
    const cacheWcTiming = engine.normalizeTimingModel({ flashWaitStates: 0, cacheMissPenalty: 8, cacheMissProbability: 0.05, dcacheMissPenalty: 6, dcacheMissProbability: 0.05, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });
    const cacheProbTiming = engine.normalizeTimingModel({ flashWaitStates: 0, cacheMode: 'probabilistic', cacheMissPenalty: 8, cacheMissProbability: 0.05, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });

    const aluMeta = { pc: 0x0, size: 2, kind: 'alu', nextPc: 0x2, fallsThrough: true, memOps: 0, baseCycles: 1 };
    const loadMeta = { pc: 0x2, size: 2, kind: 'load', nextPc: 0x4, fallsThrough: true, memOps: 1, baseCycles: 1 };
    assert.equal(engine.evaluateInsnTiming(aluMeta, baseTiming).cycles, 1);
    assert.equal(engine.evaluateInsnTiming(aluMeta, wsTiming).cycles, 4, 'flashWaitStates=3 adds 3 cycles per fetch by default');
    assert.equal(engine.evaluateInsnTiming(aluMeta, cacheWcTiming).cycles, 9, 'worst-case cache mode applies full icacheMissPenalty (1+8), not 8*0.05');
    assert.equal(engine.evaluateInsnTiming(loadMeta, cacheWcTiming).cycles, 15, 'worst-case cache mode applies full icache+dcache miss penalty (1+8+6)');

    // Probabilistic cache mode must be flagged as unresolved (non-conservative)
    const leafProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'alu', nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x12, { pc: 0x12, size: 2, kind: 'return', nextPc: 0x14, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const probRes = engine.solveHybridFunctionWcet(pc => leafProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: cacheProbTiming, symbols: [], cache: new Map(),
    });
    assert.equal(engine.classifyWcetBound({ calibration: 'silicon-calibrated', ...probRes }), 'unresolved');
    assert.ok(probRes.unresolvedReasons.some(r => r.kind === 'probabilistic-cache-model'));

    // 2. Unbounded recursion returns Infinity (NOT 0); annotated recursionBounds unrolls cleanly
    const recProg = new Map([
        [0x10, { pc: 0x10, size: 4, kind: 'call', target: 0x10, nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 2 }],
        [0x14, { pc: 0x14, size: 2, kind: 'return', nextPc: 0x16, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const recUnbounded = engine.solveHybridFunctionWcet(pc => recProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(recUnbounded.wcetCycles, Infinity, 'unbounded recursion must return Infinity, never 0');
    assert.ok(recUnbounded.unresolvedReasons.some(r => r.kind === 'recursion'));

    const recBounded = engine.solveHybridFunctionWcet(pc => recProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, recursionBounds: { '0x10': 3 },
        timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(recBounded.wcetCycles, 9, 'recursion depth 3 unrolls to 3 * (2 + 1) = 9 cycles');
    assert.equal(engine.classifyWcetBound({ calibration: 'silicon-calibrated', ...recBounded }), 'conditional-bound');

    // 3. Unrecognized instruction encodings flagged as unknown/unresolved (NOT 1 cycle)
    const badThumb = Buffer.from([0xff, 0xff, 0xff, 0xff]); // 0xFFFF 0xFFFF undefined Thumb-32
    const badThumbMeta = engine.decodeThumbMeta((a) => badThumb.readUInt16LE(a), 0);
    assert.equal(badThumbMeta.kind, 'unknown');
    assert.equal(badThumbMeta.unresolved, true);
    const badRv = Buffer.from([0x00, 0x00, 0x00, 0x00]); // 0x0000 illegal compressed RV32
    const badRvMeta = engine.decodeRiscv32Meta((a) => badRv.readUInt16LE(a), 0);
    assert.equal(badRvMeta.kind, 'unknown');
    assert.equal(badRvMeta.unresolved, true);
    const badRes = engine.solveHybridFunctionWcet(pc => engine.decodeRiscv32Meta((a) => badRv.readUInt16LE(a), pc), 0, {
        range: { start: 0, end: 4 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(badRes.wcetCycles, Infinity, 'unknown instruction yields Infinity, never 1 cycle');
    assert.ok(badRes.unresolvedReasons.some(r => r.kind === 'unknown-instruction'));

    // 4. Observed dynamic max loop iterations alone are NOT a proven conservative bound
    const loopProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'alu', nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: 2 }],
        [0x12, { pc: 0x12, size: 2, kind: 'cond_branch', target: 0x10, nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x14, { pc: 0x14, size: 2, kind: 'return', nextPc: 0x16, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const obsOnly = engine.solveHybridFunctionWcet(pc => loopProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map([['18:16', 5]]), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(engine.classifyWcetBound({ calibration: 'silicon-calibrated', ...obsOnly }), 'unresolved');
    assert.ok(obsOnly.unresolvedReasons.some(r => r.kind === 'unproven-loop-bound'));

    // 5. Nested loop + function call inside inner loop: exact cycle multiplication (outer=3, inner=4, callee=100)
    //   0x10 (H_out): alu (10 cyc) -> 0x12
    //   0x12 (H_in):  call 0x40 (5 cyc) -> 0x16; cond_branch back to 0x12 (0 cyc base, takenExtra=2) -> falls through to 0x18
    //   0x18 (B_out): cond_branch back to 0x10 (3 cyc base, takenExtra=2) -> falls through to 0x1A
    //   0x1A (exit):  return (1 cyc)
    //   0x40 (foo):   alu (99 cyc) -> 0x42 return (1 cyc) => foo = 100 cyc
    const nestedProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'alu', nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: 10 }],
        [0x12, { pc: 0x12, size: 4, kind: 'call', target: 0x40, nextPc: 0x16, fallsThrough: true, memOps: 0, baseCycles: 5 }],
        [0x16, { pc: 0x16, size: 2, kind: 'cond_branch', target: 0x12, nextPc: 0x18, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x18, { pc: 0x18, size: 2, kind: 'cond_branch', target: 0x10, nextPc: 0x1a, fallsThrough: true, memOps: 0, baseCycles: 3 }],
        [0x1a, { pc: 0x1a, size: 2, kind: 'return', nextPc: 0x1c, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x40, { pc: 0x40, size: 2, kind: 'alu', nextPc: 0x42, fallsThrough: true, memOps: 0, baseCycles: 99 }],
        [0x42, { pc: 0x42, size: 2, kind: 'return', nextPc: 0x44, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const nestedRes = engine.solveHybridFunctionWcet(pc => nestedProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: { '0x12': 4, '0x10': 3 }, loopSafetyFactor: 1.0, timing: baseTiming,
        symbols: [{ name: 'outer_fn', addr: 0x10, size: 0x10 }, { name: 'foo', addr: 0x40, size: 8 }], cache: new Map(),
    });
    // Expected exact cycles:
    //   H_out: 3 * 10 = 30
    //   H_in:  3 * 4 * (5 + 1 + 100) + 3 * (4 - 1) * 2 = 12 * 106 + 18 = 1290
    //   B_out: 3 * 3 + (3 - 1) * 2 = 13
    //   exit:  1
    //   Total: 30 + 1290 + 13 + 1 = 1334
    assert.equal(nestedRes.wcetCycles, 1334, 'nested loop + callee costs multiplied across all outer*inner iterations');

    // 6. Indirect call with dynamic-only targets -> unresolved; with explicit indirectTargets -> conditional-bound
    const indProg = new Map([
        [0x10, { pc: 0x10, size: 4, kind: 'indirect_call', nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x14, { pc: 0x14, size: 2, kind: 'return', nextPc: 0x16, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x20, { pc: 0x20, size: 2, kind: 'alu', nextPc: 0x22, fallsThrough: true, memOps: 0, baseCycles: 5 }],
        [0x22, { pc: 0x22, size: 2, kind: 'return', nextPc: 0x24, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x30, { pc: 0x30, size: 2, kind: 'alu', nextPc: 0x32, fallsThrough: true, memOps: 0, baseCycles: 50 }],
        [0x32, { pc: 0x32, size: 2, kind: 'return', nextPc: 0x34, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const indDynOnly = engine.solveHybridFunctionWcet(pc => indProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [{ srcPcNum: 0x10, dstPcNum: 0x20, count: 1 }],
        measuredLoops: new Map(), calleeIsrs: new Map(), activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0,
        timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(engine.classifyWcetBound({ calibration: 'silicon-calibrated', ...indDynOnly }), 'unresolved');
    assert.ok(indDynOnly.unresolvedReasons.some(r => r.kind === 'incomplete-indirect-call'));

    const indAnnotated = engine.solveHybridFunctionWcet(pc => indProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], indirectTargets: { '0x10': [0x20, 0x30] },
        measuredLoops: new Map(), calleeIsrs: new Map(), activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0,
        timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(indAnnotated.wcetCycles, 53, 'explicit indirectTargets picks worst-case target (50+1) + caller (1+1) = 53');
    assert.equal(engine.classifyWcetBound({ calibration: 'silicon-calibrated', ...indAnnotated }), 'conditional-bound');

    // 7. Static CFG truncation at maxInsns -> explicit incomplete-analysis verdict & Infinity
    const longDecode = (pc) => ({ pc, size: 2, kind: pc >= 0x100 ? 'return' : 'alu', nextPc: pc + 2, fallsThrough: pc < 0x100, memOps: 0, baseCycles: 1 });
    let decoded = 0;
    const truncRes = engine.solveHybridFunctionWcet(pc => { decoded++; return longDecode(pc); }, 0, {
        range: { start: 0, end: 0x200 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, maxInsns: 10, timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(decoded, 10, 'an undecoded fall-through must not restart traversal as a tail call');
    assert.equal(truncRes.cfgTruncated, true);
    assert.equal(truncRes.wcetCycles, Infinity);
    assert.ok(truncRes.unresolvedReasons.some(r => r.kind === 'cfg-truncated'));

    // 8. RTA refuses to treat inferred average ISR period as conservative minimum interarrival time
    const unsafeRta = computeResponseTimeAnalysis([
        { id: 'Sporadic_IRQ', priority: 0, wcetCycles: 50, periodCycles: null, observedAvgPeriodCycles: 500, periodSource: 'inferred-average-unsafe' },
    ]);
    assert.equal(unsafeRta[0].schedulable, false);
    assert.equal(unsafeRta[0].responseCycles, null);
    assert.equal(unsafeRta[0].rtaStatus, 'unresolved-isr-period');
});

test('WCET re-assessment (WCET-10..WCET-19): fail-closed gate, RTA edge cases, irreducible CFG, out-of-range targets, decoder & annotation validation', async () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const baseTiming = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });

    // WCET-10: verifyWcetReport is fail-closed on null/unresolved WCET against deadline
    const gateNull = verifyWcetReport({
        faults: 0, deadlineUs: 500, unboundedLoops: [], validationErrors: [],
        routines: [{ name: 'fn', entryPc: '0x10', hybridWcetCycles: null, hybridWcetUs: null, wcetClassification: 'unresolved', unresolvedReasons: [{ kind: 'unbounded-loop' }] }],
        rta: [],
    }, { strict: true, checkDeadline: true });
    assert.equal(gateNull.ok, false);
    assert.equal(gateNull.verdict, 'INCONCLUSIVE');

    // WCET-11: RTA rejects finite WCET when wcetClassification === 'unresolved'
    const rtaUnres = computeResponseTimeAnalysis([
        { id: 'IRQ0', priority: 0, wcetCycles: 50, wcetClassification: 'unresolved', periodCycles: 1000, deadlineCycles: 1000 },
    ]);
    assert.equal(rtaUnres[0].schedulable, false);
    assert.equal(rtaUnres[0].rtaStatus, 'unresolved-wcet');

    // WCET-13: createMachineDecoder rejects unknown kind or missing/zero baseCycles (no 1-cycle fallback)
    const badDec = engine.createMachineDecoder({
        decodeMeta: () => ({ address: 0x10n, length: 4, kind: 999, flags: 0, target: 0n, nextAddress: 0x14n, memOps: 0, baseCycles: 0 }),
    }, 0);
    const badMeta = badDec(0x10);
    assert.equal(badMeta.kind, 'unknown');
    assert.equal(badMeta.unresolved, true);
    assert.equal(badMeta.baseCycles, null);

    // WCET-14: Irreducible CFG cycle (two-entry loop 0x20 <-> 0x30 from 0x10) returns Infinity, not 0
    //   0x10: cond_branch -> 0x30, falls through -> 0x20
    //   0x20: cond_branch -> 0x30, falls through -> 0x40 (exit)
    //   0x30: branch -> 0x20
    //   0x40: return
    const irredProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'cond_branch', target: 0x30, nextPc: 0x20, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x20, { pc: 0x20, size: 2, kind: 'cond_branch', target: 0x30, nextPc: 0x40, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x30, { pc: 0x30, size: 2, kind: 'branch', target: 0x20, nextPc: 0x32, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x40, { pc: 0x40, size: 2, kind: 'return', nextPc: 0x42, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const irredRes = engine.solveHybridFunctionWcet(pc => irredProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(irredRes.wcetCycles, Infinity, 'irreducible CFG cycle must return Infinity');
    assert.ok(irredRes.unresolvedReasons.some(r => r.kind === 'irreducible-cfg-cycle'));

    // WCET-15: Out-of-range direct call and invalid annotated indirect target return Infinity
    const oorProg = new Map([
        [0x10, { pc: 0x10, size: 4, kind: 'call', target: 0x20000000, nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x14, { pc: 0x14, size: 2, kind: 'return', nextPc: 0x16, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const oorRes = engine.solveHybridFunctionWcet(pc => oorProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(oorRes.wcetCycles, Infinity);
    assert.ok(oorRes.unresolvedReasons.some(r => r.kind === 'out-of-range-call'));

    // WCET-16: Single-task RTA with WCET=200 > deadline=100 (period=1000) MUST return schedulable=false
    const rtaSingle = computeResponseTimeAnalysis([
        { id: 'Single_IRQ', priority: 0, wcetCycles: 200, periodCycles: 1000, deadlineCycles: 100 },
    ]);
    assert.equal(rtaSingle[0].schedulable, false, 'WCET 200 > deadline 100 must be unschedulable');
    assert.equal(rtaSingle[0].responseCycles, 200);

    // Same-priority blocking + explicit blockingCycles
    const rtaSamePrio = computeResponseTimeAnalysis([
        { id: 'A', priority: 1, wcetCycles: 60, periodCycles: 500, deadlineCycles: 100, blockingCycles: 10 },
        { id: 'B', priority: 1, wcetCycles: 50, periodCycles: 500, deadlineCycles: 100 },
    ]);
    // A: 60 + 10 (blocking) + 50 (same-prio B) = 120 > 100 -> unschedulable
    assert.equal(rtaSamePrio[0].schedulable, false);
    assert.equal(rtaSamePrio[0].responseCycles, 120);

    // WCET-17: Unverified FPU & SVC/WFI system traps rejected unless explicitly bounded; MOV PC, R0 -> indirect_branch
    const movPcBuf = Buffer.from([0x87, 0x46]); // MOV PC, R0 (0x4687)
    assert.equal(engine.decodeThumbMeta((a) => movPcBuf.readUInt16LE(a), 0).kind, 'indirect_branch');
    const svcBuf = Buffer.from([0x00, 0xdf]); // SVC #0 (0xDF00)
    const svcMeta = engine.decodeThumbMeta((a) => svcBuf.readUInt16LE(a), 0);
    assert.equal(svcMeta.systemTrap, true);
    assert.equal(engine.evaluateInsnTiming(svcMeta, baseTiming).unresolved, true);
    const fpuMeta = { pc: 0x0, size: 4, kind: 'fpu', nextPc: 0x4, fallsThrough: true, memOps: 0, baseCycles: 2 };
    assert.equal(engine.evaluateInsnTiming(fpuMeta, baseTiming).unresolved, true);
    assert.equal(engine.evaluateInsnTiming(fpuMeta, engine.normalizeTimingModel({ fpuCycles: 14 })).cycles, 14);

    // WCET-19: Annotation validation & observed-vs-annotated contradiction detection
    const valErrs = engine.validateAnnotations({
        loopBounds: { '0x10': 0, '0x20': -5, '0x30': 1.5 },
        recursionBounds: { '0x40': 0 },
        isrPeriods: { IRQ0: -10 },
        timing: { flashWaitStates: -1 },
    });
    assert.equal(valErrs.length, 6);

    const loopProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'alu', nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x12, { pc: 0x12, size: 2, kind: 'cond_branch', target: 0x10, nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x14, { pc: 0x14, size: 2, kind: 'return', nextPc: 0x16, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const contradicted = engine.solveHybridFunctionWcet(pc => loopProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map([['18:16', 12]]),
        calleeIsrs: new Map(), activeExc: 0, loopBounds: { '0x10': 5 }, loopSafetyFactor: 1.0,
        timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(contradicted.wcetCycles, Infinity, 'observed 12 iters contradicting annotated bound 5 must invalidate');
    assert.ok(contradicted.unresolvedReasons.some(r => r.kind === 'annotation-contradicted'));
});

test('WCET re-assessment (WCET-20..WCET-28): early-exit loops, empty reports, ISR coverage, indirect branch validation, decoder failure, strict unsafe opts, 120% RTA, timing params, exact deadline', async () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const baseTiming = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });

    // WCET-20: Loop with early exit from header (H -> Exit OR H -> B -> H), bound=3
    //   H (0x10): alu(10) -> 0x12 cond_branch(1, takenExtra=2) -> Exit(0x30) OR fall-through to B(0x14)
    //   B (0x14): alu(40) -> 0x16 branch(1) -> H(0x10)
    //   Exit (0x30): return(1)
    //   Feasible worst-case path (3 visits to H):
    //     H(11) -> B(41) -> H(11) -> B(41) -> H(11) ->(2) Exit(1) = 118 cycles
    //   Previous solver attached loop cost to B so H->Exit got only 14 cycles!
    const earlyExitProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'alu', nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: 10 }],
        [0x12, { pc: 0x12, size: 2, kind: 'cond_branch', target: 0x30, nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x14, { pc: 0x14, size: 2, kind: 'alu', nextPc: 0x16, fallsThrough: true, memOps: 0, baseCycles: 40 }],
        [0x16, { pc: 0x16, size: 2, kind: 'branch', target: 0x10, nextPc: 0x18, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x30, { pc: 0x30, size: 2, kind: 'return', nextPc: 0x32, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const earlyRes = engine.solveHybridFunctionWcet(pc => earlyExitProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: { '0x10': 3 }, loopSafetyFactor: 1.0, timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.ok(earlyRes.wcetCycles >= 118, `early-exit loop bound (${earlyRes.wcetCycles}) must be >= feasible 118 cycles`);

    // WCET-21: Empty report cannot pass verifyWcetReport
    const emptyGate = verifyWcetReport({ routines: [], rta: [] }, { strict: true, checkDeadline: true });
    assert.equal(emptyGate.ok, false);
    assert.equal(emptyGate.verdict, 'INCONCLUSIVE');
    assert.ok(emptyGate.errors.some(e => e.includes('EMPTY ANALYSIS SCOPE')));

    // WCET-22: Unexercised interrupt vector fails strict verification unless explicitly disabled
    const unexGate = verifyWcetReport({
        faults: 0, clockHz: 48000000, deadlineUs: 500, unboundedLoops: [], validationErrors: [],
        routines: [{ name: 'main', entryPc: '0x10', hybridWcetCycles: 10, hybridWcetUs: 0.2, wcetClassification: 'calibrated-bound', unresolvedReasons: [], unsafeAssumptions: [] }],
        rta: [],
        coverage: { unexercisedVectors: [{ exception: 16, addr: '0x8000100', name: 'TIM1_IRQHandler' }], missingEntryPoints: [] },
    }, { strict: true });
    assert.equal(unexGate.ok, false);
    assert.ok(unexGate.errors.some(e => e.includes('UNEXERCISED INTERRUPT VECTOR')));

    // WCET-23: Invalid or contradicted indirect_branch annotation fails closed
    const ibProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'indirect_branch', nextPc: 0x12, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x20, { pc: 0x20, size: 2, kind: 'return', nextPc: 0x22, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x30, { pc: 0x30, size: 2, kind: 'return', nextPc: 0x32, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const ibInvalid = engine.solveHybridFunctionWcet(pc => ibProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], indirectTargets: { '0x10': ['nonexistent_sym'] },
        measuredLoops: new Map(), calleeIsrs: new Map(), activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0,
        timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(ibInvalid.wcetCycles, Infinity);
    assert.ok(ibInvalid.unresolvedReasons.some(r => r.kind === 'invalid-indirect-target'));

    const ibContradicted = engine.solveHybridFunctionWcet(pc => ibProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [{ srcPcNum: 0x10, dstPcNum: 0x30, count: 1 }],
        indirectTargets: { '0x10': [0x20] },
        measuredLoops: new Map(), calleeIsrs: new Map(), activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0,
        timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(ibContradicted.wcetCycles, Infinity);
    assert.ok(ibContradicted.unresolvedReasons.some(r => r.kind === 'annotation-contradicted'));

    // WCET-24: Silent decoder failure (null/zero-size meta) yields Infinity, not 0
    const nullDecRes = engine.solveHybridFunctionWcet(() => null, 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: baseTiming, symbols: [], cache: new Map(),
    });
    assert.equal(nullDecRes.wcetCycles, Infinity);
    assert.ok(nullDecRes.unresolvedReasons.some(r => r.kind === 'decoder-failure' || r.kind === 'missing-cfg-block'));

    // WCET-25: Unsafe opt-in assumption rejected in strict verification
    const unsafeGate = verifyWcetReport({
        faults: 0, clockHz: 48000000, deadlineUs: 500, unboundedLoops: [], validationErrors: [],
        routines: [{ name: 'fn', entryPc: '0x10', hybridWcetCycles: 10, hybridWcetUs: 0.2, wcetClassification: 'conditional-bound', unresolvedReasons: [], unsafeAssumptions: ['unsafe-opt-in:trustObservedLoopBounds'] }],
        rta: [],
    }, { strict: true });
    assert.equal(unsafeGate.ok, false);
    assert.ok(unsafeGate.errors.some(e => e.includes('UNSAFE ASSUMPTION IN STRICT MODE')));

    // WCET-26: Two same-priority tasks with 60%+60%=120% utilization (WCET=6, T=10, D=12) MUST be unschedulable!
    const rta120 = computeResponseTimeAnalysis([
        { id: 'TaskA', priority: 1, wcetCycles: 6, periodCycles: 10, deadlineCycles: 12 },
        { id: 'TaskB', priority: 1, wcetCycles: 6, periodCycles: 10, deadlineCycles: 12 },
    ]);
    assert.equal(rta120[0].schedulable, false);
    assert.equal(rta120[1].schedulable, false);
    assert.equal(rta120[0].rtaStatus, 'utilization-exceeds-100pct');

    // WCET-27: Validation catches negative memoryRegions[].fetchWaitStates, loopSafetyFactor < 1, bad clockHz, bad probs
    const paramErrs = engine.validateAnnotations({
        clockHz: 0,
        loopSafetyFactor: 0.5,
        maxInsns: 0,
        timing: {
            memoryRegions: [{ start: 0, end: 0x100, fetchWaitStates: -2 }],
            cacheMissProbability: 1.5,
            activeCores: 0,
        },
    });
    assert.equal(paramErrs.length, 6);

    // WCET-28: Exact unrounded cycle deadline comparison (1000001 cyc @ 1000 MHz = 1000.001 us > 1000 us,
    // and 4800001 cyc @ 48 MHz = 100000.020833 us; test 48000000 Hz, deadline 100 us = 4800 cyc -> 4801 cyc MUST fail even if rounded)
    const exactDeadlineGate = verifyWcetReport({
        faults: 0, clockHz: 48000000, deadlineUs: 100, unboundedLoops: [], validationErrors: [],
        routines: [{ name: 'tight', entryPc: '0x10', hybridWcetCycles: 4801, hybridWcetUs: 100.0, wcetClassification: 'calibrated-bound', unresolvedReasons: [], unsafeAssumptions: [] }],
        rta: [],
    }, { checkDeadline: true });
    assert.equal(exactDeadlineGate.ok, false);
    assert.equal(exactDeadlineGate.verdict, 'FAIL');
    assert.ok(exactDeadlineGate.errors.some(e => e.includes('WCET DEADLINE EXCEEDED')));

    // requireCalibratedTiming must be enforced even when strict=false!
    const calOnlyGate = verifyWcetReport({
        faults: 0, clockHz: 48000000, deadlineUs: 500, unboundedLoops: [], validationErrors: [],
        timingModel: { calibration: 'datasheet-estimated' },
        routines: [{ name: 'fn', entryPc: '0x10', hybridWcetCycles: 10, hybridWcetUs: 0.2, wcetClassification: 'estimated-bound', unresolvedReasons: [], unsafeAssumptions: [] }],
        rta: [],
    }, { strict: false, requireCalibratedTiming: true });
    assert.equal(calOnlyGate.ok, false);
    assert.ok(calOnlyGate.errors.some(e => e.includes('UNCALIBRATED TIMING MODEL')));
});

test('WCET re-assessment (WCET-29..WCET-36): conditional tail-calls, fall-through, recursive cache isolation, report schema, --check unsafe opts, LDR.W PC, shared ISRs, RTA interferer jitter', async () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const baseTiming = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });

    // WCET-29: Conditional tail-call preserves taken-branch penalty (1 + 2 + 100 + 1 = 104, not 103)
    const condTailProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'cond_branch', target: 0x40, nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x12, { pc: 0x12, size: 2, kind: 'return', nextPc: 0x14, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x40, { pc: 0x40, size: 2, kind: 'alu', nextPc: 0x42, fallsThrough: true, memOps: 0, baseCycles: 100 }],
        [0x42, { pc: 0x42, size: 2, kind: 'return', nextPc: 0x44, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const condTailRes = engine.solveHybridFunctionWcet(pc => condTailProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: baseTiming,
        symbols: [{ name: 'caller', addr: 0x10, size: 4 }, { name: 'callee', addr: 0x40, size: 4 }],
        cache: new Map(),
    });
    assert.ok(condTailRes.wcetCycles >= 104, `conditional tail-call (${condTailRes.wcetCycles}) must include takenExtra (+2) -> >= 104`);

    // WCET-30: Cross-function fall-through across symbol boundary (1 + 100 + 1 = 102, not 1)
    const fallProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'alu', nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x12, { pc: 0x12, size: 2, kind: 'alu', nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 100 }],
        [0x14, { pc: 0x14, size: 2, kind: 'return', nextPc: 0x16, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const fallRes = engine.solveHybridFunctionWcet(pc => fallProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: baseTiming,
        symbols: [{ name: 'fnA', addr: 0x10, size: 2 }, { name: 'fnB', addr: 0x12, size: 4 }],
        cache: new Map(),
    });
    assert.equal(fallRes.wcetCycles, 102, 'fall-through across symbol boundary must include fnB (102 cycles)');

    // WCET-31: Mutually recursive functions A <-> B must not poison cache for B after analyzing A
    const mutRecProg = new Map([
        [0x10, { pc: 0x10, size: 4, kind: 'call', target: 0x20, nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 3 }],
        [0x14, { pc: 0x14, size: 2, kind: 'return', nextPc: 0x16, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x20, { pc: 0x20, size: 4, kind: 'call', target: 0x10, nextPc: 0x24, fallsThrough: true, memOps: 0, baseCycles: 3 }],
        [0x24, { pc: 0x24, size: 2, kind: 'return', nextPc: 0x26, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const mutCtx = {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing: baseTiming,
        symbols: [{ name: 'A', addr: 0x10, size: 6 }, { name: 'B', addr: 0x20, size: 6 }],
        cache: new Map(),
    };
    const resA = engine.solveHybridFunctionWcet(pc => mutRecProg.get(pc), 0x10, mutCtx);
    const resB = engine.solveHybridFunctionWcet(pc => mutRecProg.get(pc), 0x20, mutCtx);
    assert.equal(resA.wcetCycles, Infinity);
    assert.equal(resB.wcetCycles, Infinity, 'B must also be unresolved/Infinity after A populates shared cache');
    assert.ok(resB.unresolvedReasons.some(r => r.kind === 'recursion'));

    // WCET-32: Malformed report with negative hybridWcetCycles or missing wcetClassification fails schema check
    const badSchema = verifyWcetReport({
        routines: [{ name: 'x', hybridWcetCycles: -1 }],
        rta: [],
    }, { strict: true });
    assert.equal(badSchema.ok, false);
    assert.equal(badSchema.verdict, 'FAIL');
    assert.ok(badSchema.errors.some(e => e.includes('INVALID REPORT SCHEMA')));

    // WCET-33: Unsafe opt-in assumption fails --check even without --strict
    const checkUnsafe = verifyWcetReport({
        faults: 0, clockHz: 48000000, deadlineUs: 500, unboundedLoops: [], validationErrors: [],
        routines: [{ name: 'fn', entryPc: '0x10', hybridWcetCycles: 10, hybridWcetUs: 0.2, wcetClassification: 'conditional-bound', unresolvedReasons: [], unsafeAssumptions: ['unsafe-opt-in:trustObservedLoopBounds'] }],
        rta: [],
    }, { strict: false, checkDeadline: true });
    assert.equal(checkUnsafe.ok, false);
    assert.ok(checkUnsafe.errors.some(e => e.includes('UNSAFE ASSUMPTION IN DEADLINE CHECK')));

    // WCET-34: Thumb-32 LDR.W PC, [R0] (F8D0 F000) & TBB (E8D0 F001) decode as indirect_branch; createMachineDecoder preserves systemTrap
    const ldrPcBuf = Buffer.from([0xd0, 0xf8, 0x00, 0xf0]); // hw1=0xF8D0, hw2=0xF000
    const ldrPcMeta = engine.decodeThumbMeta((a) => ldrPcBuf.readUInt16LE(a), 0);
    assert.equal(ldrPcMeta.kind, 'indirect_branch');
    assert.equal(ldrPcMeta.fallsThrough, false);

    const tbbBuf = Buffer.from([0xd0, 0xe8, 0x01, 0xf0]); // hw1=0xE8D0, hw2=0xF001
    assert.equal(engine.decodeThumbMeta((a) => tbbBuf.readUInt16LE(a), 0).kind, 'indirect_branch');

    const trapDec = engine.createMachineDecoder({
        decodeMeta: () => ({ address: 0x10n, length: 4, kind: 14, flags: 1, systemTrap: true, target: 0n, nextAddress: 0x14n, memOps: 0, baseCycles: 1 }),
    }, 0);
    assert.equal(trapDec(0x10).systemTrap, true);
    assert.equal(engine.evaluateInsnTiming(trapDec(0x10), baseTiming).unresolved, true);

    // WCET-36: Invalid negative release jitter in higher-priority task rejects lower-priority task too
    const rtaBadJitter = computeResponseTimeAnalysis([
        { id: 'High_IRQ', priority: 0, wcetCycles: 10, periodCycles: 100, deadlineCycles: 100, jitterCycles: -5 },
        { id: 'Low_IRQ', priority: 1, wcetCycles: 10, periodCycles: 100, deadlineCycles: 100 },
    ]);
    assert.equal(rtaBadJitter[0].schedulable, false);
    assert.equal(rtaBadJitter[0].rtaStatus, 'invalid-jitter');
    assert.equal(rtaBadJitter[1].schedulable, false);
    assert.equal(rtaBadJitter[1].rtaStatus, 'unresolved-higher-priority');
});

test('Analytical soundness: corrected per-activation exhaustive bounded-path reference solver verifies WCET_calculated >= WCET_reference across 200 synthetic CFGs (zero underestimations)', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const timing = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });

    /**
     * Exact exhaustive reference solver over all feasible execution paths in a synthetic CFG,
     * bounding visits to each loop header per activation (WCET-37: inner-loop counter resets
     * whenever execution re-enters the outer loop header).
     */
    function exhaustiveReferenceWcet(prog, entryPc, loopBounds, innerHeader = 0x20) {
        let best = 0;
        const outerBound = loopBounds['0x10'] ?? Infinity;
        const innerBound = loopBounds['0x20'] ?? Infinity;
        function dfs(pc, acc, outerCount, innerCount) {
            const inst = prog.get(pc);
            if (!inst) return;
            if (pc === 0x10) {
                outerCount += 1;
                if (outerCount > outerBound) return;
                innerCount = 0; // Reset inner-loop counter on each outer-loop activation
            } else if (pc === innerHeader && loopBounds['0x20'] != null) {
                innerCount += 1;
                if (innerCount > innerBound) return;
            }
            const nextAcc = acc + inst.baseCycles;
            if (inst.kind === 'return') {
                if (nextAcc > best) best = nextAcc;
            } else if (inst.kind === 'branch') {
                dfs(inst.target, nextAcc, outerCount, innerCount);
            } else if (inst.kind === 'cond_branch') {
                dfs(inst.target, nextAcc + 2, outerCount, innerCount); // takenExtra = 2 when takenBranchPenalty=0
                dfs(inst.nextPc, nextAcc, outerCount, innerCount);
            } else {
                dfs(inst.nextPc, nextAcc, outerCount, innerCount);
            }
        }
        dfs(entryPc, 0, 0, 0);
        return best;
    }

    // Deterministic PRNG (Mulberry32)
    let seed = 0x51a7c0de;
    const rand = () => {
        seed = (seed + 0x6d2b79f5) | 0;
        let t = Math.imul(seed ^ (seed >>> 15), 1 | seed);
        t = (t + Math.imul(t ^ (t >>> 7), 61 | t)) ^ t;
        return ((t ^ (t >>> 14)) >>> 0) / 4294967296;
    };
    const randInt = (lo, hi) => lo + Math.floor(rand() * (hi - lo + 1));

    let underestimations = 0;
    for (let trial = 0; trial < 200; trial++) {
        // Generate a reducible CFG with outer loop (header 0x10, optional early exit, diamond, optional inner loop 0x20, back-edge 0x40 -> 0x10)
        const outerBound = randInt(2, 4);
        const innerBound = randInt(2, 3);
        const hasEarlyHeaderExit = rand() < 0.5;
        const hasMidExit = rand() < 0.5;
        const hasInnerLoop = rand() < 0.6;

        const prog = new Map();
        const loopBounds = { '0x10': outerBound };

        // 0x10: outer header
        if (hasEarlyHeaderExit) {
            prog.set(0x10, { pc: 0x10, size: 2, kind: 'cond_branch', target: 0x50, nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 15) });
        } else {
            prog.set(0x10, { pc: 0x10, size: 2, kind: 'alu', nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 15) });
        }
        // 0x12: diamond branch to 0x16 or fall-through 0x14
        prog.set(0x12, { pc: 0x12, size: 2, kind: 'cond_branch', target: 0x16, nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 10) });
        prog.set(0x14, { pc: 0x14, size: 2, kind: 'branch', target: 0x20, nextPc: 0x16, fallsThrough: false, memOps: 0, baseCycles: randInt(1, 20) });
        prog.set(0x16, { pc: 0x16, size: 2, kind: 'alu', nextPc: 0x20, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 20) });

        // 0x20: optional inner loop
        if (hasInnerLoop) {
            loopBounds['0x20'] = innerBound;
            prog.set(0x20, { pc: 0x20, size: 2, kind: 'alu', nextPc: 0x22, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 12) });
            prog.set(0x22, { pc: 0x22, size: 2, kind: 'cond_branch', target: 0x20, nextPc: 0x30, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 8) });
        } else {
            prog.set(0x20, { pc: 0x20, size: 2, kind: 'alu', nextPc: 0x30, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 12) });
        }

        // 0x30: optional mid-body early exit to 0x50
        if (hasMidExit) {
            prog.set(0x30, { pc: 0x30, size: 2, kind: 'cond_branch', target: 0x50, nextPc: 0x40, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 15) });
        } else {
            prog.set(0x30, { pc: 0x30, size: 2, kind: 'alu', nextPc: 0x40, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 15) });
        }

        // 0x40: outer back-edge to 0x10 or fall-through to 0x50
        prog.set(0x40, { pc: 0x40, size: 2, kind: 'cond_branch', target: 0x10, nextPc: 0x50, fallsThrough: true, memOps: 0, baseCycles: randInt(1, 15) });
        // 0x50: exit return
        prog.set(0x50, { pc: 0x50, size: 2, kind: 'return', nextPc: 0x52, fallsThrough: false, memOps: 0, baseCycles: randInt(1, 5) });

        const refWcet = exhaustiveReferenceWcet(prog, 0x10, loopBounds);
        const calcRes = engine.solveHybridFunctionWcet(pc => prog.get(pc), 0x10, {
            range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
            activeExc: 0, loopBounds, loopSafetyFactor: 1.0, timing, symbols: [], cache: new Map(),
        });
        assert.ok(Number.isFinite(calcRes.wcetCycles), `trial ${trial}: resolved CFG must produce finite bound`);
        if (calcRes.wcetCycles < refWcet) {
            underestimations++;
            assert.fail(`trial ${trial}: UNDERESTIMATION calc=${calcRes.wcetCycles} < ref=${refWcet}`);
        }
    }
    assert.equal(underestimations, 0, 'Zero underestimations across all 50 property-based synthetic CFGs');
});

test('Milestone 6.3: Xtensa hardware-loop conditional-exit/cond-branch-at-LEND and dynamic WSR LCOUNT fail-closed', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const timing = engine.normalizeTimingModel({ calibration: 'silicon-calibrated', takenBranchPenalty: 2 });

    // 1. LOOPNEZ at 0x10 (LBEG=0x13, LEND=0x19) where last insn at 0x16 is a cond_branch exiting to 0x19
    const hwProg = new Map([
        [0x10, { pc: 0x10, size: 3, kind: 'alu', hwLoop: true, flags: engine.INSN_FLAG.FALLS_THROUGH | engine.INSN_FLAG.HAS_TARGET | engine.INSN_FLAG.HW_LOOP | engine.INSN_FLAG.CONDITIONAL, target: 0x19, nextPc: 0x13, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x13, { pc: 0x13, size: 3, kind: 'alu', nextPc: 0x16, fallsThrough: true, memOps: 0, baseCycles: 5 }],
        [0x16, { pc: 0x16, size: 3, kind: 'cond_branch', target: 0x19, nextPc: 0x19, fallsThrough: true, memOps: 0, baseCycles: 2 }],
        [0x19, { pc: 0x19, size: 2, kind: 'return', nextPc: 0x1b, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const res = engine.solveHybridFunctionWcet(pc => hwProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: { '0x13': 4 }, loopSafetyFactor: 1.0, timing, symbols: [], cache: new Map(),
    });
    // Setup(1) + 4 iterations * (5 + 2) + return(1) = 30 minimum feasible
    assert.ok(Number.isFinite(res.wcetCycles) && res.wcetCycles >= 30, `HW loop with cond_branch at LEND must be >= 30, got ${res.wcetCycles}`);

    // 2. Direct WSR LCOUNT (hwLoop flag with target=0) MUST fail closed (Infinity, dynamic-hw-loop-register)
    const dynProg = new Map([
        [0x10, { pc: 0x10, size: 3, kind: 'system', hwLoop: true, flags: engine.INSN_FLAG.FALLS_THROUGH | engine.INSN_FLAG.HW_LOOP, target: 0, nextPc: 0x13, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x13, { pc: 0x13, size: 2, kind: 'return', nextPc: 0x15, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const dynRes = engine.solveHybridFunctionWcet(pc => dynProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing, symbols: [], cache: new Map(),
    });
    assert.equal(dynRes.wcetCycles, Infinity);
    assert.ok(dynRes.unresolvedReasons.some(r => r.kind === 'dynamic-hw-loop-register' || r.kind === 'unknown-instruction'));
});

test('Multi-region executable SRAM (.ramfunc) CFG solving and deduplicated unresolvedReasons across repeated callee calls', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const timing = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });

    // 1. Flash caller at 0x08000100 calling an executable SRAM (.ramfunc) routine at 0x20000040
    const ramfuncProg = new Map([
        [0x08000100, { pc: 0x08000100, size: 4, kind: 'call', target: 0x20000040, nextPc: 0x08000104, fallsThrough: true, memOps: 0, baseCycles: 3 }],
        [0x08000104, { pc: 0x08000104, size: 2, kind: 'return', nextPc: 0x08000106, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x20000040, { pc: 0x20000040, size: 2, kind: 'alu', nextPc: 0x20000042, fallsThrough: true, memOps: 0, baseCycles: 10 }],
        [0x20000042, { pc: 0x20000042, size: 2, kind: 'return', nextPc: 0x20000044, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const multiRange = {
        start: 0x08000000,
        end: 0x08008000,
        ranges: [
            { start: 0x08000000, end: 0x08008000 },
            { start: 0x20000000, end: 0x20001800 },
        ],
    };
    const symbols = [
        { name: 'flash_caller', addr: 0x08000100, size: 6 },
        { name: 'sram_ramfunc', addr: 0x20000040, size: 4 },
    ];
    const ramRes = engine.solveHybridFunctionWcet(pc => ramfuncProg.get(pc), 0x08000100, {
        range: multiRange, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing, symbols, cache: new Map(),
    });
    assert.equal(ramRes.wcetCycles, 15, 'Flash caller + SRAM .ramfunc callee must resolve to 3 + 10 + 1 + 1 = 15 cycles');
    assert.equal(ramRes.unresolvedReasons.length, 0);

    // 2. Caller calling the same unresolved callee 3 times must deduplicate identical unresolvedReasons
    const dupProg = new Map([
        [0x10, { pc: 0x10, size: 4, kind: 'call', target: 0x40, nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 3 }],
        [0x14, { pc: 0x14, size: 4, kind: 'call', target: 0x40, nextPc: 0x18, fallsThrough: true, memOps: 0, baseCycles: 3 }],
        [0x18, { pc: 0x18, size: 4, kind: 'call', target: 0x40, nextPc: 0x1c, fallsThrough: true, memOps: 0, baseCycles: 3 }],
        [0x1c, { pc: 0x1c, size: 2, kind: 'return', nextPc: 0x1e, fallsThrough: false, memOps: 0, baseCycles: 1 }],
        [0x40, { pc: 0x40, size: 2, kind: 'alu', nextPc: 0x42, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x42, { pc: 0x42, size: 2, kind: 'cond_branch', target: 0x40, nextPc: 0x44, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x44, { pc: 0x44, size: 2, kind: 'return', nextPc: 0x46, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const dupRes = engine.solveHybridFunctionWcet(pc => dupProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing,
        symbols: [{ name: 'multi_caller', addr: 0x10, size: 0x10 }, { name: 'unbounded_callee', addr: 0x40, size: 8 }],
        cache: new Map(),
    });
    assert.equal(dupRes.wcetCycles, Infinity);
    assert.equal(dupRes.unresolvedReasons.length, 1, 'repeated calls to same unresolved callee must deduplicate to 1 root cause');
    assert.equal(dupRes.unresolvedReasons[0].kind, 'unbounded-loop');
});

test('Annotated irreducible back-edges solve exactly while unannotated fail closed; multi-back-edge header bounds do not double-count', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const timing = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });

    // 1. Two-entry irreducible loop (like libgcc __udivsi3 / __divsi3):
    //    0x10: cond_branch -> 0x14 (middle entry) or falls through to 0x12 (top entry)
    //    0x12: alu (10 cyc) -> 0x14
    //    0x14: alu (5 cyc) -> 0x16
    //    0x16: cond_branch -> 0x12 (back-edge!) or falls through to 0x18
    //    0x18: return (1 cyc)
    const irrProg = new Map([
        [0x10, { pc: 0x10, size: 2, kind: 'cond_branch', target: 0x14, nextPc: 0x12, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x12, { pc: 0x12, size: 2, kind: 'alu', nextPc: 0x14, fallsThrough: true, memOps: 0, baseCycles: 10 }],
        [0x14, { pc: 0x14, size: 2, kind: 'alu', nextPc: 0x16, fallsThrough: true, memOps: 0, baseCycles: 5 }],
        [0x16, { pc: 0x16, size: 2, kind: 'cond_branch', target: 0x12, nextPc: 0x18, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x18, { pc: 0x18, size: 2, kind: 'return', nextPc: 0x1a, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);

    // Unannotated MUST still fail closed with irreducible-cfg-cycle
    const unann = engine.solveHybridFunctionWcet(pc => irrProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing, symbols: [], cache: new Map(),
    });
    assert.equal(unann.wcetCycles, Infinity);
    assert.ok(unann.unresolvedReasons.some(r => r.kind === 'irreducible-cfg-cycle'));

    // Annotated with loopBounds['0x16'] = 3 (max 2 back-edge takes -> 3 passes of 0x12..0x16):
    // Entry(1) + 3 * (10 + 5 + 1) + 2 * takenBranchExtra(2) + return(1) = 1 + 48 + 4 + 1 = 54 cycles
    const ann = engine.solveHybridFunctionWcet(pc => irrProg.get(pc), 0x10, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: { '0x16': 3 }, loopSafetyFactor: 1.0, timing, symbols: [], cache: new Map(),
    });
    assert.equal(ann.wcetCycles, 54, `annotated irreducible loop must compute exact 54 cycles, got ${ann.wcetCycles}`);
    assert.equal(ann.unresolvedReasons.length, 0);

    // 2. Single header (0x20) with two mutually exclusive back-edges (0x24 -> 0x20 and 0x28 -> 0x20)
    //    Header bound loopBounds['0x20'] = 4 means total executions of 0x20 <= 4 (3 back-edge takes max):
    //    Branch A (0x20->0x22->0x24->0x20): 1 + 10 + 1 + taken(2) = 14 cyc/iter
    //    Branch B (0x20->0x26->0x28->0x20): 1 + taken(2) + 4 + 1 + taken(2) = 10 cyc/iter
    //    Exact bound: 3 * max(14, 10) + final pass (1 + 10 + 1 + 1) = 42 + 13 = 55 (NOT 3*14 + 3*10 + 13 = 85)
    const multiBeProg = new Map([
        [0x20, { pc: 0x20, size: 2, kind: 'cond_branch', target: 0x26, nextPc: 0x22, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x22, { pc: 0x22, size: 2, kind: 'alu', nextPc: 0x24, fallsThrough: true, memOps: 0, baseCycles: 10 }],
        [0x24, { pc: 0x24, size: 2, kind: 'cond_branch', target: 0x20, nextPc: 0x2a, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x26, { pc: 0x26, size: 2, kind: 'alu', nextPc: 0x28, fallsThrough: true, memOps: 0, baseCycles: 4 }],
        [0x28, { pc: 0x28, size: 2, kind: 'cond_branch', target: 0x20, nextPc: 0x2a, fallsThrough: true, memOps: 0, baseCycles: 1 }],
        [0x2a, { pc: 0x2a, size: 2, kind: 'return', nextPc: 0x2c, fallsThrough: false, memOps: 0, baseCycles: 1 }],
    ]);
    const multiBeRes = engine.solveHybridFunctionWcet(pc => multiBeProg.get(pc), 0x20, {
        range: { start: 0, end: 0x100 }, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: { '0x20': 4 }, loopSafetyFactor: 1.0, timing, symbols: [], cache: new Map(),
    });
    assert.equal(multiBeRes.wcetCycles, 55, `header-keyed bound on 2-back-edge loop must not double-count (expected 55, got ${multiBeRes.wcetCycles})`);
    assert.equal(multiBeRes.unresolvedReasons.length, 0);
});

test('Context-sensitive abstract interpretation prunes infeasible interprocedural branches and emits pathWitness', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const timing = engine.normalizeTimingModel({ flashWaitStates: 0, takenBranchPenalty: 0, callPenalty: 0, returnPenalty: 0 });

    // Build real Thumb-16 machine code in a small Flash buffer at 0x08000000:
    //   0x08000000 caller_A (passes r0 = 0x20000100 where [0x20000100] = 0x40014800):
    //     0x00: 0x4801  ldr r0, [pc, #4]  -> lit at 0x08 = 0x20000100
    //     0x02: 0xF000 0xF80D  bl 0x08000020 (dispatcher)
    //     0x06: 0x4770  bx lr
    //     0x08: .word 0x20000100
    //   0x08000020 dispatcher(r0):
    //     0x20: 0x6802  ldr r2, [r0, #0]
    //     0x22: 0x4B04  ldr r3, [pc, #16] -> lit at 0x34 = 0x40000400
    //     0x24: 0x429A  cmp r2, r3
    //     0x26: 0xD102  bne 0x2E          -> taken when [r0] != 0x40000400 (skips expensive_callee!)
    //     0x28: 0xF000 0xF80A  bl 0x08000040 (expensive_callee)
    //     0x2C: 0x46C0  nop
    //     0x2E: 0x4770  bx lr
    //     0x34: .word 0x40000400
    //   0x08000040 expensive_callee:
    //     0x40..0x4E: 7x nop + bx lr
    const flash = Buffer.alloc(0x80, 0);
    const w16 = (off, v) => flash.writeUInt16LE(v & 0xFFFF, off);
    const w32 = (off, v) => flash.writeUInt32LE(v >>> 0, off);
    // caller_A at 0x00
    w16(0x00, 0x4801); // ldr r0, [pc, #4] -> 0x08
    w16(0x02, 0xF000); w16(0x04, 0xF80D); // bl 0x20 (pc+4=0x06, disp=0x1A -> imm11=0x0D)
    w16(0x06, 0x4770); // bx lr
    w32(0x08, 0x20000100);
    // caller_B at 0x10 (passes r0 = 0x20000200 where [0x20000200] = 0x40000400)
    w16(0x10, 0x4801); // ldr r0, [pc, #4] -> 0x18
    w16(0x12, 0xF000); w16(0x14, 0xF805); // bl 0x20 (pc+4=0x16, disp=0x0A -> imm11=0x05)
    w16(0x16, 0x4770); // bx lr
    w32(0x18, 0x20000200);
    // dispatcher at 0x20
    w16(0x20, 0x6802); // ldr r2, [r0, #0]
    w16(0x22, 0x4B04); // ldr r3, [pc, #16] -> align4(0x26)+16 = 0x24+16 = 0x34
    w16(0x24, 0x429A); // cmp r2, r3
    w16(0x26, 0xD102); // bne 0x2E (pc+4=0x2A, +4 -> 0x2E)
    w16(0x28, 0xF000); w16(0x2A, 0xF80A); // bl 0x40 (pc+4=0x2C, disp=0x14 -> imm11=0x0A)
    w16(0x2C, 0x46C0); // nop
    w16(0x2E, 0x4770); // bx lr
    w32(0x34, 0x40000400);
    // expensive_callee at 0x40
    for (let o = 0x40; o < 0x5E; o += 2) w16(o, 0x46C0); // 15 nops
    w16(0x5E, 0x4770); // bx lr

    const base = 0x08000000;
    const read16 = (a) => { const o = (a >>> 0) - base; return (o >= 0 && o + 1 < flash.length) ? flash.readUInt16LE(o) : 0; };
    const decodeInsn = (pc) => engine.decodeThumbMeta(read16, pc);
    const constMemory = new Map([[0x20000100, 0x40014800], [0x20000200, 0x40000400]]);
    const symbols = [
        { name: 'caller_A', addr: base + 0x00, size: 0x10 },
        { name: 'caller_B', addr: base + 0x10, size: 0x10 },
        { name: 'dispatcher', addr: base + 0x20, size: 0x18 },
        { name: 'expensive_callee', addr: base + 0x40, size: 0x20 },
    ];
    const sharedCtx = {
        range: { start: base, end: base + flash.length },
        dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, loopSafetyFactor: 1.0, timing, symbols, cache: new Map(),
        absInt: { read16, flashStart: base, flashEnd: base + flash.length, constMemory },
    };

    const resA = engine.solveHybridFunctionWcet(decodeInsn, base + 0x00, sharedCtx);
    const resB = engine.solveHybridFunctionWcet(decodeInsn, base + 0x10, sharedCtx);
    assert.ok(Number.isFinite(resA.wcetCycles) && Number.isFinite(resB.wcetCycles));
    assert.ok(resA.wcetCycles + 15 <= resB.wcetCycles,
        `caller_A (${resA.wcetCycles} cyc) must automatically prune expensive_callee while caller_B (${resB.wcetCycles} cyc) includes it`);
    assert.ok(resA.assumptions.some(a => a.startsWith('absint:pruned-infeasible-branch')),
        'pruned infeasible branch must be recorded in assumptions for auditability');
    assert.ok(Array.isArray(resB.pathWitness) && resB.pathWitness.length > 0,
        'worst-case pathWitness must be emitted');
});

test('Xtensa WCET reconstructs immediate branches and indirect call sites from firmware bytes', () => {
    const { decodeXtensaMeta } = require('../scripts/wcet-engine.cjs');
    const decode = (hex, pc) => {
        const bytes = Buffer.from(hex, 'hex');
        return decodeXtensaMeta(address => bytes[address - pc], pc);
    };
    // bltui a3, 2, 0x401030e6 from the ESP8266 interrupt handler
    assert.equal(decode('b6230d', 0x401030d5).target, 0x401030e6);
    // beqz a0, 0x40103112 uses the longer zero-comparison displacement
    assert.equal(decode('163003', 0x401030db).target, 0x40103112);
    assert.equal(decode('c00800', 0).kind, 'indirect_call'); // callx0 a8
    assert.equal(decode('a00200', 0).kind, 'indirect_branch'); // jx a2
    assert.equal(decode('800000', 0).kind, 'return'); // ret
});

test('ELF32 preserves odd Xtensa function starts and clears the Thumb tag only for ARM', () => {
    const image = buildMinimalSectionOnlyElf({
        progbitsAddr: 0x40103000,
        progbitsData: Buffer.alloc(16),
        symbols: [{ name: 'entry', addr: 0x40103001, size: 3 }],
    });
    image.writeUInt16LE(94, 18);
    assert.equal(parseElf32(image).symbols[0].addr, 0x40103001);
    image.writeUInt16LE(40, 18);
    assert.equal(parseElf32(image).symbols[0].addr, 0x40103000);
});

test('SRAM code with unresolved data addresses covers recorded transfer batches', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    for (const [device, count] of [['stm32c011', 32], ['mm32f0010', 8]]) {
        const timing = getTimingModel(device);
        const fixture = require('../' + timing.calibrationEvidence);
        const cost = opcode => engine.evaluateInsnTiming(
            engine.decodeThumbMeta(() => opcode, 0x20000000), timing).cycles;
        const read = cost(0x6801);
        const write = cost(0x6001);
        const batches = {
            '0x7101': count * read, '0x7102': count * write,
            '0x7201': count * read, '0x7202': (count === 8 ? 16 : count) * read,
            '0x7203': count * read,
            '0x7301': count * read, '0x7302': count * write,
            '0x7303': count * read, '0x7304': count * write,
            '0x7305': count * read, '0x7306': count * write,
            '0x7307': Math.min(count, 16) * (write + 3 * cost(0xbf00)),
            '0x7308': count * read,
        };
        if (device === 'stm32c011') {
            batches['0x7204'] = batches['0x7205'] = count * read;
            for (const id of ['0x7501', '0x7502', '0x7503', '0x7504']) batches[id] = 64 * read;
        }
        for (const runs of [fixture.calibration, fixture.heldOut]) {
            assert.equal(runs.length, 3);
            for (const run of runs) {
                for (const [id, cycles] of Object.entries(batches)) {
                    const measured = run.observations.find(o => o.id === id)?.value;
                    assert.ok(cycles >= measured, device + ' ' + fixture.labels[id] + ' ' + run.seed);
                }
            }
        }
    }
});

test('RTA inherits timing uncertainty from higher and equal priority interference', () => {
    const task = { periodCycles: 100, wcetCycles: 5, wcetClassification: 'calibrated-bound' };
    for (const wcetClassification of ['estimated-bound', 'conditional-bound']) {
        const results = computeResponseTimeAnalysis([
            { ...task, priority: 0, id: 'independent' },
            { ...task, priority: 1, id: 'peer' },
            { ...task, priority: 1, id: 'source', wcetClassification },
            { ...task, priority: 2, id: 'lower' },
        ]);
        assert.deepEqual(results.map(r => r.rtaStatus), ['verified', 'conditional', 'conditional', 'conditional']);
        assert.deepEqual(results.map(r => r.responseCycles), [5, 15, 15, 20]);
    }
});

test('F401 static costs cover the measured HSI TIM2 and halfword-offset loop windows', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const timing = getTimingModel('stm32f401rc');
    assert.equal(engine.classifyWcetBound({ calibration: timing.calibration }), 'estimated-bound');
    // Isolate the execution costs without the generic Flash and cache margins.
    const sram = { ...timing, flashWaitStates: 0, cacheMissPenalty: 0 };
    const cost = op => engine.evaluateInsnTiming(engine.decodeThumbMeta(() => op, 0x20000002), sram);
    assert.equal(cost(0x6808).cycles, 4);
    const branch = cost(0xd1fd);
    assert.ok(100 * (cost(0x3b01).cycles + branch.cycles) + 99 * branch.takenExtra >= 597);
});

test('CH32V003 WCET covers observed halfword-offset loops including the Flash residual', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const timing = getTimingModel('ch32v003');
    assert.equal(engine.classifyWcetBound({ calibration: timing.calibration }), 'estimated-bound');
    for (const [pc, branchTicks, loadTicks] of [[0x08000002, 1022, 1278], [0x20000002, 639, 1023]]) {
        const cost = word => engine.evaluateInsnTiming(
            engine.decodeRiscv32Meta(addr => addr === pc ? word & 0xffff : word >>> 16, pc), timing);
        const branch = cost(0xfe029ee3);
        const loop = 128 * (cost(0xfff28293).cycles + branch.cycles) + 127 * branch.takenExtra;
        assert.ok(loop + 2 >= branchTicks);
        assert.ok(loop + 128 * cost(0x00032403).cycles + 2 >= loadTicks);
    }
});

test('Flash regions charge the configured fetch waits independently of cache misses', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    for (const [mcu, flash, ram, waits] of [
        ['ch32v003', 0x08000000, 0x20000000, 1],
        ['ch32v307', 0x08000000, 0x20000000, 2],
        ['ch32v307vct6', 0x08000000, 0x20000000, 2],
        ['esp32c3', 0x42000000, 0x4037c000, 2],
        ['esp8266', 0x40200000, 0x40100000, 2],
        ['esp32', 0x400d0000, 0x40080000, 2],
    ]) {
        const timing = getTimingModel(mcu);
        const cost = pc => engine.evaluateInsnTiming({ pc, kind: 'alu', size: 4, baseCycles: 1 }, timing).cycles;
        assert.equal(cost(flash) - cost(ram), waits, mcu);
    }
});

test('QingKe RTA resolves annotated service costs and fails closed on missing tasks', async () => {
    const firmware = Buffer.alloc(20);
    firmware.writeUInt32LE(0x008000ef, 0); // JAL ra,+8
    firmware.writeUInt32LE(0x0000006f, 4); // idle
    firmware.writeUInt32LE(0x00150513, 8); // ADDI a0,a0,1
    firmware.writeUInt32LE(0x00008067, 12); // RET
    const task = { id: 'worker', priority: 0, periodCycles: 1000, entryPc: 8 };
    for (const mcu of ['ch32v003', 'ch32v307vct6']) {
        const report = await analyzeFirmware({ mcu, firmware, cycles: 100,
            tasks: [task, { ...task, id: 'missing', priority: 1, entryPc: 16, wcetCycles: 1 },
                { ...task, id: 'affected', priority: 2 }] });
        const worker = report.routines.find(r => Number(r.entryPc) === 8);
        assert.ok(worker?.hybridWcetCycles > 0);
        assert.equal(report.rta[0].responseCycles, worker.hybridWcetCycles);
        assert.deepEqual(report.rta.map(t => t.rtaStatus),
            ['conditional', 'unresolved-wcet', 'unresolved-higher-priority']);
        await assert.rejects(analyzeFirmware({ mcu, firmware, cycles: 100,
            tasks: [{ ...task, core: 1 }] }), /valid core/);
    }
});

test('RP2350A (ARM Cortex-M33) and RP2350-RV (Hazard3) expose silicon-calibrated WCET and dual-core RTA', async () => {
    const armTiming = getTimingModel('rp2350a');
    assert.equal(armTiming.calibration, 'silicon-calibrated');
    assert.equal(armTiming.calibrationEvidence, 'tests/hardware/rp2350a-timing-qualification.json');
    assert.equal(armTiming.mmioWaitStates, 2);
    assert.equal(armTiming.irqEntryCycles, 17);
    assert.ok(armTiming.busContentionPerMemAccess > 0);

    const rvTiming = getTimingModel('rp2350-rv');
    assert.equal(rvTiming.calibration, 'silicon-calibrated');
    assert.equal(rvTiming.calibrationEvidence, 'tests/hardware/rp2350-rv-timing-qualification.json');
    assert.equal(rvTiming.takenBranchPenalty, 2);
    assert.equal(rvTiming.mmioWaitStates, 2);
    assert.ok(rvTiming.busContentionPerMemAccess > 0);

    // Verify RP2350-RV dual-core RTA resolves bounded tasks on Core 0 with silicon-calibrated model
    const rvCode = Buffer.alloc(16);
    rvCode.writeUInt32LE(0x008000ef, 0); // JAL ra, +8 (calls worker at 0x10000008)
    rvCode.writeUInt32LE(0x0000006f, 4); // J . (idle)
    rvCode.writeUInt32LE(0x00150513, 8); // ADDI a0, a0, 1
    rvCode.writeUInt32LE(0x00008067, 12); // RET
    // Minimal 32-bit RISC-V ELF32 (52-byte ehdr + 32-byte phdr + 16-byte code at offset 0x60)
    const rvElf = Buffer.alloc(0x70);
    rvElf.set([0x7f, 0x45, 0x4c, 0x46, 1, 1, 1, 0], 0); // ELF32 LE
    rvElf.writeUInt16LE(2, 16); // ET_EXEC
    rvElf.writeUInt16LE(243, 18); // EM_RISCV
    rvElf.writeUInt32LE(1, 20); // EV_CURRENT
    rvElf.writeUInt32LE(0x10000000, 24); // e_entry
    rvElf.writeUInt32LE(52, 28); // e_phoff
    rvElf.writeUInt16LE(52, 40); // e_ehsize
    rvElf.writeUInt16LE(32, 42); // e_phentsize
    rvElf.writeUInt16LE(1, 44); // e_phnum
    // Program header: PT_LOAD at 0x10000000
    rvElf.writeUInt32LE(1, 52 + 0); // PT_LOAD
    rvElf.writeUInt32LE(0x60, 52 + 4); // p_offset
    rvElf.writeUInt32LE(0x10000000, 52 + 8); // p_vaddr
    rvElf.writeUInt32LE(0x10000000, 52 + 12); // p_paddr
    rvElf.writeUInt32LE(rvCode.length, 52 + 16); // p_filesz
    rvElf.writeUInt32LE(rvCode.length, 52 + 20); // p_memsz
    rvElf.writeUInt32LE(5, 52 + 24); // PF_R | PF_X
    rvCode.copy(rvElf, 0x60);

    const rvReport = await analyzeFirmware({
        mcu: 'rp2350-rv',
        firmware: rvElf,
        cycles: 200,
        tasks: [
            { id: 'hart0_worker', core: 0, entryPc: 0x10000008, priority: 0, periodCycles: 1000 },
        ],
    });
    assert.equal(rvReport.faults, 0);
    assert.equal(rvReport.timingModel.calibration, 'silicon-calibrated');
    const r0 = rvReport.rta.find(t => t.id === 'hart0_worker');
    assert.ok(r0 && r0.schedulable && r0.responseCycles > 0);
});

test('Static Thumb-2 TBB switch-table decoding and symbol-scoped bounded indirect/loop annotations', () => {
    const engine = require('../scripts/wcet-engine.cjs');
    const timing = getTimingModel('rp2350a');
    const sramTiming = { ...timing, cacheMode: 'none', cacheMissPenalty: 0 };
    const base = 0x20000000;
    const buf = Buffer.alloc(0x60, 0);
    const w16 = (off, v) => buf.writeUInt16LE(v & 0xffff, off);

    // Function dispatch_fn at 0x00:
    //   0x00: 2802        cmp r0, #2          (max index = 2 -> 3 cases: 0, 1, 2)
    //   0x02: d80d        bhi 0x20            (default -> 0x20; pc+4=0x06, +26 = 0x20)
    //   0x04: e8df f000   tbb [pc, r0]        (tableBase = 0x08)
    //   0x08: 02 04 06 00 table bytes -> targets: 0x08+4=0x0c, 0x08+8=0x10, 0x08+12=0x14
    //   0x0c: 46c0; 4770  case 0: nop; bx lr
    //   0x10: 4798; 4770  case 1: blx r3; bx lr (indirect callback!)
    //   0x14: 3801; d1fd; 4770  case 2: subs r0, #1; bne 0x14; bx lr (loop!)
    //   0x20: 4770        default: bx lr
    w16(0x00, 0x2802);
    w16(0x02, 0xd80d);
    w16(0x04, 0xe8df); w16(0x06, 0xf000);
    buf[0x08] = 0x02; buf[0x09] = 0x04; buf[0x0a] = 0x06; buf[0x0b] = 0x00;
    w16(0x0c, 0x46c0); w16(0x0e, 0x4770);
    w16(0x10, 0x4798); w16(0x12, 0x4770);
    w16(0x14, 0x3801); w16(0x16, 0xd1fd); w16(0x18, 0x4770);
    w16(0x20, 0x4770);

    const read16 = (a) => {
        const o = (a >>> 0) - base;
        return o >= 0 && o + 2 <= buf.length ? buf.readUInt16LE(o) : null;
    };
    const symbols = [{ name: 'dispatch_fn', addr: base, size: 0x24 }];
    const range = { start: base, end: base + buf.length };

    const decodeInsn = (pc) => engine.decodeThumbMeta(read16, pc);
    // 1. Without annotations: TBB resolves statically (no unresolved-indirect-branch),
    //    while blx r3 and the loop still fail closed as expected.
    const unannotated = engine.solveHybridFunctionWcet(decodeInsn, base, {
        range, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0, loopBounds: {}, indirectTargets: null, timing: sramTiming, symbols, cache: new Map(),
    });
    assert.equal(unannotated.wcetCycles, Infinity);
    assert.ok(!unannotated.unresolvedReasons.some(r => r.kind === 'unresolved-indirect-branch'),
        'TBB switch table must be decoded statically without unresolved-indirect-branch');
    assert.ok(unannotated.unresolvedReasons.some(r => r.kind === 'unresolved-indirect-call'));
    assert.ok(unannotated.unresolvedReasons.some(r => r.kind === 'unbounded-loop'));

    // 2. With symbol-scoped loopBounds and bounded:<cycles> indirect callback annotation:
    const bounded = engine.solveHybridFunctionWcet(decodeInsn, base, {
        range, dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(),
        activeExc: 0,
        loopBounds: { dispatch_fn: 10 },
        indirectTargets: { dispatch_fn: ['bounded:250'] },
        timing: sramTiming, symbols, cache: new Map(),
    });
    assert.ok(Number.isFinite(bounded.wcetCycles), `Expected finite WCET, got reasons: ${JSON.stringify(bounded.unresolvedReasons)}`);
    assert.equal(bounded.unresolvedReasons.length, 0);
    assert.ok(bounded.wcetCycles >= 250, 'Worst-case path must include the 250-cycle bounded callback');
    assert.ok(bounded.assumptions.some(a => a.includes('indirect-call:annotated-bound')));
});
