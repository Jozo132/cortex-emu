/**
 * cortex_emu.js — Hand-written JavaScript interface for the cortex-emu WASM module.
 *
 * Loads the bare-metal WASM binary built with clang + wasm-ld (no Emscripten).
 * Works in both browser (fetch API) and Node.js (fs.readFileSync) environments.
 *
 * Usage (ES module / Node.js):
 *
 *   import CortexEmu from './cortex_emu.js'
 *   const emu = await new CortexEmu('./dist/cortex_emu.wasm').initialize()
 *   const handle = emu.create()
 *   emu.configure(handle, CortexEmu.CORE_M0, 0x08000000, 32768, 0x20000000, 2048, 48000000)
 *   for (let i = 0; i + 3 < fw.length; i += 4)
 *       emu.loadFlash(handle, i, fw.readUInt32LE(i))
 *   emu.reset(handle)
 *   emu.run(handle, 100000)
 *   console.log('PC =', emu.getReg(handle, 15).toString(16))
 *   emu.destroy(handle)
 *
 * Usage (browser, script tag):
 *
 *   <script type="module">
 *     import CortexEmu from './cortex_emu.js'
 *     const emu = await new CortexEmu('/dist/cortex_emu.wasm').initialize()
 *     ...
 *   </script>
 */

/** @typedef {number} EmuHandle  — integer pointer into WASM linear memory */

const isNodeRuntime = typeof process !== 'undefined' &&
    process.versions != null && process.versions.node != null

class CortexEmu {
    // ── Core type constants ────────────────────────────────────────────────
    static CORE_M0     = 0
    static CORE_M0PLUS = 1
    static CORE_M3     = 2
    static CORE_M4     = 3
    static CORE_M33    = 4
    static CORE_M7     = 5
    static CORE_M55    = 6
    static CORE_M85    = 7
    static STOP_NONE = 0
    static STOP_UNCLASSIFIED_INSN = 1
    static DEVICE_GENERIC = 0
    static DEVICE_STM32F401 = 1
    static DEVICE_LEGACY_M0 = 0
    static DEVICE_STM32C0 = 2
    static DEVICE_MM32F0010 = 3
    static DEVICE_STM32F103 = 4
    static DEVICE_CUSTOM = 5
    static DEVICE_RP2350 = 6
    static DEVICE_STM32H743 = 7
    static DEVICE_STM32H723 = 8
    static DEVICE_STM32G431 = 9
    static DEVICE_STM32WB55 = 10
    static DEVICE_AIR105 = 11
    static DEVICE_STM32N657 = 12
    static DEVICE_RA8M1 = 13
    static CUSTOM_ABI_VERSION = 1
    static PROFILE_VERSION = 1

    // ── Register index constants ───────────────────────────────────────────
    static REG_XPSR    = 16
    static REG_PRIMASK = 17
    static REG_CONTROL = 18
    static REG_MSP     = 19
    static REG_PSP     = 20

    /** @type {WebAssembly.Instance} */    // @ts-ignore
    _wasm = null
    /** @type {Record<string, Function>} */ // @ts-ignore
    _ex   = null   // shorthand for _wasm.exports
    _customDevices = new Map()
    _runtimeProfiles = new Map()

    /** @param {string} wasm_path  Path to cortex_emu.wasm */
    constructor(wasm_path = '') {
        this.wasm_path = wasm_path
    }

    // ── Initialization ─────────────────────────────────────────────────────

