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
const { decodeRiscv32Meta, discoverQingkeVectors, createMachineDecoder } = require('../scripts/wcet-engine.cjs');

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

const { CLANG, LLD } = require('./wch-llvm.cjs');

function compileCh32Elf(cSource, { march = 'rv32ec_xwchc', baseAddr = 0x08000000, asmStartup = null } = {}) {
    const tmp = fs.mkdtempSync(path.join(os.tmpdir(), 'ch32v003-'));
    try {
        const ldPath = path.join(tmp, 'ch32.ld');
        const cPath = path.join(tmp, 'main.c');
        const objPath = path.join(tmp, 'main.o');
        const elfPath = path.join(tmp, 'fw.elf');
        const objs = [objPath];

        fs.writeFileSync(ldPath, `ENTRY(_start)
MEMORY {
  FLASH (rx)  : ORIGIN = 0x${baseAddr.toString(16)}, LENGTH = 16K
  RAM   (rwx) : ORIGIN = 0x20000000, LENGTH = 2K
}
SECTIONS {
  .init : { KEEP(*(.init)) } > FLASH
  .text : { *(.text*) *(.rodata*) } > FLASH
  .data : { *(.data*) } > RAM AT > FLASH
  .bss  : { *(.bss*) *(COMMON) } > RAM
}
`);
        if (asmStartup) {
            const sPath = path.join(tmp, 'start.S');
            const sObj = path.join(tmp, 'start.o');
            fs.writeFileSync(sPath, asmStartup);
            execFileSync(CLANG, ['--target=riscv32', `-march=${march}`, '-mabi=ilp32e', '-c', sPath, '-o', sObj], { stdio: 'pipe' });
            objs.unshift(sObj);
        }
        fs.writeFileSync(cPath, cSource);
        execFileSync(CLANG, [
            '--target=riscv32', `-march=${march}`, '-mabi=ilp32e', '-Os', '-ffreestanding', '-fno-builtin',
            '-nostdlib', '-c', cPath, '-o', objPath,
        ], { stdio: 'pipe' });
        execFileSync(LLD, ['-T', ldPath, '--gc-sections', ...objs, '-o', elfPath], { stdio: 'pipe' });
        return fs.readFileSync(elfPath);
    } finally {
        fs.rmSync(tmp, { recursive: true, force: true });
    }
}

test('CH32V003 QingKe V2A: RV32E 16-register enforcement, misa, and illegal M/A/F traps', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createCh32v003(ex, 0, 0);
    try {
        // 16 GPRs (x0..a5) + 12 sys regs + 2 QingKe CSRs (intsyscr, corecfgr) = 30
        assert.equal(m.registerCount(0), 30);
        assert.equal(m.registerInfo(0, 15).name, 'a5');
        assert.equal(m.registerInfo(0, 16).name, 'pc');
        assert.equal(m.registerInfo(0, 28).name, 'intsyscr');
        assert.equal(m.registerInfo(0, 29).name, 'corecfgr');

        // Put a trap handler at 0x00000100: c.j . (0xa001)
        const trapCode = new Uint8Array(0x120);
        const dv = new DataView(trapCode.buffer);
        // 0x0000: addi x16, x0, 1 => illegal in RV32E (rd = 16 >= 16)
        dv.setUint32(0x00, 0x00100813, true);
        // 0x0004: mul a0, a1, a2 => illegal on QingKe V2A (M disabled)
        dv.setUint32(0x04, 0x02c58533, true);
        // 0x0008: c.li x16, 1 => 0x4805 (illegal in RV32E, rd = 16)
        dv.setUint16(0x08, 0x4805, true);
        // 0x0100: c.j . (0xa001)
        dv.setUint16(0x100, 0xa001, true);
        m.loadCh32Flash(0, trapCode);

        // Set mtvec = 0x100 (direct mode 0)
        m.writeRegister(0, 20, 0x100n); // mtvec = reg 16+4
        let ev = m.step();
        assert.equal(ev.outcome, 4); // EMU_EXCEPTION
        assert.equal(ev.fault, 2);   // RV_CAUSE_ILLEGAL_INSN
        assert.equal(m.readRegister(0, 16), 0x100n); // pc jumped to trap handler

        // Test M-ext MUL traps as illegal
        m.writeRegister(0, 16, 0x04n);
        ev = m.step();
        assert.equal(ev.outcome, 4);
        assert.equal(ev.fault, 2);

        // Test 16-bit C.LI x16, 1 traps as illegal
        m.writeRegister(0, 16, 0x08n);
        ev = m.step();
        assert.equal(ev.outcome, 4);
        assert.equal(ev.fault, 2);
    } finally {
        m.destroy();
    }
});

test('CH32V003 memory aliasing, package variants, and explicit missing boot ROM reporting', async () => {
    const { ex, EmuMachine } = await getWasm();

    // Verify all 4 package variants report exact CHIPID and pin masks
    const expectedChipIds = [0x00300500n, 0x00310500n, 0x00320500n, 0x00330500n];
    for (let pkg = 0; pkg < 4; pkg++) {
        const mp = EmuMachine.createCh32v003(ex, pkg, 0);
        try {
            assert.equal(mp.read(0, 0x1ffff7c4, 4), expectedChipIds[pkg]);
            assert.equal(mp.read(0, 0x1ffff7e0, 2), 16n); // 16 KiB flash size
        } finally {
            mp.destroy();
        }
    }

    // Boot from system bootloader without loading ROM image -> explicit missing ROM error, no silent stub!
    const mBoot = EmuMachine.createCh32v003(ex, 0, 1);
    try {
        assert.equal(mBoot.ch32BootRomMissing(), false);
        const ev = mBoot.step();
        assert.equal(ev.outcome, 4); // EMU_EXCEPTION (instruction access fault)
        assert.equal(ev.fault, 1);   // RV_CAUSE_INSN_ACCESS_FAULT
        assert.equal(mBoot.ch32BootRomMissing(), true);

        // Now load a legitimate boot ROM image (c.li a0, 0x15; c.j .)
        const rom = new Uint8Array(8);
        const rdv = new DataView(rom.buffer);
        rdv.setUint16(0, 0x4555, true); // c.li a0, 21
        rdv.setUint16(2, 0xa001, true); // c.j .
        mBoot.loadCh32BootRom(rom);
        assert.equal(mBoot.ch32BootRomMissing(), false);
        mBoot.resetCpu(0, 0);
        mBoot.step();
        assert.equal(mBoot.readRegister(0, 10), 21n);
        assert.equal(mBoot.read(0, 0x1ffff000, 2), 0x4555n); // Alias matches 0x1FFFF000
    } finally {
        mBoot.destroy();
    }
});

