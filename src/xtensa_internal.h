/* SPDX-License-Identifier: MIT */
#ifndef XTENSA_INTERNAL_H
#define XTENSA_INTERNAL_H
#include "emu_machine.h"
#include <stddef.h>
#include <stdint.h>

/* Xtensa PS register bitfields */
#define XT_PS_INTLEVEL_MASK 0x0000000Fu
#define XT_PS_EXCM (1u << 4)
#define XT_PS_UM (1u << 5)
#define XT_PS_RING_SHIFT 6u
#define XT_PS_RING_MASK (3u << 6)
#define XT_PS_OWB_SHIFT 8u
#define XT_PS_OWB_MASK (0xFu << 8)
#define XT_PS_CALLINC_SHIFT 16u
#define XT_PS_CALLINC_MASK (3u << 16)
#define XT_PS_WOE (1u << 18)

/* Xtensa EXCCAUSE values */
#define XT_EXC_ILLEGAL_INSN 0u
#define XT_EXC_SYSCALL 1u
#define XT_EXC_INSN_FETCH_ERROR 2u
#define XT_EXC_LOAD_STORE_ERROR 3u
#define XT_EXC_LEVEL1_INT 4u
#define XT_EXC_ALLOCA 5u
#define XT_EXC_INT_DIVIDE_BY_ZERO 6u
#define XT_EXC_PRIVILEGED 8u
#define XT_EXC_LOAD_STORE_ALIGN 9u
#define XT_EXC_INSN_FETCH_PROHIBITED 20u
#define XT_EXC_LOAD_PROHIBITED 28u
#define XT_EXC_STORE_PROHIBITED 29u
#define XT_EXC_CP0_DISABLED 32u

/* Xtensa Special Register numbers (RSR / WSR / XSR) */
#define XT_SR_LBEG 0u
#define XT_SR_LEND 1u
#define XT_SR_LCOUNT 2u
#define XT_SR_SAR 3u
#define XT_SR_BR 4u
#define XT_SR_LITBASE 5u
#define XT_SR_SCOMPARE1 12u
#define XT_SR_ACCLO 16u
#define XT_SR_ACCHI 17u
#define XT_SR_MR0 32u
#define XT_SR_MR1 33u
#define XT_SR_MR2 34u
#define XT_SR_MR3 35u
#define XT_SR_WINDOWBASE 72u
#define XT_SR_WINDOWSTART 73u
#define XT_SR_IBREAKENABLE 96u
#define XT_SR_MEMCTL 97u
#define XT_SR_ATOMCTL 99u
#define XT_SR_DDR 104u
#define XT_SR_IBREAKA0 128u
#define XT_SR_IBREAKA1 129u
#define XT_SR_DBREAKA0 144u
#define XT_SR_DBREAKA1 145u
#define XT_SR_DBREAKC0 160u
#define XT_SR_DBREAKC1 161u
#define XT_SR_EPC1 177u
#define XT_SR_EPC2 178u
#define XT_SR_EPC3 179u
#define XT_SR_EPC4 180u
#define XT_SR_EPC5 181u
#define XT_SR_EPC6 182u
#define XT_SR_EPC7 183u
#define XT_SR_DEPC 192u
#define XT_SR_EPS2 194u
#define XT_SR_EPS3 195u
#define XT_SR_EPS4 196u
#define XT_SR_EPS5 197u
#define XT_SR_EPS6 198u
#define XT_SR_EPS7 199u
#define XT_SR_EXCSAVE1 209u
#define XT_SR_EXCSAVE2 210u
#define XT_SR_EXCSAVE3 211u
#define XT_SR_EXCSAVE4 212u
#define XT_SR_EXCSAVE5 213u
#define XT_SR_EXCSAVE6 214u
#define XT_SR_EXCSAVE7 215u
#define XT_SR_CPENABLE 224u
#define XT_SR_INTERRUPT 226u
#define XT_SR_INTSET 226u
#define XT_SR_INTCLEAR 227u
#define XT_SR_INTENABLE 228u
#define XT_SR_PS 230u
#define XT_SR_VECBASE 231u
#define XT_SR_EXCCAUSE 232u
#define XT_SR_DEBUGCAUSE 233u
#define XT_SR_CCOUNT 234u
#define XT_SR_PRID 235u
#define XT_SR_ICOUNT 236u
#define XT_SR_ICOUNTLEVEL 237u
#define XT_SR_EXCVADDR 238u
#define XT_SR_CCOMPARE0 240u
#define XT_SR_CCOMPARE1 241u
#define XT_SR_CCOMPARE2 242u
#define XT_SR_MISC0 244u
#define XT_SR_MISC1 245u
#define XT_SR_MISC2 246u
#define XT_SR_MISC3 247u

