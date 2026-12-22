#!/usr/bin/env node
/**
 * SRAM-resident MM32F0010A1T 48 MHz Silicon Timing Qualification & Held-Out Capture
 *
 * Compiles tests/hardware/mm32f0010_timing_qual.c, loads it strictly into SRAM
 * (0x20000000, preserving application Flash and bootloader), runs repeated
 * captures for 3 calibration seeds and 3 independently seeded held-out seeds on
 * physical MM32F0010A1T silicon over RP2350 cortex-probe SWD, verifies target
 * recovery, replays the exact same binary in cortex-emu WASM, and archives the
 * dataset to tests/hardware/mm32f0010-timing-qualification.json.
 *
 * Usage:
 *   node libs/cortex-emu/scripts/capture_mm32f0010_timing_qual.mjs --port COM8
 */

import fs from 'node:fs';
import os from 'node:os';
import path from 'node:path';
import crypto from 'node:crypto';
import { execFileSync } from 'node:child_process';
import { fileURLToPath, pathToFileURL } from 'node:url';

const __dirname = path.dirname(fileURLToPath(import.meta.url));
const ROOT = path.resolve(__dirname, '..');

const REPORT_BASE = 0x20000700;
const INPUT_SEED  = 0x2000078C;
const DHCSR = 0xE000EDF0, DCRSR = 0xE000EDF4, DCRDR = 0xE000EDF8, DEMCR = 0xE000EDFC, AIRCR = 0xE000ED0C;

const CALIBRATION_SEEDS = [0x11112222, 0x33334444, 0x55556666];
const HELDOUT_SEEDS     = [0x9E3779B9, 0xDEADBEEF, 0x2468ACE0];

const IDS = [
    '0x7001', '0x7002', '0x7003', '0x7004', '0x7005',
    '0x7101', '0x7102', '0x7103',
    '0x7201', '0x7202', '0x7203',
    '0x7301', '0x7302', '0x7303', '0x7304', '0x7305', '0x7306', '0x7307', '0x7308',
    '0x7401', '0x7402', '0x7403', '0x7404',
    '0x7601', '0x7602',
];

const LABELS = {
    '0x7001': 'CPU: 8x ADDS (SRAM @ 48MHz)',
    '0x7002': 'CPU: 8x MULS (SRAM @ 48MHz)',
    '0x7003': 'CPU: 8x taken BEQ (SRAM @ 48MHz)',
    '0x7004': 'CPU: 8x not-taken BEQ (SRAM @ 48MHz)',
    '0x7005': 'CPU: 16x BL+BX LR (SRAM @ 48MHz)',
    '0x7101': 'SRAM: 8x LDR (48MHz)',
    '0x7102': 'SRAM: 8x STR (48MHz)',
    '0x7103': 'SRAM: 8x STR+LDR+ADDS mixed',
    '0x7201': 'Flash: 8x seq LDR (48MHz 1-WS)',
    '0x7202': 'Flash: 16x strided+16B LDR (48MHz 1-WS)',
    '0x7203': 'Flash: 8x seq LDR (8MHz 0-WS)',
    '0x7301': 'APB1: 8x TIM3_CNT read (PCLK=48MHz /1)',
    '0x7302': 'APB1: 8x TIM3_PSC write (PCLK=48MHz /1)',
    '0x7303': 'APB1: 8x TIM3_CNT read (PCLK=24MHz /2)',
    '0x7304': 'APB1: 8x TIM3_PSC write (PCLK=24MHz /2)',
    '0x7305': 'APB1: 8x TIM3_CNT read (PCLK=12MHz /4)',
    '0x7306': 'APB1: 8x TIM3_PSC write (PCLK=12MHz /4)',
    '0x7307': 'APB1: 8x isolated write + 3 NOP (PCLK=12MHz /4)',
    '0x7308': 'AHB: 8x GPIOA_IDR read (48MHz)',
    '0x7401': 'IRQ: single NVIC_ISPR entry+body+exit (48MHz)',
    '0x7402': 'IRQ: tail-chained IRQ0->IRQ1 (48MHz)',
    '0x7403': 'IRQ: nested preempting IRQ0->IRQ1 (48MHz)',
    '0x7404': 'IRQ: pending-while-masked CPSIE I (48MHz)',
    '0x7601': 'Mixed: seeded CPU+SRAM+APB1+Flash workload (48MHz)',
    '0x7602': 'Mixed: seeded deterministic checksum',
};

const DEFAULT_ARM_BIN =
    'C:\\ST\\STM32CubeIDE_1.18.0\\STM32CubeIDE\\plugins\\com.st.stm32cube.ide.mcu.externaltools.gnu-tools-for-stm32.13.3.rel1.win32_1.0.0.202411081344\\tools\\bin';

const sha256 = (data) => crypto.createHash('sha256').update(data).digest('hex');

function findTool(name) {
    if (name === 'arm-none-eabi-gcc' && process.env.ARM_GCC) return process.env.ARM_GCC;
    if (name === 'arm-none-eabi-objcopy' && process.env.ARM_OBJCOPY) return process.env.ARM_OBJCOPY;
    const exe = process.platform === 'win32' ? `${name}.exe` : name;
    const candidate = path.join(DEFAULT_ARM_BIN, exe);
    return fs.existsSync(candidate) ? candidate : name;
}

