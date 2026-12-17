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

/* QingKe V2A/V3/V4 custom CSRs (WCH QingKe Processor Manuals) */
#define RV_CSR_DSCRATCH1 0x7B3u
#define RV_CSR_QK_GINTENR 0x800u  /* Global Interrupt Enable (alias of mstatus MIE/MPIE) */
#define RV_CSR_QK_INTSYSCR 0x804u /* Interrupt System Control: HWSTKEN[0], INESTEN[1], EABIEN[2], PMTCFG[5:4] */
#define RV_CSR_QK_CORECFGR 0xBC0u /* Core Configuration Register */
#define RV_CSR_QK_CGCR 0xBC1u     /* Core General Control Register */

/* QingKe INTSYSCR bits */
#define RV_QK_INTSYSCR_HWSTKEN (1u << 0)
#define RV_QK_INTSYSCR_INESTEN (1u << 1)
#define RV_QK_INTSYSCR_EABIEN (1u << 2)

/* QingKe PFIC SCTLR bits */
#define RV_QK_SCTLR_SLEEPONEXIT (1u << 1)
#define RV_QK_SCTLR_SLEEPDEEP (1u << 2)
#define RV_QK_SCTLR_WFITOWFE (1u << 3)
#define RV_QK_SCTLR_SEVONPEND (1u << 4)
#define RV_QK_SCTLR_SETEVENT (1u << 5)
#define RV_QK_SCTLR_SYSRESET (1u << 31)

/* QingKe architectural limits (configurable per V2A/V3/V4 generation) */
#define RV_QK_MAX_IRQS 128u
#define RV_QK_IRQ_WORDS 4u
#define RV_QK_V2A_IRQS 39u  /* CH32V003: IRQ 0..38 (SPI1 = 38) */
#define RV_QK_V4F_IRQS 104u /* CH32V307: IRQ 0..103 */
#define RV_QK_MAX_HPE_DEPTH 4u
#define RV_QK_MAX_VTF 4u
#define RV_QK_V2A_HPE_DEPTH 2u
#define RV_QK_V2A_VTF_COUNT 2u

/* Espressif ESP32-C3 custom CSRs (ESP32-C3 Technical Reference Manual) */
#define RV_CSR_ESP_MPCER 0x7E0u         /* Machine Performance Counter Event */
#define RV_CSR_ESP_MPCMR 0x7E1u         /* Machine Performance Counter Mode */
#define RV_CSR_ESP_MPCCR 0x7E2u         /* Machine Performance Counter Count */
#define RV_CSR_ESP_MCPU_GPIO_OEN 0x803u /* Dedicated CPU GPIO output enable */
#define RV_CSR_ESP_MCPU_GPIO_IN 0x804u  /* Dedicated CPU GPIO input */
#define RV_CSR_ESP_MCPU_GPIO_OUT 0x805u /* Dedicated CPU GPIO output */
#define RV_ESP_MAX_CPU_IRQS 32u         /* CPU interrupts 1..31 */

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
#define RV_SNAPSHOT_VERSION 3u

/* QingKe Hardware Prologue/Epilogue (HPE) stack frame (supports RV32E and RV32I). */
typedef struct {
    uint32_t gpr[16]; /* x1, x5..x7, x10..x15 (RV32E: 10 regs) + x16..x17, x28..x31 (RV32I: +6 regs) */
    uint32_t mepc;
    uint32_t mstatus;
    uint32_t irq_num;
    uint32_t prio;
} rv_qk_hpe_frame_t;

typedef struct {
    /* Configuration (immutable after create) */
    emu_cpu_config_t config;
    const emu_bus_t *bus;
    uint32_t core;
    uint32_t num_gprs; /* 16 for RV32E, 32 for RV32I */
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
    uint32_t dscratch1;

    /* Hazard3 Xh3irq state (up to 64 external interrupts, 16 priority levels) */
    uint32_t h3_meie[2];
    uint32_t h3_meip[2];
    uint32_t h3_meif[2];
    uint8_t h3_meipr[RV_H3_MAX_IRQS];
    uint32_t h3_meicontext;
    uint32_t h3_msleep;
    uint32_t h3_dmdata0;

    /* QingKe V2A/V3/V4 processor & PFIC state */
    uint32_t qk_intsyscr;
    uint32_t qk_corecfgr;
    uint32_t qk_cgcr;
    uint32_t qk_pfic_ienr[RV_QK_IRQ_WORDS];
    uint32_t qk_pfic_ipr[RV_QK_IRQ_WORDS];
    uint32_t qk_pfic_iactr[RV_QK_IRQ_WORDS];
    uint8_t qk_pfic_iprior[RV_QK_MAX_IRQS];
    uint32_t qk_pfic_ithresdr;
    uint32_t qk_pfic_vtfidr;
    uint32_t qk_pfic_vtfaddr[RV_QK_MAX_VTF];
    uint32_t qk_pfic_sctlr;
    uint32_t qk_max_hpe_depth;
    uint32_t qk_num_vtf;
    uint32_t qk_prio_bits; /* 2 for V2A (bits [7:6]), 4 for V3/V4 */
    uint32_t qk_hpe_depth;
    uint32_t qk_nest_depth;
    uint32_t qk_active_irq[RV_QK_MAX_HPE_DEPTH];
    uint32_t qk_active_prio[RV_QK_MAX_HPE_DEPTH];
    uint32_t qk_active_hpe[RV_QK_MAX_HPE_DEPTH];
    rv_qk_hpe_frame_t qk_hpe_stack[RV_QK_MAX_HPE_DEPTH];
    uint32_t qk_event_flag;
    uint32_t qk_flash_ws;
    uint32_t qk_sysreset_req;
    uint32_t qk_sdi_dmdata0;
    uint32_t qk_sdi_dmdata1;

    /* Espressif ESP32-C3 31-line INTC & custom CSRs */
    uint32_t esp_irq_enable;
    uint32_t esp_irq_pending;
    uint8_t esp_irq_prio[RV_ESP_MAX_CPU_IRQS];
    uint32_t esp_irq_thresh;
    uint32_t esp_mpcer;
    uint32_t esp_mpcmr;
    uint32_t esp_mpccr;
    uint32_t esp_gpio_oen;
    uint32_t esp_gpio_in;
    uint32_t esp_gpio_out;

    /* Generic external IRQ line when Xh3irq / PFIC / ESP_INTC is absent */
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
/* QingKe PFIC MMIO register access (offset 0x000..0xFFF relative to 0xE000E000). */
emu_result_t riscv_qingke_pfic_access(emu_riscv_cpu_t *cpu, emu_access_t op, uint32_t offset, unsigned width, uint64_t *value);
void riscv_qingke_signal_event(emu_riscv_cpu_t *cpu);
/* Espressif ESP32-C3 31-line INTC configuration helpers. */
void riscv_esp_intc_set_enable(emu_riscv_cpu_t *cpu, uint32_t mask);
void riscv_esp_intc_set_prio(emu_riscv_cpu_t *cpu, uint32_t cpu_irq, uint32_t prio);
void riscv_esp_intc_set_thresh(emu_riscv_cpu_t *cpu, uint32_t thresh);

#endif