    /**
     * Load and instantiate the WASM module.
     * @param {string} [wasm_path] Override the path provided to the constructor.
     * @returns {Promise<this>}
     */
    initialize = async (wasm_path = '') => {
        if (this._wasm) return this   // already initialized

        const path = wasm_path || this.wasm_path || './dist/cortex_emu.wasm'
        let wasmBuffer

        if (!isNodeRuntime) {
            // Browser: fetch the wasm file
            const resp = await fetch(path + '?t=' + Date.now())
            wasmBuffer = await resp.arrayBuffer()
        } else {
            // Node.js: read from filesystem
            const {readFileSync} = await import('fs')
            const {resolve}      = await import('path')
            const {fileURLToPath, URL} = await import('url')

            let resolved = path
            if (path === './dist/cortex_emu.wasm') {
                try {
                    resolved = fileURLToPath(new URL('./dist/cortex_emu.wasm', import.meta.url))
                } catch (_) {
                    resolved = resolve(path)
                }
            }
            wasmBuffer = readFileSync(resolved)
        }

        const wasmImports = {
            env: {
                cortex_emu_custom_v1: (handle, operation, address, width, value) => {
                    const profile = this._runtimeProfiles.get(handle)
                    if (profile) return profile(operation, address >>> 0, width, value >>> 0)
                    const model = this._customDevices.get(handle)
                    if (operation === 0) return model?.read(address >>> 0, width) ?? 0
                    if (operation === 1) model?.write(address >>> 0, width, value >>> 0)
                    if (operation === 2) model?.reset?.()
                    if (operation === 3) model?.tick?.(value >>> 0)
                    return 0
                },
                // Optional: override for debug output from firmware UART
                stdout: (/** @type {number} */ charCode) => {
                    if (this.onStdout) this.onStdout(String.fromCharCode(charCode))
                },
            },
        }

        const module   = await WebAssembly.compile(wasmBuffer)
        const instance = await WebAssembly.instantiate(module, wasmImports)
        this._wasm = instance
        this._ex   = instance.exports

        // Reset the bump allocator so any previous allocations are freed
        this._ex.initialize()

        const required = ['cortex_emu_create', 'cortex_emu_destroy', 'cortex_emu_configure',
                          'cortex_emu_reset', 'cortex_emu_step', 'cortex_emu_run',
                          'cortex_emu_get_reg', 'cortex_emu_set_reg',
                          'cortex_emu_get_fault_count', 'cortex_emu_get_gpio_output']
        for (const fn of required) {
            if (!this._ex[fn]) throw new Error(`WASM export missing: ${fn}`)
        }

        return this
    }

    /** Alias for initialize(). */
    init   = (...args) => this.initialize(...args)
    /** Alias for initialize(). */
    create_module = (...args) => this.initialize(...args)

    /** Optional callback for UART stdout characters: (char: string) => void */
    onStdout = null

    // ── Direct WASM memory access ──────────────────────────────────────────

    /**
     * Return the WASM linear memory as a Uint8Array.
     * Re-acquired on every call because WASM memory can grow.
     * @returns {Uint8Array}
     */
    get memory() {
        return new Uint8Array(this._ex.memory.buffer)
    }

    /**
     * Return a DataView over the WASM linear memory.
     * @returns {DataView}
     */
    get view() {
        return new DataView(this._ex.memory.buffer)
    }

    // ── Lifecycle ──────────────────────────────────────────────────────────

    /**
     * Allocate a new emulator instance.
     * @returns {EmuHandle}  Integer pointer into WASM linear memory.
     */
    create() {
        return this._ex.cortex_emu_create()
    }

    /**
     * Free an emulator instance.
     * (With the bump allocator this is a no-op, but still good practice.)
     * @param {EmuHandle} handle
     */
    destroy(handle) {
        this._customDevices.delete(handle)
        this._runtimeProfiles.delete(handle)
        this._ex.cortex_emu_destroy(handle)
    }

    // ── Configuration ──────────────────────────────────────────────────────

    /**
     * Configure the emulator for a specific device.
     * @param {EmuHandle} handle
     * @param {number} core       CORE_M0 / CORE_M0PLUS / CORE_M3 / CORE_M4
     * @param {number} flashBase  Flash start address  (e.g. 0x08000000)
     * @param {number} flashSize  Flash size in bytes
     * @param {number} sramBase   SRAM start address   (e.g. 0x20000000)
     * @param {number} sramSize   SRAM size in bytes
     * @param {number} clockHz    System clock in Hz   (0 = default 48 MHz)
     */
    configure(handle, core, flashBase, flashSize, sramBase, sramSize, clockHz) {
        this._runtimeProfiles.delete(handle)
        this._ex.cortex_emu_configure(handle, core, flashBase, flashSize,
                                       sramBase, sramSize, clockHz)
    }

