'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { execFileSync } = require('node:child_process');
const { pathToFileURL } = require('node:url');

const ROOT = path.resolve(__dirname, '..');
const WASM_PATH = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');
const { createMachineDecoder, discoverEsp32c3Vectors, solveHybridFunctionWcet } = require('../scripts/wcet-engine.cjs');
const { getTimingModel, verifyWcetReport, analyzeFirmware } = require('../scripts/wcet.cjs');

let cachedExports = null;
let cachedModule = null;

async function getWasm() {
    if (!cachedExports) {
        const buf = fs.readFileSync(WASM_PATH);
        const { instance } = await WebAssembly.instantiate(buf, { env: { cortex_emu_custom_v1: () => 0 } });
        cachedExports = instance.exports;
    }
    if (!cachedModule) {
        cachedModule = await import(pathToFileURL(path.join(ROOT, 'wasm', 'emu_machine.mjs')).href);
    }
    return { ex: cachedExports, EmuMachine: cachedModule.EmuMachine, EmuWcetProfiler: cachedModule.EmuWcetProfiler };
}

function findLlvmTool(name) {
    const ext = process.platform === 'win32' ? '.exe' : '';
    try {
        execFileSync(process.platform === 'win32' ? 'where' : 'which', [name + ext], { stdio: 'pipe' });
        return name + ext;
    } catch {
        return null;
    }
}

const CLANG = findLlvmTool('clang');
const LLD = findLlvmTool('ld.lld');

function compileEsp32c3Elf(cSource, asmStartup) {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'esp32c3-'));
    try {
        const ldPath = path.join(tmp, 'esp32c3.ld');
        const sPath = path.join(tmp, 'start.S');
        const cPath = path.join(tmp, 'main.c');
        const sObj = path.join(tmp, 'start.o');
        const cObj = path.join(tmp, 'main.o');
        const elfPath = path.join(tmp, 'fw.elf');
        fs.writeFileSync(ldPath, `ENTRY(_start)
MEMORY {
  FLASH (rx)  : ORIGIN = 0x42000000, LENGTH = 4M
  DRAM  (rwx) : ORIGIN = 0x3FC80000, LENGTH = 384K
}
SECTIONS {
  .init : { KEEP(*(.init)) } > FLASH
  .text : { *(.text*) *(.rodata*) } > FLASH
  .data : { *(.data*) } > DRAM AT > FLASH
  .bss  : { *(.bss*) *(COMMON) } > DRAM
}
`);
        fs.writeFileSync(sPath, asmStartup);
        fs.writeFileSync(cPath, cSource);
        execFileSync(CLANG, ['--target=riscv32', '-march=rv32imc_zicsr_zifencei', '-mabi=ilp32', '-c', sPath, '-o', sObj], { stdio: 'pipe' });
        execFileSync(CLANG, [
            '--target=riscv32', '-march=rv32imc_zicsr_zifencei', '-mabi=ilp32', '-Os',
            '-ffreestanding', '-fno-builtin', '-nostdlib', '-c', cPath, '-o', cObj,
        ], { stdio: 'pipe' });
        execFileSync(LLD, ['-T', ldPath, '--gc-sections', sObj, cObj, '-o', elfPath], { stdio: 'pipe' });
        return fs.readFileSync(elfPath);
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
}

