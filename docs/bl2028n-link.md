# Linux packet exchange

Build with `npm run build` and run `node tests/bl2028n-link.test.mjs`.
Two WASM machines transfer a Wi-Fi MPDU in one direction and a BLE PDU
in the other over connected, ephemeral IPv4 loopback datagram sockets.
The tests supply the descriptor contents directly. No peer discovery,
physical RF, association, pairing or OEM application execution is involved.

Use `Bl2028nRadio` from `wasm/bl2028n_radio.mjs`. For Wi-Fi, post one
contiguous TX descriptor to the beacon or AC0–3 queue, then call
`take('wifi', queue)` with queue 0–4. The data end is inclusive and the
TX air length includes four FCS bytes. The socket payload and RX count
exclude FCS. Post one RX header at 0xc00081b8 and set bit 26 at 0xc0008180
before `deliver('wifi', packet)`. Pointers must be in data SRAM. See
[OpenBK7231N hal_desc.h](https://github.com/openshwprojects/OpenBK7231N/blob/a24675411ad4e20e476686184bbd0a77b5ab9803/platforms/bk7231n/bk7231n_os/beken378/ip/lmac/src/hal/hal_desc.h).
Chaining and separate payload buffers are unsupported.

For BLE, `take('ble', txOffset)` returns a two-byte header followed by
its clear payload. Use `deliver('ble', packet, rxOffset, payloadCapacity)`.
Offsets are relative to 0x910000. A busy TX returns null and a busy RX
returns false. Invalid descriptors throw. TX completion means handoff
to the host, even if subsequent transport fails. Poll descriptor status.
No PHY metadata, completion interrupt, retries or timing are modeled.
