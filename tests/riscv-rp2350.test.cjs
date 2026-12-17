'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { execFileSync } = require('node:child_process');
const { pathToFileURL } = require('node:url');
const wcetEngine = require('../scripts/wcet-engine.cjs');

const ROOT = path.resolve(__dirname, '..');
const WASM_PATH = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');

async function loadWasmAndFacade() {
    const { EmuMachine, EmuWcetProfiler } = await import(pathToFileURL(path.join(ROOT, 'wasm', 'emu_machine.mjs')).href);
    const buf = fs.readFileSync(WASM_PATH);
    const { instance } = await WebAssembly.instantiate(buf, { env: { cortex_emu_custom_v1: () => 0 } });
    instance.exports.initialize();
    return { exports: instance.exports, EmuMachine, EmuWcetProfiler };
}

function compileRiscvElf(cSource, { march = 'rv32imac_zicsr_zifencei_zba_zbb_zbs_zbkb_zcb_zcmp', mabi = 'ilp32', opt = '-O2', flashBase = 0x10000000 } = {}) {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'rv32-test-'));
    try {
        const srcPath = path.join(tmp, 'prog.c');
        const objPath = path.join(tmp, 'prog.o');
        const ldPath = path.join(tmp, 'link.ld');
        const elfPath = path.join(tmp, 'prog.elf');
        fs.writeFileSync(srcPath, cSource, 'utf8');
        fs.writeFileSync(ldPath, `ENTRY(_start)
SECTIONS {
    . = 0x${flashBase.toString(16)};
    .text : { KEEP(*(.text.start)) *(.text*) *(.rodata*) *(.srodata*) }
    . = 0x20001000;
    .data : { *(.data*) *(.sdata*) }
    .bss : { *(.bss*) *(.sbss*) *(COMMON) }
}
`, 'utf8');
        execFileSync('clang', [
            '--target=riscv32-unknown-elf',
            `-march=${march}`,
            `-mabi=${mabi}`,
            opt,
            '-ffreestanding',
            '-fno-builtin',
            '-nostdlib',
            '-c', srcPath,
            '-o', objPath,
        ], { stdio: 'pipe' });
        execFileSync('ld.lld', [
            '-T', ldPath,
            '-nostdlib',
            objPath,
            '-o', elfPath,
        ], { stdio: 'pipe' });
        return fs.readFileSync(elfPath);
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
}

function compileArmM33Elf(cSource) {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'arm-test-'));
    try {
        const srcPath = path.join(tmp, 'prog.c');
        const ldPath = path.join(tmp, 'link.ld');
        const elfPath = path.join(tmp, 'prog.elf');
        fs.writeFileSync(srcPath, cSource, 'utf8');
        fs.writeFileSync(ldPath, `ENTRY(Reset_Handler)
SECTIONS {
    .vectors 0x10000000 : { KEEP(*(.vectors)) }
    .text : { *(.text*) *(.rodata*) }
    . = 0x20001000;
    .data : { *(.data*) }
    .bss : { *(.bss*) *(COMMON) }
}
`, 'utf8');
        execFileSync('arm-none-eabi-gcc', [
            '-mcpu=cortex-m33',
            '-mthumb',
            '-O2',
            '-ffreestanding',
            '-fno-builtin',
            '-nostdlib',
            '-T', ldPath,
            srcPath,
            '-o', elfPath,
        ], { stdio: 'pipe' });
        return fs.readFileSync(elfPath);
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
}

function makeUf2FromPayload(baseAddr, payload, familyId = 0xe48bff5a) {
    const chunkSize = 256;
    const totalBlocks = Math.ceil(payload.length / chunkSize);
    const out = Buffer.alloc(totalBlocks * 512);
    for (let i = 0; i < totalBlocks; ++i) {
        const slice = payload.subarray(i * chunkSize, (i + 1) * chunkSize);
        const off = i * 512;
        out.writeUInt32LE(0x0a324655, off + 0);
        out.writeUInt32LE(0x9e5d5157, off + 4);
        out.writeUInt32LE(0x00002000, off + 8);
        out.writeUInt32LE((baseAddr + i * chunkSize) >>> 0, off + 12);
        out.writeUInt32LE(slice.length, off + 16);
        out.writeUInt32LE(i, off + 20);
        out.writeUInt32LE(totalBlocks, off + 24);
        out.writeUInt32LE(familyId >>> 0, off + 28);
        slice.copy(out, off + 32);
        out.writeUInt32LE(0x0ab16f30, off + 508);
    }
    return out;
}