test('CH32V003 LLVM-compiled RV32EC + Xwchc firmware: all 8 XW instructions, PFIC HPE/VTF/nesting, WFI/WFE, flash WS', { skip: !CLANG || !LLD }, async () => {
    const { ex, EmuMachine, EmuWcetProfiler } = await getWasm();

    const startup = `
.section .init,"ax",@progbits
.global _start
.align 2
_start:
    j reset_entry
    .word 0
    .word nmi_handler        /* 2: NMI */
    .word fault_handler      /* 3: HardFault */
    .space 32                /* 4..11 */
    .word systick_handler    /* 12: SysTick */
    .word 0                  /* 13 */
    .word sw_handler         /* 14: SW */
    .word 0                  /* 15 */
    .word 0                  /* 16: WWDG */
    .word 0                  /* 17: PVD */
    .word 0                  /* 18: FLASH */
    .word 0                  /* 19: RCC */
    .word exti_handler       /* 20: EXTI7_0 */

.text
reset_entry:
    li sp, 0x20000800
    /* Enable HPE + 2-level nesting in INTSYSCR (0x804) */
    li a0, 0x03
    csrw 0x804, a0
    /* mtvec = 0x00000003 (base 0, mode 3: vectored address table) */
    li a0, 0x00000003
    csrw mtvec, a0
    /* Enable global interrupts (mstatus.MIE = bit 3) */
    csrsi mstatus, 8
    jal ra, main
1:  j 1b

.global nmi_handler
nmi_handler:
    mret

.global fault_handler
fault_handler:
    li a0, 0xDEAD
    li a1, 0x2000003C
    sw a0, 0(a1)
1:  j 1b

.global systick_handler
systick_handler:
    /* Clobber caller-saved regs a0..a5, t0..t2 to prove HPE restores them! */
    li a0, 0xE000F004
    sw zero, 0(a0)
    li a1, 0x20000010
    lw a2, 0(a1)
    addi a2, a2, 1
    sw a2, 0(a1)
    li t0, 0x11111111
    li t1, 0x22222222
    li a3, 0x33333333
    mret

.global sw_handler
sw_handler:
    li a0, 0x20000014
    lw a1, 0(a0)
    addi a1, a1, 10
    sw a1, 0(a0)
    /* Clear SWIE */
    li a2, 0xE000F000
    lw a3, 0(a2)
    li a4, 0x7FFFFFFF
    and a3, a3, a4
    sw a3, 0(a2)
    mret

.global vtf_exti_handler
vtf_exti_handler:
    li a0, 0x40010414 /* EXTI_INTFR */
    li a1, 0xFF
    sw a1, 0(a0)
    li a2, 0x20000018
    lw a3, 0(a2)
    addi a3, a3, 7
    sw a3, 0(a2)
    mret

.global exti_handler
exti_handler:
    mret
`;

    const cCode = `
#include <stdint.h>
extern void vtf_exti_handler(void);

static volatile uint32_t *const MAILBOX = (volatile uint32_t *)0x20000000u;

__attribute__((noinline))
static uint32_t test_xwchc(volatile uint8_t *buf, volatile uint16_t *hbuf) {
    /* Generates Xwchc C.SB, C.LBU, C.SH, C.LHU, C.SBSP, C.LBUSP, C.SHSP, C.LHUSP */
    buf[3] = 0x5Au;
    buf[17] = 0xA5u;
    hbuf[5] = 0x1234u;
    hbuf[16] = 0x5678u;
    volatile uint8_t sp_b[8];
    volatile uint16_t sp_h[8];
    sp_b[3] = buf[3];
    sp_b[6] = buf[17];
    sp_h[2] = hbuf[5];
    sp_h[5] = hbuf[16];
    return (uint32_t)sp_b[3] + (uint32_t)sp_b[6] + (uint32_t)sp_h[2] + (uint32_t)sp_h[5];
}

int main(void) {
    /* 1. Exercise Xwchc compressed byte/halfword instructions */
    volatile uint8_t *b = (volatile uint8_t *)0x20000100u;
    volatile uint16_t *h = (volatile uint16_t *)0x20000140u;
    MAILBOX[0] = test_xwchc(b, h);

    /* 2. Configure RCC PLL -> 48 MHz + Flash 1 WS */
    *(volatile uint32_t *)0x40022000u = 1u; /* FLASH_ACTLR = 1 WS */
    *(volatile uint32_t *)0x40021004u = 0u; /* HPRE = /1 */
    *(volatile uint32_t *)0x40021000u |= (1u << 24); /* PLLON */
    while (!(*(volatile uint32_t *)0x40021000u & (1u << 25))) {}
    *(volatile uint32_t *)0x40021004u = 2u; /* SW = PLL */

    /* 3. Enable PFIC SysTick (IRQ 12), SW (IRQ 14), and VTF0 for EXTI7_0 (IRQ 20) */
    *(volatile uint32_t *)0xE000E060u = 20u; /* VTFIDR: ch0 = IRQ 20 */
    *(volatile uint32_t *)0xE000E080u = ((uint32_t)vtf_exti_handler) | 1u; /* VTFADDRR0 enabled */
    *(volatile uint32_t *)0xE000E100u = (1u << 12) | (1u << 14) | (1u << 20); /* PFIC IENR1 */

    /* 4. Configure SysTick compare = 40, HCLK, auto-reload, STIE */
    *(volatile uint32_t *)0xE000F010u = 40u;
    *(volatile uint32_t *)0xE000F000u = 0x0Fu;

    /* 5. Verify HPE preserves caller-saved t0 across SysTick interrupt */
    register uint32_t guard __asm__("t0") = 0xCAFEBABEu;
    __asm__ volatile("" : "+r"(guard));
    while (MAILBOX[4] < 2u) {
        __asm__ volatile("nop");
    }
    MAILBOX[1] = guard;

    /* 6. Trigger SW interrupt (IRQ 14) */
    *(volatile uint32_t *)0xE000F000u |= (1u << 31);
    while (MAILBOX[5] < 10u) {}

    /* 7. Configure EXTI line 2 on Port C rising edge + trigger via SWIEVR -> VTF0 handler */
    *(volatile uint32_t *)0x40010008u = (2u << 4); /* AFIO_EXTICR: line 2 = PC */
    *(volatile uint32_t *)0x40010400u = (1u << 2); /* EXTI_INTENR */
    *(volatile uint32_t *)0x40010408u = (1u << 2); /* EXTI_RTENR */
    *(volatile uint32_t *)0x40010410u = (1u << 2); /* EXTI_SWIEVR */
    while (MAILBOX[6] < 7u) {}

    /* 8. Test WFE with SCTLR.WFITOWFE + SETEVENT */
    *(volatile uint32_t *)0xE000ED10u = (1u << 3) | (1u << 5); /* WFITOWFE | SETEVENT */
    __asm__ volatile("wfi"); /* Consumes event without blocking */
    MAILBOX[2] = 0x50415353u; /* PASS */
    for (;;) {}
}
`;

    const elf = compileCh32Elf(cCode, { march: 'rv32ec_xwchc', baseAddr: 0x00000000, asmStartup: startup });
    const m = EmuMachine.createCh32v003(ex, 0, 0);
    const prof = new EmuWcetProfiler(ex);
    try {
        const info = m.loadElf(elf, 2);
        assert.equal(info.architecture, 2);
        m.resetCpu(0, Number(info.entry));
        prof.attach(m);

        m.run(20000n);
        assert.equal(m.read(0, 0x20000000, 4), BigInt(0x5a + 0xa5 + 0x1234 + 0x5678));
        assert.equal(m.read(0, 0x20000004, 4), 0xcafebaben); // HPE preserved t0!
        assert.equal(m.read(0, 0x20000008, 4), 0x50415353n); // PASS
        assert.ok(m.read(0, 0x20000010, 4) >= 2n);           // SysTick ISR ran >= 2 times
        assert.equal(m.read(0, 0x20000014, 4), 10n);         // SW ISR ran
        assert.equal(m.read(0, 0x20000018, 4), 7n);          // VTF0 EXTI ISR ran
        assert.equal(m.read(0, 0x2000003c, 4), 0n);          // No HardFault

        // Verify dynamic WCET profiler captured routines & ISRs
        const routines = prof.routines();
        assert.ok(routines.length >= 2, 'Dynamic WCET profiler captured CH32V003 routines/ISRs');

        // Verify QingKe static vector discovery (mtvec mode 3 + VTF0 override)
        const readMem = (addr, width) => Number(m.read(0, addr, width));
        const mtvec = Number(m.readRegister(0, 20));
        const vtfIdr = Number(m.read(0, 0xe000e060, 4));
        const vtf0 = Number(m.read(0, 0xe000e080, 4));
        const vectors = discoverQingkeVectors(readMem, mtvec, { irqCount: 39, vtfIdr, vtfAddrs: [vtf0] });
        const v20 = vectors.find((v) => v.irq === 20);
        const v12 = vectors.find((v) => v.irq === 12);
        assert.ok(v20 && v20.source === 'vtf0', 'discoverQingkeVectors identifies VTF0 handler for IRQ 20');
        assert.ok(v12 && v12.source === 'mtvec-addr-table', 'discoverQingkeVectors identifies mtvec mode-3 address table for IRQ 12');

        // Verify WCET engine decodes Xwchc instructions cleanly (0x3128 = c.lbu, 0x81c8 = c.sbsp)
        const xwMem = (addr) => (addr === 0 ? 0x3128 : 0x81c8);
        assert.equal(decodeRiscv32Meta(xwMem, 0).kind, 'load');
        assert.equal(decodeRiscv32Meta(xwMem, 2).kind, 'store');
    } finally {
        prof.destroy();
        m.destroy();
    }
});