    configureMemory(handle, core, flashBase, flashSize, sramBase, sramSize, clockHz) {
        const status = this._ex.cortex_emu_configure_memory(handle, core, flashBase, flashSize, sramBase, sramSize, clockHz)
        if (status === 0) {
            this._customDevices.delete(handle)
            this._runtimeProfiles.delete(handle)
        }
        return status
    }

    configureIrqCount(handle, count) {
        if (!Number.isInteger(count) || count < 1 || count > 64) return -1
        return this._ex.cortex_emu_configure_irq_count(handle, count)
    }

    configureFpu(handle, enabled) {
        if (typeof enabled !== 'boolean') return -1
        return this._ex.cortex_emu_configure_fpu(handle, enabled ? 1 : 0)
    }

    configureUnimplementedStop(handle, enabled) {
        if (typeof enabled !== 'boolean') return -1
        return this._ex.cortex_emu_configure_unimplemented_stop(handle, enabled ? 1 : 0)
    }

    getExecutionStop(handle) { return this._ex.cortex_emu_get_execution_stop(handle) >>> 0 }
    getExecutionStopAddress(handle) { return this._ex.cortex_emu_get_execution_stop_address(handle) >>> 0 }

    setDevice(handle, device) {
        if (device === CortexEmu.DEVICE_CUSTOM && !this._customDevices.has(handle)) return -1
        const status = this._ex.cortex_emu_set_device(handle, device)
        if (status === 0) this._runtimeProfiles.delete(handle)
        if (status === 0 && device !== CortexEmu.DEVICE_CUSTOM) this._customDevices.delete(handle)
        return status
    }

    setCustomDevice(handle, model) {
        if (model?.version !== CortexEmu.CUSTOM_ABI_VERSION ||
            typeof model.read !== 'function' || typeof model.write !== 'function' ||
            (model.reset !== undefined && typeof model.reset !== 'function') ||
            (model.tick !== undefined && typeof model.tick !== 'function')) {
            return -1
        }
        const status = this._ex.cortex_emu_set_device(handle, CortexEmu.DEVICE_CUSTOM)
        if (status === 0) {
            this._runtimeProfiles.delete(handle)
            this._customDevices.set(handle, model)
        }
        return status
    }

    loadDeviceProfile(handle) {
        const status = this._ex.cortex_emu_load_device_profile(handle)
        if (status === 0) this._runtimeProfiles.delete(handle)
        return status
    }

