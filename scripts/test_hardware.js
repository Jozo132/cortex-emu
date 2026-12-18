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

async function replayFixture() {
    await replayFixtureFile('stm32c011-observations.json', 112);
    await replayFixtureFile('stm32c011-io-observations.json', 69);
    await replayFixtureFile('stm32c011-extended-observations.json', 64);
    await replayFixtureFile('stm32c011-arbitration-observations.json', 16);
    await replayFixtureFile('stm32c011-peripherals-observations.json', 82);
    console.log('PASS STM32C011 hardware total: 343 observations');
    await replayTimingCalibration();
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