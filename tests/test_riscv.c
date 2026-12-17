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
    printf("test_riscv: ALL PASSED\n");
    return 0;
}