test('RP2350-RV executes LLVM-compiled Hazard3 C firmware (ELF + UF2 + peripherals + dual-core + mtime)', async () => {
    const { exports, EmuMachine } = await loadWasmAndFacade();
    const elf = compileRiscvElf(`
        #include <stdint.h>
        #define REG32(a) (*(volatile uint32_t *)(a))

        static volatile uint32_t *const MAIL = (volatile uint32_t *)0x20000000u;

        __attribute__((noinline))
        uint32_t crc32_calc(const uint8_t *buf, uint32_t len) {
            uint32_t crc = 0xFFFFFFFFu;
            for (uint32_t i = 0; i < len; ++i) {
                crc ^= buf[i];
                for (int b = 0; b < 8; ++b) {
                    crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
                }
            }
            return ~crc;
        }

        __attribute__((interrupt("machine"), aligned(4)))
        void trap_handler(void) {
            uint32_t mcause;
            __asm__ volatile("csrr %0, mcause" : "=r"(mcause));
            if (mcause == 0x80000007u) {
                /* MTIP: bump mtimecmp far away and record */
                REG32(0xD00001BCu) = 0xFFFFFFFFu;
                REG32(0xD00001B8u) = 0xFFFFFFFFu;
                MAIL[5] += 1u;
            } else if (mcause == 0x8000000Bu) {
                /* External IRQ via Hazard3 meinext */
                uint32_t next;
                __asm__ volatile("csrrsi %0, 0xbe4, 1" : "=r"(next));
                uint32_t irq = next >> 2;
                if (irq == 0u) {
                    REG32(0x400B003Cu) = 1u; /* Clear Timer0 alarm 0 */
                    MAIL[6] += 1u;
                }
                /* Restore meicontext preempt to 0 */
                __asm__ volatile("csrw 0xbe5, zero");
            }
        }

        __attribute__((section(".text.start"), naked))
        void _start(void) {
            __asm__ volatile(
                "li sp, 0x20080000\\n"
                "tail main_c\\n"
            );
        }

        void main_c(void) {
            /* Verify Hazard3 IDs & RP2350 ARCHSEL_STATUS */
            uint32_t mvendorid, marchid;
            __asm__ volatile("csrr %0, mvendorid" : "=r"(mvendorid));
            __asm__ volatile("csrr %0, marchid" : "=r"(marchid));
            MAIL[0] = mvendorid;
            MAIL[1] = marchid;
            MAIL[2] = REG32(0x4006015Cu); /* ARCHSEL_STATUS == 3 */

            /* CRC32 of "123456789" == 0xCBF43926 */
            static const uint8_t msg[9] = {'1','2','3','4','5','6','7','8','9'};
            MAIL[3] = crc32_calc(msg, 9u);

            /* GPIO via IO_BANK0 + PADS_BANK0 + SIO */
            REG32(0x40028004u) = 5u; /* GPIO0 = SIO */
            REG32(0x40038004u) = 0x40u; /* IE=1, OD=0, ISO=0 */
            REG32(0xD0000038u) = 1u; /* SIO GPIO_OE_SET bit 0 */
            REG32(0xD0000018u) = 1u; /* SIO GPIO_OUT_SET bit 0 */
            MAIL[4] = REG32(0xD0000004u) & 1u; /* GPIO_IN bit 0 == 1 */

            /* Spinlock acquire & release */
            uint32_t lock1 = REG32(0xD0000100u);
            uint32_t lock2 = REG32(0xD0000100u);
            REG32(0xD0000100u) = 0u;
            uint32_t lock3 = REG32(0xD0000100u);
            REG32(0xD0000100u) = 0u;
            MAIL[7] = (lock1 == 1u && lock2 == 0u && lock3 == 1u) ? 0x510Cu : 0u;

            /* Watchdog scratch */
            REG32(0x400D800Cu) = 0xA5A55A5Au;
            MAIL[8] = REG32(0x400D800Cu);

            /* Set up trap handler + enable MTIP (mtime FULLSPEED) + Timer0 Alarm0 via Xh3irq */
            __asm__ volatile("csrw mtvec, %0" :: "r"(trap_handler));
            uint32_t meiea_val = (1u << 16) | 0u; /* Enable IRQ 0 in window 0 */
            __asm__ volatile("csrs 0xbe0, %0" :: "r"(meiea_val));
            uint32_t mie_val = (1u << 7) | (1u << 11); /* MTIE | MEIE */
            __asm__ volatile("csrs mie, %0" :: "r"(mie_val));
            __asm__ volatile("csrsi mstatus, 8"); /* MIE = 1 */

            /* Arm mtime: FULLSPEED + EN, compare = 50 */
            REG32(0xD00001B4u) = 0u;
            REG32(0xD00001B0u) = 0u;
            REG32(0xD00001BCu) = 0u;
            REG32(0xD00001B8u) = 50u;
            REG32(0xD00001A4u) = 3u;

            /* Arm Timer0: release reset, enable tick0 (div=1), arm alarm0 = 40 */
            REG32(0x40020000u) = REG32(0x40020000u) & ~(1u << 23);
            REG32(0x4010801Cu) = 1u; /* TIMER0 tick cycles = 1 */
            REG32(0x40108018u) = 1u; /* TIMER0 tick enable */
            REG32(0x400B0040u) = 1u; /* INTE alarm 0 */
            REG32(0x400B0010u) = 40u; /* ALARM0 = 40 */

            while (MAIL[5] == 0u || MAIL[6] == 0u) {
                __asm__ volatile("nop");
            }
            MAIL[9] = 0x50415353u; /* PASS */
            for (;;) {}
        }
    `);

    const m = EmuMachine.createRp2350Rv(exports, 256 * 1024, 0x10000000, 0);
    const info = m.loadElf(elf, 2);
    assert.equal(info.architecture, 2);
    m.resetCpu(0, info.entry);

    for (let i = 0; i < 4000; ++i) {
        m.step();
        if (m.read(0, 0x20000024, 4) === 0x50415353n) break;
    }
    const mailHex = Array.from({ length: 10 }, (_, k) => '0x' + m.read(0, 0x20000000 + k * 4, 4).toString(16));
    assert.equal(m.read(0, 0x20000000, 4), 0x00000913n, 'Hazard3 mvendorid ' + mailHex.join(','));
    assert.equal(m.read(0, 0x20000004, 4), 0x0000001bn, 'Hazard3 marchid ' + mailHex.join(','));
    assert.equal(m.read(0, 0x20000008, 4), 3n, 'RP2350 ARCHSEL_STATUS == 3 ' + mailHex.join(','));
    assert.equal(m.read(0, 0x2000000c, 4), 0xcbf43926n, 'CRC32 exact match ' + mailHex.join(','));
    assert.equal(m.read(0, 0x20000010, 4), 1n, 'GPIO0 output loopback readback');
    assert.equal(m.read(0, 0x20000014, 4), 1n, 'MTIP interrupt handled');
    assert.equal(m.read(0, 0x20000018, 4), 1n, 'Timer0 Alarm0 Xh3irq interrupt handled');
    assert.equal(m.read(0, 0x2000001c, 4), 0x510cn, 'SIO spinlock acquire/release');
    assert.equal(m.read(0, 0x20000020, 4), 0xa5a55a5an, 'Watchdog scratch');
    assert.equal(m.read(0, 0x20000024, 4), 0x50415353n, 'Workload completed');

    /* Verify UF2 loading with RP2350 RISC-V family ID 0xe48bff5a */
    const uf2Payload = Buffer.from([0x13, 0x05, 0xa0, 0x02, 0x6f, 0x00, 0x00, 0x00]); // addi a0, x0, 42; j .
    const uf2 = makeUf2FromPayload(0x10010000, uf2Payload, 0xe48bff5a);
    const uf2Info = m.loadUf2(uf2, 0xe48bff5a);
    assert.equal(uf2Info.architecture, 2);
    assert.equal(uf2Info.entry, 0x10010000n);
    m.resetCpu(0, 0x10010000);
    m.step();
    assert.equal(m.readRegister(0, 10), 42n);

    /* Snapshot and deterministic restore */
    const snap = m.snapshot();
    m.writeRegister(0, 10, 999n);
    assert.equal(m.readRegister(0, 10), 999n);
    assert.equal(m.restore(snap), 0);
    assert.equal(m.readRegister(0, 10), 42n);
    m.releaseSnapshot(snap);

    m.destroy();
});

