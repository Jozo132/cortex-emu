#!/usr/bin/env node
'use strict';

const fs = require('fs');
const path = require('path');
const { performance } = require('perf_hooks');
const { pathToFileURL } = require('url');

const ROOT = path.resolve(__dirname, '..');
const WASM_PATH = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');

async function main() {
    const { EmuMachine } = await import(pathToFileURL(path.join(ROOT, 'wasm', 'emu_machine.mjs')).href);
    const wasmBytes = fs.readFileSync(WASM_PATH);
    const { instance } = await WebAssembly.instantiate(wasmBytes, { env: { cortex_emu_custom_v1: () => 0 } });
    const ex = instance.exports;
    const cycles = 250000n;
    const rows = [];

    function runBench(name, arch, m, base, code, entry) {
        for (let i = 0; i < code.length; i++) m.write(0, base + i, 1, BigInt(code[i]));
        m.resetCpu(0, entry);
        const snap = m.snapshot();
        const t0 = performance.now();
        m.run(cycles);
        const dt = (performance.now() - t0) / 1000;
        const ran = Number(m.time());
        m.releaseSnapshot(snap);
        m.destroy();
        rows.push({
            target: name,
            architecture: arch,
            cycles: ran,
            mcyclesPerSec: Number((ran / dt / 1e6).toFixed(2)),
        });
    }

    // 1. Cortex-M0+ (via EmuMachine)
    {
        ex.initialize();
        const m = new EmuMachine(ex, 48000000);
        m.mapRam(0x08000000, 4096, true);
        m.mapRam(0x20000000, 4096, true);
        // Vector table + tight loop: ADDS r0,#1 (0x3001), B -2 (0xe7fd)
        const v = new Uint8Array([0x00, 0x04, 0x00, 0x20, 0x11, 0x00, 0x00, 0x08]);
        for (let i = 0; i < v.length; i++) m.write(0, 0x08000000 + i, 1, BigInt(v[i]));
        m.addCortexM(1, 48000000, 0x08000000, 4096, 0x20000000, 4096, 0x08000010);
        runBench('Cortex-M0+', 'cortex-m', m, 0x08000010, [0x01, 0x30, 0xfd, 0xe7], 0x08000010);
    }

    // 2. RISC-V tight loop: addi x1, x1, 1 (0x00108093); jal x0, -4 (0xffdff06f)
    const rvCode = [0x93, 0x80, 0x10, 0x00, 0x6f, 0xf0, 0xdf, 0xff];
    runBench('RP2350-RV (Hazard3)', 'riscv32', EmuMachine.createRp2350Rv(ex), 0x20000000, rvCode, 0x20000000);
    runBench('CH32V003 (QingKe V2A)', 'riscv32', EmuMachine.createCh32v003(ex, 0, 0), 0x20000000, rvCode, 0x20000000);
    runBench('ESP32-C3 (RV32IMC)', 'riscv32', EmuMachine.createEsp32c3(ex, 4 * 1024 * 1024), 0x40380000, rvCode, 0x40380000);
    runBench('CH32V307 (QingKe V4F)', 'riscv32', EmuMachine.createCh32v307(ex, 0, 0), 0x20000000, rvCode, 0x20000000);

    // 3. Xtensa tight loop: ADDI a2, a2, 1 (22 c2 01); J -3 (c6 ff 3f -> target=pc+4-7? Let's use off=-7 => 0x3fff9 => (0x3fff9<<6)|6 = 0xffffe46)
    const jBack = ((0x3fff9 << 6) | 6) >>> 0;
    const xtCode = [0x22, 0xc2, 0x01, jBack & 0xff, (jBack >> 8) & 0xff, (jBack >> 16) & 0xff];
    runBench('ESP8266 (Xtensa LX106)', 'xtensa', EmuMachine.createEsp8266(ex, 1024 * 1024, 80000000), 0x40100000, xtCode, 0x40100000);
    runBench('ESP32 (Xtensa LX6)', 'xtensa', EmuMachine.createEsp32(ex, 1, 4 * 1024 * 1024, 0, 240000000), 0x40080000, xtCode, 0x40080000);

    console.log(JSON.stringify({
        wasmBytes: wasmBytes.length,
        wasmKB: Math.round(wasmBytes.length / 1024),
        benchmarks: rows,
    }, null, 2));
}

main().catch((err) => { console.error(err); process.exit(1); });
