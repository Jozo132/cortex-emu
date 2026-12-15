'use strict';

const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { pathToFileURL } = require('node:url');
const test = require('node:test');
const { buildWorkloads } = require('../scripts/wicro-targets.cjs');

const source = `
typedef unsigned int word;
_Static_assert(sizeof(word) == 4 && sizeof(float) == 4, "32-bit types required");
void Reset_Handler(void) {
    volatile word *mailbox = (volatile word *)0x20000000;
    word left = mailbox[0], right = mailbox[1], sum, saturated, exchanged, dual, differences, halfword, high;
    __asm__ volatile("sadd8 %0, %1, %2" : "=r"(sum) : "r"(left), "r"(right));
    __asm__ volatile("qsub16 %0, %1, %2" : "=r"(saturated) : "r"(mailbox[2]), "r"(mailbox[3]));
    __asm__ volatile("uasx %0, %1, %2" : "=r"(exchanged) : "r"(mailbox[2]), "r"(mailbox[2]));
    __asm__ volatile("smuad %0, %1, %2" : "=r"(dual) : "r"(left), "r"(right));
    __asm__ volatile("usad8 %0, %1, %2" : "=r"(differences) : "r"(left), "r"(right));
    __asm__ volatile("smlawb %0, %1, %2, %3" : "=r"(halfword) : "r"(left), "r"(right), "r"(mailbox[2]));
    __asm__ volatile("smmlar %0, %1, %2, %3" : "=r"(high) : "r"(left), "r"(right), "r"(mailbox[2]));
    volatile float *values = (volatile float *)mailbox;
    float result = values[4] + values[5];
    float negated;
    __asm__ volatile("vneg.f32 %0, %1" : "=t"(negated) : "t"(values[4]));
    mailbox[6] = sum;
    mailbox[7] = saturated;
    mailbox[8] = exchanged;
    values[9] = result;
    mailbox[11] = dual;
    mailbox[12] = differences;
    mailbox[13] = halfword;
    mailbox[14] = high;
    values[15] = negated;
    values[16] = values[4] / values[5];
    word fp_status;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fp_status) : : "memory");
    mailbox[17] = fp_status;
    float square_root, fused = values[4], converted;
    __asm__ volatile("vsqrt.f32 %0, %1" : "=t"(square_root) : "t"(values[5]));
    __asm__ volatile("vfma.f32 %0, %1, %2" : "+t"(fused) : "t"(values[4]), "t"(values[5]));
    __asm__ volatile("vcvt.s32.f32 %0, %1" : "=t"(converted) : "t"(values[4]));
    values[18] = square_root;
    values[19] = fused;
    values[20] = converted;
    __asm__ volatile("vcmp.f32 %1, %2\\nvmrs %0, fpscr" : "=r"(fp_status) : "t"(values[4]), "t"(values[5]) : "memory");
    mailbox[21] = fp_status;
    float nonfused = values[4];
    __asm__ volatile("vmla.f32 %0, %1, %2" : "+t"(nonfused) : "t"(values[4]), "t"(values[5]));
    values[22] = nonfused;
    float fixed = values[4];
    __asm__ volatile("vcvt.s32.f32 %0, %0, #8" : "+t"(fixed));
    values[23] = fixed;
    __asm__ volatile("vcvt.f32.s32 %0, %0, #8" : "+t"(fixed));
    values[24] = fixed;
    mailbox[10] = 0x50415353u;
    for (;;) {}
}
__attribute__((section(".vectors"), used)) const word vectors[] = { 0x20004000u, (word)Reset_Handler };
`;
const linker = `ENTRY(Reset_Handler)
SECTIONS { .vectors 0x08000000 : { KEEP(*(.vectors)) } .text : { *(.text*) *(.rodata*) } .ARM.exidx : { *(.ARM.exidx*) } }
`;