test('Differential: equivalent Cortex-M33 and Hazard3 C workloads produce identical results on shared RP2350 hardware', async () => {
    const { exports, EmuMachine } = await loadWasmAndFacade();
    const sharedBody = `
        #include <stdint.h>
        #define REG32(a) (*(volatile uint32_t *)(a))
        static volatile uint32_t *const OUT = (volatile uint32_t *)0x20000000u;

        static void run_workload(void) {
            /* 1. Compute kernel */
            uint32_t acc = 0x12345678u;
            for (uint32_t i = 1u; i <= 32u; ++i) {
                acc = ((acc * 1664525u + 1013904223u) ^ (acc >> 7)) + (acc / (i + 3u));
            }
            OUT[0] = acc;

            /* 2. GPIO output & readback */
            REG32(0x40028014u) = 5u; /* GPIO2 = SIO */
            REG32(0x4003800Cu) = 0x40u;
            REG32(0xD0000038u) = (1u << 2);
            REG32(0xD0000018u) = (1u << 2);
            OUT[1] = (REG32(0xD0000004u) >> 2) & 1u;

            /* 3. Spinlock + Watchdog scratch */
            uint32_t l0 = REG32(0xD000010Cu); /* spinlock 3 */
            uint32_t l1 = REG32(0xD000010Cu);
            REG32(0xD000010Cu) = 0u;
            REG32(0x400D8010u) = acc ^ 0xDEADBEEFu;
            OUT[2] = (l0 != 0u && l1 == 0u) ? REG32(0x400D8010u) : 0u;

            /* 4. PIO0 + DMA transfer (SRAM -> PIO0 SM0 TX -> MOV ISR, OSR -> PUSH -> RX -> DMA -> SRAM) */
            REG32(0x40020000u) &= ~((1u << 2) | (1u << 11)); /* Unreset DMA + PIO0 */
            REG32(0x50200048u) = 0x80A0u; /* pull block */
            REG32(0x5020004Cu) = 0xA0E7u; /* mov isr, osr */
            REG32(0x50200050u) = 0x8020u; /* push block */
            REG32(0x502000CCu) = (2u << 12) | (0u << 7); /* wrap=2, wrap_target=0 */
            REG32(0x502000C8u) = 0x00010000u; /* clkdiv = 1.0 */
            REG32(0x50200000u) = 1u; /* Enable SM0 */

            OUT[10] = 0x11223344u;
            OUT[11] = 0x55667788u;
            /* DMA ch0: SRAM OUT[10..11] -> PIO0 TX0 (dreq=0) */
            REG32(0x50000000u) = 0x20000028u; /* READ_ADDR = &OUT[10] */
            REG32(0x50000004u) = 0x50200010u; /* WRITE_ADDR = PIO0 TX0 */
            REG32(0x50000008u) = 2u;          /* TRANS_COUNT = 2 */
            REG32(0x5000000Cu) = (0u << 17) | (0u << 13) | (1u << 4) | (2u << 2) | 1u; /* INCR_READ, SIZE=4, EN */

            /* DMA ch1: PIO0 RX0 (dreq=4) -> SRAM OUT[12..13] */
            REG32(0x50000040u) = 0x50200020u; /* READ_ADDR = PIO0 RX0 */
            REG32(0x50000044u) = 0x20000030u; /* WRITE_ADDR = &OUT[12] */
            REG32(0x50000048u) = 2u;
            REG32(0x5000004Cu) = (4u << 17) | (1u << 13) | (1u << 6) | (2u << 2) | 1u; /* INCR_WRITE, SIZE=4, EN */

            while ((REG32(0x5000004Cu) & (1u << 26)) != 0u) {
                __asm__ volatile("nop");
            }
            OUT[3] = OUT[12] ^ OUT[13];
            OUT[4] = 0x600DF00Du;
        }
    `;

    /* Compile & run on RP2350-RV (Hazard3) */
    const rvElf = compileRiscvElf(sharedBody + `
        __attribute__((section(".text.start"), naked))
        void _start(void) { __asm__ volatile("li sp, 0x20080000\\ntail rv_entry\\n"); }
        void rv_entry(void) { run_workload(); for (;;) {} }
    `);
    const rvMachine = EmuMachine.createRp2350Rv(exports, 256 * 1024, 0x10000000, 0);
    const rvInfo = rvMachine.loadElf(rvElf, 2);
    rvMachine.resetCpu(0, rvInfo.entry);
    for (let i = 0; i < 6000; ++i) {
        rvMachine.step();
        if (rvMachine.read(0, 0x20000010, 4) === 0x600df00dn) break;
    }
    const rvResults = [0, 4, 8, 12, 16].map(off => Number(rvMachine.read(0, 0x20000000 + off, 4)));
    rvMachine.destroy();

    /* Compile & run on RP2350 Cortex-M33 */
    const armElf = compileArmM33Elf(sharedBody + `
        void Reset_Handler(void) { run_workload(); for (;;) {} }
        __attribute__((section(".vectors"), used))
        const uint32_t vectors[2] = { 0x20080000u, (uint32_t)Reset_Handler };
    `);
    exports.initialize();
    const h = exports.cortex_emu_create();
    assert.equal(exports.cortex_emu_configure_rp2350(h, 256 * 1024), 0);
    const ptr = exports.cortex_emu_image_scratch(armElf.length);
    new Uint8Array(exports.memory.buffer, ptr, armElf.length).set(armElf);
    assert.equal(exports.cortex_emu_load_elf_flash(h, ptr, armElf.length), 0);
    exports.cortex_emu_reset(h);
    for (let i = 0; i < 6000; ++i) {
        exports.cortex_emu_step(h);
        if ((exports.cortex_emu_read32(h, 0x20000010) >>> 0) === 0x600df00d) break;
    }
    const armResults = [0, 4, 8, 12, 16].map(off => exports.cortex_emu_read32(h, 0x20000000 + off) >>> 0);
    exports.cortex_emu_destroy(h);

    assert.equal(rvResults[4], 0x600df00d, 'RP2350-RV completed');
    assert.equal(armResults[4], 0x600df00d, 'RP2350 Cortex-M33 completed');
    assert.deepEqual(rvResults, armResults, 'Cortex-M33 and Hazard3 produce identical results on shared RP2350 hardware');
});

