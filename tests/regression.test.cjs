const assert = require('node:assert/strict')
const { readFile } = require('node:fs/promises')
const path = require('node:path')
const stm32f103Timing = require('../coverage/stm32f103-timing.json')
const stm32f103Execution = require('../coverage/stm32f103-execution-timing.json')
const { describe, test } = require('node:test')

const wasmPath = path.join(__dirname, '..', 'wasm', 'dist', 'cortex_emu.wasm')

const loadWrapper = async () => {
    const source = await readFile(path.join(__dirname, '..', 'wasm', 'cortex_emu.js'))
    const { default: CortexEmu } = await import('data:text/javascript;base64,' + source.toString('base64'))
    return CortexEmu
}

const create = async (context, core = 3, device = 0, clock = 84000000) => {
    const { instance } = await WebAssembly.instantiate(await readFile(wasmPath), { env: { cortex_emu_custom_v1: () => 0 } })
    const emu = instance.exports
    emu.initialize()
    const handle = emu.cortex_emu_create()
    assert.ok(handle)
    context.after(() => emu.cortex_emu_destroy(handle))
    emu.cortex_emu_configure(handle, core, 0x08000000, 256 * 1024, 0x20000000, 64 * 1024, clock)
    assert.equal(emu.cortex_emu_set_device(handle, device), 0)
    const write = (address, value) => emu.cortex_emu_write32(handle, address, value)
    const read = address => emu.cortex_emu_read32(handle, address) >>> 0
    const load = (offset, value) => emu.cortex_emu_load_flash(handle, offset, value)
    const step = () => emu.cortex_emu_step(handle)
    const run = cycles => emu.cortex_emu_run(handle, cycles)
    const active = () => emu.cortex_emu_get_active_exception(handle)
    load(0, 0x20010000)
    load(4, 0x08000201)
    load(15 * 4, 0x08000203)
    load(44 * 4, 0x08000205)
    load(45 * 4, 0x08000207)
    load(47 * 4, 0x08000209)
    load(0x200, 0xe7fee7fe)
    load(0x204, 0xe7fee7fe)
    load(0x208, 0xe7fee7fe)
    emu.cortex_emu_reset(handle)
    return { emu, handle, write, read, load, step, run, active }
}

test('STM32F103 timer word costs match the rounded silicon DWT throughput', async context => {
    const { emu, handle, write, step } = await create(context, 2, 4)
    const entry = 0x20000800
    for (const { timer, divider, operation, modeledCycles, windows } of stm32f103Timing.cases) {
        const [short, intermediate, long] = windows
        const addr = timer === 'TIM1' ? 0x40012c28 : 0x40000028
        const opcode = operation === 'read' ? 0x6801 : 0x6002 // LDR r1,[r0] or STR r2,[r0]
        const ppre = divider === 1 ? 0 : divider === 2 ? 4 : 5
        write(0x40021004, ppre << (timer === 'TIM1' ? 11 : 8))
        write(0x40021018, 1 << 11)
        write(0x4002101c, 1)
        emu.cortex_emu_set_reg(handle, 0, addr)
        emu.cortex_emu_set_reg(handle, 2, 63)
        for (let offset = 0; offset < long.accesses * 2; offset += 4) {
            write(entry + offset, (opcode << 16) | opcode)
        }
        emu.cortex_emu_set_reg(handle, 15, entry)
        for (let index = 0; index < short.accesses; index++) step()
        let index = short.accesses
        let cycles = 0
        const phaseAllowance = divider + 1
        for (const window of [intermediate, long]) {
            for (; index < window.accesses; index++) cycles += step()
            const count = window.accesses - short.accesses
            assert.equal(cycles, count * modeledCycles, `${timer} / ${divider} ${operation}`)
            // Compare deltas to cancel DWT framing, allowing bridge phase and instruction alignment.
            assert(cycles >= window.maximum - short.minimum - phaseAllowance)
            assert(cycles < window.minimum - short.maximum + count + phaseAllowance)
        }
    }
})

test('STM32F103 aligned Flash fetch replay matches the measured instruction window deltas', async context => {
    const { emu, handle, write, load, step } = await create(context, 2, 4)
    const entry = 0x0800e000
    const patterns = {
        nop16: { words: [0xbf00bf00], instructions: 2 },
        nop32: { words: [0x8000f3af], instructions: 1 },
        branch4: { words: [0xbf00e000], instructions: 1 },
        branch8: { words: [0xbf00e002, 0xbf00bf00], instructions: 1 },
    }

    const cases = stm32f103Execution.throughput.timing.filter(row => row[3] === 'flash' && patterns[row[4]])
    assert.equal(cases.length, 48)
    for (let index = 0; index < cases.length; index += 2) {
        const [short, long] = cases.slice(index, index + 2)
        const [hz, latency, prefetch, , kind, , count, low, high, replay] = short
        const { words, instructions } = patterns[kind]
        const label = `${hz} Hz, ${kind}, prefetch ${prefetch}`
        emu.cortex_emu_reset(handle)
        write(0x40022000, latency | (prefetch ? 16 : 0))
        for (let offset = 0; offset < long[6] / instructions * words.length; offset++) {
            load(entry - 0x08000000 + 4 * offset, words[offset % words.length])
        }
        emu.cortex_emu_set_reg(handle, 15, entry)
        for (let instruction = 0; instruction < count; instruction++) step()
        let cycles = 0
        for (let instruction = count; instruction < long[6]; instruction++) cycles += step()
        assert.ok(Math.abs(cycles - (long[9] - replay)) <= latency, label)
        // The abbreviated instruction stream omits the DWT framing and can begin on a different fill phase.
        const allowance = prefetch ? 4 : latency
        assert.ok(cycles >= long[7] - high - allowance && cycles <= long[8] - low + allowance, label)
    }
})

test('STM32F103 prefetched branch refills follow the target alignment', async context => {
    const { emu, handle, load, write, step } = await create(context, 2, 4)
    const flash = 0x0800e000
    const layouts = {
        branch8_upper: [8, 4],
        branch12_shift: [12, 2],
        branch20: [20, 0],
    }
    const windows = stm32f103Execution.arbitrationFollowup.flashBranchPlacement
    for (const [hz, latency, kind, count, short] of windows.filter(row => row[3] === 12)) {
        const [stride, offset] = layouts[kind]
        const [, , , limit, long] = windows.find(row => row[0] === hz && row[2] === kind && row[3] === 48)
        const code = Buffer.alloc(limit * stride + 4)
        for (let address = 0; address < code.length; address += 2) code.writeUInt16LE(0xbf00, address)
        for (let address = offset; address < limit * stride; address += stride) {
            code.writeUInt16LE(0xe000 | ((stride - 4) >> 1), address)
        }
        emu.cortex_emu_reset(handle)
        write(0x40022000, latency | 16)
        for (let address = 0; address < code.length; address += 4) {
            load(flash - 0x08000000 + address, code.readUInt32LE(address))
        }
        emu.cortex_emu_set_reg(handle, 15, flash + offset)
        for (let instruction = 0; instruction < count; instruction++) step()
        let cycles = 0
        for (let instruction = count; instruction < limit; instruction++) cycles += step()
        assert.ok(Math.abs(cycles - (long - short)) <= 4, `${hz} Hz, ${kind}, ${cycles} cycles`)
    }
})

test('STM32F103 active SRAM DMA slows fetch, dependent loads and sustained stores', async context => {
    const { emu, handle, read, write, step } = await create(context, 2, 4)
    const entry = 0x20000800
    const pointer = 0x20002000
    const source = 0x20002400
    const destination = 0x20002800

    const patterns = [
        { opcode: 0xbf00, baseline: 128, perGrant: 2, siliconCompleted: 33 },
        { opcode: 0x6800, baseline: 256, perGrant: 3, siliconCompleted: 44 },
        { opcode: 0x6001, baseline: 272, perGrant: 2, siliconCompleted: 42, writeRecovery: true },
    ]
    for (const { opcode, baseline, perGrant, siliconCompleted, writeRecovery } of patterns) {
        for (const count of [0, 8, 128]) {
            emu.cortex_emu_reset(handle)
            for (let offset = 0; offset < 256; offset += 4) write(entry + offset, (opcode << 16) | opcode)
            write(pointer, pointer) // LDR r0,[r0] makes the following load wait for its result.
            write(source, 0x31415926)
            write(destination, 0)
            write(0x40021014, 1)
            write(0x4002000c, count)
            write(0x40020010, source)
            write(0x40020014, destination)
            write(0x40020008, 0x4ac1)
            emu.cortex_emu_set_reg(handle, 0, pointer)
            emu.cortex_emu_set_reg(handle, 15, entry)
            let cycles = 0
            for (let instruction = 0; instruction < 128; instruction++) cycles += step()
            const completed = count - read(0x4002000c)
            const recovery = writeRecovery ? Math.ceil(completed / 5) : 0
            assert.ok(Math.abs(cycles - baseline - completed * perGrant - recovery) <= perGrant)
            if (count === 8) assert.equal(completed, 8)
            if (count === 128) assert.ok(Math.abs(completed - siliconCompleted) <= 2)
            if (count) assert.equal(read(destination), 0x31415926)
        }
    }
})

test('STM32F103 NVIC priority lane writes preserve neighboring priorities', async context => {
    const { emu, handle, read, write } = await create(context, 2, 4)
    const reg = 0xe000e41c
    write(reg, 0x40302010)
    emu.cortex_emu_write8(handle, reg + 1, 0x8f)
    assert.equal(read(reg), 0x40308010)
    emu.cortex_emu_write16(handle, reg + 2, 0x6759)
    assert.equal(read(reg), 0x60508010)
    assert.equal(emu.cortex_emu_read8(handle, reg + 1), 0x80)
    assert.equal(emu.cortex_emu_read16(handle, reg + 2), 0x6050)
})

test('STM32F103 timer interrupt cleared in its handler does not re-pend on every clock', async context => {
    const { emu, handle, read, write, step, active } = await create(context, 2, 4)
    const code = 0x20000800
    const vtor = 0x20000400
    const timer = 0x40000000
    const irq = 28
    write(vtor + (16 + irq) * 4, code + 0x11)
    write(code, 0xbf00e7fe)      // Idle loop
    write(code + 0x10, 0x6001bf00) // NOP; STR r1,[r0] clears TIM2_SR
    write(code + 0x14, 0xbf004770) // BX LR
    emu.cortex_emu_set_reg(handle, 15, code)
    emu.cortex_emu_set_reg(handle, 0, timer + 0x10)
    emu.cortex_emu_set_reg(handle, 1, 0)
    write(0xe000ed08, vtor)
    write(0xe000e100, 1 << irq)
    write(0x4002101c, 1)
    write(timer + 0x2c, 96)
    write(timer + 0x0c, 1)
    write(timer, 1)
    for (let i = 0; i < 128 && !active(); i++) step()
    assert.equal(active(), 16 + irq)
    assert.equal(read(timer + 0x10) & 1, 1)
    step() // The handler spends time before acknowledging the timer.
    step()
    assert.equal(read(timer + 0x10) & 1, 0)
    step()
    assert.equal(active(), 0)
    assert.equal(read(0xe000e200) & (1 << irq), 0)
})

test('STM32F103 SPI2 master clocks independent transfers with APB gating', async context => {
    const { emu, handle, read, write, step } = await create(context, 2, 4)
    const spi = 0x40003800
    write(0x4002101c, 1 << 14)
    assert.equal(read(spi + 8), 2)
    write(spi, 0x344)
    write(spi + 12, 0xa5)
    assert.equal(read(spi + 8) & 0x82, 0x82)
    write(spi + 12, 0x3c)
    assert.equal(read(spi + 8) & 0x82, 0x80)
    for (let index = 0; index < 64; index++) step()
    assert.equal(read(spi + 8) & 0x82, 2)
    assert.equal(read(spi + 8) & 1, 1)
    assert.equal(read(spi + 8) & 0x40, 0x40)
    read(spi + 12)
    assert.equal(read(spi + 8) & 0x40, 0x40)
    assert.equal(read(spi + 8) & 0x40, 0)
    write(0x40021010, 1 << 14)
    assert.equal(read(spi + 8), 0)
    write(0x40021010, 0)
    assert.equal(read(spi + 8), 2)
    write(0x4002101c, 0)
    assert.equal(read(spi + 8), 0)
})

test('STM32F103 SPI2 shifts MSB-first on PB13 and PB15 and samples PB14', async context => {
    const { emu, handle, read, write, step } = await create(context, 2, 4)
    const spi = 0x40003800
    const entry = 0x20000800
    write(0x4002101c, 1 << 14)
    write(0x40010c04, 0xa0a00000)
    for (let offset = 0; offset < 32; offset += 4) write(entry + offset, 0xbf00bf00)
    emu.cortex_emu_set_reg(handle, 15, entry)
    emu.cortex_emu_set_gpio_input(handle, 1, 1 << 14)
    write(spi, 0x344)
    write(spi + 12, 0xa5)
    for (let bit = 7; bit >= 0; bit--) {
        const output = emu.cortex_emu_get_gpio_output(handle, 1)
        assert.equal((output >>> 13) & 1, 0)
        assert.equal((output >>> 15) & 1, (0xa5 >>> bit) & 1)
        step()
        assert.equal((emu.cortex_emu_get_gpio_output(handle, 1) >>> 13) & 1, 1)
        step()
    }
    assert.equal(read(spi + 8) & 0x83, 3)
    assert.equal(read(spi + 12), 0xff)
    assert.equal(read(spi + 8) & 1, 0)
})

