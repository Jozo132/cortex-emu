'use strict';
const { test } = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const { analyzeFirmware, formatWcetReport, verifyWcetReport } = require('../scripts/wcet.cjs');

test('BL2028N instruction RAM scenarios replay measured windows and holdouts', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const evidence = require('../coverage/bl2028n-timing.json');
    const base = 0x3fe000;
    const run = (kind, column, first) => {
        const m = EmuMachine.createBl2028n(e, evidence.clock.assumedCoreHz, base);
        try {
            m.setBl2028nTiming(first ? 'first-pass' : 'warm');
            const stride = kind === 'stride';
            const pair = kind === 'mixed' || kind === 'revorder';
            const burst = kind === 'burst';
            const iterations = burst ? 1024 : 4096;
            const source = [0, 0x401900, 0x10000, stride || pair ? base : 0x802800][column];
            m.writeRegister(0, 0, BigInt(source));
            m.writeRegister(0, 1, BigInt(iterations));
            m.writeRegister(0, 2, 0x802800n);
            const words = [];
            if (column === 0) {
                if (burst) words.push(...Array(8).fill(0xe2833001)); // ADD r3,r3,#1
            } else {
                if (kind === 'revorder') words.push(0xe5924000);
                words.push(...Array(burst ? 4 : 1).fill(stride ? 0xe4903004 : 0xe5903000));
                if (kind === 'mixed') words.push(0xe5924000);
            }
            words.push(0xe2511001, 0x1a000000 | ((-words.length - 3) & 0xffffff));
            words.forEach((op, i) => m.write(0, base + i * 4, 4, BigInt(op)));
            for (let i = 0; i < iterations * words.length; i++) assert.equal(m.step().fault, 0);
            assert.equal(m.readRegister(0, 1), 0n);
            // The empty loop identifies 49 cycles of bracket overhead, including
            // the final untaken branch correction. Compare only whole windows.
            return (Number(m.time()) + 49) * evidence.clock.nominalTimerHz / evidence.clock.assumedCoreHz;
        } finally { m.destroy(); }
    };
    for (const set of [evidence.calibration, evidence.validation]) {
        for (const [kind, columns] of Object.entries(set)) {
            for (const [column, [first, min, max]] of columns.entries()) {
                const cold = run(kind, column, true);
                const hot = run(kind, column, false);
                const tolerance = kind === 'stride' && column === 2 ? 200 : 2;
                assert.ok(Math.abs(cold - first) <= tolerance, kind + ' first pass ' + column + ' ' + cold);
                assert.ok(hot >= min - 2 && hot <= max + 2, kind + ' repeat ' + column + ' ' + hot);
            }
        }
    }
});

test('BL2028N conditional WCET charges the first fixed flash delay once per activation', async () => {
    const firmware = Buffer.alloc(56);
    [0xeb000000, 0xeafffffe, 0xe3a00801, 0xe3a01a01, 0xe5902000, 0xe2511001, 0x1afffffc, 0xe12fff1e,
        0xe3a00801, 0xe3a01b01, 0xe5902000, 0xe2511001, 0x1afffffc, 0xe12fff1e]
        .forEach((word, i) => firmware.writeUInt32LE(word, i * 4));
    const args = { mcu: 'bl2028n', firmware, loopBounds: { '0x3fe010': 4096, '0x3fe028': 1024 },
        tasks: [{ id: 'flash', entryPc: 0x3fe008, periodCycles: 80000, priority: 0 },
            { id: 'low', entryPc: 0x3fe020, periodCycles: 1600000, priority: 1 }],
        timingModel: { bl2028nScenario: 'first-pass', bl2028nDataScope: 'fixed-flash' } };
    const cold = await analyzeFirmware(args);
    assert.equal(cold.routines[0].measuredWcetCycles, 24845);
    assert.equal(cold.rta[0].responseCycles, 28941);
    assert.equal(cold.rta[0].rtaStatus, 'conditional');
    assert.equal(cold.rta[1].responseCycles, 36378);
    assert.equal(cold.rta[1].rtaStatus, 'conditional');
    const unbounded = await analyzeFirmware({ ...args, loopBounds: { '0x3fe028': 1024 } });
    assert.equal(unbounded.rta[1].responseCycles, null);
    const warm = await analyzeFirmware({ ...args, timingModel: { ...args.timingModel, bl2028nScenario: 'warm' } });
    assert.equal(warm.rta[0].responseCycles, 28675);
    await assert.rejects(analyzeFirmware({ ...args, clockHz: 120000000 }), /80 MHz/);
    await assert.rejects(analyzeFirmware({ ...args, loadAddress: 0x10000 }), /Invalid BL2028N/);
});