    loadRuntimeProfile(handle, family, device = { version: 1, instances: [] }) {
        if (![family, device].every(layer => layer?.version === CortexEmu.PROFILE_VERSION && Array.isArray(layer.instances))) return -1
        const operations = ['read', 'write', 'reset', 'tick', 'irq']
        const instances = new Map()
        const tables = []
        for (const layer of [family, device]) {
            const table = []
            const seen = new Set()
            for (const item of layer.instances) {
                const { base, size, disabled, replace, createState, bindings = {} } = item
                if (!Number.isInteger(base) || base < 0x40000000 || base >= 0x60000000 ||
                    !Number.isInteger(size) || size <= 0 || size > 0x60000000 - base || seen.has(base) ||
                    (createState !== undefined && typeof createState !== 'function') ||
                    Object.keys(bindings).some(op => !operations.includes(op))) return -1
                seen.add(base)
                const inherited = instances.get(base)
                if (inherited && inherited.size !== size) return -1
                const overrides = disabled || replace ? Object.fromEntries(operations.map(op => [op, null])) : {}
                if (!disabled) Object.assign(overrides, bindings)
                const handlers = operations.map(op => {
                    if (!Object.hasOwn(overrides, op)) return -1
                    const binding = overrides[op]
                    if (binding === null) return 0
                    if (op === 'irq') return Number.isInteger(binding) && binding >= 0 && binding < 64 ? binding + 1 : -2
                    if (typeof binding === 'function') return 2
                    if (binding === 'legacy' && (op === 'read' || op === 'write')) return 1
                    return binding === 'f103-adc1' ? 3 : -2
                })
                if (handlers.includes(-2)) return -1
                table.push({ base, size, handlers })
                instances.set(base, { base, size, bindings: { ...inherited?.bindings, ...overrides },
                    createState: createState ?? (replace || disabled ? undefined : inherited?.createState) })
            }
            tables.push(table)
        }
        const total = tables[0].length + tables[1].length
        const scratch = this._ex.cortex_emu_image_scratch(24 + 16 * total)
        if (!scratch) return -1
        const view = new DataView(this._ex.memory.buffer)
        let entry = scratch + 24
        for (const [index, table] of tables.entries()) {
            const header = scratch + 12 * index
            view.setUint32(header, CortexEmu.PROFILE_VERSION, true)
            view.setUint32(header + 4, table.length, true)
            view.setUint32(header + 8, entry, true)
            for (const { base, size, handlers } of table) {
                view.setUint32(entry, base, true)
                view.setUint32(entry + 4, size, true)
                handlers.forEach((handler, op) => view.setInt8(entry + 8 + op, handler))
                entry += 16
            }
        }
        const active = [...instances.values()].map(item => ({ ...item, state: item.createState?.() ?? {} }))
        const status = this._ex.cortex_emu_load_profile(handle, scratch, scratch + 12)
        if (status !== 0) return status
        this._runtimeProfiles.set(handle, (operation, address, width, value) => {
            const item = active.find(({ base, size }) => address >= base && address - base < size)
            const handler = item?.bindings[operations[operation]]
            if (typeof handler !== 'function') return 0
            return handler(item.state, address - item.base, width, value, () => this.raiseProfileIrq(handle, item.base)) ?? 0
        })
        return 0
    }

    profileBinding(handle, address, width, operation) {
        return this._ex.cortex_emu_profile_binding(handle, address, width, operation)
    }

    raiseProfileIrq(handle, base) {
        return this._ex.cortex_emu_profile_raise_irq(handle, base)
    }

    getDevice(handle) {
        return this._ex.cortex_emu_get_device(handle)
    }

    getUnhandledPeripheral(handle) {
        return this._ex.cortex_emu_get_unhandled_peripheral(handle) >>> 0
    }

    /**
     * Load a 32-bit word into flash at the given byte offset.
     * @param {EmuHandle} handle
     * @param {number}    offset  Byte offset from the start of flash
     * @param {number}    word    32-bit value (little-endian)
     */
    loadFlash(handle, offset, word) {
        this._ex.cortex_emu_load_flash(handle, offset, word)
    }

    _stageFlashImage(bytes) {
        if (!(bytes instanceof Uint8Array) || bytes.byteLength > 0xffffffff) return 0
        const pointer = this._ex.cortex_emu_image_scratch(bytes.byteLength)
        if (pointer) new Uint8Array(this._ex.memory.buffer, pointer, bytes.byteLength).set(bytes)
        return pointer
    }

    loadElfFlash(handle, bytes) {
        const pointer = this._stageFlashImage(bytes)
        return pointer ? this._ex.cortex_emu_load_elf_flash(handle, pointer, bytes.byteLength) : -1
    }

    loadUf2Flash(handle, bytes, familyId) {
        if (!Number.isInteger(familyId) || familyId < 0 || familyId > 0xffffffff) return -1
        const pointer = this._stageFlashImage(bytes)
        return pointer ? this._ex.cortex_emu_load_uf2_flash(handle, pointer, bytes.byteLength, familyId) : -1
    }