test('STM32F103 SPI2 master phases, polarity, bit order and RX interrupt', async context => {
    const { emu, handle, read, write, step } = await create(context, 2, 4)
    const spi = 0x40003800
    write(0x4002101c, 1 << 14)
    write(0x40010c04, 0xa0a00000)
    for (let i = 0; i < 128; i += 4) write(0x20000800 + i, 0xbf00bf00)
    for (const width of [8, 16]) for (const lsb of [0, 1]) for (let mode = 0; mode < 4; mode++) {
        emu.cortex_emu_set_reg(handle, 15, 0x20000800)
        write(spi, 0x344 | mode | (lsb << 7) | (width === 16 ? 0x800 : 0))
        write(spi + 4, 0x40)
        write(spi + 12, 0xb496)
        for (let i = 0; i < width; i++) {
            const bit = lsb ? i : width - i - 1
            for (let edge = 0; edge < 2; edge++) {
                const pins = emu.cortex_emu_get_gpio_output(handle, 1)
                assert.equal((pins >>> 13) & 1, (mode >> 1) ^ edge)
                const sample = edge === (mode & 1)
                if (sample) assert.equal((pins >>> 15) & 1, (0xb496 >> bit) & 1)
                emu.cortex_emu_set_gpio_input(handle, 1, (((0x39ac >> bit) & 1) ^ +!sample) << 14)
                step()
            }
        }
        assert.equal(read(0xe000e204) & 16, 16)
        assert.equal(read(spi + 12), width === 16 ? 0x39ac : 0xac)
        write(0xe000e284, 16)
    }
})

test('STM32F103 SPI2 DMA1 channels 4 and 5 transfer a halfword', async context => {
    const { emu, handle, read, write, step } = await create(context, 2, 4)
    write(0x40021014, 1)
    write(0x4002101c, 1 << 14)
    write(0x40003800, 0xb44)
    write(0x20001000, 0x5678)
    emu.cortex_emu_set_gpio_input(handle, 1, 1 << 14)
    for (const [channel, dir] of [[4, 0], [5, 16]]) {
        const base = 0x40020008 + (channel - 1) * 20
        write(base + 4, 1)
        write(base + 8, 0x4000380c)
        write(base + 12, dir ? 0x20001000 : 0x20001004)
        write(base, 0x501 | dir)
    }
    step()
    assert.equal(read(0x4002005c), 1)
    write(0x40003804, 3)
    for (let i = 0; i < 48; i++) step()
    assert.equal(read(0x4002005c), 0)
    assert.equal(read(0x40020048), 0)
    assert.equal(read(0x20001004), 0xffff)
})

test('STM32F103 SPI2 profile rejects unsupported master modes', async context => {
    const { emu, handle, read, write } = await create(context, 2, 4)
    const spi = 0x40003800
    assert.equal(emu.cortex_emu_load_device_profile(handle), 0)
    write(0x4002101c, 1 << 14)
    assert.equal(read(spi + 8), 2)
    write(spi, 0x4344)
    write(spi + 12, 0x55)
    assert.equal(emu.cortex_emu_is_halted(handle), 1)
    assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle) >>> 0, spi + 12)
})

test('STM32F103 SPI2 pauses its divided clock during APB gating', async context => {
    const { emu, handle, write, step } = await create(context, 2, 4)
    const spi = 0x40003800
    const entry = 0x20000800
    write(0x40021004, 4 << 8)
    write(0x4002101c, 1 << 14)
    write(0x40010c04, 0xa0a00000)
    for (let offset = 0; offset < 32; offset += 4) write(entry + offset, 0xbf00bf00)
    emu.cortex_emu_set_reg(handle, 15, entry)
    write(spi, 0x34c)
    write(spi + 12, 0x55)
    step()
    step()
    write(0x4002101c, 0)
    for (let index = 0; index < 5; index++) step()
    write(0x4002101c, 1 << 14)
    assert.equal((emu.cortex_emu_get_gpio_output(handle, 1) >>> 13) & 1, 0)
    step()
    assert.equal((emu.cortex_emu_get_gpio_output(handle, 1) >>> 13) & 1, 0)
    step()
    assert.equal((emu.cortex_emu_get_gpio_output(handle, 1) >>> 13) & 1, 1)
})

test('STM32F103 SRAM DSB and DMB throughput differs from NOP.W', async context => {
    const { emu, handle, write, step } = await create(context, 2, 4)
    const entry = 0x20000800
    for (const [instruction, expected] of [[0x8f4ff3bf, 4], [0x8f5ff3bf, 4], [0x8000f3af, 2]]) {
        emu.cortex_emu_reset(handle)
        for (let index = 0; index < 24; index++) write(entry + index * 4, instruction)
        emu.cortex_emu_set_reg(handle, 15, entry)
        let cycles = 0
        for (let index = 0; index < 24; index++) cycles += step()
        assert.equal(cycles, 24 * expected)
    }
})

test('STM32F103 mixed load and ALU DMA grants account for code residency and start phase', async context => {
    const { emu, handle, load, read, write, step } = await create(context, 2, 4)
    for (const [entry, pad, expectedCycles, expectedGrants] of [
        [0x0800e000, 0, 145, 24],
        [0x0800e000, 1, 145, 24],
        [0x20000800, 0, 142, 23],
        [0x20000800, 1, 166, 23],
    ]) {
        const code = [...Array(pad).fill(0xbf00)]
        for (let i = 0; i < 24; i++) code.push(0x6807, 0x1c7a, 0xbf00) // LDR r7,[r0]; ADDS r2,r7,#1; NOP
        if (code.length & 1) code.push(0xbf00)
        emu.cortex_emu_reset(handle)
        for (let i = 0; i < code.length; i += 2) {
            const word = code[i] | code[i + 1] << 16
            if (entry < 0x20000000) load(entry - 0x08000000 + 2 * i, word)
            else write(entry + 2 * i, word)
        }
        write(0x40022000, 0x12)
        write(0x40021014, 1)
        write(0x4002000c, 83)
        write(0x40020010, 0x20002000)
        write(0x40020014, 0x20002400)
        write(0x20004000, 7)
        emu.cortex_emu_set_reg(handle, 0, 0x20004000)
        emu.cortex_emu_set_reg(handle, 15, entry)
        write(0x40020008, 0x4ac1)
        let cycles = 0
        for (let i = 0; i < 72 + pad; i++) cycles += step()
        assert.equal(cycles, expectedCycles)
        assert.equal(83 - read(0x4002000c), expectedGrants)
        assert.equal(emu.cortex_emu_get_reg(handle, 2), 8)
    }
})

test('STM32F103 DMA1 copies seeded SRAM ranges at all three silicon-tested widths', async context => {
    const { read, write, run } = await create(context, 2, 4)
    const source = 0x20004000
    const destination = 0x20004200
    write(0x40021014, 1)
    for (const { seed, dma } of stm32f103Execution.stress) {
        let state = seed
        const next = () => {
            state ^= state << 13
            state ^= state >>> 17
            state ^= state << 5
            return state >>> 0
        }
        // The silicon payload drew one input pair per CPU vector before DMA.
        for (let i = 0; i < stm32f103Timing.mixedStress.vectorsPerSeed * 2; i++) next()
        let signature = 2166136261
        for (let i = 0; i < stm32f103Timing.mixedStress.dmaTransfersPerSeed; i++) {
            const width = i % 3
            const count = 1 + (next() & 63)
            for (let offset = 0; offset < 256; offset += 4) {
                write(source + offset, next())
                write(destination + offset, 0x3569beef)
            }
            write(0x40020008, 0)
            write(0x40020004, 15)
            write(0x4002000c, count)
            write(0x40020010, source)
            write(0x40020014, destination)
            write(0x40020008, 0x40c1 | width << 8 | width << 10)
            run(512)
            assert.equal(read(0x4002000c), 0)
            assert.equal(read(0x40020000) & 10, 2)
            for (let offset = 0; offset < 256; offset += 4) {
                signature = Math.imul(signature ^ read(destination + offset), 16777619) >>> 0
            }
        }
        assert.equal(signature, dma, `silicon DMA digest for seed 0x${seed.toString(16)}`)
    }
})

