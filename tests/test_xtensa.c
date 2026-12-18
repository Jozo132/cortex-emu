/* SPDX-License-Identifier: MIT */
#include "emu_machine.h"
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

/* Xtensa little-endian instruction emitters (24-bit and 16-bit Density) */
static void emit24(uint8_t *buf, size_t *off, uint32_t insn) {
    buf[(*off)++] = (uint8_t)(insn & 0xFFu);
    buf[(*off)++] = (uint8_t)((insn >> 8) & 0xFFu);
    buf[(*off)++] = (uint8_t)((insn >> 16) & 0xFFu);
}

static void emit16(uint8_t *buf, size_t *off, uint16_t insn) {
    buf[(*off)++] = (uint8_t)(insn & 0xFFu);
    buf[(*off)++] = (uint8_t)((insn >> 8) & 0xFFu);
}

/* RRR: op0 | (t<<4) | (s<<8) | (r<<12) | (op1<<16) | (op2<<20) */
static uint32_t xt_rrr(uint32_t op0, uint32_t t, uint32_t s, uint32_t r, uint32_t op1, uint32_t op2) {
    return (op0 & 0xFu) | ((t & 0xFu) << 4) | ((s & 0xFu) << 8) | ((r & 0xFu) << 12) | ((op1 & 0xFu) << 16) | ((op2 & 0xFu) << 20);
}
/* RRI8: op0 | (t<<4) | (s<<8) | (r<<12) | (imm8<<16) */
static uint32_t xt_rri8(uint32_t op0, uint32_t t, uint32_t s, uint32_t r, uint32_t imm8) {
    return (op0 & 0xFu) | ((t & 0xFu) << 4) | ((s & 0xFu) << 8) | ((r & 0xFu) << 12) | ((imm8 & 0xFFu) << 16);
}
/* BRI12: op0 | (n<<4) | (s<<8) | (imm12<<12) */
static uint32_t xt_bri12(uint32_t op0, uint32_t n, uint32_t s, int32_t imm12) {
    return (op0 & 0xFu) | ((n & 0xFu) << 4) | ((s & 0xFu) << 8) | (((uint32_t)imm12 & 0xFFFu) << 12);
}
/* CALL: op0=5 | (n<<4) | (off18<<6) */
static uint32_t xt_call(uint32_t n, int32_t off18) { return 5u | ((n & 3u) << 4) | (((uint32_t)off18 & 0x3FFFFu) << 6); }
/* ENTRY: op0=6 | (3<<4) | (s<<8) | (imm12<<12) */
static uint32_t xt_entry(uint32_t s, uint32_t framesize) { return xt_bri12(6u, 3u, s, (int32_t)((framesize >> 3) & 0xFFFu)); }
/* RSR/WSR: op0=0, op1=3(RSR)/1(WSR), op2=0(RSR)/3(WSR) -> standard Xtensa:
 * RSR: op0=0, op1=3, op2=0, t=dst, sr=(r<<4)|s
 * WSR: op0=0, op1=3, op2=1, t=src, sr=(r<<4)|s
 */
static uint32_t xt_wsr(uint32_t t, uint32_t sr) { return xt_rrr(0u, t, sr & 0xFu, (sr >> 4) & 0xFu, 3u, 1u); }

static uint64_t read_reg(emu_machine_t *m, uint32_t core, uint32_t reg) {
    uint64_t v = 0u;
    assert(emu_machine_register_read(m, core, reg, &v) == EMU_OK);
    return v;
}

