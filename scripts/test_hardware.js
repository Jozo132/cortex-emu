'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const assert = require('node:assert/strict');
const crypto = require('crypto');
const { execFileSync } = require('child_process');
const root = path.resolve(__dirname, '..');
const reportAddress = 0x20001000;
const reportSize = 1024;

function buildProbe(directory, gcc = process.env.ARM_GCC || 'arm-none-eabi-gcc',
    objcopy = process.env.ARM_OBJCOPY || gcc.replace(/gcc(?=\.exe$|$)/, 'objcopy'), variant = 'core') {
    if (!['core', 'io', 'timing', 'extended', 'arbitration'].includes(variant)) throw new Error('Unknown probe variant');
    fs.mkdirSync(directory, { recursive: true });
    const elf = path.join(directory, 'stm32c0-probe.elf');
    const binary = path.join(directory, 'stm32c0-probe.bin');
    execFileSync(gcc, ['-mcpu=cortex-m0plus', '-mthumb', '-Os', '-ffreestanding', '-fno-builtin',
        '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '-nostdlib',
        ...(variant === 'io' ? ['-DPROBE_IO'] : []),
        ...(variant === 'timing' ? ['-DPROBE_TIMING'] : []),
        ...(variant === 'extended' ? ['-DPROBE_EXTENDED'] : []),
        ...(variant === 'arbitration' ? ['-DPROBE_ARBITRATION'] : []),
        '-Wl,-T,' + path.join(root, 'tests/hardware/stm32c0_probe.ld'),
        path.join(root, 'tests/hardware/stm32c0_probe.c'), '-o', elf], { stdio: 'pipe' });
    execFileSync(objcopy, ['-O', 'binary', elf, binary], { stdio: 'pipe' });
    const image = fs.readFileSync(binary);
    if (image.length > 4096 || image.readUInt32LE(0) !== 0x20001800) throw new Error('Invalid RAM probe geometry');
    return { binary, elf, image, entry: image.readUInt32LE(4) };
}

function parseReport(buffer) {
    if (buffer.length < 16) throw new Error('Probe report truncated');
    if (buffer.readUInt32LE(0) !== 0xC011CAFE) throw new Error('Probe report magic missing');
    const status = buffer.readUInt32LE(4);
    const count = buffer.readUInt32LE(8);
    if (status !== 2 || !count || count > 120 || buffer.length < 16 + count * 8 || buffer.readUInt32LE(12)) {
        throw new Error(`Probe incomplete: status=${status}, count=${count}, fault=${buffer.readUInt32LE(12)}`);
    }
    return Array.from({ length: count }, (_, index) => ({
        id: '0x' + buffer.readUInt32LE(16 + index * 8).toString(16).toUpperCase(),
        value: buffer.readUInt32LE(20 + index * 8),
    }));
}

async function emulateProbe(image, inputs = []) {
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(path.join(root, 'wasm/dist/cortex_emu.wasm')), {
        env: { cortex_emu_custom_v1: () => 0 },
    });
    const api = instance.exports;
    api.initialize();
    const machine = api.cortex_emu_create();
    try {
        api.cortex_emu_configure(machine, 1, 0x08000000, 32768, 0x20000000, 6144, 12000000);
        if (api.cortex_emu_set_device(machine, 2) !== 0) throw new Error('Device selection failed');
        api.cortex_emu_load_flash(machine, 0, image.readUInt32LE(0));
        api.cortex_emu_load_flash(machine, 4, image.readUInt32LE(4));
        api.cortex_emu_reset(machine);
        for (let offset = 0; offset < image.length; offset++) api.cortex_emu_write8(machine, 0x20000000 + offset, image[offset]);
        for (const { address, value } of inputs) {
            if (address < 0x200014E0 || address >= 0x20001500 || (address & 3)) throw new Error('Invalid probe input address');
            api.cortex_emu_write32(machine, address, value);
        }
        api.cortex_emu_set_reg(machine, 15, image.readUInt32LE(4) & ~1);
        for (let budget = 0; budget < 2000000; budget += 256) {
            for (let step = 0; step < 256; step++) api.cortex_emu_step(machine);
            if (api.cortex_emu_read32(machine, reportAddress + 4) >= 2) break;
            if (api.cortex_emu_get_fault_count(machine) || api.cortex_emu_is_halted(machine)) {
                throw new Error(`Emulator fault/halt at 0x${(api.cortex_emu_get_reg(machine, 15) >>> 0).toString(16)}`);
            }
        }
        const buffer = Buffer.alloc(reportSize);
        for (let offset = 0; offset < reportSize; offset += 4) buffer.writeUInt32LE(api.cortex_emu_read32(machine, reportAddress + offset) >>> 0, offset);
        return parseReport(buffer);
    } finally { api.cortex_emu_destroy(machine); }
}

