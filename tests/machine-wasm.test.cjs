// @ts-check
"use strict";
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
test('machine facade executes Cortex-M through WASM', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const m = new EmuMachine(e, 12);
    try {
        assert.equal(m.mapRam(0x08000000, 256), 0);
        assert.equal(m.mapRam(0x20000000, 256), 0);
        assert.equal(m.write(0, 0x08000000, 4, 0x20000100n), 0);
        assert.equal(m.write(0, 0x08000004, 4, 0x08000009n), 0);
        assert.equal(m.write(0, 0x08000008, 4, 0xe7fe2001n), 0);
        assert.equal(m.addCortexM(0, 6, 0x08000000, 256, 0x20000000, 256, 0x08000008), 0);
        assert.equal(m.step().length, 2);
        assert.equal(m.readRegister(0, 0), 1n);
        assert.equal(m.registerCount(0), 21);
        assert.deepEqual(m.registerInfo(0, 15), { name: 'pc', bits: 32 });
        const snapshot = m.snapshot();
        assert.equal(m.writeRegister(0, 0, 99n), 0);
        assert.equal(m.restore(snapshot), 0);
        assert.equal(m.readRegister(0, 0), 1n);
        m.releaseSnapshot(snapshot);
        assert.equal(m.breakpoint(0, 0x0800000a), 0);
        assert.throws(() => m.step());
        assert.equal(m.debugStopped(), true);
        m.debugResume();
        assert.equal(m.breakpoint(0, 0x0800000a, false), 0);
        assert.equal(m.run(4n), 0);
        assert.ok(m.time() >= 4n);
    } finally { m.destroy(); }
});

test('WASM reuses freed machine allocations and keeps instances independent', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const stable = new EmuMachine(e, 1);
    assert.equal(stable.mapRam(0, 16), 0);
    assert.equal(stable.write(0, 0, 4, 42n), 0);
    for (let i = 0; i < 500; ++i) {
        const m = new EmuMachine(e, 1);
        assert.equal(m.mapRam(0, 65536), 0);
        m.destroy();
    }
    assert.equal(stable.read(0, 0, 4), 42n);
    stable.destroy();
});

test('WASM EmuMachine exposes decodeMeta, bus timing, and architecture-independent EmuWcetProfiler', async () => {
    const { EmuMachine, EmuWcetProfiler } = await import('../wasm/emu_machine.mjs');
    const { analyzeMachineProfile, INSN_CLASS } = require('../scripts/wcet.cjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const m = new EmuMachine(e, 12);
    const prof = new EmuWcetProfiler(e);
    try {
        assert.equal(m.mapRam(0x08000000, 256), 0);
        assert.equal(m.mapRam(0x20000000, 256), 0);
        // Vector table: SP=0x20000100, Reset=0x08000009
        assert.equal(m.write(0, 0x08000000, 4, 0x20000100n), 0);
        assert.equal(m.write(0, 0x08000004, 4, 0x08000009n), 0);
        // 0x08: MOVS R0, #4 (2004); 0x0A: BL 0x20 (F000 F809); 0x0E: B . (E7FE)
        assert.equal(m.write(0, 0x08000008, 4, 0xf0002004n), 0);
        assert.equal(m.write(0, 0x0800000c, 4, 0xe7fef809n), 0);
        // 0x20: SUBS R0, #1 (3801); BNE 0x20 (D1FD); BX LR (4770)
        assert.equal(m.write(0, 0x08000020, 4, 0xd1fd3801n), 0);
        assert.equal(m.write(0, 0x08000024, 2, 0x4770n), 0);

        assert.equal(m.addCortexM(1, 12, 0x08000000, 256, 0x20000000, 256, 0x08000008), 0);

        const blMeta = m.decodeMeta(0, 0x0800000a);
        assert.equal(blMeta.kind, INSN_CLASS.CALL);
        assert.equal(blMeta.length, 4);
        assert.equal(blMeta.target, 0x08000020n);

        const retMeta = m.decodeMeta(0, 0x08000024);
        assert.equal(retMeta.kind, INSN_CLASS.RETURN);
        assert.equal(retMeta.length, 2);

        prof.attach(m);
        for (let i = 0; i < 20; ++i) m.step();

        const routines = prof.routines();
        assert.equal(routines.length, 1);
        assert.equal(routines[0].entryPc, 0x08000020);
        assert.equal(routines[0].calls, 1);
        assert.ok(routines[0].wcetCycles > 0);

        const loops = prof.loops();
        assert.equal(loops.length, 1);
        assert.equal(loops[0].maxIters, 4);

        const stats = prof.coreStats(0);
        assert.ok(stats.instructions >= 10);
        assert.equal(stats.classes[INSN_CLASS.CALL].count, 1);

        // Run architecture-independent static+hybrid WCET directly against EmuMachine.decodeMeta
        const report = analyzeMachineProfile({
            machine: m,
            profiler: prof,
            core: 0,
            clockHz: 48000000,
            codeRange: { start: 0x08000000, end: 0x08000100 },
            loopBounds: { '0x8000020': 4 },
            timingModel: { calibration: 'silicon-calibrated', takenBranchPenalty: 1, callPenalty: 2 },
        });
        assert.equal(report.routines.length, 1);
        assert.equal(report.routines[0].wcetClassification, 'conditional-bound');
        assert.equal(report.summary.conditional, 1);
        assert.equal(report.summary.unresolved, 0);

        // Verify bus timing contention applies in WASM
        assert.equal(m.setBusTiming({ flashWaitStates: 2 }), 0);
        const ev = m.step();
        assert.ok(ev.cycles >= 3n);
    } finally {
        prof.detach(m);
        prof.destroy();
        m.destroy();
    }
});
