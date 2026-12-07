'use strict';

const path = require('node:path');
const { pathToFileURL } = require('node:url');

async function buildImage(source) {
    const wicro = process.env.WICRO_DIR || path.resolve(__dirname, '../../../../wicro');
    const llvmPath = process.env.WICRO_LLVM || path.join(wicro, 'toolchain/llvm-wasm/cache/llvm.wasm');
    const { LlvmWasmToolchain } = await import(pathToFileURL(path.join(wicro, 'packages/runtime/src/index.js')).href);
    const toolchain = new LlvmWasmToolchain({ llvmPath });
    const compiled = await toolchain.compileSource(source, 'armv7e-m', { mcpu: 'cortex-m4' }, { language: 'assembly' });
    const linked = await toolchain.linkElf({ objects: [compiled.object], target: 'armv7e-m', entry: 'Reset_Handler', emitBinary: false,
        linkerScripts: { 'test.ld': 'ENTRY(Reset_Handler)\nSECTIONS { . = 0; .vectors : { KEEP(*(.vectors)) } .text : { *(.text*) *(.rodata*) } }\n' } });
    return linked.elf;
}

module.exports = { buildImage };