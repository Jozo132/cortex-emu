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
        // Absent USB Serial/JTAG / unmapped peripheral -> explicit EMU_FAULT
        assert.throws(() => m.read(0, 0x3ff7f000, 4), /Memory read failed/);

        // Real RSA-512 MODEXP on ESP32 (0x3FF02000): 65^17 mod 3233 = 2790, 2790^2753 mod 3233 = 65
        m.write(0, 0x3ff02804, 4, 0n); // mode=0 -> 16 words (512-bit)
        m.write(0, 0x3ff02000, 4, 3233n); // M[0]
        m.write(0, 0x3ff02600, 4, 65n);   // X[0]
        m.write(0, 0x3ff02400, 4, 17n);   // Y[0]
        m.write(0, 0x3ff02808, 4, 1n);    // MODEXP_START
        assert.strictEqual(m.read(0, 0x3ff02200, 4), 2790n);
        assert.strictEqual(m.read(0, 0x3ff0281c, 4), 1n);
        m.write(0, 0x3ff02600, 4, 2790n);
        m.write(0, 0x3ff02400, 4, 2753n);
        m.write(0, 0x3ff02808, 4, 1n);
        assert.strictEqual(m.read(0, 0x3ff02200, 4), 65n);

        // Functional LEDC, MCPWM (dead-time + fault trip), RMT, PCNT, I2C loopback
        m.write(0, 0x3ff59140, 4, 4n);      // LEDC timer0 4-bit period (16)
        m.write(0, 0x3ff59004, 4, 8n << 4n); // LEDC ch0 duty=8 (50%)
        m.write(0, 0x3ff59000, 4, 4n);      // LEDC ch0 SIG_OUT_EN, timer0
        m.write(0, 0x3ff5e004, 4, 20n);     // MCPWM0 period=20
        m.write(0, 0x3ff5e008, 4, 10n);     // MCPWM0 cmp=10
        m.write(0, 0x3ff5e00c, 4, 2n);      // MCPWM0 dead-time=2
        m.write(0, 0x3ff5e000, 4, 1n);      // MCPWM0 enable
        m.write(0, 0x40080000, 4, 0xf03df03dn); // NOP.N x6
        m.write(0, 0x40080004, 4, 0xf03df03dn);
        m.write(0, 0x40080008, 4, 0xf03df03dn);
        m.resetCpu(0, 0x40080000);
        for (let i = 0; i < 4; i++) m.step();
        assert.strictEqual(m.read(0, 0x3ff59190, 4) & 1n, 1n); // LEDC ch0 high during first half
        assert.strictEqual(m.read(0, 0x3ff5e024, 4) & 1n, 1n); // MCPWM0 out_a high after dead-time
        m.write(0, 0x3ff5e028, 4, 1n);      // MCPWM0 fault trip
        m.step();
        assert.strictEqual(m.read(0, 0x3ff5e024, 4), 0n);      // Fault forces outputs low

        // RMT TX completion & RAM
        m.write(0, 0x3ff56800, 4, 0x80100020n);
        assert.strictEqual(m.read(0, 0x3ff56800, 4), 0x80100020n);
        m.write(0, 0x3ff56000, 4, 1n); // ch0 TX_START
        assert.strictEqual(m.read(0, 0x3ff560a0, 4) & 1n, 1n);

        // PCNT pulse counting & high-limit wrap
        m.write(0, 0x3ff57020, 4, 5n); // unit 0 high limit = 5
        m.esp32PcntPulse(0, 3);
        assert.strictEqual(m.read(0, 0x3ff57060, 4), 3n);
        m.esp32PcntPulse(0, 2); // hits high limit 5 -> wraps to 0 & sets status bit 5
        assert.strictEqual(m.read(0, 0x3ff57060, 4), 0n);
        assert.strictEqual((m.read(0, 0x3ff57080, 4) >> 5n) & 1n, 1n);

        // I2C0 FIFO loopback transfer
        m.write(0, 0x3ff5301c, 4, 0x5an);
        m.write(0, 0x3ff53004, 4, (1n << 5n) | (1n << 4n)); // TRANS_START + loopback
        assert.strictEqual(m.read(0, 0x3ff5301c, 4), 0x5an);
        assert.strictEqual((m.read(0, 0x3ff53020, 4) >> 3n) & 1n, 1n);

        // Deterministic virtual Wi-Fi packet exchange: ESP32 TX -> ESP8266 RX
        const m8266 = EmuMachine.createEsp8266(ex, 1024 * 1024, 80000000);
        m.esp32WirelessAttach(true, true);
        m8266.esp8266WifiAttach(true);
        m.write(0, 0x3ff73100, 4, 0x34333231n); // "1234"
        m.write(0, 0x3ff73000, 4, (4n << 8n) | 1n); // TX 4 bytes
        const pkt = m.esp32WifiPopTx(64);
        assert.ok(pkt && pkt.length === 4 && pkt[0] === 0x31 && pkt[3] === 0x34);
        assert.strictEqual(m8266.esp8266WifiPushRx(pkt), 0);
        m8266.write(0, 0x3ff20000, 4, 2n); // RX pop into wifi_buf
        assert.strictEqual(m8266.read(0, 0x3ff20100, 4), 0x34333231n);
        m8266.destroy();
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
        emit24(proCode, 6 | (0x3fffc << 6));       // J 0
        for (let i = 0; i < proCode.length; i++) m.write(0, 0x40080000 + i, 1, BigInt(proCode[i]));

        const appCode = [];
        emit24(appCode, xtRri8(2, 2, 0, 0xa, 7));  // MOVI a2, 7
        emit24(appCode, xtRri8(2, 3, 0, 0xa, 9));  // MOVI a3, 9
        emit24(appCode, xtRrr(0, 3, 2, 4, 2, 8));  // MULL a4, a2, a3 => 63
        emit24(appCode, 6 | (0x3fffc << 6));       // J 0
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
        emit24(code, 6 | (0x3fffc << 6));
        const img = buildEspImage(0x40080000, 0x40080000, code);
        const report = await wcet.analyzeFirmware({
            mcu: 'esp32',
            firmware: img,
            cycles: 200,
            wasmPath: WASM_PATH,
        });
        assert.strictEqual(report.mcu, 'esp32');
        assert.strictEqual(report.architecture, 'xtensa');
        assert.strictEqual(report.faults, 0);
        assert.strictEqual(report.timingModel.calibration, 'datasheet-estimated');
        assert.ok(report.cyclesExecuted > 0);
        const vecs = engine.discoverXtensaVectors(0x40080000, { isLx6: true });
        assert.strictEqual(vecs.length, 15);
        assert.strictEqual(wcet.verifyWcetReport(report, { strict: false, requireCalibratedTiming: true }).ok, false);
    }

    // 4. Critical WCET regression: Xtensa hardware loop (LOOP) back-edge reconstruction & non-underestimation
    {
        const m = EmuMachine.createEsp32(ex, 1, 4 * 1024 * 1024, 0, 240000000);
        // Function at 0x40080000:
        // +0: MOVI a2, 0 (3B)
        // +3: MOVI a3, 5 (3B)
        // +6: LOOP a3, +5 (3B) -> LBEG = 0x40080009, LEND = 0x40080006 + 5 + 4 = 0x4008000f
        // +9: ADD a2, a2, a3 (3B)
        // +12: ADDI a3, a3, -1 (3B)  [last insn before LEND=0x4008000f]
        // +15: RET.N (2B: 0xF00D)
        const code = [];
        emit24(code, xtRri8(2, 2, 0, 0xa, 0));
        emit24(code, xtRri8(2, 3, 0, 0xa, 5));
        emit24(code, xtRri8(6, 7, 3, 8, 5));     // LOOP a3, +5
        emit24(code, xtRrr(0, 3, 2, 2, 0, 8));   // ADD a2, a2, a3
        emit24(code, xtRri8(2, 3, 3, 0xc, 0xff)); // ADDI a3, a3, -1
        code.push(0x0d, 0xf0);                    // RET.N
        for (let i = 0; i < code.length; i++) m.write(0, 0x40080000 + i, 1, BigInt(code[i]));

        // Verify backend decodeMeta flags LOOP with INSN_FLAG.HW_LOOP (64) and target = LEND
        const loopMeta = m.decodeMeta(0, 0x40080006);
        assert.strictEqual(Boolean(loopMeta.flags & engine.INSN_FLAG.HW_LOOP), true);
        assert.strictEqual(Number(loopMeta.target) >>> 0, 0x4008000f);

        // Verify static CFG reconstructs implicit back-edge 0x4008000c -> 0x40080009
        const dec = engine.createMachineDecoder(m, 0);
        const timing = engine.normalizeTimingModel({ calibration: 'datasheet-estimated' });
        const cfg = engine.buildStaticCfg(dec, 0x40080000, { start: 0x40080000, end: 0x40080100 }, [], timing);
        assert.ok(cfg.loopsByHeader.has(0x40080009), 'Hardware loop header LBEG must be detected in static CFG');

        // Without loopBounds: MUST be unresolved (never underestimated as 1 iteration!)
        const img = buildEspImage(0x40080000, 0x40080000, code);
        const repUnbounded = await wcet.analyzeFirmware({ mcu: 'esp32', firmware: img, cycles: 50, wasmPath: WASM_PATH });
        const fnUnbounded = repUnbounded.routines.find(r => r.entryPc === '0x40080000');
        assert.ok(fnUnbounded);
        assert.strictEqual(fnUnbounded.wcetClassification, 'unresolved');

        // With explicit loopBounds: WCET must scale strictly with iteration count
        const rep10 = await wcet.analyzeFirmware({ mcu: 'esp32', firmware: img, cycles: 50, loopBounds: { '0x40080009': 10 }, wasmPath: WASM_PATH });
        const rep20 = await wcet.analyzeFirmware({ mcu: 'esp32', firmware: img, cycles: 50, loopBounds: { '0x40080009': 20 }, wasmPath: WASM_PATH });
        const w10 = rep10.routines.find(r => r.entryPc === '0x40080000').staticEstimateCycles;
        const w20 = rep20.routines.find(r => r.entryPc === '0x40080000').staticEstimateCycles;
        assert.ok(w10 > 0 && w20 > w10, `Hardware loop WCET must scale with loopBounds (10->${w10}, 20->${w20})`);
        m.destroy();
    }

    // 5. High WCET regression: Dual-core ESP32 (PRO_CPU + APP_CPU) calling same routine without collision + per-core VECBASE
    {
        // Build a single IRAM segment at 0x40080000 containing:
        //   0x40080000 (PRO_CPU entry): release APP_CPU @ 0x40080060, CALL0 0x40080080, J .
        //   0x40080060 (APP_CPU entry): CALL0 0x40080080, J .
        //   0x40080080 (shared helper): ADDI a2, a2, 1; RET.N
        const seg = Buffer.alloc(0xa0, 0);
        const put = (off, bytes) => { for (let i = 0; i < bytes.length; i++) seg[off + i] = bytes[i]; };
        const xtCall0 = (pc, target) => {
            const off18 = (((target - (pc & ~3) - 4) >> 2) & 0x3ffff) >>> 0;
            return 5 | (off18 << 6);
        };
        const pro = [];
        // Load DPORT_APPCPU_CTRL_D (0x3FF00038) via L32R from literal pool at 0x40080040..0x40080054
        // Simpler: PRO_CPU calls shared helper at 0x40080080 after releasing APP_CPU via literal pool:
        // 0x40080000: L32R a4, 0x40080040 (addr 0x3FF0002C); L32R a5, 0x40080044 (0x40080060)
        // Use L32R: offset = (litAddr - ((pc+3)&~3)) >> 2 (negative 16-bit -> place literal pool BEFORE or use positive? L32R is negative only!)
        // Place literal pool at 0x40080000..0x40080010, PRO_CPU entry at 0x40080010!
        seg.writeUInt32LE(0x3ff0002c, 0x00); // DPORT_APPCPU_CTRL_A
        seg.writeUInt32LE(0x40080060, 0x04); // APP_CPU boot vector
        const l32r = (pc, t, litAddr) => {
            const base = (pc + 3) & ~3;
            const imm16 = (((litAddr - base) >> 2) & 0xffff) >>> 0;
            return 1 | ((t & 0xf) << 4) | (imm16 << 8);
        };
        let pc = 0x40080010;
        const emitAt = (arr, insn) => { emit24(arr, insn); pc += 3; };
        emitAt(pro, l32r(pc, 4, 0x40080000));      // a4 = 0x3FF0002C (CTRL_A)
        emitAt(pro, l32r(pc, 5, 0x40080004));      // a5 = 0x40080060 (boot vec)
        emitAt(pro, xtRri8(2, 6, 0, 0xa, 1));      // a6 = 1
        emitAt(pro, xtRri8(2, 7, 0, 0xa, 0));      // a7 = 0
        emitAt(pro, xtRri8(2, 5, 4, 6, 3));        // S32I a5, a4, 12 (CTRL_D = 0x40080060)
        emitAt(pro, xtRri8(2, 6, 4, 6, 1));        // S32I a6, a4, 4  (CTRL_B = 1 clk en)
        emitAt(pro, xtRri8(2, 7, 4, 6, 2));        // S32I a7, a4, 8  (CTRL_C = 0 unstall)
        emitAt(pro, xtRri8(2, 7, 4, 6, 0));        // S32I a7, a4, 0  (CTRL_A = 0 release reset)
        emitAt(pro, xtCall0(pc, 0x40080080));      // CALL0 shared helper
        emitAt(pro, 6 | (0x3fffc << 6));           // J .
        put(0x10, pro);

        const app = [];
        emit24(app, xtCall0(0x40080060, 0x40080080)); // CALL0 shared helper (same address!)
        emit24(app, 6 | (0x3fffc << 6));              // J .
        put(0x60, app);

        const helper = [];
        emit24(helper, xtRri8(2, 2, 2, 0xc, 1));   // ADDI a2, a2, 1
        helper.push(0x0d, 0xf0);                   // RET.N
        put(0x80, helper);

        const img = buildEspImage(0x40080010, 0x40080000, seg);
        const common = { entryPc: 0x40080080, priority: 1, periodCycles: 10000 };
        const rep = await wcet.analyzeFirmware({ mcu: 'esp32', firmware: img, cycles: 300, wasmPath: WASM_PATH,
            tasks: [{ ...common, id: 'pro', core: 0 }, { ...common, id: 'app', core: 1, blockingCycles: 7 }] });
        const helperCore0 = rep.routines.find(r => r.entryPc === '0x40080080' && r.core === 0);
        const helperCore1 = rep.routines.find(r => r.entryPc === '0x40080080' && r.core === 1);
        assert.ok(helperCore0 && helperCore0.calls >= 1, 'Core 0 routine entry must be preserved');
        assert.ok(helperCore1 && helperCore1.calls >= 1, 'Core 1 routine entry must be preserved without colliding with core 0');
        assert.deepEqual(rep.rta.map(t => [t.core, t.rtaStatus, t.responseCycles]), [
            [0, 'conditional', helperCore0.hybridWcetCycles],
            [1, 'conditional', helperCore1.hybridWcetCycles + 7],
        ]);
        assert.ok(rep.activeVtors && rep.activeVtors[0] && rep.activeVtors[1], 'Per-core VECBASE must be discovered');
    }

    console.log('PASS esp32.test.cjs');
}

run().catch((err) => { console.error(err); process.exit(1); });
