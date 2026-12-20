'use strict';

const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..');
const MATRIX_PATH = path.join(ROOT, 'coverage', 'mcu-matrix.json');
const HEADER_PATH = path.join(ROOT, 'src', 'mcu_support_matrix.h');

const VALID_STATUSES = new Set(['unimplemented', 'partial', 'implemented', 'verified']);
const STATUS_ENUM = {
    unimplemented: 'CORTEX_EMU_SUPPORT_UNIMPLEMENTED',
    partial: 'CORTEX_EMU_SUPPORT_PARTIAL',
    implemented: 'CORTEX_EMU_SUPPORT_IMPLEMENTED',
    verified: 'CORTEX_EMU_SUPPORT_VERIFIED',
};

const VALID_DEVICES = new Set([
    'CORTEX_EMU_DEVICE_STM32C0',
    'CORTEX_EMU_DEVICE_STM32F103',
    'CORTEX_EMU_DEVICE_STM32F401',
    'CORTEX_EMU_DEVICE_MM32F0010',
    'CORTEX_EMU_DEVICE_RP2350',
    'CORTEX_EMU_DEVICE_STM32H743',
    'CORTEX_EMU_DEVICE_STM32H723',
    'CORTEX_EMU_DEVICE_STM32G431',
    'CORTEX_EMU_DEVICE_STM32WB55',
    'CORTEX_EMU_DEVICE_AIR105',
    'CORTEX_EMU_DEVICE_STM32N657',
    'CORTEX_EMU_DEVICE_RA8M1',
]);

const VALID_CORES = new Set([
    'CORTEX_EMU_CORE_M0',
    'CORTEX_EMU_CORE_M0PLUS',
    'CORTEX_EMU_CORE_M3',
    'CORTEX_EMU_CORE_M4',
    'CORTEX_EMU_CORE_M33',
    'CORTEX_EMU_CORE_M7',
    'CORTEX_EMU_CORE_M55',
    'CORTEX_EMU_CORE_M85',
]);

const assert = (cond, msg) => {
    if (!cond) throw new Error(msg);
};

function parseHex32(value, label) {
    assert(typeof value === 'string' && /^0x[0-9a-fA-F]+$/.test(value), `Invalid hex literal for ${label}: ${value}`);
    const parsed = Number.parseInt(value, 16);
    assert(Number.isSafeInteger(parsed) && parsed >= 0 && parsed <= 0xffffffff, `Out-of-range uint32 for ${label}: ${value}`);
    return parsed >>> 0;
}

