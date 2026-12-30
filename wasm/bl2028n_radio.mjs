// SPDX-License-Identifier: MIT
// A packet is one clear BLE PDU or one 802.11 MPDU without FCS.
export class Bl2028nRadio {
    /** @param {import('./emu_machine.mjs').EmuMachine} machine */
    constructor(machine) { this.machine = machine; }

    /** @param {Int16Array} samples Synthetic interleaved signed 12-bit I,Q pairs (-2048..2047, up to 4096 pairs). */
    setIqSource(samples) {
        if (!(samples instanceof Int16Array) || (samples.length & 1) || samples.length > 8192)
            throw new RangeError('Expected 0 to 4096 interleaved 12-bit I/Q pairs');
        const { exports: e, handle } = this.machine;
        if (!samples.length) {
            const status = e.emu_bl2028n_set_iq_source(handle, 0, 0);
            if (status) throw Error('BL2028N I/Q source error ' + status);
            return;
        }
        const p = e.cortex_emu_image_scratch(samples.byteLength);
        if (!p) throw Error('Sample staging allocation failed');
        new Int16Array(e.memory.buffer, p, samples.length).set(samples);
        const status = e.emu_bl2028n_set_iq_source(handle, p, samples.length / 2);
        if (status) throw Error('BL2028N I/Q source error ' + status);
    }

    /** @param {Uint8Array} iq Synthetic interleaved I,Q octets for one posted BLE CTE descriptor. */
    deliverCte(iq) {
        if (!(iq instanceof Uint8Array) || !iq.length || iq.length > 164 || (iq.length & 1))
            throw new RangeError('Expected 1 to 82 I/Q pairs');
        const { exports: e, handle } = this.machine;
        const p = e.cortex_emu_image_scratch(iq.length);
        if (!p) throw Error('Sample staging allocation failed');
        new Uint8Array(e.memory.buffer, p, iq.length).set(iq);
        const status = e.emu_bl2028n_ble_cte(handle, p, iq.length / 2);
        if (status === -5) return false;
        if (status) throw Error('BLE CTE descriptor error ' + status);
        return true;
    }

    /** @param {'ble'|'wifi'} kind @param {number} index BLE descriptor offset or Wi-Fi queue */
    take(kind, index) {
        const { exports: e, handle } = this.machine;
        const ble = kind === 'ble';
        if ((!ble && kind !== 'wifi') || !Number.isInteger(index) || index < 0 || index > (ble ? 16368 : 4))
            throw new RangeError('Invalid radio or TX selection');
        const size = ble ? 257 : 2352;
        const p = e.cortex_emu_image_scratch(size);
        if (!p) throw Error('Packet staging allocation failed');
        const n = (ble ? e.emu_bl2028n_ble_tx : e.emu_bl2028n_wifi_tx)(handle, index, p, size);
        if (n === -5) return null;
        if (n < 0) throw Error('TX descriptor error ' + n);
        return new Uint8Array(e.memory.buffer, p, n).slice();
    }

    /** @param {'ble'|'wifi'} kind @param {Uint8Array} packet @param {number} [rx] @param {number} [capacity] */
    deliver(kind, packet, rx = 0, capacity = 255) {
        const { exports: e, handle } = this.machine;
        const ble = kind === 'ble';
        if ((!ble && kind !== 'wifi') || !(packet instanceof Uint8Array) || !packet.length ||
            packet.length > (ble ? 257 : 2352) || !Number.isInteger(rx) || rx < 0 || rx > 16356 ||
            !Number.isInteger(capacity) || capacity < 0 || capacity > 255) throw new RangeError('Invalid receive parameters');
        const p = e.cortex_emu_image_scratch(packet.length);
        if (!p) throw Error('Packet staging allocation failed');
        new Uint8Array(e.memory.buffer, p, packet.length).set(packet);
        const status = ble ? e.emu_bl2028n_ble_rx(handle, rx, capacity, p, packet.length) :
            e.emu_bl2028n_wifi_rx(handle, p, packet.length);
        if (status === -5) return false;
        if (status) throw Error('RX descriptor or packet error ' + status);
        return true;
    }
}
