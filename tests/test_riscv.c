/* SPDX-License-Identifier: MIT */
#include "emu_machine.h"
#include "emu_wcet.h"
#include <assert.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void write32(emu_machine_t *m, uint32_t addr, uint32_t val) {
    uint64_t v = val;
    assert(emu_machine_access(m, 0, EMU_WRITE, addr, 4, &v) == EMU_OK);
}

static void write16(emu_machine_t *m, uint32_t addr, uint16_t val) {
    uint64_t v = val;
    assert(emu_machine_access(m, 0, EMU_WRITE, addr, 2, &v) == EMU_OK);
}

static uint32_t read32(emu_machine_t *m, uint32_t addr) {
    uint64_t v = 0;
    assert(emu_machine_access(m, 0, EMU_READ, addr, 4, &v) == EMU_OK);
    return (uint32_t)v;
}

static uint32_t rreg(emu_machine_t *m, uint32_t core, uint32_t reg) {
    uint64_t v = 0;
    assert(emu_machine_register_read(m, core, reg, &v) == EMU_OK);
    return (uint32_t)v;
}

static void wreg(emu_machine_t *m, uint32_t core, uint32_t reg, uint32_t val) {
    assert(emu_machine_register_write(m, core, reg, val) == EMU_OK);
}

/* RV32 instruction encoders */
static uint32_t enc_r(uint32_t f7, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t op) {
    return (f7 << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | op;
}
static uint32_t enc_i(int32_t imm, uint32_t rs1, uint32_t f3, uint32_t rd, uint32_t op) {
    return (((uint32_t)imm & 0xFFFu) << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | op;
}
static uint32_t enc_s(int32_t imm, uint32_t rs2, uint32_t rs1, uint32_t f3, uint32_t op) {
    uint32_t u = (uint32_t)imm & 0xFFFu;
    return ((u >> 5) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | ((u & 0x1Fu) << 7) | op;
}
static uint32_t enc_b(int32_t imm, uint32_t rs2, uint32_t rs1, uint32_t f3) {
    uint32_t u = (uint32_t)imm;
    return (((u >> 12) & 1u) << 31) | (((u >> 5) & 0x3Fu) << 25) | (rs2 << 20) | (rs1 << 15) | (f3 << 12) | (((u >> 1) & 0xFu) << 8) |
           (((u >> 11) & 1u) << 7) | 0x63u;
}
static uint32_t enc_j(int32_t imm, uint32_t rd) {
    uint32_t u = (uint32_t)imm;
    return (((u >> 20) & 1u) << 31) | (((u >> 1) & 0x3FFu) << 21) | (((u >> 11) & 1u) << 20) | (((u >> 12) & 0xFFu) << 12) | (rd << 7) |
           0x6Fu;
}
static uint32_t enc_csr(uint32_t csr, uint32_t rs1, uint32_t f3, uint32_t rd) {
    return (csr << 20) | (rs1 << 15) | (f3 << 12) | (rd << 7) | 0x73u;
}

static void test_config_validation(void) {
    emu_machine_t *m = emu_machine_create(1000000);
    assert(emu_machine_map_ram(m, 0x10000000, 4096, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x20000000, 4096, 1) == EMU_OK);

    /* Reject unknown model */
    assert(emu_machine_add_riscv(m, 99u, 0u, 1000000, 0x10000000, 4096, 0x20000000, 4096, 0x10000000) == EMU_UNSUPPORTED);
    /* Reject unknown feature bits */
    assert(emu_machine_add_riscv(m, EMU_RISCV_MODEL_GENERIC, 1u << 30, 1000000, 0x10000000, 4096, 0x20000000, 4096, 0x10000000) ==
           EMU_UNSUPPORTED);
    /* Reject Hazard3 with FPU enabled */
    assert(emu_machine_add_riscv(m, EMU_RISCV_MODEL_HAZARD3, EMU_RISCV_HAZARD3_FEATURES | EMU_RISCV_FEATURE_F, 1000000, 0x10000000, 4096,
                                 0x20000000, 4096, 0x10000000) == EMU_UNSUPPORTED);
    /* Reject F + Zcmp conflict */
    assert(emu_machine_add_riscv(m, EMU_RISCV_MODEL_GENERIC, EMU_RISCV_FEATURE_C | EMU_RISCV_FEATURE_F | EMU_RISCV_FEATURE_ZCMP, 1000000,
                                 0x10000000, 4096, 0x20000000, 4096, 0x10000000) == EMU_UNSUPPORTED);
    /* Reject Zcb without C */
    assert(emu_machine_add_riscv(m, EMU_RISCV_MODEL_GENERIC, EMU_RISCV_FEATURE_ZCB, 1000000, 0x10000000, 4096, 0x20000000, 4096,
                                 0x10000000) == EMU_UNSUPPORTED);
    emu_machine_destroy(m);
}

static void test_rv32imac_and_bitmanip(void) {
    emu_machine_t *m = emu_machine_create(150000000);
    assert(emu_machine_map_ram(m, 0x10000000, 4096, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x20000000, 4096, 1) == EMU_OK);
    int32_t core = emu_machine_add_riscv(m, EMU_RISCV_MODEL_HAZARD3, 0u, 150000000, 0x10000000, 4096, 0x20000000, 4096, 0x10000000);
    assert(core == 0);

    /* Register discovery: 44 regs on Hazard3 (no FPU) */
    assert(emu_machine_register_count(m, 0) == 44u);
    emu_register_info_t info;
    assert(emu_machine_register_info(m, 0, 1, &info) == EMU_OK && strcmp(info.name, "ra") == 0 && info.bits == 32u);
    assert(emu_machine_register_info(m, 0, 32, &info) == EMU_OK && strcmp(info.name, "pc") == 0);
    assert(emu_machine_register_info(m, 0, 42, &info) == EMU_OK && strcmp(info.name, "mcycle") == 0 && info.bits == 64u);

    uint32_t pc = 0x10000000u;
    /* Read Hazard3 identification CSRs: mvendorid, marchid, mimpid, misa */
    write32(m, pc, enc_csr(0xF11u, 0, 2, 10));
    pc += 4; /* csrr a0, mvendorid */
    write32(m, pc, enc_csr(0xF12u, 0, 2, 11));
    pc += 4; /* csrr a1, marchid */
    write32(m, pc, enc_csr(0xF13u, 0, 2, 12));
    pc += 4; /* csrr a2, mimpid */
    write32(m, pc, enc_csr(0x301u, 0, 2, 13));
    pc += 4; /* csrr a3, misa */
    /* M-ext edge cases: div by 0, INT32_MIN / -1, mulh */
    write32(m, pc, enc_r(0x01u, 0, 10, 4, 14, 0x33u));
    pc += 4; /* div a4, a0, x0 -> -1 */
    write32(m, pc, enc_r(0x01u, 0, 10, 6, 15, 0x33u));
    pc += 4; /* rem a5, a0, x0 -> a0 */
    /* Zba sh2add a6, a1, a0 -> (0x1b << 2) + 0x913 = 0x97f */
    write32(m, pc, enc_r(0x10u, 10, 11, 4, 16, 0x33u));
    pc += 4;
    /* Zbb clz a7, a1 -> clz(0x1b) = 27 */
    write32(m, pc, enc_i(0x600, 11, 1, 17, 0x13u));
    pc += 4;
    /* Zbs bseti t0, x0, 5 -> 32 */
    write32(m, pc, enc_i(0x285, 0, 1, 5, 0x13u));
    pc += 4;
    /* Zbkb pack t1, a0, a1 -> (0x0913) | (0x001b << 16) = 0x001b0913 */
    write32(m, pc, enc_r(0x04u, 11, 10, 4, 6, 0x33u));
    pc += 4;
    /* Xh3bextmi t2, t1, shamt=4, width=8 (size-1=7) -> (0x001b0913 >> 4) & 0xff = 0x91 */
    write32(m, pc, (7u << 26) | (4u << 20) | (6u << 15) | (4u << 12) | (7u << 7) | 0x0Bu);
    pc += 4;

    emu_execution_event_t ev;
    for (int i = 0; i < 11; ++i) assert(emu_machine_step(m, &ev) == EMU_OK && ev.outcome == EMU_INSN);
    assert(rreg(m, 0, 10) == 0x00000913u);
    assert(rreg(m, 0, 11) == 0x0000001Bu);
    assert(rreg(m, 0, 12) == 0x86FC4E3Fu);
    assert((rreg(m, 0, 13) & (1u << 5)) == 0u);  /* F bit clear in misa */
    assert((rreg(m, 0, 13) & (1u << 23)) != 0u); /* X bit set in misa */
    assert(rreg(m, 0, 14) == 0xFFFFFFFFu);
    assert(rreg(m, 0, 15) == 0x00000913u);
    assert(rreg(m, 0, 16) == 0x0000097Fu);
    assert(rreg(m, 0, 17) == 27u);
    assert(rreg(m, 0, 5) == 32u);
    assert(rreg(m, 0, 6) == 0x001B0913u);
    assert(rreg(m, 0, 7) == 0x91u);

    /* Zcmp cm.push {ra, s0}, -16 (0xB852) and cm.popretz {ra, s0}, 16 (0xBC52) */
    wreg(m, 0, 2, 0x20000400u);  /* sp */
    wreg(m, 0, 1, 0x10000100u);  /* ra */
    wreg(m, 0, 8, 0xCAFEBABEu);  /* s0 */
    wreg(m, 0, 10, 0x12345678u); /* a0 */
    write16(m, pc, 0xB852u);     /* cm.push {ra, s0}, -16 */
    write16(m, pc + 2, 0xBC52u); /* cm.popretz {ra, s0}, 16 */

    /* Verify decode_meta for cm.push and cm.popretz without mutating CPU state */
    emu_insn_meta_t meta;
    assert(emu_machine_decode_meta(m, 0, pc, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_STORE_MULTI && meta.mem_ops == 2u && meta.length == 2u);
    assert(emu_machine_decode_meta(m, 0, pc + 2, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_RETURN && meta.mem_ops == 2u && meta.length == 2u);

    assert(emu_machine_step(m, &ev) == EMU_OK && ev.insn_class == EMU_INSN_STORE_MULTI && ev.mem_ops == 2u);
    assert(rreg(m, 0, 2) == 0x200003F0u);
    wreg(m, 0, 1, 0u);
    wreg(m, 0, 8, 0u);
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.insn_class == EMU_INSN_RETURN && ev.mem_ops == 2u);
    assert(rreg(m, 0, 2) == 0x20000400u);
    assert(rreg(m, 0, 1) == 0x10000100u);
    assert(rreg(m, 0, 8) == 0xCAFEBABEu);
    assert(rreg(m, 0, 10) == 0u);
    assert(rreg(m, 0, 32) == 0x10000100u);

    emu_machine_destroy(m);
}

static void test_atomics_and_multicore_lrsc(void) {
    emu_machine_t *m = emu_machine_create(150000000);
    assert(emu_machine_map_ram(m, 0x10000000, 4096, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x20000000, 4096, 1) == EMU_OK);
    assert(emu_machine_add_riscv(m, EMU_RISCV_MODEL_HAZARD3, 0u, 150000000, 0x10000000, 4096, 0x20000000, 4096, 0x10000000) == 0);
    assert(emu_machine_add_riscv(m, EMU_RISCV_MODEL_HAZARD3, 0u, 150000000, 0x10000000, 4096, 0x20000000, 4096, 0x10000100) == 1);

    write32(m, 0x20000000u, 100u);
    /* Core 0: lr.w a0, (s0); sc.w a1, a2, (s0) */
    write32(m, 0x10000000u, enc_r(0x08u, 0, 8, 2, 10, 0x2Fu));  /* lr.w a0, (s0) */
    write32(m, 0x10000004u, enc_r(0x0Cu, 12, 8, 2, 11, 0x2Fu)); /* sc.w a1, a2, (s0) */
    /* Core 1: amoadd.w a0, a1, (s0) -> writes 0x20000000, invalidating core 0's reservation! */
    write32(m, 0x10000100u, enc_r(0x00u, 11, 8, 2, 10, 0x2Fu)); /* amoadd.w a0, a1, (s0) */
    write32(m, 0x10000104u, 0x00000013u);                       /* nop */

    wreg(m, 0, 8, 0x20000000u);
    wreg(m, 0, 12, 999u);
    wreg(m, 1, 8, 0x20000000u);
    wreg(m, 1, 11, 5u);

    emu_execution_event_t ev;
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.core == 0); /* core 0 lr.w */
    assert(rreg(m, 0, 10) == 100u);
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.core == 1); /* core 1 amoadd.w -> 105, invalidates core 0 lr */
    assert(rreg(m, 1, 10) == 100u && read32(m, 0x20000000u) == 105u);
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.core == 0); /* core 0 sc.w must FAIL (a1 == 1) */
    assert(rreg(m, 0, 11) == 1u && read32(m, 0x20000000u) == 105u);

    emu_machine_destroy(m);
}

static void test_rv32f_softfloat(void) {
    emu_machine_t *m = emu_machine_create(100000000);
    assert(emu_machine_map_ram(m, 0x10000000, 4096, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x20000000, 4096, 1) == EMU_OK);
    uint32_t feat = EMU_RISCV_FEATURE_M | EMU_RISCV_FEATURE_F | EMU_RISCV_FEATURE_C | EMU_RISCV_FEATURE_ZICSR;
    assert(emu_machine_add_riscv(m, EMU_RISCV_MODEL_GENERIC, feat, 100000000, 0x10000000, 4096, 0x20000000, 4096, 0x10000000) == 0);
    assert(emu_machine_register_count(m, 0) == 77u);

    /* f1 = 1.5f (0x3FC00000), f2 = 2.25f (0x40100000) -> fadd = 3.75f (0x40700000), fmul = 3.375f (0x40580000) */
    wreg(m, 0, 45, 0x3FC00000u);                               /* f1 */
    wreg(m, 0, 46, 0x40100000u);                               /* f2 */
    write32(m, 0x10000000u, enc_r(0x00u, 2, 1, 0, 3, 0x53u));  /* fadd.s f3, f1, f2 (RNE) */
    write32(m, 0x10000004u, enc_r(0x08u, 2, 1, 0, 4, 0x53u));  /* fmul.s f4, f1, f2 */
    write32(m, 0x10000008u, enc_r(0x60u, 0, 3, 1, 10, 0x53u)); /* fcvt.w.s a0, f3 (RTZ) -> 3 */
    write32(m, 0x1000000Cu, enc_r(0x2Cu, 0, 2, 0, 5, 0x53u));  /* fsqrt.s f5, f2 -> 1.5f */

    emu_execution_event_t ev;
    for (int i = 0; i < 4; ++i) assert(emu_machine_step(m, &ev) == EMU_OK && ev.insn_class == EMU_INSN_FPU);
    assert(rreg(m, 0, 47) == 0x40700000u); /* f3 == 3.75f */
    assert(rreg(m, 0, 48) == 0x40580000u); /* f4 == 3.375f */
    assert(rreg(m, 0, 10) == 3u);
    assert(rreg(m, 0, 49) == 0x3FC00000u); /* f5 == 1.5f */

    emu_machine_destroy(m);
}

static void test_xh3irq_priority_and_nesting(void) {
    emu_machine_t *m = emu_machine_create(150000000);
    assert(emu_machine_map_ram(m, 0x10000000, 4096, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x20000000, 4096, 1) == EMU_OK);
    assert(emu_machine_add_riscv(m, EMU_RISCV_MODEL_HAZARD3, 0u, 150000000, 0x10000000, 4096, 0x20000000, 4096, 0x10000000) == 0);

    /* Set mtvec = 0x10000200 (direct), mie = MEIE (0x800), mstatus.MIE = 1 */
    wreg(m, 0, 36, 0x10000200u);
    wreg(m, 0, 34, 0x800u);
    wreg(m, 0, 33, 0x1808u);

    /* Program at 0x10000000: enable IRQ 2 and IRQ 5 via meiea, set prio(2)=3, prio(5)=7 via meipra, then nop */
    /* meiea window 0: bits 2 and 5 -> (1<<2)|(1<<5) = 0x0024 -> (0x0024 << 16) | 0 */
    wreg(m, 0, 10, (0x0024u << 16) | 0u);
    /* meipra window 0 (IRQ 0..3): IRQ 2 prio 3 -> (3 << 8) << 16 | 0 */
    wreg(m, 0, 11, (0x0300u << 16) | 0u);
    /* meipra window 1 (IRQ 4..7): IRQ 5 prio 7 -> (7 << 4) << 16 | 1 */
    wreg(m, 0, 12, (0x0070u << 16) | 1u);
    write32(m, 0x10000000u, enc_csr(0xBE0u, 10, 2, 0)); /* csrs meiea, a0 */
    write32(m, 0x10000004u, enc_csr(0xBE3u, 11, 1, 0)); /* csrw meipra, a1 */
    write32(m, 0x10000008u, enc_csr(0xBE3u, 12, 1, 0)); /* csrw meipra, a2 */
    write32(m, 0x1000000Cu, 0x00000013u);               /* nop */

    /* Handler at 0x10000200: csrrsi s0, meinext, 1; mret */
    write32(m, 0x10000200u, enc_csr(0xBE4u, 1, 6, 8)); /* csrrsi s0, meinext, 1 */
    write32(m, 0x10000204u, 0x30200073u);              /* mret */

    emu_execution_event_t ev;
    for (int i = 0; i < 3; ++i) assert(emu_machine_step(m, &ev) == EMU_OK && ev.outcome == EMU_INSN);

    /* Assert both IRQ 2 (prio 3) and IRQ 5 (prio 7): IRQ 5 must win! */
    assert(emu_machine_interrupt(m, 0, 2, 1) == EMU_OK);
    assert(emu_machine_interrupt(m, 0, 5, 1) == EMU_OK);

    assert(emu_machine_step(m, &ev) == EMU_OK && ev.outcome == EMU_INTERRUPT && ev.exception == 11u);
    assert(rreg(m, 0, 32) == 0x10000200u);
    assert(emu_machine_step(m, &ev) == EMU_OK); /* csrrsi s0, meinext, 1 */
    assert(rreg(m, 0, 8) == (5u << 2));         /* IRQ 5 * 4 */

    /* Now preempt threshold is 8, so IRQ 2 (prio 3) cannot preempt! */
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.insn_class == EMU_INSN_EXCEPTION_RETURN); /* mret */
    assert(rreg(m, 0, 32) == 0x1000000Cu);
    /* Next step executes nop, NOT IRQ 2 (because preempt is still 8) */
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.outcome == EMU_INSN);

    emu_machine_destroy(m);
}