test('Wicro compiles and links Armv8.1-M Helium instructions', async () => {
    const wicro = process.env.WICRO_DIR || path.resolve(__dirname, '../../../../wicro');
    const llvmPath = process.env.WICRO_LLVM || path.join(wicro, 'toolchain/llvm-wasm/cache/llvm.wasm');
    const { LlvmWasmToolchain } = await import(pathToFileURL(path.join(wicro, 'packages/runtime/src/index.js')).href);
    const toolchain = new LlvmWasmToolchain({ llvmPath });
    const heliumSource = `
void Reset_Handler(void) {
    __asm__ volatile("vadd.i32 q0, q1, q2\\nvadd.f32 q0, q1, q2" ::: "q0");
    for (;;) {}
}
`;
    for (const cpu of ['cortex-m55', 'cortex-m85']) {
        const target = 'armv8m-mainline';
        const compiled = await toolchain.compileSource(heliumSource, target, { mcpu: cpu },
            { compilerFlags: ['-ffreestanding', '-march=armv8.1-m.main+mve.fp', '-mfloat-abi=hard'] });
        const linked = await toolchain.linkElf({ objects: [compiled.object], target, targetOptions: { mcpu: cpu },
            linkerScripts: { 'generic.ld': linker }, entry: 'Reset_Handler', emitBinary: false });
        assert.ok(linked.elf.length > 0, `${cpu} did not produce an ELF`);
    }
});

test('Wicro scalar workload compiles and executes on generic M55 and M85 cores', async () => {
    const wicro = process.env.WICRO_DIR || path.resolve(__dirname, '../../../../wicro');
    const records = ['cortex-m55', 'cortex-m85'].map(cpu => ({ cpu }));
    const results = await buildWorkloads(wicro, records);
    for (const record of records) {
        assert.equal(results[record.cpu].build, 'passed', results[record.cpu].error);
        assert.equal(results[record.cpu].execution, 'passed', results[record.cpu].error);
        assert.equal(record.build, 'generic-core-passed');
        assert.equal(record.execution, 'generic-core-passed');
    }
});

test('Wicro compiles CMSIS Core access for Armv8.1-M', { skip: (!process.env.CMSIS_CORE_DIR || !process.env.LLVM_RESOURCE_INCLUDE) && 'Set CMSIS_CORE_DIR and LLVM_RESOURCE_INCLUDE' }, async () => {
    const wicro = process.env.WICRO_DIR || path.resolve(__dirname, '../../../../wicro');
    const llvmPath = process.env.WICRO_LLVM || path.join(wicro, 'toolchain/llvm-wasm/cache/llvm.wasm');
    const { LlvmWasmToolchain } = await import(pathToFileURL(path.join(wicro, 'packages/runtime/src/index.js')).href);
    const toolchain = new LlvmWasmToolchain({ llvmPath });
    for (const [cpu, header] of [['cortex-m55', 'core_cm55.h'], ['cortex-m85', 'core_cm85.h']]) {
        const cmsisSource = `
#define __FPU_PRESENT 1U
#define __DSP_PRESENT 1U
#define __NVIC_PRIO_BITS 4U
typedef enum { SysTick_IRQn = -1, Test_IRQn = 0 } IRQn_Type;
#include "${header}"
#include <arm_mve.h>
void Reset_Handler(void) {
    volatile unsigned int *mailbox = (volatile unsigned int *)0x20000000;
    mailbox[0] = SCB_GetFPUType();
    mailbox[1] = SCB_GetMVEType();
    NVIC_EnableIRQ(Test_IRQn);
    uint32x4_t vector = vld1q_u32((const uint32_t *)0x20000020);
    vst1q_u32((uint32_t *)0x20000030, vaddq_u32(vector, vector));
    for (;;) {}
}
`;
        const target = 'armv8m-mainline';
        const compiled = await toolchain.compileSource(cmsisSource, target, { mcpu: cpu }, {
            compilerFlags: ['-ffreestanding', '-march=armv8.1-m.main+mve.fp', '-mfloat-abi=hard'],
            includeDirs: ['/sdk', '/compiler'], preopens: {
                '/sdk': path.resolve(process.env.CMSIS_CORE_DIR),
                '/compiler': path.resolve(process.env.LLVM_RESOURCE_INCLUDE)
            }
        });
        const linked = await toolchain.linkElf({ objects: [compiled.object], target, targetOptions: { mcpu: cpu },
            linkerScripts: { 'generic.ld': linker }, entry: 'Reset_Handler', emitBinary: false });
        assert.ok(linked.elf.length > 0, `${cpu} did not produce an ELF`);
    }
});

