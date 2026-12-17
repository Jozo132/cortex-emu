// @ts-check
'use strict';

const fs = require('fs');
const os = require('os');
const path = require('path');
const assert = require('assert');
const { execFileSync, spawnSync } = require('child_process');
const { pathToFileURL } = require('url');
const test = require('node:test');

const ROOT = path.resolve(__dirname, '..');
const WASM_PATH = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');

function hasTool(name) {
    const res = spawnSync(os.platform() === 'win32' ? 'where' : 'which', [name], { stdio: 'pipe' });
    return res.status === 0;
}

const EXTERNAL_REFS = ['qemu-system-arm', 'qemu-system-riscv32', 'qemu-system-xtensa', 'spike', 'xtensa-lx106-elf-gcc', 'xtensa-esp32-elf-gcc'];

test('Milestone 6.4: external reference tool availability probe fails explicitly when --require-external is requested', () => {
    const status = Object.fromEntries(EXTERNAL_REFS.map((t) => [t, hasTool(t)]));
    const missing = Object.entries(status).filter(([, ok]) => !ok).map(([k]) => k);
    if (process.env.REQUIRE_EXTERNAL_REFS === '1' && missing.length > 0) {
        assert.fail(`Required external reference tools missing: ${missing.join(', ')}`);
    }
    assert.strictEqual(typeof status['qemu-system-arm'], 'boolean');
});

test('Milestone 6.4: real arm-none-eabi-gcc Cortex-M firmware matches native x86_64 GCC ground truth', async () => {
    assert.ok(hasTool('arm-none-eabi-gcc'), 'arm-none-eabi-gcc is required for Cortex-M conformance');
    assert.ok(hasTool('gcc'), 'native gcc is required for ground-truth differential comparison');

    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-m6-'));
    try {
        // Shared C workload: CRC32 + integer DSP multiply-accumulate + bit manipulation
        const commonC = `
#include <stdint.h>
uint32_t workload(uint32_t seed) {
    uint32_t crc = 0xFFFFFFFFu ^ seed;
    int32_t acc = 0;
    for (uint32_t i = 0; i < 64u; ++i) {
        uint32_t x = (seed + i * 2654435761u) ^ (i << 7);
        crc ^= (x & 0xFFu);
        for (int b = 0; b < 8; ++b) crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        acc += (int16_t)(x & 0xFFFFu) * (int16_t)((x >> 16) & 0xFFFFu);
    }
    return crc ^ (uint32_t)acc;
}
`;
        const hostSrc = path.join(tmp, 'host.c');
        const hostExe = path.join(tmp, os.platform() === 'win32' ? 'host.exe' : 'host');
        fs.writeFileSync(hostSrc, commonC + '\n#include <stdio.h>\nint main(void){ printf("%u\\n", workload(0x12345678u)); return 0; }\n');
        execFileSync('gcc', ['-O2', hostSrc, '-o', hostExe]);
        const expected = BigInt(execFileSync(hostExe, { encoding: 'utf8' }).trim());

        const armSrc = path.join(tmp, 'arm.c');
        const armLd = path.join(tmp, 'arm.ld');
        const armElf = path.join(tmp, 'arm.elf');
        fs.writeFileSync(armSrc, commonC + `
void Reset_Handler(void) {
    volatile uint32_t *out = (volatile uint32_t *)0x20000000u;
    out[0] = workload(0x12345678u);
    out[1] = 0xCAFEBABEu;
    for (;;) {}
}
__attribute__((section(".vectors"), used)) const uint32_t vectors[2] = { 0x20001000u, (uint32_t)Reset_Handler };
`);
        fs.writeFileSync(armLd, `ENTRY(Reset_Handler)
SECTIONS { .vectors 0x08000000 : { KEEP(*(.vectors)) } .text : { *(.text*) *(.rodata*) } }`);
        execFileSync('arm-none-eabi-gcc', ['-mcpu=cortex-m4', '-mthumb', '-O2', '-nostdlib', '-ffreestanding', '-T', armLd, armSrc, '-o', armElf]);

        const { EmuMachine } = await import(pathToFileURL(path.join(ROOT, 'wasm', 'emu_machine.mjs')).href);
        const { instance } = await WebAssembly.instantiate(fs.readFileSync(WASM_PATH), { env: { cortex_emu_custom_v1: () => 0 } });
        const ex = instance.exports;
        ex.initialize();
        const m = new EmuMachine(ex, 72000000);
        m.mapRam(0x08000000, 65536, true);
        m.mapRam(0x20000000, 16384, true);
        m.loadElf(new Uint8Array(fs.readFileSync(armElf)), 1);
        const resetPc = (Number(m.read(0, 0x08000004, 4)) & ~1) >>> 0;
        assert.strictEqual(m.addCortexM(3, 72000000, 0x08000000, 65536, 0x20000000, 16384, resetPc), 0);
        m.run(200000n);
        assert.strictEqual(m.read(0, 0x20000004, 4), 0xcafebaben);
        assert.strictEqual(m.read(0, 0x20000000, 4), expected);
        m.destroy();
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});
