import test from 'node:test';
import assert from 'node:assert/strict';
import { readFile } from 'node:fs/promises';
import { EmuMachine } from '../wasm/emu_machine.mjs';
import { Bl2028nRadio } from '../wasm/bl2028n_radio.mjs';
import { localLink } from '../scripts/bl2028n-link.mjs';

test('BL2028N BLE and Wi-Fi descriptors exchange packets over Linux UDP', async t => {
    const { instance } = await WebAssembly.instantiate(await readFile(new URL('../wasm/dist/cortex_emu.wasm', import.meta.url)),
        { env: { cortex_emu_custom_v1: () => 0 } });
    const e = instance.exports;
    e.initialize();
    const link = await localLink();
    t.after(link.close);
    const peer = () => {
        const m = EmuMachine.createBl2028n(e, 80000000, 0);
        t.after(() => m.destroy());
        return { radio: new Bl2028nRadio(m), put: (a, v) => assert.equal(m.write(0, a, 4, BigInt(v)), 0),
            get: a => Number(m.read(0, a, 4)) };
    };
    const a = peer(), b = peer();
    const tx = 0x400000, rx = 0x400100, buf = 0x401000;
    a.put(tx, 0xcafebabe);
    a.put(tx + 16, buf);
    a.put(tx + 20, buf + 27);
    a.put(tx + 24, 32);
    a.put(buf, 0x0008);
    a.put(buf + 24, 0x54534554);
    a.put(0xc000819c, tx);
    a.put(0xc0008180, 0x200);
    a.put(tx + 12, 4);
    assert.throws(() => a.radio.take('wifi', 1), /-2/);
    a.put(tx + 12, 0);
    const frame = await link.transfer(a.radio.take('wifi', 1));
    assert.equal(a.get(tx + 60), 0x80800000);
    assert.equal(a.radio.take('wifi', 1), null);
    b.put(rx, 0xbaadf00d);
    b.put(rx + 16, buf);
    b.put(rx + 20, buf + 26);
    b.put(0xc00081b8, rx);
    b.put(0xc0008180, 0x04000000);
    assert.throws(() => b.radio.deliver('wifi', frame), /-3/);
    assert.equal(b.get(buf), 0);
    b.put(rx + 20, buf + 27);
    assert.ok(b.radio.deliver('wifi', frame));
    assert.equal(b.get(rx + 28), 28);
    assert.equal(b.get(rx + 64), 0x6000);
    assert.equal(b.get(buf + 24), 0x54534554);
    assert.equal(b.radio.deliver('wifi', frame), false);
    b.put(0x910000, 0x03020000);
    b.put(0x910004, 0x100);
    b.put(0x910100, 0x004b4341);
    a.put(0x910014, 0x200);
    const pdu = await link.transfer(b.radio.take('ble', 0), true);
    assert.throws(() => a.radio.deliver('ble', pdu.subarray(1), 0, 3));
    assert.ok(a.radio.deliver('ble', pdu, 0, 3));
    assert.equal(a.get(0x910200), 0x004b4341);
    assert.equal(b.radio.take('ble', 0), null);
});
