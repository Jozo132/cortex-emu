/* SPDX-License-Identifier: MIT */
#ifndef RISCV_INTERNAL_H
#define RISCV_INTERNAL_H
#include "emu_machine.h"
#include <stddef.h>
#include <stdint.h>

/* Privilege modes */
#define RV_PRIV_U 0u
#define RV_PRIV_M 3u

/* Synchronous exception causes */
#define RV_CAUSE_INSN_MISALIGNED 0u
#define RV_CAUSE_INSN_ACCESS_FAULT 1u
#define RV_CAUSE_ILLEGAL_INSN 2u
#define RV_CAUSE_BREAKPOINT 3u
#define RV_CAUSE_LOAD_MISALIGNED 4u
#define RV_CAUSE_LOAD_ACCESS_FAULT 5u
#define RV_CAUSE_STORE_MISALIGNED 6u
#define RV_CAUSE_STORE_ACCESS_FAULT 7u
#define RV_CAUSE_ECALL_U 8u
#define RV_CAUSE_ECALL_M 11u

/* Interrupt causes (bit 31 set in mcause) */
#define RV_IRQ_MSI 3u
#define RV_IRQ_MTI 7u
#define RV_IRQ_MEI 11u
#define RV_MCAUSE_IRQ_BIT 0x80000000u

/* mstatus bits (RV32) */
#define RV_MSTATUS_MIE (1u << 3)
#define RV_MSTATUS_MPIE (1u << 7)
#define RV_MSTATUS_MPP_SHIFT 11u
#define RV_MSTATUS_MPP_MASK (3u << 11)
#define RV_MSTATUS_FS_SHIFT 13u
#define RV_MSTATUS_FS_MASK (3u << 13)
#define RV_MSTATUS_MPRV (1u << 17)
#define RV_MSTATUS_TW (1u << 21)
#define RV_MSTATUS_SD (1u << 31)

/* mie / mip bits */
#define RV_MIE_MSIE (1u << 3)
#define RV_MIE_MTIE (1u << 7)
#define RV_MIE_MEIE (1u << 11)

/* Standard CSR addresses */
#define RV_CSR_FFLAGS 0x001u
#define RV_CSR_FRM 0x002u
#define RV_CSR_FCSR 0x003u
#define RV_CSR_MSTATUS 0x300u
#define RV_CSR_MISA 0x301u
#define RV_CSR_MIE 0x304u
#define RV_CSR_MTVEC 0x305u
#define RV_CSR_MCOUNTEREN 0x306u
#define RV_CSR_MENVCFG 0x30Au
#define RV_CSR_MSTATUSH 0x310u
#define RV_CSR_MENVCFGH 0x31Au
#define RV_CSR_MCOUNTINHIBIT 0x320u
#define RV_CSR_MSCRATCH 0x340u
#define RV_CSR_MEPC 0x341u
#define RV_CSR_MCAUSE 0x342u
#define RV_CSR_MTVAL 0x343u
#define RV_CSR_MIP 0x344u
#define RV_CSR_PMPCFG0 0x3A0u
#define RV_CSR_PMPCFG3 0x3A3u
#define RV_CSR_PMPADDR0 0x3B0u
#define RV_CSR_PMPADDR15 0x3BFu
#define RV_CSR_TSELECT 0x7A0u
#define RV_CSR_TDATA1 0x7A1u
#define RV_CSR_TDATA2 0x7A2u
#define RV_CSR_TINFO 0x7A4u
#define RV_CSR_DCSR 0x7B0u
#define RV_CSR_DPC 0x7B1u
#define RV_CSR_DSCRATCH0 0x7B2u
#define RV_CSR_MCYCLE 0xB00u
#define RV_CSR_MINSTRET 0xB02u
#define RV_CSR_MCYCLEH 0xB80u
#define RV_CSR_MINSTRETH 0xB82u
#define RV_CSR_CYCLE 0xC00u
#define RV_CSR_TIME 0xC01u
#define RV_CSR_INSTRET 0xC02u
#define RV_CSR_CYCLEH 0xC80u
#define RV_CSR_TIMEH 0xC81u
#define RV_CSR_INSTRETH 0xC82u
#define RV_CSR_MVENDORID 0xF11u
#define RV_CSR_MARCHID 0xF12u
#define RV_CSR_MIMPID 0xF13u
#define RV_CSR_MHARTID 0xF14u
#define RV_CSR_MCONFIGPTR 0xF15u