describe('behavior: device profile selection', () => {
    test('one WASM artifact loads family defaults and explicit runtime device overrides', async context => {
        const CortexEmu = await loadWrapper()
        const library = await new CortexEmu(wasmPath).initialize()
        const primary = 0x40021000, unrelated = 0x40004400, disabled = 0x40012400
        const unmapped = 0x40023000, added = 0x40001000, replaced = 0x40001400
        const counter = {
            read: (state, offset) => offset === 4 ? state.cycles : state.value,
            write: (state, offset, width, value) => { state.value = value },
            reset: state => { state.value = state.cycles = 0 },
            tick: (state, offset, width, cycles) => { state.cycles += cycles },
        }
        const family = { version: 1, instances: [
            { base: primary, size: 16, bindings: { ...counter, irq: 5 } },
            { base: unrelated, size: 16, bindings: counter },
            { base: disabled, size: 16, bindings: counter },
            { base: replaced, size: 16, bindings: counter },
        ] }
        const devices = [{ version: 1, instances: [] }, { version: 1, instances: [
            { base: primary, size: 16, bindings: { read: (state, offset) => offset === 4 ? state.cycles : state.value + 7,
                tick: null, irq: null } },
            { base: disabled, size: 16, disabled: true },
            { base: added, size: 16, bindings: { read: () => 55 } },
            { base: replaced, size: 16, replace: true, bindings: { read: () => 42 } },
        ] }]
        const machines = devices.map((device, index) => {
            const handle = library.create()
            assert.ok(handle)
            context.after(() => library.destroy(handle))
            library.configure(handle, index ? CortexEmu.CORE_M0 : CortexEmu.CORE_M3,
                0x08000000, 16384, 0x20000000, 2048, 8000000)
            library.loadFlash(handle, 0, 0x20000800)
            library.loadFlash(handle, 4, 0x08000009)
            library.loadFlash(handle, 8, 0xe7fee7fe)
            assert.equal(library.loadRuntimeProfile(handle, family, device), 0)
            assert.equal(library.getDevice(handle), CortexEmu.DEVICE_GENERIC)
            library.reset(handle)
            return handle
        })
        const [inherited, overridden] = machines
        assert.equal(library.read32(inherited, primary), 0)
        assert.equal(library.profileBinding(inherited, primary, 4, 0), 2)
        assert.equal(library.read32(overridden, primary), 7)
        assert.equal(library.profileBinding(inherited, unmapped, 4, 0), -1)
        assert.equal(library.profileBinding(overridden, disabled, 4, 0), 0)
        assert.equal(library.profileBinding(inherited, primary + 14, 4, 0), -1)
        assert.equal(library.read32(inherited, added), 0)
        assert.equal(library.read32(overridden, added), 55)
        assert.equal(library.read32(overridden, replaced), 42)
        assert.equal(library.profileBinding(overridden, replaced, 4, 1), 0)
        for (const [index, handle] of machines.entries()) {
            library.write32(handle, primary, 12 + index)
            library.write32(handle, unrelated, 22 + index)
            library.write32(handle, unmapped, 99)
            library.write32(handle, disabled, 99)
            const cycles = library.step(handle)
            assert.ok(cycles > 0)
            assert.equal(library.read32(handle, primary + 4), index ? 0 : cycles)
            assert.equal(library.read32(handle, unrelated + 4), cycles)
            assert.equal(library.read32(handle, unrelated), 22 + index)
            assert.equal(library.read32(handle, primary), index ? 20 : 12)
            assert.equal(library.read32(handle, unmapped), 0)
            assert.equal(library.read32(handle, disabled), index ? 0 : 99)
        }
        assert.equal(library.raiseProfileIrq(inherited, primary), 0)
        assert.equal(library.raiseProfileIrq(overridden, primary), -1)
        assert.equal(library.read32(inherited, 0xe000e200), 1 << 5)
        library.reset(inherited)
        assert.equal(library.read32(inherited, primary), 0)
        assert.equal(library.read32(overridden, unrelated), 23)
        assert.equal(library.read32(overridden, primary), 20)
        assert.equal(library.loadRuntimeProfile(overridden, family, { version: 1, instances: [
            { base: primary + 4, size: 4, bindings: { read: () => 1 } },
        ] }), -1)
        assert.equal(library.read32(overridden, primary), 20)
    })

    test('runtime F103 ADC1 preserves the silicon status sequence', async context => {
        const { emu, handle, read, write } = await create(context, 2, 4)
        assert.equal(emu.cortex_emu_load_device_profile(handle), 0)
        emu.cortex_emu_reset(handle)
        emu.cortex_emu_set_adc_value(handle, 1501)
        const adc = 0x40012400
        write(adc + 0x0c, 7 << 21)
        write(adc + 0x34, 17)
        for (const control of [0x008e0000, 0x008e0001, 0x008e0009, 0x008e0005]) write(adc + 8, control)
        assert.equal(read(adc), 0x00)
        write(adc + 8, 0x00de0001)
        assert.equal(read(adc), 0x12)
        assert.equal(read(adc + 0x4c), 1501)
        assert.equal(read(adc), 0x10)
        write(0x4002100c, 1 << 9)
        assert.equal(read(adc), 0x00)
    })

    test('one WASM instance serves every built-in device and core', async context => {
        const CortexEmu = await loadWrapper()
        assert.equal(CortexEmu.DEVICE_LEGACY_M0, CortexEmu.DEVICE_GENERIC)
        const library = await new CortexEmu(wasmPath).initialize()
        const handle = library.create()
        const f103 = library.create()
        assert.ok(handle && f103)
        context.after(() => {
            library.destroy(handle)
            library.destroy(f103)
        })
        const select = (machine, device) => {
            assert.equal(library.setDevice(machine, device), 0)
            assert.equal(library.getDevice(machine), device)
            library.reset(machine)
        }
        library.configure(handle, CortexEmu.CORE_M0, 0x08000000, 16384, 0x20000000, 2048, 8000000)
        select(handle, CortexEmu.DEVICE_GENERIC)
        library.write32(handle, 0x40021000, 1)
        assert.equal(library.read32(handle, 0x40021000) & 3, 3)
        select(handle, CortexEmu.DEVICE_MM32F0010)
        assert.equal(library.read32(handle, 0x40021018), 0)
        library.write32(handle, 0x40021018, 0xffffffff)
        assert.equal(library.read32(handle, 0x40021018), 0)

        library.configure(f103, CortexEmu.CORE_M3, 0x08000000, 65536, 0x20000000, 20480, 72000000)
        select(f103, CortexEmu.DEVICE_STM32F103)
        const dmaChannelSevenCount = 0x40020084
        library.write32(f103, 0x40021014, 1)
        library.write32(f103, dmaChannelSevenCount, 37)

        library.configure(handle, CortexEmu.CORE_M0PLUS, 0x08000000, 32768, 0x20000000, 6144, 48000000)
        select(handle, CortexEmu.DEVICE_STM32C0)
        assert.equal(library.read32(handle, 0x40021000), 0x1540)
        library.write32(handle, dmaChannelSevenCount, 13)
        assert.equal(library.read32(handle, dmaChannelSevenCount), 0)
        library.write32(handle, 0x40020808, 5)
        assert.equal(library.read32(handle, 0x40020808), 5)
        library.reset(handle)
        assert.equal(library.read32(handle, 0x40020808), 0)

        library.configure(handle, CortexEmu.CORE_M4, 0x08000000, 262144, 0x20000000, 65536, 84000000)
        select(handle, CortexEmu.DEVICE_STM32F401)
        assert.equal(library.read32(handle, 0x40023800), 0x83)
        assert.equal(library.read32(f103, dmaChannelSevenCount), 37)
        library.reset(f103)
        library.write32(f103, 0x40021014, 1)
        assert.equal(library.read32(f103, dmaChannelSevenCount), 0)
    })

    test('custom models register after initialization and handle guest MMIO independently', async context => {
        const CortexEmu = await loadWrapper()
        const library = await new CortexEmu(wasmPath).initialize()
        const address = 0x40021000
        const machines = [library.create(), library.create()]
        for (const handle of machines) {
            assert.ok(handle)
            context.after(() => library.destroy(handle))
            library.configure(handle, CortexEmu.CORE_M3, 0x08000000, 16384, 0x20000000, 2048, 8000000)
            library.loadFlash(handle, 0, 0x20000800)
            library.loadFlash(handle, 4, 0x08000009)
            library.loadFlash(handle, 8, 0x68014800)
            library.loadFlash(handle, 12, address)
        }
        const [first, second] = machines
        const model = initial => ({
            version: CortexEmu.CUSTOM_ABI_VERSION,
            value: 0,
            cycles: 0,
            read(reg) { return reg === address ? this.value : 0 },
            write(reg, width, value) {
                assert.equal(reg, address)
                this.lastWidth = width
                this.value = value
            },
            reset() { this.value = initial },
            tick(cycles) { this.cycles += cycles },
        })
        const firstModel = model(0xffffffff)
        const secondModel = model(7)
        assert.equal(library.setDevice(first, CortexEmu.DEVICE_CUSTOM), -1)
        assert.equal(library.setCustomDevice(first, { ...firstModel, version: 99 }), -1)
        assert.equal(library.getDevice(first), CortexEmu.DEVICE_GENERIC)
        assert.equal(library.setCustomDevice(first, firstModel), 0)
        assert.equal(library.setCustomDevice(second, secondModel), 0)
        library.reset(first)
        library.reset(second)
        assert.equal(library.read32(first, address), 0xffffffff)
        assert.equal(library.read8(first, address), 0xff)
        library.write16(first, address, 0xabcd1234)
        assert.equal(firstModel.lastWidth, 2)
        assert.equal(library.read16(first, address), 0x1234)
        const cycles = library.step(first) + library.step(first)
        assert.ok(cycles > 0)
        assert.equal(firstModel.cycles, cycles)
        assert.equal(library.getReg(first, 1), 0x1234)
        assert.equal(library.read32(second, address), 7)
        assert.equal(secondModel.cycles, 0)
        library.reset(first)
        assert.equal(library.read32(first, address), 0xffffffff)
        assert.equal(library.setDevice(first, CortexEmu.DEVICE_STM32F103), 0)
        library.reset(first)
        assert.notEqual(library.read32(first, address), 0xffffffff)
        assert.equal(library.setDevice(first, CortexEmu.DEVICE_CUSTOM), -1)
        assert.equal(library.read32(second, address), 7)
    })

    test('pin-serial UARTs use independent clock gates and sample complete frames', async context => {
        const { emu, handle, read, write, run } = await create(context, 2, 4)
        const first = 0x40013800
        const second = 0x40004400
        write(0x40021018, 1 << 14)
        write(first + 8, 64)
        write(second + 8, 64)
        assert.equal(read(first + 8), 64)
        assert.equal(read(second + 8), 0)
        write(0x4002101c, 1 << 17)
        assert.equal(read(second + 8), 0)
        write(second + 8, 64)
        assert.equal(read(second + 8), 64)

        write(first + 0x0c, 0x3404)
        write(first + 0x10, 2 << 12)
        const drive = level => emu.cortex_emu_set_gpio_input(handle, 0, level << 10)
        drive(1)
        drive(0)
        run(16)
        drive(1)
        run(64)
        assert.equal(read(first) & 0x3f, 0)

        const transmitBit = level => {
            drive(level)
            run(64)
        }
        transmitBit(0)
        const data = 0xa6
        for (let bit = 0; bit < 8; bit++) transmitBit((data >> bit) & 1)
        transmitBit(1)
        transmitBit(0)
        assert.equal(read(first) & 0x20, 0)
        transmitBit(1)
        assert.equal(read(first) & 0x3f, 0x23)
        assert.equal(read(first + 4), data)
        assert.equal(read(first) & 0x3f, 0)
        assert.equal(read(second) & 0x3f, 0)
    })

    test('F103 ADC flags follow the measured software-trigger sequence', async context => {
        const { emu, handle, read, write } = await create(context, 2, 4)
        emu.cortex_emu_set_adc_channel_value(handle, 17, 1501)
        write(0x40012434, 17)
        write(0x40012408, 0x008e0001)
        assert.equal(read(0x40012400), 0)
        write(0x40012408, 0x00de0001)
        assert.equal(read(0x40012400), 0x12)
        assert.equal(read(0x4001244c), 1501)
        assert.equal(read(0x40012400), 0x10)
        write(0x40012400, 0)
        assert.equal(read(0x40012400), 0)
    })

    test('F401 and C0 selections replace rather than combine device maps', async context => {
        const { emu, handle, read, write } = await create(context, 3, 1)
        assert.equal(emu.cortex_emu_get_device(handle), 1)
        assert.equal(emu.cortex_emu_set_device(handle, 2), 0)
        emu.cortex_emu_reset(handle)
        assert.equal(emu.cortex_emu_get_device(handle), 2)
        assert.equal(read(0x40021000), 0x1540)
        write(0x40021040, 0x00040000)
        write(0x40014814, 1)
        assert.equal(read(0x40014810) & 1, 1)
        assert.equal(emu.cortex_emu_set_device(handle, 1), 0)
        emu.cortex_emu_reset(handle)
        assert.equal(read(0x40023800), 0x83)
        read(0x40014810)
        assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle) >>> 0, 0x40014810)
    })

    test('invalid and incompatible MM32F0010 selections preserve the active device', async context => {
        const { emu, handle, read } = await create(context, 3, 1)
        assert.equal(emu.cortex_emu_set_device(handle, 99), -1)
        assert.equal(emu.cortex_emu_set_device(handle, 3), -1)
        emu.cortex_emu_reset(handle)
        assert.equal(emu.cortex_emu_get_device(handle), 1)
        assert.equal(read(0x40023800), 0x83)
    })

    test('MM32F0010 and C0 use the same memory buffer and shared device selection', async context => {
        const { emu, handle } = await create(context, 0)
        emu.cortex_emu_configure(handle, 0, 0x08000000, 16384, 0x20000000, 2048, 8000000)
        const pointer = emu.cortex_emu_get_mem_ptr(handle)
        emu.cortex_emu_load_flash(handle, 0x100, 0x12345678)
        emu.cortex_emu_write32(handle, 0x20000000, 0xabcdef01)
        assert.equal(emu.cortex_emu_set_device(handle, 3), 0)
        assert.equal(emu.cortex_emu_get_mem_ptr(handle), pointer)
        assert.equal(emu.cortex_emu_read32(handle, 0x08000100) >>> 0, 0x12345678)
        assert.equal(emu.cortex_emu_read32(handle, 0x20000000) >>> 0, 0xabcdef01)
        assert.equal(emu.cortex_emu_get_device(handle), 3)
        emu.cortex_emu_reset(handle)
        assert.equal(emu.cortex_emu_get_hclk_hz(handle), 8000000)
        assert.equal(emu.cortex_emu_set_device(handle, 2), 0)
        assert.equal(emu.cortex_emu_get_mem_ptr(handle), pointer)
        assert.equal(emu.cortex_emu_read32(handle, 0x20000000) >>> 0, 0xabcdef01)
        assert.equal(emu.cortex_emu_get_hclk_hz(handle), 0)
        assert.equal(emu.cortex_emu_set_device(handle, 3), 0)
        assert.equal(emu.cortex_emu_set_device(handle, 0), 0)
        assert.equal(emu.cortex_emu_get_device(handle), 0)
        assert.equal(emu.cortex_emu_get_hclk_hz(handle), 0)
    })
})