    /**
     * Load firmware from a Uint8Array or Buffer into flash.
     * @param {EmuHandle}          handle
     * @param {Uint8Array|Buffer}  bytes  Raw firmware bytes
     */
    loadFirmware(handle, bytes) {
        const view = new DataView(bytes.buffer, bytes.byteOffset, bytes.byteLength)
        const words = Math.floor(bytes.length / 4)
        for (let i = 0; i < words; i++) {
            this._ex.cortex_emu_load_flash(handle, i * 4, view.getUint32(i * 4, true))
        }
        // Handle remaining bytes (partial last word)
        const rem = bytes.length % 4
        if (rem > 0) {
            let last = 0
            for (let i = 0; i < rem; i++) last |= bytes[words * 4 + i] << (i * 8)
            this._ex.cortex_emu_load_flash(handle, words * 4, last >>> 0)
        }
    }

    // ── Execution ──────────────────────────────────────────────────────────

    /**
     * Reset the CPU (reads SP / PC from the vector table).
     * @param {EmuHandle} handle
     */
    reset(handle) {
        this._ex.cortex_emu_reset(handle)
    }

    /**
     * Execute one instruction.
     * @param {EmuHandle} handle
     * @returns {number} Cycle count for this instruction (0 if halted/lockup).
     */
    step(handle) {
        return this._ex.cortex_emu_step(handle)
    }

    /**
     * Execute up to maxCycles.
     * @param {EmuHandle} handle
     * @param {number}    maxCycles
     * @returns {number} Actual cycles executed.
     */
    run(handle, maxCycles) {
        return this._ex.cortex_emu_run(handle, maxCycles)
    }

    // ── Registers ─────────────────────────────────────────────────────────

    /**
     * Read a CPU register.
     * @param {EmuHandle} handle
     * @param {number}    index  0-15 = R0-R15, 16+ = special (REG_XPSR, ...)
     * @returns {number}
     */
    getReg(handle, index) {
        return this._ex.cortex_emu_get_reg(handle, index) >>> 0
    }

    /**
     * Write a CPU register.
     * @param {EmuHandle} handle
     * @param {number}    index
     * @param {number}    value
     */
    setReg(handle, index, value) {
        this._ex.cortex_emu_set_reg(handle, index, value)
    }

    // ── Memory access (goes through peripheral bus) ────────────────────────

    read8(handle, addr)              { return this._ex.cortex_emu_read8 (handle, addr) >>> 0 }
    read16(handle, addr)             { return this._ex.cortex_emu_read16(handle, addr) >>> 0 }
    read32(handle, addr)             { return this._ex.cortex_emu_read32(handle, addr) >>> 0 }
    write8(handle, addr, val)        { this._ex.cortex_emu_write8 (handle, addr, val) }
    write16(handle, addr, val)       { this._ex.cortex_emu_write16(handle, addr, val) }
    write32(handle, addr, val)       { this._ex.cortex_emu_write32(handle, addr, val) }

    // ── GPIO ──────────────────────────────────────────────────────────────

    /**
     * Drive GPIO input pins.
     * @param {EmuHandle} handle
     * @param {number}    port   0=GPIOA, 1=GPIOB, ...
     * @param {number}    value  Bitmask of driven pins
     */
    setGpioInput(handle, port, value)  { this._ex.cortex_emu_set_gpio_input(handle, port, value) }

    /**
     * Read GPIO input state.
     * @param {EmuHandle} handle
     * @param {number}    port
     * @returns {number}
     */
    getGpioInput(handle, port)  { return this._ex.cortex_emu_get_gpio_input (handle, port) >>> 0 }

    /**
     * Read GPIO output state (firmware-driven pins).
     * @param {EmuHandle} handle
     * @param {number}    port
     * @returns {number}
     */
    getGpioOutput(handle, port) { return this._ex.cortex_emu_get_gpio_output(handle, port) >>> 0 }

    /** Read GPIO MODER register (M0/F0 layout). */
    getGpioMode(handle, port)   { return this._ex.cortex_emu_get_gpio_mode  (handle, port) >>> 0 }

    // ── ADC ───────────────────────────────────────────────────────────────