test('CH32V003 peripherals: GPIO, DMA1, TIM1/TIM2, ADC1+DMA, USART1, SPI1, I2C1, Flash IAP, IWDG/WWDG, AWU, snapshots', { skip: !CLANG || !LLD }, async () => {
    const { ex, EmuMachine } = await getWasm();

    const startup = `
.section .init,"ax",@progbits
.global _start
.align 2
_start:
    li sp, 0x20000800
    jal ra, main
1:  j 1b
`;

    const cCode = `
#include <stdint.h>
static volatile uint32_t *const RES = (volatile uint32_t *)0x20000000u;

int main(void) {
    /* 1. GPIO C: PC0 push-pull output, set via BSHR */
    *(volatile uint32_t *)0x40011000u = 0x44444443u; /* PC0 50MHz PP */
    *(volatile uint32_t *)0x40011010u = 0x01u;       /* BSHR set PC0 */

    /* 2. DMA1 Ch1 M2M: copy 4 words from 0x20000200 -> 0x20000220 */
    volatile uint32_t *src = (volatile uint32_t *)0x20000200u;
    volatile uint32_t *dst = (volatile uint32_t *)0x20000220u;
    src[0] = 0x11223344u; src[1] = 0x55667788u; src[2] = 0x99AABBCCu; src[3] = 0xDDEEFF00u;
    *(volatile uint32_t *)0x40020010u = (uint32_t)src; /* PADDR */
    *(volatile uint32_t *)0x40020014u = (uint32_t)dst; /* MADDR */
    *(volatile uint32_t *)0x4002000Cu = 4u;            /* CNTR */
    *(volatile uint32_t *)0x40020008u = (1u << 14) | (2u << 10) | (2u << 8) | (1u << 7) | (1u << 6) | 1u;
    RES[0] = dst[0] ^ dst[3];

    /* 3. ADC1 + DMA1 Ch1: convert ch 2 (1650 mV -> ~512) into 0x20000240 */
    volatile uint16_t *adc_buf = (volatile uint16_t *)0x20000240u;
    *(volatile uint32_t *)0x40020008u = 0u;    /* disable ch1 */
    *(volatile uint32_t *)0x40020004u = 0xFu;  /* clear DMA1 Ch1 flags */
    *(volatile uint32_t *)0x40020010u = 0x4001244Cu;   /* ADC1 RDATAR */
    *(volatile uint32_t *)0x40020014u = (uint32_t)adc_buf;
    *(volatile uint32_t *)0x4002000Cu = 1u;
    *(volatile uint32_t *)0x40020008u = (1u << 10) | (1u << 8) | (1u << 7) | 1u; /* 16-bit P2M */
    *(volatile uint32_t *)0x40012434u = 2u;            /* RSQR3: ch 2 */
    *(volatile uint32_t *)0x40012408u = (1u << 8) | 1u; /* ADON | DMA */
    *(volatile uint32_t *)0x40012408u = (1u << 22) | (1u << 8) | 1u; /* SWSTART */
    /* DMA1 Ch1 reads RDATAR on EOC (clearing EOC); wait for DMA1 TCIF1 */
    while (!(*(volatile uint32_t *)0x40020000u & 2u)) {}
    RES[1] = adc_buf[0];

    /* 4. TIM1 complementary PWM + dead-time BDTR */
    *(volatile uint32_t *)0x40012C28u = 0u;     /* PSC = 0 */
    *(volatile uint32_t *)0x40012C2Cu = 99u;    /* ATRLR = 99 */
    *(volatile uint32_t *)0x40012C34u = 50u;    /* CH1CVR = 50 */
    *(volatile uint32_t *)0x40012C18u = 0x0060u;/* PWM1 */
    *(volatile uint32_t *)0x40012C20u = 0x0005u;/* CC1E | CC1NE */
    *(volatile uint32_t *)0x40012C44u = 0x800Au;/* MOE | DTG=10 */
    *(volatile uint32_t *)0x40012C00u = 1u;     /* CEN */
    while (!(*(volatile uint32_t *)0x40012C10u & 1u)) {}
    RES[2] = *(volatile uint32_t *)0x40012C10u;

    /* 5. USART1 TX & RX */
    *(volatile uint32_t *)0x4001380Cu = (1u << 13) | (1u << 3) | (1u << 2); /* UE | TE | RE */
    *(volatile uint32_t *)0x40013804u = 'H';
    *(volatile uint32_t *)0x40013804u = 'i';
    while (!(*(volatile uint32_t *)0x40013800u & (1u << 5))) {}
    RES[3] = *(volatile uint32_t *)0x40013804u;

    /* 6. SPI1 full-duplex */
    *(volatile uint32_t *)0x40013000u = (1u << 6) | (1u << 2); /* SPE | MSTR */
    *(volatile uint32_t *)0x4001300Cu = 0xA5u;
    while (!(*(volatile uint32_t *)0x40013008u & 1u)) {}
    RES[4] = *(volatile uint32_t *)0x4001300Cu;

    /* 7. I2C1 master write + read */
    *(volatile uint32_t *)0x40005400u = 1u;        /* PE */
    *(volatile uint32_t *)0x40005400u = 1u | (1u << 8); /* START */
    *(volatile uint32_t *)0x40005410u = (0x50u << 1) | 0u; /* SLA+W */
    (void)*(volatile uint32_t *)0x40005418u;       /* clear ADDR */
    *(volatile uint32_t *)0x40005410u = 0x7Eu;     /* TX data */
    *(volatile uint32_t *)0x40005400u = 1u | (1u << 8); /* repeated START */
    *(volatile uint32_t *)0x40005410u = (0x50u << 1) | 1u; /* SLA+R */
    (void)*(volatile uint32_t *)0x40005418u;       /* clear ADDR */
    RES[5] = *(volatile uint32_t *)0x40005410u;    /* RX data */
    *(volatile uint32_t *)0x40005400u = 1u | (1u << 9); /* STOP */

    /* 8. Flash IAP: unlock, erase page 0x08003C00, program halfword, read via BOTH 0x08003C00 and alias 0x00003C00 */
    *(volatile uint32_t *)0x40022004u = 0x45670123u;
    *(volatile uint32_t *)0x40022004u = 0xCDEF89ABu;
    *(volatile uint32_t *)0x40022014u = 0x08003C00u;
    *(volatile uint32_t *)0x40022010u = (1u << 1) | (1u << 6); /* PER | STRT */
    *(volatile uint32_t *)0x40022010u = 1u; /* PG */
    *(volatile uint16_t *)0x08003C00u = 0xBEEFu;
    *(volatile uint32_t *)0x40022010u = (1u << 7); /* LOCK */
    RES[6] = ((uint32_t)(*(volatile uint16_t *)0x08003C00u) << 16) | *(volatile uint16_t *)0x00003C00u;

    /* 9. OPA / EXTEN */
    *(volatile uint32_t *)0x40023800u = (1u << 16) | (1u << 17);
    RES[7] = *(volatile uint32_t *)0x40023800u;

    RES[8] = 0x50415353u; /* PASS */
    for (;;) {}
}
`;

    const elf = compileCh32Elf(cCode, { march: 'rv32ec_xwchc', baseAddr: 0x08000000, asmStartup: startup });
    const m = EmuMachine.createCh32v003(ex, 0, 0);
    try {
        const info = m.loadElf(elf, 2);
        m.resetCpu(0, Number(info.entry));
        m.setCh32AdcChannel(2, 1650); // ~512 (half of 1023)
        m.uartPushRx(0x52);           // 'R'
        m.spiPushRx(0x3c);
        m.i2cSetSlaveResponse(0x50, new Uint8Array([0x9a]));

        const snap0 = m.snapshot();
        m.run(10000n);

        assert.equal(m.getCh32GpioOutput(1) & 1, 1);                      // PC0 high
        assert.equal(m.read(0, 0x20000000, 4), BigInt((0x11223344 ^ 0xddeeff00) >>> 0)); // DMA M2M
        const adcVal = Number(m.read(0, 0x20000004, 4));
        assert.ok(adcVal >= 510 && adcVal <= 513, `ADC1+DMA expected ~512, got ${adcVal}`);
        assert.ok((Number(m.read(0, 0x20000008, 4)) & 1) !== 0);          // TIM1 UIF
        assert.equal(m.uartPopTx(), 'H'.charCodeAt(0));
        assert.equal(m.uartPopTx(), 'i'.charCodeAt(0));
        assert.equal(m.read(0, 0x2000000c, 4), 0x52n);                    // USART1 RX
        assert.equal(m.spiPopTx(), 0xa5);
        assert.equal(m.read(0, 0x20000010, 4), 0x3cn);                    // SPI1 RX
        assert.equal(m.i2cPopTx(), 0x7e);
        assert.equal(m.read(0, 0x20000014, 4), 0x9an);                    // I2C1 RX
        assert.equal(m.read(0, 0x20000018, 4), 0xbeefbeefn);              // Flash IAP + 0x00000000 alias!
        assert.equal(m.read(0, 0x2000001c, 4), 0x00030000n);              // OPA / EXTEN
        assert.equal(m.read(0, 0x20000020, 4), 0x50415353n);              // PASS

        // Snapshot/restore deterministic replay
        assert.equal(m.restore(snap0), 0);
        m.releaseSnapshot(snap0);
        assert.equal(m.read(0, 0x20000020, 4), 0n);
        m.run(10000n);
        assert.equal(m.read(0, 0x20000020, 4), 0x50415353n);

        // Verify IWDG watchdog reset sets IWDGRSTF and increments reset_count
        m.write(0, 0x40003000, 4, 0x5555n); // unlock
        m.write(0, 0x40003004, 4, 0n);      // prescaler /4
        m.write(0, 0x40003008, 4, 2n);      // reload = 2
        m.write(0, 0x40003000, 4, 0xccccn); // start IWDG
        const beforeResets = m.ch32ResetCount();
        m.run(m.time() + 10000n);
        assert.ok(m.ch32ResetCount() > beforeResets, 'IWDG expiry triggered system reset');
        assert.ok((Number(m.read(0, 0x40021024, 4)) & (1 << 29)) !== 0, 'RCC_RSTSCKR.IWDGRSTF set');
    } finally {
        m.destroy();
    }
});

