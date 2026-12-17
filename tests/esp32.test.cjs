// @ts-check
'use strict';

const fs = require('fs');
const path = require('path');
const assert = require('assert');
const { pathToFileURL } = require('url');
const wcet = require('../scripts/wcet.cjs');
const engine = require('../scripts/wcet-engine.cjs');

const ROOT = path.resolve(__dirname, '..');
const WASM_PATH = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');

function emit24(arr, insn) {
    arr.push(insn & 0xff, (insn >> 8) & 0xff, (insn >> 16) & 0xff);
}
function xtRri8(op0, t, s, r, imm8) {
    return (op0 & 0xf) | ((t & 0xf) << 4) | ((s & 0xf) << 8) | ((r & 0xf) << 12) | ((imm8 & 0xff) << 16);
}
function xtRrr(op0, t, s, r, op1, op2) {
    return (op0 & 0xf) | ((t & 0xf) << 4) | ((s & 0xf) << 8) | ((r & 0xf) << 12) | ((op1 & 0xf) << 16) | ((op2 & 0xf) << 20);
}
function buildEspImage(entry, segAddr, segBytes) {
    const pad = (4 - (segBytes.length & 3)) & 3;
    const data = Buffer.concat([Buffer.from(segBytes), Buffer.alloc(pad)]);
    const hdr = Buffer.alloc(24);
    hdr[0] = 0xe9; hdr[1] = 1;
    hdr.writeUInt32LE(entry >>> 0, 4);
    hdr.writeUInt16LE(0, 12); // chip=0 (Xtensa)
    const segHdr = Buffer.alloc(8);
    segHdr.writeUInt32LE(segAddr >>> 0, 0);
    segHdr.writeUInt32LE(data.length >>> 0, 4);
    let xsum = 0xef;
    for (const b of data) xsum ^= b;
    const raw = Buffer.concat([hdr, segHdr, data]);
    const total = (raw.length + 16) & ~15;
    const out = Buffer.alloc(total);
    raw.copy(out);
    out[total - 1] = xsum & 0xff;
    return out;
}