    /**
     * Set the ADC conversion result for all channels.
     * @param {EmuHandle} handle
     * @param {number}    value  12-bit result (0-4095)
     */
    setAdcValue(handle, value)              { this._ex.cortex_emu_set_adc_value(handle, value) }

    /**
     * Set the ADC conversion result for a specific channel.
     * @param {EmuHandle} handle
     * @param {number}    channel  0-15
     * @param {number}    value    12-bit result (0-4095)
     */
    setAdcChannelValue(handle, channel, value) {
        this._ex.cortex_emu_set_adc_channel_value(handle, channel, value)
    }

    // ── UART ──────────────────────────────────────────────────────────────

    /**
     * Inject a byte into the UART receive buffer.
     * @param {EmuHandle} handle
     * @param {number}    uartIdx  0=UART1, 1=UART2
     * @param {number}    data     Byte value
     */
    uartReceive(handle, uartIdx, data)  { this._ex.cortex_emu_uart_receive(handle, uartIdx, data) }

    /**
     * Inject receiver error flags (PE|FE|NE|ORE|RTOF) into UART status.
     * @param {EmuHandle} handle
     * @param {number}    uartIdx
     * @param {number}    isrErrorMask
     */
    uartInjectError(handle, uartIdx, isrErrorMask) {
        this._ex.cortex_emu_uart_inject_error(handle, uartIdx, isrErrorMask)
    }

    /**
     * Read the next transmitted byte from the UART TX buffer.
     * @param {EmuHandle} handle
     * @param {number}    uartIdx
     * @returns {number}  Byte value, or -1 if the TX buffer is empty.
     */
    uartReadTx(handle, uartIdx)         { return this._ex.cortex_emu_uart_read_tx(handle, uartIdx) }

    /**
     * Count of bytes pending in the UART TX buffer.
     * @param {EmuHandle} handle
     * @param {number}    uartIdx
     * @returns {number}
     */
    uartTxPending(handle, uartIdx)      { return this._ex.cortex_emu_uart_tx_pending(handle, uartIdx) }

    /**
     * Count of in-flight UART TX bytes aborted by reset.
     * @param {EmuHandle} handle
     * @param {number}    uartIdx
     * @returns {number}
     */
    uartTxAbortedOnReset(handle, uartIdx) {
        return this._ex.cortex_emu_uart_tx_aborted_on_reset(handle, uartIdx) >>> 0
    }

    // ── SPI / I2C ─────────────────────────────────────────────────────────

    setSpiRx(handle, data)              { this._ex.cortex_emu_set_spi_rx   (handle, data) }
    getSpiTx(handle)                    { return this._ex.cortex_emu_get_spi_tx   (handle) >>> 0 }
    i2cReceive(handle, data)            { this._ex.cortex_emu_i2c_receive  (handle, data) }
    getI2cTx(handle)                    { return this._ex.cortex_emu_get_i2c_tx   (handle) >>> 0 }

    // ── Interrupts & external events ──────────────────────────────────────

    /**
     * Set an IRQ pending in the NVIC.
     * @param {EmuHandle} handle
     * @param {number}    irqNum  IRQ number (0-based, i.e. exception number minus 16)
     */
    triggerIrq(handle, irqNum)          { this._ex.cortex_emu_trigger_irq(handle, irqNum) }

    /**
     * Trigger an EXTI line.
     * @param {EmuHandle} handle
     * @param {number}    line    EXTI line number (0-15)
     * @param {number}    rising  1 = rising edge, 0 = falling edge
     */
    triggerExti(handle, line, rising)   { this._ex.cortex_emu_trigger_exti(handle, line, rising) }

    // ── Timer injection ───────────────────────────────────────────────────

    /**
     * Inject a TIM3 input capture event (for sensorless hall emulation).
     * @param {EmuHandle} handle
     * @param {number}    period      Period count
     * @param {number}    pulseWidth  Pulse-width count
     */
    injectTim3Capture(handle, period, pulseWidth) {
        this._ex.cortex_emu_inject_tim3_capture(handle, period, pulseWidth)
    }

