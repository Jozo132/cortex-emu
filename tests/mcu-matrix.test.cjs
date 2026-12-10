'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const matrix = require('../coverage/mcu-matrix.json');
const { validate, generateHeader } = require('../scripts/mcu-matrix.cjs');

test('MCU support matrix validates and rejects invalid coverage entries', () => {
    assert.doesNotThrow(() => validate(matrix));
    assert.match(generateHeader(matrix), /CORTEX_EMU_MCU_MATRIX_COUNT 12u/);

    const mutations = [
        (data) => { data.schemaVersion = 2; },
        (data) => { data.mcus.pop(); },
        (data) => { data.mcus[0].deviceEnum = 'CORTEX_EMU_DEVICE_UNKNOWN'; },
        (data) => { data.mcus[0].peripherals[0].status = 'magic'; },
        (data) => { data.mcus[0].peripherals.push({ ...data.mcus[0].peripherals[0] }); },
        (data) => { data.mcus[0].alternateFunctions.push({ ...data.mcus[0].alternateFunctions[0] }); },
        (data) => { data.mcus[0].datasheets[0].filename = 'docs/not-gitignored.pdf'; },
    ];
    for (const mutate of mutations) {
        const data = structuredClone(matrix);
        mutate(data);
        assert.throws(() => validate(data));
    }
});
