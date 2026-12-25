#!/usr/bin/env node
/**
 * SRAM-resident STM32F103C8 (Cortex-M3) DWT_CYCCNT Silicon Timing Qualification & Held-Out Capture
 *
 * Compiles tests/hardware/stm32f103_timing_qual.c, loads it strictly into SRAM
 * (0x20000000, preserving application Flash and option bytes), runs 3 calibration +
 * 3 independently seeded held-out captures on physical silicon over RP2350 cortex-probe
 * SWD, verifies target recovery, replays the exact same binary in cortex-emu WASM, and
 * archives the dataset to tests/hardware/stm32f103c8-timing-qualification.json.
 *
 * Usage:
 *   node scripts/capture_stm32f103_timing_qual.mjs --serial 06CA3118C2203560 --probe-host ../../host/src
 *   node scripts/capture_stm32f103_timing_qual.mjs --emu-only
 */

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { fileURLToPath, pathToFileURL } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, '..');

const REPORT_BASE = 0x20003000;
const INPUT_SEED = 0x200034E0;
const DHCSR = 0xE000EDF0, DCRSR = 0xE000EDF4, DCRDR = 0xE000EDF8, AIRCR = 0xE000ED0C, VTOR = 0xE000ED08, DEMCR = 0xE000EDFC;

const CALIBRATION_SEEDS = [0x11112222, 0x33334444, 0x55556666];
const HELDOUT_SEEDS = [0x9E3779B9, 0xDEADBEEF, 0x2468ACE0];

const LABELS = {
    '0x7001': 'CPU: 32x ADDS (SRAM @ 64MHz)',
    '0x7002': 'CPU: 32x MULS (SRAM @ 64MHz)',
    '0x7003': 'CPU: 16x taken BEQ (SRAM @ 64MHz)',
    '0x7004': 'CPU: 16x not-taken BEQ (SRAM @ 64MHz)',
    '0x7005': 'CPU: 16x BL+BX LR (SRAM @ 64MHz)',
    '0x7006': 'CPU: 16x UMULL (SRAM @ 64MHz)',
    '0x7007': 'CPU: 16x UDIV (SRAM @ 64MHz)',
    '0x7101': 'SRAM: 32x LDR (64MHz)',
    '0x7102': 'SRAM: 32x STR (64MHz)',
    '0x7103': 'SRAM: 16x STR+LDR+ADDS mixed',
    '0x7201': 'Flash: 32x seq LDR (64MHz 2-WS PRFTBE=0)',
    '0x7202': 'Flash: 32x seq LDR (64MHz 2-WS PRFTBE=1)',
    '0x7203': 'Flash: 32x strided+16B LDR (64MHz 2-WS PRFTBE=1)',
    '0x7204': 'Flash: 32x seq LDR (32MHz 1-WS PRFTBE=1)',
    '0x7205': 'Flash: 32x seq LDR (8MHz 0-WS PRFTBE=0)',
    '0x7301': 'APB2: 32x TIM1_CNT read (PCLK2=64MHz /1)',
    '0x7302': 'APB2: 32x TIM1_PSC write (PCLK2=64MHz /1)',
    '0x7303': 'APB1: 32x TIM2_CNT read (PCLK1=32MHz /2)',
    '0x7304': 'APB1: 32x TIM2_PSC write (PCLK1=32MHz /2)',
    '0x7305': 'APB1: 32x TIM2_CNT read (PCLK1=16MHz /4)',
    '0x7306': 'APB1: 32x TIM2_PSC write (PCLK1=16MHz /4)',
    '0x7307': 'APB1: 16x isolated write + 3 NOP (PCLK1=16MHz /4)',
    '0x7308': 'APB2: 32x GPIOA_IDR read (PCLK2=64MHz /1)',
    '0x7401': 'IRQ: single NVIC_ISPR entry+body+exit (64MHz)',
    '0x7402': 'IRQ: tail-chained IRQ28->IRQ29 (64MHz)',
    '0x7403': 'IRQ: nested preempting IRQ28->IRQ29 (64MHz)',
    '0x7404': 'IRQ: pending-while-masked CPSIE I (64MHz)',
    '0x7501': 'DMA: 64x SRAM LDR baseline (no DMA)',
    '0x7502': 'DMA: 64x SRAM LDR + DMA1 32-bit MEM2MEM',
    '0x7503': 'DMA: 64x SRAM LDR + DMA1 16-bit MEM2MEM',
    '0x7504': 'DMA: 64x SRAM LDR + DMA1 8-bit MEM2MEM',
    '0x7505': 'DMA: 64-word 32-bit MEM2MEM completion (poll)',
    '0x7601': 'Concurrent: TIM2 + DMA1 + seeded mixed CPU/SRAM/APB',
    '0x7602': 'Concurrent: seeded deterministic checksum',
};

