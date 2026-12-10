'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const { analyzeFirmware, computeResponseTimeAnalysis, formatWcetReport } = require('../scripts/wcet.cjs');

test('WCET analyzer auto-detects routines, ISRs, loop bounds, and indirect BLX edges', async () => {
    // Minimal Cortex-M0+ firmware image (STM32C011):
    //   0x00: SP = 0x20001800, 0x04: Reset = 0x08000041, 0x3C: SysTick = 0x08000081
    //   0x40 (Reset):
    //     MOVS R0, #5   (2005); BL 0x60  (F000 F80E) -> calls worker (5 iters)
    //     MOVS R0, #12  (200C); LDR R4, =0x08000061 (via MOVS/ADDS or BLX)
    //     For simplicity: BL 0x60 again (12 iters), then BLX R4 to 0x70, then B .
    //   0x60 (worker: loops R0 times, returns via BX LR):
    //     SUBS R0, #1 (3801); BNE 0x60 (D1FD); BX LR (4770)
    //   0x70 (indirect target):
    //     ADDS R1, #1 (3101); BX LR (4770)
    //   0x80 (SysTick ISR):
    //     ADDS R2, #1 (3201); BX LR (4770)
    const image = Buffer.alloc(256, 0);
    image.writeUInt32LE(0x20001800, 0x00);
    image.writeUInt32LE(0x08000041, 0x04);
    image.writeUInt32LE(0x08000081, 0x3c);

    // 0x40: MOVS R0, #5 (2005)
    // 0x42: BL +0x1A -> 0x42 + 4 + 0x1A = 0x60 -> hw1=F000, hw2=F80D
    // 0x46: MOVS R0, #12 (200C)
    // 0x48: BL +0x14 -> 0x48 + 4 + 0x14 = 0x60 -> hw1=F000, hw2=F80A
    // 0x4C: BLX R4 (47A0)
    // 0x4E: B . (E7FE)
    image.writeUInt16LE(0x2005, 0x40);
    image.writeUInt16LE(0xf000, 0x42);
    image.writeUInt16LE(0xf80d, 0x44);
    image.writeUInt16LE(0x200c, 0x46);
    image.writeUInt16LE(0xf000, 0x48);
    image.writeUInt16LE(0xf80a, 0x4a);
    image.writeUInt16LE(0x47a0, 0x4c);
    image.writeUInt16LE(0xe7fe, 0x4e);

    // 0x60: SUBS R0, #1 (3801); BNE 0x60 (D1FD); BX LR (4770)
    image.writeUInt16LE(0x3801, 0x60);
    image.writeUInt16LE(0xd1fd, 0x62);
    image.writeUInt16LE(0x4770, 0x64);

    // 0x70: ADDS R1, #1 (3101); BX LR (4770)
    image.writeUInt16LE(0x3101, 0x70);
    image.writeUInt16LE(0x4770, 0x72);

    // 0x80 (SysTick ISR): ADDS R2, #1 (3201); BX LR (4770)
    image.writeUInt16LE(0x3201, 0x80);
    image.writeUInt16LE(0x4770, 0x82);

    const report = await analyzeFirmware({
        firmware: image,
        mcu: 'stm32c011',
        clockHz: 48000000,
        cycles: 400,
        deadlineUs: 500,
        beforeRun(ex, handle) {
            ex.cortex_emu_set_reg(handle, 4, 0x08000071); // indirect BLX target
            ex.cortex_emu_write32(handle, 0xe000e014, 150); // SysTick reload
            ex.cortex_emu_write32(handle, 0xe000e018, 0);
            ex.cortex_emu_write32(handle, 0xe000e010, 7);
        },
    });

    assert.equal(report.faults, 0);
    assert.equal(report.vectorsDetected, 2);

    const worker = report.routines.find(r => r.entryPc === '0x8000060');
    assert.ok(worker, 'worker routine detected');
    assert.equal(worker.calls, 2);
    assert.ok(worker.wcetCycles > worker.bcetCycles, 'WCET > BCET across 5-iter and 12-iter calls');

    const indirectTarget = report.routines.find(r => r.entryPc === '0x8000070');
    assert.ok(indirectTarget, 'indirect BLX target routine detected');
    assert.equal(indirectTarget.calls, 1);

    const systick = report.routines.find(r => r.exception === 15);
    assert.ok(systick && systick.isIsr, 'SysTick ISR detected');
    assert.ok(systick.calls >= 1);

    const loop = report.loops.find(l => l.headerPc === '0x8000060' && l.branchPc === '0x8000062');
    assert.ok(loop, 'worker loop back-edge detected');
    assert.equal(loop.executions, 2);
    assert.equal(loop.minIters, 5);
    assert.equal(loop.maxIters, 12);
    assert.equal(loop.totalIters, 17);

    const edge = report.indirectEdges.find(e => e.srcPc === '0x800004c' && e.dstPc === '0x8000070');
    assert.ok(edge && edge.count === 1, 'BLX R4 indirect edge captured');

    const md = formatWcetReport(report);
    assert.match(md, /Auto-Detected Routines & ISRs/);
    assert.match(md, /Auto-Detected Loops/);
});

test('Response-Time Analysis computes exact fixed-priority preemption bounds', () => {
    const rta = computeResponseTimeAnalysis([
        { id: 'high_isr', priority: 0, wcetCycles: 200, periodCycles: 1000 },
        { id: 'mid_isr', priority: 1, wcetCycles: 300, periodCycles: 2000 },
        { id: 'low_isr', priority: 2, wcetCycles: 600, periodCycles: 5000 },
    ]);
    assert.equal(rta[0].responseCycles, 200);
    assert.equal(rta[1].responseCycles, 500);
    // 600 + ceil(600/1000)*200 + ceil(600/2000)*300 = 1100
    // 600 + ceil(1100/1000)*200 + ceil(1100/2000)*300 = 600 + 400 + 300 = 1300
    assert.equal(rta[2].responseCycles, 1300);
    assert.ok(rta.every(t => t.schedulable));
});