test('Wicro hard-float DSP and FPU workloads execute on generic cores', async () => {
    const wicro = process.env.WICRO_DIR || path.resolve(__dirname, '../../../../wicro');
    const llvmPath = process.env.WICRO_LLVM || path.join(wicro, 'toolchain/llvm-wasm/cache/llvm.wasm');
    const { LlvmWasmToolchain } = await import(pathToFileURL(path.join(wicro, 'packages/runtime/src/index.js')).href);
    const toolchain = new LlvmWasmToolchain({ llvmPath });
    const binary = fs.readFileSync(path.join(__dirname, '../wasm/dist/cortex_emu.wasm'));
    const { instance } = await WebAssembly.instantiate(binary, { env: { cortex_emu_custom_v1: () => 0 } });
    const emu = instance.exports;
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-wicro-'));
    try {
        for (const [cpu, core, target, fpu] of [['cortex-m4', 3, 'armv7e-m', 'fpv4-sp-d16'],
            ['cortex-m7', 5, 'armv7e-m', 'fpv5-sp-d16'],
            ['cortex-m33', 4, 'armv8m-mainline', 'fpv5-sp-d16']]) {
            const compiled = await toolchain.compileSource(source, target, { mcpu: cpu },
                { compilerFlags: ['-ffreestanding', '-fno-builtin', '-Os', `-mfpu=${fpu}`, '-mfloat-abi=hard'] });
            const linked = await toolchain.linkElf({ objects: [compiled.object], target, targetOptions: { mcpu: cpu },
                linkerScripts: { 'generic.ld': linker }, entry: 'Reset_Handler', emitBinary: false });
            const elf = path.join(directory, `${cpu}.elf`);
            fs.writeFileSync(elf, linked.elf);
            const disassembly = spawnSync('arm-none-eabi-objdump', ['-d', elf], { encoding: 'utf8' });
            assert.equal(disassembly.status, 0, disassembly.stderr);
            for (const instruction of ['sadd8', 'qsub16', 'uasx', 'smuad', 'usad8', 'smlawb', 'smmlar', 'vadd.f32', 'vneg.f32', 'vdiv.f32', 'vsqrt.f32', 'vfma.f32', 'vmla.f32', 'vcvt.s32.f32', 'vcvt.f32.s32', 'vcmp.f32', 'vmrs'])
                assert.ok(disassembly.stdout.includes(instruction), `${cpu} did not emit ${instruction}`);
            emu.initialize();
            const handle = emu.cortex_emu_create();
            assert.equal(emu.cortex_emu_configure_memory(handle, core, 0x08000000, 65536, 0x20000000, 16384, 0), 0);
            assert.equal(emu.cortex_emu_configure_fpu(handle, 1), 0);
            const imageAddress = emu.cortex_emu_image_scratch(linked.elf.length);
            new Uint8Array(emu.memory.buffer, imageAddress, linked.elf.length).set(linked.elf);
            assert.equal(emu.cortex_emu_load_elf_flash(handle, imageAddress, linked.elf.length), 0);
            emu.cortex_emu_reset(handle);
            emu.cortex_emu_write32(handle, 0xe000ed88, 0x00f00000);
            const values = [0x7f80ff01, 0x018001ff, 0x7fff8000, 0xffff0001, 0x3fc00000, 0x40100000];
            values.forEach((value, index) => emu.cortex_emu_write32(handle, 0x20000000 + index * 4, value));
            let faultPc = 0;
            for (let step = 0; step < 2000; ++step) {
                faultPc = emu.cortex_emu_get_reg(handle, 15) >>> 0;
                emu.cortex_emu_step(handle);
                if (emu.cortex_emu_get_fault_count(handle) || (emu.cortex_emu_read32(handle, 0x20000028) >>> 0) === 0x50415353) break;
            }
            const actual = [6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24].map(index => emu.cortex_emu_read32(handle, 0x20000000 + index * 4) >>> 0);
            assert.deepEqual(actual, [0x80000000, 0x7fff8000, 0xffff0001, 0x40700000, 0x50415353, 0x00bd42ff, 634, 0x80fe027d, 0x80bec27d, 0xbfc00000, 0x3f2aaaab, 0x10, 0x3fc00000, 0x409c0000, 1, 0x80000010, 0x409c0000, 0x180, 0x3fc00000],
                `${cpu}: faults=${emu.cortex_emu_get_fault_count(handle)}, instruction PC=${faultPc.toString(16)}\n${disassembly.stdout}`);
            assert.equal(emu.cortex_emu_get_fault_count(handle), 0);
            emu.cortex_emu_destroy(handle);
        }
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
});