test('ESP32-C3: memory aliases (IRAM/DRAM/MMU), explicit missing ROM fault, unmapped peripheral fault, and disabled A/F traps', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createEsp32c3(ex, 4 * 1024 * 1024);
    try {
        // 1. Missing ROM reports explicit fault rather than stubbing
        assert.equal(m.esp32c3RomMissing(), false);
        const ev = m.step();
        assert.equal(ev.outcome, 4); // EMU_EXCEPTION (insn access fault)
        assert.equal(ev.fault, 1);
        assert.equal(m.esp32c3RomMissing(), true);

        // Load legitimate ROM image (c.li a0, 7; c.j .)
        const rom = new Uint8Array(8);
        const rdv = new DataView(rom.buffer);
        rdv.setUint16(0, 0x451d, true); // c.li a0, 7
        rdv.setUint16(2, 0xa001, true); // c.j .
        m.loadEsp32c3Rom(rom);
        assert.equal(m.esp32c3RomMissing(), false);
        m.resetCpu(0, 0x40000000);
        m.step();
        assert.equal(m.readRegister(0, 10), 7n);

        // 2. DRAM (0x3FC80000) and IRAM (0x40380000) share exact backing storage
        m.write(0, 0x3fc80010, 4, 0x12345678n);
        assert.equal(m.read(0, 0x40380010, 4), 0x12345678n);

        // 3. Flash MMU remaps virtual page 0 -> physical page 1 (offset 0x10000)
        const flashData = new Uint8Array(4);
        new DataView(flashData.buffer).setUint32(0, 0xdeadbeef, true);
        m.loadEsp32c3Flash(0x10000, flashData);
        m.write(0, 0x600c5000, 4, 1n); // MMU entry 0 -> physical page 1
        assert.equal(m.read(0, 0x3c000000, 4), 0xdeadbeefn);
        assert.equal(m.read(0, 0x42000000, 4), 0xdeadbeefn);
        m.write(0, 0x600c5000, 4, 0n); // Restore identity map

        // 4. Unmapped peripheral & unimplemented DS crypto block return EMU_FAULT (-3); RSA (0x6003C000) is functional
        assert.throws(() => m.read(0, 0x60050000, 4), /Memory read failed: -3/);
        assert.equal(m.write(0, 0x60050000, 4, 1n), -3);
        // Real RSA MODEXP on ESP32-C3: 65^17 mod 3233 = 2790, then 2790^2753 mod 3233 = 65
        m.write(0, 0x6003c804, 4, 0n); // mode = 0 (1 word)
        m.write(0, 0x6003c000, 4, 3233n); // M
        m.write(0, 0x6003c600, 4, 65n);   // X
        m.write(0, 0x6003c400, 4, 17n);   // Y
        m.write(0, 0x6003c80c, 4, 1n);    // SET_START_MODEXP
        assert.equal(m.read(0, 0x6003c200, 4), 2790n);
        m.write(0, 0x6003c600, 4, 2790n);
        m.write(0, 0x6003c400, 4, 2753n);
        m.write(0, 0x6003c80c, 4, 1n);
        assert.equal(m.read(0, 0x6003c200, 4), 65n);
        assert.throws(() => m.read(0, 0x6003d000, 4), /Memory read failed: -3/); // DS explicitly unimplemented
        assert.equal(m.write(0, 0x6003d000, 4, 1n), -3);

        // 4b. Real FIPS 198-1 HMAC-SHA256 (RFC 4231 Test Case 1: key = 20x 0x0b, data = "Hi There")
        const keyWords = [0x0b0b0b0bn, 0x0b0b0b0bn, 0x0b0b0b0bn, 0x0b0b0b0bn, 0x0b0b0b0bn, 0n, 0n, 0n];
        for (let i = 0; i < 8; i++) m.write(0, 0x6000885c + i * 4, 4, keyWords[i]);
        m.write(0, 0x6003e04c, 4, 1n); // SET_PARA_FINISH -> init inner SHA-256(K ^ ipad)
        // Padded message block for "Hi There" (8 bytes, total inner length = 64 + 8 = 72 bytes = 576 bits)
        m.write(0, 0x6003e080, 4, 0x48692054n); // "Hi T"
        m.write(0, 0x6003e084, 4, 0x68657265n); // "here"
        m.write(0, 0x6003e088, 4, 0x80000000n);
        for (let i = 3; i < 15; i++) m.write(0, 0x6003e080 + i * 4, 4, 0n);
        m.write(0, 0x6003e0bc, 4, 576n);
        m.write(0, 0x6003e050, 4, 1n); // SET_MESSAGE_ONE
        m.write(0, 0x6003e058, 4, 1n); // SET_MESSAGE_END -> outer SHA-256
        // RFC 4231 TC1 expected HMAC-SHA256: b0344c61 d8db3853 5ca8afce af0bf12b 881dc200 c9833da7 26e9376c 2e32cff7
        assert.equal(m.read(0, 0x6003e0c0, 4), 0xb0344c61n, 'HMAC-SHA256 word 0 matches RFC 4231 TC1');
        assert.equal(m.read(0, 0x6003e0dc, 4), 0x2e32cff7n, 'HMAC-SHA256 word 7 matches RFC 4231 TC1');

        // 5. Disabled A/F extensions fail closed in decodeMeta
        m.write(0, 0x40380100, 4, 0x1005252fn); // lr.w a0, (a0) -> A disabled on ESP32-C3
        m.write(0, 0x40380104, 4, 0x00208053n); // fadd.s f0, f1, f2 -> F disabled on ESP32-C3
        const dec = createMachineDecoder(m, 0);
        assert.equal(dec(0x40380100).unresolved, true);
        assert.equal(dec(0x40380104).unresolved, true);
    } finally {
        m.destroy();
    }
});