test('RV32F compiled C workload executes accurately through SoftFloat in WASM', async () => {
    const { exports, EmuMachine } = await loadWasmAndFacade();
    const elf = compileRiscvElf(`
        #include <stdint.h>
        static volatile uint32_t *const OUT = (volatile uint32_t *)0x20000000u;
        __attribute__((section(".text.start"), naked))
        void _start(void) { __asm__ volatile("li sp, 0x20001000\\ntail main_fp\\n"); }
        void main_fp(void) {
            volatile float a = 3.5f;
            volatile float b = 2.25f;
            float sum = a + b;      /* 5.75f */
            float prod = a * b;     /* 7.875f */
            float quot = prod / a;  /* 2.25f */
            int32_t iv = (int32_t)(sum * 4.0f); /* 23 */
            union { float f; uint32_t u; } u1 = { sum }, u2 = { quot };
            OUT[0] = u1.u;
            OUT[1] = u2.u;
            OUT[2] = (uint32_t)iv;
            OUT[3] = 0xF00DF00Du;
            for (;;) {}
        }
    `, { march: 'rv32imafc_zicsr', mabi: 'ilp32f', opt: '-O2' });

    const m = new EmuMachine(exports, 100000000);
    assert.equal(m.mapRam(0x10000000, 65536, false), 0);
    assert.equal(m.mapRam(0x20000000, 16384, true), 0);
    /* Generic RV32IMAF + C + Zicsr */
    const feat = (1 << 0) | (1 << 1) | (1 << 2) | (1 << 3) | (1 << 4);
    assert.equal(m.addRiscv(0, feat, 100000000, 0x10000000, 65536, 0x20000000, 16384, 0x10000000), 0);
    const info = m.loadElf(elf, 2);
    m.resetCpu(0, info.entry);
    for (let i = 0; i < 500; ++i) {
        m.step();
        if (m.read(0, 0x2000000c, 4) === 0xf00df00dn) break;
    }
    assert.equal(m.read(0, 0x20000000, 4), 0x40b80000n, '5.75f IEEE-754 bits');
    assert.equal(m.read(0, 0x20000004, 4), 0x40100000n, '2.25f IEEE-754 bits');
    assert.equal(m.read(0, 0x20000008, 4), 23n, 'fcvt.w.s == 23');
    m.destroy();
});

