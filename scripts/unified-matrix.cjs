#!/usr/bin/env node
'use strict';

const fs = require('fs');
const path = require('path');
const {replaceReadmeBlock, summarize} = require('./mcu-matrix.cjs');

const ROOT = path.resolve(__dirname, '..');
const COV = path.join(ROOT, 'coverage');
const OUT = path.join(COV, 'unified-support-matrix.json');
const README = path.join(ROOT, 'README.md');

function readJson(file) {
    return JSON.parse(fs.readFileSync(path.join(COV, file), 'utf8'));
}

function buildUnifiedMatrix() {
    const cortexMcu = readJson('mcu-matrix.json');
    const cortexInsns = readJson('instructions.json');
    const riscvInsns = readJson('riscv-instructions.json');
    const xtensaInsns = readJson('xtensa-instructions.json');
    const ch32v003 = readJson('ch32v003-matrix.json');
    const ch32v307 = readJson('ch32v307-matrix.json');
    const esp32c3 = readJson('esp32c3-matrix.json');
    const esp8266 = readJson('esp8266-matrix.json');
    const esp32 = readJson('esp32-matrix.json');

    const riscvExtensionList = Object.values(riscvInsns.extensions || {});
    const riscvInstructionCount = riscvExtensionList.reduce(
        (sum, ext) => sum + (Array.isArray(ext && ext.instructions) ? ext.instructions.length : 0),
        0
    );

    return {
        schemaVersion: 1,
        generatedBy: 'scripts/unified-matrix.cjs',
        architectures: [
            {
                id: 'cortex-m',
                backend: 'src/backend_cortex_m.c',
                instructionInventory: 'coverage/instructions.json',
                instructionEntries: Array.isArray(cortexInsns.entries) ? cortexInsns.entries.length : 0,
                implementation: 'implemented',
                independentConformance: 'compiler-differential-arm-none-eabi-gcc (qemu-system-arm not provisioned locally)',
                timingCalibration: 'silicon-calibrated (stm32f103/stm32c011 recorded datasets); datasheet-estimated for other Cortex-M',
                nativeAndWasmParity: 'verified',
            },
            {
                id: 'riscv32',
                backend: 'src/backend_riscv.c',
                instructionInventory: 'coverage/riscv-instructions.json',
                instructionEntries: riscvInstructionCount,
                extensionGroups: riscvExtensionList.length,
                implementation: 'implemented',
                independentConformance: 'compiler-differential-clang-rv32-vs-x86_64-gcc (sail/spike/qemu-system-riscv32 not provisioned locally)',
                timingCalibration: 'datasheet-estimated',
                nativeAndWasmParity: 'verified',
            },
            {
                id: 'xtensa',
                backend: 'src/backend_xtensa.c',
                instructionInventory: 'coverage/xtensa-instructions.json',
                instructionGroups: Array.isArray(xtensaInsns.instructionGroups) ? xtensaInsns.instructionGroups.length : 0,
                implementation: 'implemented',
                independentConformance: 'unit-verified (xtensa-lx106-elf-gcc, xtensa-esp32-elf-gcc, qemu-system-xtensa not provisioned locally)',
                timingCalibration: 'datasheet-estimated',
                nativeAndWasmParity: 'verified',
            },
        ],
        devices: [
            ...cortexMcu.mcus.map((m) => ({
                id: m.id,
                architecture: 'cortex-m',
                core: m.core || m.coreEnum,
                inventory: 'coverage/mcu-matrix.json',
                peripheralStatus: m.status || 'implemented',
                timingCalibration: (m.id === 'stm32f103' || m.id === 'stm32c011') ? 'silicon-calibrated-recorded' : 'datasheet-estimated',
                sdkCompatibility: 'standalone-c-arm-none-eabi-gcc-verified',
            })),
            {
                id: 'rp2350-rv',
                architecture: 'riscv32',
                core: 'Hazard3 RV32IMAC + Zba/Zbb/Zbs/Zbkb/Zcb/Zcmp/Xh3bextm (dual-core)',
                inventory: 'coverage/riscv-instructions.json',
                peripheralStatus: 'implemented',
                timingCalibration: 'datasheet-estimated',
                sdkCompatibility: 'standalone-c-clang-rv32-verified (ELF+UF2)',
            },
            {
                id: ch32v003.id,
                name: ch32v003.name,
                architecture: ch32v003.architecture,
                core: 'QingKe V2A (RV32EC + Xwchc)',
                inventory: 'coverage/ch32v003-matrix.json',
                peripheralStatus: 'implemented',
                peripheralInventory: summarize(ch32v003.peripherals),
                timingCalibration: ch32v003.timingCalibration,
                siliconQualification: ch32v003.siliconQualification,
                benchQualification: ch32v003.benchQualification,
                sdkCompatibility: 'standalone-c-clang-rv32ec-xwchc-verified',
            },
            {
                id: ch32v307.mcu || 'ch32v307vct6',
                architecture: 'riscv32',
                core: ch32v307.core || 'QingKe V4F (RV32IMACF + Xwchc)',
                inventory: 'coverage/ch32v307-matrix.json',
                peripheralStatus: 'implemented-with-partial-hs-bus',
                timingCalibration: 'datasheet-estimated',
                sdkCompatibility: 'standalone-c-clang-rv32imacf-xwchc-verified',
            },
            {
                id: esp32c3.mcu || 'esp32c3',
                architecture: 'riscv32',
                core: esp32c3.core || 'ESP32-C3 (RV32IMC + Zicsr + Zifencei + PMP + INTC)',
                inventory: 'coverage/esp32c3-matrix.json',
                peripheralStatus: 'implemented-rsa-aes-sha-hmac-ds-unimplemented',
                timingCalibration: 'datasheet-estimated',
                sdkCompatibility: 'standalone-c-clang-rv32imc-verified (ELF+ESP-0xE9)',
            },
            {
                id: esp8266.mcu || 'esp8266',
                architecture: 'xtensa',
                core: esp8266.core,
                inventory: 'coverage/esp8266-matrix.json',
                peripheralStatus: 'implemented-with-virtual-wifi-no-rf',
                timingCalibration: 'datasheet-estimated',
                sdkCompatibility: 'blocked-external-xtensa-lx106-elf-gcc-unavailable',
            },
            {
                id: esp32.mcu || 'esp32',
                architecture: 'xtensa',
                core: esp32.core,
                inventory: 'coverage/esp32-matrix.json',
                peripheralStatus: 'implemented-rsa-aes-sha-ledc-mcpwm-rmt-pcnt-i2c-virtual-wifi',
                timingCalibration: 'datasheet-estimated',
                sdkCompatibility: 'blocked-external-xtensa-esp32-elf-gcc-unavailable',
            },
        ],
        externalBlockers: [
            'qemu-system-arm, qemu-system-riscv32, qemu-system-xtensa, spike, and sail_riscv_sim are not installed in this environment',
            'xtensa-lx106-elf-gcc and xtensa-esp32-elf-gcc toolchains are not installed in this environment',
            'Upstream vendor SDK repositories (STM32Cube, Pico SDK, WCH EVT, ch32fun, ESP-IDF, ESP8266 RTOS SDK, FreeRTOS, Zephyr) are not checked out locally',
            'CH32V003 has a recorded silicon comparison. Broader RISC-V and Xtensa silicon timing calibration remains open.',
        ],
    };
}

