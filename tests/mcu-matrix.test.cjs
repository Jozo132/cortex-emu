'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const matrix = require('../coverage/mcu-matrix.json');
const { validate, generateHeader } = require('../scripts/mcu-matrix.cjs');

test('MCU support matrix validates and rejects invalid coverage entries', () => {
    assert.doesNotThrow(() => validate(matrix));
    assert.match(generateHeader(matrix), /CORTEX_EMU_MCU_MATRIX_COUNT 14u/);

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

test('unified README counts implemented and verified entries and preserves surrounding text', () => {
    const {buildUnifiedMatrix, updateReadmeMatrix} = require('../scripts/unified-matrix.cjs');
    const data = buildUnifiedMatrix();
    data.devices[0] = {
        ...data.devices[0],
        name: 'Test MCU',
        cpuInventory: {ready: 2, total: 4},
        peripheralInventory: {ready: 2, total: 4, partial: 1, unimplemented: 1},
        alternateFunctionInventory: {ready: 1, total: 3},
    };
    const start = '<!-- unified-support:start -->';
    const end = '<!-- unified-support:end -->';
    const original = 'before\r\n' + start + '\r\nstale\r\n' + end + '\r\nafter';
    const generated = updateReadmeMatrix(original, data);
    assert.match(generated, /Test MCU.* M0\+ \| 2\/4 \| 2\/4 \| 1\/3 \| 2 \|/);
    assert.equal(updateReadmeMatrix(generated, data), generated);
    assert.ok(generated.startsWith('before\r\n' + start + '\r\n'));
    assert.ok(generated.endsWith('\r\n' + end + '\r\nafter'));
    assert.throws(() => updateReadmeMatrix(start + start + end, data), /marker pair/);
});

test('RISC-V instruction and device coverage matrices (CH32V003, ESP32-C3, CH32V307) are schema-valid', () => {
    const rv = require('../coverage/riscv-instructions.json');
    assert.equal(rv.schemaVersion, 1);
    for (const model of ['generic', 'hazard3', 'qingke-v2a', 'qingke-v4f', 'esp32c3']) {
        assert.ok(rv.processorModels[model], `Missing processorModel ${model}`);
    }
    for (const file of ['ch32v003-matrix.json', 'esp32c3-matrix.json', 'ch32v307-matrix.json']) {
        const doc = require(`../coverage/${file}`);
        assert.equal(doc.schemaVersion, 1, `${file} schemaVersion`);
        assert.equal(doc.architecture, 'riscv32', `${file} architecture`);
        assert.ok(Array.isArray(doc.peripherals) && doc.peripherals.length >= 15, `${file} peripherals`);
        const seen = new Set();
        for (const p of doc.peripherals) {
            assert.ok(typeof p.id === 'string' && !seen.has(p.id), `${file} duplicate peripheral ${p.id}`);
            seen.add(p.id);
            assert.ok(['unimplemented', 'partial', 'implemented', 'verified'].includes(p.status), `${file} invalid status ${p.status}`);
        }
    }
});

test('CH32V003 bench measurements appear in the generated unified inventory and README', () => {
    const {buildUnifiedMatrix, updateReadmeMatrix} = require('../scripts/unified-matrix.cjs');
    const inventory = require('../coverage/ch32v003-matrix.json');
    const matrix = buildUnifiedMatrix();
    const device = matrix.devices.find(({id}) => id === inventory.id);
    assert.equal(device.peripheralInventory.total, inventory.peripherals.length);
    assert.equal(device.siliconQualification, 'partial');
    assert.equal(device.timingCalibration, 'partial-silicon-calibration');
    assert.deepEqual(device.benchQualification, inventory.benchQualification);

    const generated = updateReadmeMatrix('<!-- unified-support:start -->\n<!-- unified-support:end -->', matrix);
    assert.match(generated, /\[WCH CH32V003\]\(coverage\/ch32v003-matrix\.json\)/);
    assert.ok(generated.includes(inventory.benchQualification.timingEvidence));
    assert.equal(updateReadmeMatrix(generated, matrix), generated);
});

test('every architecture shares one device table with auditable AF and gap counts', () => {
    const {buildUnifiedMatrix, renderDeviceCoverage} = require('../scripts/unified-matrix.cjs');
    const matrix = buildUnifiedMatrix();
    const output = renderDeviceCoverage(matrix, 'pinned/');
    assert.equal(output.split('\n').filter(line => line.startsWith('| [')).length, matrix.devices.length);
    assert.equal(output.match(/\| Target \| Architecture \| Core \| CPU features \| Peripherals \| AF routes \| Peripheral gaps \|/g).length, 1);
    for (const device of matrix.devices) {
        assert.ok(output.includes(`[${device.name}](pinned/${device.inventory})`));
        for (const [backend, coverage] of Object.entries(device.offlineTests)) {
            if (coverage) assert.ok(output.includes(`(pinned/coverage/offline-test-report.md#${device.id}-${backend})`));
        }
    }

    const esp8266 = matrix.devices.find(device => device.id === 'esp8266');
    const groups = require('../coverage/xtensa-instructions.json').instructionGroups;
    assert.equal(esp8266.cpuInventory.total, groups.filter(group => group.lx106 !== 'unsupported_traps').length);
    assert.match(output, /ESP8266.*instruction groups.*\| 4\/10 \| — \| 6 \|.*Recorded cases/);
    const ch32 = matrix.devices.find(device => device.id === 'ch32v003');
    const routes = require('../coverage/ch32v003-matrix.json').alternateFunctions;
    assert.equal(new Set(routes.map(route => `${route.peripheral}/${route.signal}/${route.remap}`)).size, routes.length);
    const {ready, total} = ch32.alternateFunctionInventory;
    assert.equal(total, routes.length);
    assert.equal(ready, routes.filter(route => route.status === 'implemented').length);
    assert.ok(output.split('\n').some(row => row.includes('CH32V003') && row.includes(`| 21/21 | ${ready}/${total} | 0 |`)));
    const arm = matrix.devices.find(device => device.id === 'bl2028n');
    const {cpuFeatures, peripherals, alternateFunctions} = require('../coverage/bl2028n.json').capabilities;
    for (const [entries, inventory] of [
        [cpuFeatures, arm.cpuInventory],
        [peripherals, arm.peripheralInventory],
        [alternateFunctions, arm.alternateFunctionInventory],
    ]) {
        const keys = entries.map(entry => entry.id || [entry.pin, entry.peripheral, entry.signal].join('/'));
        assert.equal(new Set(keys).size, entries.length);
        assert.equal(inventory.total, entries.length);
        assert.equal(inventory.ready, entries.filter(entry => ['implemented', 'verified'].includes(entry.status)).length);
    }
    const row = output.split('\n').find(line => line.includes('BL2028N'));
    assert.match(row, /12\/16 capability groups.*\| 10\/24 · 13 partial \| 4\/44 \| 14 \|.*Recorded cases/);
    assert.match(row, /37\/40 groups.*Recorded cases.*30 groups/);
    const native = require('node:fs').readFileSync(require.resolve('./test_armv5.c'), 'utf8');
    const main = native.slice(native.indexOf('int main(void)'));
    for (const entry of arm.capabilityChecks) {
        if (entry.status === 'unimplemented') {
            assert.ok(!entry.native && !entry.silicon);
            continue;
        }
        assert.ok(entry.native && main.includes(`    ${entry.native}();`), entry.id);
        if (entry.silicon) assert.match(entry.silicon, /^[0-9a-f]{7} .+/);
    }
    assert.match(output, /GPIO and timer\/PWM matched 14\/14 checks/);
    assert.match(output, /Seven peripheral suites matched 38\/38 checks/);
    const n76 = matrix.devices.find(device => device.id === 'n76e003');
    const n76Routes = require('../coverage/n76e003-matrix.json').alternateFunctions;
    assert.equal(new Set(n76Routes.map(({peripheral, signal, pin}) => `${peripheral}/${signal}/${pin}`)).size, n76Routes.length);
    assert.deepEqual(n76Routes.filter(route => route.signal === 'IC3').map(route => route.pin), ['P0.0', 'P0.4']);
    assert.equal(n76Routes.find(route => route.signal === 'PWM2' && route.pin === 'P0.5').pad, 1);
    assert.equal(n76.alternateFunctionInventory.total, n76Routes.length);
    assert.equal(n76.alternateFunctionInventory.ready, n76Routes.filter(route => ['implemented', 'verified'].includes(route.status)).length);
    assert.ok(output.split('\n').some(row => row.includes('N76E003AT20') &&
        row.includes(`| ${n76.alternateFunctionInventory.ready}/${n76.alternateFunctionInventory.total} |`)));
    // Hazard3 harts share the RP2350A peripheral and AF inventory.
    assert.match(output, /RP2350 \(Hazard3\).*configured extensions.*\| 27\/27 \| 12\/12 \| 0 \|/);

    matrix.devices.push({...esp8266, id: 'new-xtensa', name: 'New Xtensa', alternateFunctionInventory: {ready:1, total:2}});
    assert.match(renderDeviceCoverage(matrix), /New Xtensa.*\| 4\/10 \| 1\/2 \| 6 \|/);
});

test('every architecture and target has linked offline coverage with honest smoke-test scope', () => {
    const {buildUnifiedMatrix, renderOfflineReport, renderDeviceCoverage} = require('../scripts/unified-matrix.cjs');
    const matrix = buildUnifiedMatrix();
    const report = renderOfflineReport(matrix);
    const overview = renderDeviceCoverage(matrix);
    for (const device of matrix.devices) {
        assert.ok(report.includes(`<a id="${device.id}"></a>`));
        assert.ok(overview.includes(`coverage/offline-test-report.md#${device.id}-native-c`));
        assert.ok(report.includes(`<a id="${device.id}-wasm"></a>`));
    }
    for (const architecture of matrix.architectures) assert.ok(report.includes(`## ${architecture.id}\n`));
    assert.match(report, /STM32G431CB\n\n<a id="stm32g431cb-native-c"><\/a>\n\*\*Native C\.\*\* Profile selection and inventory checks/);
    assert.match(report, /\*\*Native C\.\*\* SYSCFG and EXTI cases/);
    assert.match(overview, /\| Native C \| WASM \| Silicon agreement \|/);
    assert.match(overview, /STM32C011F6.*#stm32c011-native-c\).*#stm32c011-wasm\)/);
    assert.match(overview, /STM32H743VIT6.*#stm32h743vit6-native-c\) \| — \|/);
    assert.match(overview, /CH32V003.*\| riscv32 \| QingKe V2A \|/);
    assert.match(overview, /ESP32 \(Original\).*\| xtensa \| LX6 \|.*Core cases.*Device cases/);
});
