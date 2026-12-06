'use strict';

const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const test = require('node:test');

function command(program, args, options) {
    const result = spawnSync(program, args, { ...options, timeout: 30000 });
    if (result.error) throw result.error;
    assert.equal(result.status, 0, `${program}: ${String(result.stderr)}`);
    return result.stdout;
}

test('dual signed multiply forms agree with QEMU M4 and M7', async () => {
    let seed = 0xbb67ae85;
    const next = () => { seed ^= seed << 13; seed ^= seed >>> 17; seed ^= seed << 5; return seed >>> 0; };
    const vectors = [];
    for (const [prefix, opcode] of [['smlad', 0xfb20], ['smlsd', 0xfb40], ['smuad', 0xfb20], ['smusd', 0xfb40]]) {
        for (const exchange of [0, 1]) {
            const accumulate = prefix.startsWith('sml');
            const base = { mnemonic: prefix + (exchange ? 'x' : ''), opcode, exchange, accumulate };
            for (const [left, right, accumulator, flags] of [
                [0, 0, 0, 0], [0x80008000, 0x80008000, 0, 0], [0x80008000, 0x80008000, 0x80000000, 0],
                [0x7fff7fff, 0x7fff7fff, 0x7fffffff, 0], [0x80007fff, 0x7fff8000, 0x80000000, 0xf80f0000]
            ]) vectors.push({ ...base, left, right, accumulator, flags });
            for (let sample = 0; sample < 64; ++sample)
                vectors.push({ ...base, left: next(), right: next(), accumulator: next(), flags: next() & 0xf80f0000 });
        }
    }
    for (const [mnemonic, opcode, exchange, accumulate] of [
        ['smlawb', 0xfb30, 0, true], ['smlawt', 0xfb30, 1, true],
        ['smulwb', 0xfb30, 0, false], ['smulwt', 0xfb30, 1, false],
        ['smmla', 0xfb50, 0, true], ['smmlar', 0xfb50, 1, true],
        ['smmul', 0xfb50, 0, false], ['smmulr', 0xfb50, 1, false],
        ['smmls', 0xfb60, 0, true], ['smmlsr', 0xfb60, 1, true]
    ]) {
        const base = { mnemonic, opcode, exchange, accumulate };
        for (const [left, right, accumulator, flags] of [
            [0, 0, 0, 0], [0x80000000, 0x80008000, 0, 0], [0x80000000, 0x80008000, 0x7fffffff, 0],
            [0x7fffffff, 0x7fff7fff, 0x80000000, 0], [0xffffffff, 0x80000001, 0xffffffff, 0xf80f0000]
        ]) vectors.push({ ...base, left, right, accumulator, flags });
        for (let sample = 0; sample < 64; ++sample)
            vectors.push({ ...base, left: next(), right: next(), accumulator: next(), flags: next() & 0xf80f0000 });
    }
    const instructions = vectors.map(({ mnemonic, accumulate }) => `ldmia r4!, {r1, r2, r3, r7}
msr APSR_nzcvqg, r7
${mnemonic} r0, r1, r2${accumulate ? ', r3' : ''}
mrs r7, APSR
stmia r5!, {r0, r7}`).join('\n');
    const inputs = vectors.map(({ left, right, accumulator, flags }) => `.word ${left}, ${right}, ${accumulator}, ${flags}`).join('\n');
    const source = `.syntax unified
.thumb
.section .vectors,"a"
.word 0x20010000, Reset_Handler
.section .text,"ax"
.global Reset_Handler
.thumb_func
Reset_Handler:
ldr r4, =inputs
ldr r5, =0x20000000
b start
.ltorg
start:
${instructions}
movs r0, #1
ldr r1, =open_args
bkpt 0xab
ldr r1, =0x20008000
str r0, [r1]
ldr r2, =0x20000000
str r2, [r1, #4]
ldr r2, =${vectors.length * 8}
str r2, [r1, #8]
movs r0, #5
bkpt 0xab
movs r0, #0x18
ldr r1, =0x20026
bkpt 0xab
.ltorg
.section .rodata,"a"
.align 2
open_args: .word tty, 4, 3
tty: .asciz ":tt"
.align 2
inputs:
${inputs}
`;
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-dual-'));
    try {
        fs.writeFileSync(path.join(directory, 'test.s'), source);
        fs.writeFileSync(path.join(directory, 'test.ld'), 'ENTRY(Reset_Handler)\nSECTIONS { . = 0; .vectors : { KEEP(*(.vectors)) } .text : { *(.text*) *(.rodata*) } }\n');
        command('arm-none-eabi-as', ['-mcpu=cortex-m4', '-o', 'test.o', 'test.s'], { cwd: directory });
        command('arm-none-eabi-ld', ['-T', 'test.ld', '-o', 'test.elf', 'test.o'], { cwd: directory });
        const runQemu = machine => command('qemu-system-arm', ['-M', machine, '-nographic', '-monitor', 'none', '-serial', 'none',
            '-semihosting-config', 'enable=on,target=native', '-kernel', 'test.elf'], { cwd: directory });
        const qemu = runQemu('mps2-an386');
        assert.equal(qemu.length, vectors.length * 8);
        assert.deepEqual(runQemu('mps2-an500'), qemu);
        const binary = fs.readFileSync(path.join(__dirname, '../wasm/dist/cortex_emu.wasm'));
        const { instance } = await WebAssembly.instantiate(binary, { env: { cortex_emu_custom_v1: () => 0 } });
        const emu = instance.exports;
        for (const core of [3, 4, 5]) {
            emu.initialize();
            const handle = emu.cortex_emu_create();
            emu.cortex_emu_configure(handle, core, 0x08000000, 16384, 0x20000000, 2048, 8000000);
            emu.cortex_emu_load_flash(handle, 0, 0x20000800);
            emu.cortex_emu_load_flash(handle, 4, 0x08000009);
            vectors.forEach((vector, index) => {
                const hw2 = (vector.accumulate ? 0x3002 : 0xf002) | (vector.exchange << 4);
                emu.cortex_emu_load_flash(handle, 8, ((hw2 << 16) | vector.opcode | 1) >>> 0);
                emu.cortex_emu_reset(handle);
                emu.cortex_emu_set_reg(handle, 1, vector.left);
                emu.cortex_emu_set_reg(handle, 2, vector.right);
                emu.cortex_emu_set_reg(handle, 3, vector.accumulator);
                emu.cortex_emu_set_reg(handle, 16, vector.flags | 0x01000000);
                emu.cortex_emu_step(handle);
                assert.equal(emu.cortex_emu_get_reg(handle, 0) >>> 0, qemu.readUInt32LE(index * 8), `core ${core} ${vector.mnemonic} result ${index}`);
                assert.equal((emu.cortex_emu_get_reg(handle, 16) & 0xf80f0000) >>> 0,
                    (qemu.readUInt32LE(index * 8 + 4) & 0xf80f0000) >>> 0, `core ${core} ${vector.mnemonic} flags ${index}`);
                assert.equal(emu.cortex_emu_get_fault_count(handle), 0);
            });
            emu.cortex_emu_destroy(handle);
        }
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
});

test('long dual multiply and byte differences agree with QEMU M4 and M7', async () => {
    let seed = 0x3c6ef372;
    const next = () => { seed ^= seed << 13; seed ^= seed >>> 17; seed ^= seed << 5; return seed >>> 0; };
    const forms = [['smlald', 0xfbc2, 0x01c3, true], ['smlaldx', 0xfbc2, 0x01d3, true],
        ['smlsld', 0xfbd2, 0x01c3, true], ['smlsldx', 0xfbd2, 0x01d3, true],
        ['smlalbb', 0xfbc2, 0x0183, true], ['smlalbt', 0xfbc2, 0x0193, true],
        ['smlaltb', 0xfbc2, 0x01a3, true], ['smlaltt', 0xfbc2, 0x01b3, true],
        ['usad8', 0xfb72, 0xf003, false], ['usada8', 0xfb72, 0x1003, false]];
    const vectors = [];
    for (const [mnemonic, hw1, hw2, isLong] of forms) {
        for (let sample = 0; sample < 72; ++sample) {
            vectors.push({ mnemonic, hw1, hw2, isLong, low: sample === 0 ? 0xffffffff : next(),
                high: sample === 0 ? 0xffffffff : next(), left: sample === 0 ? 0x80008000 : next(),
                right: sample === 0 ? 0x80008000 : next(), flags: next() & 0xf80f0000 });
        }
    }
    const instructions = vectors.map(({ mnemonic, isLong }) => `ldmia r4!, {r0, r1, r2, r3, r7}
msr APSR_nzcvqg, r7
${isLong ? `${mnemonic} r0, r1, r2, r3` : `${mnemonic} r0, r2, r3${mnemonic === 'usada8' ? ', r1' : ''}`}
mrs r7, APSR
stmia r5!, {r0, r1, r7}`).join('\n');
    const inputs = vectors.map(({ low, high, left, right, flags }) => `.word ${low}, ${high}, ${left}, ${right}, ${flags}`).join('\n');
    const source = `.syntax unified
.thumb
.section .vectors,"a"
.word 0x20010000, Reset_Handler
.section .text,"ax"
.global Reset_Handler
.thumb_func
Reset_Handler:
ldr r4, =inputs
ldr r5, =0x20000000
b start
.ltorg
start:
${instructions}
movs r0, #1
ldr r1, =open_args
bkpt 0xab
ldr r1, =0x20008000
str r0, [r1]
ldr r2, =0x20000000
str r2, [r1, #4]
ldr r2, =${vectors.length * 12}
str r2, [r1, #8]
movs r0, #5
bkpt 0xab
movs r0, #0x18
ldr r1, =0x20026
bkpt 0xab
.ltorg
.section .rodata,"a"
.align 2
open_args: .word tty, 4, 3
tty: .asciz ":tt"
.align 2
inputs:
${inputs}
`;
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-dual-long-'));
    try {
        fs.writeFileSync(path.join(directory, 'test.s'), source);
        fs.writeFileSync(path.join(directory, 'test.ld'), 'ENTRY(Reset_Handler)\nSECTIONS { . = 0; .vectors : { KEEP(*(.vectors)) } .text : { *(.text*) *(.rodata*) } }\n');
        command('arm-none-eabi-as', ['-mcpu=cortex-m4', '-o', 'test.o', 'test.s'], { cwd: directory });
        command('arm-none-eabi-ld', ['-T', 'test.ld', '-o', 'test.elf', 'test.o'], { cwd: directory });
        const runQemu = machine => command('qemu-system-arm', ['-M', machine, '-nographic', '-monitor', 'none', '-serial', 'none',
            '-semihosting-config', 'enable=on,target=native', '-kernel', 'test.elf'], { cwd: directory });
        const qemu = runQemu('mps2-an386');
        assert.equal(qemu.length, vectors.length * 12);
        assert.deepEqual(runQemu('mps2-an500'), qemu);
        const binary = fs.readFileSync(path.join(__dirname, '../wasm/dist/cortex_emu.wasm'));
        const { instance } = await WebAssembly.instantiate(binary, { env: { cortex_emu_custom_v1: () => 0 } });
        const emu = instance.exports;
        for (const core of [3, 4, 5]) {
            emu.initialize();
            const handle = emu.cortex_emu_create();
            emu.cortex_emu_configure(handle, core, 0x08000000, 16384, 0x20000000, 2048, 8000000);
            emu.cortex_emu_load_flash(handle, 0, 0x20000800);
            emu.cortex_emu_load_flash(handle, 4, 0x08000009);
            vectors.forEach((vector, index) => {
                emu.cortex_emu_load_flash(handle, 8, ((vector.hw2 << 16) | vector.hw1) >>> 0);
                emu.cortex_emu_reset(handle);
                emu.cortex_emu_set_reg(handle, 0, vector.low);
                emu.cortex_emu_set_reg(handle, 1, vector.high);
                emu.cortex_emu_set_reg(handle, 2, vector.left);
                emu.cortex_emu_set_reg(handle, 3, vector.right);
                emu.cortex_emu_set_reg(handle, 16, vector.flags | 0x01000000);
                emu.cortex_emu_step(handle);
                assert.equal(emu.cortex_emu_get_reg(handle, 0) >>> 0, qemu.readUInt32LE(index * 12), `core ${core} ${vector.mnemonic} low ${index}`);
                assert.equal(emu.cortex_emu_get_reg(handle, 1) >>> 0, qemu.readUInt32LE(index * 12 + 4), `core ${core} ${vector.mnemonic} high ${index}`);
                assert.equal((emu.cortex_emu_get_reg(handle, 16) & 0xf80f0000) >>> 0,
                    (qemu.readUInt32LE(index * 12 + 8) & 0xf80f0000) >>> 0, `core ${core} ${vector.mnemonic} flags ${index}`);
                assert.equal(emu.cortex_emu_get_fault_count(handle), 0);
            });
            emu.cortex_emu_destroy(handle);
        }
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
});