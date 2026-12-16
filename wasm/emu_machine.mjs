// @ts-check
"use strict";

/** Architecture-neutral machine facade over an initialized CortexEmu WASM instance. */
export class EmuMachine {
    /** @param {Record<string, Function>} exports @param {number} timeHz */
    constructor(exports, timeHz) {
        this.exports = exports;
        this.handle = exports.emu_machine_create(timeHz);
        if (!this.handle) throw Error("Machine allocation failed");
        this.scratch = exports.emu_machine_scratch_create();
        if (!this.scratch) { this.destroy(); throw Error("Scratch allocation failed"); }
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
    /** @param {number} model @param {number} hz @param {number} codeBase @param {number} codeSize
     * @param {number} dataBase @param {number} dataSize @param {number} entry */
    addCortexM(model, hz, codeBase, codeSize, dataBase, dataSize, entry) {
        return this.exports.emu_machine_add_cortex_m(this.handle, model, hz, codeBase, codeSize, dataBase, dataSize, entry);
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
        return { core: v.getUint32(p, true), length: v.getUint32(p + 4, true),
            address: v.getBigUint64(p + 8, true), nextAddress: v.getBigUint64(p + 16, true),
            cycles: v.getBigUint64(p + 24, true), outcome: v.getUint32(p + 32, true), fault: v.getUint32(p + 36, true) };
    }
    /** @param {bigint} tick */
    run(tick) { return this.exports.emu_machine_run(this.handle, tick); }
    time() { return this.exports.emu_machine_time(this.handle); }
    /** @param {number} core @param {number} source @param {boolean} asserted */
    interrupt(core, source, asserted) {
        return this.exports.emu_machine_interrupt(this.handle, core, source, Number(asserted));
    }
}