test('BL2028N RTA requires a bounded ARM routine and includes fetch stalls', async () => {
    const firmware = Buffer.alloc(24);
    // BL, park, MOV r0,#4, SUBS, BNE, BX LR
    [0xeb000000, 0xeafffffe, 0xe3a00004, 0xe2500001, 0x1afffffd, 0xe12fff1e]
        .forEach((word, i) => firmware.writeUInt32LE(word, i * 4));
    const options = { mcu: 'bl2028n', firmware, timingModel: { flashWaitStates: 1 },
        tasks: [{ id: 'loop', entryPc: 0x10008, periodCycles: 100, priority: 0 }] };
    const bounded = await analyzeFirmware({ ...options, loopBounds: { '0x1000c': 4 } });
    assert.equal(bounded.cyclesExecuted, 36);
    assert.equal(bounded.rta[0].responseCycles, 28);
    assert.equal(bounded.rta[0].rtaStatus, 'conditional');
    assert.equal((await analyzeFirmware(options)).routines[0].wcetClassification, 'unresolved');
    const truncated = await analyzeFirmware({ ...options, cycles: 1, loopBounds: { '0x1000c': 4 } });
    assert.equal(truncated.faults, 0);
    assert.equal(truncated.rta[0].responseCycles, null);
    assert.equal(truncated.routines[0].hybridWcetCycles, null);
    assert.ok(truncated.validationErrors.some(error => error.kind === 'execution-budget'));
    firmware.writeUInt32LE(0xffffffff, 8);
    const fault = await analyzeFirmware(options);
    assert.equal(fault.faults, 1);
    assert.equal(fault.rta[0].responseCycles, null);
});

test('BL2028N timing rejects interrupt waits, self-vectoring SVC and conditional self-loops', async () => {
    for (const [op, kind] of [[0xee070f90, 'unbounded-event'], [0xef000000, 'unbounded-event'],
        [0x1afffffe, 'unbounded-control-flow']]) {
        const firmware = Buffer.alloc(20);
        firmware.writeUInt32LE(op, 8);
        firmware.writeUInt32LE(0xeafffffe, 12);
        firmware.writeUInt32LE(0xe12fff1e, 16);
        const report = await analyzeFirmware({ mcu: 'bl2028n', firmware, loadAddress: 0, entryPc: 8,
            tasks: [{ id: 'worker', entryPc: 16, periodCycles: 100, priority: 0 }] });
        assert.ok(report.validationErrors.some(error => error.kind === kind));
        assert.equal(report.rta[0].responseCycles, null);
        assert.equal(report.faults, 0);
    }
});

