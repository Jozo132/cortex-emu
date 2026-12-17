'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { execFileSync } = require('node:child_process');
const { pathToFileURL } = require('node:url');

const ROOT = path.resolve(__dirname, '..');
const WASM_PATH = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');
const { analyzeFirmware } = require('../scripts/wcet.cjs');

function findTool(name) {
    const ext = process.platform === 'win32' ? '.exe' : '';
    try {
        execFileSync(process.platform === 'win32' ? 'where' : 'which', [name + ext], { stdio: 'pipe' });
        return name + ext;
    } catch {
        return null;
    }
}

const CLANG = findTool('clang');
const LLD = findTool('ld.lld');
const GCC = findTool('gcc');

/* Shared C workload executed identically on native host (x86_64 gcc oracle) and on
   CH32V003 (RV32EC+Xwchc), ESP32-C3 (RV32IMC), and CH32V307 (RV32IMACF+Xwchc). */
const SHARED_ALGO = `
#include <stdint.h>

static uint32_t hash_step(uint32_t h, uint32_t x) {
    h ^= x;
    h = (h << 13) | (h >> 19);
    h = h + ((h << 2) + 0x9E3779B9u);
    return h;
}

static void run_common(uint32_t out[12]) {
    /* 1. ALU, shifts, signed/unsigned comparisons, branches */
    uint32_t acc = 0x12345678u;
    for (int32_t i = -16; i < 16; i++) {
        uint32_t u = (uint32_t)i;
        uint32_t s = (uint32_t)(i >> 2);
        if (i < 0) acc = hash_step(acc, u ^ s);
        else acc = hash_step(acc, (u << (i & 7)) + (u >> (i & 3)));
    }
    out[0] = acc;

    /* 2. Byte / halfword loads & stores (exercises Xwchc C.LBU/C.LHU/C.SB/C.SH/SP variants on QingKe) */
    volatile uint8_t bbuf[32];
    volatile uint16_t hbuf[16];
    for (uint32_t i = 0; i < 32; i++) bbuf[i] = (uint8_t)((i * 37u + 11u) & 0xFFu);
    for (uint32_t i = 0; i < 16; i++) hbuf[i] = (uint16_t)((i * 1021u + 3u) & 0xFFFFu);
    uint32_t mem_acc = 0u;
    for (uint32_t i = 0; i < 32; i++) mem_acc = hash_step(mem_acc, bbuf[i]);
    for (uint32_t i = 0; i < 16; i++) mem_acc = hash_step(mem_acc, hbuf[i]);
    out[1] = mem_acc;

#if TEST_M_EXT
    /* 3. M-extension mul, signed/unsigned div/rem, edge cases */
    int32_t sa = -1234567, sb = 97;
    uint32_t ua = 0xFEDCBA98u, ub = 0x12345u;
    out[2] = (uint32_t)(sa * sb);
    out[3] = (uint32_t)(sa / sb);
    out[4] = (uint32_t)(sa % sb);
    out[5] = ua / ub;
    out[6] = ua % ub;
    out[7] = (uint32_t)((int64_t)sa * (int64_t)sb >> 32);
#else
    for (int i = 2; i < 8; i++) out[i] = 0x5A5A0000u | (uint32_t)i;
#endif

#if TEST_F_EXT
    /* 4. IEEE-754 single-precision FPU arithmetic, sqrt-free ops, int<->float conversions */
    volatile float fa = 3.25f, fb = -7.5f, fc = 0.125f;
    float r1 = (fa * fb) + (fc / 0.5f);   /* -24.375 + 0.25 = -24.125f */
    float r2 = (fa - fb) * (fa + fc);     /* 10.75 * 3.375 = 36.28125f */
    int32_t ci = (int32_t)r1;
    uint32_t cu = (uint32_t)r2;
    union { float f; uint32_t u; } u1 = { .f = r1 }, u2 = { .f = r2 };
    out[8] = u1.u;
    out[9] = u2.u;
    out[10] = (uint32_t)ci;
    out[11] = cu;
#else
    for (int i = 8; i < 12; i++) out[i] = 0xA5A50000u | (uint32_t)i;
#endif
}
`;

function runHostOracle(tmp, { mExt, fExt }) {
    const srcPath = path.join(tmp, `oracle_${mExt}_${fExt}.c`);
    const exePath = path.join(tmp, `oracle_${mExt}_${fExt}${process.platform === 'win32' ? '.exe' : ''}`);
    fs.writeFileSync(srcPath, `
#include <stdio.h>
#define TEST_M_EXT ${mExt ? 1 : 0}
#define TEST_F_EXT ${fExt ? 1 : 0}
${SHARED_ALGO}
int main(void) {
    uint32_t out[12] = {0};
    run_common(out);
    for (int i = 0; i < 12; i++) printf("%08x\\n", out[i]);
    return 0;
}
`);
    execFileSync(GCC, ['-O2', srcPath, '-o', exePath], { stdio: 'pipe' });
    const stdout = execFileSync(exePath, { encoding: 'utf8' }).trim();
    return stdout.split(/\r?\n/).map((line) => Number.parseInt(line.trim(), 16) >>> 0);
}