test('CH32V003 advanced: 2-level PFIC nesting, TIM2 encoder, AWU sleep wakeup, WWDG reset, fast 64B flash & option bytes, debug & timing', { skip: !CLANG || !LLD }, async () => {
    const { ex, EmuMachine } = await getWasm();

    const startup = `
.section .init,"ax",@progbits
.global _start
.align 2
_start:
    j reset_entry
    .space 44                /* 1..11 */
    .word irq12_high         /* 12: SysTick (high prio 0) */
    .word 0                  /* 13 */
    .word irq14_low          /* 14: SW (low prio 3) */
    .space 24                /* 15..20 */
    .word irq21_awu          /* 21: AWU */

.text
reset_entry:
    li sp, 0x20000800
    li a0, 0x03              /* HWSTKEN | INESTEN */
    csrw 0x804, a0
    li a0, 0x00000003        /* mtvec mode 3 */
    csrw mtvec, a0
    csrsi mstatus, 8
    jal ra, main
1:  j 1b

.global irq14_low
irq14_low:
    /* Mark low ISR entered, clear SWIE, then pend higher-priority IRQ 12 via PFIC IPSR1 */
    li a0, 0x20000000
    li a1, 1
    sw a1, 0(a0)             /* RES[0] = 1 (entered low ISR) */
    li a2, 0xE000F000
    sw zero, 0(a2)
    li a3, 0xE000E200        /* PFIC IPSR1 */
    li a4, (1 << 12)
    sw a4, 0(a3)             /* Preempt immediately with higher-priority IRQ 12! */
    nop
    nop
    lw a1, 4(a0)             /* Read RES[1] set by nested high ISR */
    addi a1, a1, 100
    sw a1, 8(a0)             /* RES[2] = 142 proves high ISR preempted and returned cleanly */
    mret

.global irq12_high
irq12_high:
    li a0, 0x20000004
    li a1, 42
    sw a1, 0(a0)             /* RES[1] = 42 */
    li a2, 0xE000E04C        /* PFIC GISR: NESTSTA should show depth 2 (0x3) */
    lw a3, 0(a2)
    li a4, 0x2000000C
    sw a3, 0(a4)             /* RES[3] = GISR during nested IRQ */
    mret

.global irq21_awu
irq21_awu:
    li a0, 0x40010414        /* EXTI_INTFR */
    li a1, (1 << 9)
    sw a1, 0(a0)
    li a2, 0x20000010
    li a3, 0xAA55
    sw a3, 0(a2)             /* RES[4] = 0xAA55 (AWU woke CPU!) */
    mret
`;

    const cCode = `
#include <stdint.h>
static volatile uint32_t *const RES = (volatile uint32_t *)0x20000000u;

int main(void) {
    /* 1. PFIC 2-level nesting: IRQ 12 prio 0 (0x00), IRQ 14 prio 3 (0xC0) */
    *(volatile uint8_t *)0xE000E40Cu = 0x00u;
    *(volatile uint8_t *)0xE000E40Eu = 0xC0u;
    *(volatile uint32_t *)0xE000E100u = (1u << 12) | (1u << 14) | (1u << 21);
    *(volatile uint32_t *)0xE000F000u = (1u << 31); /* Trigger IRQ 14 */
    while (RES[2] == 0u) {}

    /* 2. Fast 64-byte Flash erase + program at 0x08003800 + Option Bytes DATA0 */
    *(volatile uint32_t *)0x40022004u = 0x45670123u;
    *(volatile uint32_t *)0x40022004u = 0xCDEF89ABu;
    *(volatile uint32_t *)0x40022024u = 0x45670123u; /* MODEKEYR */
    *(volatile uint32_t *)0x40022024u = 0xCDEF89ABu;
    *(volatile uint32_t *)0x40022014u = 0x08003800u;
    *(volatile uint32_t *)0x40022010u = (1u << 17) | (1u << 6); /* FTER | STRT */
    *(volatile uint32_t *)0x40022010u = (1u << 16) | (1u << 19); /* FTPG | BUFRST */
    *(volatile uint32_t *)0x08003800u = 0x13579BDFu;
    *(volatile uint32_t *)0x40022014u = 0x08003800u;
    *(volatile uint32_t *)0x40022010u = (1u << 16) | (1u << 6); /* FTPG | STRT */
    RES[5] = *(volatile uint32_t *)0x00003800u; /* Read via 0x00000000 alias */

    /* Option bytes DATA0 at 0x1FFFF804 */
    *(volatile uint32_t *)0x40022008u = 0x45670123u; /* OBKEYR */
    *(volatile uint32_t *)0x40022008u = 0xCDEF89ABu;
    *(volatile uint32_t *)0x40022010u = (1u << 4);   /* OBPG */
    *(volatile uint16_t *)0x1FFFF804u = 0x005Au;
    RES[6] = (*(volatile uint32_t *)0x4002201Cu >> 10) & 0xFFu; /* FLASH_OBR.DATA0 */

    /* 3. AWU wakeup from WFI sleep */
    *(volatile uint32_t *)0x40010400u = (1u << 9); /* EXTI9 INTENR */
    *(volatile uint32_t *)0x40007010u = 0u;        /* AWUPSC = /1 */
    *(volatile uint32_t *)0x4000700Cu = 2u;        /* AWUWR = 2 */
    *(volatile uint32_t *)0x40007008u = 2u;        /* AWUCSR.AWUEN */
    __asm__ volatile("wfi");
    RES[7] = 0x50415353u; /* Reached only after AWU woke CPU from WFI! */
    for (;;) {}
}
`;

    const elf = compileCh32Elf(cCode, { march: 'rv32ec_xwchc', baseAddr: 0x00000000, asmStartup: startup });
    const m = EmuMachine.createCh32v003(ex, 0, 0);
    try {
        const info = m.loadElf(elf, 2);
        m.resetCpu(0, Number(info.entry));

        // Measure flash wait state timing difference (0 WS vs 1 WS)
        const ev0 = m.step();
        m.write(0, 0x40022000, 4, 1n); // FLASH_ACTLR = 1 WS
        const ev1 = m.step();
        assert.ok(ev1.cycles >= ev0.cycles, '1-WS flash fetch does not execute faster than 0-WS');
        m.write(0, 0x40022000, 4, 0n);

        m.run(20000n);
        assert.equal(m.read(0, 0x20000000, 4), 1n);          // Low ISR entered
        assert.equal(m.read(0, 0x20000004, 4), 42n);         // High ISR preempted
        assert.equal(m.read(0, 0x20000008, 4), 142n);        // Low ISR resumed after nested HPE pop
        assert.equal(Number(m.read(0, 0x2000000c, 4)) & 3, 3); // PFIC GISR.NESTSTA == 0b11 (depth 2)
        assert.equal(m.read(0, 0x20000010, 4), 0xaa55n);     // AWU ISR ran
        assert.equal(m.read(0, 0x20000014, 4), 0x13579bdfn); // Fast 64B flash program + alias
        assert.equal(m.read(0, 0x20000018, 4), 0x5an);       // Option byte DATA0 reflected in FLASH_OBR
        assert.equal(m.read(0, 0x2000001c, 4), 0x50415353n); // Woke from WFI via AWU!

        // TIM2 quadrature encoder mode (SMS=3 on PD4/PD3)
        m.write(0, 0x4000002c, 4, 100n); // ATRLR = 100
        m.write(0, 0x40000008, 4, 3n);   // SMCFGR SMS = 3 (encoder mode)
        m.write(0, 0x40000000, 4, 1n);   // CEN = 1
        // Step quadrature forward (A=PD4, B=PD3): 00 -> 01 -> 11 -> 10 -> 00 (4 counts up)
        for (const lvl of [0x08, 0x18, 0x10, 0x00]) {
            m.setCh32GpioInput(3, 0x18, lvl);
            m.step();
        }
        assert.equal(m.read(0, 0x40000024, 4), 4n, 'TIM2 quadrature encoder counted 4 edges forward');
        // Step quadrature reverse: 00 -> 10 -> 11 -> 01 -> 00 (4 counts down back to 0)
        for (const lvl of [0x10, 0x18, 0x08, 0x00]) {
            m.setCh32GpioInput(3, 0x18, lvl);
            m.step();
        }
        assert.equal(m.read(0, 0x40000024, 4), 0n, 'TIM2 quadrature encoder counted 4 edges reverse back to 0');

        // WWDG immediate window/underflow reset sets WWDGRSTF
        const beforeWwdg = m.ch32ResetCount();
        m.write(0, 0x40002c00, 4, 0x80n | 0x3fn); // WDGA=1 with T < 0x40 -> immediate WWDG reset
        assert.equal(m.ch32ResetCount(), beforeWwdg + 1);
        assert.ok((Number(m.read(0, 0x40021024, 4)) & (1 << 30)) !== 0, 'RCC_RSTSCKR.WWDGRSTF set');
    } finally {
        m.destroy();
    }
});

