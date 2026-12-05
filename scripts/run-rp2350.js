'use strict'

const { execFileSync } = require('node:child_process')
const fs = require('node:fs')
const path = require('node:path')

const hex = value => '0x' + (value >>> 0).toString(16).padStart(8, '0')

async function main() {
    const [imagePath, budgetArg = '250000', romPath, romElf] = process.argv.slice(2)
    const budget = Number(budgetArg)
    const expectedMainSp = process.env.RP2350_EXPECT_MAIN_SP === undefined ? null : Number(process.env.RP2350_EXPECT_MAIN_SP)
    if (!imagePath || !Number.isSafeInteger(budget) || budget <= 0)
        throw new Error('Usage: node scripts/run-rp2350.js <original.elf> [instruction-budget] [mask-rom.bin] [mask-rom.elf]')
    if (expectedMainSp !== null && (!Number.isInteger(expectedMainSp) || expectedMainSp < 0 || expectedMainSp > 0xffffffff))
        throw new Error('RP2350_EXPECT_MAIN_SP must be an unsigned 32-bit address')
    const nm = [imagePath, ...(romElf ? [romElf] : [])].map(file => execFileSync(process.env.ARM_NM || 'arm-none-eabi-nm',
        ['-n', '--defined-only', file], { encoding: 'utf8' })).join('\n')
    const symbols = [...nm.matchAll(/^([\da-f]+) [tTwW] (.+)$/gm)]
        .map(([, address, name]) => ({ address: (parseInt(address, 16) & ~1) >>> 0, name }))
        .sort((left, right) => left.address - right.address)
    const symbolAt = pc => {
        let low = 0, high = symbols.length
        while (low < high) {
            const middle = (low + high) >>> 1
            if (symbols[middle].address <= pc) low = middle + 1
            else high = middle
        }
        const symbol = symbols[low - 1]
        return symbol ? `${symbol.name}+0x${(pc - symbol.address).toString(16)}` : '<no symbol>'
    }
    const checkpoints = new Map(symbols.filter(({ name }) =>
        ['data_cpy', 'bss_fill_loop', 'platform_entry', 'runtime_init', 'main', 'tud_task_ext'].includes(name))
        .map(({ address, name }) => [address, name]))
    const image = fs.readFileSync(imagePath)
    const wasm = fs.readFileSync(path.join(__dirname, '../wasm/dist/cortex_emu.wasm'))
    const { instance } = await WebAssembly.instantiate(wasm, { env: { cortex_emu_custom_v1: () => 0 } })
    const emu = instance.exports
    emu.initialize()
    const handle = emu.cortex_emu_create()
    if (!handle || emu.cortex_emu_configure_rp2350(handle, 4 << 20)) throw new Error('RP2350 configuration failed')
    const stage = bytes => {
        const pointer = emu.cortex_emu_image_scratch(bytes.length)
        if (!pointer) throw new Error('Insufficient image staging memory')
        new Uint8Array(emu.memory.buffer, pointer, bytes.length).set(bytes)
        return pointer
    }
    if (emu.cortex_emu_load_elf_flash(handle, stage(image), image.length)) throw new Error('ELF import failed')
    if (romPath) {
        const rom = fs.readFileSync(romPath)
        if (emu.cortex_emu_load_rp2350_rom(handle, stage(rom), rom.length)) throw new Error('Mask ROM import failed')
    }
    emu.cortex_emu_reset(handle)

    const reg = index => emu.cortex_emu_get_reg(handle, index) >>> 0
    const cycles = () => emu.cortex_emu_get_total_cycles(handle)
    const state = (pc = reg(15)) => `PC=${hex(pc)} (${symbolAt(pc)}) SP=${hex(reg(13))} LR=${hex(reg(14))} xPSR=${hex(reg(16))}`
    const stop = field => emu.cortex_emu_get_rp2350_stop(handle, field) >>> 0
    const visits = new Map()
    let completed = 0, attemptedPc = reg(15), opcode = '', inRom = false
    const traceFrom = process.env.RP2350_TRACE_FROM ? Number(process.env.RP2350_TRACE_FROM) : Infinity
    console.log(`Secure core 0, XIP pre-enabled; reset ${state()}`)
    while (completed < budget && !emu.cortex_emu_is_halted(handle)) {
        attemptedPc = reg(15)
        if (attemptedPc < 0x8000 && !inRom) {
            console.log(`Boot ROM call: ${state()} R0=${hex(reg(0))} R1=${hex(reg(1))}`)
            if (!romPath) break
        }
        inRom = attemptedPc < 0x8000
        const checkpoint = checkpoints.get(attemptedPc)
        if (checkpoint) {
            console.log(`Reached ${checkpoint}: ${state()} instructions=${completed} cycles=${cycles()}`)
            checkpoints.delete(attemptedPc)
            if (checkpoint === 'main' && expectedMainSp !== null) {
                if (reg(13) !== expectedMainSp) throw new Error(`Expected main SP=${hex(expectedMainSp)}`)
                return
            }
        }
        const visit = (visits.get(attemptedPc) || 0) + 1
        visits.set(attemptedPc, visit)
        if (visit === 16384) console.log(`Repeated PC (polling or data loop): ${state()} visits=${visit}`)
        const end = inRom ? 0x8000 : attemptedPc >= 0x20000000 ? 0x20082000 : 0x10400000
        if (inRom || (attemptedPc >= 0x10000000 && attemptedPc < 0x10400000) ||
            (attemptedPc >= 0x20000000 && attemptedPc < 0x20082000)) {
            const first = emu.cortex_emu_read16(handle, attemptedPc)
            opcode = first.toString(16).padStart(4, '0')
            if (first >>> 11 >= 0x1d && attemptedPc + 4 <= end)
                opcode += ' ' + emu.cortex_emu_read16(handle, attemptedPc + 2).toString(16).padStart(4, '0')
        } else opcode = '<unmapped>'
        if (completed >= traceFrom)
            console.log(`Trace ${completed}: ${state()} ${opcode} R3=${hex(reg(3))} R4=${hex(reg(4))} R5=${hex(reg(5))}`)
        const taken = emu.cortex_emu_step(handle)
        if (!taken || stop(0) || emu.cortex_emu_is_halted(handle)) break
        completed++
        if (completed === 1) console.log(`First instruction: ${hex(attemptedPc)} (${symbolAt(attemptedPc)}) ${opcode}; ${state()} cycles=${cycles()}`)
    }
    console.log(`Stop: ${state()} instructions=${completed} cycles=${cycles()} exceptions=${emu.cortex_emu_get_exception_entry_count(handle)}`)
    const kind = stop(0), address = stop(1), value = stop(3)
    if (kind === 1 || kind === 2) {
        const region = address < 0x8000 ? 'boot ROM' : address >= 0x40000000 ? 'MMIO' : 'memory'
        console.log(`Unsupported ${region} ${kind === 1 ? 'read' : 'write'}: address=${hex(address)} width=${stop(2)} value=${hex(value)} at ${hex(attemptedPc)} (${symbolAt(attemptedPc)}) opcode=${opcode}`)
    } else if (kind === 3) console.log(`CPU fault/unsupported instruction: code=${value} at ${hex(address)} (${symbolAt(address)}) opcode=${opcode}`)
    else if (kind === 4) console.log(`Unsupported exception entry: exception=${value} at ${hex(address)}`)
    else if (completed === budget) console.log('Instruction budget exhausted')
    process.exitCode = 2
}

main().catch(error => { console.error(error.message); process.exitCode = 1 })