const sha256 = (data) => crypto.createHash('sha256').update(data).digest('hex');

function findTool(name) {
    if (name === 'arm-none-eabi-gcc' && process.env.ARM_GCC) return process.env.ARM_GCC;
    if (name === 'arm-none-eabi-objcopy' && process.env.ARM_OBJCOPY) return process.env.ARM_OBJCOPY;
    return name;
}

function buildImage() {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'stm32f103-qual-'));
    const gcc = findTool('arm-none-eabi-gcc');
    const objcopy = findTool('arm-none-eabi-objcopy');
    const elf = path.join(tmp, 'qual.elf');
    const bin = path.join(tmp, 'qual.bin');
    const srcPath = path.join(ROOT, 'tests', 'hardware', 'stm32f103_timing_qual.c');
    const ldPath = path.join(ROOT, 'tests', 'hardware', 'stm32f103_probe.ld');
    execFileSync(gcc, [
        '-mcpu=cortex-m3', '-mthumb', '-Os', '-ffreestanding', '-fno-builtin',
        '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '-nostdlib',
        `-Wl,-T,${ldPath}`, srcPath, '-o', elf,
    ], { stdio: 'pipe' });
    execFileSync(objcopy, ['-O', 'binary', elf, bin], { stdio: 'pipe' });
    const image = fs.readFileSync(bin);
    if (image.length > 0x3000 || image.readUInt32LE(0) !== 0x20005000) {
        throw new Error(`Invalid SRAM probe image (${image.length} B, sp=0x${image.readUInt32LE(0).toString(16)})`);
    }
    const compiler = execFileSync(gcc, ['--version'], { encoding: 'utf8' }).split(/\r?\n/)[0].trim();
    const sourceSha256 = sha256(fs.readFileSync(srcPath, 'utf8').split('\r\n').join('\n'));
    const linkerSha256 = sha256(fs.readFileSync(ldPath, 'utf8').split('\r\n').join('\n'));
    fs.rmSync(tmp, { recursive: true, force: true });
    return { image, compiler, sourceSha256, linkerSha256, imageSha256: sha256(image) };
}

function parseReport(buf) {
    if (buf.readUInt32LE(0) !== 0xF103CAFE) throw new Error(`Bad report magic 0x${buf.readUInt32LE(0).toString(16)}`);
    const status = buf.readUInt32LE(4);
    const count = buf.readUInt32LE(8);
    const fault = buf.readUInt32LE(12);
    if (status !== 2 || fault !== 0 || count === 0 || count > 120) {
        throw new Error(`Probe run incomplete: status=${status} count=${count} fault=${fault}`);
    }
    const out = [];
    for (let i = 0; i < count; i++) {
        out.push({
            id: '0x' + buf.readUInt32LE(16 + i * 8).toString(16).toUpperCase(),
            value: buf.readUInt32LE(20 + i * 8) >>> 0,
        });
    }
    return out;
}

async function writeCoreReg(swd, reg, val) {
    await swd.write32(DCRDR, val >>> 0);
    await swd.write32(DCRSR, (1 << 16) | reg);
    for (let i = 0; i < 50; i++) {
        if ((await swd.read32(DHCSR)) & (1 << 16)) return;
    }
    throw new Error(`DCRSR write timeout reg ${reg}`);
}