function compileRvTarget(tmp, { name, march, mabi, flashOrigin, ramOrigin, spInit, mExt, fExt, enableFpu }) {
    const ldPath = path.join(tmp, `${name}.ld`);
    const sPath = path.join(tmp, `${name}_start.S`);
    const cPath = path.join(tmp, `${name}.c`);
    const sObj = path.join(tmp, `${name}_start.o`);
    const cObj = path.join(tmp, `${name}.o`);
    const elfPath = path.join(tmp, `${name}.elf`);

    fs.writeFileSync(ldPath, `ENTRY(_start)
MEMORY {
  FLASH (rx)  : ORIGIN = 0x${flashOrigin.toString(16)}, LENGTH = 64K
  RAM   (rwx) : ORIGIN = 0x${ramOrigin.toString(16)}, LENGTH = 64K
}
SECTIONS {
  .init : { KEEP(*(.init)) } > FLASH
  .text : { *(.text*) *(.rodata*) } > FLASH
  .data : { *(.data*) } > RAM AT > FLASH
  .bss  : { *(.bss*) *(COMMON) } > RAM
}
`);
    fs.writeFileSync(sPath, `
.section .init,"ax",@progbits
.global _start
.align 2
_start:
    li sp, 0x${spInit.toString(16)}
    ${enableFpu ? 'li a0, 0x00002000\n    csrs mstatus, a0' : ''}
    jal ra, main
1:  j 1b
`);
    fs.writeFileSync(cPath, `
#define TEST_M_EXT ${mExt ? 1 : 0}
#define TEST_F_EXT ${fExt ? 1 : 0}
${SHARED_ALGO}
int main(void) {
    uint32_t out[12] = {0};
    run_common(out);
    volatile uint32_t *dst = (volatile uint32_t *)0x${ramOrigin.toString(16)}u;
    for (int i = 0; i < 12; i++) dst[i] = out[i];
    dst[12] = 0x50415353u;
    return 0;
}
`);
    execFileSync(CLANG, ['--target=riscv32', `-march=${march}`, `-mabi=${mabi}`, '-c', sPath, '-o', sObj], { stdio: 'pipe' });
    execFileSync(CLANG, [
        '--target=riscv32', `-march=${march}`, `-mabi=${mabi}`, '-Os',
        '-ffreestanding', '-fno-builtin', '-nostdlib', '-c', cPath, '-o', cObj,
    ], { stdio: 'pipe' });
    execFileSync(LLD, ['-T', ldPath, '--gc-sections', sObj, cObj, '-o', elfPath], { stdio: 'pipe' });
    return fs.readFileSync(elfPath);
}

test('Cross-ISA differential oracle (native x86_64 GCC vs RISC-V WASM): CH32V003 (RV32EC+Xwchc), ESP32-C3 (RV32IMC), CH32V307 (RV32IMACF+Xwchc) + WCET CLI', { skip: !CLANG || !LLD || !GCC }, async () => {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rv-diff-'));
    try {
        const buf = fs.readFileSync(WASM_PATH);
        const { instance } = await WebAssembly.instantiate(buf, { env: { cortex_emu_custom_v1: () => 0 } });
        const ex = instance.exports;
        const { EmuMachine } = await import(pathToFileURL(path.join(ROOT, 'wasm', 'emu_machine.mjs')).href);

        const targets = [
            {
                name: 'ch32v003', mcu: 'ch32v003', march: 'rv32ec_xwchc', mabi: 'ilp32e',
                flashOrigin: 0x00000000, ramOrigin: 0x20000000, spInit: 0x20000800,
                mExt: false, fExt: false, enableFpu: false,
                create: () => EmuMachine.createCh32v003(ex, 0, 0),
            },
            {
                name: 'esp32c3', mcu: 'esp32c3', march: 'rv32imc_zicsr_zifencei', mabi: 'ilp32',
                flashOrigin: 0x42000000, ramOrigin: 0x3fc80000, spInit: 0x3fcdff00,
                mExt: true, fExt: false, enableFpu: false,
                create: () => EmuMachine.createEsp32c3(ex, 1024 * 1024),
            },
            {
                name: 'ch32v307', mcu: 'ch32v307', march: 'rv32imacf_zicsr_zifencei_xwchc', mabi: 'ilp32f',
                flashOrigin: 0x00000000, ramOrigin: 0x20000000, spInit: 0x20010000,
                mExt: true, fExt: true, enableFpu: true,
                create: () => EmuMachine.createCh32v307(ex, 0, 0),
            },
        ];

        for (const t of targets) {
            const expected = runHostOracle(tmp, t);
            const elf = compileRvTarget(tmp, t);
            const m = t.create();
            try {
                const info = m.loadElf(elf, 2);
                m.resetCpu(0, Number(info.entry));
                m.run(30000n);
                assert.equal(m.read(0, t.ramOrigin + 12 * 4, 4), 0x50415353n, `${t.name} finished workload`);
                for (let i = 0; i < 12; i++) {
                    const actual = Number(m.read(0, t.ramOrigin + i * 4, 4)) >>> 0;
                    assert.equal(actual, expected[i], `${t.name} word[${i}] mismatch: 0x${actual.toString(16)} !== 0x${expected[i].toString(16)}`);
                }
            } finally {
                m.destroy();
            }

            // Also verify end-to-end architecture-neutral WCET CLI analyzeFirmware() on the compiled RISC-V ELF!
            const report = await analyzeFirmware({ mcu: t.mcu, firmware: elf, cycles: 10000 });
            assert.equal(report.mcu, t.mcu);
            assert.equal(report.architecture, 'riscv32');
            assert.equal(report.faults, 0, `${t.name} analyzeFirmware observed 0 faults`);
            assert.ok(report.routines.length >= 1, `${t.name} analyzeFirmware analyzed >= 1 routine`);
        }
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
});