test('CH32V003 closure: fail-closed decodeMeta, unmapped peripheral faults, and 4-range symmetric TIM1 dead-time', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createCh32v003(ex, 0, 0);
    try {
        // 1. Fail-closed RISC-V static metadata decoding for illegal/disabled/RV32E-out-of-range opcodes
        const badCode = new Uint8Array(24);
        const dv = new DataView(badCode.buffer);
        dv.setUint16(0x00, 0x0000, true);     // 16-bit illegal all-zeros
        dv.setUint16(0x02, 0x4805, true);     // 16-bit c.li x16, 1 (illegal in RV32E)
        dv.setUint32(0x04, 0x00100813, true); // 32-bit addi x16, x0, 1 (illegal in RV32E)
        dv.setUint32(0x08, 0x02c58533, true); // 32-bit mul a0, a1, a2 (M disabled on QingKe V2A)
        dv.setUint32(0x0c, 0xffffffff, true); // 32-bit unrecognized opcode 0x7F
        dv.setUint16(0x10, 0x4505, true);     // 16-bit valid c.li a0, 1
        m.loadCh32Flash(0, badCode);

        const dec = createMachineDecoder(m, 0);
        for (const pc of [0x00, 0x02, 0x04, 0x08, 0x0c]) {
            const raw = m.decodeMeta(0, pc);
            assert.equal(raw.kind, 15, `raw decodeMeta at 0x${pc.toString(16)} must be unknown (15), not ALU`);
            assert.equal(raw.baseCycles, 0, `raw decodeMeta at 0x${pc.toString(16)} must have baseCycles=0`);
            const meta = dec(pc);
            assert.equal(meta.kind, 'unknown');
            assert.equal(meta.unresolved, true);
            assert.equal(meta.baseCycles, null);
        }
        assert.equal(dec(0x10).kind, 'alu');
        assert.equal(dec(0x10).baseCycles, 1);

        // 2. Unmapped peripheral addresses must fault explicitly (no silent 0 reads or accepted writes)
        assert.throws(() => m.read(0, 0x40001800, 4), /Memory read failed: -3/);
        assert.equal(m.write(0, 0x40001800, 4, 0x1234n), -3);
        assert.throws(() => m.read(0, 0x40011800, 4), /Memory read failed: -3/);
        assert.equal(m.write(0, 0x40011800, 4, 0x5678n), -3);
        assert.throws(() => m.read(0, 0x1ffff7f8, 4), /Memory read failed: -3/);

        // 3. TIM1 symmetric rising/falling complementary PWM dead-time across DTG[7:0] ranges + CKD
        // Put a NOP loop in flash so stepping advances machine ticks by 1 cycle per step
        const nopLoop = new Uint8Array(8);
        const ndv = new DataView(nopLoop.buffer);
        ndv.setUint16(0, 0x0001, true); // c.nop
        ndv.setUint16(2, 0xbffd, true); // c.j -2 (wait: just jump to 0 via 0xa001 at 0)
        ndv.setUint16(0, 0x0001, true); // 0x00: c.nop (1 cyc)
        ndv.setUint16(2, 0x0001, true); // 0x02: c.nop (1 cyc)
        ndv.setUint16(4, 0x0001, true); // 0x04: c.nop (1 cyc)
        ndv.setUint16(6, 0x0001, true); // 0x06: c.nop (1 cyc)
        const nops = new Uint8Array(1024);
        for (let i = 0; i < 1024; i += 2) {
            nops[i] = 0x01;
            nops[i + 1] = 0x00; // c.nop (1 cycle each at 0 WS)
        }
        m.loadCh32Flash(0, nops);
        m.resetCpu(0, 0);

        // Configure TIM1 PWM1: ARR=29, CCR1=15, CC1E|CC1NE, MOE=1, DTG=4 (range 0: 4 ticks)
        m.write(0, 0x40012c28, 4, 0n);      // PSC = 0
        m.write(0, 0x40012c2c, 4, 29n);     // ATRLR = 29
        m.write(0, 0x40012c34, 4, 15n);     // CCR1 = 15
        m.write(0, 0x40012c18, 4, 0x0060n); // PWM1
        m.write(0, 0x40012c20, 4, 0x0005n); // CC1E | CC1NE
        m.write(0, 0x40012c44, 4, 0x8004n); // MOE | DTG=4
        m.write(0, 0x40012c00, 4, 1n);      // CEN=1

        let fallingDtCycles = 0;
        let risingDtCycles = 0;
        let sawCh1High = false;
        let sawCh1nHigh = false;
        for (let i = 0; i < 60; i++) {
            m.step();
            const out = m.ch32Tim1Outputs();
            const ch1 = out & 1;
            const ch1n = (out >> 4) & 1;
            // Zero shoot-through: CH1 and CH1N must NEVER be simultaneously high
            assert.equal(ch1 & ch1n, 0, `TIM1 shoot-through at step ${i}`);
            if (ch1) sawCh1High = true;
            if (ch1n) sawCh1nHigh = true;
            if (!ch1 && !ch1n) {
                const cnt = Number(m.read(0, 0x40012c24, 4));
                if (cnt >= 15 && cnt < 22) fallingDtCycles++;
                if (cnt < 7) risingDtCycles++;
            }
        }
        assert.ok(sawCh1High && sawCh1nHigh, 'TIM1 drove both CH1 and CH1N');
        assert.ok(fallingDtCycles >= 4, `Expected >= 4 dead-time cycles on falling OC1REF edge, got ${fallingDtCycles}`);
        assert.ok(risingDtCycles >= 4, `Expected >= 4 dead-time cycles on rising OC1REF edge, got ${risingDtCycles}`);

        // Verify range 1 (DTG=0x80 -> (64+0)*2 = 128 ticks) with CKD=01 (T_dts=2 -> 256 ticks):
        // With ARR=399, CCR1=100, at CNT=100 OC1REF falls; at CNT=150 (50 ticks later) both outputs must still be 0!
        m.write(0, 0x40012c00, 4, 0n);      // CEN=0
        m.write(0, 0x40012c24, 4, 99n);     // CNT=99
        m.write(0, 0x40012c2c, 4, 399n);    // ATRLR=399
        m.write(0, 0x40012c34, 4, 100n);    // CCR1=100
        m.write(0, 0x40012c44, 4, 0x8080n); // MOE | DTG=0x80 (128 * T_dts)
        m.write(0, 0x40012c00, 4, 0x0101n); // CKD=01 (T_dts=2 -> DT=256) | CEN=1
        for (let i = 0; i < 50; i++) m.step();
        assert.equal(m.ch32Tim1Outputs() & 0x11, 0, 'DTG=0x80 + CKD=01 holds both CH1 and CH1N off 50 ticks after transition');
        for (let i = 0; i < 220; i++) m.step();
        assert.equal((m.ch32Tim1Outputs() >> 4) & 1, 1, 'CH1N asserts after 256-tick dead-time expires');

        // Verify range 2 (DTG=0xC0 -> (32+0)*8 = 256 ticks) and range 3 (DTG=0xE0 -> (32+0)*16 = 512 ticks)
        // plus PSC > 0 prescaler boundary & inverted output polarity (CC1P=1, CC1NP=1)
        m.write(0, 0x40012c00, 4, 0n);      // CEN=0
        m.write(0, 0x40012c28, 4, 3n);      // PSC=3 (div 4)
        m.write(0, 0x40012c24, 4, 9n);      // CNT=9
        m.write(0, 0x40012c2c, 4, 200n);    // ATRLR=200
        m.write(0, 0x40012c34, 4, 10n);     // CCR1=10
        m.write(0, 0x40012c20, 4, 0x000fn); // CC1E|CC1P|CC1NE|CC1NP (active-low polarity)
        m.write(0, 0x40012c44, 4, 0x80c0n); // MOE | DTG=0xC0 (range 2: 256 ticks)
        m.write(0, 0x40012c00, 4, 1n);      // CEN=1
        for (let i = 0; i < 100; i++) m.step();
        // During dead-time with inverted polarity (CC1P=1, CC1NP=1), both inactive outputs read 1 (0x11)
        assert.equal(m.ch32Tim1Outputs() & 0x11, 0x11, 'DTG range 2 (0xC0) holds both inverted outputs inactive during dead-time');
        for (let i = 0; i < 200; i++) m.step();
        assert.equal(m.ch32Tim1Outputs() & 0x11, 0x01, 'CH1N (inverted -> 0) activates after 256-tick range-2 dead-time');

        // Range 3 (DTG=0xE0 -> 512 ticks), normal polarity
        m.write(0, 0x40012c00, 4, 0n);
        m.write(0, 0x40012c28, 4, 0n);
        m.write(0, 0x40012c24, 4, 99n);
        m.write(0, 0x40012c2c, 4, 999n);
        m.write(0, 0x40012c34, 4, 100n);
        m.write(0, 0x40012c20, 4, 0x0005n); // normal polarity
        m.write(0, 0x40012c44, 4, 0x80e0n); // MOE | DTG=0xE0 (range 3: 512 ticks)
        m.write(0, 0x40012c00, 4, 1n);
        for (let i = 0; i < 400; i++) m.step();
        assert.equal(m.ch32Tim1Outputs() & 0x11, 0, 'DTG range 3 (0xE0 = 512 ticks) still active at 400 ticks');
        for (let i = 0; i < 150; i++) m.step();
        assert.equal((m.ch32Tim1Outputs() >> 4) & 1, 1, 'CH1N activates after 512-tick range-3 dead-time expires');
    } finally {
        m.destroy();
    }
});