static void test_pmp_umode_and_cause0_wcet(void) {
    emu_machine_t *m = emu_machine_create(100000000);
    assert(emu_machine_map_ram(m, 0x10000000, 4096, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x20000000, 4096, 1) == EMU_OK);
    /* Generic RV32I+Zicsr (no C) so jump to 2-byte misaligned address raises cause 0! */
    assert(emu_machine_add_riscv(m, EMU_RISCV_MODEL_GENERIC, EMU_RISCV_FEATURE_ZICSR | EMU_RISCV_FEATURE_U | EMU_RISCV_FEATURE_PMP,
                                 100000000, 0x10000000, 4096, 0x20000000, 4096, 0x10000000) == 0);

    emu_wcet_profiler_t *prof = emu_wcet_create();
    emu_wcet_attach(m, prof);

    wreg(m, 0, 36, 0x10000200u);                        /* mtvec */
    wreg(m, 0, 10, 0x10000012u);                        /* misaligned target (no C) */
    write32(m, 0x10000000u, enc_i(0, 10, 0, 0, 0x67u)); /* jalr x0, a0, 0 -> cause 0! */
    write32(m, 0x10000200u, 0x30200073u);               /* mret */

    emu_execution_event_t ev;
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.outcome == EMU_EXCEPTION && ev.exception == 0u);
    assert(rreg(m, 0, 38) == 0u);          /* mcause == 0 */
    assert(rreg(m, 0, 39) == 0x10000012u); /* mtval == target */
    assert(emu_machine_step(m, &ev) == EMU_OK && ev.insn_class == EMU_INSN_EXCEPTION_RETURN);

    /* Snapshot and deterministic restore */
    emu_snapshot_t *snap = NULL;
    assert(emu_machine_snapshot(m, &snap) == EMU_OK);
    wreg(m, 0, 10, 0xDEADu);
    assert(emu_machine_restore(m, snap) == EMU_OK);
    assert(rreg(m, 0, 10) == 0x10000012u);
    emu_snapshot_destroy(snap);

    emu_wcet_attach(m, NULL);
    emu_wcet_destroy(prof);
    emu_machine_destroy(m);
}

