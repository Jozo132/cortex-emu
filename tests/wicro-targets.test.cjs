'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const { describeBoard, describeCatalogueCore } = require('../scripts/wicro-targets.cjs');

test('Wicro targets preserve distinct support and evidence states', () => {
    const board = describeBoard({ name: 'example', kind: 'board', metadata: {
        cpu: 'cortex-m33', architecture: 'armv8m-mainline', build: { targetOptions: { mcpu: 'cortex-m33' } }
    } });
    assert.equal(board.genericCpu, 'available-partial');
    assert.equal(board.fpu, null);
    assert.equal(board.execution, 'not-run');
    assert.equal(board.siliconAgreement, 'not-tested');
    assert.equal(describeBoard({ name: 'm7', kind: 'board', metadata: { cpu: 'cortex-m7' } }).genericCpu, 'available-partial');
    assert.equal(describeBoard({ name: 'unknown', kind: 'board', metadata: { architecture: 'armv7-m' } }).classification, 'arm-core-unknown');
    assert.equal(describeBoard({ name: 'sdk', kind: 'platform' }), null);
    const unknown = describeCatalogueCore('stm32', 'example', 'stm32u5', { name: 'cm33', type_full: null });
    assert.equal(unknown.cpu, null);
    assert.equal(unknown.genericCpu, 'unsupported-or-unknown');
    const m4 = describeCatalogueCore('stm32', 'example', 'stm32f4', { name: 'cm4', type_full: 'cortex-m4' });
    assert.equal(m4.genericCpu, 'available-partial');
    assert.equal(m4.devicePeripherals, 'not-assessed');
    const rp2350Rv = describeBoard({ name: 'rp2350-rv', kind: 'board', metadata: {
        mcu: 'rp2350a', cpu: 'hazard3', architecture: 'riscv32', build: { target: 'riscv32' }
    } });
    assert.equal(rp2350Rv.classification, 'riscv32');
    assert.equal(rp2350Rv.genericCpu, 'available-partial');
    assert.equal(rp2350Rv.fpu, null);
    const h3Core = describeCatalogueCore('raspberrypi', 'rp2350a', 'rp2350', { name: 'hazard3', type_full: 'hazard3' });
    assert.equal(h3Core.classification, 'riscv32');
    assert.equal(h3Core.genericCpu, 'available-partial');
});