function buildImage() {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'mm32-qual-'));
    const gcc = findTool('arm-none-eabi-gcc');
    const objcopy = findTool('arm-none-eabi-objcopy');
    const elf = path.join(tmp, 'qual.elf');
    const bin = path.join(tmp, 'qual.bin');
    const srcPath = path.join(ROOT, 'tests', 'hardware', 'mm32f0010_timing_qual.c');
    const ldPath = path.join(ROOT, 'tests', 'hardware', 'mm32f0010_probe.ld');
    execFileSync(gcc, [
        '-mcpu=cortex-m0', '-mthumb', '-Os', '-ffreestanding', '-fno-builtin',
        '-fno-unwind-tables', '-fno-asynchronous-unwind-tables', '-nostdlib',
        `-Wl,-T,${ldPath}`, srcPath, '-o', elf,
    ], { stdio: 'inherit' });
    execFileSync(objcopy, ['-O', 'binary', elf, bin], { stdio: 'inherit' });
    const image = fs.readFileSync(bin);
    if (image.length > 0x0700 || image.readUInt32LE(0) !== 0x20000800) {
        throw new Error(`Invalid SRAM probe image (${image.length} B, sp=0x${image.readUInt32LE(0).toString(16)})`);
    }
    const compiler = execFileSync(gcc, ['--version'], { encoding: 'utf8' }).split(/\r?\n/)[0].trim();
    const sourceSha256 = sha256(fs.readFileSync(srcPath, 'utf8').replace(/\r\n/g, '\n'));
    const linkerSha256 = sha256(fs.readFileSync(ldPath, 'utf8').replace(/\r\n/g, '\n'));
    fs.rmSync(tmp, { recursive: true, force: true });
    return { image, compiler, sourceSha256, linkerSha256, imageSha256: sha256(image) };
}

