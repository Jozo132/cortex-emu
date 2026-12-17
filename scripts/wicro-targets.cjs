'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { createHash } = require('node:crypto');
const { pathToFileURL } = require('node:url');

const supportedCores = new Set(['cortex-m0', 'cortex-m0plus', 'cortex-m3', 'cortex-m4', 'cortex-m7', 'cortex-m33', 'cortex-m55', 'cortex-m85', 'hazard3', 'qingke-v2a', 'qingke-v2', 'qingke-v4f', 'qingke-v4', 'esp32-c3', 'esp32c3', 'lx106', 'lx6', 'xtensa-lx106', 'xtensa-lx6', 'esp8266', 'esp32']);
const compilerTargets = { 'cortex-m0': 'armv6m', 'cortex-m0plus': 'armv6m', 'cortex-m3': 'armv7-m',
    'cortex-m4': 'armv7e-m', 'cortex-m7': 'armv7e-m', 'cortex-m33': 'armv8m-mainline',
    'cortex-m55': 'armv8m-mainline', 'cortex-m85': 'armv8m-mainline', 'hazard3': 'riscv32',
    'qingke-v2a': 'riscv32', 'qingke-v2': 'riscv32', 'qingke-v4f': 'riscv32', 'qingke-v4': 'riscv32',
    'esp32-c3': 'riscv32', 'esp32c3': 'riscv32' };
const coreIds = { 'cortex-m0': 0, 'cortex-m0plus': 1, 'cortex-m3': 2, 'cortex-m4': 3, 'cortex-m33': 4, 'cortex-m7': 5, 'cortex-m55': 6, 'cortex-m85': 7 };
const workload = `
typedef unsigned int word;
_Static_assert(sizeof(word) == 4, "word must be 32-bit");
void Reset_Handler(void) {
    volatile word *mailbox = (volatile word *)0x20000000;
    word input = mailbox[0];
    mailbox[1] = ((input ^ 0x13579bdfu) * 33u) + 0x2468ace0u;
    mailbox[2] = 0x50415353u;
    for (;;) {}
}
__attribute__((section(".vectors"), used)) const word vectors[] = { 0x20004000u, (word)Reset_Handler };
`;
const linkerScript = `ENTRY(Reset_Handler)
SECTIONS { .vectors 0x08000000 : { KEEP(*(.vectors)) } .text : { *(.text*) *(.rodata*) } .ARM.exidx : { *(.ARM.exidx*) } }
`;

function describeBoard(manifest) {
    if (manifest.kind !== 'board') return null;
    const metadata = manifest.metadata || {};
    const cpu = metadata.cpu || null;
    const cortexM = typeof cpu === 'string' && /^cortex-m\d/i.test(cpu);
    const riscv = typeof cpu === 'string' && /^(hazard3|qingke-v\d|rv32)/i.test(cpu) || /^riscv32/i.test(metadata.architecture || '');
    const xtensa = typeof cpu === 'string' && /^(lx106|lx6|lx7|xtensa|esp8266|esp32$)/i.test(cpu) || /^xtensa/i.test(metadata.architecture || '');
    const armTarget = /^armv[678]/i.test(metadata.architecture || '');
    return {
        board: manifest.name,
        mcu: metadata.mcu || null,
        architecture: metadata.architecture || null,
        cpu,
        compilerTarget: metadata.build?.target || null,
        compilerCpu: metadata.build?.targetOptions?.mcpu || null,
        fpu: metadata.fpu || null,
        classification: cortexM ? 'cortex-m' : riscv ? 'riscv32' : xtensa ? 'xtensa' : armTarget ? 'arm-core-unknown' : 'non-cortex-m-or-unknown',
        genericCpu: (cortexM || riscv || xtensa) && supportedCores.has(cpu) ? 'available-partial' : 'unsupported-or-unknown',
        build: 'not-run',
        execution: 'not-run',
        devicePeripherals: 'not-assessed',
        siliconAgreement: 'not-tested',
        timingCalibration: 'not-assessed'
    };
}

