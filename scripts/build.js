#!/usr/bin/env node
/**
 * build.js — Cross-platform (Windows + Linux + macOS) WASM build for cortex-emu.
 *
 * Toolchain: LLVM  (clang / clang++ / wasm-ld)
 *   Linux/macOS:  apt install clang lld   (or brew install llvm)
 *   Windows:      choco install llvm       (or download from https://llvm.org)
 *
 * Usage:
 *   node scripts/build.js              # build → wasm/dist/cortex_emu.wasm
 *   node scripts/build.js --clean      # clean dist/ then build
 */

const { execFileSync } = require('child_process')
const fs   = require('fs')
const path = require('path')
const os   = require('os')

const ROOT    = path.resolve(__dirname, '..')
const WASM_DIR = path.join(ROOT, 'wasm')
const DIST    = path.join(WASM_DIR, 'dist')
const isWin   = os.platform() === 'win32'
const EXE     = isWin ? '.exe' : ''

/* ── Source files ─────────────────────────────────────────────────────── */
const LIB_SOURCES = [
    'src/emu_machine.c',
    'src/emu_wcet.c',
    'src/rp2350_device.c',
    'src/rp2350_periph.c',
    'src/rp2350_rv.c',
    'src/ch32v003_device.c',
    'src/ch32v003.c',
    'src/esp32c3_device.c',
    'src/esp32c3.c',
    'src/ch32v_v4_device.c',
    'src/ch32v_v4.c',
    'src/esp8266_device.c',
    'src/esp8266.c',
    'src/esp32_device.c',
    'src/esp32.c',
    'src/backend_cortex_m.c',
    'src/backend_riscv.c',
    'src/cpu_riscv.c',
    'src/backend_xtensa.c',
    'src/backend_mcs51.c',
    'src/backend_armv5.c',
    'src/bl2028n.c',
    'src/n76e003.c',
    'src/n76e003_spi.c',
    'src/n76e003_i2c.c',
    'src/n76e003_uart.c',
    'src/cpu_xtensa.c',
    'src/cortex_emu.c',
    'src/cpu_thumb16.c',
    'src/cpu_thumb32.c',
    'src/cpu_exceptions.c',
    'src/periph_dispatch.c',
    'src/periph_nvic_systick.c',
    'src/periph_gpio.c',
    'src/periph_rcc.c',
    'src/periph_adc.c',
    'src/periph_flash.c',
    'src/periph_timers.c',
    'src/periph_dma.c',
    'src/periph_uart.c',
    'src/periph_spi_i2c.c',
    'src/periph_can.c',
    'src/periph_misc.c',
    'src/periph_nrf52840.c',
    'src/periph_w600.c',
].map(f => path.join(ROOT, f))


const GLUE_SOURCE = path.join(WASM_DIR, 'wasm_glue.c')

/* ── Tool discovery ───────────────────────────────────────────────────── */
function findTool(names) {
    for (const name of names) {
        try {
            execFileSync(isWin ? 'where' : 'which', [name + EXE], { stdio: 'pipe' })
            return name + EXE
        } catch { /* not found, try next */ }
    }
    return null
}

const clang  = process.env.CLANG  || findTool(['clang++', 'clang'])
const wasmLd = process.env.WASM_LD || findTool(['wasm-ld', 'wasm-ld-18', 'wasm-ld-17', 'wasm-ld-16'])

if (!clang)  { console.error('error: clang/clang++ not found. Install LLVM.'); process.exit(1) }
if (!wasmLd) { console.error('error: wasm-ld not found. Install LLVM/LLD.');  process.exit(1) }

/* ── Parse args ───────────────────────────────────────────────────────── */
if (process.argv.includes('--clean')) {
    fs.rmSync(DIST, { recursive: true, force: true })
}
fs.mkdirSync(DIST, { recursive: true })

/* ── Compile ──────────────────────────────────────────────────────────── */
const SOFTFLOAT_DIR = path.join(ROOT, 'third_party/softfloat')
const SOFTFLOAT_SOURCES = fs.readdirSync(path.join(SOFTFLOAT_DIR, 'source'))
    .filter(name => name.endsWith('.c')).map(name => path.join(SOFTFLOAT_DIR, 'source', name))
const SOURCES = [...LIB_SOURCES, ...SOFTFLOAT_SOURCES, GLUE_SOURCE]
const OBJECTS = []

const CFLAGS = [
    '--target=wasm32-undefined-undefined-wasm',
    '-x', 'c',
    '-Wall',
    '-std=c11',
    '-nostdlib',
    '-O3',
    '-flto',
    '-mbulk-memory',
    '-fvisibility=hidden',
    '-I' + path.join(WASM_DIR, 'include'),
    '-I' + path.join(ROOT, 'include'),
    '-I' + path.join(ROOT, 'src'),
    '-I' + path.join(SOFTFLOAT_DIR, 'include'),
]

console.log(`Compiling with ${clang} --target=wasm32-undefined-undefined-wasm ...`)
for (const src of SOURCES) {
    const obj = path.join(DIST, path.relative(ROOT, src).replace(/[\\/]/g, '_').replace(/\.c$/, '') + '.o')
    execFileSync(clang, [...CFLAGS, '-c', src, '-o', obj], { stdio: 'inherit' })
    OBJECTS.push(obj)
}

/* ── Link ─────────────────────────────────────────────────────────────── */
const WASM_OUT = path.join(DIST, 'cortex_emu.wasm')
const LDFLAGS = [
    '--no-entry',
    '--export-dynamic',
    '--lto-O3',
]

console.log(`Linking with ${wasmLd} ...`)
execFileSync(wasmLd, [...LDFLAGS, ...OBJECTS, '-o', WASM_OUT], { stdio: 'inherit' })

/* ── Clean up object files ────────────────────────────────────────────── */
for (const obj of OBJECTS) {
    try { fs.unlinkSync(obj) } catch { /* ignore */ }
}

const stat = fs.statSync(WASM_OUT)
const sizeKB = (stat.size / 1024).toFixed(0)
console.log(`Built: ${WASM_OUT} (${sizeKB} KB)`)