function parseReport(buf) {
    if (buf.readUInt32LE(0) !== 0x0010CAFE) throw new Error(`Bad report magic: 0x${buf.readUInt32LE(0).toString(16)}`);
    const status = buf.readUInt32LE(4);
    const count = buf.readUInt32LE(8);
    const fault = buf.readUInt32LE(12);
    if (status !== 2 || fault !== 0 || count !== IDS.length) {
        throw new Error(`Probe run incomplete: status=${status} count=${count} fault=${fault}`);
    }
    const out = [];
    for (let i = 0; i < count; i++) {
        out.push({
            id: IDS[i],
            value: buf.readUInt32LE(16 + i * 4) >>> 0,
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
    await swd.write32(AIRCR, 0x05FA0004);
    await new Promise(r => setTimeout(r, 30));
    for (let i = 0; i < 100; i++) {
        if ((await swd.read32(DHCSR)) & (1 << 17)) break;
        await new Promise(r => setTimeout(r, 5));
    }
    await swd.write32(DEMCR, 0);

    const padded = Buffer.alloc(Math.ceil(image.length / 4) * 4, 0);
    image.copy(padded);
    await swd.write32Block(0x20000000, padded);

    await swd.write32(REPORT_BASE, 0);
    await swd.write32(REPORT_BASE + 4, 0);
    await swd.write32(REPORT_BASE + 8, 0);
    await swd.write32(REPORT_BASE + 12, 0);
    await swd.write32(INPUT_SEED, seed >>> 0);

    await writeCoreReg(swd, 13, image.readUInt32LE(0));
    await writeCoreReg(swd, 15, image.readUInt32LE(4) & ~1);
    await writeCoreReg(swd, 16, 0x01000000);
    await writeCoreReg(swd, 20, 1); // PRIMASK=1

    await swd.write32(DHCSR, 0xA05F0001);
    const t0 = Date.now();
    while (Date.now() - t0 < 2000) {
        const status = await swd.read32(REPORT_BASE + 4);
        if (status >= 2) break;
        await new Promise(r => setTimeout(r, 10));
    }
    await swd.write32(DHCSR, 0xA05F0003);
    const buf = await swd.readMemory(REPORT_BASE, 140);
    return parseReport(buf);
}

async function runInEmulator(image, flashWords, seed) {
    const { instance } = await WebAssembly.instantiate(
        fs.readFileSync(path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm')),
        { env: { cortex_emu_custom_v1: () => 0 } }
    );
    const api = instance.exports;
    api.initialize();
    const m = api.cortex_emu_create();
    try {
        api.cortex_emu_configure(m, 0, 0x08000000, 16384, 0x20000000, 2048, 8000000);
        if (api.cortex_emu_set_device(m, 3) !== 0) throw new Error('MM32F0010 device select failed');
        for (let off = 0; off < flashWords.length; off += 4) {
            api.cortex_emu_load_flash(m, off, flashWords.readUInt32LE(off));
        }
        api.cortex_emu_reset(m);
        for (let i = 0; i < image.length; i++) api.cortex_emu_write8(m, 0x20000000 + i, image[i]);
        api.cortex_emu_write32(m, INPUT_SEED, seed >>> 0);
        api.cortex_emu_set_reg(m, 13, image.readUInt32LE(0));
        api.cortex_emu_set_reg(m, 15, image.readUInt32LE(4) & ~1);
        for (let b = 0; b < 2000000; b += 256) {
            for (let s = 0; s < 256; s++) api.cortex_emu_step(m);
            if (api.cortex_emu_read32(m, REPORT_BASE + 4) >= 2) break;
            if (api.cortex_emu_get_fault_count(m) || api.cortex_emu_is_halted(m)) {
                throw new Error(`Emulator fault/halt at 0x${(api.cortex_emu_get_reg(m, 15) >>> 0).toString(16)}`);
            }
        }
        const buf = Buffer.alloc(140);
        for (let off = 0; off < 140; off += 4) buf.writeUInt32LE(api.cortex_emu_read32(m, REPORT_BASE + off) >>> 0, off);
        return parseReport(buf);
    } finally {
        api.cortex_emu_destroy(m);
    }
}

async function main() {
    const argv = process.argv.slice(2);
    const port = argv.includes('--port') ? argv[argv.indexOf('--port') + 1] : 'COM8';
    const probeHost = argv.includes('--probe-host')
        ? path.resolve(argv[argv.indexOf('--probe-host') + 1])
        : path.resolve(ROOT, '..', 'cortex-probe', 'host', 'src');

    const { CortexProbe } = await import(pathToFileURL(path.join(probeHost, 'index.js')).href);
    const { SwdMemory } = await import(pathToFileURL(path.join(probeHost, 'swd.js')).href);

    const built = buildImage();
    console.log(`Built mm32f0010_timing_qual.c (${built.image.length} B, sha=${built.imageSha256.slice(0, 12)})`);

    const probe = await CortexProbe.connect({ path: port });
    let fixtureInfo, devid, cpuid, flashHead;
    const calibration = [];
    const heldOut = [];
    try {
        fixtureInfo = await probe.system.getFixture();
        const swd = new SwdMemory(probe);
        await swd.open({ clockHz: 250000 });
        try {
            cpuid = (await swd.read32(0xE000ED00)) >>> 0;
            devid = (await swd.read32(0x40013400)) >>> 0;
            console.log(`Target: CPUID=0x${cpuid.toString(16)} DEVID=0x${devid.toString(16)}`);
            if (cpuid !== 0x410CC200 || devid !== 0x8C4350D1) throw new Error('Expected MM32F0010A1T');

            // Read first 512 bytes of target Flash so emulator sees identical Flash words for checksum
            flashHead = await swd.readMemory(0x08000000, 512);

            for (const seed of CALIBRATION_SEEDS) {
                const hw = await runOnHardware(swd, built.image, seed);
                const emu = await runInEmulator(built.image, flashHead, seed);
                calibration.push({ seed: '0x' + seed.toString(16).toUpperCase(), hardware: hw, emulator: emu });
            }
            for (const seed of HELDOUT_SEEDS) {
                const hw = await runOnHardware(swd, built.image, seed);
                const emu = await runInEmulator(built.image, flashHead, seed);
                heldOut.push({ seed: '0x' + seed.toString(16).toUpperCase(), hardware: hw, emulator: emu });
            }

            // Recover target cleanly back to Flash application
            await swd.write32(DHCSR, 0xA05F0000);
            await swd.write32(AIRCR, 0x05FA0004);
            await new Promise(r => setTimeout(r, 150));
            console.log('Target recovered cleanly back to Flash.');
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

    const outPath = path.join(ROOT, 'tests', 'hardware', 'mm32f0010-timing-qualification.json');
    const dataset = {
        schemaVersion: 1,
        device: 'MM32F0010A1T',
        core: 'Cortex-M0',
        cpuid: '0x' + cpuid.toString(16).toUpperCase(),
        devid: '0x' + devid.toString(16).toUpperCase(),
        capturedAtUtc: new Date().toISOString(),
        fixture: { protocol: fixtureInfo.protocol, pinout: fixtureInfo.pinout?.name, dataPin: fixtureInfo.dataPin, clockPin: fixtureInfo.clockPin },
        probe: {
            variant: 'timing-qualification',
            source: 'tests/hardware/mm32f0010_timing_qual.c',
            linker: 'tests/hardware/mm32f0010_probe.ld',
            compiler: built.compiler,
            sourceSha256: built.sourceSha256,
            linkerSha256: built.linkerSha256,
            imageSha256: built.imageSha256,
            imageBase64: built.image.toString('base64'),
            flashHeadBase64: flashHead.toString('base64'),
        },
        labels: LABELS,
        calibration: calibration.map(c => ({ seed: c.seed, observations: c.hardware })),
        heldOut: heldOut.map(c => ({ seed: c.seed, observations: c.hardware })),
    };
    fs.writeFileSync(outPath, JSON.stringify(dataset, null, 2) + '\n');
    console.log(`\nArchived ${outPath} (${calibration.length} calibration + ${heldOut.length} held-out seeds, ${first.hardware.length * 6} total observations).`);
}

main().catch(err => {
    console.error(err);
    process.exitCode = 1;
});