function readBoards(registry) {
    return fs.readdirSync(registry, { withFileTypes: true })
        .filter((entry) => entry.isDirectory())
        .map((entry) => JSON.parse(fs.readFileSync(path.join(registry, entry.name, 'package.json'), 'utf8')))
        .map(describeBoard)
        .filter(Boolean)
        .sort((left, right) => left.board.localeCompare(right.board));
}

function describeCatalogueCore(vendor, name, family, core) {
    const cpu = core.type_full || null;
    const isCortexM = cpu && /^cortex-m\d/i.test(cpu);
    const isRiscv = cpu && /^(hazard3|qingke-v\d|rv32)/i.test(cpu);
    const isXtensa = cpu && /^(lx106|lx6|lx7|xtensa|esp8266|esp32$)/i.test(cpu);
    return {
        vendor, device: name, family, coreName: core.name || null, cpu,
        classification: isCortexM ? 'cortex-m' : isRiscv ? 'riscv32' : isXtensa ? 'xtensa' : 'unknown-or-non-cortex-m',
        genericCpu: supportedCores.has(cpu) ? 'available-partial' : 'unsupported-or-unknown',
        build: 'not-run', execution: 'not-run', devicePeripherals: 'not-assessed',
        siliconAgreement: 'not-tested', timingCalibration: 'not-assessed'
    };
}

function readCatalogue(root) {
    const read = (file) => JSON.parse(fs.readFileSync(file, 'utf8'));
    const index = read(path.join(root, 'index.json'));
    const cores = [];
    for (const [vendor, info] of Object.entries(index.vendors)) {
        const catalogue = read(path.join(root, info.index));
        for (const [name, entry] of Object.entries(catalogue.devices)) {
            const document = read(path.join(root, vendor, entry.file));
            if (!document.cores?.length) cores.push(describeCatalogueCore(vendor, name, entry.family, {}));
            for (const core of document.cores || []) cores.push(describeCatalogueCore(vendor, name, entry.family, core));
        }
    }
    return cores;
}

function revision(directory) {
    const result = spawnSync('git', ['-C', directory, 'rev-parse', 'HEAD'], { encoding: 'utf8' });
    if (result.status !== 0) return { commit: null, dirty: null };
    const status = spawnSync('git', ['-C', directory, 'status', '--porcelain', '--untracked-files=normal'], { encoding: 'utf8' });
    return { commit: result.stdout.trim(), dirty: status.status === 0 ? status.stdout.length > 0 : null };
}