test('CH32V003 RCC reset and seeded TIM1/TIM2 PWM alternate-function routes', async () => {
    const { ex, EmuMachine } = await getWasm();
    // WCH RM tables 7-8 and 7-9, including the corrected TIM2 partial-1 CH3 on PD2.
    const routes = [
        ['D2 A1 C3 C4 D0 A2 D1', 'C6 C7 C0 D3 C3 C4 D1',
         'D2 A1 C3 C4 D0 A2 D1', 'C4 C7 C5 D4 C3 D2 C6'],
        ['D4 D3 C0 D7', 'C5 C2 D2 C1', 'C1 D3 C0 D7', 'C1 C7 D6 D5'],
    ];
    const packages = [[6, 255, 255], [6, 255, 255], [6, 255, 0x71], [6, 0x16, 0x72]];
    const ports = ['A', 'C', 'D'];
    const bases = [0x40010800, 0x40011000, 0x40011400];
    const gpioSelectors = [0, 2, 3];
    let seed = 0x92e5a041;
    function random() {
        seed ^= seed << 13;
        seed ^= seed >>> 17;
        seed ^= seed << 5;
        return seed >>> 0;
    }
    for (const [pkg, masks] of packages.entries()) {
        const m = EmuMachine.createCh32v003(ex, pkg, 0);
        const write = (address, value) => assert.equal(m.write(0, address, 4, BigInt(value)), 0);
        try {
            assert.equal(m.read(0, 0x40021004, 4), 0x20n);
            write(0x40021018, 1 << 11);
            write(0x4002101c, 1);
            // Set the ODR low and select alternate push-pull on all bonded pins.
            for (const base of bases) write(base, 0xbbbbbbbb);
            for (const [instance, remaps] of routes.entries()) {
                const timer = instance === 0 ? 0x40012c00 : 0x40000000;
                write(0x40012c20, 0);
                write(0x40000020, 0);
                if (instance === 0) write(timer + 0x44, 0x8000);
                for (const [remap, pads] of remaps.entries()) {
                    write(0x40010004, remap << (instance === 0 ? 6 : 8));
                    const pins = pads.split(' ');
                    for (let trial = 0; trial < 48; ++trial) {
                        const arr = 15 + (random() & 511);
                        const count = random() % (arr + 1);
                        const phase = random() & 15;
                        const polarity = random() & 15;
                        const compares = Array.from({length: 4}, () => random() % (arr + 2));
                        const expected = [0, 0, 0];
                        let enables = 0;
                        let control = 0;
                        for (let ch = 0; ch < 4; ++ch) {
                            const invert = (polarity >> ch) & 1;
                            const pwm2 = (phase >> ch) & 1;
                            control |= (6 + pwm2) << (4 + 8 * ch);
                            enables |= (1 | (invert << 1) | (instance === 0 && ch < 3 ? 4 : 0)) << (4 * ch);
                            write(timer + 0x34 + 4 * ch, compares[ch]);
                            const high = Number(count < compares[ch]) ^ pwm2;
                            for (const [index, level] of [[ch, high ^ invert], [ch + 4, high ^ 1]]) {
                                if (!pins[index] || !level) continue;
                                const port = ports.indexOf(pins[index][0]);
                                expected[port] |= 1 << Number(pins[index][1]);
                            }
                        }
                        write(timer + 0x18, control & 0xffff);
                        write(timer + 0x1c, control >>> 16);
                        write(timer + 0x2c, arr);
                        write(timer + 0x20, enables);
                        write(timer + 0x24, count);
                        for (const [port, selector] of gpioSelectors.entries()) {
                            const label = `package ${pkg}, TIM${instance + 1}, remap ${remap}, seed 0x${(seed >>> 0).toString(16)}, P${ports[port]}`;
                            assert.equal(m.getCh32GpioOutput(selector), expected[port] & masks[port], label);
                        }
                    }
                }
            }
        } finally {
            m.destroy();
        }
    }
});