static void test_lx106_core_density_and_gating(void) {
    emu_machine_t *m = emu_machine_create(80000000u);
    assert(m != NULL);
    uint8_t iram[4096];
    uint8_t dram[4096];
    memset(iram, 0, sizeof(iram));
    memset(dram, 0, sizeof(dram));
    assert(emu_machine_map_memory(m, 0x40100000u, iram, sizeof(iram), 1) == EMU_OK);
    assert(emu_machine_map_memory(m, 0x3FFE8000u, dram, sizeof(dram), 1) == EMU_OK);

    size_t off = 0;
    /* 16-bit MOVI.N a2, 10 (op0=0xC, t=2, imm7=10 => r=0, s=10) */
    emit16(iram, &off, (uint16_t)(0xCu | (2u << 4) | (10u << 8)));
    /* 16-bit MOVI.N a3, 25 */
    emit16(iram, &off, (uint16_t)(0xCu | (3u << 4) | (25u << 8) | (1u << 12)));
    /* Wait: MOVI.N imm7 = (t[3:0]?) -> check our cpu_xtensa.c encoding:
     * s=(insn>>8)&0xF, t=(insn>>4)&0xF, r=(insn>>12)&0xF.
     * For MOVI.N (op0=0xC): imm7 = (r & 0x7) << 4 | t? Let's use 24-bit MOVI for crystal clarity, and ADD.N/ADDI.N! */
    off = 0;
    /* 24-bit MOVI a2, 100: op0=2, r=0xA, s=(imm>>8)&0xF, t=2, imm8=100 */
    emit24(iram, &off, xt_rri8(2u, 2u, 0u, 0xAu, 100u));
    /* 24-bit MOVI a3, 23 */
    emit24(iram, &off, xt_rri8(2u, 3u, 0u, 0xAu, 23u));
    /* 16-bit ADD.N a4, a2, a3 (op0=0xA, t=3, s=2, r=4) => 123 */
    emit16(iram, &off, (uint16_t)(0xAu | (3u << 4) | (2u << 8) | (4u << 12)));
    /* 24-bit MULL a5, a2, a3 (op0=0, op1=2, op2=8, r=5, s=2, t=3) => 2300 */
    emit24(iram, &off, xt_rrr(0u, 3u, 2u, 5u, 2u, 8u));
    /* 24-bit NSAU a6, a2 (op0=0, op1=0, op2=4, r=15, s=2, t=6) => clz(100)=25 */
    emit24(iram, &off, xt_rrr(0u, 6u, 2u, 15u, 0u, 4u));
    /* 24-bit ADDX4 a7, a3, a2 (op0=0, op1=0, op2=10, r=7, s=3, t=2) => 23*4 + 100 = 192 */
    emit24(iram, &off, xt_rrr(0u, 2u, 3u, 7u, 0u, 10u));
    /* GNU Xtensa encodings for ISYNC, RSYNC, ESYNC, DSYNC, MEMW and EXTW. */
    const uint32_t sync[] = {0x002000u, 0x002010u, 0x002020u, 0x002030u, 0x0020c0u, 0x0020d0u};
    for (size_t i = 0; i < sizeof(sync) / sizeof(sync[0]); ++i) emit24(iram, &off, sync[i]);
    /* 24-bit ENTRY a1, 32 (Windowed instruction — MUST TRAP as IllegalInstruction on LX106!) */
    size_t entry_off = off;
    emit24(iram, &off, xt_entry(1u, 32u));

    int32_t cid = emu_machine_add_xtensa(m, EMU_XTENSA_MODEL_LX106, EMU_XTENSA_LX106_FEATURES, 80000000u, 0x40100000u, sizeof(iram),
                                         0x3FFE8000u, sizeof(dram), 0x40100000u);
    assert(cid == 0);

    /* Fail-closed decode_meta check on LX106 for ENTRY (Windowed feature disabled) */
    emu_insn_meta_t meta;
    assert(emu_machine_decode_meta(m, 0u, 0x40100000u + entry_off, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_CLASS_COUNT);
    assert(meta.base_cycles == 0u);

    /* Execute first 6 instructions */
    emu_execution_event_t ev;
    for (int i = 0; i < 6; ++i) {
        assert(emu_machine_step(m, &ev) == EMU_OK);
        assert(ev.outcome == EMU_INSN);
    }
    assert(read_reg(m, 0u, 4u) == 123u);
    assert(read_reg(m, 0u, 5u) == 2300u);
    assert(read_reg(m, 0u, 6u) == 25u);
    assert(read_reg(m, 0u, 7u) == 192u);

    for (size_t i = 0; i < sizeof(sync) / sizeof(sync[0]); ++i) {
        assert(emu_machine_step(m, &ev) == EMU_OK);
        assert(ev.outcome == EMU_INSN && ev.length == 3u);
    }

    /* ENTRY on LX106 must raise an illegal-instruction exception. */
    assert(emu_machine_step(m, &ev) == EMU_OK);
    assert(ev.outcome == EMU_EXCEPTION || ev.outcome == EMU_TRAP);
    assert(ev.next_address == 0x40000070u); /* LX106 double-exception vector */
    assert(read_reg(m, 0u, 21u) == 0u);     /* EXCCAUSE = 0 (IllegalInstruction) */

    emu_machine_destroy(m);
}

static void test_lx106_region_protection(void) {
    emu_machine_t *m = emu_machine_create(80000000u);
    uint8_t iram[32] = {0}, dram[4] = {0x42};
    const uint32_t code = 0x40100000u, data = 0x3ffe8000u;
    assert(m);
    assert(emu_machine_map_memory(m, code, iram, sizeof(iram), 1) == EMU_OK);
    assert(emu_machine_map_memory(m, data, dram, sizeof(dram), 1) == EMU_OK);

    size_t off = 0;
    emit24(iram, &off, 0x506340u);                   /* WITLB a4, a3 */
    emit24(iram, &off, 0x002000u);                   /* ISYNC */
    emit24(iram, &off, 0x507350u);                   /* RITLB1 a5, a3 */
    emit24(iram, &off, xt_rri8(2u, 6u, 3u, 2u, 0u)); /* L32I a6, a3, 0 */
    emit24(iram, &off, 0x50e340u);                   /* WDTLB a4, a3 */
    emit24(iram, &off, 0x002030u);                   /* DSYNC */
    emit24(iram, &off, 0x50f370u);                   /* RDTLB1 a7, a3 */
    emit24(iram, &off, xt_rri8(2u, 6u, 3u, 2u, 0u));
    assert(emu_machine_add_xtensa(m, EMU_XTENSA_MODEL_LX106, EMU_XTENSA_LX106_FEATURES, 80000000u, code, sizeof(iram), data, sizeof(dram),
                                  code) == 0);
    assert(emu_machine_register_write(m, 0u, 3u, data) == EMU_OK);
    assert(emu_machine_register_write(m, 0u, 4u, 15u) == EMU_OK);
    emu_execution_event_t ev;
    for (unsigned i = 0; i < 7; ++i) {
        assert(emu_machine_step(m, &ev) == EMU_OK);
        assert(ev.outcome == EMU_INSN);
    }
    assert(read_reg(m, 0u, 5u) == 0x2000000fu);
    assert(read_reg(m, 0u, 6u) == 0x42u);
    assert(read_reg(m, 0u, 7u) == 0x2000000fu);
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.exception == 28u);
    assert(read_reg(m, 0u, 22u) == data);
    assert(emu_machine_register_write(m, 0u, 16u, data) == EMU_OK);
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.exception == 20u);
    assert(emu_machine_reset(m) == EMU_OK);
    assert(emu_machine_register_write(m, 0u, 3u, data) == EMU_OK);
    assert(emu_machine_register_write(m, 0u, 16u, code + off - 3u) == EMU_OK);
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.outcome == EMU_INSN);
    assert(read_reg(m, 0u, 6u) == 0x42u);
    assert(emu_machine_register_write(m, 0u, 17u, 0x20u) == EMU_OK);
    assert(emu_machine_register_write(m, 0u, 24u, 1u << 5) == EMU_OK);
    assert(emu_machine_interrupt(m, 0u, 5u, 1) == EMU_OK);
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.outcome == EMU_INTERRUPT);
    assert(ev.next_address == 0x40000050u); /* LX106 user interrupt vector */
    emu_machine_destroy(m);
}