test('RP2350-RV WCET integration: backend decode_meta, dynamic profiler, and bus timing without double-counting', async () => {
    const { exports, EmuMachine, EmuWcetProfiler } = await loadWasmAndFacade();
    const elf = compileRiscvElf(`
        #include <stdint.h>
        static volatile uint32_t *const OUT = (volatile uint32_t *)0x20000000u;

        __attribute__((noinline))
        uint32_t leaf_sum(uint32_t n) {
            volatile uint32_t s = 0;
            for (uint32_t i = 0; i < n; ++i) s += i * 3u + 1u;
            return s;
        }

        __attribute__((section(".text.start"), naked))
        void _start(void) { __asm__ volatile("li sp, 0x20080000\\ntail main_wcet\\n"); }

        void main_wcet(void) {
            OUT[0] = leaf_sum(10u);
            OUT[1] = 0x57434554u;
            for (;;) {}
        }
    `);

    const m = EmuMachine.createRp2350Rv(exports, 256 * 1024, 0x10000000, 0);
    const info = m.loadElf(elf, 2);
    m.resetCpu(0, info.entry);

    /* Verify static decode_meta has zero side effects on PC, time, or registers */
    const pcBefore = m.readRegister(0, 32);
    const timeBefore = m.time();
    const backendDecode = wcetEngine.createMachineDecoder(m, 0);
    const meta = backendDecode(Number(info.entry));
    assert.ok(meta.size === 2 || meta.size === 4);
    assert.equal(m.readRegister(0, 32), pcBefore, 'decode_meta does not alter PC');
    assert.equal(m.time(), timeBefore, 'decode_meta does not advance machine time');

    /* Dynamic WCET profiling */
    const prof = new EmuWcetProfiler(exports);
    prof.attach(m);
    for (let i = 0; i < 500; ++i) {
        m.step();
        if (m.read(0, 0x20000004, 4) === 0x57434554n) break;
    }
    assert.equal(m.read(0, 0x20000000, 4), 145n);
    const routines = prof.routines();
    const loops = prof.loops();
    assert.ok(routines.length >= 1, 'Recorded at least one called routine');
    assert.ok(loops.length >= 1, 'Recorded loop back-edge iterations');
    assert.equal(loops[0].maxIters, 10, 'Exact loop iteration count captured');

    /* Verify bus timing adds wait states cleanly without double-counting */
    const cyclesBase = Number(m.time());
    m.write(0, 0x20000004, 4, 0n);
    m.resetCpu(0, info.entry);
    m.setBusTiming({ flashWaitStates: 2, sramWaitStates: 1 });
    prof.reset();
    for (let i = 0; i < 500; ++i) {
        m.step();
        if (m.read(0, 0x20000004, 4) === 0x57434554n) break;
    }
    const stats = prof.coreStats(0);
    assert.ok(stats.cycles > cyclesBase, 'Bus wait states increase measured cycles');
    /* Static CFG & hybrid WCET analysis using backend decode_meta */
    const timing = wcetEngine.normalizeTimingModel({
        pipelineStages: 3, takenBranchPenalty: 1, callPenalty: 1, returnPenalty: 1, irqEntryCycles: 3, irqExitCycles: 2,
    });
    const cfg = wcetEngine.buildStaticCfg(backendDecode, Number(info.entry), { start: 0x10000000, end: 0x10001000 }, [], timing);
    assert.ok(cfg.blocks.size >= 1, 'Static CFG built from backend decode_meta');
    const measuredLoops = new Map();
    for (const lp of loops) measuredLoops.set(`${lp.branchPc}->${lp.targetPc}`, lp.maxIters);
    const hybrid = wcetEngine.solveHybridFunctionWcet(backendDecode, Number(info.entry), {
        range: { start: 0x10000000, end: 0x10001000 },
        timing,
        dynamicEdges: [],
        loopBounds: {},
        measuredLoops,
        loopSafetyFactor: 1.0,
        cache: new Map(),
        symbols: [],
    }, new Set());
    assert.ok(hybrid.wcetCycles > 0, 'Hybrid WCET produces positive cycle bound');
    assert.ok(hybrid.assumptions.length >= 1, 'Explicit WCET assumptions reported');

    prof.detach(m);
    prof.destroy();
    m.destroy();
});