function loadFixture(name, expectedCount) {
    const fixture = JSON.parse(fs.readFileSync(path.join(root, 'tests/hardware', name), 'utf8'));
    const digest = data => crypto.createHash('sha256').update(data).digest('hex');
    const image = Buffer.from(fixture.probe.imageBase64, 'base64');
    assert.equal(digest(image), fixture.probe.imageSha256, 'Captured probe image hash');
    const textDigest = relative => digest(fs.readFileSync(path.join(root, relative), 'utf8').replace(/\r\n/g, '\n'));
    const sourcePath = fixture.probe.source || 'tests/hardware/stm32c0_probe.c';
    assert.equal(textDigest(sourcePath), fixture.probe.sourceSha256,
        'Probe source changed: recapture hardware before accepting a new fixture');
    assert.equal(textDigest('tests/hardware/stm32c0_probe.ld'), fixture.probe.linkerSha256,
        'Probe linker changed: recapture hardware before accepting a new fixture');
    assert.equal(new Set(fixture.observations.map(item => item.id)).size, expectedCount, 'Unique hardware observation count');
    assert.equal(fixture.observations.length, expectedCount, 'Complete hardware observation count');
    return { fixture, image };
}

async function replayFixtureFile(name, expectedCount) {
    const { fixture, image } = loadFixture(name, expectedCount);
    const actual = await emulateProbe(image, fixture.inputs || []);
    assert.deepEqual(actual, fixture.observations, 'SRAM probe must reproduce each hardware observation in order');
    console.log(`PASS STM32C011 hardware fixture: ${actual.length}/${fixture.observations.length} observations`);
}

async function replayTimingCalibration() {
    const { fixture, image } = loadFixture('stm32c011-timing-observations.json', 48);
    assert.equal(fixture.captures.length, 4, 'Four independent silicon timing captures');
    const ids = fixture.observations.map(record => record.id);
    for (const capture of fixture.captures) {
        assert.deepEqual(capture.map(record => record.id), ids, 'Timing captures have identical ordered observations');
        for (const record of capture) assert.ok(Number.isInteger(record.value) && record.value >= 0 && record.value <= 0xFFFFFF);
    }
    assert.deepEqual(fixture.observations, fixture.captures[0], 'Primary observation is the first raw capture');
    const actual = await emulateProbe(image);
    assert.deepEqual(actual.map(record => record.id), ids, 'Timing replay has identical ordered observations');
    let checks = 0;
    function check(id, phaseBudget) {
        const key = '0x' + id.toString(16).toUpperCase();
        const measured = fixture.captures.map(capture => capture.find(record => record.id === key).value);
        const value = actual.find(record => record.id === key).value;
        const minimum = Math.min(...measured) - phaseBudget;
        const maximum = Math.max(...measured) + phaseBudget;
        assert.ok(value >= minimum && value <= maximum,
            `${key}: ${value} outside silicon interval ${minimum}..${maximum}`);
        checks++;
    }
    for (const id of [0x6002, 0x6006, 0x600A]) check(id, 0);
    for (let index = 0; index < 4; index++) {
        const divider = 1 << index;
        check(0x6102 + index * 0x20, divider - 1);
        check(0x6112 + index * 0x20, 0);
        check(0x6202 + index * 4, 1);
    }
    check(0x6302, 0);
    console.log(`PASS STM32C011 timing calibration: ${checks} checks; 4 captures x 48 raw observations`);
    console.log('KNOWN GAP STM32C011 timing: absolute instruction/bus sample offsets are diagnostic only');
}