describe('behavior: portable Cortex interrupt rules', () => {
    test('legacy Cortex-M0 identification register retains its emulated value', async context => {
        const { read } = await create(context, 0)
        assert.equal(read(0x40013400), 0xcc4350d1)
    })

    test('MRS reads BASEPRI into a high register', async context => {
        const { emu, handle, load, step } = await create(context, 3)
        load(0x200, 0x8811f380)
        load(0x204, 0x8811f3ef)
        emu.cortex_emu_set_reg(handle, 0, 0x50)
        step(); step()
        assert.equal(emu.cortex_emu_get_reg(handle, 8), 0x50)
        assert.equal(emu.cortex_emu_get_fault_count(handle), 0)
    })

    test('DWT cycle counter counts only while enabled and supports reset', async context => {
        const { load, write, read, step } = await create(context, 3)
        load(0x200, 0xbf00bf00)
        load(0x204, 0xbf00bf00)
        write(0xe0001000, 1)
        step()
        assert.equal(read(0xe0001004), 0)
        write(0xe000edfc, 0x01000000)
        step(); step()
        assert.equal(read(0xe0001004), 2)
        write(0xe0001000, 0)
        step()
        assert.equal(read(0xe0001004), 2)
        write(0xe0001004, 17)
        assert.equal(read(0xe0001004), 17)
    })

    test('SysTick waits for the first countdown and clears COUNTFLAG on CTRL read', async context => {
        const { load, write, read, step, active } = await create(context, 3)
        load(0x200, 0xbf00bf00)
        load(0x204, 0xbf00bf00)
        write(0xe000e014, 3)
        write(0xe000e018, 0)
        write(0xe000e010, 7)
        step()
        assert.equal(read(0xe000e018), 3)
        assert.equal(read(0xe000e010) & 0x10000, 0)
        step(); step()
        assert.equal(read(0xe000e018), 1)
        assert.equal(active(), 0)
        step()
        assert.equal(read(0xe000e018), 0)
        assert.equal(read(0xe000e010) & 0x10000, 0x10000)
        assert.equal(read(0xe000e010) & 0x10000, 0)
        step()
        assert.equal(active(), 15)
    })

    test('nested exceptions preserve independent floating-point contexts', async context => {
        const { emu, handle, load, write, step, active } = await create(context, 3, 1)
        load(11 * 4, 0x08000211)
        load(44 * 4, 0x08000221)
        load(0x200, 0x0a10ee00)
        load(0x204, 0xbf00df00)
        load(0x208, 0x3a10ee10)
        load(0x210, 0x1a10ee00)
        load(0x214, 0x4a10ee10)
        load(0x218, 0xbf004770)
        load(0x220, 0x2a10ee00)
        load(0x224, 0xbf004770)
        write(0xe000ed88, 0x00f00000)
        write(0xe000ed1c, 0x80000000)
        write(0xe000e41c, 0x40)
        write(0xe000e100, 1 << 28)
        emu.cortex_emu_set_reg(handle, 0, 0x3f800000)
        emu.cortex_emu_set_reg(handle, 1, 0x40000000)
        emu.cortex_emu_set_reg(handle, 2, 0x40400000)
        step(); step(); step()
        assert.equal(active(), 11)
        assert.equal(emu.cortex_emu_get_reg(handle, 14) >>> 0, 0xffffffe9)
        write(0xe000e200, 1 << 28)
        step()
        assert.equal(active(), 44)
        assert.equal(emu.cortex_emu_get_reg(handle, 14) >>> 0, 0xffffffe1)
        step()
        assert.equal(active(), 11)
        step()
        assert.equal(emu.cortex_emu_get_reg(handle, 4) >>> 0, 0x40000000)
        step()
        assert.equal(active(), 0)
        step(); step()
        assert.equal(emu.cortex_emu_get_reg(handle, 3) >>> 0, 0x3f800000)
    })

    test('exception entry aligns and restores a four-byte-aligned stack', async context => {
        const { emu, handle, load, read, step, active } = await create(context, 3)
        load(11 * 4, 0x08000211)
        load(0x200, 0xbf00df00)
        load(0x210, 0xbf004770)
        emu.cortex_emu_set_reg(handle, 13, 0x2000fffc)
        step()
        assert.equal(active(), 11)
        assert.equal(emu.cortex_emu_get_reg(handle, 13) >>> 0, 0x2000ffd8)
        assert.equal(read(0x2000fff4) & 0x200, 0x200)
        step()
        assert.equal(emu.cortex_emu_get_reg(handle, 13) >>> 0, 0x2000fffc)
        assert.equal(emu.cortex_emu_get_reg(handle, 16) & 0x200, 0)
    })

    test('PSP thread mode stacks on PSP and returns through EXC_RETURN', async context => {
        const { emu, handle, load, read, step, active } = await create(context, 3)
        load(11 * 4, 0x08000211)
        load(0x200, 0x8809f380)
        load(0x204, 0x8814f381)
        load(0x208, 0xbf00df00)
        load(0x210, 0xbf004770)
        emu.cortex_emu_set_reg(handle, 0, 0x20008000)
        emu.cortex_emu_set_reg(handle, 1, 2)
        step(); step(); step()
        assert.equal(active(), 11)
        assert.equal(emu.cortex_emu_get_reg(handle, 13) >>> 0, 0x20010000)
        assert.equal(emu.cortex_emu_get_reg(handle, 20) >>> 0, 0x20007fe0)
        assert.equal(emu.cortex_emu_get_reg(handle, 14) >>> 0, 0xfffffffd)
        assert.equal(read(0x20007ff8), 0x0800020a)
        step()
        assert.equal(active(), 0)
        assert.equal(emu.cortex_emu_get_reg(handle, 13) >>> 0, 0x20008000)
        assert.equal(emu.cortex_emu_get_reg(handle, 19) >>> 0, 0x20010000)
        assert.equal(emu.cortex_emu_get_reg(handle, 15) >>> 0, 0x0800020a)
    })

    test('PendSV and SysTick remain pending under BASEPRI and respect priority', async context => {
        const { emu, handle, load, write, read, step, active } = await create(context, 3)
        load(14 * 4, 0x08000211)
        load(15 * 4, 0x08000215)
        load(0x200, 0x8811f380)
        load(0x204, 0x8811f381)
        load(0x210, 0xe7fee7fe)
        load(0x214, 0xe7fee7fe)
        emu.cortex_emu_set_reg(handle, 0, 0x80)
        emu.cortex_emu_set_reg(handle, 1, 0)
        write(0xe000ed20, 0x80f00000)
        step()
        write(0xe000ed04, (1 << 28) | (1 << 26))
        assert.equal(read(0xe000ed04) & 0x14000000, 0x14000000)
        step()
        assert.equal(active(), 0)
        step()
        assert.equal(active(), 15)
        assert.equal(read(0xe000ed04) & 0x14000000, 0x10000000)
        write(0xe000ed04, 1 << 27)
        assert.equal(read(0xe000ed04) & 0x14000000, 0)
    })

    for (const core of [0, 1, 2, 3]) {
        test(`core ${core}: SVC enters its handler and returns to the next instruction`, async context => {
            const { emu, handle, load, read, step, active } = await create(context, core)
            load(11 * 4, 0x08000211)
            load(0x200, 0xbf00df00)
            load(0x210, 0xbf004770)
            step()
            assert.equal(active(), 11)
            assert.equal(read(emu.cortex_emu_get_reg(handle, 13) + 24), 0x08000202)
            step()
            assert.equal(active(), 0)
            assert.equal(emu.cortex_emu_get_reg(handle, 15), 0x08000202)
        })

        test(`core ${core}: masked SVC escalates to HardFault`, async context => {
            const { emu, handle, load, step, active } = await create(context, core)
            load(3 * 4, 0x08000211)
            load(11 * 4, 0x08000215)
            load(0x200, 0xbf00df00)
            emu.cortex_emu_set_reg(handle, 17, 1)
            step()
            assert.equal(active(), 3)
            assert.equal(emu.cortex_emu_get_fault_count(handle), 1)
        })

        if (core >= 2) test(`core ${core}: BASEPRI-masked SVC escalates to HardFault`, async context => {
            const { emu, handle, load, write, step, active } = await create(context, core)
            load(3 * 4, 0x08000211)
            load(11 * 4, 0x08000215)
            load(0x200, 0xf3802080)
            load(0x204, 0xdf008811)
            write(0xe000ed1c, 0x80000000)
            step()
            step()
            step()
            assert.equal(active(), 3)
            assert.equal(emu.cortex_emu_get_fault_count(handle), 1)
        })

        test(`core ${core}: DSB and ISB advance execution`, async context => {
            const { emu, handle, load, step, active } = await create(context, core)
            load(0x200, 0x8f4ff3bf)
            load(0x204, 0x8f6ff3bf)
            step()
            step()
            assert.equal(active(), 0)
            assert.equal(emu.cortex_emu_get_reg(handle, 15), 0x08000208)
        })

        test(`core ${core}: pending priority and IRQ31 are independent of SysTick`, async context => {
            const { emu, handle, write, step, active } = await create(context, core)
            write(0xe000e100, 0x80000000)
            write(0xe000e200, 0x80000000)
            step()
            assert.equal(active(), 47)
            emu.cortex_emu_reset(handle)
            write(0xe000ed20, 0xf0000000)
            write(0xe000e41c, 0x20)
            write(0xe000e100, 1 << 28)
            write(0xe000ed04, 1 << 26)
            write(0xe000e200, 1 << 28)
            step()
            assert.equal(active(), 44)
        })

        test(`core ${core}: equal priority waits and higher priority preempts`, async context => {
            const { write, step, active } = await create(context, core)
            write(0xe000e41c, 0xc0c0)
            write(0xe000e100, (1 << 28) | (1 << 29))
            write(0xe000e200, 1 << 28)
            step()
            assert.equal(active(), 44)
            write(0xe000e200, 1 << 29)
            step()
            assert.equal(active(), 44)
            write(0xe000e41c, 0x40c0)
            step()
            assert.equal(active(), 45)
        })

        test(`core ${core}: generic TIM3 update reaches the existing IRQ`, async context => {
            const { write, load, step, active } = await create(context, core)
            const irq = core < 2 ? 16 : 29
            load((irq + 16) * 4, 0x08000205)
            write(0xe000e100, 1 << irq)
            write(0x4000042c, 5)
            write(0x4000040c, 1)
            write(0x40000400, 1)
            for (let count = 0; count < 100 && active() !== irq + 16; count++) step()
            assert.equal(active(), irq + 16)
        })

        test(`core ${core}: disabled and cleared pending IRQs stay isolated through repeated requests`, async context => {
            const { write, read, load, step, active } = await create(context, core)
            load(44 * 4, 0x08000203)
            load(0x200, 0xbf00e7fe)
            load(0x204, 0xe7fe4770)
            for (let iteration = 0; iteration < 128; iteration++) {
                write(0xe000e180, 1 << 28)
                write(0xe000e200, (1 << 28) | (1 << 29))
                write(0xe000e200, 1 << 28)
                step()
                assert.equal(active(), 0)
                assert.equal(read(0xe000e200) & 0x30000000, 0x30000000)
                write(0xe000e280, 1 << 28)
                assert.equal(read(0xe000e200) & 0x30000000, 1 << 29)
                write(0xe000e100, 1 << 28)
                step()
                assert.equal(active(), 0)
                write(0xe000e200, 1 << 28)
                write(0xe000e200, 1 << 28)
                step()
                assert.equal(active(), 44)
                assert.equal(read(0xe000e200) & 0x30000000, 1 << 29)
                step()
                assert.equal(active(), 0)
                write(0xe000e280, 1 << 29)
            }
        })
    }
})

