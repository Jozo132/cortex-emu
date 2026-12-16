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