/* Hazard3 custom CSRs (RP2350 datasheet / Hazard3 reference manual) */
#define RV_CSR_H3_PMPCFGM0 0xBD0u
#define RV_CSR_H3_MEIEA 0xBE0u
#define RV_CSR_H3_MEIPA 0xBE1u
#define RV_CSR_H3_MEIFA 0xBE2u
#define RV_CSR_H3_MEIPRA 0xBE3u
#define RV_CSR_H3_MEINEXT 0xBE4u
#define RV_CSR_H3_MEICONTEXT 0xBE5u
#define RV_CSR_H3_MSLEEP 0xBF0u
#define RV_CSR_H3_DMDATA0 0xBFFu

/* RP2350 Hazard3 architectural constants */
#define RV_H3_MVENDORID 0x00000913u
#define RV_H3_MARCHID 0x0000001Bu
#define RV_H3_MIMPID 0x86FC4E3Fu
#define RV_H3_MAX_IRQS 64u
#define RV_H3_RP2350_IRQS 52u
#define RV_MAX_PMP 16u

/* PMP configuration bits */
#define RV_PMP_R 0x01u
#define RV_PMP_W 0x02u
#define RV_PMP_X 0x04u
#define RV_PMP_A_MASK 0x18u
#define RV_PMP_A_OFF 0x00u
#define RV_PMP_A_TOR 0x08u
#define RV_PMP_A_NA4 0x10u
#define RV_PMP_A_NAPOT 0x18u
#define RV_PMP_L 0x80u

/* Snapshot format version */
#define RV_SNAPSHOT_MAGIC 0x52563332u
#define RV_SNAPSHOT_VERSION 1u

typedef struct {
    /* Configuration (immutable after create) */
    emu_cpu_config_t config;
    const emu_bus_t *bus;
    uint32_t core;
    uint32_t num_pmp;
    uint32_t num_ext_irqs;
    uint32_t mvendorid;
    uint32_t marchid;
    uint32_t mimpid;
    int watch_enabled;

    /* Core architectural state */
    uint32_t x[32];
    uint32_t f[32];
    uint32_t pc;
    uint32_t priv;
    emu_state_t run_state;

    /* Standard CSRs */
    uint32_t mstatus;
    uint32_t misa;
    uint32_t mie;
    uint32_t mip;
    uint32_t mtvec;
    uint32_t mcounteren;
    uint32_t menvcfg;
    uint32_t mcountinhibit;
    uint32_t mscratch;
    uint32_t mepc;
    uint32_t mcause;
    uint32_t mtval;
    uint32_t fcsr;
    uint64_t mcycle;
    uint64_t minstret;

    /* PMP registers */
    uint8_t pmpcfg[RV_MAX_PMP];
    uint32_t pmpaddr[RV_MAX_PMP];
    uint32_t h3_pmpcfgm0;

    /* Debug / trigger registers */
    uint32_t tselect;
    uint32_t tdata1;
    uint32_t tdata2;
    uint32_t dcsr;
    uint32_t dpc;
    uint32_t dscratch0;

    /* Hazard3 Xh3irq state (up to 64 external interrupts, 16 priority levels) */
    uint32_t h3_meie[2];
    uint32_t h3_meip[2];
    uint32_t h3_meif[2];
    uint8_t h3_meipr[RV_H3_MAX_IRQS];
    uint32_t h3_meicontext;
    uint32_t h3_msleep;
    uint32_t h3_dmdata0;

    /* Generic external IRQ line when Xh3irq is absent */
    uint32_t ext_irq_line;
    /* Event flag for Hazard3 h3.block / h3.unblock power hints */
    uint32_t h3_event_flag;

    /* LR/SC atomic reservation */
    uint32_t lr_valid;
    uint32_t lr_addr;

    /* Pipeline timing state (Hazard3 load-use hazard tracking) */
    uint32_t last_load_rd;
} emu_riscv_cpu_t;

/* Core operations implemented in cpu_riscv.c */
emu_result_t riscv_cpu_init(emu_riscv_cpu_t *cpu, const emu_cpu_config_t *cfg, const emu_bus_t *bus, uint32_t core);
emu_result_t riscv_cpu_reset(emu_riscv_cpu_t *cpu, uint64_t entry);
emu_result_t riscv_cpu_step(emu_riscv_cpu_t *cpu, emu_execution_event_t *event);
emu_result_t riscv_cpu_interrupt(emu_riscv_cpu_t *cpu, uint32_t source, int asserted);
void riscv_cpu_memory_written(emu_riscv_cpu_t *cpu, uint64_t address, unsigned width);
emu_result_t riscv_decode_meta(const emu_riscv_cpu_t *cpu, const emu_bus_t *bus, uint64_t address, emu_insn_meta_t *out);

#endif