describe('behavior: target isolation and peripheral contracts', () => {
    test('F401 CRC rejects unmodeled control and registers', async context => {
        const control = await create(context, 3, 1)
        control.write(0x40023830, 0x1000)
        control.write(0x40023008, 2)
        assert.equal(control.emu.cortex_emu_get_unhandled_peripheral(control.handle) >>> 0, 0x40023008)
        const register = await create(context, 3, 1)
        register.write(0x40023830, 0x1000)
        register.read(0x40023010)
        assert.equal(register.emu.cortex_emu_get_unhandled_peripheral(register.handle) >>> 0, 0x40023010)
    })

    test('F401 enabled FPU executes the measured single-precision addition', async context => {
        const { emu, handle, load, read, write, step } = await create(context, 3, 1)
        load(0x200, 0x0a00eeb7)
        load(0x204, 0x0a00ee30)
        load(0x208, 0x0a10ee10)
        write(0xe000ed88, 0x00f00000)
        assert.equal(read(0xe000ed88), 0x00f00000)
        for (let index = 0; index < 3; index++) step()
        assert.equal(emu.cortex_emu_get_reg(handle, 0), 0x40000000)
        assert.equal(emu.cortex_emu_get_fault_count(handle), 0)
    })

    test('F401 FPU moves and adds varied single-precision registers', async context => {
        const { emu, handle, load, write, step } = await create(context, 3, 1)
        for (const [index, instruction] of [0x0a90ee02, 0x1a90ee05, 0xdaa5ee72, 0x2a90ee1d, 0xfa00eefe, 0x3a90ee1f].entries())
            load(0x200 + index * 4, instruction)
        for (const [left, right, expected] of [[0x3fc00000, 0x40100000, 0x40700000], [0xc0a00000, 0x40000000, 0xc0400000]]) {
            emu.cortex_emu_reset(handle)
            write(0xe000ed88, 0x00f00000)
            emu.cortex_emu_set_reg(handle, 0, left)
            emu.cortex_emu_set_reg(handle, 1, right)
            for (let index = 0; index < 6; index++) step()
            assert.equal(emu.cortex_emu_get_reg(handle, 2) >>> 0, expected)
            assert.equal(emu.cortex_emu_get_reg(handle, 3) >>> 0, 0xbf000000)
            assert.equal(emu.cortex_emu_get_fault_count(handle), 0)
        }
    })

    test('F401 FPU executes exact subtraction, multiplication and division', async context => {
        for (const [instruction, left, right, expected] of [
            [0xdae5ee72, 0x3fc00000, 0x40100000, 0xbf400000],
            [0xdaa5ee62, 0x3fc00000, 0x40100000, 0x40580000],
            [0xdaa5eec2, 0x3fc00000, 0x3f000000, 0x40400000]
        ]) {
            const { emu, handle, load, write, step } = await create(context, 3, 1)
            load(0x200, 0x0a90ee02)
            load(0x204, 0x1a90ee05)
            load(0x208, instruction)
            load(0x20c, 0x2a90ee1d)
            write(0xe000ed88, 0x00f00000)
            emu.cortex_emu_set_reg(handle, 0, left)
            emu.cortex_emu_set_reg(handle, 1, right)
            for (let index = 0; index < 4; index++) step()
            assert.equal(emu.cortex_emu_get_reg(handle, 2) >>> 0, expected)
            assert.equal(emu.cortex_emu_get_fault_count(handle), 0)
        }
    })

    test('F401 FPU access follows CPACR and privilege', async context => {
        for (const [access, unprivileged, allowed] of [[0, 0, false], [0x00500000, 0, true], [0x00500000, 1, false], [0x00f00000, 1, true]]) {
            const { emu, handle, load, write, step, active } = await create(context, 3, 1)
            load(3 * 4, 0x08000209)
            load(0x200, 0x0a00eeb7)
            write(0xe000ed88, access)
            emu.cortex_emu_set_reg(handle, 18, unprivileged)
            step()
            assert.equal(active(), allowed ? 0 : 3)
        }
    })

    test('FPU is absent by default outside the F401 Cortex-M4 profile', async context => {
        for (const [core, device] of [[0, 1], [1, 1], [2, 1], [3, 0]]) {
            const { emu, handle, load, write, step, active } = await create(context, core, device)
            load(3 * 4, 0x08000209)
            load(0x200, 0x0a00eeb7)
            write(0xe000ed88, 0x00f00000)
            step()
            assert.equal(active(), 3)
            assert.equal(emu.cortex_emu_get_fault_count(handle), 1)
        }
    })

    test('generic optional FPU executes shared instructions and enforces CPACR', async context => {
        for (const core of [3, 4, 5]) {
            for (const [access, unprivileged, allowed] of [[0, 0, false], [0x00500000, 0, true],
                [0x00500000, 1, false], [0x00f00000, 1, true]]) {
                const { emu, handle, load, read, write, step, active } = await create(context, core, 0)
                assert.equal(emu.cortex_emu_configure_fpu(handle, 1), 0)
                emu.cortex_emu_reset(handle)
                load(3 * 4, 0x08000209)
                load(0x200, 0x0a00eeb7)
                load(0x204, 0x0a00ee30)
                load(0x208, 0x0a10ee10)
                write(0xe000ed88, access)
                assert.equal(read(0xe000ed88), access)
                emu.cortex_emu_set_reg(handle, 18, unprivileged)
                step()
                assert.equal(active(), allowed ? 0 : 3)
                if (allowed) {
                    step()
                    step()
                    assert.equal(emu.cortex_emu_get_reg(handle, 0) >>> 0, 0x40000000)
                    assert.equal(emu.cortex_emu_get_fault_count(handle), 0)
                }
            }
            const { emu, handle, load, write, step, active } = await create(context, core, 0)
            assert.equal(emu.cortex_emu_configure_fpu(handle, 1), 0)
            assert.equal(emu.cortex_emu_configure_fpu(handle, 0), 0)
            assert.equal(emu.cortex_emu_configure_fpu(handle, 2), -1)
            load(3 * 4, 0x08000209)
            load(0x200, 0x0a00eeb7)
            write(0xe000ed88, 0x00f00000)
            step()
            assert.equal(active(), 3)
        }
        const { emu, handle } = await create(context, 2, 0)
        assert.equal(emu.cortex_emu_configure_fpu(handle, 1), -1)
    })

    test('JavaScript wrapper configures the optional FPU', async context => {
        const CortexEmu = await loadWrapper()
        const library = await new CortexEmu(wasmPath).initialize()
        const handle = library.create()
        context.after(() => library.destroy(handle))
        library.configure(handle, CortexEmu.CORE_M4, 0x08000000, 16384, 0x20000000, 2048, 8000000)
        assert.equal(library.configureFpu(handle, true), 0)
        assert.equal(library.configureFpu(handle, false), 0)
        assert.equal(library.configureFpu(handle, 1), -1)
    })

    test('JavaScript wrapper reports unclassified instructions outside guest exceptions', async context => {
        const CortexEmu = await loadWrapper()
        const library = await new CortexEmu(wasmPath).initialize()
        const handle = library.create()
        context.after(() => library.destroy(handle))
        library.configure(handle, CortexEmu.CORE_M4, 0x08000000, 16384, 0x20000000, 2048, 8000000)
        assert.equal(library.configureUnimplementedStop(handle, true), 0)
        assert.equal(library.configureUnimplementedStop(handle, 1), -1)
        library.loadFlash(handle, 0, 0x20000800)
        library.loadFlash(handle, 4, 0x08000009)
        library.reset(handle)
        library.step(handle)
        assert.equal(library.getExecutionStop(handle), CortexEmu.STOP_UNCLASSIFIED_INSN)
        assert.equal(library.getExecutionStopAddress(handle), 0x08000008)
        library.reset(handle)
        assert.equal(library.getExecutionStop(handle), CortexEmu.STOP_NONE)
    })

    test('F401 FPU state is isolated per instance and cleared on reset', async context => {
        const { emu, handle, load, read, write, step } = await create(context, 3, 1)
        const second = emu.cortex_emu_create()
        assert.ok(second)
        context.after(() => emu.cortex_emu_destroy(second))
        emu.cortex_emu_configure(second, 3, 0x08000000, 262144, 0x20000000, 65536, 84000000)
        emu.cortex_emu_set_device(second, 1)
        emu.cortex_emu_load_flash(second, 0, 0x20010000)
        emu.cortex_emu_load_flash(second, 4, 0x08000201)
        emu.cortex_emu_load_flash(second, 0x200, 0x0a10ee10)
        emu.cortex_emu_reset(second)
        load(0x200, 0x0a00eeb7)
        write(0xe000ed88, 0x00f00000)
        step()
        assert.equal(emu.cortex_emu_read32(second, 0xe000ed88), 0)
        emu.cortex_emu_write32(second, 0xe000ed88, 0x00f00000)
        emu.cortex_emu_step(second)
        assert.equal(emu.cortex_emu_get_reg(second, 0), 0)
        emu.cortex_emu_reset(handle)
        assert.equal(read(0xe000ed88), 0)
        load(0x200, 0x0a10ee10)
        write(0xe000ed88, 0x00f00000)
        step()
        assert.equal(emu.cortex_emu_get_reg(handle, 0), 0)
    })

    test('F401 FPU executes rounded and exceptional arithmetic with status', async context => {
        for (const [instruction, left, right, expected, status] of [
            [0xdaa5ee72, 0x3f800000, 0x33800000, 0x3f800000, 0x10],
            [0xdaa5ee72, 0x3f800000, 1, 0x3f800000, 0x10],
            [0xdaa5ee72, 0x7f800000, 0x3f800000, 0x7f800000, 0],
            [0xdaa5ee72, 0x7fc00000, 0x3f800000, 0x7fc00000, 0],
            [0xdaa5ee72, 0x7f7fffff, 0x7f7fffff, 0x7f800000, 0x14],
            [0xdae5ee72, 0x3f800000, 0x33000000, 0x3f800000, 0x10],
            [0xdaa5ee62, 0x3f8ccccd, 0x3f8ccccd, 0x3f9ae148, 0x10],
            [0xdaa5eec2, 0x3f800000, 0x40400000, 0x3eaaaaab, 0x10],
            [0xdaa5eec2, 0x3f800000, 0, 0x7f800000, 2]
        ]) {
            const { emu, handle, load, write, step } = await create(context, 3, 1)
            load(0x200, 0x0a90ee02)
            load(0x204, 0x1a90ee05)
            load(0x208, instruction)
            load(0x20c, 0x2a90ee1d)
            load(0x210, 0x3a10eef1)
            write(0xe000ed88, 0x00f00000)
            emu.cortex_emu_set_reg(handle, 0, left)
            emu.cortex_emu_set_reg(handle, 1, right)
            for (let index = 0; index < 5; index++) step()
            assert.equal(emu.cortex_emu_get_reg(handle, 2) >>> 0, expected)
            assert.equal(emu.cortex_emu_get_reg(handle, 3) >>> 0, status)
            assert.equal(emu.cortex_emu_get_fault_count(handle), 0)
        }
    })

    test('F401 DMA stream copies byte and halfword counts without changing adjacent data', async context => {
        const { emu, handle, read, write, step } = await create(context, 3, 1)
        for (const [control, count, trailing] of [[0x680, 5, 0xdeadbef0], [0x2e80, 3, 0xdeaddef0]]) {
            emu.cortex_emu_reset(handle)
            write(0x20001000, 0x12345678)
            write(0x20001004, 0x9abcdef0)
            write(0x20001100, 0xdeadbeef)
            write(0x20001104, 0xdeadbeef)
            write(0x40023830, 0x400000)
            write(0x40026410, control)
            write(0x40026414, count)
            write(0x40026418, 0x20001000)
            write(0x4002641c, 0x20001100)
            write(0x40026424, 7)
            write(0x40026410, control | 1)
            for (let index = 0; index < count + 1; index++) step()
            assert.equal(emu.cortex_emu_is_halted(handle), 0)
            assert.equal(read(0x20001100), 0x12345678)
            assert.equal(read(0x20001104), trailing)
            assert.equal(read(0x40026400), 0x30)
            assert.equal(read(0x40026410), control)
            assert.equal(read(0x40026414), 0)
        }
    })

    test('F401 DMA2 stream copies SRAM words and clears completion flags', async context => {
        const { emu, handle, read, write, step } = await create(context, 3, 1)
        const values = [0x12345678, 0x9abcdef0, 0x55aa33cc, 0x87654321]
        values.forEach((value, index) => write(0x20001000 + index * 4, value))
        write(0x40023830, 0x400000)
        assert.equal(read(0x40026424), 0x21)
        write(0x40026410, 0x5680)
        write(0x40026414, 4)
        write(0x40026418, 0x20001000)
        write(0x4002641c, 0x20001100)
        write(0x40026424, 0x27)
        write(0x40026410, 0x5681)
        for (let index = 0; index < 8; index++) step()
        assert.equal(emu.cortex_emu_is_halted(handle), 0)
        assert.deepEqual(values.map((_, index) => read(0x20001100 + index * 4)), values)
        assert.equal(read(0x40026400), 0x30)
        assert.equal(read(0x40026410), 0x5680)
        assert.equal(read(0x40026414), 0)
        assert.equal(read(0x40026424), 0x27)
        write(0x40026408, 0x3d)
        assert.equal(read(0x40026400), 0)
    })

    test('F401 DMA stream rejects overlapping, out-of-range and unsupported transfers', async context => {
        const { emu, handle, write } = await create(context, 3, 1)
        for (const [source, destination, control] of [
            [0x20001000, 0x20001004, 0x5681],
            [0x2000fffc, 0x20001100, 0x5681],
            [0x20001001, 0x20001100, 0x2e81],
            [0x20001000, 0x20001100, 0xe81],
            [0x20001000, 0x20001100, 0x5683]
        ]) {
            emu.cortex_emu_reset(handle)
            write(0x40023830, 0x400000)
            write(0x40026414, 4)
            write(0x40026418, source)
            write(0x4002641c, destination)
            write(0x40026424, 7)
            write(0x40026410, control)
            assert.equal(emu.cortex_emu_is_halted(handle), 1)
            assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), 0x40026410)
        }
    })

    test('F401 DMA stream pauses with its clock disabled and resets cleanly', async context => {
        const { emu, handle, read, write, step } = await create(context, 3, 1)
        write(0x20001000, 0x11223344)
        write(0x20001004, 0x55667788)
        write(0x40023830, 0x400000)
        write(0x40026414, 2)
        write(0x40026418, 0x20001000)
        write(0x4002641c, 0x20001100)
        write(0x40026424, 7)
        write(0x40026410, 0x5681)
        step()
        assert.equal(read(0x40026414), 1)
        assert.equal(read(0x40026400), 0x10)
        write(0x40023830, 0)
        step()
        assert.equal(read(0x20001104), 0)
        write(0x40023830, 0x400000)
        step()
        assert.equal(read(0x20001104), 0x55667788)
        assert.equal(read(0x40026400), 0x30)
        emu.cortex_emu_reset(handle)
        write(0x40023830, 0x400000)
        assert.equal(read(0x40026400), 0)
        assert.equal(read(0x40026410), 0)
        assert.equal(read(0x40026424), 0x21)
    })

    test('F401 SPI1 transfers with unconfigured pins match disconnected input', async context => {
        const { emu, handle, read, write, run } = await create(context, 3, 1)
        write(0x40013000, 0x31c)
        assert.equal(read(0x40013000), 0)
        write(0x40023844, 0x1000)
        assert.equal(read(0x40013008), 2)
        write(0x40013000, 0x31c)
        write(0x40013004, 0)
        assert.equal(read(0x40013000), 0x31c)
        assert.equal(read(0x40013004), 0)
        assert.equal(emu.cortex_emu_is_halted(handle), 0)
        write(0x40013000, 0x35c)
        for (const byte of [0xa5, 0x5a]) {
            emu.cortex_emu_write8(handle, 0x4001300c, byte)
            run(1024)
            assert.equal(read(0x40013008), 3)
            assert.equal(emu.cortex_emu_read8(handle, 0x4001300c), 0)
            assert.equal(read(0x40013008), 2)
        }
        assert.equal(emu.cortex_emu_is_halted(handle), 0)
    })

    test('F401 SPI1 rejects configured pins and unmodeled overrun', async context => {
        const { emu, handle, write, run } = await create(context, 3, 1)
        for (const [port, pin] of [[0, 5], [0, 6], [0, 7], [1, 3], [1, 4], [1, 5]]) {
            emu.cortex_emu_reset(handle)
            write(0x40023830, 1 << port)
            const base = 0x40020000 + port * 0x400
            write(base, 2 << (pin * 2))
            write(base + 0x20, 5 << (pin * 4))
            write(0x40023844, 0x1000)
            write(0x40013000, 0x35c)
            write(0x4001300c, 0x55)
            assert.equal(emu.cortex_emu_is_halted(handle), 1)
            assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), 0x4001300c)
        }
        emu.cortex_emu_reset(handle)
        write(0x40023844, 0x1000)
        write(0x40013000, 0x35c)
        write(0x4001300c, 0x55)
        run(1024)
        write(0x4001300c, 0xaa)
        assert.equal(emu.cortex_emu_is_halted(handle), 1)
        assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), 0x4001300c)
    })

    test('F401 out-of-range SRAM accesses halt without modifying valid memory', async context => {
        const { emu, handle, read, write } = await create(context, 3, 1)
        write(0x2000fffc, 0x12345678)
        for (const [width, address] of [[8, 0x20010000], [16, 0x2000ffff], [32, 0x2000fffe]]) {
            for (const operation of ['read', 'write']) {
                emu.cortex_emu_reset(handle)
                emu[`cortex_emu_${operation}${width}`](handle, address, 0)
                assert.equal(emu.cortex_emu_is_halted(handle), 1, `${operation}${width}`)
                assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), address)
                assert.equal(read(0x2000fffc), 0x12345678)
            }
        }
    })

    test('unsupported F401 peripherals and option bytes reject reads and writes', async context => {
        const { emu, handle, read, write } = await create(context, 3, 1)
        for (const address of [0x40013010, 0x40005400, 0x40026000, 0x40003000, 0x40002c00, 0x40023c08, 0x40023c14]) {
            emu.cortex_emu_reset(handle)
            read(address)
            assert.equal(emu.cortex_emu_is_halted(handle), 1, `read 0x${address.toString(16)}`)
            assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), address)
            emu.cortex_emu_reset(handle)
            write(address, 0)
            assert.equal(emu.cortex_emu_is_halted(handle), 1, `write 0x${address.toString(16)}`)
            assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), address)
        }
    })

    test('disabled FPU takes the modeled hard-fault path', async context => {
        const { emu, handle, load, step, active } = await create(context, 3, 1)
        load(3 * 4, 0x08000209)
        load(0x200, 0x0a00ee30)
        step()
        assert.equal(active(), 3)
        assert.equal(emu.cortex_emu_get_fault_code(handle), 8)
        assert.equal(emu.cortex_emu_get_fault_count(handle), 1)
    })

    test('F401 flash lock sequence is isolated and programming controls fail closed', async context => {
        const { emu, handle, write, read } = await create(context, 3, 1)
        const second = emu.cortex_emu_create()
        assert.ok(second)
        context.after(() => emu.cortex_emu_destroy(second))
        emu.cortex_emu_configure(second, 3, 0x08000000, 262144, 0x20000000, 65536, 84000000)
        assert.equal(emu.cortex_emu_set_device(second, 1), 0)
        emu.cortex_emu_reset(second)
        assert.equal(read(0x40023c10) >>> 31, 1)
        write(0x40023c04, 0x45670123)
        assert.equal(read(0x40023c10) >>> 31, 1)
        write(0x40023c04, 0xcdef89ab)
        assert.equal(read(0x40023c10) >>> 31, 0)
        assert.equal(emu.cortex_emu_read32(second, 0x40023c10) >>> 31, 1)
        write(0x40023c10, 0x80000000)
        assert.equal(read(0x40023c10) >>> 31, 1)
        write(0x40023c04, 0x45670123)
        write(0x40023c04, 0xcdef89ab)
        write(0x40023c10, 1)
        assert.equal(emu.cortex_emu_is_halted(handle), 1)
        assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), 0x40023c10)
        emu.cortex_emu_reset(handle)
        assert.equal(read(0x40023c10) >>> 31, 1)
        for (const address of [0, 0x08000000]) {
            for (const width of [8, 16, 32]) {
                emu.cortex_emu_reset(handle)
                write(0x40023c04, 0x45670123)
                write(0x40023c04, 0xcdef89ab)
                const original = read(address)
                emu[`cortex_emu_write${width}`](handle, address, 0)
                assert.equal(emu.cortex_emu_is_halted(handle), 1)
                assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), address)
                assert.equal(read(address), original)
            }
        }
    })

    test('F401 accepts a valid HSI PLL configuration and rejects an invalid one', async context => {
        const { emu, handle, write, read } = await create(context, 3, 1)
        write(0x40023804, 0x04013010)
        assert.equal(emu.cortex_emu_is_halted(handle), 0)
        assert.equal(read(0x40023804), 0x04013010)
        write(0x40023c00, 1)
        write(0x40023800, 0x01000083)
        assert.equal(read(0x40023800) & 0x03000000, 0x03000000)
        write(0x40023808, 2)
        assert.equal(read(0x40023808) & 0x0f, 0x0a)
        write(0x40023808, 0)
        write(0x40023800, 0x83)
        assert.equal(emu.cortex_emu_is_halted(handle), 0)
        for (const invalid of [0x04013001, 0x01013010, 0x04413010, 0x07002a08, 0x84013010]) {
            emu.cortex_emu_reset(handle)
            write(0x40023804, invalid)
            assert.equal(emu.cortex_emu_is_halted(handle), 1, `PLL 0x${invalid.toString(16)}`)
            assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), 0x40023804)
        }
    })

    test('selected timer profiles and state remain independent across instances', async context => {
        const { emu, handle, write, read } = await create(context, 3, 1)
        const generic = emu.cortex_emu_create()
        assert.ok(generic)
        context.after(() => emu.cortex_emu_destroy(generic))
        emu.cortex_emu_configure(generic, 3, 0x08000000, 262144, 0x20000000, 65536, 84000000)
        emu.cortex_emu_reset(generic)
        emu.cortex_emu_write32(generic, 0x4000002c, 123)
        emu.cortex_emu_write32(generic, 0x4000042c, 456)
        write(0x4000002c, 999)
        write(0x40023840, 1)
        assert.equal(read(0x4000002c), 0xffffffff)
        write(0x4000002c, 789)
        assert.equal(emu.cortex_emu_read32(generic, 0x4000002c), 123)
        assert.equal(emu.cortex_emu_read32(generic, 0x4000042c), 456)
        assert.equal(read(0x4000002c), 789)
        read(0x4000042c)
        assert.equal(emu.cortex_emu_is_halted(handle), 1)
        assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), 0x4000042c)
        assert.equal(emu.cortex_emu_is_halted(generic), 0)
        assert.equal(emu.cortex_emu_set_device(generic, 1), 0)
        emu.cortex_emu_reset(generic)
        emu.cortex_emu_write32(generic, 0x40023840, 1)
        assert.equal(emu.cortex_emu_read32(generic, 0x4000002c) >>> 0, 0xffffffff)
        assert.equal(emu.cortex_emu_set_device(generic, 0), 0)
        emu.cortex_emu_reset(generic)
        assert.equal(emu.cortex_emu_read32(generic, 0x4000002c), 0)
    })

    test('generic UART retains its existing register layout and TX behavior', async context => {
        const { emu, handle, write, read } = await create(context)
        write(0x40004428, 0x55)
        assert.equal(emu.cortex_emu_uart_tx_pending(handle, 1), 1)
        assert.equal(emu.cortex_emu_uart_read_tx(handle, 1), 0x55)
        assert.equal(read(0x4000441c) & 0xc0, 0xc0)
    })

    test('UART register layouts and capture remain isolated across selected devices', async context => {
        const { emu, handle, write, read } = await create(context, 3, 1)
        const generic = emu.cortex_emu_create()
        assert.ok(generic)
        context.after(() => emu.cortex_emu_destroy(generic))
        emu.cortex_emu_configure(generic, 3, 0x08000000, 262144, 0x20000000, 65536, 84000000)
        emu.cortex_emu_reset(generic)
        write(0x40023840, 0x20000)
        write(0x40004408, 139)
        emu.cortex_emu_write32(generic, 0x40004428, 0x66)
        assert.equal(read(0x40004408), 139)
        assert.equal(emu.cortex_emu_uart_tx_pending(handle, 1), 0)
        assert.equal(emu.cortex_emu_uart_read_tx(generic, 1), 0x66)
        assert.equal(emu.cortex_emu_set_device(generic, 1), 0)
        emu.cortex_emu_reset(generic)
        emu.cortex_emu_write32(generic, 0x40023840, 0x20000)
        assert.equal(emu.cortex_emu_read32(generic, 0x40004400), 0xc0)
        emu.cortex_emu_write32(generic, 0x40004428, 0x55)
        assert.equal(emu.cortex_emu_is_halted(generic), 1)
        assert.equal(emu.cortex_emu_get_unhandled_peripheral(generic), 0x40004428)
        assert.equal(emu.cortex_emu_is_halted(handle), 0)
        assert.equal(read(0x40004408), 139)
        assert.equal(emu.cortex_emu_set_device(generic, 0), 0)
        emu.cortex_emu_reset(generic)
        emu.cortex_emu_write32(generic, 0x40004428, 0x77)
        assert.equal(emu.cortex_emu_uart_read_tx(generic, 1), 0x77)
    })

    test('F401 TIM2 stops at zero ARR and uses the loaded prescaler', async context => {
        const { write, read, run } = await create(context, 3, 1)
        write(0x40023840, 1)
        write(0x4000002c, 0)
        write(0x40000014, 1)
        write(0x40000010, 0)
        write(0x40000000, 1)
        run(100)
        assert.equal(read(0x40000010) & 1, 0)
        assert.equal(read(0x40000024), 0)
        write(0x40000000, 0)
        write(0x40000028, 3)
        write(0x4000002c, 5)
        write(0x40000014, 1)
        write(0x40000010, 0)
        write(0x40000000, 1)
        run(15)
        assert.equal(read(0x40000010) & 1, 0)
        run(15)
        assert.equal(read(0x40000010) & 1, 1)
    })

    test('F401 TIM2 re-enters until its asserted update source is cleared', async context => {
        const { write, load, step, active } = await create(context, 3, 1)
        load(44 * 4, 0x08000203)
        load(0x200, 0xbf00e7fe)
        load(0x204, 0xe7fe4770)
        write(0x40023840, 1)
        write(0xe000e100, 1 << 28)
        write(0x4000000c, 1)
        write(0x40000014, 1)
        step()
        assert.equal(active(), 44)
        step()
        assert.equal(active(), 0)
        step()
        assert.equal(active(), 44)
        write(0x40000010, 0)
        step()
        step()
        assert.equal(active(), 0)
    })

    test('F401 USART2 transmits timed bytes only while PA2 is configured', async context => {
        const { emu, handle, write, read, run } = await create(context, 3, 1)
        write(0x40023830, 1)
        write(0x40023840, 0x20000)
        write(0x40020000, 0xa8000020)
        write(0x40020020, 0x700)
        write(0x40004408, 139)
        write(0x4000440c, 0x2008)
        write(0x40004404, 0x55)
        run(1380)
        assert.equal(read(0x40004400) & 0xc0, 0x80)
        assert.equal(emu.cortex_emu_uart_tx_pending(handle, 1), 0)
        run(30)
        assert.equal(read(0x40004400) & 0xc0, 0xc0)
        assert.equal(emu.cortex_emu_uart_read_tx(handle, 1), 0x55)
        write(0x40020020, 0)
        write(0x40004404, 0xaa)
        run(1410)
        assert.equal(emu.cortex_emu_uart_read_tx(handle, 1), -1)
        assert.equal(emu.cortex_emu_is_halted(handle), 0)
    })

    test('F401 USART2 queues frames and reports capture overflow without losing bytes silently', async context => {
        const { emu, handle, write, read, run } = await create(context, 3, 1)
        write(0x40023830, 1)
        write(0x40023840, 0x20000)
        write(0x40020000, 0xa8000020)
        write(0x40020020, 0x700)
        write(0x40004408, 139)
        write(0x4000440c, 0x2008)
        write(0x40023808, 0x1000)
        write(0x40004404, 0x31)
        run(20)
        write(0x40004404, 0x32)
        assert.equal(read(0x40004400) & 0xc0, 0)
        run(2700)
        assert.equal(emu.cortex_emu_uart_tx_pending(handle, 1), 0)
        run(100)
        assert.equal(emu.cortex_emu_uart_read_tx(handle, 1), 0x31)
        run(2800)
        assert.equal(emu.cortex_emu_uart_read_tx(handle, 1), 0x32)
        assert.equal(read(0x40004400) & 0xc0, 0xc0)
        for (let index = 0; index < 17 && !emu.cortex_emu_is_halted(handle); index++) {
            write(0x40004404, index)
            run(2800)
        }
        assert.equal(emu.cortex_emu_is_halted(handle), 1)
        assert.equal(emu.cortex_emu_get_unhandled_peripheral(handle), 0x40004404)
        emu.cortex_emu_reset(handle)
        assert.equal(emu.cortex_emu_uart_tx_pending(handle, 1), 0)
    })
})