test('BL2028N reads P23 and conditionally transmits on UART2 under configured bus stalls', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const m = EmuMachine.createBl2028n(e, 120000000, 0x10000);
    try {
        assert.equal(e.emu_bl2028n_inputs(m.handle, 1 << 23), 0);
        assert.equal(m.read(0, 0x80285c, 4), 0x69n);
        for (const [i, word] of [0xe5901000, 0xe2111001, 0x15821000, 0xe5934000].entries()) {
            assert.equal(m.write(0, 0x10000 + i * 4, 4, BigInt(word)), 0);
        }
        m.writeRegister(0, 0, 0x80285cn);
        m.writeRegister(0, 2, 0x80220cn);
        m.writeRegister(0, 3, 0x400000n);
        m.setBusTiming({ flashWaitStates: 1, sramWaitStates: 2, mmioWaitStates: 5, dmaContentionCycles: 3 });
        assert.deepEqual(Array.from({ length: 4 }, () => m.step().cycles), [12n, 2n, 11n, 9n]);
        assert.equal(m.bl2028nTx(1), 0x101);
        m.setBl2028nInputs(1 << 7);
        assert.equal(m.read(0, 0x80281c, 4) & 1n, 1n);
        assert.equal(m.bl2028nOutputs(), 0);
        assert.equal(m.write(0, 0x802818, 4, 0x02n), 0); // P6 output high
        assert.equal(m.bl2028nOutputs(), 1 << 6);
        assert.equal(m.bl2028nWatchdogResets(), 0);
        // Arm 1 ms WDT and run past 1 ms at 120 MHz (120,000 cycles) -> resets CPU and GPIO outputs.
        assert.equal(m.write(0, 0x10000, 4, 0xeafffffen), 0); // B .
        m.writeRegister(0, 15, 0x10000n);
        m.writeRegister(0, 5, 0x12345678n);
        assert.equal(m.write(0, 0x802008, 4, m.read(0, 0x802008, 4) & ~0x100n), 0);
        assert.equal(m.write(0, 0x802900, 4, 0x5a0001n), 0);
        assert.equal(m.write(0, 0x802900, 4, 0xa50001n), 0);
        assert.equal(m.run(m.time() + 130000n), 0);
        assert.equal(m.bl2028nWatchdogResets(), 1);
        assert.equal(m.readRegister(0, 5), 0n);
        assert.equal(m.bl2028nOutputs(), 0);
        assert.equal(m.read(0, 0x80281c, 4) & 1n, 1n);
    } finally { m.destroy(); }
});

test('ARM multiply and accumulate agree with seeded BigInt products and NZCV', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const m = EmuMachine.createBl2028n(e, 80000000, 0x10000);
    let seed = 0x7231c;
    const random = () => BigInt(seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0);
    try {
        const mode = m.readRegister(0, 16) & 0x0fffffffn;
        for (const opcode of [0xe0030190, 0xe0232190, 0xe0832190, 0xe0a32190, 0xe0c32190, 0xe0e32190]) {
            const wide = !!(opcode & 0x800000);
            const signed = !!(opcode & 0x400000);
            const bits = wide ? 64 : 32;
            for (let i = 0; i < 512; i++) {
                const regs = [i < 2 ? 0n : random(), random(), random(), random()];
                regs.forEach((value, j) => m.writeRegister(0, j, value));
                m.writeRegister(0, 16, mode | 0x70000000n);
                m.writeRegister(0, 15, 0x10000n);
                m.write(0, 0x10000, 4, BigInt(opcode + (i % 2) * 0x100000));
                const operand = x => signed ? BigInt.asIntN(32, x) : x;
                const acc = opcode & 0x200000 ? regs[2] + (regs[3] << 32n) : 0n;
                const result = BigInt.asUintN(bits, operand(regs[0]) * operand(regs[1]) + acc);
                assert.equal(m.step().fault, 0);
                assert.equal(m.readRegister(0, 3), wide ? result >> 32n : result);
                assert.equal(m.readRegister(0, 2), wide ? BigInt.asUintN(32, result) : regs[2]);
                const nz = result === 0n ? 4n : BigInt.asIntN(bits, result) < 0n ? 8n : 0n;
                assert.equal(m.readRegister(0, 16) >> 28n, i % 2 ? nz | 3n : 7n);
            }
        }
    } finally { m.destroy(); }
});