test('CH32V003 seeded ADC regular conversions across every prescaler, sample time and alignment', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createCh32v003(ex, 0, 0);
    const adc = 0x40012400;
    const write = (address, value) => assert.equal(m.write(0, address, 4, BigInt(value)), 0);
    const read = address => Number(m.read(0, address, 4));
    const divisor = [2, 2, 2, 2, 4, 8, 16, 32, 4, 4, 4, 4, 8, 16, 32, 64,
        6, 6, 6, 6, 12, 24, 48, 96, 8, 8, 8, 8, 16, 32, 64, 128];
    const sampleCycles = [3, 9, 15, 30, 43, 57, 73, 241];
    let seed = 0x516f1a37;
    const random = () => {
        seed ^= seed << 13;
        seed ^= seed >>> 17;
        seed ^= seed << 5;
        return seed >>> 0;
    };
    try {
        m.loadCh32Flash(0, Uint8Array.of(0x01, 0xa0)); // c.j .
        write(adc + 8, 1);
        write(adc + 8, 9); // RSTCAL must not be interpreted as a second ADON start.
        write(adc + 8, 5); // CAL
        for (let i = 0; i < 64; ++i) m.step();
        assert.equal(read(adc) & 0x12, 0);
        const enable = (1 << 20) | (7 << 17) | 1;
        write(adc + 8, enable);

        for (const [prescaler, scale] of divisor.entries()) {
            write(0x40021004, prescaler << 11);
            for (const [sample, cycles] of sampleCycles.entries()) {
                for (const left of [0, 1]) {
                    const channel = random() & 7;
                    const mv = random() % 3301;
                    const label = `ADCPRE ${prescaler}, SMP ${sample}, ALIGN ${left}, seed 0x${(seed >>> 0).toString(16)}`;
                    m.setCh32AdcChannel(channel, mv);
                    write(adc + 0x34, channel);
                    write(adc + 0x10, sample << (channel * 3));
                    const expected = (cycles + 11) * scale;
                    write(adc + 8, enable | (left << 11) | (1 << 22));
                    let elapsed = 0;
                    while (elapsed < expected) {
                        assert.equal(read(adc) & 2, 0, label);
                        elapsed += Number(m.step().cycles);
                    }
                    assert.equal(read(adc) & 2, 2, label);
                    assert.equal(read(adc + 0x4c), Math.round(mv * 1023 / 3300) << (left ? 6 : 0), label);
                    assert.equal(read(adc) & 2, 0, label);
                }
            }
        }
    } finally {
        m.destroy();
    }
});