describe('hardware-exact: STM32F401RC CRC SWD measurements, 2026-12-03', () => {
    test('CRC clock gating ignores writes and retains the accumulator', async context => {
        const { write, read } = await create(context, 3, 1)
        assert.deepEqual([read(0x40023000), read(0x40023004), read(0x40023008)], [0, 0, 0])
        write(0x40023000, 0x12345678)
        write(0x40023830, 0x1000)
        assert.deepEqual([read(0x40023000), read(0x40023004), read(0x40023008)], [0xffffffff, 0, 0])
        write(0x40023000, 0x12345678)
        write(0x40023830, 0)
        assert.deepEqual([read(0x40023000), read(0x40023004), read(0x40023008)], [0, 0, 0])
        write(0x40023000, 0x87654321)
        write(0x40023830, 0x1000)
        assert.deepEqual([read(0x40023000), read(0x40023004), read(0x40023008)], [0xdf8a8a2b, 0, 0])
    })

    test('CRC word accumulation, independent data and reset', async context => {
        const { write, read } = await create(context, 3, 1)
        write(0x40023830, 0x1000)
        write(0x40023008, 1)
        assert.deepEqual([read(0x40023000), read(0x40023004), read(0x40023008)], [0xffffffff, 0, 0])
        write(0x40023004, 0x1234abcd)
        assert.equal(read(0x40023004), 0xcd)
        write(0x40023000, 0x12345678)
        assert.equal(read(0x40023000), 0xdf8a8a2b)
        write(0x40023000, 0x87654321)
        assert.equal(read(0x40023000), 0xc15a147d)
        write(0x40023008, 1)
        assert.deepEqual([read(0x40023000), read(0x40023004), read(0x40023008)], [0xffffffff, 0xcd, 0])
    })
})