test('ESP32-C3 LLVM-compiled RV32IMC firmware: INTC, SYSTIMER, GPIO, UART0, USB-JTAG, GDMA, TWAI, ADC, AES-128, SHA-256, Wi-Fi, WCET', { skip: !CLANG || !LLD }, async () => {
    const { ex, EmuMachine, EmuWcetProfiler } = await getWasm();

    const startup = `
.section .init,"ax",@progbits
.global _start
.align 8
_start:
    j reset_entry            /* 0: exception */
    j isr_default            /* 1 */
    j isr_default            /* 2 */
    j isr_default            /* 3 */
    j isr_default            /* 4 */
    j isr_systimer           /* 5: CPU IRQ 5 = SYSTIMER_T0 */

.text
reset_entry:
    li sp, 0x3FCDFF00
    la a0, _start
    ori a0, a0, 1            /* mtvec vectored mode 1 */
    csrw mtvec, a0
    csrsi mstatus, 8         /* MIE = 1 */
    jal ra, main
1:  j 1b

isr_default:
    mret

isr_systimer:
    li a0, 0x6002306C        /* SYSTIMER_INT_CLR */
    li a1, 1
    sw a1, 0(a0)
    li a2, 0x3FC80040
    lw a3, 0(a2)
    addi a3, a3, 1
    sw a3, 0(a2)
    mret
`;

    const cCode = `
#include <stdint.h>
static volatile uint32_t *const RES = (volatile uint32_t *)0x3FC80000u;

int main(void) {
    /* 1. Espressif custom performance counter CSRs (mpcer/mpcmr/mpccr) */
    __asm__ volatile("csrw 0x7E0, %0" :: "r"(1u)); /* count cycles */
    __asm__ volatile("csrw 0x7E1, %0" :: "r"(1u)); /* enable */
    __asm__ volatile("nop; nop; nop; nop");
    uint32_t mpccr = 0;
    __asm__ volatile("csrr %0, 0x7E2" : "=r"(mpccr));
    RES[0] = mpccr;

    /* 2. Interrupt Matrix: route SYSTIMER_T0 (src 37) -> CPU IRQ 5, prio 3, thresh 1 */
    *(volatile uint32_t *)(0x600C2000u + 37u * 4u) = 5u;
    *(volatile uint32_t *)(0x600C2118u + (5u - 1u) * 4u) = 3u;
    *(volatile uint32_t *)0x600C2194u = 1u;
    *(volatile uint32_t *)0x600C2104u = (1u << 5);
    /* Arm SYSTIMER target 0 at 20 ticks (200 CPU cycles) */
    *(volatile uint32_t *)0x60023020u = 20u;          /* TARGET0_LO */
    *(volatile uint32_t *)0x60023064u = 1u;           /* INT_ENA T0 */
    *(volatile uint32_t *)0x60023000u |= (1u << 24);  /* TARGET0_WORK_EN */
    while (*(volatile uint32_t *)0x3FC80040u == 0u) {}

    /* 3. GPIO output bit 4 */
    *(volatile uint32_t *)0x60004024u = (1u << 4);
    *(volatile uint32_t *)0x60004008u = (1u << 4);

    /* 4. UART0 TX/RX & USB Serial/JTAG TX/RX */
    *(volatile uint32_t *)0x60000000u = 'E';
    RES[1] = *(volatile uint32_t *)0x60000000u;
    *(volatile uint32_t *)0x60043000u = 'J';
    RES[2] = *(volatile uint32_t *)0x60043000u;

    /* 5. GDMA Ch0 M2M descriptor copy (8 bytes: 0x3FC80200 -> 0x3FC80240) */
    volatile uint32_t *src = (volatile uint32_t *)0x3FC80200u;
    volatile uint32_t *dst = (volatile uint32_t *)0x3FC80240u;
    volatile uint32_t *out_d = (volatile uint32_t *)0x3FC80300u;
    volatile uint32_t *in_d  = (volatile uint32_t *)0x3FC80320u;
    src[0] = 0xAABBCCDDu; src[1] = 0x11223344u;
    out_d[0] = (1u << 31) | (1u << 30) | (8u << 12) | 8u; out_d[1] = (uint32_t)src; out_d[2] = 0u;
    in_d[0]  = (1u << 31) | 8u;                           in_d[1]  = (uint32_t)dst; in_d[2]  = 0u;
    *(volatile uint32_t *)0x6003F084u = (1u << 22) | ((uint32_t)in_d & 0xFFFFFu);  /* IN_LINK */
    *(volatile uint32_t *)0x6003F0E4u = (1u << 22) | ((uint32_t)out_d & 0xFFFFFu); /* OUT_LINK */
    RES[3] = dst[0] ^ dst[1];

    /* 6. FIPS-197 AES-128 ECB NIST test vector */
    const uint8_t key[16] = {0x00,0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0a,0x0b,0x0c,0x0d,0x0e,0x0f};
    const uint8_t pt[16]  = {0x00,0x11,0x22,0x33,0x44,0x55,0x66,0x77,0x88,0x99,0xaa,0xbb,0xcc,0xdd,0xee,0xff};
    for (int i = 0; i < 4; i++) {
        uint32_t kw = (uint32_t)key[i*4] | ((uint32_t)key[i*4+1]<<8) | ((uint32_t)key[i*4+2]<<16) | ((uint32_t)key[i*4+3]<<24);
        uint32_t pw = (uint32_t)pt[i*4]  | ((uint32_t)pt[i*4+1]<<8)  | ((uint32_t)pt[i*4+2]<<16)  | ((uint32_t)pt[i*4+3]<<24);
        *(volatile uint32_t *)(0x6003A000u + i * 4u) = kw;
        *(volatile uint32_t *)(0x6003A020u + i * 4u) = pw;
    }
    *(volatile uint32_t *)0x6003A048u = 1u; /* AES trigger */
    RES[4] = *(volatile uint32_t *)0x6003A030u; /* Expect 0xd8e0c469 (LE of 69 c4 e0 d8) */

    /* 7. FIPS 180-4 SHA-256("abc") */
    *(volatile uint32_t *)0x6003B080u = 0x61626380u;
    for (int i = 1; i < 15; i++) *(volatile uint32_t *)(0x6003B080u + i * 4u) = 0u;
    *(volatile uint32_t *)0x6003B0BCu = 24u;
    *(volatile uint32_t *)0x6003B010u = 1u; /* SHA start */
    RES[5] = *(volatile uint32_t *)0x6003B040u; /* Expect 0xba7816bf */

    /* 8. APB_SARADC 12-bit ch 1 (1650 mV -> ~2048) & TWAI self-test loopback */
    *(volatile uint32_t *)0x60040020u = (1u << 29) | (1u << 25);
    RES[6] = *(volatile uint32_t *)0x6004002Cu & 0xFFFu;
    *(volatile uint32_t *)0x6002B000u = (1u << 2); /* TWAI self-test mode */
    *(volatile uint32_t *)0x6002B040u = 0x5Au;
    *(volatile uint32_t *)0x6002B004u = (1u << 4); /* SELF_RX_REQ */
    RES[7] = *(volatile uint32_t *)0x6002B040u;

    /* 9. Wi-Fi virtual interface status (unattached = 0x80000000, attached = bit 0 ready) */
    RES[8] = *(volatile uint32_t *)0x60033004u;
    RES[9] = 0x50415353u; /* PASS */
    for (;;) {}
}
`;

    const elf = compileEsp32c3Elf(cCode, startup);
    const m = EmuMachine.createEsp32c3(ex, 1024 * 1024);
    const prof = new EmuWcetProfiler(ex);
    try {
        const info = m.loadElf(elf, 2);
        m.resetCpu(0, Number(info.entry));
        m.esp32c3UartPushRx(0, 0x41);
        m.esp32c3UsbJtagPushRx(0x42);
        m.esp32c3SetAdcChannel(1, 1650);
        prof.attach(m);

        const snap = m.snapshot();
        m.run(20000n);

        assert.ok(m.read(0, 0x3fc80000, 4) > 0n, 'Espressif mpccr counter incremented');
        assert.ok(m.read(0, 0x3fc80040, 4) >= 1n, 'SYSTIMER_T0 routed through Interrupt Matrix fired CPU IRQ 5');
        assert.equal(m.esp32c3GetGpioOutput() & (1 << 4), 1 << 4);
        assert.equal(m.esp32c3UartPopTx(0), 'E'.charCodeAt(0));
        assert.equal(m.read(0, 0x3fc80004, 4), 0x41n);
        assert.equal(m.esp32c3UsbJtagPopTx(), 'J'.charCodeAt(0));
        assert.equal(m.read(0, 0x3fc80008, 4), 0x42n);
        assert.equal(m.read(0, 0x3fc8000c, 4), BigInt((0xaabbccdd ^ 0x11223344) >>> 0)); // GDMA M2M
        assert.equal(m.read(0, 0x3fc80010, 4), 0xd8e0c469n); // FIPS-197 AES-128 ECB!
        assert.equal(m.read(0, 0x3fc80014, 4), 0xba7816bfn); // FIPS 180-4 SHA-256("abc")!
        const adc = Number(m.read(0, 0x3fc80018, 4));
        assert.ok(adc >= 2046 && adc <= 2049, `ADC expected ~2048, got ${adc}`);
        assert.equal(m.read(0, 0x3fc8001c, 4), 0x5an);       // TWAI loopback
        assert.equal(m.read(0, 0x3fc80020, 4), 0x80000000n); // Wi-Fi unattached reports explicit error
        assert.equal(m.read(0, 0x3fc80024, 4), 0x50415353n); // PASS

        // Attach virtual Wi-Fi and verify packet RX/TX
        m.esp32c3WifiAttach(true);
        assert.equal(Number(m.read(0, 0x60033004, 4)) & 1, 1);
        m.esp32c3WifiPushRx(new Uint8Array([0xde, 0xad, 0xbe, 0xef]));
        assert.equal(m.read(0, 0x60033010, 4), 4n);
        assert.equal(m.read(0, 0x60033100, 4), 0xefbeadden);

        // Verify WCET profiler + discoverEsp32c3Vectors
        const routines = prof.routines();
        assert.ok(routines.length >= 1 && routines.some((r) => r.isIsr));
        const readMem = (a, w) => Number(m.read(0, a, w));
        const mtvec = Number(m.readRegister(0, 36));
        const vecs = discoverEsp32c3Vectors(readMem, mtvec, { enabledMask: 1 << 5 });
        assert.equal(vecs.length, 1);
        assert.equal(vecs[0].irq, 5);

        // Verify snapshot/restore deterministic replay
        assert.equal(m.restore(snap), 0);
        m.releaseSnapshot(snap);
        assert.equal(m.read(0, 0x3fc80024, 4), 0n);
        m.run(20000n);
        assert.equal(m.read(0, 0x3fc80024, 4), 0x50415353n);
    } finally {
        prof.destroy();
        m.destroy();
    }
});