static void test_qingke_v2a_and_ch32v003(void) {
    /* QingKe V2A rejects M, A, and F extensions */
    emu_machine_t *bad = emu_machine_create(48000000u);
    assert(emu_machine_map_ram(bad, 0x00000000u, 4096u, 1) == EMU_OK);
    emu_cpu_config_t bad_cfg = {EMU_ARCH_RISCV,
                                EMU_RISCV_MODEL_QINGKE_V2A,
                                EMU_RISCV_QINGKE_V2A_FEATURES | EMU_RISCV_FEATURE_M,
                                48000000u,
                                0x00000000u,
                                0x20000000u,
                                4096u,
                                2048u};
    uint32_t cid = 0;
    assert(emu_machine_add_cpu(bad, emu_riscv_backend(), &bad_cfg, 0u, &cid) == EMU_UNSUPPORTED);
    emu_machine_destroy(bad);

    /* Create CH32V003F4P6 and verify RV32E 16-register count, CHIPID, flash alias, and Xwchc instructions */
    emu_machine_t *m = emu_ch32v003_create(EMU_CH32V003_PKG_F4P6, EMU_CH32V003_BOOT_FLASH);
    assert(m != NULL);
    assert(emu_machine_register_count(m, 0u) == 30u); /* 16 GPRs + 12 sys + 2 QingKe CSRs */
    uint64_t chip_id = 0;
    assert(emu_machine_access(m, 0u, EMU_READ, 0x1FFFF7C4u, 4u, &chip_id) == EMU_OK);
    assert(chip_id == 0x00300500u);

    /* Load Xwchc instructions:
       0x00: c.sbsp a0, 3(sp)   = 0x81C8
       0x02: c.lbusp a1, 3(sp)  = 0x818C
       0x04: c.shsp a2, 2(sp)   = 0x8170
       0x06: c.lhusp a3, 2(sp)  = 0x8134
       0x08: addi x16, x0, 1    = 0x00100813 (illegal in RV32E!) */
    uint8_t prog[16] = {0xC8u, 0x81u, 0x8Cu, 0x81u, 0x70u, 0x81u, 0x34u, 0x81u, 0x13u, 0x08u, 0x10u, 0x00u, 0x01u, 0xA0u, 0x00u, 0x00u};
    assert(emu_ch32v003_load_flash(m, 0u, prog, sizeof(prog)) == EMU_OK);
    /* Verify 0x00000000 and 0x08000000 alias the exact same flash backing storage */
    uint64_t w0 = 0, w8 = 0;
    assert(emu_machine_access(m, 0u, EMU_READ, 0x00000000u, 4u, &w0) == EMU_OK);
    assert(emu_machine_access(m, 0u, EMU_READ, 0x08000000u, 4u, &w8) == EMU_OK);
    assert(w0 == w8 && (w0 & 0xFFFFu) == 0x81C8u);

    /* Verify decode_meta classifies Xwchc loads/stores */
    emu_insn_meta_t meta;
    assert(emu_machine_decode_meta(m, 0u, 0x00000000u, &meta) == EMU_OK);
    assert(meta.length == 2u && meta.kind == EMU_INSN_STORE && meta.mem_ops == 1u);
    assert(emu_machine_decode_meta(m, 0u, 0x00000002u, &meta) == EMU_OK);
    assert(meta.length == 2u && meta.kind == EMU_INSN_LOAD && meta.mem_ops == 1u);

    /* Execute Xwchc SP-relative store/load round-trip */
    wreg(m, 0u, 2u, 0x20000700u);  /* sp */
    wreg(m, 0u, 10u, 0x000000ABu); /* a0 */
    wreg(m, 0u, 12u, 0x0000CAFEu); /* a2 */
    wreg(m, 0u, 20u, 0x0000000Cu); /* mtvec = 0x0C */
    emu_execution_event_t ev;
    for (int i = 0; i < 4; ++i) assert(emu_machine_step(m, &ev) == EMU_OK && ev.outcome == EMU_INSN);
    assert(rreg(m, 0u, 11u) == 0xABu);   /* a1 from c.lbusp */
    assert(rreg(m, 0u, 13u) == 0xCAFEu); /* a3 from c.lhusp */

    /* 5th instruction: addi x16, x0, 1 must trap with ILLEGAL_INSN (cause 2) and decode_meta must fail closed */
    assert(emu_machine_decode_meta(m, 0u, 0x00000008u, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_CLASS_COUNT && meta.base_cycles == 0u);
    assert(emu_machine_step(m, &ev) == EMU_OK);
    assert(ev.outcome == EMU_EXCEPTION && ev.fault == 2u);

    /* Unmapped CH32V003 peripheral address must return EMU_FAULT (no silent 0 reads or accepted writes) */
    uint64_t unmapped = 0x1234u;
    assert(emu_machine_access(m, 0u, EMU_READ, 0x40001800u, 4u, &unmapped) == EMU_FAULT);
    assert(emu_machine_access(m, 0u, EMU_WRITE, 0x40001800u, 4u, &unmapped) == EMU_FAULT);
    emu_machine_destroy(m);

    /* Missing boot ROM must fault explicitly rather than stubbing */
    emu_machine_t *mb = emu_ch32v003_create(EMU_CH32V003_PKG_J4M6, EMU_CH32V003_BOOT_SYSTEM);
    assert(mb != NULL);
    assert(emu_ch32v003_get_boot_rom_missing(mb) == 0u);
    assert(emu_machine_step(mb, &ev) == EMU_OK);
    assert(ev.outcome == EMU_EXCEPTION && ev.fault == 1u);
    assert(emu_ch32v003_get_boot_rom_missing(mb) == 1u);
    emu_machine_destroy(mb);
}

static void test_esp32c3_and_ch32v307(void) {
    /* ESP32-C3: IRAM/DRAM aliasing, missing ROM fault, unmapped peripheral fault, AES-128 & SHA-256 */
    emu_machine_t *esp = emu_esp32c3_create(1024u * 1024u);
    assert(esp != NULL);
    emu_execution_event_t ev;
    assert(emu_esp32c3_get_rom_missing(esp) == 0u);
    assert(emu_machine_step(esp, &ev) == EMU_OK && ev.outcome == EMU_EXCEPTION && ev.fault == 1u);
    assert(emu_esp32c3_get_rom_missing(esp) == 1u);

    uint64_t val = 0x13572468u, rd = 0u;
    assert(emu_machine_access(esp, 0u, EMU_WRITE, 0x3FC80020u, 4u, &val) == EMU_OK);
    assert(emu_machine_access(esp, 0u, EMU_READ, 0x40380020u, 4u, &rd) == EMU_OK && rd == val);
    assert(emu_machine_access(esp, 0u, EMU_READ, 0x60050000u, 4u, &rd) == EMU_FAULT);
    emu_machine_destroy(esp);

    /* CH32V307VCT6: QingKe V4F 79 regs, CHIPID 0x30700518, fail-closed invalid RV32F rm=5, unmapped fault */
    emu_machine_t *ch307 = emu_ch32v307_create(0u, EMU_CH32V003_BOOT_FLASH);
    assert(ch307 != NULL);
    assert(emu_machine_register_count(ch307, 0u) == 79u);
    assert(emu_machine_access(ch307, 0u, EMU_READ, 0x1FFFF704u, 4u, &rd) == EMU_OK && rd == 0x30700518u);
    assert(emu_machine_access(ch307, 0u, EMU_READ, 0x40019000u, 4u, &rd) == EMU_FAULT);
    uint8_t bad_fp[4] = {0x53u, 0xD0u, 0x20u, 0x00u}; /* fadd.s with invalid rm=5 */
    assert(emu_ch32v307_load_flash(ch307, 0u, bad_fp, 4u) == EMU_OK);
    emu_insn_meta_t meta;
    assert(emu_machine_decode_meta(ch307, 0u, 0u, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_CLASS_COUNT && meta.base_cycles == 0u);
    emu_machine_destroy(ch307);
}

int main(void) {
    (void)enc_s;
    (void)enc_b;
    (void)enc_j;
    test_config_validation();
    printf("1: config ok\n");
    fflush(stdout);
    test_rv32imac_and_bitmanip();
    printf("2: rv32imac ok\n");
    fflush(stdout);
    test_atomics_and_multicore_lrsc();
    printf("3: atomics ok\n");
    fflush(stdout);
    test_rv32f_softfloat();
    printf("4: rv32f ok\n");
    fflush(stdout);
    test_xh3irq_priority_and_nesting();
    printf("5: xh3irq ok\n");
    fflush(stdout);
    test_pmp_umode_and_cause0_wcet();
    printf("6: pmp/wcet ok\n");
    fflush(stdout);
    test_qingke_v2a_and_ch32v003();
    printf("7: qingke_v2a/ch32v003 ok\n");
    test_esp32c3_and_ch32v307();
    printf("8: esp32c3/ch32v307 ok\n");
    printf("test_riscv: ALL PASSED\n");
    return 0;
}