async function buildWorkloads(wicro, records) {
    const { LlvmWasmToolchain } = await import(pathToFileURL(path.join(wicro, 'packages/runtime/src/index.js')).href);
    const llvmPath = process.env.WICRO_LLVM || path.join(wicro, 'toolchain/llvm-wasm/cache/llvm.wasm');
    const toolchain = new LlvmWasmToolchain({ llvmPath });
    const wasm = fs.readFileSync(path.join(__dirname, '../wasm/dist/cortex_emu.wasm'));
    const { instance } = await WebAssembly.instantiate(wasm, { env: { cortex_emu_custom_v1: () => 0 } });
    const emu = instance.exports;
    const results = {};
    for (const cpu of new Set(records.map((record) => record.cpu).filter((value) => compilerTargets[value]))) {
        const target = compilerTargets[cpu];
        const result = results[cpu] = { target, build: 'failed', execution: 'not-run' };
        try {
            const compiled = await toolchain.compileSource(workload, target, { mcpu: cpu },
                { compilerFlags: ['-ffreestanding', '-fno-builtin', '-Os', '-mfloat-abi=soft'] });
            const linked = await toolchain.linkElf({ objects: [compiled.object], target, targetOptions: { mcpu: cpu },
                linkerScripts: { 'generic.ld': linkerScript }, entry: 'Reset_Handler', emitBinary: false });
            result.build = 'passed';
            if (!(cpu in coreIds)) {
                result.execution = 'unsupported-core';
                continue;
            }
            emu.initialize();
            const handle = emu.cortex_emu_create();
            if (!handle || emu.cortex_emu_configure_memory(handle, coreIds[cpu], 0x08000000, 65536, 0x20000000, 16384, 0) !== 0) throw new Error('Emulator configuration failed');
            const imageAddress = emu.cortex_emu_image_scratch(linked.elf.length);
            if (!imageAddress) throw new Error('ELF allocation failed');
            new Uint8Array(emu.memory.buffer, imageAddress, linked.elf.length).set(linked.elf);
            if (emu.cortex_emu_load_elf_flash(handle, imageAddress, linked.elf.length) !== 0) throw new Error('ELF load failed');
            emu.cortex_emu_reset(handle);
            const initialStack = emu.cortex_emu_get_reg(handle, 13) >>> 0;
            const initialPc = emu.cortex_emu_get_reg(handle, 15) >>> 0;
            emu.cortex_emu_write32(handle, 0x20000000, 0x12345678);
            const cycles = emu.cortex_emu_run(handle, 1000);
            const expected = (Math.imul((0x12345678 ^ 0x13579bdf), 33) + 0x2468ace0) >>> 0;
            const actual = emu.cortex_emu_read32(handle, 0x20000004) >>> 0;
            const done = emu.cortex_emu_read32(handle, 0x20000008) >>> 0;
            const faults = emu.cortex_emu_get_fault_count(handle);
            emu.cortex_emu_destroy(handle);
            if (actual !== expected || done !== 0x50415353 || faults !== 0) throw new Error(`Workload mismatch: result=${actual}, done=${done}, faults=${faults}, sp=${initialStack.toString(16)}, pc=${initialPc.toString(16)}, cycles=${cycles}`);
            result.execution = 'passed';
        } catch (error) {
            result.error = error.message;
            if (result.build === 'passed') result.execution = 'failed';
        }
    }
    for (const record of records) {
        const result = results[record.cpu];
        if (!result) continue;
        if (record.compilerTarget && (record.compilerTarget !== result.target || record.compilerCpu !== record.cpu)) {
            record.build = 'compiler-metadata-mismatch';
            continue;
        }
        record.build = `generic-core-${result.build}`;
        record.execution = `generic-core-${result.execution}`;
    }
    return results;
}

if (require.main === module) {
    (async () => {
        const wicro = process.env.WICRO_DIR || path.resolve(__dirname, '../../../../wicro');
        const catalogue = process.env.MCU_CATALOGUE || path.resolve(__dirname, '../../mcu_data_generated/data');
        const boards = readBoards(path.join(wicro, 'registry'));
        const catalogueAvailable = fs.existsSync(path.join(catalogue, 'index.json'));
        const devices = catalogueAvailable ? readCatalogue(catalogue) : [];
        const build = process.argv.includes('--build');
        const workloads = build ? await buildWorkloads(wicro, [...boards, ...devices]) : {};
        const llvmPath = process.env.WICRO_LLVM || path.join(wicro, 'toolchain/llvm-wasm/cache/llvm.wasm');
        const provenance = { wicro: revision(wicro), catalogue: catalogueAvailable ? revision(catalogue) : null,
            compilerSha256: build ? createHash('sha256').update(fs.readFileSync(llvmPath)).digest('hex') : null,
            workloadSha256: createHash('sha256').update(workload).update(linkerScript).digest('hex') };
        console.log(JSON.stringify({ registry: 'wicro/registry', catalogue: catalogueAvailable ? 'available' : 'unavailable',
            provenance, workloads, boards, devices }, null, 2));
        if (Object.values(workloads).some((result) => result.build === 'failed' || result.execution === 'failed')) process.exitCode = 1;
    })().catch((error) => { console.error(error.message); process.exitCode = 1; });
}

module.exports = { buildWorkloads, describeBoard, describeCatalogueCore, readBoards, readCatalogue };