'use strict'

const assert = require('node:assert/strict')
const path = require('node:path')
const { pathToFileURL } = require('node:url')

async function runUsbHost({ emu, handle, step, stage, sdk, onHealthy, recoveryStage, afterRecoveryExit }) {
    let address = 0
    const read32 = addr => emu.cortex_emu_read32(handle, addr) >>> 0
    const wait = (operation, label) => {
        for (let attempt = 0; attempt < 1000000; ++attempt) {
            const result = operation()
            if (result !== -1) {
                if (result < 0) throw new Error(`${label}: USB token rejected (${result})`)
                return result
            }
            step(label)
        }
        throw new Error(`${label}: USB token timed out waiting for the firmware`)
    }
    const buffer = Buffer.alloc(64)
    const pointer = stage(buffer)
    const memory = () => new Uint8Array(emu.memory.buffer, pointer, buffer.length)
    const trace = process.env.RP2350_USB_TRACE === '1'
    const packet = (endpoint, output, context = 'USB') => {
        if (output) memory().set(output)
        const length = wait(() => emu.cortex_emu_rp2350_usb_packet(handle, address, endpoint, pointer,
            output ? output.length : buffer.length), `${context} endpoint 0x${endpoint.toString(16)}`)
        const bytes = output || Buffer.from(memory().subarray(0, length))
        if (trace) console.log(`${context} USB ${output ? 'OUT' : 'IN'} 0x${endpoint.toString(16)}: ${bytes.toString('hex')}`)
        return output ? length : bytes
    }
    const control = (type, request, value, index, length) => {
        buffer.writeUInt8(type, 0)
        buffer.writeUInt8(request, 1)
        buffer.writeUInt16LE(value, 2)
        buffer.writeUInt16LE(index, 4)
        buffer.writeUInt16LE(length, 6)
        memory().set(buffer.subarray(0, 8))
        wait(() => emu.cortex_emu_rp2350_usb_setup(handle, address, pointer), `SETUP ${request}`)
        if (!(type & 0x80)) {
            if (length || packet(0x80).length) throw new Error(`Unexpected control write data (${request})`)
            return Buffer.alloc(0)
        }
        const chunks = []
        for (let remaining = length; remaining > 0;) {
            const chunk = packet(0x80)
            if (chunk.length > remaining) throw new Error('Control response exceeds wLength')
            chunks.push(chunk)
            remaining -= chunk.length
            if (chunk.length < 64) break
        }
        packet(0, Buffer.alloc(0))
        return Buffer.concat(chunks)
    }

    if (emu.cortex_emu_rp2350_usb_bus_reset(handle)) throw new Error('Virtual USB bus reset rejected')
    wait(() => read32(0x50110050) & 0x80000 ? -1 : 0, 'bus reset')
    const device = control(0x80, 6, 0x100, 0, 18)
    if (device.length !== 18 || device[1] !== 1 || device[7] !== 64) throw new Error('Invalid full-speed device descriptor')
    control(0, 5, 1, 0, 0)
    wait(() => read32(0x50110000) === 1 ? 0 : -1, 'SET_ADDRESS completion')
    address = 1
    const header = control(0x80, 6, 0x200, 0, 9)
    if (header.length !== 9 || header[1] !== 2) throw new Error('Invalid configuration descriptor header')
    const config = control(0x80, 6, 0x200, 0, header.readUInt16LE(2))
    if (config.length !== header.readUInt16LE(2)) throw new Error('Truncated configuration descriptor')
    control(0, 9, config[5], 0, 0)

    let masterInterface, inEndpoint, outEndpoint, dataInterface
    for (let offset = 0; offset + 2 <= config.length;) {
        const size = config[offset]
        if (size < 2 || offset + size > config.length) throw new Error('Invalid descriptor length')
        const descriptor = config.subarray(offset, offset + size)
        if (descriptor[1] === 4 && size >= 9) {
            dataInterface = descriptor[5] === 0x0a && descriptor[2] === masterInterface + 1
            if (masterInterface === undefined && descriptor[5] === 2 && descriptor[8]) {
                const name = control(0x80, 6, 0x300 | descriptor[8], 0x409, 255)
                if (name.length >= 2 && name[1] === 3 && name.subarray(2).toString('utf16le') === 'Cortex-probe Master')
                    masterInterface = descriptor[2]
            }
        } else if (descriptor[1] === 5 && size >= 7 && dataInterface && (descriptor[3] & 3) === 2) {
            if (descriptor[2] & 0x80) inEndpoint = descriptor[2]
            else outEndpoint = descriptor[2]
        }
        offset += size
    }
    if (masterInterface === undefined || !inEndpoint || !outEndpoint) throw new Error('Master CDC interface missing')
    control(0x21, 0x22, 3, masterInterface, 0)
    console.log(`USB enumerated: VID:PID=${device.readUInt16LE(8).toString(16)}:${device.readUInt16LE(10).toString(16)}, ` +
        `configuration=${config[5]}, Master interface=${masterInterface}, OUT=0x${outEndpoint.toString(16)}, IN=0x${inEndpoint.toString(16)}`)
    if (!sdk) return

    const { CortexProbe } = await import(pathToFileURL(path.resolve(sdk, 'probe.js')))
    const { Decoder } = await import(pathToFileURL(path.resolve(sdk, 'wire.js')))
    const advanceUs = (duration, label) => {
        const start = read32(0x400b0028)
        for (let instruction = 0; instruction < 20000000; ++instruction) {
            if (((read32(0x400b0028) - start) >>> 0) >= duration) return
            step(label)
        }
        throw new Error(`${label}: timer did not advance ${duration} us within the instruction budget`)
    }
    let streamPacketDelayUs = 0, streamStallUs = 0
    let onData
    const transport = {
        onData: callback => { onData = callback },
        onDisconnect: () => {},
        async close() {},
        async write(frame) {
            let request
            new Decoder().feed(frame, decoded => { request = decoded })
            if (!request) throw new Error('Master SDK did not encode a complete request')
            const context = `Master command 0x${request.command.toString(16)}`
            for (let offset = 0; offset < frame.length; offset += 64)
                packet(outEndpoint, frame.subarray(offset, offset + 64), context)
            const decoder = new Decoder()
            let reply = false
            for (let count = 0; count < 128 && !reply; ++count) {
                const chunk = packet(inEndpoint, undefined, context)
                decoder.feed(chunk, decoded => { if (decoded.id === request.id && decoded.command === request.command) reply = true })
                onData(chunk)
                if (request.command === 0x622 && !reply && chunk.length === 64) {
                    if (streamStallUs) {
                        const duration = streamStallUs
                        streamStallUs = 0
                        advanceUs(duration, `${context} host stalled between IN packets`)
                    } else if (streamPacketDelayUs) {
                        advanceUs(streamPacketDelayUs, `${context} pacing host IN packets`)
                    }
                }
            }
            if (!reply) throw new Error(`No complete Master response for command ${request.command}`)
        }
    }
    const probe = await CortexProbe.connectTransport(transport)
    try {
        console.log('Master INFO:', JSON.stringify(await probe.system.info()))
        console.log('Master capabilities:', JSON.stringify(await probe.system.capabilities()))
        console.log('Master diagnostics:', JSON.stringify(await probe.system.diagnostics()))
        if (recoveryStage !== undefined) {
            const recovery = await probe.request(0x000a)
            assert.equal(recovery.length, 9)
            assert.equal(recovery.readUInt32LE(0), 1)
            assert.equal(recovery.readUInt32LE(4), recoveryStage)
            assert.equal(recovery[8], 1)
            for (let pin = 0; pin < 29; ++pin) {
                if (pin >= 23 && pin <= 25) continue
                const gpio = await probe.gpio.status(pin)
                assert.equal(gpio.function, 5)
                assert.equal(gpio.outputEnabled || gpio.pullUp || gpio.pullDown, false)
                assert.equal(gpio.inputEnabled, true)
            }
            await assert.rejects(() => probe.safety.observe(), { status: 4 })
            await assert.rejects(() => probe.captureStream.start({ hz: 10000, width: 16, mask: 1 }), { status: 4 })
            await probe.system.info()
            return
        }
        if (afterRecoveryExit) {
            const recovery = await probe.request(0x000a)
            assert.deepEqual(recovery, Buffer.alloc(9), 'Power cycle must clear watchdog recovery status')
        }
        if (!afterRecoveryExit && process.env.RP2350_CAPTURE_CHECK === '1') {
            const count = 17
            await probe.safety.observe()
            await probe.capture.start({ hz: 1000000, count, width: 8, mode: 5 })
            let status
            for (let attempt = 0; attempt < 32; ++attempt) {
                status = await probe.capture.status()
                if (status.state !== 'running') break
            }
            assert.equal(status.state, 'done')
            assert.equal(status.count, count)
            const samples = await probe.capture.read(0, count)
            assert.deepEqual(samples, Array.from({ length: count }, (_, index) => 19 - index))
            console.log('Master finite capture:', JSON.stringify({ status, samples }, (_, value) =>
                typeof value === 'bigint' ? value.toString() : value))
        }
        const streamCheck = afterRecoveryExit ? 'recovery-exit' : process.env.RP2350_STREAM_CHECK
        if (afterRecoveryExit || streamCheck === '1' || streamCheck === 'stress') {
            assert.ok(probe.captureStream, 'Master SDK must provide captureStream')
            let operation = 'enter observe mode'
            try {
                await probe.safety.observe()
                operation = 'start passive stream'
                await probe.captureStream.start({ hz: 10000, width: 16, mask: 1 })
                const readBlock = async (sequence, label) => {
                    operation = label
                    for (let attempt = 0; attempt < 128; ++attempt) {
                        const block = await probe.captureStream.read()
                        if (block) {
                            assert.equal(block.sequence, sequence)
                            assert.equal(block.packed.length, 512)
                            for (let offset = 0; offset < block.packed.length; offset += 4)
                                assert.equal(block.packed.readUInt32LE(offset) & ~0x00010001, 0)
                            return block
                        }
                        for (let instruction = 0; instruction < 50000; ++instruction) step('between passive stream reads')
                    }
                    throw new Error(`No complete stream block: ${JSON.stringify(await probe.captureStream.status())}`)
                }
                const block = await readBlock(0, 'read first stream block')
                console.log('Master first stream block:', JSON.stringify({ sequence: block.sequence, bytes: block.packed.length }))
                if (afterRecoveryExit) {
                    for (let sequence = 1; sequence < 4; ++sequence) await readBlock(sequence, `post-recovery block ${sequence}`)
                }
                if (streamCheck === 'stress') {
                    streamPacketDelayUs = 250
                    for (let sequence = 1; sequence < 6; ++sequence) await readBlock(sequence, `paced stream block ${sequence}`)
                    streamPacketDelayUs = 0
                    streamStallUs = 80000
                    await readBlock(6, 'drain in-flight block after host stall')
                    assert.equal(streamStallUs, 0)
                    operation = 'check overflow after host stall'
                    const status = await probe.captureStream.status()
                    assert.equal(status.state, 'overflow')
                    assert.equal(status.blocksRead, 7)
                    assert.equal(status.overruns, 1)
                    await probe.captureStream.cancel()
                    assert.equal((await probe.captureStream.status()).state, 'idle')
                    await probe.captureStream.start({ hz: 10000, width: 16, mask: 1 })
                    await readBlock(0, 'read first block after restart')
                    console.log('Master stream stress: 7 ordered blocks, paced IN, 80 ms IN stall, overflow, and restart')
                }
                operation = 'cancel stream'
                await probe.captureStream.cancel()
                operation = 'check Master responsiveness after cancel'
                await probe.system.info()
                if (afterRecoveryExit) console.log('Master recovery exit: fresh ordered capture blocks 0-3; INFO responds')
            } catch (error) {
                throw new Error(`Master passive streaming stopped at ${operation}: ${error.message}`, { cause: error })
            }
        }
        if (onHealthy) await onHealthy(probe)
    } finally {
        await probe.close()
    }
}

module.exports = { runUsbHost }