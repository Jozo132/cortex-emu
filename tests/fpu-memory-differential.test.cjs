'use strict';

const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const test = require('node:test');
const { buildImage } = require('./wicro-build.cjs');

function command(program, args, options) {
    const result = spawnSync(program, args, { ...options, timeout: 30000 });
    if (result.error) throw result.error;
    assert.equal(result.status, 0, `${program}: ${String(result.stderr)}`);
    return result.stdout;
}

test('double-register transfers agree with QEMU M4 and M7', async () => {
    const vectors = Array.from({ length: 64 }, (_, index) => {
        const low = (0x12345678 ^ Math.imul(index, 0x45d9f3b)) >>> 0;
        const alias = index >= 32;
        return { reg: index % 16, offset: (Math.floor(index / 16) % 2 ? -1 : 1) * ((index * 12) % 512),
            low, high: alias ? low : (0x89abcdef ^ Math.imul(index, 0x119de1f3)) >>> 0, alias };
    });
    const instructions = vectors.map(({ reg, offset, low, high, alias }) => `
movw r0, #${low & 65535}
movt r0, #${low >>> 16}
movw r1, #${high & 65535}
movt r1, #${high >>> 16}
${offset < 0 ? 'sub' : 'add'}.w r2, r6, #${Math.abs(offset)}
str r0, [r2]
str r1, [r2, #4]
vldr d${reg}, [r6, #${offset}]
vmov r7, r8, d${reg}
vmov d${reg}, r7, ${alias ? 'r7' : 'r8'}
vpush {d${reg}}
vpop {d${(reg + 1) % 16}}
vstr d${(reg + 1) % 16}, [r5]
adds r5, #8`).join('\n');
    const source = `.syntax unified
.thumb
.fpu fpv4-sp-d16
.section .vectors,"a"
.word 0x20010000, Reset_Handler
.section .text,"ax"
.global Reset_Handler
.thumb_func
Reset_Handler:
ldr r0, =0xe000ed88
ldr r1, =0x00f00000
str r1, [r0]
dsb
isb
ldr r6, =0x20001000
ldr r5, =0x20003000
b start
.ltorg
start:
${instructions}
vpush {d8-d15}
vpop {d0-d7}
${Array.from({ length: 8 }, (_, index) => `vstr d${index}, [r5, #${index * 8}]`).join('\n')}
ldr r1, =0x20000000
movs r0, #1
str r0, [r1]
ldr r1, =open_args
movs r0, #1
bkpt 0xab
ldr r1, =0x20000004
str r0, [r1]
ldr r2, =0x20003000
str r2, [r1, #4]
ldr r2, =${(vectors.length + 8) * 8}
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
`;
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-fpu-double-'));
    try {
        const image = await buildImage(source);
        fs.writeFileSync(path.join(directory, 'test.elf'), image);
        const args = ['-nographic', '-monitor', 'none', '-serial', 'none', '-semihosting-config', 'enable=on,target=native', '-kernel', 'test.elf'];
        const qemu = command('qemu-system-arm', ['-M', 'mps2-an386', ...args], { cwd: directory });
        assert.deepEqual(command('qemu-system-arm', ['-M', 'mps2-an500', ...args], { cwd: directory }), qemu);
        assert.equal(qemu.length, (vectors.length + 8) * 8);
        const binary = fs.readFileSync(path.join(__dirname, '../wasm/dist/cortex_emu.wasm'));
        const { instance } = await WebAssembly.instantiate(binary, { env: { cortex_emu_custom_v1: () => 0 } });
        const emu = instance.exports;
        for (const core of [3, 4, 5]) {
            emu.initialize();
            const handle = emu.cortex_emu_create();
            assert.equal(emu.cortex_emu_configure_memory(handle, core, 0, 65536, 0x20000000, 65536, 0), 0);
            assert.equal(emu.cortex_emu_configure_fpu(handle, 1), 0);
            const address = emu.cortex_emu_image_scratch(image.length);
            new Uint8Array(emu.memory.buffer, address, image.length).set(image);
            assert.equal(emu.cortex_emu_load_elf_flash(handle, address, image.length), 0);
            emu.cortex_emu_reset(handle);
            for (let step = 0; step < 5000 && emu.cortex_emu_read32(handle, 0x20000000) !== 1; ++step) {
                const pc = emu.cortex_emu_get_reg(handle, 15) >>> 0;
                emu.cortex_emu_step(handle);
                assert.equal(emu.cortex_emu_get_fault_count(handle), 0, `core ${core}, PC ${pc.toString(16)}`);
            }
            assert.equal(emu.cortex_emu_read32(handle, 0x20000000), 1);
            vectors.forEach((vector, index) => {
                assert.equal(qemu.readUInt32LE(index * 8), vector.low);
                assert.equal(qemu.readUInt32LE(index * 8 + 4), vector.high);
                for (let word = 0; word < 2; ++word)
                    assert.equal(emu.cortex_emu_read32(handle, 0x20003000 + index * 8 + word * 4) >>> 0,
                        qemu.readUInt32LE(index * 8 + word * 4), `core ${core}, D${vector.reg}, offset ${vector.offset}`);
            });
            for (let word = vectors.length * 2; word < (vectors.length + 8) * 2; ++word)
                assert.equal(emu.cortex_emu_read32(handle, 0x20003000 + word * 4) >>> 0, qemu.readUInt32LE(word * 4),
                    `core ${core}, multiple-register stack transfer word ${word}`);
            emu.cortex_emu_destroy(handle);
        }
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
});

test('single-precision VLDR and VSTR agree with QEMU Cortex-M4', async () => {
    let seed = 0x6a09e667;
    const next = () => { seed ^= seed << 13; seed ^= seed >>> 17; seed ^= seed << 5; return seed >>> 0; };
    const vectors = Array.from({ length: 128 }, (_, index) => ({
        reg: index % 32, input: ((next() % 511) - 255) * 4, output: ((next() % 511) - 255) * 4, value: next()
    }));
    for (const op of ['vmov', 'vabs', 'vneg']) {
        for (let index = 0; index < 32; ++index) {
            const special = [0, 0x80000000, 0x7f800000, 0xff800000, 0x7fc00001, 0x7f800001, 0xffc00001, 1];
            for (const dest of [index, (index + 7) % 32])
                vectors.push({ reg: index, dest, op, input: 0, output: 4,
                    value: index < special.length ? special[index] : next() });
        }
    }
    const instructions = vectors.map(({ reg, dest, op, input, output, value }) => `
movw r0, #${value & 65535}
movt r0, #${value >>> 16}
${input < 0 ? 'sub' : 'add'}.w r1, r6, #${Math.abs(input)}
str r0, [r1]
vldr s${reg}, [r6, #${input}]
${op ? `${op}.f32 s${dest}, s${reg}` : ''}
vstr s${op ? dest : reg}, [r6, #${output}]
${output < 0 ? 'sub' : 'add'}.w r1, r6, #${Math.abs(output)}
ldr r0, [r1]
str r0, [r5]
adds r5, #4`).join('\n');
    const source = `.syntax unified
.thumb
.fpu fpv4-sp-d16
.section .vectors,"a"
.word 0x20010000, Reset_Handler
.section .text,"ax"
.global Reset_Handler
.thumb_func
Reset_Handler:
ldr r0, =0xe000ed88
ldr r1, =0x00f00000
str r1, [r0]
dsb
isb
ldr r6, =0x20001000
ldr r5, =0x20003000
b start
.ltorg
start:
${instructions}
ldr r1, =0x20000000
movs r0, #1
str r0, [r1]
ldr r1, =open_args
movs r0, #1
bkpt 0xab
ldr r1, =0x20000004
str r0, [r1]
ldr r2, =0x20003000
str r2, [r1, #4]
ldr r2, =${vectors.length * 4}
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
`;
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-fpu-'));
    try {
        fs.writeFileSync(path.join(directory, 'test.elf'), await buildImage(source));
        const qemu = command('qemu-system-arm', ['-M', 'mps2-an386', '-nographic', '-monitor', 'none', '-serial', 'none',
            '-semihosting-config', 'enable=on,target=native', '-kernel', 'test.elf'], { cwd: directory });
        assert.equal(qemu.length, vectors.length * 4);
        vectors.forEach((vector, index) => {
            const expected = vector.op === 'vabs' ? vector.value & 0x7fffffff :
                vector.op === 'vneg' ? (vector.value ^ 0x80000000) >>> 0 : vector.value;
            assert.equal(qemu.readUInt32LE(index * 4), expected, `QEMU vector ${index}`);
        });
        const qemuM7 = command('qemu-system-arm', ['-M', 'mps2-an500', '-nographic', '-monitor', 'none', '-serial', 'none',
            '-semihosting-config', 'enable=on,target=native', '-kernel', 'test.elf'], { cwd: directory });
        assert.deepEqual(qemuM7, qemu);
        const binary = fs.readFileSync(path.join(__dirname, '../wasm/dist/cortex_emu.wasm'));
        const { instance } = await WebAssembly.instantiate(binary, { env: { cortex_emu_custom_v1: () => 0 } });
        const emu = instance.exports;
        for (const core of [3, 4, 5]) {
            emu.initialize();
            const handle = emu.cortex_emu_create();
            assert.equal(emu.cortex_emu_configure_memory(handle, core, 0, 65536, 0x20000000, 65536, 0), 0);
            assert.equal(emu.cortex_emu_configure_fpu(handle, 1), 0);
            const image = fs.readFileSync(path.join(directory, 'test.elf'));
            const address = emu.cortex_emu_image_scratch(image.length);
            new Uint8Array(emu.memory.buffer, address, image.length).set(image);
            assert.equal(emu.cortex_emu_load_elf_flash(handle, address, image.length), 0);
            emu.cortex_emu_reset(handle);
            for (let step = 0; step < 5000 && emu.cortex_emu_read32(handle, 0x20000000) !== 1; ++step) {
                const pc = emu.cortex_emu_get_reg(handle, 15) >>> 0;
                emu.cortex_emu_step(handle);
                assert.equal(emu.cortex_emu_get_fault_count(handle), 0, `core ${core}, PC ${pc.toString(16)}`);
            }
            assert.equal(emu.cortex_emu_read32(handle, 0x20000000), 1, `core ${core} did not complete`);
            vectors.forEach((vector, index) => assert.equal(emu.cortex_emu_read32(handle, 0x20003000 + index * 4) >>> 0,
                qemu.readUInt32LE(index * 4), `core ${core}, S${vector.reg}, load ${vector.input}, store ${vector.output}`));
            emu.cortex_emu_destroy(handle);
        }
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
});

test('single-precision arithmetic and FPSCR agree with QEMU M4 and M7', async () => {
    let seed = 0x510e527f;
    const next = () => { seed ^= seed << 13; seed ^= seed >>> 17; seed ^= seed << 5; return seed >>> 0; };
    const special = [0, 0x80000000, 1, 0x807fffff, 0x00800000, 0x3f000000, 0x3f7fffff, 0x3f800000, 0xbf800000,
        0x7f7fffff, 0xff7fffff, 0x7f800000, 0xff800000, 0x7fc00001, 0x7f800001, 0xffc00012, 0xff800012];
    const conversionSpecial = [...special, 0x3f000001, 0xbf000001, 0x3fc00000, 0xbfc00000, 0x4effffff, 0x4f000000,
        0xcf000000, 0xcf000001, 0x4f7fffff, 0x4f800000, 0x00ffffff, 0x01000001, 0x7fffffff, 0x80000001, 0xffffffff];
    const vectors = [];
    for (const op of ['vadd', 'vsub', 'vmul', 'vdiv', 'vsqrt', 'vcmp', 'vcmpe', 'vcmp-zero', 'vcmpe-zero',
        'vfma', 'vfms', 'vfnma', 'vfnms', 'vmla', 'vmls', 'vnmla', 'vnmls', 'vnmul', 'vcvt.s32.f32', 'vcvt.u32.f32', 'vcvtr.s32.f32', 'vcvtr.u32.f32',
        'vcvt.f32.s32', 'vcvt.f32.u32']) {
        for (let mode = 0; mode < 4; ++mode) {
            for (let options = 0; options < 4; ++options) {
                const fpscr = (mode << 22) | (options << 24);
                const nonfused = ['vmla', 'vmls', 'vnmla', 'vnmls', 'vnmul'].includes(op);
                for (const [leftIndex, left] of (op.startsWith('vcvt') ? conversionSpecial : special).entries())
                    for (const [rightIndex, right] of (op.startsWith('vcvt') ? [0] : nonfused && fpscr ?
                        [0, 0x3f000000, 0x3f800000, 0x7f800000, 0x7fc00001] : special).entries())
                        vectors.push({ op, fpscr, left, right, accumulator: special[(leftIndex * 3 + rightIndex) % special.length] });
                for (let index = 0; index < 32; ++index)
                    vectors.push({ op, fpscr, left: next(), right: next(), accumulator: next() });
                if (op === 'vmla' || op === 'vfma')
                    vectors.push({ op, fpscr, left: 0x3f800001, right: 0x3f7ffffe, accumulator: 0xbf800000 });
                if ((op.startsWith('vf') || nonfused) && fpscr === 0) {
                    const exceptional = [0, 0x7f800000, 0xff800000, 0x7fc00001, 0xffc00012, 0x7f800001, 0xff800012];
                    for (const left of exceptional)
                        for (const right of exceptional)
                            for (const accumulator of exceptional)
                                vectors.push({ op, fpscr, left, right, accumulator });
                }
            }
        }
    }
    const instructions = vectors.map(({ op }) => `ldmia r4!, {r0, r1, r2, r3}
vmsr fpscr, r2
vmov s0, r0
vmov s1, r1
vmov s2, r3
${op.startsWith('vcvt') ? `${op} s2, s0` : op === 'vsqrt' ? 'vsqrt.f32 s2, s0' : op.startsWith('vcmp') ?
        `${op.replace('-zero', '')}.f32 s0, ${op.endsWith('-zero') ? '#0' : 's1'}` : `${op}.f32 s2, s0, s1`}
vmov r0, ${op.startsWith('vcmp') ? 's0' : 's2'}
vmrs r1, fpscr
stmia r5!, {r0, r1}`).join('\n');
    const inputs = vectors.map(({ left, right, fpscr, accumulator }) => `.word ${left}, ${right}, ${fpscr}, ${accumulator}`).join('\n');
    const source = `.syntax unified
.thumb
.fpu fpv4-sp-d16
.section .vectors,"a"
.word 0x20100000, Reset_Handler
.section .text,"ax"
.global Reset_Handler
.thumb_func
Reset_Handler:
ldr r0, =0xe000ed88
ldr r1, =0x00f00000
str r1, [r0]
dsb
isb
ldr r4, =inputs
ldr r5, =0x20000000
b start
.ltorg
start:
${instructions}
ldr r1, =0x200c0000
movs r0, #1
str r0, [r1]
ldr r1, =open_args
movs r0, #1
bkpt 0xab
ldr r1, =0x200c0004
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
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-fpu-arithmetic-'));
    try {
        fs.writeFileSync(path.join(directory, 'test.elf'), await buildImage(source));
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
            assert.equal(emu.cortex_emu_configure_memory(handle, core, 0, 4194304, 0x20000000, 1048576, 0), 0);
            assert.equal(emu.cortex_emu_configure_fpu(handle, 1), 0);
            const image = fs.readFileSync(path.join(directory, 'test.elf'));
            const address = emu.cortex_emu_image_scratch(image.length);
            new Uint8Array(emu.memory.buffer, address, image.length).set(image);
            assert.equal(emu.cortex_emu_load_elf_flash(handle, address, image.length), 0);
            emu.cortex_emu_reset(handle);
            for (let step = 0; step < vectors.length * 10 + 20 && emu.cortex_emu_read32(handle, 0x200c0000) !== 1; ++step) {
                const pc = emu.cortex_emu_get_reg(handle, 15) >>> 0;
                emu.cortex_emu_step(handle);
                assert.equal(emu.cortex_emu_get_fault_count(handle), 0, `core ${core}, PC ${pc.toString(16)}`);
            }
            assert.equal(emu.cortex_emu_read32(handle, 0x200c0000), 1, `core ${core} did not complete`);
            vectors.forEach((vector, index) => {
                for (let word = 0; word < 2; ++word)
                    assert.equal(emu.cortex_emu_read32(handle, 0x20000000 + index * 8 + word * 4) >>> 0,
                        qemu.readUInt32LE(index * 8 + word * 4), `core ${core}, ${JSON.stringify(vector)}, word ${word}`);
            });
            emu.cortex_emu_destroy(handle);
        }
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
});

test('single-precision fixed-point conversions agree with QEMU M4 and M7', async () => {
    let seed = 0x1f83d9ab;
    const next = () => { seed ^= seed << 13; seed ^= seed >>> 17; seed ^= seed << 5; return seed >>> 0; };
    const values = [0, 1, 0xffff, 0xffff0000, 0x7fff, 0x8000, 0x7fffffff, 0x80000000, 0xffffffff, 0x3f000000,
        0xbf000000, 0x3f800000, 0xbf800000, 0x4effffff, 0x4f000000, 0xcf000000, 0x7f800000, 0xff800000,
        0x7fc00001, 0x7f800001, 0x00800000, 0x007fffff];
    const floatBits = value => { const buffer = Buffer.alloc(4); buffer.writeFloatLE(value); return buffer.readUInt32LE(); };
    const vectors = [];
    for (const width of [16, 32]) for (const signed of ['s', 'u']) for (const toFloat of [false, true]) {
        for (const fraction of (width === 16 ? [1, 8, 16] : [1, 8, 16, 24, 32])) {
            for (let mode = 0; mode < 4; ++mode) for (let options = 0; options < 4; ++options) {
                const fpscr = (mode << 22) | (options << 24);
                const limit = floatBits(2 ** ((signed === 's' ? width - 1 : width) - fraction));
                for (const value of [...values, limit - 1, limit, limit + 1, (limit | 0x80000000) >>> 0, next(), next(), next(), next()])
                    vectors.push({ width, signed, toFloat, fraction, fpscr: fpscr | (value & 1 ? 0x9f : 0), value });
            }
        }
        for (let fraction = 1; fraction <= width; ++fraction) {
            for (const fpscr of [0, 0x01000000]) for (const value of [0x3fc00000, 0xbf800000, 0x80000001, 0x7fffffff])
                vectors.push({ width, signed, toFloat, fraction, fpscr, value });
        }
    }
    const instructions = vectors.map(({ width, signed, toFloat, fraction }, index) => `ldmia r4!, {r0, r1}
vmsr fpscr, r1
vmov s${index % 32}, r0
vcvt.${toFloat ? `f32.${signed}${width}` : `${signed}${width}.f32`} s${index % 32}, s${index % 32}, #${fraction}
vmov r0, s${index % 32}
vmrs r1, fpscr
stmia r5!, {r0, r1}`).join('\n');
    const inputs = vectors.map(({ value, fpscr }) => `.word ${value}, ${fpscr}`).join('\n');
    const source = `.syntax unified
.thumb
.fpu fpv4-sp-d16
.section .vectors,"a"
.word 0x20040000, Reset_Handler
.section .text,"ax"
.global Reset_Handler
.thumb_func
Reset_Handler:
ldr r0, =0xe000ed88
ldr r1, =0x00f00000
str r1, [r0]
dsb
isb
ldr r4, =inputs
ldr r5, =0x20000000
b start
.ltorg
start:
${instructions}
ldr r1, =0x20030000
movs r0, #1
str r0, [r1]
ldr r1, =open_args
movs r0, #1
bkpt 0xab
ldr r1, =0x20030004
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
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-fpu-fixed-'));
    try {
        fs.writeFileSync(path.join(directory, 'test.elf'), await buildImage(source));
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
            assert.equal(emu.cortex_emu_configure_memory(handle, core, 0, 2097152, 0x20000000, 262144, 0), 0);
            assert.equal(emu.cortex_emu_configure_fpu(handle, 1), 0);
            const image = fs.readFileSync(path.join(directory, 'test.elf'));
            const address = emu.cortex_emu_image_scratch(image.length);
            new Uint8Array(emu.memory.buffer, address, image.length).set(image);
            assert.equal(emu.cortex_emu_load_elf_flash(handle, address, image.length), 0);
            emu.cortex_emu_reset(handle);
            for (let step = 0; step < vectors.length * 8 + 20 && emu.cortex_emu_read32(handle, 0x20030000) !== 1; ++step) {
                const pc = emu.cortex_emu_get_reg(handle, 15) >>> 0;
                emu.cortex_emu_step(handle);
                assert.equal(emu.cortex_emu_get_fault_count(handle), 0, `core ${core}, PC ${pc.toString(16)}`);
            }
            assert.equal(emu.cortex_emu_read32(handle, 0x20030000), 1, `core ${core} did not complete`);
            vectors.forEach((vector, index) => {
                for (let word = 0; word < 2; ++word)
                    assert.equal(emu.cortex_emu_read32(handle, 0x20000000 + index * 8 + word * 4) >>> 0,
                        qemu.readUInt32LE(index * 8 + word * 4), `core ${core}, ${JSON.stringify(vector)}, word ${word}`);
            });
            emu.cortex_emu_destroy(handle);
        }
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
});