    // ── DMA ───────────────────────────────────────────────────────────────

    /** Execute one DMA transfer tick. */
    dmaStep(handle) { this._ex.cortex_emu_dma_step(handle) }

    // ── Debugger: breakpoints & watchpoints ───────────────────────────────

    /**
     * Add a code breakpoint at the given address.
     * @param {EmuHandle} handle
     * @param {number}    addr
     * @returns {number}  0 on success, -1 if the breakpoint table is full.
     */
    addBreakpoint(handle, addr)    { return this._ex.cortex_emu_add_breakpoint   (handle, addr) }
    removeBreakpoint(handle, addr) { return this._ex.cortex_emu_remove_breakpoint(handle, addr) }
    clearBreakpoints(handle)       { this._ex.cortex_emu_clear_breakpoints(handle) }
    setWatchpoint(handle, addr)    { this._ex.cortex_emu_set_watchpoint(handle, addr) }
    clearWatchpoint(handle)        { this._ex.cortex_emu_clear_watchpoint(handle) }

    // ── Status queries ────────────────────────────────────────────────────

    isHalted(handle)         { return !!this._ex.cortex_emu_is_halted        (handle) }
    isSleeping(handle)       { return !!this._ex.cortex_emu_is_sleeping      (handle) }
    isLockup(handle)         { return !!this._ex.cortex_emu_is_lockup        (handle) }
    isBreakpointHit(handle)  { return !!this._ex.cortex_emu_is_breakpoint_hit(handle) }
    isWatchTriggered(handle) { return !!this._ex.cortex_emu_is_watch_triggered(handle) }
    getLastPc(handle)        { return this._ex.cortex_emu_get_last_pc        (handle) >>> 0 }

    /**
     * Total number of CPU cycles executed.
     * @param {EmuHandle} handle
     * @returns {bigint}  64-bit unsigned count (returned as BigInt by WASM i64).
     */
    getTotalCycles(handle)   { return this._ex.cortex_emu_get_total_cycles   (handle) }

    getActiveException(handle) { return this._ex.cortex_emu_get_active_exception(handle) }

    setHalted(handle, halted) { this._ex.cortex_emu_set_halted(handle, halted ? 1 : 0) }

    // ── Diagnostics ───────────────────────────────────────────────────────

    getFaultCount(handle)          { return this._ex.cortex_emu_get_fault_count         (handle) }
    getFaultCode(handle)           { return this._ex.cortex_emu_get_fault_code          (handle) }
    getResetCount(handle)          { return this._ex.cortex_emu_get_reset_count         (handle) }
    getSystickFireCount(handle)    { return this._ex.cortex_emu_get_systick_fire_count  (handle) }
    getExceptionEntryCount(handle) { return this._ex.cortex_emu_get_exception_entry_count(handle) }
    getExceptionExitCount(handle)  { return this._ex.cortex_emu_get_exception_exit_count (handle) }

    // ── PC / register trace ───────────────────────────────────────────────

    /**
     * Get a PC trace entry (circular buffer, 0 = oldest).
     * @param {EmuHandle} handle
     * @param {number}    index
     * @returns {number}
     */
    getPcTrace(handle, index)          { return this._ex.cortex_emu_get_pc_trace  (handle, index) >>> 0 }
    getRegTrace(handle, entry, regIdx) { return this._ex.cortex_emu_get_reg_trace (handle, entry, regIdx) >>> 0 }
    setRegTraceEnabled(handle, enabled) { this._ex.cortex_emu_set_reg_trace_enabled(handle, enabled ? 1 : 0) }
    setWcetEnabled(handle, enabled)    { this._ex.cortex_emu_set_wcet_enabled(handle, enabled ? 1 : 0) }
    wcetReset(handle)                  { this._ex.cortex_emu_wcet_reset(handle) }
    wcetRoutineCount(handle)           { return this._ex.cortex_emu_wcet_routine_count(handle) >>> 0 }
    wcetRoutineGet(handle, idx, field) { return this._ex.cortex_emu_wcet_routine_get(handle, idx, field) >>> 0 }
    wcetLoopCount(handle)              { return this._ex.cortex_emu_wcet_loop_count(handle) >>> 0 }
    wcetLoopGet(handle, idx, field)    { return this._ex.cortex_emu_wcet_loop_get(handle, idx, field) >>> 0 }
    wcetEdgeCount(handle)              { return this._ex.cortex_emu_wcet_edge_count(handle) >>> 0 }
    wcetEdgeGet(handle, idx, field)    { return this._ex.cortex_emu_wcet_edge_get(handle, idx, field) >>> 0 }
    wcetIsrCalleeCount(handle)         { return this._ex.cortex_emu_wcet_isr_callee_count(handle) >>> 0 }
    wcetIsrCalleeGet(handle, idx, f)   { return this._ex.cortex_emu_wcet_isr_callee_get(handle, idx, f) >>> 0 }

