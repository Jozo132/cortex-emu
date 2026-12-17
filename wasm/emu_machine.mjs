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