describe('STM32F401RC SWD replay and model checks, 2026-12-02', () => {
    // Wicro 9b08f26, tests/cortex-emu.test.js. The board compared R2/R3 and
    // PC. FPSCR is an additional offline check for these exact operations.
    test('F401 SRAM FPU vectors preserve exact results and leave FPSCR clear', async context => {
        for (const [op, left, right, result] of [
            [0xdaa5ee72, 0x3fc00000, 0x40100000, 0x40700000],
            [0xdaa5ee72, 0xc0a00000, 0x40000000, 0xc0400000],
            [0xdae5ee72, 0x3fc00000, 0x40100000, 0xbf400000],
            [0xdaa5ee62, 0x3fc00000, 0x40100000, 0x40580000],
            [0xdaa5eec2, 0x3fc00000, 0x3f000000, 0x40400000]
        ]) {
            const { emu, handle, write, step } = await create(context, 3, 1, 16000000)
            write(0xe000ed88, 0x00f00000)
            const code = [0x0a90ee02, 0x1a90ee05, op, 0x2a90ee1d, 0xfa00eefe, 0x3a90ee1f, 0x4a10eef1]
            code.forEach((word, i) => write(0x20000000 + 4 * i, word))
            emu.cortex_emu_set_reg(handle, 0, left)
            emu.cortex_emu_set_reg(handle, 1, right)
            emu.cortex_emu_set_reg(handle, 15, 0x20000000)
            for (let i = 0; i < 6; i++) step()
            const reg = i => emu.cortex_emu_get_reg(handle, i) >>> 0
            assert.deepEqual([reg(2), reg(3), reg(15)], [result, 0xbf000000, 0x20000018])
            step()
            assert.equal(reg(4), 0)
            assert.equal(emu.cortex_emu_get_fault_count(handle), 0)
        }
    })

    test('F401 out-of-range guest load escalates precise BusFault to HardFault', async context => {
        const { emu, handle, read, write, step, active } = await create(context, 3, 1, 16000000)
        write(0x2000000c, 0x20000101)
        write(0x20000100, 0xe7febe00)
        write(0x20000200, 0xbe006801)
        write(0xe000ed08, 0x20000000)
        emu.cortex_emu_set_reg(handle, 0, 0x20010000)
        emu.cortex_emu_set_reg(handle, 15, 0x20000200)
        step()
        assert.equal(active(), 3)
        assert.equal(emu.cortex_emu_get_reg(handle, 15), 0x20000100)
        assert.equal(read(0xe000ed28) & 0x8200, 0x8200)
        assert.equal(read(0xe000ed2c) & 0x40000000, 0x40000000)
        assert.equal(read(0xe000ed38), 0x20010000)
        assert.equal(read(emu.cortex_emu_get_reg(handle, 13) + 24), 0x20000200)
    })

    test('F401 HSI SRAM data and aligned or halfword-offset loop windows', async context => {
        const { emu, handle, write, step } = await create(context, 3, 1, 16000000)
        write(0x40023830, 0x400001)
        write(0x40023840, 0x20001)
        const pc = 0x20000000
        for (const [op, address, windows] of [
            [0x3001, 0x20000800, {8: 8}], [0x6008, 0x20000800, {8: 17}],
            [0x6808, 0x20000800, {1: 2, 2: 4, 4: 7, 8: 13}],
            [0x6808, 0x40020010, {8: 13}], [0x6808, 0x40000024, {1: 4, 2: 8, 4: 15, 8: 29}]
        ]) {
            for (let i = 0; i < 4; i++) write(pc + i * 4, op | op << 16)
            emu.cortex_emu_set_reg(handle, 1, address)
            emu.cortex_emu_set_reg(handle, 15, pc)
            let cycles = 0
            for (let i = 1; i <= 8; i++) {
                cycles += step()
                if (windows[i]) assert.equal(cycles, windows[i])
            }
        }
        for (const [offset, code, expected] of [
            [0, [0x3b01, 0xd1fd], 398], [2, [0x3b01, 0xd1fd], 597],
            [0, [0x3001, 0x3b01, 0xd1fc], 597], [2, [0x3001, 0x3b01, 0xd1fc], 598]
        ]) {
            code.forEach((hw, i) => emu.cortex_emu_write16(handle, pc + offset + i * 2, hw))
            emu.cortex_emu_set_reg(handle, 3, 100)
            emu.cortex_emu_set_reg(handle, 15, pc + offset)
            let cycles = 0
            for (let i = 0; i < code.length * 100; i++) cycles += step()
            assert.equal(emu.cortex_emu_get_reg(handle, 15), pc + offset + code.length * 2)
            assert.equal(cycles, expected)
        }
    })

    test('F401 ISPR store to handler entry takes 17 cycles and stacks PC after three NOPs', async context => {
        const { emu, handle, write, read, step, active } = await create(context, 3, 1, 16000000)
        write(0x20000000, 0xbf006008)
        write(0x20000004, 0xbf00bf00)
        write(0x20000100, 0xe7febe00)
        write(0x200004b0, 0x20000101)
        write(0xe000ed08, 0x20000400)
        write(0xe000e100, 1 << 28)
        emu.cortex_emu_set_reg(handle, 0, 1 << 28)
        emu.cortex_emu_set_reg(handle, 1, 0xe000e200)
        emu.cortex_emu_set_reg(handle, 13, 0x2000f000)
        emu.cortex_emu_set_reg(handle, 15, 0x20000000)
        let cycles = 0
        for (let i = 0; i < 5; i++) cycles += step()
        assert.equal(active(), 44)
        assert.equal(emu.cortex_emu_get_reg(handle, 15), 0x20000100)
        assert.equal(read(emu.cortex_emu_get_reg(handle, 13) + 24), 0x20000008)
        assert.equal(cycles, 17)
    })
    test('F401 HSI stack transfers charge each register and the PC refill', async context => {
        const { emu, handle, load, step } = await create(context, 3, 1, 16000000)
        load(0x200, 0xbdb0b5b0)
        emu.cortex_emu_set_reg(handle, 14, 0x08000211)
        assert.equal(step(), 5)
        assert.equal(step(), 7)
        assert.equal(emu.cortex_emu_get_reg(handle, 15), 0x08000210)
    })

    test('F401 DMA2 and USART2 flag polling with the measured SRAM probe body', async context => {
        // Exclude the two Arduino micros() calls. Only the aggregate DWT
        // windows were captured. See docs/stm32f401-timing.md for residuals.
        for (const dma of [true, false]) {
            const { emu, handle, write, read, step } = await create(context, 3, 1, 16000000)
            write(0x40023830, 0x400001)
            write(0x40023840, 0x20001)
            if (dma) {
                write(0x20003000, 0x12345678)
                write(0x2000303c, 0x89abcdef)
                write(0x40026410, 0x5680)
                write(0x40026414, 16)
                write(0x40026418, 0x20003000)
                write(0x4002641c, 0x20003100)
                write(0x40026424, 7)
            } else {
                write(0x40020000, 0xa8000020)
                write(0x40020020, 0x700)
                write(0x40004408, 139)
                write(0x4000440c, 0x2008)
            }
            const start = 0x20001004
            const code = [0x4631, 0x4642, 0x464b, 0x6818, 0x4638, dma ? 0x6008 : 0x6048,
                0xf3bf, 0x8f4f, 0x6818, 0x4210, 0xd0fc]
            code.forEach((hw, i) => emu.cortex_emu_write16(handle, start + i * 2, hw))
            emu.cortex_emu_set_reg(handle, 6, dma ? 0x40026410 : 0x40004400)
            emu.cortex_emu_set_reg(handle, 7, dma ? 0x5681 : 0x55)
            emu.cortex_emu_set_reg(handle, 8, dma ? 0x20 : 0x40)
            emu.cortex_emu_set_reg(handle, 9, dma ? 0x40026400 : 0x40004400)
            emu.cortex_emu_set_reg(handle, 15, start)
            const stop = start + code.length * 2
            let cycles = 0
            for (let i = 0; i < 2000 && emu.cortex_emu_get_reg(handle, 15) !== stop; i++) cycles += step()
            assert.equal(emu.cortex_emu_get_reg(handle, 15), stop)
            assert.equal(emu.cortex_emu_get_fault_count(handle), 0)
            if (dma) {
                assert.equal(read(0x20003100), 0x12345678)
                assert.equal(read(0x2000313c), 0x89abcdef)
                assert.equal(read(0x40026414), 0)
                // Subtract the nine-cycle MOV + eight NOP reference body.
                // The two physical DWT windows differ by 89 cycles.
                assert.ok(Math.abs((cycles - 9) - (252 - 163)) < 7, String(cycles))
            } else {
                assert.equal(emu.cortex_emu_uart_read_tx(handle, 1), 0x55)
                assert.equal(cycles, 1406)
            }
        }
    })

    test('eight consecutive SRAM NOPs consume eight cycles', async context => {
        const { emu, handle, write, step } = await create(context, 3, 1)
        for (let index = 0; index < 4; index++) write(0x20000000 + index * 4, 0xbf00bf00)
        emu.cortex_emu_set_reg(handle, 15, 0x20000000)
        let cycles = 0
        for (let index = 0; index < 8; index++) cycles += step()
        assert.equal(cycles, 8)
    })

    test('HSI PLL and flash controller lock register observations', async context => {
        const { write, read } = await create(context, 3, 1)
        write(0x40023c00, 1)
        write(0x40023804, 0x04013010)
        assert.equal(read(0x40023804), 0x04013010)
        write(0x40023800, 0x01000083)
        assert.equal(read(0x40023800) & 0x03000083, 0x03000083)
        write(0x40023808, 2)
        assert.equal(read(0x40023808), 0x0a)
        write(0x40023808, 0)
        write(0x40023800, 0x83)
        assert.equal(read(0x40023c10) >>> 31, 1)
        write(0x40023c04, 0x45670123)
        assert.equal(read(0x40023c10) >>> 31, 1)
        write(0x40023c04, 0xcdef89ab)
        assert.equal(read(0x40023c10) >>> 31, 0)
        write(0x40023c10, 0x80000000)
        assert.equal(read(0x40023c10) >>> 31, 1)
    })

    test('repeated pending IRQ priority and tie ordering matches the firmware stress trace', async context => {
        const { write, load, step, active } = await create(context, 3, 1)
        load(44 * 4, 0x08000203)
        load(45 * 4, 0x08000207)
        load(0x200, 0xbf00e7fe)
        load(0x204, 0xbf004770)
        load(0x208, 0xe7fe4770)
        const priorities = [0x4080, 0x8080, 0x8040]
        const expected = [[45, 44], [44, 45], [44, 45]]
        for (let iteration = 0; iteration < 192; iteration++) {
            const mode = iteration % priorities.length
            write(0xe000e180, (1 << 28) | (1 << 29))
            write(0xe000e41c, priorities[mode])
            write(0xe000e200, (1 << 28) | (1 << 29))
            write(0xe000e100, (1 << 28) | (1 << 29))
            step()
            assert.equal(active(), expected[mode][0], `iteration ${iteration}, first IRQ`)
            step()
            assert.equal(active(), 0)
            step()
            assert.equal(active(), expected[mode][1], `iteration ${iteration}, second IRQ`)
            step()
            assert.equal(active(), 0)
        }
    })

    test('TIM2 reset, update generation, and register readback', async context => {
        const { write, read } = await create(context, 3, 1)
        write(0x40023840, 1)
        assert.deepEqual([0, 0x0c, 0x10, 0x24, 0x28, 0x2c].map(offset => read(0x40000000 + offset)), [0, 0, 0, 0, 0, 0xffffffff])
        write(0x40000028, 7)
        write(0x4000002c, 1000)
        write(0x40000014, 1)
        assert.deepEqual([0x10, 0x24, 0x28, 0x2c].map(offset => read(0x40000000 + offset)), [1, 0, 7, 1000])
        write(0x40000010, 0)
        write(0x4000000c, 1)
        assert.deepEqual([read(0x4000000c), read(0x40000010)], [1, 0])
    })

    test('TIM2 default compare flags on counter reset and periodic overflow', async context => {
        const { write, read, run } = await create(context, 3, 1)
        write(0x40023840, 1)
        write(0x4000002c, 1000)
        write(0x40000024, 1)
        write(0x40000014, 1)
        assert.equal(read(0x40000010), 0x1f)
        write(0x40000010, 0)
        write(0x40000024, 1)
        write(0x40000024, 0)
        assert.equal(read(0x40000010), 0x1e)
        write(0x40000010, 0)
        write(0x40000014, 1)
        assert.equal(read(0x40000010), 1)
        write(0x40000010, 0)
        write(0x4000002c, 2047)
        write(0x40000000, 1)
        run(2050)
        assert.equal(read(0x40000010), 0x1f)
    })

    test('USART2 and GPIOA PA2 configuration register readback', async context => {
        const { write, read } = await create(context, 3, 1)
        write(0x40023830, 1)
        write(0x40023840, 0x20000)
        assert.deepEqual([read(0x40004400), read(0x40004408), read(0x4000440c)], [0xc0, 0, 0])
        write(0x40020000, 0xa8000020)
        write(0x40020020, 0x700)
        write(0x40004408, 0x8b)
        write(0x4000440c, 0x2008)
        assert.deepEqual([read(0x40020000), read(0x40020020), read(0x40004400), read(0x40004408), read(0x4000440c), read(0x40004410), read(0x40004414)], [0xa8000020, 0x700, 0xc0, 0x8b, 0x2008, 0, 0])
    })
})

