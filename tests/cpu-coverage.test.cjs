'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const inventory = require('../coverage/instructions.json');
const { validate } = require('../scripts/cpu-coverage.cjs');

test('CPU inventory rejects lost or unsupported coverage claims', () => {
    assert.doesNotThrow(() => validate(inventory));
    const mutations = [
        (data) => { data.inventoryComplete = true; },
        (data) => { data.architectures.pop(); },
        (data) => { data.entries.pop(); },
        (data) => { data.entries[0].implementation = 'complete'; },
        (data) => { data.entries[0].conformance = 'untested'; },
        (data) => { data.entries.push({ ...data.entries[0] }); }
    ];
    for (const mutate of mutations) {
        const data = structuredClone(inventory);
        mutate(data);
        assert.throws(() => validate(data));
    }
});