function updateReadmeMatrix(readme, matrix) {
    const lines = [
        '[Unified support matrix](coverage/unified-support-matrix.json) · ' +
            `${matrix.architectures.length} architectures and ${matrix.devices.length} device profiles`,
        '',
        'Peripheral counts track inventory entries marked `implemented` or `verified`. Silicon agreement and timing refer to the recorded bench cases.',
        '',
        '| Target | Core | Peripheral blocks | Offline tests | Silicon agreement | Timing evidence |',
        '| --- | --- | ---: | --- | --- | --- |',
    ];
    for (const device of matrix.devices.filter(device => device.benchQualification)) {
        const {ready, total} = device.peripheralInventory;
        const bench = device.benchQualification;
        lines.push(`| [${device.name}](${device.inventory}) | ${device.core} | ${ready}/${total} | ` +
            `[Suite](${bench.offlineSuite}) | ${bench.siliconAgreement}. [Report](${bench.report}) | ${bench.timingEvidence} |`);
    }
    lines.push('', 'Regenerate with `node scripts/unified-matrix.cjs --generate`.');
    return replaceReadmeBlock(readme, '<!-- unified-support:start -->', '<!-- unified-support:end -->', lines.join('\n'));
}

if (require.main === module) {
    const matrix = buildUnifiedMatrix();
    const serialized = JSON.stringify(matrix, null, 2) + '\n';
    const readme = fs.readFileSync(README, 'utf8');
    const next = updateReadmeMatrix(readme, matrix);
    if (process.argv.includes('--check')) {
        if (!fs.existsSync(OUT) || fs.readFileSync(OUT, 'utf8').replaceAll('\r\n', '\n') !== serialized || next !== readme) {
            console.error('Unified matrix or README is out of date. Run node scripts/unified-matrix.cjs --generate.');
            process.exit(1);
        }
        console.log(`OK unified-support-matrix.json and README (${matrix.architectures.length} architectures, ${matrix.devices.length} devices)`);
    } else {
        fs.writeFileSync(OUT, serialized, 'utf8');
        if (next !== readme) fs.writeFileSync(README, next, 'utf8');
        console.log(`Generated ${path.relative(ROOT, OUT)} and README (${matrix.architectures.length} architectures, ${matrix.devices.length} devices)`);
    }
}

module.exports = {buildUnifiedMatrix, updateReadmeMatrix};
