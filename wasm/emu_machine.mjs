// @ts-check
"use strict";

/** Architecture-neutral machine facade over an initialized CortexEmu WASM instance. */
export class EmuMachine {
    /** @param {Record<string, Function>} exports @param {number} timeHz @param {number} [existingHandle] */
    constructor(exports, timeHz, existingHandle = 0) {
        this.exports = exports;
        this.handle = existingHandle || exports.emu_machine_create(timeHz);
        if (!this.handle) throw Error("Machine allocation failed");
        this.scratch = exports.emu_machine_scratch_create();
        if (!this.scratch) { this.destroy(); throw Error("Scratch allocation failed"); }
    }
    /** @param {Record<string, Function>} exports @param {number} [flashSize] @param {number} [entry0] @param {number} [entry1] */
    static createRp2350Rv(exports, flashSize = 4 * 1024 * 1024, entry0 = 0x10000000, entry1 = 0) {
        const handle = exports.emu_rp2350_rv_create(flashSize, entry0, entry1);
        if (!handle) throw Error("RP2350-RV machine allocation failed");
        return new EmuMachine(exports, 150000000, handle);
    }
    /** @param {Record<string, Function>} exports @param {number} [packageVariant] @param {number} [bootMode] */
    static createCh32v003(exports, packageVariant = 0, bootMode = 0) {
        const handle = exports.emu_ch32v003_create(packageVariant, bootMode);
        if (!handle) throw Error("CH32V003 machine allocation failed");
        return new EmuMachine(exports, 48000000, handle);
    }
    /** @param {Record<string, Function>} exports @param {Uint8Array} image @param {number} [clockHz] */
    static createN76e003(exports, image, clockHz = 16000000) {
        if (!(image instanceof Uint8Array) || image.length < 1 || image.length > 18 * 1024) {
            throw new RangeError("Expected an N76E003 APROM binary image of up to 18 KiB");
        }
        if (!Number.isInteger(clockHz) || clockHz < 1 || clockHz > 0xffffffff) throw new RangeError("Invalid N76E003 clock");
        const handle = exports.emu_n76e003_create(0, 0, clockHz);
        if (!handle) throw Error("N76E003 machine allocation failed");
        try {
            const pointer = exports.cortex_emu_image_scratch(image.length);
            if (!pointer) throw Error("Image staging allocation failed");
            new Uint8Array(exports.memory.buffer, pointer, image.length).set(image);
            if (exports.emu_n76e003_load_aprom(handle, pointer, image.length)) throw Error("N76E003 APROM load failed");
        } catch (error) {
            exports.emu_machine_destroy(handle);
            throw error;
        }
        return new EmuMachine(exports, clockHz, handle);
    }