test('BL2028N timer banks track elapsed cycles across seeded load stalls and rollovers', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    let seed = 0x20521029;
    const random = n => (seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) % n;
    for (let trial = 0; trial < 64; trial++) {
        const m = EmuMachine.createBl2028n(e, 80000000, 0x10000);
        const write = (address, value) => assert.equal(m.write(0, address, 4, BigInt(value)), 0);
        const read = address => Number(m.read(0, address, 4));
        try {
            write(0x10000, 0xe5901000); // LDR r1,[r0]
            write(0x10004, 0xeafffffd); // B back to LDR
            m.writeRegister(0, 0, 0x802800n);
            m.setBusTiming({ flashWaitStates: random(5), mmioWaitStates: random(32),
                sramWaitStates: 0, dmaContentionCycles: random(1024) });
            const banks = [26000000, 32000].map((hz, index) => {
                const base = 0x802a00 + index * 64;
                const divisor = 1 + ((trial + index) % 8);
                const periods = Array.from({ length: 3 }, () => 1 + random(index ? 12 : 4096));
                periods.forEach((period, i) => write(base + i * 4, period));
                const control = 7 | ((divisor - 1) << 3);
                write(base + 12, control);
                return { base, hz, divisor, periods, control };
            });
            for (let i = 0; i < 512; i++) assert.equal(m.step().fault, 0);
            for (const { base, hz, divisor, periods, control } of banks) {
                const ticks = Math.floor(Number(m.time()) * hz / (80000000 * divisor));
                let flags = 0;
                periods.forEach((period, i) => {
                    write(base + 16, 1 | (i << 2));
                    assert.equal(read(base + 20), ticks % period);
                    if (ticks >= period) flags |= 128 << i;
                });
                assert.equal(read(base + 12), control | flags);
                write(base + 12, control | flags);
                assert.equal(read(base + 12), control);
            }
        } finally { m.destroy(); }
    }
});

test('BL2028N timer clock and capture latency replay the CUCO-Z6-N holdout', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const { timerBanks } = require('../coverage/bl2028n-timing.json');
    for (const profile of ['nominal', 'cuco-z6-n']) {
        // A slower host clock shortens the parked run without changing either
        // peripheral clock. Check the actual snapshot time after step rounding.
        const clockHz = 2600000;
        const m = EmuMachine.createBl2028n(e, clockHz, 0);
        const write = (address, value) => assert.equal(m.write(0, address, 4, BigInt(value)), 0);
        const read = address => Number(m.read(0, address, 4));
        try {
            assert.throws(() => m.setBl2028nTimerProfile('unknown'), RangeError);
            m.setBl2028nTimerProfile(profile);
            write(0, 0xeafffffe); // park while the two timer banks advance
            write(0x802008, 0);
            for (const base of [0x802a00, 0x802a40]) {
                write(base, 0xffffffff);
                write(base + 12, 1);
            }
            const { fastTicks, slowTicks } = timerBanks.holdout;
            const target = BigInt(Math.round(fastTicks * clockHz / 26000000));
            assert.equal(m.run(target), 0);
            const snapshotTime = Number(m.time());
            write(0x802a10, 1);
            write(0x802a50, 1);
            const delayed = profile === 'cuco-z6-n';
            assert.equal(read(0x802a50), delayed ? 1 : 0);
            if (delayed) assert.equal(read(0x802a54), 0);
            assert.equal(m.run(target + 8000n), 0);
            assert.equal(read(0x802a50), 0);
            assert.equal(read(0x802a14), snapshotTime * 10 + (delayed ? 2 : 0));
            const observed = read(0x802a54) - (delayed ? 2 : 0);
            const error = Math.abs(observed - slowTicks) / slowTicks;
            if (delayed) assert.ok(error < 0.0003, 'holdout clock error ' + error);
            else assert.ok(error > 0.1, 'nominal clock must reproduce the mismatch');
            assert.equal(m.bl2028nTimerAccesses(), 3);
        } finally { m.destroy(); }
    }
});