function validate(data) {
    assert(data && data.schemaVersion === 1, 'Invalid MCU matrix schemaVersion');
    assert(Array.isArray(data.mcus) && data.mcus.length === VALID_DEVICES.size, 'MCU matrix must cover every distinct MCU device');

    const ids = new Set();
    const devices = new Set();
    for (const mcu of data.mcus) {
        assert(typeof mcu.id === 'string' && /^[a-z0-9_]+$/.test(mcu.id), `Invalid MCU id: ${mcu.id}`);
        assert(!ids.has(mcu.id), `Duplicate MCU id: ${mcu.id}`);
        ids.add(mcu.id);

        assert(VALID_DEVICES.has(mcu.deviceEnum), `Unknown deviceEnum for ${mcu.id}: ${mcu.deviceEnum}`);
        assert(!devices.has(mcu.deviceEnum), `Duplicate deviceEnum: ${mcu.deviceEnum}`);
        devices.add(mcu.deviceEnum);

        assert(VALID_CORES.has(mcu.coreEnum), `Unknown coreEnum for ${mcu.id}: ${mcu.coreEnum}`);
        assert(typeof mcu.name === 'string' && mcu.name.length > 0, `Missing name for ${mcu.id}`);

        const mem = mcu.memory;
        assert(mem && typeof mem === 'object', `Missing memory geometry for ${mcu.id}`);
        parseHex32(mem.flashBase, `${mcu.id}.memory.flashBase`);
        parseHex32(mem.sramBase, `${mcu.id}.memory.sramBase`);
        assert(Number.isInteger(mem.flashSize) && mem.flashSize > 0, `Invalid flashSize for ${mcu.id}`);
        assert(Number.isInteger(mem.sramSize) && mem.sramSize > 0, `Invalid sramSize for ${mcu.id}`);
        assert(Number.isInteger(mem.resetClockHz) && mem.resetClockHz > 0, `Invalid resetClockHz for ${mcu.id}`);
        assert(Number.isInteger(mem.maxClockHz) && mem.maxClockHz >= mem.resetClockHz, `Invalid maxClockHz for ${mcu.id}`);
        assert(Number.isInteger(mem.irqCount) && mem.irqCount > 0, `Invalid irqCount for ${mcu.id}`);

        assert(Array.isArray(mcu.datasheets) && mcu.datasheets.length > 0, `Missing datasheets for ${mcu.id}`);
        for (const ds of mcu.datasheets) {
            assert(['datasheet', 'reference_manual'].includes(ds.type), `Invalid datasheet type for ${mcu.id}`);
            assert(typeof ds.filename === 'string' && ds.filename.startsWith('datasheets/') && ds.filename.endsWith('.pdf'),
                `Datasheet filename must be gitignored under datasheets/*.pdf: ${ds.filename}`);
            assert(typeof ds.documentId === 'string' && ds.documentId.length > 0, `Missing documentId for ${mcu.id}`);
        }

        assert(Array.isArray(mcu.cpuFeatures) && mcu.cpuFeatures.length > 0, `Missing cpuFeatures for ${mcu.id}`);
        const featureIds = new Set();
        for (const feat of mcu.cpuFeatures) {
            assert(typeof feat.id === 'string' && feat.id.length > 0 && !featureIds.has(feat.id),
                `Invalid or duplicate cpuFeature ${feat?.id} for ${mcu.id}`);
            featureIds.add(feat.id);
            assert(VALID_STATUSES.has(feat.status), `Invalid cpuFeature status for ${mcu.id}.${feat.id}`);
        }

        assert(Array.isArray(mcu.peripherals) && mcu.peripherals.length > 0, `Missing peripherals for ${mcu.id}`);
        const periphIds = new Set();
        for (const periph of mcu.peripherals) {
            assert(typeof periph.id === 'string' && periph.id.length > 0 && !periphIds.has(periph.id),
                `Invalid or duplicate peripheral ${periph?.id} for ${mcu.id}`);
            periphIds.add(periph.id);
            parseHex32(periph.base, `${mcu.id}.${periph.id}.base`);
            parseHex32(periph.size, `${mcu.id}.${periph.id}.size`);
            assert(Array.isArray(periph.irqs) && periph.irqs.every(n => Number.isInteger(n) && n >= 0),
                `Invalid irqs for ${mcu.id}.${periph.id}`);
            assert(VALID_STATUSES.has(periph.status), `Invalid peripheral status for ${mcu.id}.${periph.id}`);
        }

        assert(Array.isArray(mcu.alternateFunctions) && mcu.alternateFunctions.length > 0, `Missing alternateFunctions for ${mcu.id}`);
        const afKeys = new Set();
        for (const af of mcu.alternateFunctions) {
            const key = `${af.pin}:${af.af}:${af.peripheral}:${af.signal}`;
            assert(typeof af.pin === 'string' && typeof af.af === 'string' &&
                typeof af.peripheral === 'string' && typeof af.signal === 'string',
                `Invalid AF entry for ${mcu.id}`);
            assert(!afKeys.has(key), `Duplicate AF entry ${key} for ${mcu.id}`);
            afKeys.add(key);
            assert(VALID_STATUSES.has(af.status), `Invalid AF status for ${mcu.id} ${key}`);
        }
    }
}

function summarize(items) {
    const counts = { total: items.length, verified: 0, implemented: 0, partial: 0, unimplemented: 0 };
    for (const item of items) counts[item.status]++;
    counts.ready = counts.verified + counts.implemented;
    return counts;
}

