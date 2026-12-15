#!/usr/bin/env node
/**
 * test.js — Cross-platform test runner for cortex-emu.
 *
 * 1. Builds the WASM module (via scripts/build.js)
 * 2. Instantiates it in Node.js and runs a sanity check
 *
 * Usage:
 *   node scripts/test.js              # full test (build + WASM check)
 *   node scripts/test.js --skip-build # only run WASM check (assume already built)
 */

const { execFileSync } = require('child_process')
const fs   = require('fs')
const path = require('path')
const os = require('os')

const ROOT     = path.resolve(__dirname, '..')
const WASM_PATH = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm')

let passed = 0
let failed = 0
const expectedNativeTraces = []

function assert(cond, msg) {
    if (cond) {
        passed++
        console.log(`  ✓ ${msg}`)
    } else {
        failed++
        console.error(`  ✗ ${msg}`)
    }
}

async function main() {
    /* ── Step 1: Build ─────────────────────────────────────────────────── */
    if (!process.argv.includes('--skip-build')) {
        console.log('Building WASM module ...')
        execFileSync(process.execPath, [path.join(__dirname, 'build.js'), '--clean'], { stdio: 'inherit' })
        console.log('')
    }

    /* ── Step 2: Load WASM module ──────────────────────────────────────── */
    if (!fs.existsSync(WASM_PATH)) {
        console.error(`WASM not found: ${WASM_PATH}`)
        console.error('Run "npm run build" first.')
        process.exit(1)
    }

    console.log('Loading WASM module ...')
    const buf = fs.readFileSync(WASM_PATH)
    const { instance } = await WebAssembly.instantiate(buf, { env: { cortex_emu_custom_v1: () => 0 } })
    const ex = instance.exports
    assert(typeof ex.initialize === 'function', 'WASM exports initialize()')
    assert(typeof ex.cortex_emu_create === 'function', 'WASM exports cortex_emu_create()')

    /* ── Step 3: Sanity test (synthetic flash image) ───────────────────── */
    console.log('\nSanity test (synthetic flash image) ...')
    ex.initialize()
    const h = ex.cortex_emu_create()
    assert(h > 0, 'cortex_emu_create() returns non-null handle')

    /* Configure: M3, 128 KB flash, 8 KB SRAM, 48 MHz */
    ex.cortex_emu_configure(h, 2, 0x08000000, 128 * 1024, 0x20000000, 8 * 1024, 48000000)

    /* Flash: SP=0x20002000, PC=0x08000009, NOP NOP, B . B . */
    ex.cortex_emu_load_flash(h, 0x00, 0x20002000)
    ex.cortex_emu_load_flash(h, 0x04, 0x08000009)
    ex.cortex_emu_load_flash(h, 0x08, 0x46C046C0)
    ex.cortex_emu_load_flash(h, 0x0C, 0xE7FEE7FE)

    ex.cortex_emu_reset(h)
    const sp = ex.cortex_emu_get_reg(h, 13) >>> 0
    const pc = ex.cortex_emu_get_reg(h, 15) >>> 0
    assert(sp === 0x20002000, `SP after reset = 0x${sp.toString(16).toUpperCase()} (expected 0x20002000)`)
    assert(pc === 0x08000008, `PC after reset = 0x${pc.toString(16).toUpperCase()} (expected 0x08000008)`)

    for (let i = 0; i < 10; i++) ex.cortex_emu_step(h)
    assert(ex.cortex_emu_get_fault_count(h) === 0, 'No hard faults after 10 steps')
    assert(!ex.cortex_emu_is_lockup(h), 'CPU not in lockup')

    ex.cortex_emu_write32(h, 0x40021000, 1)
    assert((ex.cortex_emu_read32(h, 0x40021000) & 2) !== 0, 'Legacy RCC HSIRDY is unchanged')
    ex.cortex_emu_destroy(h)

    console.log('\nPacked saturation ...')
    for (const core of [2, 3, 4]) {
        ex.initialize()
        const sat = ex.cortex_emu_create()
        ex.cortex_emu_configure(sat, core, 0x08000000, 16384, 0x20000000, 2048, 8000000)
        ex.cortex_emu_load_flash(sat, 0, 0x20000800)
        ex.cortex_emu_load_flash(sat, 4, 0x08000009)
        for (const [encoding, source, dest, expected] of [
            [0x0007f321, 1, 0, 0xff80007f], [0x0207f3a3, 3, 2, 0x0000007f],
        ]) {
            ex.cortex_emu_load_flash(sat, 8, encoding)
            ex.cortex_emu_reset(sat)
            ex.cortex_emu_set_reg(sat, source, 0xff800100)
            ex.cortex_emu_set_reg(sat, dest, 0x12345678)
            const previousFaults = ex.cortex_emu_get_fault_count(sat)
            ex.cortex_emu_step(sat)
            const actual = ex.cortex_emu_get_reg(sat, dest) >>> 0
            const faults = ex.cortex_emu_get_fault_count(sat)
            assert(core === 2 ? faults > previousFaults && actual === 0x12345678 :
                faults === previousFaults && actual === expected && (ex.cortex_emu_get_reg(sat, 16) & (1 << 27)),
            `core ${core}: packed saturation ${encoding.toString(16)} respects DSP and Q`)
        }
        ex.cortex_emu_destroy(sat)
    }

    ex.initialize()
    const extended = ex.cortex_emu_create()
    assert(ex.cortex_emu_configure_memory(extended, 2, 0x10000000, 4 << 20, 0x20000000, 520 << 10, 150000000) === 0,
        'Large nonoverlapping flash and SRAM configure in WASM')
    ex.cortex_emu_load_flash(extended, (4 << 20) - 4, 0x10203040)
    ex.cortex_emu_write32(extended, 0x20081ffc, 0x50607080)
    assert(ex.cortex_emu_read32(extended, 0x103ffffc) === 0x10203040 &&
        ex.cortex_emu_read32(extended, 0x20081ffc) === 0x50607080 && ex.cortex_emu_read32(extended, 0) === 0,
        'Extended flash and SRAM do not alias one another or address zero')
    ex.cortex_emu_destroy(extended)

    const wrapper = fs.readFileSync(path.join(ROOT, 'wasm', 'cortex_emu.js'))
    const { default: CortexEmu } = await import('data:text/javascript;base64,' + wrapper.toString('base64'))
    const imageEmu = await new CortexEmu(WASM_PATH).initialize()
    const imageHandle = imageEmu.create()
    const imageFlash = 0x10000000
    const family = 0xe48bff59
    assert(imageEmu.configureMemory(imageHandle, CortexEmu.CORE_M33, imageFlash, 4096, 0x20000000, 4096, 0) === 0,
        'WASM checked Generic memory supports Cortex-M33 without an RP2350 profile')
    assert(imageEmu.configureMemory(imageHandle, CortexEmu.CORE_M7, imageFlash, 4096, 0x20000000, 4096, 0) === 0 &&
        imageEmu.read32(imageHandle, 0xe000ed00) === 0x410fc270,
        'WASM checked Generic memory supports Cortex-M7 with its own CPUID')
    assert(imageEmu.configureMemory(imageHandle, CortexEmu.CORE_M55, imageFlash, 4096, 0x20000000, 4096, 0) === 0 &&
        imageEmu.read32(imageHandle, 0xe000ed00) === 0x410fd221,
        'WASM checked Generic memory supports Cortex-M55 with its own CPUID')
    assert(imageEmu.configureMemory(imageHandle, CortexEmu.CORE_M85, imageFlash, 4096, 0x20000000, 4096, 0) === 0 &&
        imageEmu.read32(imageHandle, 0xe000ed00) === 0x410fd231,
        'WASM checked Generic memory supports Cortex-M85 with its own CPUID')
    assert(imageEmu.configureMemory(imageHandle, CortexEmu.CORE_M85 + 1, imageFlash, 4096, 0x20000000, 4096, 0) === -1,
        'WASM checked Generic memory rejects an unknown core')
    assert(imageEmu.configureMemory(imageHandle, CortexEmu.CORE_M3, imageFlash, 4 << 20, 0x20000000, 520 << 10, 0) === 0,
        'WASM image backing configured')
    assert(imageEmu.configureIrqCount(imageHandle, 52) === 0 && imageEmu.configureIrqCount(imageHandle, 65) === -1,
        'WASM checked Generic IRQ count is configurable')
    imageEmu.write32(imageHandle, 0xe000e104, 0xffffffff)
    assert(imageEmu.read32(imageHandle, 0xe000e104) === 0xfffff, 'WASM IRQ bank masks unimplemented lines')
    const elf = Buffer.alloc(88)
    elf.set([0x7f, 0x45, 0x4c, 0x46, 1, 1, 1])
    for (const [offset, word] of [[16, 0x00280002], [20, 1], [28, 52], [40, 0x00200034], [44, 1],
        [52, 1], [56, 84], [64, imageFlash], [68, 4], [72, 4], [84, 0x12345678]]) elf.writeUInt32LE(word, offset)
    assert(imageEmu.loadElfFlash(imageHandle, elf) === 0 && imageEmu.read32(imageHandle, imageFlash) === 0x12345678,
        'WASM ELF32 import writes flash at the physical address')
    const uf2 = Buffer.alloc(512)
    for (const [offset, word] of [[0, 0x0a324655], [4, 0x9e5d5157], [8, 0x2000], [12, imageFlash], [16, 4],
        [24, 1], [28, family], [32, 0xdeadbeef], [508, 0x0ab16f30]]) uf2.writeUInt32LE(word, offset)
    assert(imageEmu.loadUf2Flash(imageHandle, uf2, family + 1) === -1 && imageEmu.read32(imageHandle, imageFlash) === 0x12345678,
        'WASM UF2 family mismatch leaves flash unchanged')
    assert(imageEmu.loadUf2Flash(imageHandle, uf2, family) === 0 && imageEmu.read32(imageHandle, imageFlash) === 0xdeadbeef,
        'WASM UF2 import writes the validated payload')
    imageEmu.destroy(imageHandle)

    console.log('\nCross-core interrupt arbitration ...')
    for (const core of [0, 1, 2, 3]) {
        ex.initialize()
        const irq = ex.cortex_emu_create()
        ex.cortex_emu_configure(irq, core, 0x08000000, 128 * 1024, 0x20000000, 8 * 1024, 48000000)
        ex.cortex_emu_load_flash(irq, 0x00, 0x20002000)
        ex.cortex_emu_load_flash(irq, 0x04, 0x08000201)
        ex.cortex_emu_load_flash(irq, 15 * 4, 0x08000203)
        ex.cortex_emu_load_flash(irq, 44 * 4, 0x08000205)
        ex.cortex_emu_load_flash(irq, 47 * 4, 0x08000207)
        ex.cortex_emu_load_flash(irq, 0x200, 0xe7fee7fe)
        ex.cortex_emu_load_flash(irq, 0x204, 0xe7fee7fe)
        ex.cortex_emu_reset(irq)
        ex.cortex_emu_write32(irq, 0xe000e100, 0x80000000)
        ex.cortex_emu_write32(irq, 0xe000e200, 0x80000000)
        ex.cortex_emu_step(irq)
        assert((ex.cortex_emu_get_reg(irq, 16) & 0x1ff) === 47, `Core ${core}: IRQ31 is independent of SysTick`)

        ex.cortex_emu_reset(irq)
        ex.cortex_emu_write32(irq, 0xe000ed20, 0xf0000000)
        ex.cortex_emu_write32(irq, 0xe000e41c, 0x20)
        ex.cortex_emu_write32(irq, 0xe000e100, 1 << 28)
        ex.cortex_emu_write32(irq, 0xe000e014, 1000)
        ex.cortex_emu_write32(irq, 0xe000e010, 3)
        ex.cortex_emu_step(irq)
        ex.cortex_emu_write32(irq, 0xe000e010, 0)
        ex.cortex_emu_write32(irq, 0xe000e200, 1 << 28)
        ex.cortex_emu_step(irq)
        assert((ex.cortex_emu_get_reg(irq, 16) & 0x1ff) === 44, `Core ${core}: highest pending priority wins`)

        ex.cortex_emu_reset(irq)
        ex.cortex_emu_load_flash(irq, 45 * 4, 0x08000207)
        ex.cortex_emu_write32(irq, 0xe000e41c, 0xc0c0)
        ex.cortex_emu_write32(irq, 0xe000e100, (1 << 28) | (1 << 29))
        ex.cortex_emu_write32(irq, 0xe000e200, 1 << 28)
        ex.cortex_emu_step(irq)
        ex.cortex_emu_write32(irq, 0xe000e200, 1 << 29)
        ex.cortex_emu_step(irq)
        assert((ex.cortex_emu_get_reg(irq, 16) & 0x1ff) === 44, `Core ${core}: equal priority does not preempt`)
        ex.cortex_emu_write32(irq, 0xe000e41c, 0x40c0)
        ex.cortex_emu_step(irq)
        assert((ex.cortex_emu_get_reg(irq, 16) & 0x1ff) === 45, `Core ${core}: higher priority preempts`)

        ex.cortex_emu_reset(irq)
        const timerIrq = core < 2 ? 16 : 29
        ex.cortex_emu_load_flash(irq, (timerIrq + 16) * 4, 0x08000205)
        ex.cortex_emu_write32(irq, 0xe000e100, 1 << timerIrq)
        ex.cortex_emu_write32(irq, 0x4000042c, 5)
        ex.cortex_emu_write32(irq, 0x4000040c, 1)
        ex.cortex_emu_write32(irq, 0x40000400, 1)
        for (let step = 0; step < 100 && (ex.cortex_emu_get_reg(irq, 16) & 0x1ff) !== timerIrq + 16; step++) ex.cortex_emu_step(irq)
        assert((ex.cortex_emu_get_reg(irq, 16) & 0x1ff) === timerIrq + 16, `Core ${core}: existing TIM3 interrupt mapping`)
        ex.cortex_emu_destroy(irq)
    }

    console.log('\nSTM32F401 GPIOC test ...')
    ex.initialize()
    const f401 = ex.cortex_emu_create()
    ex.cortex_emu_configure(f401, 3, 0x08000000, 256 * 1024, 0x20000000, 64 * 1024, 84000000)
    assert(ex.cortex_emu_set_device(f401, 1) === 0, 'Select STM32F401 model')
    ex.cortex_emu_reset(f401)
    ex.cortex_emu_write32(f401, 0x40020814, 0x2000)
    ex.cortex_emu_write32(f401, 0x40023830, 4)
    assert(ex.cortex_emu_read32(f401, 0x40020814) === 0, 'Clock-gated write did not change GPIOC')
    ex.cortex_emu_write32(f401, 0x40020818, 0x20002000)
    assert(ex.cortex_emu_read32(f401, 0x40020814) === 0x2000, 'GPIOC BSRR gives set priority')
    ex.cortex_emu_write32(f401, 0x40020800, 0xdead0000)
    assert((ex.cortex_emu_read32(f401, 0x40020800) >>> 0) === 0xdead0000, 'GPIOC register preserves sentinel-valued data')
    ex.cortex_emu_write32(f401, 0x40023834, 0x80)
    assert((ex.cortex_emu_read32(f401, 0x50000040) >>> 0) === 0x4f54281a, 'OTG FS core identity')
    assert((ex.cortex_emu_read32(f401, 0x50000010) >>> 0) === 0x80000000, 'OTG FS AHB idle')
    ex.cortex_emu_write32(f401, 0x50000008, 0x181)
    ex.cortex_emu_write32(f401, 0x5000000c, 0x1c40)
    ex.cortex_emu_write32(f401, 0x50000018, 0xc3010)
    assert(ex.cortex_emu_read32(f401, 0x50000008) === 0x181 && ex.cortex_emu_read32(f401, 0x5000000c) === 0x1c40 && ex.cortex_emu_read32(f401, 0x50000018) === 0xc3010, 'OTG FS configuration readback')
    ex.cortex_emu_reset(f401)
    assert(ex.cortex_emu_read32(f401, 0x40023834) === 0, 'OTG FS clock resets disabled')
    ex.cortex_emu_read32(f401, 0x40023810)
    assert(ex.cortex_emu_is_halted(f401) && (ex.cortex_emu_get_unhandled_peripheral(f401) >>> 0) === 0x40023810, 'Unsupported F401 peripheral halts with address')
    ex.cortex_emu_destroy(f401)
    console.log('\nSTM32C0 RCC and flash regression tests ...')
    ex.initialize()
    const c0 = ex.cortex_emu_create()
    ex.cortex_emu_configure(c0, 1, 0x08000000, 32768, 0x20000000, 6144, 48000000)
    ex.cortex_emu_set_stm32c0(c0, 1)
    ex.cortex_emu_load_flash(c0, 0, 0x20001800)
    ex.cortex_emu_load_flash(c0, 4, 0x08000009)
    ex.cortex_emu_load_flash(c0, 8, 0xE7FEE7FE)
    ex.cortex_emu_reset(c0)
    const read = address => ex.cortex_emu_read32(c0, address) >>> 0
    const write = (address, value) => ex.cortex_emu_write32(c0, address, value)
    const control = 0x40022014
    const status = 0x40022010
    const target = 0x08001000
    write(0x40021000, 1 << 8)
    assert((read(0x40021000) & (1 << 10)) !== 0, 'C0 HSION enables HSIRDY bit 10')
    write(0x40021000, 0)
    assert((read(0x40021000) & (1 << 10)) === 0, 'C0 HSI disable clears HSIRDY')
    write(0x40021008, 3)
    assert((read(0x40021008) & 0x3F) === 27, 'C0 CFGR SWS mirrors SW at bit 3')
    write(0x40021060, 1)
    assert((read(0x40021060) & 3) === 3, 'C0 LSION enables LSIRDY')
    write(0x40021060, 0)
    assert((read(0x40021060) & 3) === 0, 'C0 LSI disable clears LSIRDY')
    write(0x40022000, 1)
    assert(read(0x40022000) === 1, 'Flash latency configuration reads back')
    write(0x40012428, 1 << 6)
    write(0x40012408, 0x10000001)
    write(0x40012408, 0x10000004)
    assert((read(0x40012408) & 5) === 5 && !(read(0x40012400) & 4),
        'C0 ADC conversion is scheduled rather than completing during the register write')
    ex.cortex_emu_run(c0, 2048)
    assert((read(0x40012408) & 1) === 1 && (read(0x40012400) & 0x0C) === 0x0C,
        'C0 ADC command writes preserve ADEN and complete the selected conversion')
    write(0x40012408, 0x10000002)
    write(0x40021038, 1)
    write(0x40020808, 5)
    write(0x40020034, 2)
    write(0x40020038, 0x40012440)
    write(0x4002003C, 0x20001000)
    write(0x40020030, 0xAA1)
    ex.cortex_emu_set_adc_channel_value(c0, 6, 123)
    ex.cortex_emu_set_adc_channel_value(c0, 7, 234)
    write(0x4001240C, 0x203003)
    write(0x40012410, 0x4000000D)
    write(0x40012428, 0xFFFFFF76)
    write(0x40012400, 0xFFFFFFFF)
    write(0x40012408, 0x10000001)
    write(0x40012408, 0x10000004)
    ex.cortex_emu_run(c0, 10000)
    assert(read(0x20001000) === 123 * 16 && read(0x20001004) === 234 * 16,
        'C0 ADC configurable scan and oversampling feed circular DMA in channel order')
    assert(read(0x4002003C) === 0x20001000 && read(0x40020038) === 0x40012440 && (read(0x40020030) & 1),
        'C0 circular DMA retains programmed addresses and stays enabled')
    ex.cortex_emu_reset(c0)
    assert((read(0x40021000) & 0x500) === 0x500, 'C0 reset enables the HSI reset clock')
    write(0x40013800, 13)
    assert((read(0x4001381C) & 0x600000) === 0x600000, 'C0 UART acknowledges enabled TX and RX')
    write(0x40013800, 0)
    assert((read(0x4001381C) & 0x600000) === 0, 'C0 UART disable clears acknowledgements')
    write(0x40021034, 2)
    write(0x50000400, 0xA000)
    write(0x40021040, 0x4000)
    write(0x4001380C, 104)
    write(0x40013800, 9)
    write(0x40013828, 0x55)
    ex.cortex_emu_run(c0, 100)
    assert(!(read(0x4001381C) & 0x40), 'C0 UART TC stays clear before a complete frame')
    ex.cortex_emu_run(c0, 1100)
    assert((read(0x4001381C) & 0xC0) === 0xC0, 'C0 UART TXE/TC complete after the baud-derived frame deadline')
    write(0x40013800, 0x2000000D)
    write(0x40013808, 0x10000000)
    write(0xE000E280, 1 << 27)
    ex.cortex_emu_uart_receive(c0, 0, 0x41)
    assert((read(0x4001381C) & 0x4000000) && (read(0xE000E200) & (1 << 27)),
        'C0 USART FIFO RX threshold asserts its interrupt independently of RXNEIE')
    assert(read(0x40013824) === 0x41 && !(read(0x4001381C) & 0x4000020),
        'C0 USART RDR drains the FIFO and clears its threshold status')
    for (let byte = 0; byte < 9; byte++) ex.cortex_emu_uart_receive(c0, 0, byte)
    assert((read(0x4001381C) & 0x1000008) === 0x1000008 &&
        Array.from({ length: 8 }, () => read(0x40013824)).every((byte, index) => byte === index),
        'C0 USART eight-entry RX FIFO preserves unread bytes and signals overrun')
    write(0x40013820, 8)
    write(0x40013808, 0x14000000)
    assert(read(0x40013808) === 0x10000000, 'C0 USART ignores threshold configuration changes while enabled')
    write(0x40013800, 0)
    write(0x40013808, 0x14000000)
    write(0x40013800, 0x2000000D)
    for (let byte = 0; byte < 3; byte++) ex.cortex_emu_uart_receive(c0, 0, byte)
    assert(!(read(0x4001381C) & 0x4000000), 'C0 USART half-full RX threshold waits for four bytes')
    ex.cortex_emu_uart_receive(c0, 0, 3)
    assert(read(0x4001381C) & 0x4000000, 'C0 USART half-full RX threshold asserts at four bytes')
    write(0x40013800, 0)
    write(0x50000400, 0xA000)
    write(0x40013808, 0)
    write(0x40013800, 0x2000000D)
    assert(ex.cortex_emu_uart_schedule_pin(c0, 23, 0xA6, 115385, 1) === 1,
        'C0 USART accepts scheduled RX frames on PB7 encoded as port times sixteen plus pin')
    ex.cortex_emu_run(c0, 100)
    assert(!(read(0x4001381C) & 0x20), 'C0 scheduled USART RX does not deliver RDR before a complete frame')
    ex.cortex_emu_run(c0, 1100)
    assert((read(0x4001381C) & 0x20) && read(0x40013824) === 0xA6,
        'C0 scheduled USART RX completes at its baud-derived frame deadline')
    ex.cortex_emu_uart_schedule_pin(c0, 23, 0xA5, 115385, 0)
    ex.cortex_emu_run(c0, 1200)
    assert((read(0x4001381C) & 2) && read(0x40013824) === 0xA5, 'C0 scheduled USART RX flags a low stop bit as framing error')
    write(0x40013820, 2)
    ex.cortex_emu_uart_read_tx(c0, 0)
    for (let byte = 0; byte < 8; byte++) write(0x40013828, byte)
    assert(!(read(0x4001381C) & 0x80), 'C0 USART full TX FIFO deasserts TXFNF')
    ex.cortex_emu_run(c0, 10000)
    assert(Array.from({ length: 8 }, () => ex.cortex_emu_uart_read_tx(c0, 0)).every((byte, index) => byte === index) &&
        (read(0x4001381C) & 0x8000C0) === 0x8000C0,
        'C0 USART TX FIFO preserves wire order and completes after all frames')
    write(0x40013808, 0x40)
    write(0x40021038, 1)
    write(0x40020800, 0x32)
    write(0x4002000C, 3)
    write(0x40020010, 0x40013824)
    write(0x40020014, 0x20001100)
    write(0x40020008, 0x83)
    for (let byte = 7; byte < 10; byte++) {
        ex.cortex_emu_uart_receive(c0, 0, byte)
        ex.cortex_emu_run(c0, 20)
    }
    assert((read(0x20001100) & 0xFFFFFF) === 0x090807 && read(0x4002000C) === 0 && (read(0x40020008) & 1),
        'C0 USART DMAMUX RX request exhausts its DMA count while retaining EN')
    ex.cortex_emu_uart_receive(c0, 0, 0xAA)
    ex.cortex_emu_run(c0, 20)
    assert(read(0x4002000C) === 0 && (read(0x20001100) & 0xFFFFFF) === 0x090807 && read(0x40013824) === 0xAA,
        'C0 completed DMA channel does not consume another peripheral request while EN remains set')
    write(0x40013808, 0x80)
    write(0x40020804, 0x33)
    write(0x40020020, 3)
    write(0x40020024, 0x40013828)
    write(0x40020028, 0x20001100)
    write(0x4002001C, 0x91)
    ex.cortex_emu_run(c0, 4000)
    assert([7, 8, 9].every(byte => ex.cortex_emu_uart_read_tx(c0, 0) === byte) && read(0x40020020) === 0,
        'C0 USART DMAMUX TX request drains DMA bytes through timed FIFO frames')
    write(0x40013828, 0x5A)
    ex.cortex_emu_run(c0, 1100)
    ex.cortex_emu_set_gpio_input(c0, 0, 3)
    ex.cortex_emu_set_adc_channel_value(c0, 6, 789)
    write(0xE000ED0C, 0x05FA0004)
    assert(ex.cortex_emu_uart_read_tx(c0, 0) === 0x5A,
        'C0 system reset preserves bytes already transmitted to the external observer')
    assert(ex.cortex_emu_get_gpio_input(c0, 0) === 3, 'C0 reset preserves external GPIO input levels')
    write(0x40012428, 1 << 6)
    write(0x40012408, 5)
    ex.cortex_emu_run(c0, 2048)
    assert(read(0x40012440) === 789, 'C0 reset preserves external ADC channel levels')
    write(0x40021040, 0x00040000)
    write(0x40014828, 47)
    write(0x4001482C, 999)
    write(0x40014814, 1)
    assert(read(0x40014828) === 47 && read(0x4001482C) === 999 && (read(0x40014810) & 1),
        'TIM17 has independent prescaler, period and update status')
    write(0x4002103C, 2)
    write(0x40000428, 0)
    write(0x4000042C, 0xFFFF)
    write(0x40000414, 1)
    write(0x40000400, 1)
    const timerCycles = ex.cortex_emu_run(c0, 30)
    const beforeGate = read(0x40000424)
    write(0x4002103C, 0)
    ex.cortex_emu_run(c0, 30)
    write(0x4002103C, 2)
    assert(beforeGate === timerCycles && read(0x40000424) === beforeGate, 'C0 timer clock gating freezes the counter')
    write(0x40021008, 0x5000)
    write(0x40000414, 1)
    const dividedCycles = ex.cortex_emu_run(c0, 30)
    assert(read(0x40000424) === Math.floor(dividedCycles / 2), 'C0 timers follow APB prescaling and timer clock doubling')
    write(0x40021008, 0)
    write(0x40000400, 0)
    write(0x40000414, 1)
    write(0x40000428, 9)
    write(0x40000400, 1)
    const unbufferedCycles = ex.cortex_emu_run(c0, 30)
    assert(read(0x40000424) === unbufferedCycles, 'C0 PSC writes remain buffered until an update event')
    write(0x40000400, 0x80)
    write(0x40000428, 0)
    write(0x4000042C, 9)
    write(0x40000414, 1)
    write(0x4000042C, 99)
    write(0x40000400, 0x81)
    const preloadCycles = ex.cortex_emu_run(c0, 15)
    assert(read(0x40000424) === preloadCycles - 10, 'C0 ARR preload transfers at overflow rather than at register write')
    write(0x40000400, 0)
    write(0x4000042C, 9)
    write(0x40000410, 0)
    write(0x4000040C, 1)
    write(0xE000E280, 1 << 16)
    write(0x40000414, 1)
    assert((read(0x40000410) & 1) && (read(0xE000E200) & (1 << 16)), 'C0 timer software update requests its mapped IRQ')
    write(0x40000400, 2)
    write(0x40000410, 0)
    write(0x40000414, 1)
    assert(!(read(0x40000410) & 1), 'C0 timer UDIS suppresses update status')
    write(0x40000400, 4)
    write(0x40000414, 1)
    assert(!(read(0x40000410) & 1), 'C0 timer URS suppresses software-update status')
    write(0x4000040C, 0)
    write(0x40000400, 0)
    write(0x40000414, 1)
    write(0x40000400, 9)
    ex.cortex_emu_run(c0, 15)
    assert(!(read(0x40000400) & 1) && read(0x40000424) === 0, 'C0 one-pulse mode stops exactly at its update event')
    write(0x40000400, 0x10)
    write(0x40000414, 1)
    write(0x40000400, 0x11)
    const downCycles = ex.cortex_emu_run(c0, 3)
    assert(read(0x40000424) === 9 - downCycles, 'C0 downcounter reloads ARR on UG and counts downward')
    write(0x40000400, 0)
    write(0x40021034, 1)
    write(0x50000000, 0x20)
    write(0x50000020, 0x500)
    write(0x40021040, 0x40800)
    write(0x40012C1C, 0x68)
    write(0x40012C2C, 99)
    write(0x40012C3C, 40)
    write(0x40012C20, 0x100)
    write(0x40012C44, 0x8000)
    write(0x40012C14, 1)
    assert(read(0x50000010) & 4, 'C0 TIM1_CH3 AF5 drives PA2 high below its PWM compare')
    write(0x40012C24, 50)
    assert(!(read(0x50000010) & 4), 'C0 TIM1_CH3 drives PA2 low above its PWM compare')
    write(0x40012C3C, 70)
    assert(!(read(0x50000010) & 4), 'C0 PWM compare preload does not change the active pad output early')
    write(0x40012C14, 1)
    write(0x40012C24, 50)
    assert(read(0x50000010) & 4, 'C0 PWM compare preload transfers on update')
    write(0x40012C44, 0)
    assert(!(read(0x50000010) & 4), 'C0 PWM main-output disable releases its alternate-function output')
    ex.cortex_emu_load_flash(c0, 0, 0x200017E0)
    ex.cortex_emu_load_flash(c0, 4, 0x08000009)
    ex.cortex_emu_load_flash(c0, 8, 0xE7FEE7FE)
    ex.cortex_emu_load_flash(c0, 0x1000 + 38 * 4, 0x080010C1)
    ex.cortex_emu_load_flash(c0, 0x10C0, 0xE7FEE7FE)
    ex.cortex_emu_reset(c0)
    write(0xE000ED08, 0x08001000)
    write(0xE000E100, 1 << 22)
    ex.cortex_emu_trigger_irq(c0, 22)
    ex.cortex_emu_run(c0, 100)
    assert(read(0xE000ED08) === 0x08001000 && ex.cortex_emu_get_reg(c0, 15) === 0x080010C0,
        'Cortex-M0+ IRQ fetches relocated VTOR vector')
    ex.cortex_emu_reset(c0)
    ex.cortex_emu_load_flash(c0, 0x10C0, 0xBF004770)
    write(0xE000ED08, 0x08001000)
    write(0x4002103C, 2)
    write(0x4000042C, 0xFFFF)
    write(0x40000400, 1)
    write(0xE000E100, 1 << 22)
    ex.cortex_emu_trigger_irq(c0, 22)
    const entryCycles = ex.cortex_emu_step(c0)
    assert(entryCycles === 16 && read(0x40000424) === 16 && ex.cortex_emu_get_active_exception(c0) === 38,
        'C0 nominal exception entry advances peripherals during sixteen stacking clocks')
    const returnCycles = ex.cortex_emu_step(c0)
    assert(returnCycles >= 15 && read(0x40000424) === entryCycles + returnCycles &&
        ex.cortex_emu_get_active_exception(c0) === 0,
        'C0 nominal exception return advances peripherals during unstacking')
    ex.cortex_emu_reset(c0)
    ex.cortex_emu_load_flash(c0, 8, 0x8410F3EF)
    ex.cortex_emu_load_flash(c0, 12, 0xF3832301)
    ex.cortex_emu_load_flash(c0, 16, 0xF3EF8810)
    ex.cortex_emu_load_flash(c0, 20, 0xE7FE8510)
    for (let step = 0; step < 4; step++) ex.cortex_emu_step(c0)
    assert(ex.cortex_emu_get_fault_count(c0) === 0 && ex.cortex_emu_get_reg(c0, 4) === 0 &&
        ex.cortex_emu_get_reg(c0, 5) === 1, 'ARMv6-M MRS/MSR PRIMASK round trip executes')
    ex.cortex_emu_reset(c0)
    write(0x40012408, 1)
    write(0x40012408, 3)
    assert((read(0x40012408) & 3) === 0 && (read(0x40012400) & 1) === 0,
        'C0 ADDIS completes and clears ADEN and ADRDY')
    write(0x40021038, 1)
    ex.cortex_emu_load_flash(c0, 24, 0xE7FEBF00)
    for (const preferred of [-1, 0, 1, 2]) {
        ex.cortex_emu_set_reg(c0, 15, 0x08000018)
        for (let channel = 0; channel < 3; channel++) {
            const base = 0x40020008 + channel * 0x14
            write(base, 0)
            write(base + 0x04, 4)
            write(base + 0x08, 0x20001100)
            write(base + 0x0C, 0x20001120 + channel * 4)
            write(base, 0x4A01 | (channel === preferred ? 0x3000 : 0))
        }
        ex.cortex_emu_step(c0)
        const winner = preferred < 0 ? 0 : preferred
        assert([0, 1, 2].every(channel => read(0x4002000C + channel * 0x14) === (channel === winner ? 3 : 4)),
            'C0 DMA grants one ready channel by priority and channel-number tie break: ' + preferred)
    }
    for (let channel = 0; channel < 3; channel++) write(0x40020008 + channel * 0x14, 0)
    write(0x40021040, 0x4000)
    write(0x40013800, 5)
    write(0x40013808, 0x40)
    write(0x40020808, 0x32)
    write(0x4002000C, 4)
    write(0x40020008, 0x4A01)
    write(0x40020034, 1)
    write(0x40020038, 0x40013824)
    write(0x4002003C, 0x20001160)
    write(0x40020030, 0x3081)
    ex.cortex_emu_uart_receive(c0, 0, 0xA7)
    ex.cortex_emu_set_reg(c0, 15, 0x08000018)
    ex.cortex_emu_step(c0)
    assert(read(0x40020034) === 0 && read(0x4002000C) === 4 && (read(0x20001160) & 0xFF) === 0xA7,
        'C0 high-priority UART RX preempts a ready memory DMA channel')
    ex.cortex_emu_set_reg(c0, 15, 0x08000018)
    ex.cortex_emu_step(c0)
    assert(read(0x4002000C) === 3 && read(0x40020034) === 0,
        'C0 completed high-priority UART DMA does not starve a ready memory channel')
    for (let channel = 0; channel < 3; channel++) write(0x40020008 + channel * 0x14, 0)
    assert(read(control) === 0xC0000000, 'C0 flash and option registers start locked')
    write(target, 0)
    assert(read(target) === 0xFFFFFFFF, 'Locked flash cannot be programmed')
    write(0x40022008, 0x45670123)
    write(0x40022008, 0)
    assert((read(control) & 0x80000000) !== 0, 'Wrong second key keeps flash locked')
    write(0x40022008, 0x45670123)
    write(0x40022008, 0xCDEF89AB)
    assert((read(control) & 0x80000000) === 0, 'Correct key pair unlocks flash')
    write(status, 0xC3FB)
    write(control, 1)
    write(target, 0x12345678)
    assert(read(target) === 0xFFFFFFFF, 'First word alone does not program doubleword')
    write(target + 4, 0x87654321)
    assert(read(target) === 0x12345678 && read(target + 4) === 0x87654321,
        'Second word atomically commits doubleword')
    write(target, 0xFFFFFFFF)
    write(target + 4, 0xFFFFFFFF)
    assert(read(target) === 0x12345678 && (read(status) & 8) !== 0,
        'Reprogramming without erase is rejected')
    write(status, 0xC3FB)
    assert(read(status) === 0, 'Status flags are write-one-to-clear')
    write(control, 0x10012)
    assert(read(target) === 0xFFFFFFFF, 'PER plus STRT erases selected 2 KB page')
    write(control, 1)
    write(target + 4, 0)
    assert((read(status) & 32) !== 0 && read(target + 4) === 0xFFFFFFFF,
        'Unaligned doubleword start is rejected')
    write(0x4002202C, 0x00010000)
    assert(read(0x4002202C) === 255, 'Locked option fields cannot be modified')
    write(0x4002200C, 0x08192A3B)
    write(0x4002200C, 0x4C5D6E7F)
    assert((read(control) & 0x40000000) === 0, 'Option key pair unlocks option fields')
    write(0x4002202C, 0x00010000)
    ex.cortex_emu_load_flash(c0, 0, 0x11223344)
    write(control, 0x10002)
    assert(read(0x08000000) === 0x11223344 && (read(status) & 16) !== 0,
        'WRP Zone A prevents bootloader page erase')
    write(status, 0xC3FB)
    write(control, 1)
    write(0x08000000, 0)
    write(0x08000004, 0)
    assert(read(0x08000000) === 0x11223344 && (read(status) & 16) !== 0,
        'WRP Zone A prevents bootloader programming')
    write(0x40022030, 0x00020002)
    ex.cortex_emu_load_flash(c0, 0x1000, 0xAABBCCDD)
    write(control, 0x10012)
    assert(read(target) === 0xAABBCCDD, 'WRP Zone B prevents selected page erase')
    ex.cortex_emu_reset(c0)
    assert(read(control) === 0xC0000000 && read(0x4002202C) === 0x00010000,
        'CPU reset locks flash and preserves modeled option fields')
    ex.cortex_emu_destroy(c0)

    console.log('\nCore/profile isolation regression tests ...')
    for (const [core, name] of [[0, 'M0'], [1, 'M0+'], [2, 'M3'], [3, 'M4']]) {
        ex.initialize()
        const legacy = ex.cortex_emu_create()
        assert(legacy !== 0, `${name}: legacy instance allocation succeeds`)
        ex.cortex_emu_configure(legacy, core, 0x08000000, 32768, 0x20000000, 6144, 48000000)
        ex.cortex_emu_load_flash(legacy, 0, 0x200017E0)
        ex.cortex_emu_load_flash(legacy, 4, 0x08000009)
        ex.cortex_emu_load_flash(legacy, 8, 0xE7FEE7FE)
        ex.cortex_emu_reset(legacy)
        const get = address => ex.cortex_emu_read32(legacy, address) >>> 0
        const put = (address, value) => ex.cortex_emu_write32(legacy, address, value)
        put(0x40014814, 1)
        assert(get(0x40014810) === 0, `${name}: C0 TIM17 is not mapped in legacy profile`)
        put(0x40000428, 47)
        put(0x4000042C, 999)
        put(0x40000414, 1)
        assert(get(0x40000428) === 47 && get(0x4000042C) === 999 && (get(0x40000410) & 1),
            `${name}: legacy TIM3 register path remains independent`)
        put(0x40021000, 1)
        put(0x40021004, 3)
        put(0x40021008, 0x1357)
        assert((get(0x40021000) & 3) === 3 && get(0x40021004) === 15 && get(0x40021008) === 0,
            `${name}: legacy HSI and RCC CIR do not become C0 registers`)
        put(0x40013800, 13)
        assert((get(0x4001381C) & 0x600000) === 0, `${name}: C0 UART acknowledgement bits do not leak`)
        put(0x40012408, 3)
        assert(get(0x40012408) === 3 && (get(0x40012400) & 1),
            `${name}: legacy ADC enable behavior is unchanged`)
        ex.cortex_emu_destroy(legacy)
        const traces = []
        for (const profile of [0, 1]) {
            ex.initialize()
            const machine = ex.cortex_emu_create()
            assert(machine !== 0, `${name}, profile ${profile}: instance allocation succeeds`)
            ex.cortex_emu_configure(machine, core, 0x08000000, 32768, 0x20000000, 6144, 48000000)
            ex.cortex_emu_set_stm32c0(machine, profile)
            for (const [offset, value] of [[0, 0x200017E0], [4, 0x08000009],
                [8, 0x8410F3EF], [12, 0xF3832301], [16, 0xF3EF8810], [20, 0xE7FE8510]]) {
                ex.cortex_emu_load_flash(machine, offset, value)
            }
            ex.cortex_emu_reset(machine)
            const trace = []
            for (let step = 0; step < 4; step++) {
                const cycles = ex.cortex_emu_step(machine)
                const registers = Array.from({ length: 21 }, (_, index) => ex.cortex_emu_get_reg(machine, index) >>> 0)
                const state = [cycles, ...registers, ex.cortex_emu_get_fault_count(machine),
                    ex.cortex_emu_get_active_exception(machine)]
                trace.push(state)
                expectedNativeTraces.push(['TRACE', core, profile, step, ...state].join(':'))
            }
            assert(trace.every(state => state.at(-2) === 0) &&
                JSON.stringify(trace.map(state => state[16])) === JSON.stringify([0x0800000C, 0x0800000E, 0x08000012, 0x08000016]) &&
                ex.cortex_emu_get_reg(machine, 4) === 0 && ex.cortex_emu_get_reg(machine, 5) === 1,
                `${name}, profile ${profile}: exact PC steps and PRIMASK read/write`)
            traces.push(trace)
            ex.cortex_emu_reset(machine)
            ex.cortex_emu_load_flash(machine, 8, 0xE7FEE7FE)
            ex.cortex_emu_load_flash(machine, 0x40, 0x08000081)
            ex.cortex_emu_load_flash(machine, 0x80, 0xE7FEE7FE)
            ex.cortex_emu_load_flash(machine, 0x1040, 0x08001081)
            ex.cortex_emu_load_flash(machine, 0x1080, 0xE7FEE7FE)
            ex.cortex_emu_write32(machine, 0xE000ED08, 0x08001000)
            ex.cortex_emu_write32(machine, 0xE000E100, 1)
            ex.cortex_emu_trigger_irq(machine, 0)
            ex.cortex_emu_run(machine, 100)
            assert(ex.cortex_emu_get_fault_count(machine) === 0 &&
                ex.cortex_emu_get_reg(machine, 15) === (core === 0 ? 0x08000080 : 0x08001080) &&
                ex.cortex_emu_read32(machine, 0xE000ED08) === (core === 0 ? 0 : 0x08001000),
                `${name}, profile ${profile}: core-specific VTOR and interrupt vector selection`)
            ex.cortex_emu_reset(machine)
            assert(ex.cortex_emu_read32(machine, 0xE000ED08) === 0,
                `${name}, profile ${profile}: reset clears vector relocation`)
            ex.cortex_emu_destroy(machine)
        }
        assert(JSON.stringify(traces[0]) === JSON.stringify(traces[1]),
            `${name}: peripheral profile does not change CPU instruction trace`)
    }

    console.log('\nMM32F0010 device regression tests ...')
    ex.initialize()
    const chip = ex.cortex_emu_create()
    assert(chip !== 0, 'MM32F0010: instance allocation succeeds')
    ex.cortex_emu_configure(chip, 1, 0x08000000, 32768, 0x20000000, 6144, 48000000)
    assert(ex.cortex_emu_set_mm32f0010(chip, 1) === 0, 'MM32F0010: incompatible core is rejected')
    ex.cortex_emu_configure(chip, 0, 0x08000000, 32768, 0x20000000, 2048, 8000000)
    assert(ex.cortex_emu_set_mm32f0010(chip, 1) === 0, 'MM32F0010: incompatible flash size is rejected')
    ex.cortex_emu_configure(chip, 0, 0x08000000, 16384, 0x20000000, 2048, 8000000)
    assert(ex.cortex_emu_set_mm32f0010(chip, 1) === 1, 'MM32F0010: compatible device selection succeeds')
    ex.cortex_emu_load_flash(chip, 0, 0x20000800)
    ex.cortex_emu_load_flash(chip, 4, 0x080000c1)
    ex.cortex_emu_load_flash(chip, 0xc0, 0xe7fe2001)
    const vectors = [0, 1, 3, 4, 5, 6, 7, 12, 13, 14, 16, 19, 23, 25, 27, 28]
    for (const irq of vectors) ex.cortex_emu_load_flash(chip, (16 + irq) * 4, 0x08000101)
    ex.cortex_emu_load_flash(chip, 0x100, 0xe7fe46c0)
    ex.cortex_emu_reset(chip)
    assert((ex.cortex_emu_get_reg(chip, 13) >>> 0) === 0x20000800, 'MM32F0010: reset stack pointer matches SRAM bounds')
    assert(ex.cortex_emu_get_hclk_hz(chip) === 8000000, 'MM32F0010: reset SYSCLK is 8 MHz')
    assert((ex.cortex_emu_read32(chip, 0x40013400) >>> 0) === 0x8c4350d1, 'MM32F0010: chip ID matches silicon')
    assert(ex.cortex_emu_read32(chip, 0x40013404) === 0, 'MM32F0010: adjacent unmapped register remains isolated')
    for (const address of [0x4002100c, 0x40021018]) {
        ex.cortex_emu_write32(chip, address, 0xffffffff)
        assert(ex.cortex_emu_read32(chip, address) === 0, `MM32F0010: reserved APB2 register 0x${address.toString(16)} is isolated`)
    }
    ex.cortex_emu_write32(chip, 0x40021004, 0)
    assert(ex.cortex_emu_get_hclk_hz(chip) === 8000000, 'MM32F0010: HSI/6 selects 8 MHz')
    ex.cortex_emu_write32(chip, 0x40021004, 2)
    assert(ex.cortex_emu_get_hclk_hz(chip) === 48000000, 'MM32F0010: undivided HSI selects 48 MHz')
    for (const irq of vectors) {
        ex.cortex_emu_reset(chip)
        ex.cortex_emu_write32(chip, 0xe000e100, (1 << irq) >>> 0)
        ex.cortex_emu_write32(chip, 0xe000e200, (1 << irq) >>> 0)
        ex.cortex_emu_step(chip)
        assert(ex.cortex_emu_get_active_exception(chip) === 16 + irq, `MM32F0010: IRQ ${irq} selects its device vector`)
        assert(ex.cortex_emu_get_fault_count(chip) === 0, `MM32F0010: IRQ ${irq} enters without a fault`)
    }
    ex.cortex_emu_reset(chip)
    ex.cortex_emu_write32(chip, 0x4002101c, 1 << 3)
    ex.cortex_emu_write32(chip, 0x4001402c, 0xffff)
    ex.cortex_emu_write32(chip, 0x40014000, 1)
    ex.cortex_emu_run(chip, 100)
    assert(ex.cortex_emu_read32(chip, 0x40014024) > 0, 'MM32F0010: enabled TIM14 counts')
    ex.cortex_emu_write32(chip, 0x40021010, 1 << 3)
    assert(ex.cortex_emu_read32(chip, 0x40014024) === 0, 'MM32F0010: TIM14 reset clears its counter')
    for (const address of [0x40002024, 0x40000024, 0x40000824, 0x4800140c, 0x4001080c, 0x20000800]) {
        ex.cortex_emu_write32(chip, address, 0x1234)
        assert(ex.cortex_emu_read32(chip, address) === 0, `MM32F0010: unmapped address 0x${address.toString(16)} has no legacy alias`)
    }
    ex.cortex_emu_write32(chip, 0x20000000, 0)
    ex.cortex_emu_write32(chip, 0x22000000, 1)
    assert(ex.cortex_emu_read32(chip, 0x20000000) === 0, 'MM32F0010: M0 has no SRAM bit-band alias')
    ex.cortex_emu_load_flash(chip, 0xc0, 0x30012001)
    ex.cortex_emu_load_flash(chip, 0xc4, 0xe7fe46c0)
    ex.cortex_emu_reset(chip)
    const deviceTraces = []
    for (let step = 0; step < 4; step++) {
        const cycles = ex.cortex_emu_step(chip)
        const registers = Array.from({ length: 21 }, (_, index) => ex.cortex_emu_get_reg(chip, index) >>> 0)
        deviceTraces.push(['MM32F0010TRACE', step, cycles, ...registers, ex.cortex_emu_get_fault_count(chip),
            ex.cortex_emu_get_active_exception(chip)].join(':'))
    }
    assert(ex.cortex_emu_get_reg(chip, 0) === 2, 'MM32F0010: instruction trace produces the expected result')
    assert(ex.cortex_emu_get_fault_count(chip) === 0, 'MM32F0010: instruction trace has no faults')
    ex.cortex_emu_set_stm32c0(chip, 1)
    assert(ex.cortex_emu_get_hclk_hz(chip) === 0, 'MM32F0010: clock query is isolated from STM32C0')
    assert(ex.cortex_emu_set_mm32f0010(chip, 1) === 0, 'MM32F0010: incompatible STM32C0 configuration is rejected')
    ex.cortex_emu_set_stm32c0(chip, 0)
    assert(ex.cortex_emu_set_mm32f0010(chip, 1) === 1, 'MM32F0010: device can be reselected')
    ex.cortex_emu_reset(chip)
    assert(ex.cortex_emu_get_hclk_hz(chip) === 8000000, 'MM32F0010: reselected device resets to 8 MHz')
    ex.cortex_emu_load_flash(chip, 0x8c, 0)
    for (const hardFaultVector of [0x08000101, 0]) {
        ex.cortex_emu_load_flash(chip, 0x0c, hardFaultVector)
        ex.cortex_emu_reset(chip)
        const faultsBefore = ex.cortex_emu_get_fault_count(chip)
        ex.cortex_emu_write32(chip, 0xe000e100, 1 << 19)
        ex.cortex_emu_trigger_irq(chip, 19)
        ex.cortex_emu_step(chip)
        assert(ex.cortex_emu_get_active_exception(chip) === 35 && ex.cortex_emu_get_reg(chip, 15) === 0 &&
            (ex.cortex_emu_get_reg(chip, 16) & 0x01000000) === 0, 'MM32F0010: even IRQ vector clears Thumb state')
        ex.cortex_emu_step(chip)
        assert(ex.cortex_emu_get_active_exception(chip) === 3 && ex.cortex_emu_get_reg(chip, 15) === (hardFaultVector & ~1) &&
            ex.cortex_emu_get_fault_count(chip) === faultsBefore + 1, 'MM32F0010: invalid IRQ vector escalates before fetch')
        ex.cortex_emu_step(chip)
        assert(Boolean(ex.cortex_emu_is_lockup(chip)) === (hardFaultVector === 0) &&
            ex.cortex_emu_get_fault_count(chip) === faultsBefore + (hardFaultVector ? 1 : 2), 'MM32F0010: invalid HardFault vector locks up')
    }
    ex.cortex_emu_destroy(chip)

    if (process.argv.includes('--native')) {
        const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-emu-native-'))
        try {
            const executable = path.join(directory, 'compatibility' + (process.platform === 'win32' ? '.exe' : ''))
            const sources = ['src', path.join('third_party', 'softfloat', 'source')].flatMap(relative => fs.readdirSync(path.join(ROOT, relative))
                .filter(name => name.endsWith('.c')).sort().map(name => path.join(ROOT, relative, name)))
            const compiler = process.env.CC || process.env.CLANG || 'clang'
            execFileSync(compiler, ['-std=c99', '-O2', '-I' + path.join(ROOT, 'include'), '-I' + path.join(ROOT, 'src'),
                '-I' + path.join(ROOT, 'third_party', 'softfloat', 'include'),
                ...sources, path.join(ROOT, 'tests', 'test_basic.c'), '-o', executable], { stdio: 'pipe' })
            const output = execFileSync(executable, [], { encoding: 'utf8' })
            const actual = output.split(/\r?\n/).filter(line => line.startsWith('TRACE:'))
            assert(JSON.stringify(actual) === JSON.stringify(expectedNativeTraces),
                'Native and WASM instruction cycles, PC, all registers, faults and active exceptions match for all core/profile combinations')
            const actualDevice = output.split(/\r?\n/).filter(line => line.startsWith('MM32F0010TRACE:'))
            assert(JSON.stringify(actualDevice) === JSON.stringify(deviceTraces),
                'MM32F0010 native/WASM cycles, all registers, PC, faults and exception trace parity')
        } finally {
            fs.rmSync(directory, { recursive: true, force: true })
        }
    }

    /* ── Summary ───────────────────────────────────────────────────────── */
    console.log(`\n${passed} passed, ${failed} failed`)
    process.exit(failed > 0 ? 1 : 0)
}

main().catch(err => {
    console.error(err)
    process.exit(1)
})