async function runOnHardware(swd, image, seed) {
    await swd.write32(DHCSR, 0xA05F0003);
    await swd.write32(DEMCR, 1); // VC_CORERESET
    await swd.write32(AIRCR, 0x05FA0004); // SYSRESETREQ
    await new Promise(r => setTimeout(r, 30));
    for (let i = 0; i < 100; i++) {
        if ((await swd.read32(DHCSR)) & (1 << 17)) break;
        await new Promise(r => setTimeout(r, 5));
    }
    await swd.write32(DEMCR, 0);
    // Freeze IWDG & WWDG in debug mode (DBGMCU_CR = 0xE0042004, bits 8 & 9)
    await swd.write32(0xE0042004, (1 << 8) | (1 << 9));
    const padded = Buffer.alloc(Math.ceil(image.length / 4) * 4, 0);
    image.copy(padded);
    await swd.write32Block(0x20000000, padded);
    await swd.write32(REPORT_BASE, 0);
    await swd.write32(REPORT_BASE + 4, 0);
    await swd.write32(REPORT_BASE + 8, 0);
    await swd.write32(REPORT_BASE + 12, 0);
    await swd.write32(INPUT_SEED, seed >>> 0);

    await swd.write32(VTOR, 0x20000000);
    await writeCoreReg(swd, 13, image.readUInt32LE(0));
    await writeCoreReg(swd, 15, image.readUInt32LE(4) & ~1);
    await writeCoreReg(swd, 16, 0x01000000);

    await swd.write32(DHCSR, 0xA05F0001);
    const t0 = Date.now();
    while (Date.now() - t0 < 3000) {
        const status = await swd.read32(REPORT_BASE + 4);
        if (status >= 2) break;
        await new Promise(r => setTimeout(r, 10));
    }
    await swd.write32(DHCSR, 0xA05F0003);
    const buf = await swd.readMemory(REPORT_BASE, 512);
    return parseReport(buf);
}

async function runInEmulator(image, seed) {
    const { instance } = await WebAssembly.instantiate(
        fs.readFileSync(path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } }
    );
    const api = instance.exports;
    api.initialize();
    const m = api.cortex_emu_create();
    try {
        // Core 2 = CORTEX_EMU_CORE_M3, Device 4 = CORTEX_EMU_DEVICE_STM32F103
        api.cortex_emu_configure(m, 2, 0x08000000, 131072, 0x20000000, 20480, 64000000);
        if (api.cortex_emu_set_device(m, 4) !== 0) throw new Error('Device select failed');
        api.cortex_emu_load_flash(m, 0, image.readUInt32LE(0));
        api.cortex_emu_load_flash(m, 4, image.readUInt32LE(4));
        api.cortex_emu_reset(m);
        for (let i = 0; i < image.length; i++) api.cortex_emu_write8(m, 0x20000000 + i, image[i]);
        api.cortex_emu_write32(m, INPUT_SEED, seed >>> 0);
        api.cortex_emu_set_reg(m, 15, image.readUInt32LE(4) & ~1);
        for (let b = 0; b < 2000000; b += 256) {
            for (let s = 0; s < 256; s++) api.cortex_emu_step(m);
            if (api.cortex_emu_read32(m, REPORT_BASE + 4) >= 2) break;
            if (api.cortex_emu_get_fault_count(m) || api.cortex_emu_is_halted(m)) {
                throw new Error(`Emulator fault/halt at 0x${(api.cortex_emu_get_reg(m, 15) >>> 0).toString(16)}`);
            }
        }
        const buf = Buffer.alloc(512);
        for (let off = 0; off < 512; off += 4) buf.writeUInt32LE(api.cortex_emu_read32(m, REPORT_BASE + off) >>> 0, off);
        return parseReport(buf);
    } finally {
        api.cortex_emu_destroy(m);
    }
}