function generateHeader(data) {
    validate(data);
    const lines = [
        '/* Generated from coverage/mcu-matrix.json by scripts/mcu-matrix.cjs --generate. Do not edit by hand. */',
        '/* clang-format off */',
        '#ifndef CORTEX_EMU_MCU_SUPPORT_MATRIX_H',
        '#define CORTEX_EMU_MCU_SUPPORT_MATRIX_H',
        '',
        '#include "cortex_emu.h"',
        '#include <stdint.h>',
        '',
        'enum {',
        '    CORTEX_EMU_SUPPORT_UNIMPLEMENTED = 0u,',
        '    CORTEX_EMU_SUPPORT_PARTIAL = 1u,',
        '    CORTEX_EMU_SUPPORT_IMPLEMENTED = 2u,',
        '    CORTEX_EMU_SUPPORT_VERIFIED = 3u,',
        '};',
        '',
        'typedef struct {',
        '    const char *name;',
        '    uint32_t base;',
        '    uint32_t size;',
        '    uint8_t status;',
        '} cortex_emu_periph_cap_t;',
        '',
        'typedef struct {',
        '    const char *pin;',
        '    const char *af;',
        '    const char *peripheral;',
        '    const char *signal;',
        '    uint8_t status;',
        '} cortex_emu_af_cap_t;',
        '',
        'typedef struct {',
        '    const char *id;',
        '    const char *name;',
        '    uint32_t device_type;',
        '    uint32_t core_type;',
        '    uint32_t flash_base;',
        '    uint32_t flash_size;',
        '    uint32_t sram_base;',
        '    uint32_t sram_size;',
        '    uint32_t reset_clock_hz;',
        '    uint32_t max_clock_hz;',
        '    uint32_t irq_count;',
        '    uint32_t feature_total;',
        '    uint32_t feature_ready;',
        '    const cortex_emu_periph_cap_t *peripherals;',
        '    uint32_t peripheral_count;',
        '    uint32_t peripheral_ready;',
        '    const cortex_emu_af_cap_t *afs;',
        '    uint32_t af_count;',
        '    uint32_t af_ready;',
        '} cortex_emu_mcu_support_t;',
        '',
    ];

    for (const mcu of data.mcus) {
        const tag = mcu.id.toUpperCase();
        lines.push(`#define CORTEX_EMU_MCU_${tag}_FLASH_SIZE ${mcu.memory.flashSize}u`);
        lines.push(`#define CORTEX_EMU_MCU_${tag}_SRAM_SIZE ${mcu.memory.sramSize}u`);
        lines.push(`#define CORTEX_EMU_MCU_${tag}_IRQ_COUNT ${mcu.memory.irqCount}u`);
    }
    lines.push(`#define CORTEX_EMU_MCU_MATRIX_COUNT ${data.mcus.length}u`);
    lines.push('');
    lines.push('#ifdef CORTEX_EMU_MCU_MATRIX_IMPLEMENTATION');
    lines.push('');

    for (const mcu of data.mcus) {
        lines.push(`static const cortex_emu_periph_cap_t cortex_emu_${mcu.id}_peripherals[] = {`);
        for (const p of mcu.peripherals) {
            lines.push(`    {"${p.id}", ${p.base}u, ${p.size}u, ${STATUS_ENUM[p.status]}},`);
        }
        lines.push('};');
        lines.push('');
        lines.push(`static const cortex_emu_af_cap_t cortex_emu_${mcu.id}_afs[] = {`);
        for (const af of mcu.alternateFunctions) {
            lines.push(`    {"${af.pin}", "${af.af}", "${af.peripheral}", "${af.signal}", ${STATUS_ENUM[af.status]}},`);
        }
        lines.push('};');
        lines.push('');
    }

    lines.push('static const cortex_emu_mcu_support_t cortex_emu_mcu_matrix[] = {');
    for (const mcu of data.mcus) {
        const fc = summarize(mcu.cpuFeatures);
        const pc = summarize(mcu.peripherals);
        const ac = summarize(mcu.alternateFunctions);
        lines.push('    {');
        lines.push(`        "${mcu.id}",`);
        lines.push(`        "${mcu.name}",`);
        lines.push(`        ${mcu.deviceEnum},`);
        lines.push(`        ${mcu.coreEnum},`);
        lines.push(`        ${mcu.memory.flashBase}u,`);
        lines.push(`        ${mcu.memory.flashSize}u,`);
        lines.push(`        ${mcu.memory.sramBase}u,`);
        lines.push(`        ${mcu.memory.sramSize}u,`);
        lines.push(`        ${mcu.memory.resetClockHz}u,`);
        lines.push(`        ${mcu.memory.maxClockHz}u,`);
        lines.push(`        ${mcu.memory.irqCount}u,`);
        lines.push(`        ${fc.total}u,`);
        lines.push(`        ${fc.ready}u,`);
        lines.push(`        cortex_emu_${mcu.id}_peripherals,`);
        lines.push(`        ${pc.total}u,`);
        lines.push(`        ${pc.ready}u,`);
        lines.push(`        cortex_emu_${mcu.id}_afs,`);
        lines.push(`        ${ac.total}u,`);
        lines.push(`        ${ac.ready}u,`);
        lines.push('    },');
    }
    lines.push('};');
    lines.push('');
    lines.push('#endif');
    lines.push('');
    lines.push('#endif');
    lines.push('/* clang-format on */');
    lines.push('');
    return lines.join('\n');
}