test('BL2028N timer polls cannot produce a silicon WCET or schedulability claim', async () => {
    // Ungate both banks before calling the function that polls TIM3_READ_CTL.
    const words = [0xe59f002c, 0xe3a01000, 0xe5801000, 0xeb000000, 0xeafffffe,
        0xe59f0014, 0xe3a01001, 0xe5801000, 0xe5902000, 0xe3120001, 0x1afffffc,
        0xe12fff1e, 0x802a50, 0x802008];
    const firmware = Buffer.alloc(words.length * 4);
    words.forEach((word, i) => firmware.writeUInt32LE(word, i * 4));
    const options = { mcu: 'bl2028n', firmware, loopBounds: { '0x3fe020': 2000 },
        tasks: [{ id: 'poll', entryPc: 0x3fe014, periodCycles: 80000, priority: 0 }] };
    for (const profile of ['nominal', 'cuco-z6-n']) {
        const report = await analyzeFirmware({ ...options, timingModel: {
            bl2028nScenario: 'warm', bl2028nDataScope: 'mmio', bl2028nTimerProfile: profile,
        } });
        assert.equal(report.faults, 0);
        assert.equal(report.timingModel.bl2028nTimerAccessMask, 2);
        assert.equal(report.timingModel.bl2028nTimerProfile, profile);
        assert.ok(report.routines[0].unresolvedReasons.some(error => error.kind === 'unqualified-timer'));
        assert.equal(verifyWcetReport(report, { strict: true }).verdict, 'INCONCLUSIVE');
        assert.match(formatWcetReport(report), /Timer access observed/);
        assert.equal(report.routines[0].wcetClassification, 'unresolved');
        assert.equal(report.routines[0].hybridWcetCycles, null);
        assert.equal(report.rta[0].responseCycles, null);
        assert.equal(report.rta[0].schedulable, false);
        assert.equal(report.rta[0].rtaStatus, 'unresolved-wcet');
        assert.equal(report.cyclesExecuted > 5000, profile === 'cuco-z6-n');
    }
});

test('BL2028N separates physical flash transactions from instruction records', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const m = EmuMachine.createBl2028n(e, 80000000, 32);
    try {
        const image = Buffer.alloc(0x400000, 0xff);
        image.writeUInt16LE(0x1234, 32);
        image.writeUInt32LE(0xe3a0002a, 34); // MOV r0,#42
        assert.throws(() => m.loadBl2028nFlash(image.subarray(1)), /4 MiB/);
        m.loadBl2028nFlash(image);
        image.fill(0);
        assert.equal(m.write(0, 0x802480, 4, 1n), 0);
        assert.equal(m.supplyBl2028nRandom(0xfedcba98), true);
        assert.equal(m.supplyBl2028nRandom(1), false);
        assert.equal(m.read(0, 0x802484, 4), 0xfedcba98n);
        assert.throws(() => m.read(0, 0x802484, 4));
        assert.notEqual(m.write(0, 32, 4, 0n), 0);
        assert.equal(m.step().fault, 0);
        assert.equal(m.readRegister(0, 0), 42n);
        const command = word => m.write(0, 0x803000, 4, word);
        assert.equal(command(0x34000000n), 0);
        assert.equal(m.read(0, 0x803010, 4), 0xc84016n);
        assert.equal(command(0x25000020n), 0);
        assert.equal(m.read(0, 0x803008, 4), 0x002a1234n);
        for (let i = 1; i < 8; i++) m.read(0, 0x803008, 4);
        assert.throws(() => m.read(0, 0x803008, 4));
        assert.notEqual(command(0x253fffe1n), 0);
        assert.notEqual(command(0x30000000n), 0);
    } finally { m.destroy(); }
});