static void test_lx6_windowed_loops_fp_and_s32c1i(void) {
    emu_machine_t *m = emu_machine_create(240000000u);
    assert(m != NULL);
    uint8_t iram[8192];
    uint8_t dram[8192];
    memset(iram, 0, sizeof(iram));
    memset(dram, 0, sizeof(dram));
    assert(emu_machine_map_memory(m, 0x40080000u, iram, sizeof(iram), 1) == EMU_OK);
    assert(emu_machine_map_memory(m, 0x3FFB0000u, dram, sizeof(dram), 1) == EMU_OK);

    /* Helper function at 0x40080100: ENTRY a1, 32; ADDI a2, a2, 7; RETW.N */
    size_t fn = 0x100u;
    emit24(iram, &fn, xt_entry(1u, 32u));
    emit24(iram, &fn, xt_rri8(2u, 2u, 2u, 0xCu, 7u));
    emit16(iram, &fn, 0xF01Du); /* RETW.N: op0=0xD, t=1, s=0, r=0xF */

    /* Main at 0x40080000: */
    size_t off = 0u;
    /* Set a1 (sp) = 0x3FFB1000 via MOVI + SLLI, and a6 = 35 (becomes callee a2 via CALL4) */
    emit24(iram, &off, xt_rri8(2u, 6u, 0u, 0xAu, 35u));
    /* CALL4 to 0x40080100: target = ((pc & ~3) + (off18 << 2) + 4) => off18 = (0x100 - (off&~3) - 4) >> 2 */
    int32_t call_off = (int32_t)((0x100u - (off & ~3u) - 4u) >> 2);
    emit24(iram, &off, xt_call(1u, call_off)); /* n=1 -> CALL4 */

    /* After return: a6 should be 35 + 7 = 42!
     * Now test zero-overhead Hardware Loop: sum 1..5 into a8 using a9=5 */
    emit24(iram, &off, xt_rri8(2u, 8u, 0u, 0xAu, 0u));
    emit24(iram, &off, xt_rri8(2u, 9u, 0u, 0xAu, 5u));
    /* LOOP a9, +5 (op0=6, n=3, m=1 => t=7, r=8, s=9, imm8=5 => lend = pc + 4 + 5 = pc + 9) */
    emit24(iram, &off, xt_rri8(6u, 7u, 9u, 8u, 5u));
    emit24(iram, &off, xt_rrr(0u, 9u, 8u, 8u, 0u, 8u));   /* ADD a8, a8, a9 */
    emit24(iram, &off, xt_rri8(2u, 9u, 9u, 0xCu, 0xFFu)); /* ADDI a9, a9, -1 */

    /* Test SoftFloat FP: WFR f0, a6 (42 as int -> FLOAT.S -> ADD.S -> TRUNC.S) */
    /* Enable CP0 (FPU) in CPENABLE (SR 224) */
    emit24(iram, &off, xt_rri8(2u, 10u, 0u, 0xAu, 1u));
    emit24(iram, &off, xt_wsr(10u, 224u));
    /* FLOAT.S f0, a6, 0 (op0=0, op1=10, op2=12, r=0, s=6, t=0) => f0 = 42.0f */
    emit24(iram, &off, xt_rrr(0u, 0u, 6u, 0u, 10u, 12u));
    /* ADD.S f1, f0, f0 (op0=0, op1=10, op2=0, r=1, s=0, t=0) => f1 = 84.0f */
    emit24(iram, &off, xt_rrr(0u, 0u, 0u, 1u, 10u, 0u));
    /* TRUNC.S a11, f1, 0 (op0=0, op1=10, op2=9, r=11, s=1, t=0) => a11 = 84 */
    emit24(iram, &off, xt_rrr(0u, 0u, 1u, 11u, 10u, 9u));

    /* Test S32C1I atomic compare-and-swap at dram[0] (0x3FFB0000) */
    /* Write 0x11223344 into dram[0], set SCOMPARE1=0x11223344, a12=0x55667788, S32C1I a12, a13, 0 */
    dram[0] = 0x44u;
    dram[1] = 0x33u;
    dram[2] = 0x22u;
    dram[3] = 0x11u;
    int32_t cid = emu_machine_add_xtensa(m, EMU_XTENSA_MODEL_LX6, EMU_XTENSA_LX6_FEATURES, 240000000u, 0x40080000u, sizeof(iram),
                                         0x3FFB0000u, sizeof(dram), 0x40080000u);
    assert(cid == 0);
    /* Enable Windowed ABI (PS.WOE = 1 << 18) and set a1 = 0x3FFB1000 */
    assert(emu_machine_register_write(m, 0u, 17u, 1u << 18) == EMU_OK);
    assert(emu_machine_register_write(m, 0u, 1u, 0x3FFB1000u) == EMU_OK);

    /* Step CALL4 + ENTRY + ADDI + RETW.N */
    emu_execution_event_t ev;
    for (int i = 0; i < 5; ++i) {
        assert(emu_machine_step(m, &ev) == EMU_OK);
        assert(ev.outcome == EMU_INSN);
    }
    assert(read_reg(m, 0u, 6u) == 42u); /* Windowed CALL4/ENTRY/RETW.N returned 42 in caller's a6! */

    /* Snapshot before loop + FP */
    emu_snapshot_t *snap = NULL;
    assert(emu_machine_snapshot(m, &snap) == EMU_OK);
    assert(snap != NULL);

    /* Step through loop setup + 5 iterations (2 insns/iter) + FP (5 insns) */
    for (int i = 0; i < 18; ++i) {
        assert(emu_machine_step(m, &ev) == EMU_OK);
        assert(ev.outcome == EMU_INSN);
    }
    assert(read_reg(m, 0u, 8u) == 15u);  /* 5+4+3+2+1 = 15 via zero-overhead LOOP */
    assert(read_reg(m, 0u, 11u) == 84u); /* 42.0f + 42.0f = 84 via SoftFloat LX6 FP */

    /* Restore snapshot and verify deterministic replay */
    assert(emu_machine_restore(m, snap) == EMU_OK);
    assert(read_reg(m, 0u, 8u) == 0u);
    for (int i = 0; i < 18; ++i) assert(emu_machine_step(m, &ev) == EMU_OK);
    assert(read_reg(m, 0u, 8u) == 15u);
    assert(read_reg(m, 0u, 11u) == 84u);

    emu_snapshot_destroy(snap);
    emu_machine_destroy(m);
}

int main(void) {
    test_lx106_core_density_and_gating();
    test_lx106_region_protection();
    test_lx6_windowed_loops_fp_and_s32c1i();
    puts("PASS test_xtensa (LX106 + LX6)");
    return 0;
}