    // ── Shadow stack ──────────────────────────────────────────────────────

    getShadowStackSize(handle)         { return this._ex.cortex_emu_get_shadow_stack_size(handle) }
    getShadowStackPc(handle, index)    { return this._ex.cortex_emu_get_shadow_stack_pc  (handle, index) >>> 0 }
    getShadowStackSp(handle, index)    { return this._ex.cortex_emu_get_shadow_stack_sp  (handle, index) >>> 0 }

    // ── GPIO write trace ──────────────────────────────────────────────────

    gpioTraceStart(handle)              { this._ex.cortex_emu_gpio_trace_start(handle) }
    gpioTraceStop(handle)               { this._ex.cortex_emu_gpio_trace_stop (handle) }
    gpioTraceCount(handle)              { return this._ex.cortex_emu_gpio_trace_count(handle) }

    /**
     * Get a GPIO trace record field.
     * @param {EmuHandle} handle
     * @param {number}    index  Record index
     * @param {number}    field  0=cycle_lo, 1=cycle_hi, 2=port, 3=reg, 4=val
     * @returns {number}
     */
    gpioTraceGet(handle, index, field)  { return this._ex.cortex_emu_gpio_trace_get(handle, index, field) >>> 0 }

    // ── TIM1 effective output control ─────────────────────────────────────

    getTim1EffCcmr1(handle) { return this._ex.cortex_emu_get_tim1_eff_ccmr1(handle) >>> 0 }
    getTim1EffCcmr2(handle) { return this._ex.cortex_emu_get_tim1_eff_ccmr2(handle) >>> 0 }
    getTim1EffCcer(handle)  { return this._ex.cortex_emu_get_tim1_eff_ccer (handle) >>> 0 }

    // ── Raw memory buffer access ──────────────────────────────────────────

    /**
     * Return a Uint8Array view into the emulator's flat memory buffer.
     * Useful for direct inspection / manipulation.
     * @param {EmuHandle} handle
     * @returns {Uint8Array}
     */
    getMemoryView(handle) {
        const ptr  = this._ex.cortex_emu_get_mem_ptr  (handle) >>> 0
        const size = this._ex.cortex_emu_get_mem_size ()       >>> 0
        return new Uint8Array(this._ex.memory.buffer, ptr, size)
    }

    /**
     * Byte offset of the flash region inside the flat memory buffer.
     * @returns {number}
     */
    getFlashOffset() { return this._ex.cortex_emu_get_flash_offset() >>> 0 }

    /**
     * Byte offset of the SRAM region inside the flat memory buffer.
     * @returns {number}
     */
    getSramOffset()  { return this._ex.cortex_emu_get_sram_offset()  >>> 0 }
}

// ── Module exports ─────────────────────────────────────────────────────────
// Works in ESM (import), CJS (require), and browser (<script type=module>)

if (typeof module !== 'undefined' && module.exports) {
    module.exports = CortexEmu
} else {
    // @ts-ignore
    if (typeof globalThis !== 'undefined') globalThis.CortexEmu = CortexEmu
}

export default CortexEmu