/* Xtensa User Register numbers (RUR / WUR) */
#define XT_UR_THREADPTR 231u
#define XT_UR_FCR 232u
#define XT_UR_FSR 233u

/* VECBASE vector offsets (ESP8266 LX106 & ESP32 LX6 standard layout) */
#define XT_VEC_WIN_OVF4 0x000u
#define XT_VEC_WIN_UND4 0x040u
#define XT_VEC_WIN_OVF8 0x080u
#define XT_VEC_WIN_UND8 0x0C0u
#define XT_VEC_WIN_OVF12 0x100u
#define XT_VEC_WIN_UND12 0x140u
#define XT_VEC_LEVEL2 0x180u
#define XT_VEC_LEVEL3 0x1C0u
#define XT_VEC_LEVEL4 0x200u
#define XT_VEC_LEVEL5 0x240u
#define XT_VEC_DEBUG 0x280u
#define XT_VEC_NMI 0x2C0u
#define XT_VEC_KERNEL 0x300u
#define XT_VEC_USER 0x340u
#define XT_VEC_DOUBLE 0x3C0u

#define XT_SNAPSHOT_MAGIC 0x58544E53u
#define XT_SNAPSHOT_VERSION 2u

typedef struct {
    /* Configuration (immutable after create) */
    emu_cpu_config_t config;
    const emu_bus_t *bus;
    uint32_t core;
    uint32_t num_aregs; /* 16 for LX106, 64 for LX6 */
    uint32_t num_irqs;  /* 16 for LX106, 32 for LX6 */
    uint8_t irq_level[32];
    int watch_enabled;

    /* Core architectural state */
    uint32_t ar[64]; /* Physical address registers (windowed via windowbase * 4) */
    uint32_t f[16];  /* Single-precision FP registers f0..f15 */
    uint32_t pc;
    uint8_t itlb_attr[8], dtlb_attr[8];
    emu_state_t run_state;

    /* Special & User registers */
    uint32_t ps;
    uint32_t sar;
    uint32_t br;
    uint32_t lbeg;
    uint32_t lend;
    uint32_t lcount;
    uint32_t litbase;
    uint32_t scompare1;
    uint32_t acclo;
    uint32_t acchi;
    uint32_t mr[4];
    uint32_t windowbase;
    uint32_t windowstart;
    uint32_t vecbase;
    uint32_t epc[7];
    uint32_t eps[6]; /* EPS2..EPS7 at index 0..5 */
    uint32_t depc;
    uint32_t excsave[7];
    uint32_t exccause;
    uint32_t excvaddr;
    uint32_t debugcause;
    uint32_t cpenable;
    uint32_t interrupt;
    uint32_t intenable;
    uint32_t ccount;
    uint32_t ccompare[3];
    uint32_t icount;
    uint32_t icountlevel;
    uint32_t ibreakenable;
    uint32_t ibreaka[2];
    uint32_t dbreaka[2];
    uint32_t dbreakc[2];
    uint32_t memctl;
    uint32_t atomctl;
    uint32_t misc[4];
    uint32_t threadptr;
    uint32_t fcr;
    uint32_t fsr;
} emu_xtensa_cpu_t;

emu_result_t xtensa_cpu_init(emu_xtensa_cpu_t *cpu, const emu_cpu_config_t *cfg, const emu_bus_t *bus, uint32_t core);
emu_result_t xtensa_cpu_reset(emu_xtensa_cpu_t *cpu, uint64_t entry);
emu_result_t xtensa_cpu_step(emu_xtensa_cpu_t *cpu, emu_execution_event_t *event);
emu_result_t xtensa_cpu_interrupt(emu_xtensa_cpu_t *cpu, uint32_t source, int asserted);
emu_result_t xtensa_decode_meta(const emu_xtensa_cpu_t *cpu, const emu_bus_t *bus, uint64_t address, emu_insn_meta_t *out);

#endif
