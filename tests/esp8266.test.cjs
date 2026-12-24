// @ts-check
'use strict';

const fs = require('fs');
const os = require('os');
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
        assert.strictEqual(m.readRegister(0, 16), 0x40000080n);
        assert.strictEqual(m.esp8266RomMissing(), false);
        assert.throws(() => m.read(0, 0x40000000, 4), /Memory read failed/);
        assert.strictEqual(m.esp8266RomMissing(), true);
        const rom = new Uint8Array(132);
        rom.set([0x3d, 0xf0], 0x80); // NOP.N at the reset vector
        m.loadEsp8266Rom(rom);
        assert.strictEqual(m.esp8266RomMissing(), false);
        assert.strictEqual(m.read(0, 0x40000080, 2), 0xf03dn);
        assert.strictEqual(m.step().nextAddress, 0x40000082n);
        assert.strictEqual(ex.emu_machine_reset(m.handle), 0);
        assert.strictEqual(m.step().address, 0x40000080n);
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
        // Self-loop J 0 (op0=6, n=0, off18=-4 => target = pc+4-4 = pc)
        emit24(code, 6 | (0x3fffc << 6));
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

        // Unmapped peripheral address (e.g. unimplemented word at 0x60000D70) must fault
        assert.throws(() => m.read(0, 0x60000d70, 4), /Memory read failed/);

        // Restore snapshot and verify deterministic reset
        assert.strictEqual(m.restore(snap), 0);
        assert.strictEqual(m.readRegister(0, 4), 0n);
        m.releaseSnapshot(snap);
        m.destroy();
    }

    // SPI0 flash data words, status commands and an in-flight snapshot.
    {
        const m = EmuMachine.createEsp8266(ex, 1024 * 1024, 80000000);
        const code = 0x40100000, spi = 0x60000200;
        m.loadEsp8266Flash(0x10, Uint8Array.of(0xe9, 3, 0, 0x20, 0x42));
        m.loadEspImage(buildEspImage(code, code, [0x06, 0xff, 0xff]), 3); // j .
        assert.strictEqual(m.resetCpu(0, code), 0);
        const read = offset => m.read(0, spi + offset, 4);
        const write = (offset, value) => assert.strictEqual(m.write(0, spi + offset, 4, value), 0);
        const advance = ticks => assert.strictEqual(m.run(m.time() + ticks), 0);
        m.esp8266SetIdentity([1, 2, 0x8000, 4], 0x144020);
        assert.strictEqual(m.read(0, 0x3ff0005c, 4), 4n);
        write(0, 0x10000000n); // RDID
        advance(128n);
        assert.strictEqual(read(0x40), 0x144020n);
        write(4, 0x05100010n); // Read through the first physical flash alias.
        write(0, 0x80000000n);
        assert.strictEqual(read(0), 0x80000000n);
        const pending = m.snapshot();
        advance(128n);
        assert.strictEqual(read(0), 0n);
        assert.strictEqual(read(0x40), 0x200003e9n);
        assert.strictEqual(read(0x44), 0x42n);
        assert.strictEqual(m.restore(pending), 0);
        assert.strictEqual(read(0), 0x80000000n);
        advance(128n);
        assert.strictEqual(read(0x40), 0x200003e9n);
        m.releaseSnapshot(pending);

        write(0, 0x40000000n); // WREN
        advance(128n);
        write(0, 0x08000000n); // RDSR
        advance(128n);
        assert.strictEqual(read(0x10), 2n);
        write(0, 0x20000000n); // WRDI
        advance(128n);
        write(0, 0x08000000n);
        advance(128n);
        assert.strictEqual(read(0x10), 0n);
        write(0x40, 0xf0f0f0f0n);
        write(4, 0x04000010n);
        write(0, 0x02000000n); // Program is ignored without write enable.
        advance(128n);
        assert.strictEqual(m.read(0, 0x40200010, 4), 0x200003e9n);
        write(0, 0x40000000n);
        advance(128n);
        write(0, 0x02000000n);
        advance(128n);
        assert.strictEqual(m.read(0, 0x40200010, 4), 0x200000e0n);
        const programmed = m.snapshot();
        write(0, 0x40000000n);
        advance(128n);
        write(4, 0n);
        write(0, 0x01000000n); // Sector erase.
        advance(128n);
        assert.strictEqual(m.read(0, 0x40200010, 4), 0xffffffffn);
        assert.strictEqual(m.restore(programmed), 0);
        assert.strictEqual(m.read(0, 0x40200010, 4), 0x200000e0n);
        m.releaseSnapshot(programmed);
        m.destroy();
    }

    // The AT transmitter raises TX-empty after it queues output in RAM.
    {
        const m = EmuMachine.createEsp8266(ex, 1024 * 1024, 80000000);
        const uart = 0x60000000, code = 0x40100000;
        const read = offset => m.read(0, uart + offset, 4);
        const write = (offset, value) => assert.strictEqual(m.write(0, uart + offset, 4, value), 0);
        m.loadEspImage(buildEspImage(code, code, [0x06, 0xff, 0xff]), 3); // j .
        assert.strictEqual(m.resetCpu(0, code), 0);
        write(0x24, 0x82000104n); // RX timeout of 2 characters, TX threshold 1, RX threshold 4
        write(0x14, 8n);
        write(0x10, 0xffffn);
        write(0x0c, 0x102n);
        assert.strictEqual(read(8), 2n);
        assert.strictEqual(m.readRegister(0, 25) & 32n, 32n);
        write(0, 0x41n);
        write(0, 0x42n);
        assert.strictEqual(read(8), 0n);
        assert.strictEqual(m.esp8266UartPopTx(0), 0x41);
        assert.strictEqual(read(8), 2n);
        write(0x0c, 0x100n);
        assert.strictEqual(m.esp8266UartPushRx(0, 0x43), 0);
        assert.strictEqual(read(8), 0n);
        assert.strictEqual(m.run(m.time() + 200n), 0);
        assert.strictEqual(read(8), 0x100n);
        assert.strictEqual(read(0), 0x43n);
        assert.strictEqual(read(8), 0n);
        m.destroy();
    }

    // Receive I/Q estimator at both machine clocks, independent of packet Wi-Fi.
    for (const hz of [80000000, 160000000]) {
        const m = EmuMachine.createEsp8266(ex, 1024 * 1024, hz);
        const ctrl = 0x6000057c, iSum = 0x600005dc, qSum = 0x600005e0;
        const ready = 0x80000000n;
        const ticksPerSample = BigInt(hz / 40000000);
        const base = 0x40100000;
        const image = buildEspImage(base, base, [0x06, 0xff, 0xff]); // j .
        m.loadEspImage(image, 3);
        assert.equal(m.resetCpu(0, base), 0);
        const advance = ticks => assert.equal(m.run(m.time() + ticks), 0);
        const source = new Int16Array([3, -5, 6, 8, -9, -10]);
        assert.equal(m.esp8266SetIqSource(source), 0);
        assert.equal(m.esp8266SetIqSource(new Int16Array([512, 0])), -1);
        assert.throws(() => m.esp8266SetIqSource(new Int16Array([0])), RangeError);
        source.fill(0); // The emulator owns a copy.
        advance(ticksPerSample); // Start at the second sample of the periodic stimulus.
        const config = BigInt((4 - 1) * 4 + 2); // START with ENABLE clear
        assert.equal(m.write(0, ctrl, 4, config | ready), 0);
        assert.equal(m.read(0, ctrl, 4), config);
        assert.equal(m.read(0, iSum, 4), 0n);
        assert.equal(m.esp8266SetIqSource(new Int16Array()), -5);
        assert.notEqual(m.write(0, qSum, 4, 0n), 0);
        assert.notEqual(m.write(0, ctrl, 1, 0n), 0);
        assert.strictEqual(m.read(0, 0x600005e4, 4), 0n);
        assert.notStrictEqual(m.write(0, 0x600005e4, 4, 0n), 0);
        assert.strictEqual(m.read(0, 0x60000580, 4), 0n);
        advance(11n * ticksPerSample);
        assert.equal(m.read(0, ctrl, 4), config);
        const mid = m.snapshot();
        assert.ok(mid);
        advance(ticksPerSample);
        assert.equal(m.read(0, ctrl, 4), config | ready);
        assert.equal(m.read(0, iSum, 4), 6n * 64n);
        assert.equal(BigInt.asIntN(32, m.read(0, qSum, 4)), 1n * 64n);
        assert.strictEqual(m.read(0, 0x600005e4, 4), 415n);
        for (const [offset, expected] of [[0x80, 162n], [0x84, 171n], [0x88, 171n], [0x8c, 253n]]) {
            assert.strictEqual(m.read(0, 0x60000500 + offset, 4), expected);
        }
        assert.equal(m.write(0, ctrl, 4, config), 0); // Held START does not retrigger.
        assert.equal(m.read(0, ctrl, 4), config | ready);
        assert.equal(m.restore(mid), 0);
        assert.equal(m.read(0, ctrl, 4), config);
        assert.equal(m.read(0, iSum, 4), 0n);
        advance(ticksPerSample);
        assert.equal(m.read(0, ctrl, 4), config | ready);
        assert.equal(m.read(0, iSum, 4), 6n * 64n);
        m.releaseSnapshot(mid);

        assert.equal(m.write(0, ctrl, 4, 1n), 0);
        assert.equal(m.write(0, ctrl, 4, 0x40003n), 0); // Alternate mode, one sample.
        assert.equal(m.write(0, ctrl, 4, 0n), 0); // Cancel while busy.
        advance(9n * ticksPerSample);
        assert.equal(m.read(0, ctrl, 4), 0n);
        assert.equal(m.read(0, iSum, 4), 6n * 64n);
        assert.equal(m.esp8266SetIqSource(new Int16Array([-512, 511])), 0);
        assert.equal(m.write(0, ctrl, 4, 0x1ffffn), 0); // Maximum window.
        advance((32768n + 8n) * ticksPerSample);
        assert.equal(BigInt.asIntN(32, m.read(0, iSum, 4)), -512n * 32768n * 64n);
        assert.equal(m.read(0, qSum, 4), 511n * 32768n * 64n);
        assert.equal(ex.emu_machine_reset(m.handle), 0);
        assert.equal(m.read(0, ctrl, 4), 0n);
        assert.equal(m.read(0, iSum, 4), 0n);
        assert.equal(m.esp8266SetIqSource(new Int16Array()), 0);
        assert.equal(m.write(0, ctrl, 4, 3n), 0);
        advance(9n * ticksPerSample);
        assert.equal(m.read(0, ctrl, 4), 3n | ready);
        assert.equal(m.read(0, qSum, 4), 0n);
        // A guest uses the same store, MEMW, load and bit-branch sequence as
        // the silicon probe. Result reads occur only after it sees READY.
        const poll = Buffer.from('42a00042621f32621fc0200042221ff774f952223762223806ffff', 'hex');
        m.loadEspImage(buildEspImage(base, base, poll), 3);
        assert.equal(m.resetCpu(0, base), 0);
        assert.equal(m.esp8266SetIqSource(new Int16Array([-7, 11])), 0);
        assert.equal(m.writeRegister(0, 2, 0x60000500n), 0);
        assert.equal(m.writeRegister(0, 3, 0x7fn), 0); // 32 samples
        advance((32n + 8n) * ticksPerSample + 20n);
        assert.equal(BigInt.asIntN(32, m.readRegister(0, 5)), -7n * 32n * 64n);
        assert.equal(m.readRegister(0, 6), 11n * 32n * 64n);
        m.destroy();
    }

    // 3. WCET analysis & fail-closed calibration gate for ESP8266
    {
        const code = [];
        emit24(code, xtRri8(2, 2, 0, 0xa, 10));
        emit24(code, xtRri8(2, 3, 0, 0xa, 20));
        emit24(code, xtRrr(0, 3, 2, 4, 0, 8));
        emit24(code, 6 | (0x3fffc << 6)); // J 0
        const img = buildEspImage(0x40100000, 0x40100000, code);
        const report = await wcet.analyzeFirmware({
            mcu: 'esp8266',
            firmware: img,
            cycles: 200,
            wasmPath: WASM_PATH,
        });
        assert.strictEqual(report.mcu, 'esp8266');
        assert.strictEqual(report.architecture, 'xtensa');
        assert.strictEqual(report.faults, 0);
        assert.strictEqual(report.timingModel.calibration, 'datasheet-estimated');
        assert.ok(report.cyclesExecuted > 0);
        const vecs = engine.discoverXtensaVectors(0x40100000, { isLx6: false });
        assert.strictEqual(vecs.length, 5);
        assert.strictEqual(wcet.verifyWcetReport(report, { strict: false, requireCalibratedTiming: true }).ok, false);
    }

    // A legacy E9 flash dump boots through the loaded ROM and reports the
    // first failing instruction without profiling its exception handler.
    {
        const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'esp8266-wcet-'));
        try {
            const romPath = path.join(tmp, 'rom.bin');
            const rom = Buffer.alloc(0x88);
            rom.set([0x3d, 0xf0, 0, 0, 0], 0x80); // NOP.N; ILL
            fs.writeFileSync(romPath, rom);
            const firmware = Buffer.alloc(1024 * 1024, 0xff);
            firmware.set([0xe9, 3, 0, 0x20]);
            const report = await wcet.analyzeFirmware({
                mcu: 'esp8266',
                firmware,
                cycles: 200,
                esp8266RomPath: romPath,
                wasmPath: WASM_PATH,
            });
            assert.strictEqual(report.faults, 1);
            assert.deepStrictEqual(report.boot, {
                entry: '0x40000080',
                firstFault: { pc: '0x40000082', opcode: '000000', exception: 0, fault: 0, excvaddr: '0x40000082' },
                uart0: '',
            });
            assert.ok(report.cyclesExecuted < 200);
            assert.strictEqual(wcet.verifyWcetReport(report).ok, false);
        } finally {
            fs.rmSync(tmp, { recursive: true, force: true });
        }
    }

    console.log('PASS esp8266.test.cjs');
}

run().catch((err) => { console.error(err); process.exit(1); });