async function replayF103Avalanche() {
    const fixture = JSON.parse(fs.readFileSync(path.join(root, 'tests/hardware/stm32f103-avalanche-observations.json'), 'utf8'));
    const digest = data => crypto.createHash('sha256').update(data).digest('hex');
    const image = Buffer.from(fixture.probe.imageBase64, 'base64');
    assert.equal(digest(image), fixture.probe.imageSha256);
    for (const component of ['source', 'linker']) {
        const text = fs.readFileSync(path.join(root, fixture.probe[component]), 'utf8').replaceAll('\r\n', '\n');
        const expected = component === 'source' ? fixture.formattedSourceSha256 : fixture.probe[component + 'Sha256'];
        assert.equal(digest(text), expected, 'Recapture hardware after changing the F103 probe ' + component);
    }

    const { instance } = await WebAssembly.instantiate(fs.readFileSync(path.join(root, 'wasm/dist/cortex_emu.wasm')), {
        env: { cortex_emu_custom_v1: () => 0 },
    });
    const api = instance.exports;
    api.initialize();
    const entry = 0x20000800;
    const report = 0x20000200;
    const complete = 0xa2f033ee;
    let passed = 0;
    for (const [seed, mask, , sent, tx, timers, , irqCount, irq] of fixture.silicon) {
        const machine = api.cortex_emu_create();
        try {
            api.cortex_emu_configure(machine, 2, 0x08000000, 65536, 0x20000000, 20480, fixture.hclkHz);
            assert.equal(api.cortex_emu_set_device(machine, 4), 0);
            api.cortex_emu_load_flash(machine, 0, 0x20004ff0);
            api.cortex_emu_load_flash(machine, 4, entry | 1);
            api.cortex_emu_reset(machine);
            for (let offset = 0; offset < image.length; offset += 4) {
                api.cortex_emu_write32(machine, entry + offset, image.readUInt32LE(offset));
            }
            api.cortex_emu_write32(machine, report, seed);
            api.cortex_emu_write32(machine, report + 4, mask);
            const word = index => api.cortex_emu_read32(machine, report + index * 4) >>> 0;
            for (let budget = 0; budget < 14000000 && word(2) !== complete; budget += 10000) {
                assert.ok(api.cortex_emu_run(machine, 10000), 'F103 avalanche halted for seed ' + seed);
            }
            assert.equal(word(2), complete);
            assert.equal(word(5), fixture.rounds);
            assert.deepEqual([word(14), word(15), word(16)], timers);
            assert.ok(word(17) > 0, 'timer handlers must be preempted');
            assert.equal(word(18), irqCount);
            assert.equal(word(20), irq);
            assert.equal(word(25), 0, 'firmware fault');
            assert.equal(word(27), 0, 'spurious timer interrupts');
            for (let lane = 0; lane < sent.length; lane++) {
                assert.equal(word(6 + lane), sent[lane]);
                assert.equal(word(10 + lane), tx[lane]);
            }
            assert.equal(word(3), 0);
            if (mask === 15) assert.ok(word(22) > 0, 'protocol lanes must overlap during DMA');
            passed++;
        } finally { api.cortex_emu_destroy(machine); }
    }
    console.log('PASS STM32F103 avalanche: ' + passed + ' complete replays');
}