function formatReport(data) {
    const out = [
        '# MCU Feature, Peripheral, and Alternate-Function Support Matrix',
        '',
        '| MCU | Core | Flash / SRAM | CPU Features (ready/total) | Peripherals (ready/total) | AF Routes (ready/total) | Local Datasheets |',
        '| --- | --- | --- | ---: | ---: | ---: | ---: |',
    ];
    for (const mcu of data.mcus) {
        const fc = summarize(mcu.cpuFeatures);
        const pc = summarize(mcu.peripherals);
        const ac = summarize(mcu.alternateFunctions);
        const presentDs = mcu.datasheets.filter(ds => fs.existsSync(path.join(ROOT, ds.filename))).length;
        const flashKb = `${Math.round(mcu.memory.flashSize / 1024)}K`;
        const sramKb = `${Math.round(mcu.memory.sramSize / 1024)}K`;
        out.push(
            `| ${mcu.name} | ${mcu.architecture} | ${flashKb} / ${sramKb} | ${fc.ready}/${fc.total} (${fc.partial} partial) | ` +
            `${pc.ready}/${pc.total} (${pc.partial} partial) | ${ac.ready}/${ac.total} (${ac.partial} partial) | ` +
            `${presentDs}/${mcu.datasheets.length} |`
        );
    }
    return out.join('\n') + '\n';
}

const README_PATH = path.join(ROOT, 'README.md');
const readmeStart = '<!-- mcu-support:start -->';
const readmeEnd = '<!-- mcu-support:end -->';

function renderReadmeMatrix(data) {
    const lines = [
        '**' + data.mcus.length + ' Cortex-M profiles** · [MCU inventory](coverage/mcu-matrix.json)',
        '',
        'Each fraction counts entries marked `implemented` or `verified` out of the entries listed in the inventory. Peripheral gaps count entries marked `partial` or `unimplemented`. Silicon evidence is described in the calibration notes below.',
        '',
        '| Target | Core | CPU features | Peripherals | AF routes | Peripheral gaps |',
        '| --- | --- | ---: | ---: | ---: | ---: |',
    ];
    for (const mcu of data.mcus) {
        const name = mcu.name.replaceAll('|', '&#124;');
        const core = mcu.coreEnum.slice('CORTEX_EMU_CORE_'.length).replace('PLUS', '+');
        const groups = [mcu.cpuFeatures, mcu.peripherals, mcu.alternateFunctions].map(summarize);
        const ratios = groups.map(({ready, total}) => `${ready}/${total}`);
        const peripherals = groups[1];
        lines.push(`| ${name} | ${core} | ${ratios.join(' | ')} | ${peripherals.total - peripherals.ready} |`);
    }
    lines.push('', 'Regenerate with `node scripts/mcu-matrix.cjs --generate`.');
    return lines.join('\n');
}

function replaceReadmeBlock(readme, readmeStart, readmeEnd, body) {
    const start = readme.indexOf(readmeStart);
    const end = readme.indexOf(readmeEnd);
    assert(start >= 0 && end > start && start === readme.lastIndexOf(readmeStart) &&
        end === readme.lastIndexOf(readmeEnd), 'Expected one ordered support marker pair');
    const block = '\n\n' + body + '\n\n';
    const newline = readme.includes('\r\n') ? '\r\n' : '\n';
    return readme.slice(0, start + readmeStart.length) + block.replaceAll('\n', newline) + readme.slice(end);
}

function updateReadmeMatrix(readme, data) {
    return replaceReadmeBlock(readme, readmeStart, readmeEnd, renderReadmeMatrix(data));
}

if (require.main === module) {
    const data = JSON.parse(fs.readFileSync(MATRIX_PATH, 'utf8'));
    validate(data);
    const expectedHeader = generateHeader(data);
    if (process.argv.includes('--generate')) {
        const readme = fs.readFileSync(README_PATH, 'utf8');
        const updated = updateReadmeMatrix(readme, data);
        fs.writeFileSync(HEADER_PATH, expectedHeader, 'utf8');
        if (updated !== readme) fs.writeFileSync(README_PATH, updated, 'utf8');
        console.log(`Generated ${path.relative(ROOT, HEADER_PATH)} (${data.mcus.length} MCUs).`);
    } else if (process.argv.includes('--check')) {
        assert(fs.existsSync(HEADER_PATH), `Missing generated header ${path.relative(ROOT, HEADER_PATH)}; run node scripts/mcu-matrix.cjs --generate`);
        const actualHeader = fs.readFileSync(HEADER_PATH, 'utf8').replace(/\r\n/g, '\n');
        assert(actualHeader === expectedHeader, `Generated header ${path.relative(ROOT, HEADER_PATH)} is out of date; run node scripts/mcu-matrix.cjs --generate`);
        const readme = fs.readFileSync(README_PATH, 'utf8');
        assert(readme === updateReadmeMatrix(readme, data),
            'Generated README matrix is out of date. Run node scripts/mcu-matrix.cjs --generate.');
    } else {
        process.stdout.write(formatReport(data));
    }
}

module.exports = { validate, generateHeader, summarize, formatReport, replaceReadmeBlock, updateReadmeMatrix };