test('STM32F103 Flash scratch page programming, busy stall, EOP and relock', async context => {
    const { emu, handle, read, write, load, step } = await create(context, 2, 4, 8000000)
    const page = 0x0800fc00, key = 0x40022004, sr = key + 8, cr = key + 12
    load(0xfbfc, 0x12345678)
    load(0xfc00, 0)
    assert.equal(read(cr), 0x80)
    write(cr, 0x42)
    assert.equal(read(sr), 0)
    write(key, 0x45670123)
    write(key, 0xcdef89ab)
    write(cr, 2)
    write(cr + 4, page + 16)
    write(cr, 0x1042)
    assert.equal(read(sr), 1)
    write(cr, 0x80)
    assert.equal(read(page), 0)
    assert.ok(step() >= 320000)
    assert.equal(read(sr), 32)
    assert.equal(read(0xe000e200) & 16, 16)
    assert.equal(read(page - 4), 0x12345678)
    write(cr, 1)
    for (let i = 0; i < 64; i += 2) {
        write(sr, 32)
        emu.cortex_emu_write16(handle, page + i, 0x3100 + i)
        assert.equal(read(sr), 1)
        assert.ok(step() >= 560)
        assert.equal(read(sr), 32)
        assert.equal(emu.cortex_emu_read16(handle, page + i), 0x3100 + i)
    }
    assert.equal(read(page + 64), 0xffffffff)
    write(sr, 32)
    emu.cortex_emu_write16(handle, page, 123)
    assert.equal(read(sr), 4)
    write(sr, 4)
    write(cr, 128)
    emu.cortex_emu_write16(handle, page, 0)
    assert.equal(read(page) & 0xffff, 0x3100)
    assert.equal(read(sr), 0)
})

test('STM32F103 Flash wrong key blocks unlock until reset and SRAM executes during erase', async context => {
    const { emu, handle, read, write, step, run } = await create(context, 2, 4, 8000000)
    const key = 0x40022004, sr = key + 8, cr = key + 12
    const unlock = () => { write(key, 0x45670123); write(key, 0xcdef89ab) }
    write(key, 0)
    unlock()
    assert.equal(read(cr), 0x80)
    emu.cortex_emu_reset(handle)
    unlock()
    write(0x20000800, 0xe7fee7fe)
    emu.cortex_emu_set_reg(handle, 15, 0x20000800)
    write(cr, 4)
    write(cr, 0x44)
    assert.ok(step() < 10)
    assert.equal(read(sr), 1)
    run(320000)
    assert.equal(read(sr), 32)
    assert.equal(read(0x08000200), 0xffffffff)
})

test('STM32F103 ADC2 scans timed samples, pauses under gating and pends IRQ18', async context => {
    const { emu, handle, read, write, step } = await create(context, 2, 4, 8000000)
    const adc = 0x40012800
    for (let i = 0; i < 128; i += 4) write(0x20000800 + i, 0xbf00bf00)
    emu.cortex_emu_set_reg(handle, 15, 0x20000800)
    emu.cortex_emu_set_adc_channel_value(handle, 0, 0x345)
    emu.cortex_emu_set_adc_channel_value(handle, 1, 0xabc)
    write(0x40021018, 1 << 10)
    write(adc + 4, 0x120)
    write(adc + 0x2c, 1 << 20)
    write(adc + 0x34, 1 << 5)
    write(adc + 8, 0x5e0801)
    assert.equal(read(adc), 16)
    write(0x40021018, 0)
    for (let i = 0; i < 4; i++) step()
    write(0x40021018, 1 << 10)
    for (const sample of [0x3450, 0xabc0]) {
        for (let i = 0; i < 27; i++) step()
        assert.equal(read(adc), 16)
        step()
        assert.equal(read(adc), 18)
        assert.equal(read(0xe000e200) & (1 << 18), 1 << 18)
        assert.equal(read(adc + 0x4c), sample)
        assert.equal(read(adc), 16)
        write(0xe000e280, 1 << 18)
    }
    write(adc + 8, 0x5e0001)
    write(0x4002100c, 1 << 10)
    write(0x4002100c, 0)
    assert.equal(read(adc), 0)
    assert.equal(read(adc + 8), 0)
})

test('STM32F103 ADC2 regular simultaneous conversion packs both channels for DMA', async context => {
    const { emu, handle, read, write, run } = await create(context, 2, 4, 8000000)
    assert.equal(emu.cortex_emu_load_device_profile(handle), 0)
    write(0x40021018, 3 << 9)
    write(0x40021014, 1)
    emu.cortex_emu_set_adc_channel_value(handle, 0, 0x234)
    emu.cortex_emu_set_adc_channel_value(handle, 1, 0x567)
    write(0x4002000c, 1)
    write(0x40020010, 0x4001244c)
    write(0x40020014, 0x20000800)
    write(0x40020008, 0xa01)
    write(0x40012834, 1)
    write(0x40012808, 0x1e0001)
    write(0x40012404, 6 << 16)
    write(0x40012408, 0x5e0101)
    run(80)
    assert.equal(read(0x4002000c), 0)
    assert.equal(read(0x20000800), 0x05670234)
    assert.equal(read(0x4001284c), 0x567)
})

test('STM32F103 SRAM WFI keeps Flash, ADC2 and SPI2 DMA progressing', async context => {
    const { emu, handle, read, write, run } = await create(context, 2, 4, 8000000)
    write(0x20000800, 0xe7febf30)
    emu.cortex_emu_set_reg(handle, 15, 0x20000800)
    write(0x40021018, 1 << 10)
    write(0x40012804, 0x20)
    write(0x40012808, 0x5e0001)
    write(0x40021014, 1)
    write(0x4002101c, 1 << 14)
    write(0x40003800, 0x344)
    write(0x40003804, 1)
    write(0x40020048, 1)
    write(0x4002004c, 0x4000380c)
    write(0x40020050, 0x20001000)
    write(0x40020044, 1)
    write(0x4000380c, 0xa5)
    write(0x40022004, 0x45670123)
    write(0x40022004, 0xcdef89ab)
    write(0x40022010, 0x1001)
    emu.cortex_emu_write16(handle, 0x0800fc00, 0x1234)
    run(600)
    assert.equal(emu.cortex_emu_get_reg(handle, 15), 0x20000802)
    assert.equal(read(0x40020048), 0)
    assert.equal(read(0x40012800), 18)
    assert.equal(read(0x4002200c), 32)
    assert.equal(read(0xe000e200) & 0x40010, 0x40010)
})

test('STM32F103 ADC2 counts interrupt entry once with a runtime profile', async context => {
    const { emu, handle, read, write, step, active } = await create(context, 2, 4, 8000000)
    assert.equal(emu.cortex_emu_load_device_profile(handle), 0)
    write(0x40021018, 1 << 10)
    write(0x40012808, 0x5e0001)
    write(0xe000e100, 1 << 28)
    write(0xe000e200, 1 << 28)
    let elapsed = step()
    assert.equal(active(), 44)
    while (elapsed < 28) {
        assert.equal(read(0x40012800), 16)
        const cycles = step()
        assert.ok(cycles > 0)
        elapsed += cycles
    }
    assert.equal(read(0x40012800), 18)
})

test('STM32F103 SPI2 waits for DMA service and raises RXNE before the final idle edge', async context => {
    const { emu, handle, read, write, step } = await create(context, 2, 4, 8000000)
    for (let i = 0; i < 640; i += 4) write(0x20000800 + i, 0xbf00bf00)
    emu.cortex_emu_set_reg(handle, 15, 0x20000800)
    write(0x40021014, 1)
    write(0x4002101c, 1 << 14)
    write(0x40003800, 0xb5c)
    write(0x4002005c, 1)
    write(0x40020060, 0x4000380c)
    write(0x40020064, 0x20001000)
    write(0x40020058, 0x511)
    write(0x40003804, 2)
    for (let i = 0; i < 10; ++i) step()
    assert.equal(read(0x4002005c), 1)
    step()
    assert.equal(read(0x4002005c), 0)
    let elapsed = 0
    while (elapsed < 248) {
        assert.equal(read(0x40003808), 0x82)
        const cycles = step()
        assert.ok(cycles > 0)
        elapsed += cycles
    }
    assert.equal(read(0x40003808), 0x83)
    for (let i = 0; i < 8; ++i) step()
    assert.equal(read(0x40003808), 3)
})

test('STM32F103 CAN1 gates loopback, handles abort and preserves a locked FIFO', async context => {
    const { emu, handle, read, write, run } = await create(context, 2, 4, 8000000)
    assert.equal(emu.cortex_emu_load_device_profile(handle), 0)
    const can = 0x40006400
    assert.equal(read(can), 0)
    write(0x4002101c, 1 << 25)
    assert.equal(read(can), 0x10002)
    write(can, 0)
    write(can + 0x180, 1)
    run(5000)
    assert.equal(read(can + 8) & 3, 0)
    write(can + 8, 0x80)
    assert.equal(read(can + 8) & 3, 1)
    write(can + 8, 1)
    write(can, 1)
    write(can + 0x1c, 0xc0120001)
    write(can + 0x200, 1)
    write(can + 0x204, 1)
    write(can + 0x20c, 1)
    write(can + 0x21c, 1)
    write(can + 0x240, 0x200000)
    write(can + 0x244, 0x400000)
    write(can + 0x200, 0)
    write(can, 8)
    for (let i = 0; i < 4; ++i) {
        write(can + 0x184, 4)
        write(can + 0x188, i)
        write(can + 0x180, 0x400001)
        run(2000)
        assert.equal(read(can + 8) & 3, 3)
        write(can + 8, 1)
    }
    assert.equal(read(can + 12), 0x1b)
    for (let i = 0; i < 3; ++i) {
        assert.equal(read(can + 0x1b4), 0x104)
        assert.equal(read(can + 0x1b8), i)
        write(can + 12, 0x20)
    }
    assert.equal(read(can + 12), 16)
    write(0x40021010, 1 << 25)
    assert.equal(read(can), 0)
    write(0x40021010, 0)
    assert.equal(read(can), 0x10002)
    assert.equal(read(can + 12), 0)
})

test('STM32F103 WWDG pauses with APB1 gated and resets after a legal refresh', async context => {
    const { emu, handle, read, write, step, run } = await create(context, 2, 4, 8000000)
    assert.equal(emu.cortex_emu_load_device_profile(handle), 0)
    const cr = 0x40002c00, gate = 0x4002101c, csr = 0x40021024
    write(0x20000100, 123)
    write(gate, 1 << 11)
    write(cr + 4, 0x42)
    write(cr, 0xc3)
    write(gate, 0)
    run(20000)
    write(gate, 1 << 11)
    assert.equal(read(cr), 0xc3)
    run(8500)
    assert.equal(read(cr), 0xc1)
    write(cr, 0xc3)
    run(8000)
    assert.equal(read(csr) & (1 << 30), 0)
    for (let i = 0; i < 10000 && !(read(csr) & (1 << 30)); i++) step()
    assert.equal(read(csr) & 0x44000000, 0x44000000)
    assert.equal(read(0x20000100), 123)
    write(csr, 1 << 24)
    assert.equal(read(csr) & 0x44000000, 0)
})

test('STM32F103 IWDG protects reload and restarts the CPU during run', async context => {
    const { emu, handle, read, write, run } = await create(context, 2, 4, 8000000)
    assert.equal(emu.cortex_emu_load_device_profile(handle), 0)
    const key = 0x40003000, csr = 0x40021024
    write(key + 8, 3)
    assert.equal(read(key + 8), 4095)
    write(key, 0xcccc)
    write(key, 0x5555)
    write(key + 8, 3)
    write(key, 0xaaaa)
    run(2000)
    write(key, 0xaaaa)
    run(2000)
    assert.equal(read(csr) & (1 << 29), 0)
    run(2000)
    assert.equal(read(csr) & 0x24000000, 0x24000000)
    assert.equal(read(key + 8), 4095)
})