test('BL0942 addressed UART2 configuration requires unlock and valid checksum', async () => {
    const { EmuMachine } = await import('../wasm/emu_machine.mjs');
    const { instance } = await WebAssembly.instantiate(fs.readFileSync(require.resolve('../wasm/dist/cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const m = EmuMachine.createBl2028n(e, 80000000, 0);
    try {
        m.setBl0942(1, 1, new Uint8Array(21));
        m.write(0, 0x802200, 4, 3n);
        const send = (...bytes) => bytes.forEach(b => assert.equal(m.write(0, 0x80220c, 4, BigInt(b)), 0));
        send(0x59, 0xaa);
        assert.equal(m.read(0, 0x802208, 4), 0x1a0000n);
        m.write(0, 0x802800, 4, 0x78n);
        m.write(0, 0x802804, 4, 0x78n);
        const mode = () => {
            send(0x59, 0x19);
            return Array.from({ length: 4 }, () => Number(m.read(0, 0x80220c, 4)) >> 8);
        };
        send(0xa9, 0x19, 7, 0, 0, 0x36);
        assert.deepEqual(mode(), [0, 0, 0, 0x8d]);
        send(0xa9, 0x1d, 0x55, 0, 0, 0xe4);
        send(0xa9, 0x19, 7, 0, 0, 0);
        assert.deepEqual(mode(), [0, 0, 0, 0x8d]);
        send(0xa9, 0x19, 7, 0, 0, 0x36);
        assert.deepEqual(mode(), [7, 0, 0, 0x86]);
        m.setBl0942(1, 1, null);
        send(0x59, 0xaa);
        assert.equal(m.read(0, 0x802208, 4), 0x1a0000n);
    } finally { m.destroy(); }
});

test('BL2028N WCET/RTA halts and rejects powered-down subsystems, RO MIB writes, and MPB hole/RXSTAT writes', async () => {
    const cases = [
        // Read BLE XVR (0x0080b440) while BLE power domain is down -> AHB bus halt
        { name: 'ble-powered-down', words: [0xeb000000, 0xeafffffe, 0xe59f0004, 0xe5901000, 0xe12fff1e, 0x0080b440] },
        // Read Modem NXVERSION (0x01000000) while Modem power domain is down -> AHB bus halt
        { name: 'modem-powered-down', words: [0xeb000000, 0xeafffffe, 0xe59f0004, 0xe5901000, 0xe12fff1e, 0x01000000] },
        // Read Wi-Fi MAC (0xc0000000) while MAC power domain is down -> AHB bus halt
        { name: 'mac-powered-down', words: [0xeb000000, 0xeafffffe, 0xe59f0004, 0xe5901000, 0xe12fff1e, 0xc0000000] },
        // Wake MAC, then write RO MAC MIB counter (0xc0000b70) -> AHB bus halt
        { name: 'ro-mib-write', words: [0xeb000000, 0xeafffffe, 0xe59f0010, 0xe59f1010, 0xe5801000, 0xe59f000c, 0xe5801000, 0xe12fff1e, 0x0080010c, 0x00010001, 0xc0000b70] },
        // Wake Modem, then write MPB RO RXSTAT0 (0x01060020) -> AHB bus halt
        { name: 'mpb-rxstat-write', words: [0xeb000000, 0xeafffffe, 0xe59f0010, 0xe59f1010, 0xe5801000, 0xe59f000c, 0xe5801000, 0xe12fff1e, 0x0080010c, 0x00010001, 0x01060020] },
    ];
    for (const c of cases) {
        const firmware = Buffer.alloc(c.words.length * 4);
        c.words.forEach((w, i) => firmware.writeUInt32LE(w >>> 0, i * 4));
        const report = await analyzeFirmware({
            mcu: 'bl2028n', firmware, loadAddress: 0x3f8000, entryPc: 0x3f8000,
            tasks: [{ id: c.name, entryPc: 0x3f8008, periodCycles: 10000, priority: 0 }],
            timingModel: { bl2028nScenario: 'warm', bl2028nDataScope: 'mmio' },
        });
        assert.equal(report.faults, 1, c.name + ' must halt/fault');
        assert.ok(report.validationErrors.some(e => e.kind === 'execution-fault'), c.name + ' must record execution-fault');
        assert.equal(report.rta[0].responseCycles, null, c.name + ' must not produce an RTA bound');
        assert.equal(report.rta[0].schedulable, false, c.name + ' must not be schedulable');
    }
});

test('BL2028N predictable Thumb-1 ITCM WCET and multi-task fixed-priority RTA with MMIO/SRAM scopes', async () => {
    // Thumb-1 harness at 0x3f8000 (entryPc = 0x3f8001):
    //   0x3f8000: BL task_hi (0x3f800c)   [f000 f804]
    //   0x3f8004: BL task_lo (0x3f801a)   [f000 f809]
    //   0x3f8008: B . (0xe7fe)            [e7fe]
    //   0x3f800a: NOP                     [46c0]
    //   0x3f800c (task_hi): MOVS r0,#4; LDR r1,[pc,#20] (=0x802800); loop: LDR r2,[r1,#0]; SUBS r0,#1; BNE loop; BX lr
    //   0x3f801a (task_lo): MOVS r0,#6; LDR r1,[pc,#12] (=0x400000); loop: LDR r2,[r1,#0]; SUBS r0,#1; BNE loop; BX lr
    //   0x3f8028: .word 0x00802800
    //   0x3f802c: .word 0x00400000
    const halfwords = [
        0xf000, 0xf804, // 0x3f8000: BL 0x3f800c
        0xf000, 0xf809, // 0x3f8004: BL 0x3f801a
        0xe7fe,         // 0x3f8008: B . (Thumb park)
        0x46c0,         // 0x3f800a: NOP
        0x2004,         // 0x3f800c: MOVS r0, #4
        0x4906,         // 0x3f800e: LDR r1, [pc, #24] -> ((0x3f800e+4)&~3)+24 = 0x3f8028
        0x680a,         // 0x3f8010: LDR r2, [r1, #0]  (GPIO MMIO, 6 cyc)
        0x3801,         // 0x3f8012: SUBS r0, #1
        0xd1fc,         // 0x3f8014: BNE 0x3f8010
        0x4770,         // 0x3f8016: BX lr
        0x46c0,         // 0x3f8018: NOP
        0x2006,         // 0x3f801a: MOVS r0, #6
        0x4903,         // 0x3f801c: LDR r1, [pc, #12] -> ((0x3f801c+4)&~3)+12 = 0x3f802c
        0x680a,         // 0x3f801e: LDR r2, [r1, #0]  (DTCM SRAM, 1 cyc)
        0x3801,         // 0x3f8020: SUBS r0, #1
        0xd1fc,         // 0x3f8022: BNE 0x3f801e
        0x4770,         // 0x3f8024: BX lr
        0x46c0,         // 0x3f8026: NOP
        0x2800, 0x0080, // 0x3f8028: 0x00802800
        0x0000, 0x0040, // 0x3f802c: 0x00400000
    ];
    const firmware = Buffer.alloc(halfwords.length * 2);
    halfwords.forEach((hw, i) => firmware.writeUInt16LE(hw, i * 2));
    const report = await analyzeFirmware({
        mcu: 'bl2028n', firmware, loadAddress: 0x3f8000, entryPc: 0x3f8001,
        loopBounds: { '0x3f8010': 4, '0x3f801e': 6 },
        tasks: [
            { id: 'hi_mmio', entryPc: 0x3f800c, periodCycles: 200, deadlineCycles: 120, blockingCycles: 10, priority: 0 },
            { id: 'lo_sram', entryPc: 0x3f801a, periodCycles: 400, deadlineCycles: 250, priority: 1 },
        ],
        timingModel: { bl2028nScenario: 'warm', bl2028nDataScope: 'mmio' },
    });
    assert.equal(report.faults, 0);
    assert.deepEqual(report.validationErrors, []);
    const hi = report.rta.find(r => r.id === 'hi_mmio');
    const lo = report.rta.find(r => r.id === 'lo_sram');
    assert.equal(hi.rtaStatus, 'conditional');
    assert.equal(lo.rtaStatus, 'conditional');
    assert.equal(hi.schedulable, true);
    assert.equal(lo.schedulable, true);
    assert.ok(hi.wcetCycles > 0 && lo.wcetCycles > 0);
    assert.equal(hi.responseCycles, hi.wcetCycles + 10);
    assert.equal(lo.responseCycles, lo.wcetCycles + hi.wcetCycles);
    // Tight deadline miss must deterministically flag schedulable === false
    const tight = await analyzeFirmware({
        mcu: 'bl2028n', firmware, loadAddress: 0x3f8000, entryPc: 0x3f8001,
        loopBounds: { '0x3f8010': 4, '0x3f801e': 6 },
        tasks: [
            { id: 'hi_mmio', entryPc: 0x3f800c, periodCycles: 200, deadlineCycles: 120, priority: 0 },
            { id: 'lo_sram', entryPc: 0x3f801a, periodCycles: 400, deadlineCycles: 20, priority: 1 },
        ],
        timingModel: { bl2028nScenario: 'warm', bl2028nDataScope: 'mmio' },
    });
    assert.equal(tight.rta.find(r => r.id === 'lo_sram').schedulable, false);
});
