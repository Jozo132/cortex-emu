'use strict';

const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const test = require('node:test');

const forms = [['add8', 8], ['add16', 9], ['asx', 10], ['sub8', 12], ['sub16', 13], ['sax', 14]];
const modes = [['s', 0], ['q', 1], ['sh', 2], ['u', 4], ['uq', 5], ['uh', 6]];

function command(program, args, options = {}) {
    const result = spawnSync(program, args, { ...options, timeout: 30000 });
    if (result.error) throw result.error;
    assert.equal(result.status, 0, `${program}: ${String(result.stderr)}`);
    return result.stdout;
}

test('packed DSP arithmetic agrees with QEMU Cortex-M4', async () => {
    const vectors = [];
    let random = 0x7d391b2f;
    const next = () => {
        random ^= random << 13;
        random ^= random >>> 17;
        random ^= random << 5;
        return random >>> 0;
    };
    for (const [prefix, mode] of modes) for (const [form, op] of forms) {
        for (const [left, right] of [[0, 0], [0xffffffff, 0xffffffff], [0x80008080, 0x7fff7f7f],
            [0x7fff7f7f, 0x80008080], [0x00010001, 0x00010001]]) {
            vectors.push({ mnemonic: prefix + form, mode, op, left, right, flags: 0xf80f0000 });
        }
        for (let sample = 0; sample < 48; ++sample) {
            vectors.push({ mnemonic: prefix + form, mode, op, left: next(), right: next(), flags: next() & 0xf80f0000 });
        }
    }
    const instructions = vectors.map(({ mnemonic }) => `ldmia r4!, {r1, r2, r3}\nmsr APSR_nzcvqg, r3\n${mnemonic} r0, r1, r2\nmrs r3, APSR\nstmia r5!, {r0, r3}`).join('\n');
    const inputs = vectors.map(({ left, right, flags }) => `.word ${left}, ${right}, ${flags}`).join('\n');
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
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-dsp-'));
    try {
        fs.writeFileSync(path.join(directory, 'test.s'), source);
        fs.writeFileSync(path.join(directory, 'test.ld'), 'ENTRY(Reset_Handler)\nSECTIONS { . = 0; .vectors : { KEEP(*(.vectors)) } .text : { *(.text*) *(.rodata*) } }\n');
        command('arm-none-eabi-as', ['-mcpu=cortex-m4', '-o', 'test.o', 'test.s'], { cwd: directory });
        command('arm-none-eabi-ld', ['-T', 'test.ld', '-o', 'test.elf', 'test.o'], { cwd: directory });
        const qemu = command('qemu-system-arm', ['-M', 'mps2-an386', '-nographic', '-monitor', 'none', '-serial', 'none',
            '-semihosting-config', 'enable=on,target=native', '-kernel', 'test.elf'], { cwd: directory, maxBuffer: 1024 * 1024 });
        assert.equal(qemu.length, vectors.length * 8);
        const qemuM7 = command('qemu-system-arm', ['-M', 'mps2-an500', '-nographic', '-monitor', 'none', '-serial', 'none',
            '-semihosting-config', 'enable=on,target=native', '-kernel', 'test.elf'], { cwd: directory, maxBuffer: 1024 * 1024 });
        assert.deepEqual(qemuM7, qemu);
        const binary = fs.readFileSync(path.join(__dirname, '../wasm/dist/cortex_emu.wasm'));
        const { instance } = await WebAssembly.instantiate(binary, { env: { cortex_emu_custom_v1: () => 0 } });
        const emu = instance.exports;
        for (const core of [3, 4, 5]) {
            emu.initialize();
            const handle = emu.cortex_emu_create();
            emu.cortex_emu_configure(handle, core, 0x08000000, 16384, 0x20000000, 2048, 8000000);
            emu.cortex_emu_load_flash(handle, 0, 0x20000800);
            emu.cortex_emu_load_flash(handle, 4, 0x08000009);
            for (let index = 0; index < vectors.length; ++index) {
                const vector = vectors[index];
                const word = (((0xf002 | vector.mode << 4) << 16) | (0xfa01 | vector.op << 4)) >>> 0;
                emu.cortex_emu_load_flash(handle, 8, word);
                emu.cortex_emu_reset(handle);
                emu.cortex_emu_set_reg(handle, 1, vector.left);
                emu.cortex_emu_set_reg(handle, 2, vector.right);
                emu.cortex_emu_set_reg(handle, 16, vector.flags | 0x01000000);
                emu.cortex_emu_step(handle);
                assert.equal(emu.cortex_emu_get_reg(handle, 0) >>> 0, qemu.readUInt32LE(index * 8), `core ${core} ${vector.mnemonic} result case ${index}`);
                assert.equal((emu.cortex_emu_get_reg(handle, 16) & 0xf80f0000) >>> 0,
                    (qemu.readUInt32LE(index * 8 + 4) & 0xf80f0000) >>> 0, `core ${core} ${vector.mnemonic} flags case ${index}`);
                assert.equal(emu.cortex_emu_get_fault_count(handle), 0, `core ${core} ${vector.mnemonic} fault case ${index}`);
            }
            emu.cortex_emu_destroy(handle);
        }
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
});