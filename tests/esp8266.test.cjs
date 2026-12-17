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

/** Build a valid ESP 0xE9 image (chip=0 Xtensa) with one segment */
function buildEspImage(entry, segAddr, segBytes) {
    const pad = (4 - (segBytes.length & 3)) & 3;
    const data = Buffer.concat([Buffer.from(segBytes), Buffer.alloc(pad)]);
    const hdr = Buffer.alloc(24);
    hdr[0] = 0xe9; // magic
    hdr[1] = 1;    // segment count
    hdr.writeUInt32LE(entry >>> 0, 4);
    hdr.writeUInt16LE(0, 12); // chip_id = 0 (Xtensa)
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

    // 1. Missing ROM fault check
    {
        const m = EmuMachine.createEsp8266(ex, 1024 * 1024, 80000000);
        assert.strictEqual(m.esp8266RomMissing(), false);
        assert.throws(() => m.read(0, 0x40000000, 4), /Memory read failed/);
        assert.strictEqual(m.esp8266RomMissing(), true);
        const rom = new Uint8Array(64);
        rom[0] = 0x3d; rom[1] = 0xf0; // NOP.N
        m.loadEsp8266Rom(rom);
        assert.strictEqual(m.esp8266RomMissing(), false);
        assert.strictEqual(m.read(0, 0x40000000, 2), 0xf03dn);
        m.destroy();
    }

    // 2. ESP 0xE9 Xtensa image, LX106 execution, peripherals (UART, GPIO, FRC1, ADC, Wi-Fi), unmapped fault & snapshot
    {
        const m = EmuMachine.createEsp8266(ex, 1024 * 1024, 80000000);
        const code = [];
        emit24(code, xtRri8(2, 2, 0, 0xa, 55));  // MOVI a2, 55
        emit24(code, xtRri8(2, 3, 0, 0xa, 12));  // MOVI a3, 12
        emit24(code, xtRrr(0, 3, 2, 4, 0, 8));   // ADD a4, a2, a3 => 67
        emit24(code, xtRrr(0, 3, 2, 5, 2, 8));   // MULL a5, a2, a3 => 660
        // Self-loop J 0 (op0=6, n=0, off18=-1 => target = pc+4-4 = pc)
        emit24(code, 6 | (0x3ffff << 6));
        const img = buildEspImage(0x40100000, 0x40100000, code);
        const info = m.loadEspImage(img, 3);
        assert.strictEqual(info.architecture, 3);
        assert.strictEqual(Number(info.entry) >>> 0, 0x40100000);
        m.resetCpu(0, Number(info.entry) >>> 0);

        const snap = m.snapshot();
        for (let i = 0; i < 4; i++) m.step();
        assert.strictEqual(m.readRegister(0, 4), 67n);
        assert.strictEqual(m.readRegister(0, 5), 660n);

        // UART0 TX/RX
        m.write(0, 0x60000000, 4, 0x41n); // 'A'
        assert.strictEqual(m.esp8266UartPopTx(0), 0x41);
        m.esp8266UartPushRx(0, 0x5a);
        assert.strictEqual(m.read(0, 0x60000000, 4), 0x5an);

        // GPIO output & input
        m.write(0, 0x60000310, 4, 0x0004n); // enable pin 2
        m.write(0, 0x60000304, 4, 0x0004n); // set pin 2 high
        assert.strictEqual(m.esp8266GetGpioOutput() & 4, 4);
        m.esp8266SetGpioInput(0x0010, 0x0010);
        assert.strictEqual((Number(m.read(0, 0x60000318, 4)) & 0x10), 0x10);

        // ADC & Wi-Fi virtual status (0x80000000 when detached, 1 when attached)
        m.esp8266SetAdcMv(500);
        const adc = Number(m.read(0, 0x60000750, 4));
        assert.ok(adc >= 510 && adc <= 513, `expected ~511, got ${adc}`);
        assert.strictEqual(Number(m.read(0, 0x3ff20004, 4)) >>> 0, 0x80000000);
        m.esp8266WifiAttach(true);
        assert.strictEqual(Number(m.read(0, 0x3ff20004, 4)) >>> 0, 1);

        // FRC1 timer counts down
        m.write(0, 0x60000600, 4, 100n);        // load = 100
        m.write(0, 0x60000608, 4, 0x80n);       // enable FRC1
        for (let i = 0; i < 10; i++) m.step();
        assert.ok(m.read(0, 0x60000604, 4) < 100n);

        // Unmapped peripheral address (e.g. non-existent hardware I2C/PWM at 0x60000D00) must fault
        assert.throws(() => m.read(0, 0x60000d00, 4), /Memory read failed/);

        // Restore snapshot and verify deterministic reset
        assert.strictEqual(m.restore(snap), 0);
        assert.strictEqual(m.readRegister(0, 4), 0n);
        m.releaseSnapshot(snap);
        m.destroy();
    }

    // 3. WCET analysis & fail-closed calibration gate for ESP8266
    {
        const code = [];
        emit24(code, xtRri8(2, 2, 0, 0xa, 10));
        emit24(code, xtRri8(2, 3, 0, 0xa, 20));
        emit24(code, xtRrr(0, 3, 2, 4, 0, 8));
        emit24(code, 6 | (0x3ffff << 6)); // J 0
        const img = buildEspImage(0x40100000, 0x40100000, code);
        const report = await wcet.analyzeFirmware({
            mcu: 'esp8266',
            firmware: img,
            cycles: 200,
            wasmPath: WASM_PATH,
        });
        assert.strictEqual(report.mcu, 'esp8266');
        assert.strictEqual(report.architecture, 'xtensa');
        assert.strictEqual(report.timingModel.calibration, 'datasheet-estimated');
        assert.ok(report.cyclesExecuted > 0);
        const vecs = engine.discoverXtensaVectors(0x40100000, { isLx6: false });
        assert.strictEqual(vecs.length, 5);
        assert.strictEqual(wcet.verifyWcetReport(report, { strict: false, requireCalibratedTiming: true }).ok, false);
    }

    console.log('PASS esp8266.test.cjs');
}

run().catch((err) => { console.error(err); process.exit(1); });
