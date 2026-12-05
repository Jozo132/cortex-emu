'use strict'

const { execFileSync } = require('node:child_process')
const assert = require('node:assert/strict')
const fs = require('node:fs')
const path = require('node:path')
const { runUsbHost } = require('./rp2350-usb-host.js')

const hex = value => '0x' + (value >>> 0).toString(16).padStart(8, '0')

async function main() {
    const [imagePath, budgetArg = '250000', romPath, romElf] = process.argv.slice(2)
    const budget = Number(budgetArg)
    const expectedMainSp = process.env.RP2350_EXPECT_MAIN_SP === undefined ? null : Number(process.env.RP2350_EXPECT_MAIN_SP)
    const expectService = process.env.RP2350_EXPECT_SERVICE === '1'
    const usbReset = process.env.RP2350_USB_RESET === '1'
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
        ['data_cpy', 'bss_fill_loop', 'platform_entry', 'runtime_init', 'main', 'core1_launch', 'core_worker', 'tud_task_ext'].includes(name))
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
    const core1Entry = symbols.find(({ name }) => name === 'core1_boot_path')?.address
    const powerCycle = () => {
        emu.cortex_emu_reset(handle)
        if (romPath && core1Entry !== undefined && emu.cortex_emu_start_rp2350_core1(handle, core1Entry | 1))
            throw new Error('Core 1 ROM startup failed')
    }
    powerCycle()

    let core = 0
    const reg = (index, cpu = core) => emu.cortex_emu_get_rp2350_core_reg(handle, cpu, index) >>> 0
    const cycles = () => emu.cortex_emu_get_rp2350_time(handle)
    const state = (cpu = core, pc = reg(15, cpu)) => `core=${cpu} PC=${hex(pc)} (${symbolAt(pc)}) SP=${hex(reg(13, cpu))} LR=${hex(reg(14, cpu))} xPSR=${hex(reg(16, cpu))}`
    const stop = field => emu.cortex_emu_get_rp2350_stop(handle, field) >>> 0
    const visits = new Map()
    const retired = cpu => emu.cortex_emu_get_rp2350_instructions(handle, cpu)
    const servicePc = symbols.find(({ name }) => name === 'tud_task_ext')?.address
    let serviceCalls = 0, workerReached = false
    let completed = 0, attemptedPc = reg(15), opcode = ''
    const inRom = [false, false]
    const traceFrom = process.env.RP2350_TRACE_FROM ? Number(process.env.RP2350_TRACE_FROM) : Infinity
    const tracePcs = new Set((process.env.RP2350_TRACE_PC || '').split(',').filter(Boolean).map(Number))
    const traceLimit = Number(process.env.RP2350_TRACE_LIMIT ?? 32)
    if (!Number.isInteger(traceLimit) || traceLimit < 1 || traceLimit > 1024)
        throw new Error('RP2350_TRACE_LIMIT must be an integer from 1 to 1024')
    const traceTail = []
    let traceCursor = 0
    const registers = () => Array.from({ length: 13 }, (_, index) => `R${index}=${hex(reg(index))}`).join(' ')
    console.log(`Secure core 0, XIP pre-enabled; reset ${state()}`)
    while (completed < budget && !emu.cortex_emu_is_halted(handle)) {
        core = emu.cortex_emu_get_rp2350_next_core(handle)
        attemptedPc = reg(15)
        if (attemptedPc < 0x8000 && !inRom[core]) {
            console.log(`Boot ROM call: ${state()} R0=${hex(reg(0))} R1=${hex(reg(1))}`)
            if (!romPath) break
        }
        inRom[core] = attemptedPc < 0x8000
        const checkpoint = checkpoints.get(attemptedPc)
        if (checkpoint) {
            console.log(`Reached ${checkpoint}: ${state()} retired=${retired(core)} cycles=${cycles()}`)
            checkpoints.delete(attemptedPc)
            if (checkpoint === 'core_worker' && core === 1) workerReached = true
            if (checkpoint === 'main' && expectedMainSp !== null) {
                if (reg(13) !== expectedMainSp) throw new Error(`Expected main SP=${hex(expectedMainSp)}`)
                return
            }
        }
        const key = core * 0x100000000 + attemptedPc
        const visit = (visits.get(key) || 0) + 1
        visits.set(key, visit)
        if (visit === 16384) console.log(`Repeated PC (polling or data loop): ${state()} visits=${visit}`)
        const end = inRom[core] ? 0x8000 : attemptedPc >= 0x20000000 ? 0x20082000 : 0x10400000
        if (inRom[core] || (attemptedPc >= 0x10000000 && attemptedPc < 0x10400000) ||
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
        if (core === 0 && attemptedPc === servicePc && ++serviceCalls === 8) {
            console.log(`Sustained service loop: ${serviceCalls} TinyUSB task entries, core 0 retired=${retired(0)}, core 1 retired=${retired(1)}, cycles=${cycles()}`)
            if (expectService && workerReached) return
            if (process.env.RP2350_USB_HOST === '1') {
                const step = label => {
                    core = emu.cortex_emu_get_rp2350_next_core(handle)
                    attemptedPc = reg(15)
                    if (completed++ >= budget) throw new Error(`${label}: budget exhausted; ${state()}`)
                    if (tracePcs.has(attemptedPc)) {
                        traceTail[traceCursor] = `${label}: ${state()} ${registers()}`
                        traceCursor = (traceCursor + 1) % traceLimit
                    }
                    if (!emu.cortex_emu_step(handle) || stop(0) || emu.cortex_emu_is_halted(handle)) {
                        const oldest = traceTail.length === traceLimit ? traceCursor : 0
                        for (let index = 0; index < traceTail.length; ++index)
                            console.error(traceTail[(oldest + index) % traceTail.length])
                        throw new Error(`${label}: ${state(core, attemptedPc)} stop=${stop(0)} address=${hex(stop(1))} width=${stop(2)} value=${hex(stop(3))} ${registers()}`)
                    }
                }
                const options = { emu, handle, step, stage, sdk: process.env.RP2350_MASTER_SDK }
                const fault = process.env.RP2350_WATCHDOG_STALL_CORE
                if (fault === undefined) {
                    await runUsbHost(options)
                    return
                }
                assert.ok(options.sdk && (fault === '0' || fault === '1'), 'Watchdog check requires Master SDK and a core (0 or 1)')
                const watchdog = 0x400d8000, timer = 0x400b0028
                const read = addr => emu.cortex_emu_read32(handle, addr) >>> 0
                let lastFeed
                const recordFeed = () => {
                    if (!emu.cortex_emu_is_watch_triggered(handle)) return
                    lastFeed = { cycles: cycles(), timerUs: read(timer), remaining: read(watchdog) & 0xffffff }
                    emu.cortex_emu_set_watchpoint(handle, watchdog + 4)
                }
                emu.cortex_emu_set_watchpoint(handle, watchdog + 4)
                options.step = label => { step(label); recordFeed() }
                const runUntil = (label, done, budget = () => 32768) => {
                    for (let batch = 0; batch < 20000; ++batch) {
                        if (done()) return
                        if (!emu.cortex_emu_run(handle, budget()) || stop(0) || emu.cortex_emu_is_halted(handle))
                            throw new Error(`${label}: ${state()} stop=${stop(0)} address=${hex(stop(1))}`)
                        recordFeed()
                    }
                    throw new Error(`${label}: virtual cycle budget exhausted`)
                }
                let expectedStage, interrupted
                await runUsbHost({ ...options, onHealthy: async probe => {
                    const initial = await probe.request(0x000a)
                    assert.equal(initial.length, 9)
                    assert.equal(initial.readUInt32LE(0), 0)
                    assert.equal(initial[8], 0)
                    assert.ok(read(watchdog) & 0x40000000, 'Firmware never armed the watchdog')
                    const start = read(timer)
                    runUntil('healthy foreground and worker', () => {
                        assert.equal(read(watchdog + 8), 0, 'Healthy operation reset unexpectedly')
                        return ((read(timer) - start) >>> 0) >= 1100000
                    })
                    await probe.safety.observe()
                    await probe.captureStream.start({ hz: 10000, width: 16, mask: 1 })
                    assert.equal((await probe.captureStream.status()).state, 'running')
                    const core = Number(fault)
                    assert.equal(read(watchdog + 0x0c), 0x43505744)
                    const before = cycles(), stallStartedUs = read(timer)
                    let remaining, lastTimerUs
                    emu.cortex_emu_set_rp2350_run_control(handle, 1 << core)
                    runUntil(`stall core ${core}`, () => read(watchdog + 8) === 1, () => {
                        expectedStage = read(watchdog + 0x10)
                        remaining = read(watchdog) & 0xffffff
                        lastTimerUs = read(timer)
                        return remaining > 2 ? Math.min(32768, (remaining - 2) * 100) : 1
                    })
                    assert.equal(remaining, 1, 'Expected the watchdog countdown to expire on the final tick')
                    assert.ok(expectedStage >= 2 && expectedStage <= 5, 'Expected a retained foreground stage')
                    assert.equal(lastFeed?.remaining, 1000000, 'Expected the firmware to reload a 1 s watchdog')
                    const feedToLastTimerUs = (lastTimerUs - lastFeed.timerUs) >>> 0
                    assert.ok(Math.abs(feedToLastTimerUs - 1000000) <= 1, 'Expected expiry one second after the last feed')
                    interrupted = { core, cyclesUntilReset: cycles() - before,
                        stallToLastTimerUs: (lastTimerUs - stallStartedUs) >>> 0,
                        lastFeedToResetCycles: cycles() - lastFeed.cycles, feedToLastTimerUs, expectedStage }
                } })
                emu.cortex_emu_clear_watchpoint(handle)
                options.step = step
                assert.ok(interrupted, 'Watchdog case did not run')
                const waitForUsb = label => {
                    for (let attempt = 0; reg(15, 0) !== servicePc; ++attempt) {
                        assert.ok(attempt < 1000000, `${label}: firmware did not reach TinyUSB service`)
                        step(label)
                    }
                }
                waitForUsb('watchdog recovery boot')
                await runUsbHost({ ...options, recoveryStage: expectedStage })
                powerCycle()
                waitForUsb('explicit virtual power cycle after watchdog recovery')
                await runUsbHost({ ...options, afterRecoveryExit: true })
                console.log('Master watchdog recovery:', JSON.stringify(interrupted))
                return
            }
            if (usbReset && emu.cortex_emu_rp2350_usb_bus_reset(handle)) throw new Error('Virtual USB bus reset rejected')
        }
        if (usbReset && serviceCalls === 16 && !(emu.cortex_emu_read32(handle, 0x50110050) & 0x80000)) {
            console.log('TinyUSB acknowledged virtual bus reset')
            return
        }
        if (completed === 1) console.log(`First instruction: ${hex(attemptedPc)} (${symbolAt(attemptedPc)}) ${opcode}; ${state()} cycles=${cycles()}`)
    }
    console.log(`Stop: ${state()} steps=${completed} cycles=${cycles()}`)
    for (const cpu of core1Entry === undefined ? [0] : [0, 1])
        console.log(`${state(cpu)} retired=${emu.cortex_emu_get_rp2350_instructions(handle, cpu)}`)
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