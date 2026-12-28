'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const { analyzeFirmware } = require('../scripts/wcet.cjs');

test('BL2028N RTA requires a bounded ARM routine and includes fetch stalls', async () => {
    const firmware = Buffer.alloc(24);
    // BL, park, MOV r0,#4, SUBS, BNE, BX LR
    [0xeb000000, 0xeafffffe, 0xe3a00004, 0xe2500001, 0x1afffffd, 0xe12fff1e]
        .forEach((word, i) => firmware.writeUInt32LE(word, i * 4));
    const options = { mcu: 'bl2028n', firmware, timingModel: { flashWaitStates: 1 },
        tasks: [{ id: 'loop', entryPc: 0x10008, periodCycles: 100, priority: 0 }] };
    const bounded = await analyzeFirmware({ ...options, loopBounds: { '0x1000c': 4 } });
    assert.equal(bounded.cyclesExecuted, 36);
    assert.equal(bounded.rta[0].responseCycles, 28);
    assert.equal(bounded.rta[0].rtaStatus, 'conditional');
    assert.equal((await analyzeFirmware(options)).routines[0].wcetClassification, 'unresolved');
    firmware.writeUInt32LE(0xffffffff, 8);
    const fault = await analyzeFirmware(options);
    assert.equal(fault.faults, 1);
    assert.equal(fault.rta[0].responseCycles, null);
});

test('BL2028N reads P23 and conditionally transmits on UART2 under configured bus stalls', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const m = EmuMachine.createBl2028n(e, 120000000, 0x10000);
    try {
        assert.equal(e.emu_bl2028n_inputs(m.handle, 1 << 23), 0);
        assert.equal(m.read(0, 0x80285c, 4), 0x69n);
        for (const [i, word] of [0xe5901000, 0xe2111001, 0x15821000, 0xe5934000].entries()) {
            assert.equal(m.write(0, 0x10000 + i * 4, 4, BigInt(word)), 0);
        }
        m.writeRegister(0, 0, 0x80285cn);
        m.writeRegister(0, 2, 0x80220cn);
        m.writeRegister(0, 3, 0x400000n);
        m.setBusTiming({ flashWaitStates: 1, sramWaitStates: 2, mmioWaitStates: 5, dmaContentionCycles: 3 });
        assert.deepEqual(Array.from({ length: 4 }, () => m.step().cycles), [12n, 2n, 11n, 9n]);
        assert.equal(e.emu_bl2028n_tx(m.handle, 1), 0x101);
    } finally { m.destroy(); }
});