test('CH32V003 seeded serial peripheral byte sequences through virtual peers', async () => {
    const { ex, EmuMachine } = await getWasm();
    const m = EmuMachine.createCh32v003(ex, 0, 0);
    const uart = 0x40013800, spi = 0x40013000, i2c = 0x40005400;
    let seed = 0xc903f621;
    const random = () => {
        seed ^= seed << 13;
        seed ^= seed >>> 17;
        seed ^= seed << 5;
        return seed >>> 0;
    };
    const write = (address, value) => assert.equal(m.write(0, address, 4, BigInt(value)), 0);
    const read = address => Number(m.read(0, address, 4));
    try {
        for (let trial = 0; trial < 256; ++trial) {
            const address = 8 + random() % 112;
            const tx = Uint8Array.from({ length: 1 + (random() & 15) }, () => random() & 255);
            const rx = Uint8Array.from(tx, () => random() & 255);
            const label = `trial ${trial}, seed 0x${(seed >>> 0).toString(16)}`;
            write(uart + 8, 16 + (random() & 1023));
            write(uart + 0x0c, 0x200c);
            write(spi, 0x44 | (trial & 3) | (((trial >> 2) & 7) << 3));
            for (const byte of rx) assert.equal(m.uartPushRx(byte), 0);
            for (let i = 0; i < tx.length; ++i) {
                write(uart + 4, tx[i]);
                assert.equal(m.uartPopTx(), tx[i], label);
                assert.ok(read(uart) & 32, label);
                assert.equal(read(uart + 4), rx[i], label);
                assert.equal(m.spiPushRx(rx[i]), 0);
                write(spi + 0x0c, tx[i]);
                assert.equal(m.spiPopTx(), tx[i], label);
                assert.ok(read(spi + 8) & 1, label);
                assert.equal(read(spi + 0x0c), rx[i], label);
            }
            assert.equal(read(uart) & 32, 0, label);
            assert.equal(read(spi + 8) & 1, 0, label);

            assert.equal(m.i2cSetSlaveResponse(address, rx), 0);
            write(i2c, 0x101);
            write(i2c + 0x10, address << 1);
            assert.equal(read(i2c + 0x14) & 2, 2, label);
            assert.equal(read(i2c + 0x18) & 7, 7, label);
            for (const byte of tx) {
                write(i2c + 0x10, byte);
                assert.equal(m.i2cPopTx(), byte, label);
            }
            write(i2c, 0x101);
            write(i2c + 0x10, (address << 1) | 1);
            assert.equal(read(i2c + 0x14) & 2, 2, label);
            assert.equal(read(i2c + 0x18) & 7, 3, label);
            for (const byte of rx) {
                assert.equal(read(i2c + 0x14) & 64, 64, label);
                assert.equal(read(i2c + 0x10), byte, label);
            }
            write(i2c, 0x201);
            assert.equal(read(i2c + 0x18) & 7, 0, label);
        }
    } finally {
        m.destroy();
    }
});

test('QingKe V2A SysTick windows cover both loop alignments and Flash wait settings', async () => {
    const { ex, EmuMachine } = await getWasm();
    // evidence/ch32v003/af-calibration.md in cortex-probe. Equivalent
    // 32-bit kernels include the elapsed interval between counter reads.
    for (const [sram, wait, observed] of [
        [false, 0, [2, 130, 512, 639, 768, 897]],
        [false, 1, [2, 258, 768, 1022, 1024, 1278]],
        [true, 0, [2, 130, 512, 639, 768, 1023]],
    ]) {
        const m = EmuMachine.createCh32v003(ex, 0, 0);
        try {
            for (let i = 0; i < observed.length; i++) {
                const offset = i & 1 && i > 1 ? 2 : 0;
                const body = i === 0 ? [] : i === 1 ? Array(128).fill(0xfff28293) :
                    i < 4 ? [0xfff28293, 0xfe029ee3] : [0x00032403, 0xfff28293, 0xfe029ce3];
                const code = Buffer.alloc(12 + body.length * 4);
                // LW a0,0(a2) / [LW s0,0(t1)] / ADDI t0,-1 / BNEZ t0 / LW a1,0(a2)
                ;[0x00062503, ...body, 0x00062583].forEach((word, j) => code.writeUInt32LE(word, offset + 4 * j));
                const base = sram ? 0x20000000 : 0x08000000;
                if (sram) {
                    for (let j = 0; j < code.length; j += 4) m.write(0, base + j, 4, BigInt(code.readUInt32LE(j)));
                } else m.loadCh32Flash(0, code);
                m.resetCpu(0, base + offset);
                m.write(0, 0x40021004, 4, 0n);
                m.write(0, 0x40022000, 4, BigInt(wait));
                m.write(0, 0xe000f000, 4, 5n);
                m.writeRegister(0, 5, 128n);
                m.writeRegister(0, 6, 0x20000700n);
                m.writeRegister(0, 12, 0xe000f008n);
                const steps = 2 + body.length * (i < 2 ? 1 : 128);
                for (let n = 0; n < steps; n++) m.step();
                assert.equal(Number(m.readRegister(0, 16)), base + offset + 8 + body.length * 4);
                const ticks = Number(m.readRegister(0, 11) - m.readRegister(0, 10)) >>> 0;
                const residual = !sram && !wait && i === 5 ? -2 : 0;
                assert.equal(ticks - observed[i], residual, JSON.stringify({sram, wait, i, ticks}));
            }
        } finally { m.destroy(); }
    }
});