async function replayTimingQualification() {
    const fixture = JSON.parse(fs.readFileSync(path.join(root, 'tests/hardware/stm32c011-timing-qualification.json'), 'utf8'));
    const digest = data => crypto.createHash('sha256').update(data).digest('hex');
    const image = Buffer.from(fixture.probe.imageBase64, 'base64');
    assert.equal(digest(image), fixture.probe.imageSha256, 'Qualification probe image hash');
    const textDigest = rel => digest(fs.readFileSync(path.join(root, rel), 'utf8').replace(/\r\n/g, '\n'));
    assert.equal(textDigest(fixture.probe.source), fixture.formattedSourceSha256, 'Qualification probe source hash');
    assert.equal(textDigest(fixture.probe.linker), fixture.probe.linkerSha256, 'Qualification probe linker hash');
    assert.equal(fixture.calibration.length, 3, 'Three calibration captures');
    assert.equal(fixture.heldOut.length, 3, 'Three independently seeded held-out captures');

    const tightBounds = new Map([
        ['0x7001', 2], ['0x7002', 2], ['0x7003', 2], ['0x7004', 2],
        ['0x7101', 2], ['0x7102', 2], ['0x7103', 2],
        ['0x7201', 2], ['0x7202', 2], ['0x7203', 2], ['0x7204', 2], ['0x7205', 2],
        ['0x7301', 3], ['0x7302', 3], ['0x7303', 3], ['0x7304', 3], ['0x7305', 3], ['0x7306', 3], ['0x7307', 3], ['0x7308', 2],
        ['0x7501', 3], ['0x7502', 3], ['0x7503', 3], ['0x7504', 3],
    ]);
    const conservativeBounds = new Map([
        ['0x7005', 40], ['0x7401', 10], ['0x7402', 35], ['0x7403', 12], ['0x7404', 12],
        ['0x7505', 40], ['0x7601', 8],
    ]);

    let checks = 0;
    for (const [splitName, runs] of [['calibration', fixture.calibration], ['heldOut', fixture.heldOut]]) {
        for (const run of runs) {
            const seed = Number.parseInt(run.seed, 16) >>> 0;
            const actual = await emulateProbe(image, [{ address: 0x200014E0, value: seed }]);
            assert.equal(actual.length, run.observations.length, `${splitName} ${run.seed} observation count`);
            for (const obs of run.observations) {
                const emu = actual.find(r => r.id === obs.id);
                assert.ok(emu, `${splitName} ${run.seed} missing ${obs.id}`);
                if (tightBounds.has(obs.id)) {
                    const tol = tightBounds.get(obs.id);
                    const delta = Math.abs(emu.value - obs.value);
                    assert.ok(delta <= tol, `${splitName} ${run.seed} ${obs.id}: emu=${emu.value} hw=${obs.value} (|delta|=${delta} > ${tol})`);
                    checks++;
                } else if (conservativeBounds.has(obs.id)) {
                    const maxOver = conservativeBounds.get(obs.id);
                    const delta = emu.value - obs.value;
                    assert.ok(delta >= 0 && delta <= maxOver, `${splitName} ${run.seed} ${obs.id}: emu=${emu.value} hw=${obs.value} (delta=${delta} outside [0, ${maxOver}])`);
                    checks++;
                }
            }
        }
    }
    console.log(`PASS STM32C011 48MHz timing qualification: ${checks} assertions across 3 calibration + 3 held-out captures (192 raw observations)`);
}