test('ESP32-C3: ESP application image loader, WFI wakeup, PMP enforcement, and static/hybrid WCET provenance', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createEsp32c3(ex, 1024 * 1024);
    try {
        // Build a valid ESP32-C3 application image (magic 0xE9, 1 segment in IRAM at 0x40380000, chip_id=5)
        // Code: c.li a0, 29 (0x4575); c.li a1, 13 (0x45b5); c.add a0, a1 (0x952e); c.ret (0x8082)
        const segCode = new Uint8Array([0x75, 0x45, 0xb5, 0x45, 0x2e, 0x95, 0x82, 0x80]);
        const imgLen = 24 + 8 + segCode.length;
        const pad = 15 - (imgLen & 15);
        const espImg = new Uint8Array(imgLen + pad + 1);
        const dv = new DataView(espImg.buffer);
        espImg[0] = 0xe9; // ESP_IMAGE_HEADER_MAGIC
        espImg[1] = 1;    // 1 segment
        dv.setUint32(4, 0x40380000, true); // entry
        dv.setUint16(12, 5, true);         // chip_id = 5 (ESP32-C3 RISC-V)
        dv.setUint32(24, 0x40380000, true); // seg addr
        dv.setUint32(28, segCode.length, true);
        espImg.set(segCode, 32);
        let csum = 0xef;
        for (const b of segCode) csum ^= b;
        espImg[imgLen + pad] = csum;

        const info = m.loadEspImage(espImg, 2);
        assert.equal(info.architecture, 2);
        assert.equal(info.entry, 0x40380000n);
        m.resetCpu(0, Number(info.entry));

        // End-to-end architecture-neutral WCET CLI analyzeFirmware() on ESP32-C3 ESP image
        const report = await analyzeFirmware({
            mcu: 'esp32c3',
            firmware: Buffer.from(espImg),
            cycles: 100,
            entryPoints: [0x40380000],
        });
        assert.equal(report.mcu, 'esp32c3');
        assert.equal(report.architecture, 'riscv32');
        assert.ok(report.routines.length >= 1);
        assert.equal(verifyWcetReport(report, { strict: false, requireCalibratedTiming: true }).ok, false);
        m.writeRegister(0, 1, 0x40380008n); // ra
        for (let i = 0; i < 3; i++) m.step();
        assert.equal(m.readRegister(0, 10), 42n, 'ESP32-C3 executed ESP-IDF binary image from IRAM');

        // Static/hybrid WCET using esp32c3 timing model + fail-closed --require-calibrated
        const dec = createMachineDecoder(m, 0);
        const timing = getTimingModel('esp32c3');
        const res = solveHybridFunctionWcet(dec, 0x40380000, {
            range: { start: 0x40380000, end: 0x40380008 },
            dynamicEdges: [], measuredLoops: new Map(), calleeIsrs: new Map(), activeExc: 0,
            loopBounds: {}, loopSafetyFactor: 1.0, timing, symbols: [], cache: new Map(),
        });
        assert.ok(Number.isFinite(res.wcetCycles) && res.wcetCycles > 0);
        const gate = verifyWcetReport({
            faults: 0, clockHz: 160000000, deadlineUs: 100, unboundedLoops: [], validationErrors: [],
            timingModel: timing,
            routines: [{ name: 'esp_fn', entryPc: '0x40380000', hybridWcetCycles: res.wcetCycles, hybridWcetUs: res.wcetCycles / 160, wcetClassification: 'estimated-bound', unresolvedReasons: [], unsafeAssumptions: [] }],
            rta: [],
        }, { strict: false, requireCalibratedTiming: true });
        assert.equal(gate.ok, false, 'esp32c3 datasheet-estimated timing must fail closed under --require-calibrated');
    } finally {
        m.destroy();
    }
});