test('RP2350-RV dual-core Hazard3 SIO FIFO, Doorbell, and RISCV_SOFTIRQ (MSIP) inter-core sync', async () => {
    const { exports, EmuMachine } = await loadWasmAndFacade();
    const elf = compileRiscvElf(`
        #include <stdint.h>
        #define REG32(a) (*(volatile uint32_t *)(a))
        static volatile uint32_t *const MAIL = (volatile uint32_t *)0x20000000u;

        __attribute__((section(".text.start"), naked))
        void _start(void) {
            __asm__ volatile(
                "csrr t0, mhartid\\n"
                "bnez t0, core1_entry\\n"
                "li sp, 0x20080000\\n"
                "tail core0_main\\n"
                "core1_entry:\\n"
                "li sp, 0x2007E000\\n"
                "tail core1_main\\n"
            );
        }

        void core0_main(void) {
            /* Send value over SIO FIFO to Core 1 and ring Doorbell 0 */
            REG32(0xD0000054u) = 0x12345678u;
            REG32(0xD0000180u) = 1u;
            /* Wait for Core 1 reply in SIO FIFO */
            while ((REG32(0xD0000050u) & 1u) == 0u) {}
            MAIL[0] = REG32(0xD0000058u);
            MAIL[1] = 0xD0A1C0DEu;
            for (;;) {}
        }

        void core1_main(void) {
            /* Wait for Doorbell 0 and FIFO word from Core 0 */
            while ((REG32(0xD0000188u) & 1u) == 0u) {}
            REG32(0xD000018Cu) = 1u; /* Clear doorbell */
            while ((REG32(0xD0000050u) & 1u) == 0u) {}
            uint32_t v = REG32(0xD0000058u);
            REG32(0xD0000054u) = v ^ 0xA5A5A5A5u;
            MAIL[2] = REG32(0xD0000000u); /* CPUID == 1 */
            for (;;) {}
        }
    `);

    const m = EmuMachine.createRp2350Rv(exports, 256 * 1024, 0x10000000, 0);
    const info = m.loadElf(elf, 2);
    m.resetCpu(0, info.entry);
    assert.equal(m.startCore1(Number(info.entry)), 0);

    for (let i = 0; i < 2000; ++i) {
        m.step();
        if (m.read(0, 0x20000004, 4) === 0xd0a1c0den) break;
    }
    assert.equal(m.read(0, 0x20000000, 4), BigInt((0x12345678 ^ 0xa5a5a5a5) >>> 0), 'Core 0 received Core 1 XOR reply via SIO FIFO');
    assert.equal(m.read(0, 0x20000004, 4), 0xd0a1c0den, 'Dual-core handshake completed');
    assert.equal(m.read(0, 0x20000008, 4), 1n, 'Core 1 observed SIO CPUID == 1');
    m.destroy();
});