async function replayMm32TimingQualification() {
    const fixture = JSON.parse(fs.readFileSync(path.join(root, 'tests/hardware/mm32f0010-timing-qualification.json'), 'utf8'));
    const digest = data => crypto.createHash('sha256').update(data).digest('hex');
    const image = Buffer.from(fixture.probe.imageBase64, 'base64');
    const flashHead = Buffer.from(fixture.probe.flashHeadBase64, 'base64');
    assert.equal(digest(image), fixture.probe.imageSha256, 'MM32 qualification probe image hash');
    const textDigest = rel => digest(fs.readFileSync(path.join(root, rel), 'utf8').replace(/\r\n/g, '\n'));
    assert.equal(textDigest(fixture.probe.source), fixture.formattedSourceSha256, 'MM32 qualification probe source hash');
    assert.equal(textDigest(fixture.probe.linker), fixture.probe.linkerSha256, 'MM32 qualification probe linker hash');
    assert.equal(fixture.calibration.length, 3, 'Three MM32 calibration captures');
    assert.equal(fixture.heldOut.length, 3, 'Three MM32 held-out captures');

    const { instance } = await WebAssembly.instantiate(
        fs.readFileSync(path.join(root, 'wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } }
    );
    const api = instance.exports;
    api.initialize();

    const tightBounds = new Map([
        ['0x7001', 1], ['0x7002', 1], ['0x7003', 1], ['0x7004', 1], ['0x7005', 2],
        ['0x7101', 1], ['0x7102', 1], ['0x7103', 1],
        ['0x7201', 2], ['0x7202', 2], ['0x7203', 1],
        ['0x7301', 2], ['0x7302', 2], ['0x7303', 2], ['0x7304', 2], ['0x7305', 2], ['0x7306', 2], ['0x7307', 8], ['0x7308', 1],
        ['0x7401', 4], ['0x7402', 8], ['0x7403', 8], ['0x7404', 8], ['0x7601', 20],
    ]);

    let checks = 0;
    for (const [splitName, runs] of [['calibration', fixture.calibration], ['heldOut', fixture.heldOut]]) {
        for (const run of runs) {
            const seed = Number.parseInt(run.seed, 16) >>> 0;
            const m = api.cortex_emu_create();
            try {
                api.cortex_emu_configure(m, 0, 0x08000000, 16384, 0x20000000, 2048, 8000000);
                assert.equal(api.cortex_emu_set_device(m, 3), 0);
                for (let off = 0; off < flashHead.length; off += 4) api.cortex_emu_load_flash(m, off, flashHead.readUInt32LE(off));
                api.cortex_emu_reset(m);
                for (let i = 0; i < image.length; i++) api.cortex_emu_write8(m, 0x20000000 + i, image[i]);
                api.cortex_emu_write32(m, 0x2000078C, seed);
                api.cortex_emu_set_reg(m, 13, image.readUInt32LE(0));
                api.cortex_emu_set_reg(m, 15, image.readUInt32LE(4) & ~1);
                for (let b = 0; b < 2000000; b += 256) {
                    for (let s = 0; s < 256; s++) api.cortex_emu_step(m);
                    if (api.cortex_emu_read32(m, 0x20000704) >= 2) break;
                }
                assert.equal(api.cortex_emu_read32(m, 0x20000700) >>> 0, 0x0010CAFE);
                assert.equal(api.cortex_emu_read32(m, 0x20000704) >>> 0, 2);
                assert.equal(api.cortex_emu_read32(m, 0x20000708) >>> 0, run.observations.length);
                for (let i = 0; i < run.observations.length; i++) {
                    const obs = run.observations[i];
                    const emuVal = api.cortex_emu_read32(m, 0x20000710 + i * 4) >>> 0;
                    if (obs.id === '0x7602') {
                        assert.equal(emuVal, obs.value, `MM32 ${splitName} ${run.seed} checksum mismatch`);
                        checks++;
                    } else if (tightBounds.has(obs.id)) {
                        const tol = tightBounds.get(obs.id);
                        const delta = Math.abs(emuVal - obs.value);
                        assert.ok(delta <= tol, `MM32 ${splitName} ${run.seed} ${obs.id}: emu=${emuVal} hw=${obs.value} (|delta|=${delta} > ${tol})`);
                        checks++;
                    }
                }
            } finally {
                api.cortex_emu_destroy(m);
            }
        }
    }
    console.log(`PASS MM32F0010 48MHz timing qualification: ${checks} assertions across 3 calibration + 3 held-out captures (150 raw observations)`);
}

async function replayRp2350ArmTimingQualification() {
    const fixture = JSON.parse(fs.readFileSync(path.join(root, 'tests/hardware/rp2350a-timing-qualification.json'), 'utf8'));
    const digest = data => crypto.createHash('sha256').update(data).digest('hex');
    const image = Buffer.from(fixture.probe.imageHex, 'hex');
    assert.equal(digest(image), fixture.probe.imageSha256, 'RP2350A ARM qualification probe image hash');
    const textDigest = rel => digest(fs.readFileSync(path.join(root, rel), 'utf8').replaceAll('\r\n', '\n'));
    assert.equal(textDigest(fixture.probe.source), fixture.probe.sourceSha256, 'RP2350A ARM qualification source hash');
    assert.equal(textDigest(fixture.probe.linker), fixture.probe.linkerSha256, 'RP2350A ARM qualification linker hash');
    assert.equal(fixture.calibration.length, 3, 'RP2350A ARM 3 calibration captures');
    assert.equal(fixture.heldOut.length, 3, 'RP2350A ARM 3 held-out captures');

    const { instance } = await WebAssembly.instantiate(fs.readFileSync(path.join(root, 'wasm/dist/cortex_emu.wasm')), {
        env: { cortex_emu_custom_v1: () => 0 },
    });
    const api = instance.exports;
    api.initialize();

    const exactIds = new Set(['0x7000', '0x7001', '0x7017', '0x7018', '0x7410', '0x7407', '0x7406', '0x7501', '0x7502', '0x7610']);
    const entry0 = image.readUInt32LE(4) >>> 0;
    const entry1 = image.readUInt32LE(79 * 4) >>> 0;
    let checks = 0;

    for (const [splitName, runs] of [['calibration', fixture.calibration], ['heldOut', fixture.heldOut]]) {
        for (const run of runs) {
            const seed = Number.parseInt(run.seed, 16) >>> 0;
            const h = api.cortex_emu_create();
            try {
                assert.equal(api.cortex_emu_configure_rp2350(h, 256 * 1024), 0);
                api.cortex_emu_load_flash(h, 0, image.readUInt32LE(0));
                api.cortex_emu_load_flash(h, 4, entry0);
                api.cortex_emu_reset(h);
                for (let i = 0; i < image.length; i++) api.cortex_emu_write8(h, 0x20000000 + i, image[i]);
                api.cortex_emu_write32(h, 0x20010800, seed);
                api.cortex_emu_write32(h, 0x20010804, 1);
                api.cortex_emu_set_reg(h, 13, image.readUInt32LE(0));
                api.cortex_emu_set_reg(h, 15, entry0 & ~1);
                assert.equal(api.cortex_emu_start_rp2350_core1(h, entry1 | 1), 0);
                for (let b = 0; b < 500000; b += 256) {
                    for (let s = 0; s < 256; s++) api.cortex_emu_step(h);
                    if ((api.cortex_emu_read32(h, 0x20010004) >>> 0) >= 2) break;
                }
                assert.equal(api.cortex_emu_read32(h, 0x20010000) >>> 0, 0xC011CAFE);
                assert.equal(api.cortex_emu_read32(h, 0x20010004) >>> 0, 2);
                assert.equal(api.cortex_emu_read32(h, 0x2001000C) >>> 0, 0);
                assert.equal(api.cortex_emu_read32(h, 0x20010008) >>> 0, run.observations.length);
                for (let i = 0; i < run.observations.length; i++) {
                    const obs = run.observations[i];
                    const emuId = '0x' + (api.cortex_emu_read32(h, 0x20010010 + i * 8) >>> 0).toString(16).toUpperCase();
                    const emuVal = api.cortex_emu_read32(h, 0x20010014 + i * 8) >>> 0;
                    assert.equal(emuId, obs.id);
                    if (exactIds.has(obs.id)) {
                        assert.equal(emuVal, obs.value, `RP2350A ARM ${splitName} ${run.seed} ${obs.id}`);
                        checks++;
                    } else if (obs.id === '0x7503') {
                        assert.ok(emuVal >= 1, `RP2350A ARM ${splitName} ${run.seed} Doorbell IRQ26 fired`);
                        checks++;
                    }
                }
            } finally {
                api.cortex_emu_destroy(h);
            }
        }
    }
    console.log(`PASS RP2350A ARM Cortex-M33 dual-core qualification: ${checks} assertions across 3 calibration + 3 held-out captures (186 raw observations)`);
}

async function replayRp2350RvTimingQualification() {
    const { pathToFileURL } = require('node:url');
    const { EmuMachine } = await import(pathToFileURL(path.join(root, 'wasm/emu_machine.mjs')).href);
    const fixture = JSON.parse(fs.readFileSync(path.join(root, 'tests/hardware/rp2350-rv-timing-qualification.json'), 'utf8'));
    const digest = data => crypto.createHash('sha256').update(data).digest('hex');
    const image = Buffer.from(fixture.probe.imageBase64, 'base64');
    assert.equal(digest(image), fixture.probe.imageSha256, 'RP2350-RV Hazard3 qualification probe image hash');
    const textDigest = rel => digest(fs.readFileSync(path.join(root, rel), 'utf8').replaceAll('\r\n', '\n'));
    assert.equal(textDigest(fixture.probe.source), fixture.probe.sourceSha256, 'RP2350-RV Hazard3 qualification source hash');
    assert.equal(textDigest(fixture.probe.linker), fixture.probe.linkerSha256, 'RP2350-RV Hazard3 qualification linker hash');
    assert.equal(fixture.calibration.length, 3, 'RP2350-RV Hazard3 3 calibration captures');
    assert.equal(fixture.heldOut.length, 3, 'RP2350-RV Hazard3 3 held-out captures');

    const { instance } = await WebAssembly.instantiate(fs.readFileSync(path.join(root, 'wasm/dist/cortex_emu.wasm')), {
        env: { cortex_emu_custom_v1: () => 0 },
    });
    const ex = instance.exports;
    ex.initialize();

    const exactIds = new Set([
        '0x8000', '0x8001', '0x8002', '0x8003', '0x8004', '0x8006', '0x8007',
        '0x8008', '0x8018', '0x8009', '0x8019', '0x801A', '0x8104',
        '0x8410', '0x8501', '0x8504', '0x8502', '0x8503', '0x8610',
    ]);
    const tightBounds = new Map([['0x8005', 2], ['0x800A', 3], ['0x8101', 2], ['0x8102', 2]]);
    let checks = 0;

    for (const [splitName, runs] of [['calibration', fixture.calibration], ['heldOut', fixture.heldOut]]) {
        for (const run of runs) {
            const seed = Number.parseInt(run.seed, 16) >>> 0;
            const m = EmuMachine.createRp2350Rv(ex, 256 * 1024, 0x20000000, 0);
            try {
                for (let i = 0; i < image.length; i++) m.write(0, 0x20000000 + i, 1, BigInt(image[i]));
                m.write(0, 0x20010800, 4, BigInt(seed));
                m.write(0, 0x20010804, 4, 1n);
                m.resetCpu(0, 0x20000000);
                assert.equal(m.startCore1(0x20000000), 0);
                for (let b = 0; b < 500000; b += 256) {
                    for (let s = 0; s < 256; s++) m.step();
                    if (Number(m.read(0, 0x20010004, 4)) >= 2) break;
                }
                assert.equal(Number(m.read(0, 0x20010000, 4)), 0xC011CAFE);
                assert.equal(Number(m.read(0, 0x20010004, 4)), 2);
                assert.equal(Number(m.read(0, 0x2001000C, 4)), 0);
                assert.equal(Number(m.read(0, 0x20010008, 4)), run.observations.length);
                for (let i = 0; i < run.observations.length; i++) {
                    const obs = run.observations[i];
                    const emuId = '0x' + Number(m.read(0, 0x20010010 + i * 8, 4)).toString(16).toUpperCase();
                    const emuVal = Number(m.read(0, 0x20010014 + i * 8, 4));
                    assert.equal(emuId, obs.id);
                    if (exactIds.has(obs.id)) {
                        assert.equal(emuVal, obs.value, `RP2350-RV ${splitName} ${run.seed} ${obs.id}`);
                        checks++;
                    } else if (tightBounds.has(obs.id)) {
                        const tol = tightBounds.get(obs.id);
                        const delta = Math.abs(emuVal - obs.value);
                        assert.ok(delta <= tol, `RP2350-RV ${splitName} ${run.seed} ${obs.id}: emu=${emuVal} hw=${obs.value} (|delta|=${delta} > ${tol})`);
                        checks++;
                    }
                }
            } finally {
                m.destroy();
            }
        }
    }
    console.log(`PASS RP2350-RV Hazard3 dual-core qualification: ${checks} assertions across 3 calibration + 3 held-out captures (192 raw observations)`);
}

async function replayStm32f103TimingQualification() {
    const fixture = JSON.parse(fs.readFileSync(path.join(root, 'tests/hardware/stm32f103c8-timing-qualification.json'), 'utf8'));
    const digest = data => crypto.createHash('sha256').update(data).digest('hex');
    const image = Buffer.from(fixture.probe.imageBase64Url, 'base64url');
    assert.equal(digest(image), fixture.probe.imageSha256, 'STM32F103 qualification probe image hash');
    const textDigest = rel => digest(fs.readFileSync(path.join(root, rel), 'utf8').split('\r\n').join('\n'));
    assert.equal(textDigest(fixture.probe.source), fixture.probe.sourceSha256, 'STM32F103 qualification probe source hash');
    assert.equal(textDigest(fixture.probe.linker), fixture.probe.linkerSha256, 'STM32F103 qualification probe linker hash');
    assert.equal(fixture.calibration.length, 3, 'Three STM32F103 calibration captures');
    assert.equal(fixture.heldOut.length, 3, 'Three independently seeded STM32F103 held-out captures');

    const { instance } = await WebAssembly.instantiate(
        fs.readFileSync(path.join(root, 'wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } }
    );
    const api = instance.exports;
    api.initialize();

    const tightBounds = new Map([
        ['0x7001', 2], ['0x7002', 2], ['0x7003', 3], ['0x7005', 5],
        ['0x7101', 2], ['0x7102', 2],
        ['0x7201', 2], ['0x7202', 2], ['0x7204', 2],
        ['0x7303', 3], ['0x7304', 5], ['0x7305', 3],
        ['0x7401', 3], ['0x7402', 8], ['0x7403', 8], ['0x7404', 8],
        ['0x7501', 2], ['0x7502', 6], ['0x7503', 6], ['0x7504', 6],
    ]);
    const conservativeBounds = new Map([
        ['0x7007', 25], ['0x7205', 35], ['0x7301', 20], ['0x7302', 25],
        ['0x7306', 28], ['0x7307', 40], ['0x7308', 20],
    ]);

    let checks = 0;
    for (const [splitName, runs] of [['calibration', fixture.calibration], ['heldOut', fixture.heldOut]]) {
        for (const run of runs) {
            const seed = Number.parseInt(run.seed, 16) >>> 0;
            const m = api.cortex_emu_create();
            try {
                api.cortex_emu_configure(m, 2, 0x08000000, 131072, 0x20000000, 20480, 64000000);
                assert.equal(api.cortex_emu_set_device(m, 4), 0);
                api.cortex_emu_load_flash(m, 0, image.readUInt32LE(0));
                api.cortex_emu_load_flash(m, 4, image.readUInt32LE(4));
                api.cortex_emu_reset(m);
                for (let i = 0; i < image.length; i++) api.cortex_emu_write8(m, 0x20000000 + i, image[i]);
                api.cortex_emu_write32(m, 0x200034E0, seed);
                api.cortex_emu_set_reg(m, 15, image.readUInt32LE(4) & ~1);
                for (let b = 0; b < 2000000; b += 256) {
                    for (let s = 0; s < 256; s++) api.cortex_emu_step(m);
                    if (api.cortex_emu_read32(m, 0x20003004) >= 2) break;
                    assert.equal(api.cortex_emu_get_fault_count(m), 0);
                }
                assert.equal(api.cortex_emu_read32(m, 0x20003000) >>> 0, 0xF103CAFE);
                assert.equal(api.cortex_emu_read32(m, 0x20003004) >>> 0, 2);
                assert.equal(api.cortex_emu_read32(m, 0x2000300C) >>> 0, 0);
                const count = api.cortex_emu_read32(m, 0x20003008) >>> 0;
                assert.equal(count, run.observations.length, `STM32F103 ${splitName} ${run.seed} count`);
                for (let i = 0; i < count; i++) {
                    const obs = run.observations[i];
                    const emuId = '0x' + (api.cortex_emu_read32(m, 0x20003010 + i * 8) >>> 0).toString(16).toUpperCase();
                    const emuVal = api.cortex_emu_read32(m, 0x20003014 + i * 8) >>> 0;
                    assert.equal(emuId, obs.id);
                    if (obs.id === '0x7602') {
                        assert.equal(emuVal, obs.value, `STM32F103 ${splitName} ${run.seed} checksum`);
                        checks++;
                    } else if (tightBounds.has(obs.id)) {
                        const tol = tightBounds.get(obs.id);
                        const delta = Math.abs(emuVal - obs.value);
                        assert.ok(delta <= tol, `STM32F103 ${splitName} ${run.seed} ${obs.id}: emu=${emuVal} hw=${obs.value} (|delta|=${delta} > ${tol})`);
                        checks++;
                    } else if (conservativeBounds.has(obs.id)) {
                        const maxOver = conservativeBounds.get(obs.id);
                        const delta = emuVal - obs.value;
                        assert.ok(delta >= 0 && delta <= maxOver, `STM32F103 ${splitName} ${run.seed} ${obs.id}: emu=${emuVal} hw=${obs.value} (delta=${delta} outside [0, ${maxOver}])`);
                        checks++;
                    }
                }
            } finally {
                api.cortex_emu_destroy(m);
            }
        }
    }
    console.log(`PASS STM32F103C8 DWT timing qualification: ${checks} assertions across 3 calibration + 3 held-out captures (204 raw observations)`);
}

async function replayFixture() {
    await replayFixtureFile('stm32c011-observations.json', 112);
    await replayFixtureFile('stm32c011-io-observations.json', 69);
    await replayFixtureFile('stm32c011-extended-observations.json', 64);
    await replayFixtureFile('stm32c011-arbitration-observations.json', 16);
    await replayFixtureFile('stm32c011-peripherals-observations.json', 82);
    console.log('PASS STM32C011 hardware total: 343 observations');
    await replayTimingCalibration();
    await replayTimingQualification();
    await replayMm32TimingQualification();
    await replayRp2350ArmTimingQualification();
    await replayRp2350RvTimingQualification();
    await replayStm32f103TimingQualification();
    await replayF103Avalanche();
}

module.exports = { buildProbe, parseReport, emulateProbe, replayFixture, replayTimingCalibration, reportAddress, reportSize };
if (require.main === module && process.argv.includes('--timing')) {
    replayTimingCalibration().catch(error => { console.error(error); process.exitCode = 1; });
} else if (require.main === module && process.argv.includes('--replay')) {
    replayFixture().catch(error => { console.error(error); process.exitCode = 1; });
} else if (require.main === module) {
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'stm32c0-probe-'));
    Promise.resolve().then(() => buildProbe(directory)).then(probe => emulateProbe(probe.image))
        .then(records => console.log(JSON.stringify({ records }, null, 2)))
        .catch(error => { console.error(error); process.exitCode = 1; })
        .finally(() => fs.rmSync(directory, { recursive: true, force: true }));
}