    /** @param {number} port */
    n76e003Gpio(port) {
        const result = this.exports.emu_n76e003_get_gpio(this.handle, port, this.scratch, this.scratch + 1);
        if (result) throw Error("N76E003 GPIO read failed: " + result);
        const view = this.view();
        return { levels: view.getUint8(this.scratch), strongOutput: view.getUint8(this.scratch + 1) };
    }
    /** @param {number} port @param {number} mask @param {number} levels */
    setN76e003GpioInput(port, mask, levels) {
        if (![port, mask, levels].every(Number.isInteger) || port < 0 || port > 3 ||
            mask < 0 || mask > 255 || levels < 0 || levels > 255) throw new RangeError("Invalid N76E003 GPIO input");
        const result = this.exports.emu_n76e003_set_gpio_input(this.handle, port, mask, levels);
        if (result) throw Error("N76E003 GPIO input failed: " + result);
    }
    /** @param {number} channel @param {number|null} millivolts Null uses the digital pad level. */
    setN76e003AnalogInput(channel, millivolts) {
        if (!Number.isInteger(channel) || channel < 0 || channel > 7 ||
            (millivolts !== null && (!Number.isInteger(millivolts) || millivolts < 0 || millivolts >= 65535))) {
            throw new RangeError("Invalid N76E003 analog input");
        }
        const result = this.exports.emu_n76e003_set_analog_input(this.handle, channel, millivolts ?? 65535);
        if (result) throw Error("N76E003 analog input failed: " + result);
    }
    /** @param {number} millivolts */
    setN76e003Supply(millivolts) {
        if (!Number.isInteger(millivolts) || millivolts < 1 || millivolts > 5500) throw new RangeError("Invalid N76E003 supply");
        const result = this.exports.emu_n76e003_set_supply(this.handle, millivolts);
        if (result) throw Error("N76E003 supply update failed: " + result);
    }
    /** @param {Record<string, Function>} exports @param {number} [flashSize] */
    static createEsp32c3(exports, flashSize = 4 * 1024 * 1024) {
        const handle = exports.emu_esp32c3_create(flashSize);
        if (!handle) throw Error("ESP32-C3 machine allocation failed");
        return new EmuMachine(exports, 160000000, handle);
    }
    /** @param {Record<string, Function>} exports @param {number} [sramCfg] @param {number} [bootMode] */
    static createCh32v307(exports, sramCfg = 0, bootMode = 0) {
        const handle = exports.emu_ch32v307_create(sramCfg, bootMode);
        if (!handle) throw Error("CH32V307 machine allocation failed");
        return new EmuMachine(exports, 144000000, handle);
    }
    /** @param {Record<string, Function>} exports @param {number} [bootMode] */
    static createCh32v208(exports, bootMode = 0) {
        const handle = exports.emu_ch32v208_create(bootMode);
        if (!handle) throw Error("CH32V208 machine allocation failed");
        return new EmuMachine(exports, 144000000, handle);
    }
    /** @param {Record<string, Function>} exports @param {number} [flashSize] @param {number} [cpuHz] */
    static createEsp8266(exports, flashSize = 1024 * 1024, cpuHz = 80000000) {
        const handle = exports.emu_esp8266_create(flashSize, cpuHz);
        if (!handle) throw Error("ESP8266 machine allocation failed");
        return new EmuMachine(exports, cpuHz, handle);
    }
    /** @param {Record<string, Function>} exports @param {number} [cores] @param {number} [flashSize] @param {number} [psramSize] @param {number} [cpuHz] */
    static createEsp32(exports, cores = 2, flashSize = 4 * 1024 * 1024, psramSize = 0, cpuHz = 240000000) {
        const handle = exports.emu_esp32_create(cores, flashSize, psramSize, cpuHz);
        if (!handle) throw Error("ESP32 machine allocation failed");
        return new EmuMachine(exports, cpuHz, handle);
    }
    destroy() {
        if (this.scratch) this.exports.emu_machine_scratch_destroy(this.scratch);
        this.scratch = 0;
        if (this.handle) this.exports.emu_machine_destroy(this.handle);
        this.handle = 0;
    }
    /** @param {number} base @param {number} size @param {boolean} writable */
    mapRam(base, size, writable = true) {
        return this.exports.emu_machine_map_ram(this.handle, BigInt(base), size, Number(writable));
    }
    /** @param {number} hz @param {number} entry */
    addArmv5(hz, entry) {
        return this.exports.emu_machine_add_armv5(this.handle, hz, entry);
    }
    /** @param {Record<string, Function>} exports @param {number} hz @param {number} entry */
    static createBl2028n(exports, hz, entry) {
        const handle = exports.emu_bl2028n_create(hz, entry);
        if (!handle) throw Error("BL2028N machine allocation failed");
        return new EmuMachine(exports, hz, handle);
    }
    /** @param {Uint8Array} image */
    loadBl2028nFlash(image) {
        if (!(image instanceof Uint8Array) || image.length !== 0x400000)
            throw new RangeError("Expected a 4 MiB BL2028N physical flash dump");
        const ptr = this.exports.cortex_emu_image_scratch(image.length);
        if (!ptr) throw Error("Image staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, image.length).set(image);
        if (this.exports.emu_bl2028n_load_flash(this.handle, ptr, image.length))
            throw Error("BL2028N flash load failed");
    }
    copyBl2028nFlash() {
        const size = 0x400000;
        const ptr = this.exports.cortex_emu_image_scratch(size);
        if (!ptr || this.exports.emu_bl2028n_copy_flash(this.handle, ptr, size))
            throw Error("BL2028N flash snapshot failed");
        return new Uint8Array(this.exports.memory.buffer, ptr, size).slice();
    }
    /** @param {number} uart @param {number} address @param {Uint8Array|null} sample Wire payload or null to detach. */
    setBl0942(uart, address, sample) {
        if (![0, 1].includes(uart) || ![0, 1, 2, 3].includes(address) ||
            (sample !== null && (!(sample instanceof Uint8Array) || sample.length !== 21)))
            throw new RangeError("Invalid BL0942 UART, address or payload");
        const ptr = sample ? this.exports.cortex_emu_image_scratch(21) : 0;
        if (sample) {
            if (!ptr) throw Error("Meter staging allocation failed");
            new Uint8Array(this.exports.memory.buffer, ptr, 21).set(sample);
        }
        if (this.exports.emu_bl2028n_bl0942(this.handle, uart, address, ptr))
            throw Error("BL0942 attachment failed");
    }
    /** @param {number} channel @param {number} sample Use -1 to detach. */
    setBl2028nAdcInput(channel, sample) {
        if (!Number.isInteger(channel) || channel < 0 || channel > 15 ||
            !Number.isInteger(sample) || sample < -1 || sample > 65535)
            throw new RangeError("Invalid SARADC channel or sample");
        if (this.exports.emu_bl2028n_adc_input(this.handle, channel, sample))
            throw Error("SARADC input failed");
    }
    /** @param {number} word Returns false when the previous sample is still pending. */
    supplyBl2028nRandom(word) {
        if (!Number.isInteger(word) || word < 0 || word > 0xffffffff) throw new RangeError("Expected uint32");
        const result = this.exports.emu_bl2028n_supply_random(this.handle, word);
        if (result === -5) return false;
        if (result) throw Error("BL2028N random input failed");
        return true;
    }
    /** @param {"default"|"first-pass"|"warm"} scenario */
    setBl2028nTiming(scenario) {
        const mode = ["default", "first-pass", "warm"].indexOf(scenario);
        if (mode < 0 || this.exports.emu_bl2028n_timing(this.handle, mode) !== 0)
            throw new RangeError("Invalid BL2028N timing scenario or clock");
    }
    /** @param {"nominal"|"cuco-z6-n"} profile Select before execution or timer access. */
    setBl2028nTimerProfile(profile) {
        const mode = ["nominal", "cuco-z6-n"].indexOf(profile);
        if (mode < 0 || this.exports.emu_bl2028n_timer_profile(this.handle, mode) !== 0)
            throw new RangeError("Invalid BL2028N timer profile or machine already running");
    }
    /** @returns {number} Bitmask of BL2028N timer banks accessed since reset. */
    bl2028nTimerAccesses() {
        return this.exports.emu_bl2028n_timer_accesses(this.handle) >>> 0;
    }
    /** @param {number} levels Bitmask of bonded BL2028N GPIO input levels. */
    setBl2028nInputs(levels) {
        if (!Number.isInteger(levels) || levels < 0 || levels > 0xffffffff)
            throw new RangeError("Expected uint32 GPIO input bitmask");
        if (this.exports.emu_bl2028n_inputs(this.handle, levels >>> 0))
            throw new RangeError("Invalid BL2028N GPIO input bitmask");
    }
    /** @returns {number} Bitmask of bonded BL2028N GPIO pads actively driven high. */
    bl2028nOutputs() {
        return this.exports.emu_bl2028n_outputs(this.handle) >>> 0;
    }
    /** @returns {number} Count of watchdog-triggered resets since the last explicit machine reset. */
    bl2028nWatchdogResets() {
        return this.exports.emu_bl2028n_watchdog_resets(this.handle) >>> 0;
    }
    /** @param {number} uart 0 for UART1, 1 for UART2. @returns {number} (txCount << 8) | lastByte. */
    bl2028nTx(uart) {
        if (![0, 1].includes(uart)) throw new RangeError("Expected UART 0 or 1");
        return this.exports.emu_bl2028n_tx(this.handle, uart) >>> 0;
    }
    /** @param {number} model @param {number} hz @param {number} codeBase @param {number} codeSize
     * @param {number} dataBase @param {number} dataSize @param {number} entry */
    addCortexM(model, hz, codeBase, codeSize, dataBase, dataSize, entry) {
        return this.exports.emu_machine_add_cortex_m(this.handle, model, hz, codeBase, codeSize, dataBase, dataSize, entry);
    }
    /** @param {number} model @param {number} features @param {number} hz @param {number} codeBase @param {number} codeSize
     * @param {number} dataBase @param {number} dataSize @param {number} entry */
    addRiscv(model, features, hz, codeBase, codeSize, dataBase, dataSize, entry) {
        return this.exports.emu_machine_add_riscv(this.handle, model, features, hz, codeBase, codeSize, dataBase, dataSize, entry);
    }
    /** @param {number} model @param {number} features @param {number} hz @param {number} codeBase @param {number} codeSize
     * @param {number} dataBase @param {number} dataSize @param {number} entry */
    addXtensa(model, features, hz, codeBase, codeSize, dataBase, dataSize, entry) {
        return this.exports.emu_machine_add_xtensa(this.handle, model, features, hz, codeBase, codeSize, dataBase, dataSize, entry);
    }
    view() { return new DataView(this.exports.memory.buffer); }
    /** @param {number} core @param {number} address @param {number} width @param {bigint} value */
    write(core, address, width, value) {
        this.view().setBigUint64(this.scratch, value, true);
        return this.exports.emu_machine_access(this.handle, core, 2, BigInt(address), width, this.scratch);
    }
    /** @param {number} core @param {number} address @param {number} width */
    read(core, address, width) {
        const result = this.exports.emu_machine_access(this.handle, core, 1, BigInt(address), width, this.scratch);
        if (result) throw Error("Memory read failed: " + result);
        return this.view().getBigUint64(this.scratch, true);
    }
    /** @param {number} core @param {number} reg */
    readRegister(core, reg) {
        const result = this.exports.emu_machine_register_read(this.handle, core, reg, this.scratch);
        if (result) throw Error("Register read failed: " + result);
        return this.view().getBigUint64(this.scratch, true);
    }
    /** @param {number} core */
    registerCount(core) { return this.exports.emu_machine_register_count(this.handle, core); }
    /** @param {number} core @param {number} reg */
    registerInfo(core, reg) {
        const result = this.exports.emu_machine_register_info(this.handle, core, reg, this.scratch);
        if (result) throw Error("Register discovery failed: " + result);
        const view = this.view(), namePointer = view.getUint32(this.scratch, true);
        const bytes = new Uint8Array(this.exports.memory.buffer);
        let end = namePointer;
        while (bytes[end]) ++end;
        return { name: new TextDecoder().decode(bytes.subarray(namePointer, end)), bits: view.getUint32(this.scratch + 4, true) };
    }
    /** @param {number} core @param {number} address @param {boolean} enabled */
    breakpoint(core, address, enabled = true) {
        return this.exports.emu_machine_breakpoint(this.handle, core, BigInt(address), Number(enabled));
    }
    /** @param {number} core @param {number} address @param {number} size @param {boolean} enabled */
    watchpoint(core, address, size, enabled = true) {
        return this.exports.emu_machine_watchpoint(this.handle, core, BigInt(address), size, Number(enabled));
    }
    debugStopped() { return Boolean(this.exports.emu_machine_debug_stopped(this.handle)); }
    debugResume() { this.exports.emu_machine_debug_resume(this.handle); }
    /** The returned snapshot belongs to this WASM instance. Release it explicitly. */
    snapshot() {
        const result = this.exports.emu_machine_snapshot(this.handle, this.scratch);
        if (result) throw Error("Snapshot failed: " + result);
        return this.view().getUint32(this.scratch, true);
    }
    /** @param {number} snapshot */
    restore(snapshot) { return this.exports.emu_machine_restore(this.handle, snapshot); }
    /** @param {number} snapshot */
    releaseSnapshot(snapshot) { this.exports.emu_snapshot_destroy(snapshot); }
    /** @param {number} core @param {number} reg @param {bigint} value */
    writeRegister(core, reg, value) {
        return this.exports.emu_machine_register_write(this.handle, core, reg, value);
    }
    step() {
        const result = this.exports.emu_machine_step(this.handle, this.scratch);
        if (result) throw Error("Step failed: " + result);
        const v = this.view(), p = this.scratch;
        return {
            core: v.getUint32(p, true),
            length: v.getUint32(p + 4, true),
            address: v.getBigUint64(p + 8, true),
            nextAddress: v.getBigUint64(p + 16, true),
            cycles: v.getBigUint64(p + 24, true),
            outcome: v.getUint32(p + 32, true),
            fault: v.getUint32(p + 36, true),
            insnClass: v.getUint32(p + 40, true),
            exception: v.getUint32(p + 44, true),
            memOps: v.getUint16(p + 48, true),
            flags: v.getUint16(p + 50, true),
        };
    }
    /** @param {number} core @param {number|bigint} address */
    decodeMeta(core, address) {
        const result = this.exports.emu_machine_decode_meta(this.handle, core, BigInt(address), this.scratch);
        if (result) throw Error("Decode metadata failed: " + result);
        const v = this.view(), p = this.scratch;
        return {
            address: v.getBigUint64(p, true),
            target: v.getBigUint64(p + 8, true),
            nextAddress: v.getBigUint64(p + 16, true),
            length: v.getUint32(p + 24, true),
            kind: v.getUint32(p + 28, true),
            flags: v.getUint32(p + 32, true),
            memOps: v.getUint16(p + 36, true),
            baseCycles: v.getUint16(p + 38, true),
        };
    }
    /** @param {{flashWaitStates?: number, sramWaitStates?: number, mmioWaitStates?: number, dmaContentionCycles?: number, multicoreContentionCycles?: number}} timing */
    setBusTiming(timing) {
        const v = this.view(), p = this.scratch;
        v.setUint32(p, timing.flashWaitStates || 0, true);
        v.setUint32(p + 4, timing.sramWaitStates || 0, true);
        v.setUint32(p + 8, timing.mmioWaitStates || 0, true);
        v.setUint32(p + 12, timing.dmaContentionCycles || 0, true);
        v.setUint32(p + 16, timing.multicoreContentionCycles || 0, true);
        return this.exports.emu_machine_set_bus_timing(this.handle, p);
    }
    /** @param {bigint} tick */
    run(tick) { return this.exports.emu_machine_run(this.handle, tick); }
    time() { return this.exports.emu_machine_time(this.handle); }
    /** @param {number} core @param {number} source @param {boolean} asserted */
    interrupt(core, source, asserted) {
        return this.exports.emu_machine_interrupt(this.handle, core, source, Number(asserted));
    }
    /** @param {number} core @param {number|bigint} entry */
    resetCpu(core, entry) { return this.exports.emu_machine_reset_cpu(this.handle, core, BigInt(entry)); }
    /** @param {number} core @param {boolean} enabled */
    coreEnable(core, enabled) { return this.exports.emu_machine_core_enable(this.handle, core, Number(enabled)); }
    /** @param {Uint8Array} bytes @param {number} architecture */
    loadElf(bytes, architecture) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("Image staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_machine_load_elf(this.handle, ptr, bytes.length, architecture, this.scratch);
        if (r) throw Error("ELF load failed: " + r);
        const v = this.view(), p = this.scratch;
        return { architecture: v.getUint32(p, true), bits: v.getUint32(p + 4, true), bigEndian: Boolean(v.getUint32(p + 8, true)), entry: v.getBigUint64(p + 16, true) };
    }
    /** @param {Uint8Array} bytes @param {number} [familyId] */
    loadUf2(bytes, familyId = 0xe48bff5a) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("Image staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_machine_load_uf2(this.handle, ptr, bytes.length, familyId, this.scratch);
        if (r) throw Error("UF2 load failed: " + r);
        const v = this.view(), p = this.scratch;
        return { architecture: v.getUint32(p, true), bits: v.getUint32(p + 4, true), bigEndian: Boolean(v.getUint32(p + 8, true)), entry: v.getBigUint64(p + 16, true) };
    }
    /** @param {Uint8Array} bytes */
    loadRom(bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("ROM staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_rp2350_rv_load_rom(this.handle, ptr, bytes.length);
        if (r) throw Error("ROM load failed: " + r);
    }
    /** @param {number} entry */
    startCore1(entry) { return this.exports.emu_rp2350_rv_start_core1(this.handle, entry); }
    /** @param {number} mask @param {number} levels */
    setGpioExternal(mask, levels) { return this.exports.emu_rp2350_rv_set_gpio_external(this.handle, mask, levels); }
    /** @param {number} offset @param {Uint8Array} bytes */
    loadCh32Flash(offset, bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("Flash staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_ch32v003_load_flash(this.handle, offset, ptr, bytes.length);
        if (r) throw Error("CH32V003 flash load failed: " + r);
    }
    /** @param {Uint8Array} bytes */
    loadCh32BootRom(bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("Boot ROM staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_ch32v003_load_boot_rom(this.handle, ptr, bytes.length);
        if (r) throw Error("CH32V003 boot ROM load failed: " + r);
    }
    /** @param {number} mode */
    setCh32BootMode(mode) { return this.exports.emu_ch32v003_set_boot_mode(this.handle, mode); }
    /** @param {number} port @param {number} mask @param {number} levels */
    setCh32GpioInput(port, mask, levels) { return this.exports.emu_ch32v003_set_gpio_input(this.handle, port, mask, levels); }
    /** @param {number} port */
    getCh32GpioOutput(port) { return this.exports.emu_ch32v003_get_gpio_output(this.handle, port) >>> 0; }
    /** @param {number} channel @param {number} mv */
    setCh32AdcChannel(channel, mv) { return this.exports.emu_ch32v003_set_adc_channel(this.handle, channel, mv); }
    /** @param {number} byte */
    uartPushRx(byte) { return this.exports.emu_ch32v003_uart_push_rx(this.handle, byte & 0xff); }
    uartPopTx() { return this.exports.emu_ch32v003_uart_pop_tx(this.handle); }
    /** @param {number} byte */
    spiPushRx(byte) { return this.exports.emu_ch32v003_spi_push_rx(this.handle, byte & 0xff); }
    spiPopTx() { return this.exports.emu_ch32v003_spi_pop_tx(this.handle); }
    /** @param {number} addr7 @param {Uint8Array} bytes */
    i2cSetSlaveResponse(addr7, bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(Math.max(1, bytes.length));
        if (!ptr) throw Error("I2C staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        return this.exports.emu_ch32v003_i2c_set_slave_response(this.handle, addr7 & 0x7f, ptr, bytes.length);
    }
    i2cPopTx() { return this.exports.emu_ch32v003_i2c_pop_tx(this.handle); }
    ch32ResetCount() { return this.exports.emu_ch32v003_get_reset_count(this.handle) >>> 0; }
    ch32BootRomMissing() { return Boolean(this.exports.emu_ch32v003_get_boot_rom_missing(this.handle)); }
    ch32Tim1Outputs() { return this.exports.emu_ch32v003_get_tim1_outputs(this.handle) >>> 0; }
    /** @param {Uint8Array} bytes @param {number} architecture */
    loadEspImage(bytes, architecture = 2) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("ESP image staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_machine_load_esp(this.handle, ptr, bytes.length, architecture, this.scratch);
        if (r) throw Error("ESP image load failed: " + r);
        const v = this.view(), p = this.scratch;
        return { architecture: v.getUint32(p, true), bits: v.getUint32(p + 4, true), bigEndian: Boolean(v.getUint32(p + 8, true)), entry: v.getBigUint64(p + 16, true) };
    }
    /** @param {Uint8Array} bytes */
    loadEsp32c3Rom(bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("ROM staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_esp32c3_load_rom(this.handle, ptr, bytes.length);
        if (r) throw Error("ESP32-C3 ROM load failed: " + r);
    }
    /** @param {number} offset @param {Uint8Array} bytes */
    loadEsp32c3Flash(offset, bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("Flash staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_esp32c3_load_flash(this.handle, offset, ptr, bytes.length);
        if (r) throw Error("ESP32-C3 flash load failed: " + r);
    }
    esp32c3RomMissing() { return Boolean(this.exports.emu_esp32c3_get_rom_missing(this.handle)); }
    esp32c3SetGpioInput(mask, levels) { return this.exports.emu_esp32c3_set_gpio_input(this.handle, mask, levels); }
    esp32c3GetGpioOutput() { return this.exports.emu_esp32c3_get_gpio_output(this.handle) >>> 0; }
    esp32c3UartPushRx(idx, byte) { return this.exports.emu_esp32c3_uart_push_rx(this.handle, idx, byte & 0xff); }
    esp32c3UartPopTx(idx) { return this.exports.emu_esp32c3_uart_pop_tx(this.handle, idx); }
    esp32c3UsbJtagPushRx(byte) { return this.exports.emu_esp32c3_usb_jtag_push_rx(this.handle, byte & 0xff); }
    esp32c3UsbJtagPopTx() { return this.exports.emu_esp32c3_usb_jtag_pop_tx(this.handle); }
    esp32c3SetAdcChannel(ch, mv) { return this.exports.emu_esp32c3_set_adc_channel(this.handle, ch, mv); }
    esp32c3WifiAttach(attached) { return this.exports.emu_esp32c3_wifi_attach(this.handle, Number(Boolean(attached))); }
    /** @param {Uint8Array} pkt */
    esp32c3WifiPushRx(pkt) {
        const ptr = this.exports.cortex_emu_image_scratch(Math.max(1, pkt.length));
        if (!ptr) throw Error("Wi-Fi staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, pkt.length).set(pkt);
        return this.exports.emu_esp32c3_wifi_push_rx(this.handle, ptr, pkt.length);
    }
    esp32c3WifiPopTx(maxLen = 256) {
        const ptr = this.exports.cortex_emu_image_scratch(maxLen);
        if (!ptr) throw Error("Wi-Fi staging allocation failed");
        const n = this.exports.emu_esp32c3_wifi_pop_tx(this.handle, ptr, maxLen);
        if (n < 0) return null;
        return new Uint8Array(this.exports.memory.buffer.slice(ptr, ptr + n));
    }
    /** @param {number} offset @param {Uint8Array} bytes */
    loadCh32v307Flash(offset, bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("Flash staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_ch32v307_load_flash(this.handle, offset, ptr, bytes.length);
        if (r) throw Error("CH32V307 flash load failed: " + r);
    }
    /** @param {number} offset @param {Uint8Array} bytes */
    loadCh32v208Flash(offset, bytes) {
        return this.loadCh32v307Flash(offset, bytes);
    }
    /** Pop the last transmitted CH32V208 BLE PDU over virtual 2.4 GHz air, or null if none pending. */
    ch32v208BlePopTx(maxLen = 260) {
        const ptr = this.exports.cortex_emu_image_scratch(maxLen + 8);
        if (!ptr) throw Error("BLE TX staging allocation failed");
        const chanPtr = ptr + maxLen;
        const crcPtr = ptr + maxLen + 4;
        const n = this.exports.emu_ch32v208_ble_pop_tx(this.handle, ptr, maxLen, chanPtr, crcPtr);
        if (n < 0) return null;
        const dv = new DataView(this.exports.memory.buffer);
        return {
            pdu: new Uint8Array(this.exports.memory.buffer.slice(ptr, ptr + n)),
            channel: dv.getUint32(chanPtr, true),
            crc24: dv.getUint32(crcPtr, true),
        };
    }
    /** Inject a BLE PDU into the CH32V208 receiver over virtual 2.4 GHz air. */
    ch32v208BlePushRx(pdu, channel = 37, rssiDbm = -66) {
        const ptr = this.exports.cortex_emu_image_scratch(pdu.length);
        if (!ptr) throw Error("BLE RX staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, pdu.length).set(pdu);
        return this.exports.emu_ch32v208_ble_push_rx(this.handle, ptr, pdu.length, channel, rssiDbm);
    }
    /** @param {Uint8Array} bytes */
    loadCh32v307BootRom(bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("Boot ROM staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_ch32v307_load_boot_rom(this.handle, ptr, bytes.length);
        if (r) throw Error("CH32V307 boot ROM load failed: " + r);
    }
    ch32v307BootRomMissing() { return Boolean(this.exports.emu_ch32v307_get_boot_rom_missing(this.handle)); }
    ch32v307SetGpioInput(port, mask, levels) { return this.exports.emu_ch32v307_set_gpio_input(this.handle, port, mask, levels); }
    ch32v307GetGpioOutput(port) { return this.exports.emu_ch32v307_get_gpio_output(this.handle, port) >>> 0; }
    ch32v307SetAdcChannel(idx, ch, mv) { return this.exports.emu_ch32v307_set_adc_channel(this.handle, idx, ch, mv); }
    ch32v307UartPushRx(idx, byte) { return this.exports.emu_ch32v307_uart_push_rx(this.handle, idx, byte & 0xff); }
    ch32v307UartPopTx(idx) { return this.exports.emu_ch32v307_uart_pop_tx(this.handle, idx); }
    ch32v307GetDacOutput(ch) { return this.exports.emu_ch32v307_get_dac_output(this.handle, ch) >>> 0; }
    /** @param {Uint8Array} bytes */
    loadEsp8266Rom(bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("ROM staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_esp8266_load_rom(this.handle, ptr, bytes.length);
        if (r) throw Error("ESP8266 ROM load failed: " + r);
    }
    /** @param {number} offset @param {Uint8Array} bytes */
    loadEsp8266Flash(offset, bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("Flash staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_esp8266_load_flash(this.handle, offset, ptr, bytes.length);
        if (r) throw Error("ESP8266 flash load failed: " + r);
    }
    /** @param {number[]} otp @param {number} flashJedecId */
    esp8266SetIdentity(otp, flashJedecId) {
        if (!Array.isArray(otp) || otp.length !== 4 || !otp.every(word => Number.isInteger(word) && word >= 0 && word <= 0xffffffff) ||
            !Number.isInteger(flashJedecId) || flashJedecId < 1 || flashJedecId > 0xffffff) {
            throw new RangeError("Invalid ESP8266 identity words or JEDEC flash ID");
        }
        const result = this.exports.emu_esp8266_set_identity(this.handle, ...otp, flashJedecId);
        if (result) throw Error("ESP8266 identity setup failed: " + result);
    }
    esp8266RomMissing() { return Boolean(this.exports.emu_esp8266_get_rom_missing(this.handle)); }
    esp8266SetGpioInput(mask, levels) { return this.exports.emu_esp8266_set_gpio_input(this.handle, mask, levels); }
    esp8266GetGpioOutput() { return this.exports.emu_esp8266_get_gpio_output(this.handle) >>> 0; }
    esp8266UartPushRx(idx, byte) { return this.exports.emu_esp8266_uart_push_rx(this.handle, idx, byte & 0xff); }
    esp8266UartPopTx(idx) { return this.exports.emu_esp8266_uart_pop_tx(this.handle, idx); }
    esp8266SetAdcMv(mv) { return this.exports.emu_esp8266_set_adc_mv(this.handle, mv); }
    /** @param {Int16Array} samples Interleaved I,Q samples at 40 MHz. */
    esp8266SetIqSource(samples) {
        if (!(samples instanceof Int16Array) || samples.length % 2 || samples.length > 8192) {
            throw new RangeError("Expected up to 4096 interleaved I,Q pairs");
        }
        if (!samples.length) return this.exports.emu_esp8266_set_iq_source(this.handle, 0, 0);
        const ptr = this.exports.cortex_emu_image_scratch(samples.byteLength);
        if (!ptr) throw Error("I/Q staging allocation failed");
        const view = new DataView(this.exports.memory.buffer, ptr, samples.byteLength);
        for (let i = 0; i < samples.length; ++i) view.setInt16(i * 2, samples[i], true);
        return this.exports.emu_esp8266_set_iq_source(this.handle, ptr, samples.length / 2);
    }
    esp8266WifiAttach(attached) { return this.exports.emu_esp8266_wifi_attach(this.handle, Number(Boolean(attached))); }
    /** @param {Uint8Array} pkt */
    esp8266WifiPushRx(pkt) {
        const ptr = this.exports.cortex_emu_image_scratch(Math.max(1, pkt.length));
        if (!ptr) throw Error("Wi-Fi staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, pkt.length).set(pkt);
        return this.exports.emu_esp8266_wifi_push_rx(this.handle, ptr, pkt.length);
    }
    esp8266WifiPopTx(maxLen = 256) {
        const ptr = this.exports.cortex_emu_image_scratch(maxLen);
        if (!ptr) throw Error("Wi-Fi staging allocation failed");
        const n = this.exports.emu_esp8266_wifi_pop_tx(this.handle, ptr, maxLen);
        if (n < 0) return null;
        return new Uint8Array(this.exports.memory.buffer.slice(ptr, ptr + n));
    }
    /** @param {Uint8Array} bytes */
    loadEsp32Rom(bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("ROM staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_esp32_load_rom(this.handle, ptr, bytes.length);
        if (r) throw Error("ESP32 ROM load failed: " + r);
    }
    /** @param {number} offset @param {Uint8Array} bytes */
    loadEsp32Flash(offset, bytes) {
        const ptr = this.exports.cortex_emu_image_scratch(bytes.length);
        if (!ptr) throw Error("Flash staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, bytes.length).set(bytes);
        const r = this.exports.emu_esp32_load_flash(this.handle, offset, ptr, bytes.length);
        if (r) throw Error("ESP32 flash load failed: " + r);
    }
    esp32RomMissing() { return Boolean(this.exports.emu_esp32_get_rom_missing(this.handle)); }
    esp32SetGpioInput(mask, levels) { return this.exports.emu_esp32_set_gpio_input(this.handle, BigInt(mask), BigInt(levels)); }
    esp32GetGpioOutput() { return this.exports.emu_esp32_get_gpio_output(this.handle); }
    esp32UartPushRx(idx, byte) { return this.exports.emu_esp32_uart_push_rx(this.handle, idx, byte & 0xff); }
    esp32UartPopTx(idx) { return this.exports.emu_esp32_uart_pop_tx(this.handle, idx); }
    esp32SetAdcMv(ch, mv) { return this.exports.emu_esp32_set_adc_mv(this.handle, ch, mv); }
    esp32WirelessAttach(wifi, bt) { return this.exports.emu_esp32_wireless_attach(this.handle, Number(Boolean(wifi)), Number(Boolean(bt))); }
    esp32PcntPulse(unit, delta) { return this.exports.emu_esp32_pcnt_pulse(this.handle, unit, delta); }
    /** @param {Uint8Array} pkt */
    esp32WifiPushRx(pkt) {
        const ptr = this.exports.cortex_emu_image_scratch(Math.max(1, pkt.length));
        if (!ptr) throw Error("Wi-Fi staging allocation failed");
        new Uint8Array(this.exports.memory.buffer, ptr, pkt.length).set(pkt);
        return this.exports.emu_esp32_wifi_push_rx(this.handle, ptr, pkt.length);
    }
    esp32WifiPopTx(maxLen = 256) {
        const ptr = this.exports.cortex_emu_image_scratch(maxLen);
        if (!ptr) throw Error("Wi-Fi staging allocation failed");
        const n = this.exports.emu_esp32_wifi_pop_tx(this.handle, ptr, maxLen);
        if (n < 0) return null;
        return new Uint8Array(this.exports.memory.buffer.slice(ptr, ptr + n));
    }
}

/** Architecture-independent dynamic WCET profiler over an EmuMachine WASM instance. */
export class EmuWcetProfiler {
    /** @param {Record<string, Function>} exports */
    constructor(exports) {
        this.exports = exports;
        this.handle = exports.emu_wcet_create();
        if (!this.handle) throw Error("WCET profiler allocation failed");
    }
    destroy() {
        if (this.handle) this.exports.emu_wcet_destroy(this.handle);
        this.handle = 0;
    }
    reset() { this.exports.emu_wcet_reset(this.handle); }
    overflows() { return Number(this.exports.emu_wcet_overflow_count(this.handle)); }
    /** @param {EmuMachine} machine */
    attach(machine) { this.exports.emu_wcet_attach(machine.handle, this.handle); }
    /** @param {EmuMachine} machine */
    detach(machine) { this.exports.emu_wcet_attach(machine.handle, 0); }
    routines() {
        const count = this.exports.emu_wcet_routine_count(this.handle) >>> 0;
        const out = [];
        for (let i = 0; i < count; ++i) {
            out.push({
                entryPc: Number(this.exports.emu_wcet_routine_field(this.handle, i, 0)),
                calls: Number(this.exports.emu_wcet_routine_field(this.handle, i, 1)),
                bcetCycles: Number(this.exports.emu_wcet_routine_field(this.handle, i, 2)),
                wcetCycles: Number(this.exports.emu_wcet_routine_field(this.handle, i, 3)),
                maxSelfCycles: Number(this.exports.emu_wcet_routine_field(this.handle, i, 4)),
                totalCycles: Number(this.exports.emu_wcet_routine_field(this.handle, i, 5)),
                exception: Number(this.exports.emu_wcet_routine_field(this.handle, i, 6)),
                core: Number(this.exports.emu_wcet_routine_field(this.handle, i, 7)),
                isIsr: Boolean(this.exports.emu_wcet_routine_field(this.handle, i, 8)),
            });
        }
        return out;
    }
    loops() {
        const count = this.exports.emu_wcet_loop_count(this.handle) >>> 0;
        const out = [];
        for (let i = 0; i < count; ++i) {
            out.push({
                branchPc: Number(this.exports.emu_wcet_loop_field(this.handle, i, 0)),
                targetPc: Number(this.exports.emu_wcet_loop_field(this.handle, i, 1)),
                executions: Number(this.exports.emu_wcet_loop_field(this.handle, i, 2)),
                minIters: Number(this.exports.emu_wcet_loop_field(this.handle, i, 3)),
                maxIters: Number(this.exports.emu_wcet_loop_field(this.handle, i, 4)),
                totalIters: Number(this.exports.emu_wcet_loop_field(this.handle, i, 5)),
                core: Number(this.exports.emu_wcet_loop_field(this.handle, i, 6)),
            });
        }
        return out;
    }
    edges() {
        const count = this.exports.emu_wcet_edge_count(this.handle) >>> 0;
        const out = [];
        for (let i = 0; i < count; ++i) {
            out.push({
                srcPc: Number(this.exports.emu_wcet_edge_field(this.handle, i, 0)),
                dstPc: Number(this.exports.emu_wcet_edge_field(this.handle, i, 1)),
                count: Number(this.exports.emu_wcet_edge_field(this.handle, i, 2)),
                core: Number(this.exports.emu_wcet_edge_field(this.handle, i, 3)),
                isCall: Boolean(this.exports.emu_wcet_edge_field(this.handle, i, 4)),
            });
        }
        return out;
    }
    /** @param {number} core */
    coreStats(core) {
        const classes = [];
        for (let c = 0; c < 15; ++c) {
            classes.push({
                count: Number(this.exports.emu_wcet_core_class_count(this.handle, core, c)),
                cycles: Number(this.exports.emu_wcet_core_class_cycles(this.handle, core, c)),
            });
        }
        return {
            instructions: Number(this.exports.emu_wcet_core_metric(this.handle, core, 0)),
            cycles: Number(this.exports.emu_wcet_core_metric(this.handle, core, 1)),
            memOps: Number(this.exports.emu_wcet_core_metric(this.handle, core, 2)),
            interrupts: Number(this.exports.emu_wcet_core_metric(this.handle, core, 3)),
            exceptions: Number(this.exports.emu_wcet_core_metric(this.handle, core, 4)),
            interruptCycles: Number(this.exports.emu_wcet_core_metric(this.handle, core, 5)),
            classes,
        };
    }
}
