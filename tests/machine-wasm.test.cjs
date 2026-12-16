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
        assert.equal(m.run(4n), 0);
        assert.ok(m.time() >= 4n);
    } finally { m.destroy(); }
});