async function run() {
    const { EmuMachine } = await import(pathToFileURL(path.join(ROOT, 'wasm', 'emu_machine.mjs')).href);
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(WASM_PATH), { env: { cortex_emu_custom_v1: () => 0 } });
    const ex = instance.exports;

    // 1. Missing ROM fault + PSRAM absent fault + unimplemented RSA / absent USB-JTAG faults
    {
        const m = EmuMachine.createEsp32(ex, 2, 4 * 1024 * 1024, 0, 240000000);
        assert.strictEqual(m.esp32RomMissing(), false);
        assert.throws(() => m.read(0, 0x40000000, 4), /Memory read failed/);
        assert.strictEqual(m.esp32RomMissing(), true);
        const rom = new Uint8Array(64);
        rom[0] = 0x3d; rom[1] = 0xf0;
        m.loadEsp32Rom(rom);
        assert.strictEqual(m.esp32RomMissing(), false);
        assert.strictEqual(m.read(0, 0x40000000, 2), 0xf03dn);

        // PSRAM disabled -> explicit EMU_FAULT
        assert.throws(() => m.read(0, 0x3f800000, 4), /Memory read failed/);
        // Unimplemented RSA accelerator (0x3FF02000) -> explicit EMU_FAULT
        assert.throws(() => m.read(0, 0x3ff02000, 4), /Memory read failed/);
        // Absent USB Serial/JTAG / unmapped peripheral -> explicit EMU_FAULT
        assert.throws(() => m.read(0, 0x3ff7f000, 4), /Memory read failed/);
        m.destroy();
    }

    // 2. Dual-core PRO_CPU + APP_CPU release, Flash MMU, AES-128 & SHA-256, UART/GPIO/TIMG0/Wi-Fi/BT & Snapshot
    {
        const m = EmuMachine.createEsp32(ex, 2, 4 * 1024 * 1024, 1024 * 1024, 240000000);

        // PSRAM enabled (1 MiB)
        m.write(0, 0x3f800000, 4, 0xdeadbeefn);
        assert.strictEqual(m.read(0, 0x3f800000, 4), 0xdeadbeefn);

        // Flash MMU translation (DCache 0x3F400000 & invalid entry fault)
        const flashPage = new Uint8Array([0x11, 0x22, 0x33, 0x44]);
        m.loadEsp32Flash(0x10000, flashPage); // page 1
        m.write(0, 0x3ff10000, 4, 1n); // PRO MMU slot 0 -> flash page 1
        assert.strictEqual(m.read(0, 0x3f400000, 4), 0x44332211n);
        m.write(0, 0x3ff10000, 4, 0x100n); // invalidate slot 0
        assert.throws(() => m.read(0, 0x3f400000, 4), /Memory read failed/);

        // Shared FIPS-197 AES-128 test vector (key=00..0f, pt=001122..ff -> ct=69c4e0d86a7b0430d8cdb78070b4c55a)
        m.write(0, 0x3ff01008, 4, 0n); // AES-128 encrypt
        m.write(0, 0x3ff01010, 4, 0x00010203n);
        m.write(0, 0x3ff01014, 4, 0x04050607n);
        m.write(0, 0x3ff01018, 4, 0x08090a0bn);
        m.write(0, 0x3ff0101c, 4, 0x0c0d0e0fn);
        m.write(0, 0x3ff01030, 4, 0x00112233n);
        m.write(0, 0x3ff01034, 4, 0x44556677n);
        m.write(0, 0x3ff01038, 4, 0x8899aabbn);
        m.write(0, 0x3ff0103c, 4, 0xccddeeffn);
        m.write(0, 0x3ff01000, 4, 1n); // start
        assert.strictEqual(m.read(0, 0x3ff01030, 4), 0x69c4e0d8n);
        assert.strictEqual(m.read(0, 0x3ff01034, 4), 0x6a7b0430n);
        assert.strictEqual(m.read(0, 0x3ff01038, 4), 0xd8cdb780n);
        assert.strictEqual(m.read(0, 0x3ff0103c, 4), 0x70b4c55an);

        // Dual-core execution: PRO_CPU (core 0) at 0x40080000, APP_CPU (core 1) at 0x40080100
        const proCode = [];
        emit24(proCode, xtRri8(2, 2, 0, 0xa, 11)); // MOVI a2, 11
        emit24(proCode, xtRri8(2, 3, 0, 0xa, 31)); // MOVI a3, 31
        emit24(proCode, xtRrr(0, 3, 2, 4, 0, 8));  // ADD a4, a2, a3 => 42
        emit24(proCode, 6 | (0x3ffff << 6));       // J 0
        for (let i = 0; i < proCode.length; i++) m.write(0, 0x40080000 + i, 1, BigInt(proCode[i]));

        const appCode = [];
        emit24(appCode, xtRri8(2, 2, 0, 0xa, 7));  // MOVI a2, 7
        emit24(appCode, xtRri8(2, 3, 0, 0xa, 9));  // MOVI a3, 9
        emit24(appCode, xtRrr(0, 3, 2, 4, 2, 8));  // MULL a4, a2, a3 => 63
        emit24(appCode, 6 | (0x3ffff << 6));       // J 0
        for (let i = 0; i < appCode.length; i++) m.write(0, 0x40080100 + i, 1, BigInt(appCode[i]));

        m.resetCpu(0, 0x40080000);
        // Release APP_CPU via DPORT_APPCPU_CTRL_A..D
        m.write(0, 0x3ff00038, 4, 0x40080100n); // CTRL_D = boot vector
        m.write(0, 0x3ff00030, 4, 1n);          // CTRL_B = clock enable
        m.write(0, 0x3ff00034, 4, 0n);          // CTRL_C = unstall
        m.write(0, 0x3ff0002c, 4, 0n);          // CTRL_A = release reset

        const snap = m.snapshot();
        for (let i = 0; i < 12; i++) m.step();
        assert.strictEqual(m.readRegister(0, 4), 42n); // PRO_CPU computed 42
        assert.strictEqual(m.readRegister(1, 4), 63n); // APP_CPU computed 63 concurrently!

        // UART0, 40-pin GPIO, TIMG0, Wi-Fi/BT virtual status
        m.write(0, 0x3ff40000, 4, 0x45n);
        assert.strictEqual(m.esp32UartPopTx(0), 0x45);
        m.write(0, 0x3ff44030, 4, 0x0001n); // enable GPIO32
        m.write(0, 0x3ff44014, 4, 0x0001n); // set GPIO32 high
        assert.strictEqual((m.esp32GetGpioOutput() >> 32n) & 1n, 1n);
        assert.strictEqual(Number(m.read(0, 0x3ff73004, 4)) >>> 0, 0x80000000); // Wi-Fi detached
        assert.strictEqual(Number(m.read(0, 0x3ff71004, 4)) >>> 0, 0x80000000); // BT detached
        m.esp32WirelessAttach(true, true);
        assert.strictEqual(Number(m.read(0, 0x3ff73004, 4)) >>> 0, 1);
        assert.strictEqual(Number(m.read(0, 0x3ff71004, 4)) >>> 0, 1);

        // Snapshot restore determinism
        assert.strictEqual(m.restore(snap), 0);
        assert.strictEqual(m.readRegister(0, 4), 0n);
        assert.strictEqual(m.readRegister(1, 4), 0n);
        m.releaseSnapshot(snap);
        m.destroy();
    }

    // 3. WCET analysis & fail-closed calibration gate for ESP32
    {
        const code = [];
        emit24(code, xtRri8(2, 2, 0, 0xa, 15));
        emit24(code, xtRri8(2, 3, 0, 0xa, 27));
        emit24(code, xtRrr(0, 3, 2, 4, 0, 8));
        emit24(code, 6 | (0x3ffff << 6));
        const img = buildEspImage(0x40080000, 0x40080000, code);
        const report = await wcet.analyzeFirmware({
            mcu: 'esp32',
            firmware: img,
            cycles: 200,
            wasmPath: WASM_PATH,
        });
        assert.strictEqual(report.mcu, 'esp32');
        assert.strictEqual(report.architecture, 'xtensa');
        assert.strictEqual(report.timingModel.calibration, 'datasheet-estimated');
        assert.ok(report.cyclesExecuted > 0);
        const vecs = engine.discoverXtensaVectors(0x40080000, { isLx6: true });
        assert.strictEqual(vecs.length, 15);
        assert.strictEqual(wcet.verifyWcetReport(report, { strict: false, requireCalibratedTiming: true }).ok, false);
    }

    console.log('PASS esp32.test.cjs');
}

run().catch((err) => { console.error(err); process.exit(1); });