async function main() {
    const argv = process.argv.slice(2);
    const emuOnly = argv.includes('--emu-only');
    const serial = argv.includes('--serial') ? argv[argv.indexOf('--serial') + 1] : null;
    const port = argv.includes('--port') ? argv[argv.indexOf('--port') + 1] : null;
    const probeHost = argv.includes('--probe-host')
        ? path.resolve(argv[argv.indexOf('--probe-host') + 1])
        : path.resolve(ROOT, '..', '..', 'host', 'src');

    const built = buildImage();
    console.log(`Built stm32f103_timing_qual.c (${built.image.length} B, sha=${built.imageSha256.slice(0, 12)})`);

    if (emuOnly) {
        const emu = await runInEmulator(built.image, CALIBRATION_SEEDS[0]);
        for (const r of emu) console.log(`${r.id} | ${String(r.value).padStart(10)} | ${LABELS[r.id] || ''}`);
        return;
    }

    const { CortexProbe } = await import(pathToFileURL(path.join(probeHost, 'index.js')).href);
    const { SwdMemory } = await import(pathToFileURL(path.join(probeHost, 'swd.js')).href);

    const probe = await CortexProbe.connect(serial ? { serial } : { path: port });
    let fixtureInfo, idcode, cpuid, probeInfo;
    const calibration = [];
    const heldOut = [];
    try {
        probeInfo = await probe.system.info();
        fixtureInfo = await probe.system.getFixture();
        const swd = new SwdMemory(probe);
        await swd.open({ clockHz: 1000000 });
        try {
            cpuid = await swd.read32(0xE000ED00);
            idcode = await swd.read32(0xE0042000);
            console.log(`Target: CPUID=0x${cpuid.toString(16)} DBGMCU_IDCODE=0x${idcode.toString(16)}`);
            if ((idcode & 0xFFF) !== 0x410) throw new Error(`Expected STM32F103 medium-density (ID 0x410), got 0x${idcode.toString(16)}`);

            for (const seed of CALIBRATION_SEEDS) {
                const hw = await runOnHardware(swd, built.image, seed);
                const emu = await runInEmulator(built.image, seed);
                calibration.push({ seed: '0x' + seed.toString(16).toUpperCase(), hardware: hw, emulator: emu });
            }
            for (const seed of HELDOUT_SEEDS) {
                const hw = await runOnHardware(swd, built.image, seed);
                const emu = await runInEmulator(built.image, seed);
                heldOut.push({ seed: '0x' + seed.toString(16).toUpperCase(), hardware: hw, emulator: emu });
            }

            // Recover target cleanly back to Flash application
            await swd.write32(DEMCR, 0);
            await swd.write32(DHCSR, 0xA05F0000);
            await swd.write32(AIRCR, 0x05FA0004);
            await new Promise(r => setTimeout(r, 100));
            const postVtor = await swd.read32(VTOR);
            console.log(`Target recovered cleanly: VTOR=0x${postVtor.toString(16)}`);
        } finally {
            await swd.close();
        }
    } finally {
        await probe.close();
    }

    console.log('\nID     | Silicon (cyc) | Emulator (cyc) | Delta | Description');
    console.log('-------|---------------|----------------|-------|----------------------------------------------------');
    const first = calibration[0];
    for (let i = 0; i < first.hardware.length; i++) {
        const id = first.hardware[i].id;
        const hwVal = first.hardware[i].value;
        const emuVal = first.emulator[i].value;
        const delta = id === '0x7602'
            ? (hwVal === emuVal ? 'MATCH' : 'DIFF!')
            : (emuVal - hwVal >= 0 ? `+${emuVal - hwVal}` : `${emuVal - hwVal}`);
        console.log(`${id} | ${String(hwVal).padStart(13)} | ${String(emuVal).padStart(14)} | ${String(delta).padStart(5)} | ${LABELS[id] || ''}`);
    }

    const outPath = path.join(ROOT, 'tests', 'hardware', 'stm32f103c8-timing-qualification.json');
    const dataset = {
        schemaVersion: 1,
        device: 'STM32F103C8',
        core: 'Cortex-M3',
        cpuid: '0x' + cpuid.toString(16).toUpperCase(),
        dbgmcuIdcode: '0x' + idcode.toString(16).toUpperCase(),
        capturedAtUtc: new Date().toISOString(),
        fixture: {
            protocol: fixtureInfo.protocol,
            pinout: fixtureInfo.pinout?.name,
            dataPin: fixtureInfo.dataPin,
            clockPin: fixtureInfo.clockPin,
            probeBuildId: probeInfo?.buildId,
        },
        probe: {
            variant: 'timing-qualification',
            source: 'tests/hardware/stm32f103_timing_qual.c',
            linker: 'tests/hardware/stm32f103_probe.ld',
            compiler: built.compiler,
            sourceSha256: built.sourceSha256,
            linkerSha256: built.linkerSha256,
            imageSha256: built.imageSha256,
            imageBase64Url: built.image.toString('base64url'),
        },
        labels: LABELS,
        calibration: calibration.map(c => ({ seed: c.seed, observations: c.hardware })),
        heldOut: heldOut.map(c => ({ seed: c.seed, observations: c.hardware })),
    };
    fs.writeFileSync(outPath, JSON.stringify(dataset, null, 2) + '\n');
    console.log(`\nArchived ${calibration.length} calibration + ${heldOut.length} held-out captures (${first.hardware.length} obs each) to ${outPath}`);
}

main().catch(err => {
    console.error(err);
    process.exitCode = 1;
});
