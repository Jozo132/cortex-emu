# Linux packet exchange

Build with `npm run build` and run `node tests/bl2028n-link.test.mjs`.
Two WASM machines transfer a Wi-Fi MPDU in one direction and a BLE PDU
in the other over connected, ephemeral IPv4 loopback datagram sockets.
The tests supply the descriptor contents directly. No peer discovery,
physical RF, association, pairing or OEM application execution is involved.

Use `Bl2028nRadio` from `wasm/bl2028n_radio.mjs`. For Wi-Fi, post a
TX descriptor to the beacon or AC0–3 queue, then call
`take('wifi', queue)` with queue 0–4. The data end is inclusive and the
TX air length includes four FCS bytes. The socket payload and RX count
exclude FCS. Post one RX header at 0xc00081b8 and set bit 26 at 0xc0008180
before `deliver('wifi', packet)`. Pointers must be in data SRAM. See
[OpenBK7231N hal_desc.h](https://github.com/openshwprojects/OpenBK7231N/blob/a24675411ad4e20e476686184bbd0a77b5ab9803/platforms/bk7231n/bk7231n_os/beken378/ip/lmac/src/hal/hal_desc.h).
A TX header can supply inline data and up to 16 linked payload descriptors.
The next frame pointer advances the queue. Aggregates are unsupported.
For split RX buffers, post a payload head at 0xc00081bc and set bit 27
as well. A frame may span up to 16 payload buffers. The model checks
the whole chain for capacity and overlaps before writing any data.
Both heads advance on completion. The RX length excludes FCS even in split mode.

The model raises TX and RX completion events at handoff. It uses the
TX/RX mask at 0xc0008080 and write-one acknowledgement at 0xc000807c.
Receive timer notification is immediate. The active MAC generates
primary beacon events from the TSF and the interval in 1024 µs units.
The station table stores open-network MAC addresses and matches the
transmitter on RX. Firmware owns authentication, association and IP.
The integration test in the bench repository runs the OpenBeken AP
and a synthetic station through the same loopback transport. It never
binds a physical radio. No RF, contention or air timing is qualified.

For BLE, `take('ble', txOffset)` returns a two-byte header followed by
its clear payload. Use `deliver('ble', packet, rxOffset, payloadCapacity)`.
Offsets are relative to 0x910000. A busy TX returns null and a busy RX
returns false. Invalid descriptors throw. TX completion means handoff
to the host, even if subsequent transport fails. Poll descriptor status.
BLE completion interrupts, PHY metadata, retries and link timing remain unmodeled.
