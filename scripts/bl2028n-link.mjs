// SPDX-License-Identifier: MIT
import { createSocket } from 'node:dgram';
import { once } from 'node:events';

// One outstanding transfer per link. Both ports are ephemeral and accept only their paired peer.
export async function localLink() {
    const sockets = [createSocket('udp4'), createSocket('udp4')];
    const close = () => sockets.forEach(s => { try { s.close(); } catch { /* not bound */ } });
    try {
        await Promise.all(sockets.map(async s => {
            s.bind(0, '127.0.0.1');
            await once(s, 'listening');
        }));
        await Promise.all(sockets.map(async (s, i) => {
            s.connect(sockets[1 - i].address().port, '127.0.0.1');
            await once(s, 'connect');
        }));
    } catch (error) { close(); throw error; }
    let busy = false;
    return {
        close,
        async transfer(packet, reverse = false) {
            if (busy) throw Error('Outstanding packet');
            if (!(packet instanceof Uint8Array) || !packet.length || packet.length > 2352)
                throw new RangeError('Invalid packet size');
            busy = true;
            const tx = sockets[+reverse], rx = sockets[+!reverse];
            const signal = AbortSignal.timeout(1000);
            try {
                const [[data]] = await Promise.all([once(rx, 'message', { signal }),
                    new Promise((resolve, reject) => tx.send(packet, err => err ? reject(err) : resolve()))]);
                return data;
            } catch (error) { close(); throw error; }
            finally { busy = false; }
        }
    };
}
