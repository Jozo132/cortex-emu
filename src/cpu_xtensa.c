/* SPDX-License-Identifier: MIT */
#include "platform.h"
#include "softfloat.h"
#include "xtensa_internal.h"
#include <string.h>

static inline int32_t xt_sext(uint32_t v, unsigned bits) {
    uint32_t sh = 32u - bits;
    return (int32_t)(v << sh) >> sh;
}

static inline int xt_has(const emu_xtensa_cpu_t *cpu, uint32_t feat) { return (cpu->config.features & feat) != 0u; }

static inline uint32_t xt_ar_idx(const emu_xtensa_cpu_t *cpu, uint32_t reg) {
    if (!xt_has(cpu, EMU_XTENSA_FEATURE_WINDOWED)) return reg & 15u;
    return ((cpu->windowbase * 4u) + (reg & 15u)) & (cpu->num_aregs - 1u);
}

static inline uint32_t xt_ar_get(const emu_xtensa_cpu_t *cpu, uint32_t reg) { return cpu->ar[xt_ar_idx(cpu, reg)]; }
static inline void xt_ar_set(emu_xtensa_cpu_t *cpu, uint32_t reg, uint32_t val) { cpu->ar[xt_ar_idx(cpu, reg)] = val; }

static inline uint32_t xt_clz32(uint32_t v) {
    if (!v) return 32u;
    uint32_t n = 0u;
    if (!(v & 0xFFFF0000u)) {
        n += 16u;
        v <<= 16;
    }
    if (!(v & 0xFF000000u)) {
        n += 8u;
        v <<= 8;
    }
    if (!(v & 0xF0000000u)) {
        n += 4u;
        v <<= 4;
    }
    if (!(v & 0xC0000000u)) {
        n += 2u;
        v <<= 2;
    }
    if (!(v & 0x80000000u)) n += 1u;
    return n;
}

/* ── Bus helpers ──────────────────────────────────────────────────────── */

/* LX106 uses identity-mapped, 512 MiB regions. Attribute encodings
   follow the fetch, load and store access lists in its core configuration. */
static uint32_t xt_access_fault(const emu_xtensa_cpu_t *cpu, emu_access_t op, uint32_t addr) {
    if (!xt_has(cpu, EMU_XTENSA_FEATURE_REGION_PROTECTION)) return 0u;
    unsigned region = addr >> 29;
    if (op == EMU_FETCH) return (0x003eu & (1u << cpu->itlb_attr[region])) ? 0u : XT_EXC_INSN_FETCH_PROHIBITED;
    if (0x4037u & (1u << cpu->dtlb_attr[region])) return 0u;
    return op == EMU_READ ? XT_EXC_LOAD_PROHIBITED : XT_EXC_STORE_PROHIBITED;
}

static uint32_t xt_memory_exception(const emu_xtensa_cpu_t *cpu, emu_access_t op, uint32_t addr) {
    uint32_t cause = xt_access_fault(cpu, op, addr);
    return cause ? cause : op == EMU_FETCH ? XT_EXC_INSN_FETCH_ERROR : XT_EXC_LOAD_STORE_ERROR;
}

static emu_result_t xt_fetch8(const emu_xtensa_cpu_t *cpu, uint32_t addr, uint8_t *out) {
    if (xt_access_fault(cpu, EMU_FETCH, addr)) return EMU_FAULT;
    uint64_t v = 0u;
    emu_result_t r = cpu->bus->access(cpu->bus->context, cpu->core, EMU_FETCH, addr, 1u, &v);
    if (r == EMU_OK) *out = (uint8_t)v;
    return r;
}

static emu_result_t xt_read(const emu_xtensa_cpu_t *cpu, uint32_t addr, unsigned width, uint32_t *out) {
    if (xt_access_fault(cpu, EMU_READ, addr)) return EMU_FAULT;
    uint64_t v = 0u;
    emu_result_t r = cpu->bus->access(cpu->bus->context, cpu->core, EMU_READ, addr, width, &v);
    if (r == EMU_OK) *out = (uint32_t)v;
    return r;
}

static emu_result_t xt_write(const emu_xtensa_cpu_t *cpu, uint32_t addr, unsigned width, uint32_t val) {
    if (xt_access_fault(cpu, EMU_WRITE, addr)) return EMU_FAULT;
    uint64_t v = val;
    return cpu->bus->access(cpu->bus->context, cpu->core, EMU_WRITE, addr, width, &v);
}

/* ── Exception & Windowed ABI helpers ─────────────────────────────────── */

static uint32_t xt_level1_vector(const emu_xtensa_cpu_t *cpu) {
    if (cpu->config.model == EMU_XTENSA_MODEL_LX106) return (cpu->ps & XT_PS_UM) ? 0x50u : 0x30u;
    return (cpu->ps & XT_PS_UM) ? XT_VEC_USER : XT_VEC_KERNEL;
}

static void xt_take_exception(emu_xtensa_cpu_t *cpu, uint32_t cause, uint32_t vaddr, uint32_t pc, emu_execution_event_t *ev) {
    uint32_t vec = 0u;
    if (cpu->ps & XT_PS_EXCM) {
        cpu->depc = pc;
        vec = cpu->vecbase + (cpu->config.model == EMU_XTENSA_MODEL_LX106 ? 0x70u : XT_VEC_DOUBLE);
    } else {
        cpu->epc[0] = pc;
        vec = cpu->vecbase + xt_level1_vector(cpu);
    }
    cpu->exccause = cause;
    cpu->excvaddr = vaddr;
    cpu->ps |= XT_PS_EXCM;
    cpu->pc = vec;
    cpu->run_state = EMU_RUNNING;
    cpu->ccount += 4u;

    ev->address = pc;
    ev->next_address = vec;
    ev->length = 0u;
    ev->cycles = 4u;
    ev->outcome = EMU_EXCEPTION;
    ev->fault = cause;
    ev->exception = cause;
    ev->insn_class = EMU_INSN_SYSTEM;
    ev->flags = EMU_INSN_FLAG_PRIVILEGED;
}

static void xt_take_interrupt(emu_xtensa_cpu_t *cpu, uint32_t level, uint32_t irq_num, emu_execution_event_t *ev) {
    uint32_t pc = cpu->pc;
    uint32_t vec = 0u;
    if (level == 1u) {
        cpu->epc[0] = pc;
        cpu->exccause = XT_EXC_LEVEL1_INT;
        cpu->ps |= XT_PS_EXCM;
        vec = cpu->vecbase + xt_level1_vector(cpu);
    } else {
        uint32_t idx = (level <= 7u) ? (level - 1u) : 6u;
        cpu->epc[idx] = pc;
        cpu->eps[idx - 1u] = cpu->ps;
        cpu->ps = (cpu->ps & ~XT_PS_INTLEVEL_MASK) | (level & XT_PS_INTLEVEL_MASK) | XT_PS_EXCM;
        static const uint32_t lvl_off[6] = {XT_VEC_LEVEL2, XT_VEC_LEVEL3, XT_VEC_LEVEL4, XT_VEC_LEVEL5, XT_VEC_DEBUG, XT_VEC_NMI};
        vec = cpu->vecbase + (cpu->config.model == EMU_XTENSA_MODEL_LX106 ? (level == 3u ? 0x20u : 0x10u) : lvl_off[idx - 1u]);
    }
    cpu->pc = vec;
    cpu->run_state = EMU_RUNNING;
    cpu->ccount += 4u;

    ev->address = pc;
    ev->next_address = vec;
    ev->length = 0u;
    ev->cycles = 4u;
    ev->outcome = EMU_INTERRUPT;
    ev->exception = irq_num + 1u; /* non-zero ISR id for WCET profiler */
    ev->insn_class = EMU_INSN_SYSTEM;
    ev->flags = EMU_INSN_FLAG_PRIVILEGED;
}

static int xt_window_overflow_check(emu_xtensa_cpu_t *cpu, uint32_t callinc, uint32_t pc, emu_execution_event_t *ev) {
    uint32_t nwin = cpu->num_aregs >> 2;
    uint32_t wb = cpu->windowbase;
    uint32_t ws = cpu->windowstart;
    /* Check if any of the next `callinc` windows (1..3) is occupied in WINDOWSTART */
    for (uint32_t m = 1u; m <= 3u; ++m) {
        uint32_t slot = (wb + callinc + m) & (nwin - 1u);
        if (ws & (1u << slot)) {
            uint32_t vec_off = (m == 1u) ? XT_VEC_WIN_OVF4 : (m == 2u) ? XT_VEC_WIN_OVF8 : XT_VEC_WIN_OVF12;
            cpu->epc[0] = pc;
            cpu->ps = (cpu->ps & ~XT_PS_OWB_MASK) | ((wb & 0xFu) << XT_PS_OWB_SHIFT) | XT_PS_EXCM;
            cpu->windowbase = slot;
            cpu->pc = cpu->vecbase + vec_off;
            cpu->ccount += 4u;
            ev->address = pc;
            ev->next_address = cpu->pc;
            ev->length = 0u;
            ev->cycles = 4u;
            ev->outcome = EMU_EXCEPTION;
            ev->exception = 0x100u + m;
            ev->insn_class = EMU_INSN_SYSTEM;
            ev->flags = EMU_INSN_FLAG_PRIVILEGED;
            return 1;
        }
    }
    return 0;
}

static int xt_window_underflow_check(emu_xtensa_cpu_t *cpu, uint32_t n, uint32_t pc, emu_execution_event_t *ev) {
    uint32_t nwin = cpu->num_aregs >> 2;
    uint32_t wb = cpu->windowbase;
    uint32_t prev = (wb - n) & (nwin - 1u);
    if (!(cpu->windowstart & (1u << prev))) {
        uint32_t vec_off = (n == 1u) ? XT_VEC_WIN_UND4 : (n == 2u) ? XT_VEC_WIN_UND8 : XT_VEC_WIN_UND12;
        cpu->epc[0] = pc;
        cpu->ps = (cpu->ps & ~XT_PS_OWB_MASK) | ((wb & 0xFu) << XT_PS_OWB_SHIFT) | XT_PS_EXCM;
        cpu->windowbase = prev;
        cpu->pc = cpu->vecbase + vec_off;
        cpu->ccount += 4u;
        ev->address = pc;
        ev->next_address = cpu->pc;
        ev->length = 0u;
        ev->cycles = 4u;
        ev->outcome = EMU_EXCEPTION;
        ev->exception = 0x110u + n;
        ev->insn_class = EMU_INSN_SYSTEM;
        ev->flags = EMU_INSN_FLAG_PRIVILEGED;
        return 1;
    }
    return 0;
}

/* ── Authoritative Static Instruction Classifier (Execution + decode_meta) ── */

static const uint8_t xt_b4const[16] = {0xFFu, 1u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 10u, 12u, 16u, 32u, 64u, 128u, 255u};
static const uint16_t xt_b4constu[16] = {32768u, 65535u, 2u, 3u, 4u, 5u, 6u, 7u, 8u, 10u, 12u, 16u, 32u, 64u, 128u, 256u};

static int xt_classify(uint32_t pc, uint32_t insn, uint32_t len, uint32_t features, emu_insn_meta_t *out) {
    out->address = pc;
    out->target = 0u;
    out->length = len;
    out->next_address = pc + len;
    out->kind = EMU_INSN_CLASS_COUNT; /* Fail-closed until recognized */
    out->flags = 0u;
    out->mem_ops = 0u;
    out->base_cycles = 0u;

    uint32_t op0 = insn & 0xFu;
    uint32_t t = (insn >> 4) & 0xFu;
    uint32_t s = (insn >> 8) & 0xFu;
    uint32_t r = (insn >> 12) & 0xFu;

    /* 16-bit Density instructions (op0 >= 8) */
    if (len == 2u) {
        if (!(features & EMU_XTENSA_FEATURE_DENSITY)) return 0;
        switch (op0) {
            case 8u: /* L32I.N */
                out->kind = EMU_INSN_LOAD;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            case 9u: /* S32I.N */
                out->kind = EMU_INSN_STORE;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            case 10u: /* ADD.N */
            case 11u: /* ADDI.N */
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            case 12u:                 /* ST2: MOVI.N / BEQZ.N / BNEZ.N */
                if ((t & 8u) == 0u) { /* MOVI.N */
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 1u;
                    return 1;
                }
                /* BEQZ.N (t[3:2]==2) / BNEZ.N (t[3:2]==3) */
                out->target = pc + (((t & 3u) << 4) | r) + 4u;
                out->kind = EMU_INSN_COND_BRANCH;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
                out->base_cycles = 1u;
                return 1;
            case 13u:          /* ST3: MOV.N / RET.N / RETW.N / BREAK.N / NOP.N / ILL.N */
                if (r == 0u) { /* MOV.N */
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (r == 15u) {
                    if (t == 0u && s == 0u) { /* RET.N */
                        out->kind = EMU_INSN_RETURN;
                        out->flags = EMU_INSN_FLAG_INDIRECT;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 1u && s == 0u) { /* RETW.N */
                        if (!(features & EMU_XTENSA_FEATURE_WINDOWED)) return 0;
                        out->kind = EMU_INSN_RETURN;
                        out->flags = EMU_INSN_FLAG_INDIRECT;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 2u) { /* BREAK.N */
                        if (!(features & EMU_XTENSA_FEATURE_DEBUG)) return 0;
                        out->kind = EMU_INSN_SYSTEM;
                        out->flags = EMU_INSN_FLAG_PRIVILEGED;
                        out->base_cycles = 1u;
                        return 1;
                    }
                    if (t == 3u && s == 0u) { /* NOP.N */
                        out->kind = EMU_INSN_ALU;
                        out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                        out->base_cycles = 1u;
                        return 1;
                    }
                }
                return 0;
            default: return 0;
        }
    }

    /* 24-bit Standard Instructions (op0 = 0..7) */
    uint32_t op1 = (insn >> 16) & 0xFu;
    uint32_t op2 = (insn >> 20) & 0xFu;

    switch (op0) {
        case 0u: { /* QRST */
            if (op1 == 0u && op2 == 0u) {
                if (r == 0u) {
                    if (t == 0u && s == 0u) return 0; /* ILL */
                    if (t == 2u && s == 0u) {         /* RET */
                        out->kind = EMU_INSN_RETURN;
                        out->flags = EMU_INSN_FLAG_INDIRECT;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 2u && s == 1u) { /* RETW */
                        if (!(features & EMU_XTENSA_FEATURE_WINDOWED)) return 0;
                        out->kind = EMU_INSN_RETURN;
                        out->flags = EMU_INSN_FLAG_INDIRECT;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 2u && s == 2u) { /* JX */
                        out->kind = EMU_INSN_INDIRECT_BRANCH;
                        out->flags = EMU_INSN_FLAG_INDIRECT;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 2u && (s == 3u || s == 4u || s == 5u)) { /* CALLX0/4/8/12 encoded under SNM0? No: s=0..3 below */
                        return 0;
                    }
                    if (t == 3u) { /* CALLX0/4/8/12: m = (insn>>4)&3 -> t=3 is invalid; SNM0 uses r=0,m=(t>>2),n=(t&3) */
                        return 0;
                    }
                    if (t == 5u && s == 0u) { /* SYSCALL */
                        out->kind = EMU_INSN_SYSTEM;
                        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 0u && (s == 1u || s == 2u || s == 3u)) { /* RFE / RFUE / RFDE / RFWO / RFWU */
                        out->kind = EMU_INSN_EXCEPTION_RETURN;
                        out->flags = EMU_INSN_FLAG_PRIVILEGED;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 1u && (s == 0u || s == 1u || s == 2u || s == 4u || s == 5u)) { /* RFE/RFDE/RFWO/RFWU */
                        if ((s == 4u || s == 5u) && !(features & EMU_XTENSA_FEATURE_WINDOWED)) return 0;
                        out->kind = EMU_INSN_EXCEPTION_RETURN;
                        out->flags = EMU_INSN_FLAG_PRIVILEGED;
                        out->base_cycles = 2u;
                        return 1;
                    }
                }
                if (r == 2u) { /* SYNC: ISYNC/RSYNC/ESYNC/DSYNC/EXCW/MEMW/EXTW/NOP */
                    if (s == 0u && (t <= 3u || t == 8u || t == 12u || t == 13u || t == 15u)) {
                        out->kind = EMU_INSN_ALU;
                        out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                        out->base_cycles = 1u;
                        return 1;
                    }
                    return 0;
                }
                if (r == 3u) { /* RFEI / RFET: RFE(t=0,s=0), RFDE(t=0,s=2), RFWO(t=0,s=4), RFWU(t=0,s=5), RFI(t=1) */
                    if (t == 0u && (s == 0u || s == 2u || s == 4u || s == 5u)) {
                        if ((s == 4u || s == 5u) && !(features & EMU_XTENSA_FEATURE_WINDOWED)) return 0;
                        out->kind = EMU_INSN_EXCEPTION_RETURN;
                        out->flags = EMU_INSN_FLAG_PRIVILEGED;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 1u && (features & EMU_XTENSA_FEATURE_HIGHPRI_INT)) { /* RFI */
                        out->kind = EMU_INSN_EXCEPTION_RETURN;
                        out->flags = EMU_INSN_FLAG_PRIVILEGED;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    return 0;
                }
                if (r == 4u) { /* BREAK */
                    if (!(features & EMU_XTENSA_FEATURE_DEBUG)) return 0;
                    out->kind = EMU_INSN_SYSTEM;
                    out->flags = EMU_INSN_FLAG_PRIVILEGED;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (r == 5u && t == 0u && s == 0u) { /* SYSCALL */
                    out->kind = EMU_INSN_SYSTEM;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED;
                    out->base_cycles = 2u;
                    return 1;
                }
                if (r == 6u) { /* RSIL */
                    out->kind = EMU_INSN_SYSTEM;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (r == 7u) { /* WAITI */
                    out->kind = EMU_INSN_SYSTEM;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (r == 8u && (t == 0u || t == 1u || t == 2u || t == 3u)) { /* CALLX0/4/8/12 (alternate) */
                    return 0;
                }
                if (r == 10u) { /* JX / CALLX0 / CALLX4 / CALLX8 / CALLX12 (standard SNM0: r=0, op1=0, op2=0, t=2/3) */
                    return 0;
                }
                /* Standard Xtensa SNM0 encoding: op0=0, op1=0, op2=0, r=0:
                   t=0xA (m=2, n=2): JX; t=0xC (m=3, n=0): CALLX0; t=0xD: CALLX4; t=0xE: CALLX8; t=0xF: CALLX12;
                   t=0x8 (m=2, n=0): RET; t=0x9 (m=2, n=1): RETW */
                if (r == 0u) {
                    if (t == 8u) { /* RET */
                        out->kind = EMU_INSN_RETURN;
                        out->flags = EMU_INSN_FLAG_INDIRECT;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 9u) { /* RETW */
                        if (!(features & EMU_XTENSA_FEATURE_WINDOWED)) return 0;
                        out->kind = EMU_INSN_RETURN;
                        out->flags = EMU_INSN_FLAG_INDIRECT;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t == 10u) { /* JX */
                        out->kind = EMU_INSN_INDIRECT_BRANCH;
                        out->flags = EMU_INSN_FLAG_INDIRECT;
                        out->base_cycles = 2u;
                        return 1;
                    }
                    if (t >= 12u) { /* CALLX0/4/8/12 */
                        if (t > 12u && !(features & EMU_XTENSA_FEATURE_WINDOWED)) return 0;
                        out->kind = EMU_INSN_INDIRECT_CALL;
                        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_INDIRECT;
                        out->base_cycles = 2u;
                        return 1;
                    }
                }
                if (r == 1u && (features & EMU_XTENSA_FEATURE_WINDOWED)) { /* MOVSP */
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 1u;
                    return 1;
                }
                return 0;
            }
            if (op1 == 0u) {
                /* RST0: AND/OR/XOR (op2=1..3), SSR/SSL/SSA8L/SSA8B/SSAI (op2=4), ADD/ADDX2/4/8/SUB/SUBX2/4/8 (op2=8..15), NEG/ABS (op2=6),
                 * SLLI/SRAI/SRLI/SLL/SRA/SRL/SRC */
                if (op2 == 1u || op2 == 2u || op2 == 3u || (op2 >= 8u && op2 <= 15u)) {
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (op2 == 4u && (r <= 4u || r == 8u)) { /* SSR/SSL/SSA8L/SSA8B/SSAI/ROTW */
                    if (r == 8u && !(features & EMU_XTENSA_FEATURE_WINDOWED)) return 0;
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (op2 == 5u && (r == 6u || r == 7u || r == 14u || r == 15u) && (features & EMU_XTENSA_FEATURE_REGION_PROTECTION)) {
                    out->kind = EMU_INSN_SYSTEM;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (op2 == 6u && (s == 0u || s == 1u)) { /* NEG / ABS */
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 1u;
                    return 1;
                }
                return 0;
            }
            if (op1 == 1u) {
                /* RST1: SLLI(0,1), SRAI(2,3), SRLI(4), XSR(6), SRC(8), SRL(9), SLL(10), SRA(11), MUL16U(12), MUL16S(13) */
                if (op2 <= 4u || (op2 >= 8u && op2 <= 11u)) {
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (op2 == 6u) { /* XSR */
                    out->kind = EMU_INSN_SYSTEM;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (op2 == 12u || op2 == 13u) { /* MUL16U / MUL16S */
                    if (!(features & EMU_XTENSA_FEATURE_MUL16)) return 0;
                    out->kind = EMU_INSN_MUL_DIV;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 2u;
                    return 1;
                }
                return 0;
            }
            if (op1 == 2u) {
                /* RST2: ANDB..XORB(0..4), MULL(8), MULUH(10), MULSH(11), QUOU(12), QUOS(13), REMU(14), REMS(15) */
                if (op2 <= 4u) {
                    if (!(features & EMU_XTENSA_FEATURE_BOOLEAN)) return 0;
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (op2 == 8u) {
                    if (!(features & EMU_XTENSA_FEATURE_MUL32)) return 0;
                    out->kind = EMU_INSN_MUL_DIV;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 2u;
                    return 1;
                }
                if (op2 == 10u || op2 == 11u) {
                    if (!(features & EMU_XTENSA_FEATURE_MUL32HIGH)) return 0;
                    out->kind = EMU_INSN_MUL_DIV;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 2u;
                    return 1;
                }
                if (op2 >= 12u) {
                    if (!(features & EMU_XTENSA_FEATURE_DIV32)) return 0;
                    out->kind = EMU_INSN_MUL_DIV;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 32u;
                    return 1;
                }
                return 0;
            }
            if (op1 == 3u) {
                /* RST3: RSR(0), WSR(1), SEXT(2), CLAMPS(3), MIN/MAX/MINU/MAXU(4..7), MOVEQZ/NEZ/LTZ/GEZ(8..11), MOVF/MOVT(12..13), RUR(14),
                 * WUR(15) */
                if (op2 == 0u || op2 == 1u) {
                    uint32_t sr = ((insn >> 8) & 0xFFu);
                    out->kind = EMU_INSN_SYSTEM;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED |
                                 ((op2 == 1u && sr <= 2u && (features & EMU_XTENSA_FEATURE_LOOP)) ? EMU_INSN_FLAG_HW_LOOP : 0u);
                    out->base_cycles = 1u;
                    return 1;
                }
                if (op2 == 2u && !(features & EMU_XTENSA_FEATURE_SEXT)) return 0;
                if (op2 == 3u && !(features & EMU_XTENSA_FEATURE_CLAMPS)) return 0;
                if (op2 >= 4u && op2 <= 7u && !(features & EMU_XTENSA_FEATURE_MINMAX)) return 0;
                if ((op2 == 12u || op2 == 13u) && !(features & EMU_XTENSA_FEATURE_BOOLEAN)) return 0;
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            }
            if (op1 == 4u || op1 == 5u) { /* EXTUI */
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            }
            if (op1 == 0u && op2 == 0u) return 0;
            if (op1 == 8u && (op2 == 0u || op2 == 1u || op2 == 4u || op2 == 5u)) { /* LSX / SSX / LSXU / SSXU (FP) */
                if (!(features & EMU_XTENSA_FEATURE_FP)) return 0;
                out->kind = (op2 == 0u || op2 == 1u) ? EMU_INSN_LOAD : EMU_INSN_STORE;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            }
            if (op1 == 10u || op1 == 11u) { /* FP0 / FP1 */
                if (!(features & EMU_XTENSA_FEATURE_FP)) return 0;
                out->kind = EMU_INSN_FPU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 2u;
                return 1;
            }
            if (op1 == 0u) return 0;
            /* ST0/ST1 NSA/NSAU: op0=0, op1=0, op2=4, r=14(NSA)/15(NSAU) */
            return 0;
        }
        case 1u: /* L32R */
            out->kind = EMU_INSN_LOAD;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;

        case 2u: /* LSAI: L8UI(0), L16UI(1), L32I(2), S8I(4), S16I(5), S32I(6), L16SI(9), MOVI(10), ADDI(12), ADDMI(13), S32C1I(14) */
            if (r == 0u || r == 1u || r == 2u || r == 9u) {
                out->kind = EMU_INSN_LOAD;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            }
            if (r == 4u || r == 5u || r == 6u) {
                out->kind = EMU_INSN_STORE;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            }
            if (r == 10u || r == 12u || r == 13u) { /* MOVI / ADDI / ADDMI */
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            }
            if (r == 14u) { /* S32C1I */
                if (!(features & EMU_XTENSA_FEATURE_S32C1I)) return 0;
                out->kind = EMU_INSN_STORE;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 2u;
                out->base_cycles = 2u;
                return 1;
            }
            return 0;

        case 3u: /* LSCI: LSI(0), SSI(4), LSIU(8), SSIU(12) */
            if (!(features & EMU_XTENSA_FEATURE_FP)) return 0;
            if (r == 0u || r == 8u) {
                out->kind = EMU_INSN_LOAD;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            }
            if (r == 4u || r == 12u) {
                out->kind = EMU_INSN_STORE;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            }
            return 0;

        case 4u: /* MAC16 */
            if (!(features & EMU_XTENSA_FEATURE_MAC16)) return 0;
            out->kind = EMU_INSN_MUL_DIV;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;

        case 5u: { /* CALLN: CALL0/CALL4/CALL8/CALL12 */
            uint32_t n = t & 3u;
            if (n != 0u && !(features & EMU_XTENSA_FEATURE_WINDOWED)) return 0;
            int32_t off = xt_sext(insn >> 6, 18u);
            out->target = (pc & ~3u) + ((uint32_t)off << 2) + 4u;
            out->kind = EMU_INSN_CALL;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET;
            out->base_cycles = 2u;
            return 1;
        }
        case 6u: { /* SI: J (n=0), BZ (n=1: BEQZ/BNEZ/BLTZ/BGEZ), BI0 (n=2: BEQI/BNEI/BLTI/BGEI), BI1 (n=3: ENTRY/LOOP/BF/BT/BLTUI/BGEUI) */
            uint32_t n = t & 3u;
            uint32_t m = (t >> 2) & 3u;
            if (n == 0u) { /* J */
                out->target = pc + (uint32_t)xt_sext(insn >> 6, 18u) + 4u;
                out->kind = EMU_INSN_BRANCH;
                out->flags = EMU_INSN_FLAG_HAS_TARGET;
                out->base_cycles = 2u;
                return 1;
            }
            if (n == 1u) { /* BEQZ/BNEZ/BLTZ/BGEZ */
                out->target = pc + (uint32_t)xt_sext(insn >> 12, 12u) + 4u;
                out->kind = EMU_INSN_COND_BRANCH;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
                out->base_cycles = 1u;
                return 1;
            }
            if (n == 2u) { /* BEQI/BNEI/BLTI/BGEI */
                out->target = pc + (uint32_t)xt_sext(insn >> 16, 8u) + 4u;
                out->kind = EMU_INSN_COND_BRANCH;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
                out->base_cycles = 1u;
                return 1;
            }
            /* n == 3 */
            if (m == 0u) { /* ENTRY */
                if (!(features & EMU_XTENSA_FEATURE_WINDOWED)) return 0;
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            }
            if (m == 1u) {
                if (r == 0u || r == 1u) { /* BF / BT */
                    if (!(features & EMU_XTENSA_FEATURE_BOOLEAN)) return 0;
                    out->target = pc + (uint32_t)xt_sext(insn >> 16, 8u) + 4u;
                    out->kind = EMU_INSN_COND_BRANCH;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (r == 8u || r == 9u || r == 10u) { /* LOOP / LOOPNEZ / LOOPGTZ */
                    if (!(features & EMU_XTENSA_FEATURE_LOOP)) return 0;
                    out->target = pc + ((insn >> 16) & 0xFFu) + 4u;
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_HW_LOOP |
                                 (r != 8u ? EMU_INSN_FLAG_CONDITIONAL : 0u);
                    out->base_cycles = 1u;
                    return 1;
                }
                return 0;
            }
            /* m == 2 (BLTUI) / m == 3 (BGEUI) */
            out->target = pc + (uint32_t)xt_sext(insn >> 16, 8u) + 4u;
            out->kind = EMU_INSN_COND_BRANCH;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
            out->base_cycles = 1u;
            return 1;
        }
        case 7u: /* B: BNONE..BBC/BBS/BBCI/BBSI */
            out->target = pc + (uint32_t)xt_sext(insn >> 16, 8u) + 4u;
            out->kind = EMU_INSN_COND_BRANCH;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
            out->base_cycles = 1u;
            return 1;

        default: return 0;
    }
}

/* Also accept NSA/NSAU under QRST op1=0, op2=4, r=14/15 in xt_classify */
static int xt_classify_full(uint32_t pc, uint32_t insn, uint32_t len, uint32_t features, emu_insn_meta_t *out) {
    if (len == 3u && (insn & 0xFu) == 0u && ((insn >> 16) & 0xFu) == 0u && ((insn >> 20) & 0xFu) == 4u) {
        uint32_t r = (insn >> 12) & 0xFu;
        if ((r == 14u || r == 15u) && (features & EMU_XTENSA_FEATURE_NSA)) {
            out->address = pc;
            out->target = 0u;
            out->length = 3u;
            out->next_address = pc + 3u;
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->mem_ops = 0u;
            out->base_cycles = 1u;
            return 1;
        }
    }
    return xt_classify(pc, insn, len, features, out);
}

emu_result_t xtensa_decode_meta(const emu_xtensa_cpu_t *cpu, const emu_bus_t *bus, uint64_t address, emu_insn_meta_t *out) {
    if (!bus || !bus->access || !out || address > UINT32_MAX) return EMU_INVALID;
    uint32_t core = cpu ? cpu->core : 0u;
    uint32_t features = cpu ? cpu->config.features : EMU_XTENSA_LX6_FEATURES;
    uint64_t b0 = 0, b1 = 0, b2 = 0;
    emu_result_t r = bus->access(bus->context, core, EMU_FETCH, address, 1u, &b0);
    if (r != EMU_OK) return r;
    r = bus->access(bus->context, core, EMU_FETCH, address + 1u, 1u, &b1);
    if (r != EMU_OK) return r;
    uint32_t len = ((b0 & 0x8u) != 0u) ? 2u : 3u;
    uint32_t insn = ((uint32_t)b0 & 0xFFu) | (((uint32_t)b1 & 0xFFu) << 8);
    if (len == 3u) {
        r = bus->access(bus->context, core, EMU_FETCH, address + 2u, 1u, &b2);
        if (r != EMU_OK) return r;
        insn |= (((uint32_t)b2 & 0xFFu) << 16);
    }
    memset(out, 0, sizeof(*out));
    xt_classify_full((uint32_t)address, insn, len, features, out);
    return EMU_OK;
}

/* ── Special & User register read/write ───────────────────────────────── */

static int xt_sr_read(const emu_xtensa_cpu_t *cpu, uint32_t sr, uint32_t *out) {
    switch (sr) {
        case XT_SR_LBEG: *out = cpu->lbeg; return 1;
        case XT_SR_LEND: *out = cpu->lend; return 1;
        case XT_SR_LCOUNT: *out = cpu->lcount; return 1;
        case XT_SR_SAR: *out = cpu->sar; return 1;
        case XT_SR_BR: *out = cpu->br; return 1;
        case XT_SR_LITBASE: *out = cpu->litbase; return 1;
        case XT_SR_SCOMPARE1: *out = cpu->scompare1; return 1;
        case XT_SR_ACCLO: *out = cpu->acclo; return 1;
        case XT_SR_ACCHI: *out = cpu->acchi; return 1;
        case XT_SR_MR0:
        case XT_SR_MR1:
        case XT_SR_MR2:
        case XT_SR_MR3: *out = cpu->mr[sr - XT_SR_MR0]; return 1;
        case XT_SR_WINDOWBASE: *out = cpu->windowbase; return 1;
        case XT_SR_WINDOWSTART: *out = cpu->windowstart; return 1;
        case XT_SR_IBREAKENABLE: *out = cpu->ibreakenable; return 1;
        case XT_SR_MEMCTL: *out = cpu->memctl; return 1;
        case XT_SR_ATOMCTL: *out = cpu->atomctl; return 1;
        case XT_SR_IBREAKA0:
        case XT_SR_IBREAKA1: *out = cpu->ibreaka[sr - XT_SR_IBREAKA0]; return 1;
        case XT_SR_DBREAKA0:
        case XT_SR_DBREAKA1: *out = cpu->dbreaka[sr - XT_SR_DBREAKA0]; return 1;
        case XT_SR_DBREAKC0:
        case XT_SR_DBREAKC1: *out = cpu->dbreakc[sr - XT_SR_DBREAKC0]; return 1;
        case XT_SR_DEPC: *out = cpu->depc; return 1;
        case XT_SR_CPENABLE: *out = cpu->cpenable; return 1;
        case XT_SR_INTERRUPT: *out = cpu->interrupt; return 1;
        case XT_SR_INTENABLE: *out = cpu->intenable; return 1;
        case XT_SR_PS: *out = cpu->ps; return 1;
        case XT_SR_VECBASE: *out = cpu->vecbase; return 1;
        case XT_SR_EXCCAUSE: *out = cpu->exccause; return 1;
        case XT_SR_DEBUGCAUSE: *out = cpu->debugcause; return 1;
        case XT_SR_CCOUNT: *out = cpu->ccount; return 1;
        case XT_SR_PRID: *out = (cpu->core == 0u) ? 0x0000CDCDu : 0x0000ABABu; return 1;
        case XT_SR_ICOUNT: *out = cpu->icount; return 1;
        case XT_SR_ICOUNTLEVEL: *out = cpu->icountlevel; return 1;
        case XT_SR_EXCVADDR: *out = cpu->excvaddr; return 1;
        case XT_SR_CCOMPARE0:
        case XT_SR_CCOMPARE1:
        case XT_SR_CCOMPARE2: *out = cpu->ccompare[sr - XT_SR_CCOMPARE0]; return 1;
        case XT_SR_MISC0:
        case XT_SR_MISC1:
        case XT_SR_MISC2:
        case XT_SR_MISC3: *out = cpu->misc[sr - XT_SR_MISC0]; return 1;
        default:
            if (sr >= XT_SR_EPC1 && sr <= XT_SR_EPC7) {
                *out = cpu->epc[sr - XT_SR_EPC1];
                return 1;
            }
            if (sr >= XT_SR_EPS2 && sr <= XT_SR_EPS7) {
                *out = cpu->eps[sr - XT_SR_EPS2];
                return 1;
            }
            if (sr >= XT_SR_EXCSAVE1 && sr <= XT_SR_EXCSAVE7) {
                *out = cpu->excsave[sr - XT_SR_EXCSAVE1];
                return 1;
            }
            return 0;
    }
}

static int xt_sr_write(emu_xtensa_cpu_t *cpu, uint32_t sr, uint32_t val) {
    switch (sr) {
        case XT_SR_LBEG: cpu->lbeg = val; return 1;
        case XT_SR_LEND: cpu->lend = val; return 1;
        case XT_SR_LCOUNT: cpu->lcount = val; return 1;
        case XT_SR_SAR: cpu->sar = val & 0x3Fu; return 1;
        case XT_SR_BR: cpu->br = val & 0xFFFFu; return 1;
        case XT_SR_LITBASE: cpu->litbase = val & 0xFFFFF001u; return 1;
        case XT_SR_SCOMPARE1: cpu->scompare1 = val; return 1;
        case XT_SR_ACCLO: cpu->acclo = val; return 1;
        case XT_SR_ACCHI: cpu->acchi = (uint32_t)xt_sext(val, 8u); return 1;
        case XT_SR_MR0:
        case XT_SR_MR1:
        case XT_SR_MR2:
        case XT_SR_MR3: cpu->mr[sr - XT_SR_MR0] = val; return 1;
        case XT_SR_WINDOWBASE: cpu->windowbase = val & ((cpu->num_aregs >> 2) - 1u); return 1;
        case XT_SR_WINDOWSTART: cpu->windowstart = val & ((1u << (cpu->num_aregs >> 2)) - 1u); return 1;
        case XT_SR_IBREAKENABLE: cpu->ibreakenable = val & 3u; return 1;
        case XT_SR_MEMCTL: cpu->memctl = val; return 1;
        case XT_SR_ATOMCTL: cpu->atomctl = val & 0x3Fu; return 1;
        case XT_SR_IBREAKA0:
        case XT_SR_IBREAKA1: cpu->ibreaka[sr - XT_SR_IBREAKA0] = val; return 1;
        case XT_SR_DBREAKA0:
        case XT_SR_DBREAKA1: cpu->dbreaka[sr - XT_SR_DBREAKA0] = val; return 1;
        case XT_SR_DBREAKC0:
        case XT_SR_DBREAKC1: cpu->dbreakc[sr - XT_SR_DBREAKC0] = val; return 1;
        case XT_SR_DEPC: cpu->depc = val; return 1;
        case XT_SR_CPENABLE: cpu->cpenable = val & 0xFFu; return 1;
        case XT_SR_INTSET: cpu->interrupt |= val; return 1;
        case XT_SR_INTCLEAR: cpu->interrupt &= ~val; return 1;
        case XT_SR_INTENABLE: cpu->intenable = val; return 1;
        case XT_SR_PS: cpu->ps = val & 0x0007FF3Fu; return 1;
        case XT_SR_VECBASE: cpu->vecbase = val & ~0x3FFu; return 1;
        case XT_SR_EXCCAUSE: cpu->exccause = val & 0x3Fu; return 1;
        case XT_SR_DEBUGCAUSE: cpu->debugcause = val; return 1;
        case XT_SR_CCOUNT: cpu->ccount = val; return 1;
        case XT_SR_ICOUNT: cpu->icount = val; return 1;
        case XT_SR_ICOUNTLEVEL: cpu->icountlevel = val & 0xFu; return 1;
        case XT_SR_EXCVADDR: cpu->excvaddr = val; return 1;
        case XT_SR_CCOMPARE0:
        case XT_SR_CCOMPARE1:
        case XT_SR_CCOMPARE2:
            cpu->ccompare[sr - XT_SR_CCOMPARE0] = val;
            /* Writing CCOMPARE clears the corresponding timer interrupt bit (IRQ 6 on LX106/LX6) */
            cpu->interrupt &= ~(1u << 6);
            return 1;
        case XT_SR_MISC0:
        case XT_SR_MISC1:
        case XT_SR_MISC2:
        case XT_SR_MISC3: cpu->misc[sr - XT_SR_MISC0] = val; return 1;
        default:
            if (sr >= XT_SR_EPC1 && sr <= XT_SR_EPC7) {
                cpu->epc[sr - XT_SR_EPC1] = val;
                return 1;
            }
            if (sr >= XT_SR_EPS2 && sr <= XT_SR_EPS7) {
                cpu->eps[sr - XT_SR_EPS2] = val;
                return 1;
            }
            if (sr >= XT_SR_EXCSAVE1 && sr <= XT_SR_EXCSAVE7) {
                cpu->excsave[sr - XT_SR_EXCSAVE1] = val;
                return 1;
            }
            return 0;
    }
}

/* ── SoftFloat FP helpers for LX6 ─────────────────────────────────────── */

static void xt_fp_setup_rm(const emu_xtensa_cpu_t *cpu) {
    static const uint_fast8_t rm_map[4] = {softfloat_round_near_even, softfloat_round_minMag, softfloat_round_max, softfloat_round_min};
    softfloat_roundingMode = rm_map[cpu->fcr & 3u];
    softfloat_exceptionFlags = 0u;
    softfloat_detectTininess = softfloat_tininess_afterRounding;
}

static void xt_fp_record_flags(emu_xtensa_cpu_t *cpu) {
    uint32_t f = 0u;
    if (softfloat_exceptionFlags & softfloat_flag_inexact) f |= (1u << 7);
    if (softfloat_exceptionFlags & softfloat_flag_underflow) f |= (1u << 8);
    if (softfloat_exceptionFlags & softfloat_flag_overflow) f |= (1u << 9);
    if (softfloat_exceptionFlags & softfloat_flag_infinite) f |= (1u << 10);
    if (softfloat_exceptionFlags & softfloat_flag_invalid) f |= (1u << 11);
    cpu->fsr |= f;
}

static inline int xt_f32_nan(uint32_t v) { return ((v & 0x7F800000u) == 0x7F800000u) && ((v & 0x007FFFFFu) != 0u); }

/* ── Init / Reset / Interrupt ─────────────────────────────────────────── */

emu_result_t xtensa_cpu_init(emu_xtensa_cpu_t *cpu, const emu_cpu_config_t *cfg, const emu_bus_t *bus, uint32_t core) {
    if (!cpu || !cfg || !bus || !bus->access) return EMU_INVALID;
    if (cfg->architecture != EMU_ARCH_XTENSA) return EMU_INVALID;
    if (cfg->model > EMU_XTENSA_MODEL_LX7) return EMU_UNSUPPORTED;
    if (cfg->features & ~EMU_XTENSA_FEATURE_ALL_MASK) return EMU_UNSUPPORTED;

    uint32_t features = cfg->features;
    if (cfg->model == EMU_XTENSA_MODEL_LX106) {
        if (features == 0u) features = EMU_XTENSA_LX106_FEATURES;
        /* LX106 does not have windowed registers, hardware loops, FP, MAC16, DIV32, or S32C1I. */
        if (features & (EMU_XTENSA_FEATURE_WINDOWED | EMU_XTENSA_FEATURE_LOOP | EMU_XTENSA_FEATURE_FP | EMU_XTENSA_FEATURE_MAC16 |
                        EMU_XTENSA_FEATURE_DIV32 | EMU_XTENSA_FEATURE_S32C1I | EMU_XTENSA_FEATURE_BOOLEAN))
            return EMU_UNSUPPORTED;
    } else if (cfg->model == EMU_XTENSA_MODEL_LX6 || cfg->model == EMU_XTENSA_MODEL_LX7) {
        if (features == 0u) features = EMU_XTENSA_LX6_FEATURES;
    }

    memset(cpu, 0, sizeof(*cpu));
    cpu->config = *cfg;
    cpu->config.features = features;
    cpu->bus = bus;
    cpu->core = core;
    cpu->num_aregs = (features & EMU_XTENSA_FEATURE_WINDOWED) ? 64u : 16u;
    cpu->num_irqs = (cfg->model == EMU_XTENSA_MODEL_LX106) ? 15u : 32u;

    /* Default interrupt priority levels (level 1 for standard IRQs, level 3 for timer/high-pri) */
    for (unsigned i = 0u; i < 32u; ++i) cpu->irq_level[i] = 1u;
    if (cfg->model == EMU_XTENSA_MODEL_LX6 || cfg->model == EMU_XTENSA_MODEL_LX7) {
        cpu->irq_level[14] = 7u; /* NMI */
        cpu->irq_level[15] = 3u; /* CCOMPARE1 */
        cpu->irq_level[16] = 5u; /* CCOMPARE2 */
        cpu->irq_level[19] = 2u;
        cpu->irq_level[20] = 2u;
        cpu->irq_level[21] = 2u;
        cpu->irq_level[22] = 3u;
        cpu->irq_level[23] = 3u;
        cpu->irq_level[24] = 4u;
        cpu->irq_level[25] = 4u;
        cpu->irq_level[26] = 5u;
        cpu->irq_level[27] = 3u;
        cpu->irq_level[28] = 4u;
        cpu->irq_level[29] = 3u;
        cpu->irq_level[30] = 4u;
        cpu->irq_level[31] = 5u;
    }
    return EMU_OK;
}

emu_result_t xtensa_cpu_reset(emu_xtensa_cpu_t *cpu, uint64_t entry) {
    if (!cpu || entry > UINT32_MAX) return EMU_INVALID;
    memset(cpu->ar, 0, sizeof(cpu->ar));
    memset(cpu->f, 0, sizeof(cpu->f));
    memset(cpu->itlb_attr, 2, sizeof(cpu->itlb_attr));
    memset(cpu->dtlb_attr, 2, sizeof(cpu->dtlb_attr));
    cpu->pc = (uint32_t)entry;
    cpu->run_state = EMU_RUNNING;
    cpu->ps = 0x0000001Fu; /* INTLEVEL=15, EXCM=1 at reset */
    cpu->sar = 0u;
    cpu->br = 0u;
    cpu->lbeg = cpu->lend = cpu->lcount = 0u;
    cpu->litbase = 0u;
    cpu->scompare1 = 0u;
    cpu->acclo = cpu->acchi = 0u;
    memset(cpu->mr, 0, sizeof(cpu->mr));
    cpu->windowbase = 0u;
    cpu->windowstart = 1u;
    cpu->vecbase = 0x40000000u;
    memset(cpu->epc, 0, sizeof(cpu->epc));
    memset(cpu->eps, 0, sizeof(cpu->eps));
    cpu->depc = 0u;
    memset(cpu->excsave, 0, sizeof(cpu->excsave));
    cpu->exccause = 0u;
    cpu->excvaddr = 0u;
    cpu->debugcause = 0u;
    cpu->cpenable = xt_has(cpu, EMU_XTENSA_FEATURE_FP) ? 1u : 0u;
    cpu->interrupt = 0u;
    cpu->intenable = 0u;
    cpu->ccount = 0u;
    memset(cpu->ccompare, 0, sizeof(cpu->ccompare));
    cpu->icount = cpu->icountlevel = 0u;
    cpu->ibreakenable = 0u;
    memset(cpu->ibreaka, 0, sizeof(cpu->ibreaka));
    memset(cpu->dbreaka, 0, sizeof(cpu->dbreaka));
    memset(cpu->dbreakc, 0, sizeof(cpu->dbreakc));
    cpu->memctl = 0u;
    cpu->atomctl = 0x28u;
    memset(cpu->misc, 0, sizeof(cpu->misc));
    cpu->threadptr = 0u;
    cpu->fcr = 0u;
    cpu->fsr = 0u;
    return EMU_OK;
}

emu_result_t xtensa_cpu_interrupt(emu_xtensa_cpu_t *cpu, uint32_t source, int asserted) {
    if (!cpu || source >= cpu->num_irqs) return EMU_INVALID;
    if (asserted)
        cpu->interrupt |= (1u << source);
    else
        cpu->interrupt &= ~(1u << source);
    if (asserted && cpu->run_state == EMU_SLEEPING && (cpu->intenable & (1u << source))) cpu->run_state = EMU_RUNNING;
    return EMU_OK;
}

/* ── Single-step execution ────────────────────────────────────────────── */

emu_result_t xtensa_cpu_step(emu_xtensa_cpu_t *cpu, emu_execution_event_t *event) {
    if (!cpu || !event) return EMU_INVALID;
    memset(event, 0, sizeof(*event));

    /* Check pending enabled interrupts above current effective PS.INTLEVEL */
    uint32_t eff_level = (cpu->ps & XT_PS_EXCM) ? ((cpu->ps & XT_PS_INTLEVEL_MASK) < 1u ? 1u : (cpu->ps & XT_PS_INTLEVEL_MASK))
                                                : (cpu->ps & XT_PS_INTLEVEL_MASK);
    uint32_t pend = cpu->interrupt & cpu->intenable;
    if (pend) {
        uint32_t best_lvl = 0u, best_irq = 0u;
        for (uint32_t i = 0u; i < cpu->num_irqs; ++i) {
            if (!(pend & (1u << i))) continue;
            uint32_t lvl = cpu->irq_level[i];
            if (lvl > eff_level && lvl > best_lvl) {
                best_lvl = lvl;
                best_irq = i;
            }
        }
        if (best_lvl > 0u) {
            xt_take_interrupt(cpu, best_lvl, best_irq, event);
            return EMU_OK;
        }
    }

    if (cpu->run_state == EMU_SLEEPING) {
        cpu->ccount += 1u;
        if (xt_has(cpu, EMU_XTENSA_FEATURE_TIMER_INT) && cpu->ccompare[0] && cpu->ccount == cpu->ccompare[0]) {
            cpu->interrupt |= (1u << 6);
            if (cpu->intenable & (1u << 6)) cpu->run_state = EMU_RUNNING;
        }
        event->address = cpu->pc;
        event->next_address = cpu->pc;
        event->length = 0u;
        event->cycles = 1u;
        event->outcome = EMU_IDLE;
        event->insn_class = EMU_INSN_SYSTEM;
        return EMU_OK;
    }

    uint32_t pc = cpu->pc;
    uint8_t b0 = 0, b1 = 0, b2 = 0;
    for (unsigned i = 0; i < 2; ++i) {
        uint32_t addr = pc + i;
        if (xt_fetch8(cpu, addr, i == 0 ? &b0 : &b1) == EMU_OK) continue;
        xt_take_exception(cpu, xt_memory_exception(cpu, EMU_FETCH, addr), addr, pc, event);
        return EMU_OK;
    }
    uint32_t len = (b0 & 0x8u) ? 2u : 3u;
    uint32_t insn = (uint32_t)b0 | ((uint32_t)b1 << 8);
    if (len == 3u) {
        if (xt_fetch8(cpu, pc + 2u, &b2) != EMU_OK) {
            xt_take_exception(cpu, xt_memory_exception(cpu, EMU_FETCH, pc + 2u), pc + 2u, pc, event);
            return EMU_OK;
        }
        insn |= ((uint32_t)b2 << 16);
    }

    emu_insn_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    if (!xt_classify_full(pc, insn, len, cpu->config.features, &meta)) {
        xt_take_exception(cpu, XT_EXC_ILLEGAL_INSN, pc, pc, event);
        return EMU_OK;
    }

    uint32_t next_pc = pc + len;
    uint32_t cyc = meta.base_cycles ? (uint32_t)meta.base_cycles : 1u;
    uint32_t op0 = insn & 0xFu;
    uint32_t t = (insn >> 4) & 0xFu;
    uint32_t s = (insn >> 8) & 0xFu;
    uint32_t r = (insn >> 12) & 0xFu;
    uint32_t op1 = (insn >> 16) & 0xFu;
    uint32_t op2 = (insn >> 20) & 0xFu;

    /* ── Execute 16-bit Density instructions ──────────────────────────── */
    if (len == 2u) {
        switch (op0) {
            case 8u: { /* L32I.N */
                uint32_t addr = xt_ar_get(cpu, s) + (r << 2);
                if (addr & 3u) {
                    xt_take_exception(cpu, XT_EXC_LOAD_STORE_ALIGN, addr, pc, event);
                    return EMU_OK;
                }
                uint32_t val = 0u;
                if (xt_read(cpu, addr, 4u, &val) != EMU_OK) {
                    xt_take_exception(cpu, xt_memory_exception(cpu, EMU_READ, addr), addr, pc, event);
                    return EMU_OK;
                }
                xt_ar_set(cpu, t, val);
                break;
            }
            case 9u: { /* S32I.N */
                uint32_t addr = xt_ar_get(cpu, s) + (r << 2);
                if (addr & 3u) {
                    xt_take_exception(cpu, XT_EXC_LOAD_STORE_ALIGN, addr, pc, event);
                    return EMU_OK;
                }
                if (xt_write(cpu, addr, 4u, xt_ar_get(cpu, t)) != EMU_OK) {
                    xt_take_exception(cpu, xt_memory_exception(cpu, EMU_WRITE, addr), addr, pc, event);
                    return EMU_OK;
                }
                break;
            }
            case 10u: xt_ar_set(cpu, r, xt_ar_get(cpu, s) + xt_ar_get(cpu, t)); break; /* ADD.N */
            case 11u: {                                                                /* ADDI.N */
                int32_t imm = (t == 0u) ? -1 : (int32_t)t;
                xt_ar_set(cpu, r, xt_ar_get(cpu, s) + (uint32_t)imm);
                break;
            }
            case 12u:
                if ((t & 8u) == 0u) { /* MOVI.N */
                    uint32_t imm7 = r | ((t & 7u) << 4);
                    int32_t val = ((imm7 & 0x60u) == 0x60u) ? (int32_t)(imm7 | 0xFFFFFF80u) : (int32_t)imm7;
                    xt_ar_set(cpu, s, (uint32_t)val);
                } else { /* BEQZ.N / BNEZ.N */
                    int taken = ((t & 4u) == 0u) ? (xt_ar_get(cpu, s) == 0u) : (xt_ar_get(cpu, s) != 0u);
                    if (taken) {
                        next_pc = (uint32_t)meta.target;
                        cyc = 2u;
                    }
                }
                break;
            case 13u:
                if (r == 0u) {
                    xt_ar_set(cpu, t, xt_ar_get(cpu, s)); /* MOV.N */
                } else if (t == 0u) {                     /* RET.N */
                    next_pc = xt_ar_get(cpu, 0u);
                } else if (t == 1u) { /* RETW.N */
                    uint32_t ra = xt_ar_get(cpu, 0u);
                    uint32_t n = (ra >> 30) & 3u;
                    if (n == 0u) {
                        xt_take_exception(cpu, XT_EXC_ILLEGAL_INSN, pc, pc, event);
                        return EMU_OK;
                    }
                    if (xt_window_underflow_check(cpu, n, pc, event)) return EMU_OK;
                    uint32_t nwin = cpu->num_aregs >> 2;
                    cpu->windowstart &= ~(1u << cpu->windowbase);
                    cpu->windowbase = (cpu->windowbase - n) & (nwin - 1u);
                    next_pc = (pc & 0xC0000000u) | (ra & 0x3FFFFFFFu);
                } else if (t == 2u) { /* BREAK.N */
                    cpu->debugcause = (1u << 4);
                    xt_take_exception(cpu, XT_EXC_ILLEGAL_INSN, pc, pc, event);
                    return EMU_OK;
                }
                break;
            default: break;
        }
        goto finish_step;
    }

    /* ── Execute 24-bit Standard instructions ─────────────────────────── */
    switch (op0) {
        case 0u: { /* QRST */
            if (op1 == 0u && op2 == 0u) {
                if (r == 0u) {
                    if (t == 8u) { /* RET */
                        next_pc = xt_ar_get(cpu, 0u);
                    } else if (t == 9u) { /* RETW */
                        uint32_t ra = xt_ar_get(cpu, 0u);
                        uint32_t n = (ra >> 30) & 3u;
                        if (n == 0u) {
                            xt_take_exception(cpu, XT_EXC_ILLEGAL_INSN, pc, pc, event);
                            return EMU_OK;
                        }
                        if (xt_window_underflow_check(cpu, n, pc, event)) return EMU_OK;
                        uint32_t nwin = cpu->num_aregs >> 2;
                        cpu->windowstart &= ~(1u << cpu->windowbase);
                        cpu->windowbase = (cpu->windowbase - n) & (nwin - 1u);
                        next_pc = (pc & 0xC0000000u) | (ra & 0x3FFFFFFFu);
                    } else if (t == 10u) { /* JX */
                        next_pc = xt_ar_get(cpu, s);
                    } else if (t >= 12u) { /* CALLX0/4/8/12 */
                        uint32_t n = t - 12u;
                        uint32_t target = xt_ar_get(cpu, s);
                        if (n == 0u) {
                            xt_ar_set(cpu, 0u, next_pc);
                        } else {
                            xt_ar_set(cpu, n * 4u, (n << 30) | (next_pc & 0x3FFFFFFFu));
                            cpu->ps = (cpu->ps & ~XT_PS_CALLINC_MASK) | (n << XT_PS_CALLINC_SHIFT);
                        }
                        next_pc = target;
                    }
                } else if (r == 1u) { /* MOVSP */
                    uint32_t nwin = cpu->num_aregs >> 2;
                    uint32_t prev = (cpu->windowbase - 1u) & (nwin - 1u);
                    if (!(cpu->windowstart & (1u << prev))) {
                        xt_take_exception(cpu, XT_EXC_ALLOCA, pc, pc, event);
                        return EMU_OK;
                    }
                    xt_ar_set(cpu, t, xt_ar_get(cpu, s));
                } else if (r == 3u) {
                    if (t == 0u && s == 0u) { /* RFE */
                        cpu->ps &= ~XT_PS_EXCM;
                        next_pc = cpu->epc[0];
                    } else if (t == 0u && s == 2u) { /* RFDE */
                        next_pc = cpu->depc;
                    } else if (t == 0u && (s == 4u || s == 5u)) { /* RFWO / RFWU */
                        cpu->windowbase = (cpu->ps & XT_PS_OWB_MASK) >> XT_PS_OWB_SHIFT;
                        cpu->ps &= ~XT_PS_EXCM;
                        next_pc = cpu->epc[0];
                    } else if (t == 1u && s >= 2u && s <= 7u) { /* RFI s */
                        cpu->ps = cpu->eps[s - 2u];
                        next_pc = cpu->epc[s - 1u];
                    }
                } else if (r == 4u) { /* BREAK */
                    cpu->debugcause = (1u << 3);
                    xt_take_exception(cpu, XT_EXC_ILLEGAL_INSN, pc, pc, event);
                    return EMU_OK;
                } else if (r == 5u) { /* SYSCALL */
                    xt_take_exception(cpu, XT_EXC_SYSCALL, pc, pc, event);
                    return EMU_OK;
                } else if (r == 6u) { /* RSIL */
                    xt_ar_set(cpu, t, cpu->ps);
                    cpu->ps = (cpu->ps & ~XT_PS_INTLEVEL_MASK) | (s & XT_PS_INTLEVEL_MASK);
                } else if (r == 7u) { /* WAITI */
                    cpu->ps = (cpu->ps & ~XT_PS_INTLEVEL_MASK) | (s & XT_PS_INTLEVEL_MASK);
                    if (!(cpu->interrupt & cpu->intenable)) cpu->run_state = EMU_SLEEPING;
                }
                break;
            }
            if (op1 == 0u) {
                uint32_t vs = xt_ar_get(cpu, s), vt = xt_ar_get(cpu, t);
                switch (op2) {
                    case 1u: xt_ar_set(cpu, r, vs & vt); break;
                    case 2u: xt_ar_set(cpu, r, vs | vt); break;
                    case 3u: xt_ar_set(cpu, r, vs ^ vt); break;
                    case 4u:
                        if (r == 0u)
                            cpu->sar = vs & 31u; /* SSR */
                        else if (r == 1u)
                            cpu->sar = 32u - (vs & 31u); /* SSL */
                        else if (r == 2u)
                            cpu->sar = (vs & 3u) << 3; /* SSA8L */
                        else if (r == 3u)
                            cpu->sar = 32u - ((vs & 3u) << 3); /* SSA8B */
                        else if (r == 4u)
                            cpu->sar = s | ((t & 1u) << 4); /* SSAI */
                        else if (r == 8u) {                 /* ROTW */
                            int32_t rot = xt_sext(t, 4u);
                            cpu->windowbase = (cpu->windowbase + (uint32_t)rot) & ((cpu->num_aregs >> 2) - 1u);
                        } else if (r == 14u) { /* NSA */
                            uint32_t x = (vs & 0x80000000u) ? ~vs : vs;
                            xt_ar_set(cpu, t, x ? (xt_clz32(x) - 1u) : 31u);
                        } else if (r == 15u) { /* NSAU */
                            xt_ar_set(cpu, t, xt_clz32(vs));
                        }
                        break;
                    case 5u: { /* WITLB / WDTLB / RITLB1 / RDTLB1 */
                        uint8_t *attr = r < 8u ? cpu->itlb_attr : cpu->dtlb_attr;
                        unsigned region = vs >> 29;
                        if (r & 1u)
                            xt_ar_set(cpu, t, (region << 29) | attr[region]);
                        else
                            attr[region] = vt & 15u;
                        break;
                    }
                    case 6u:
                        xt_ar_set(cpu, r, (s == 0u) ? (uint32_t)(-(int32_t)vt) : ((int32_t)vt < 0 ? (uint32_t)(-(int32_t)vt) : vt));
                        break;
                    case 8u: xt_ar_set(cpu, r, vs + vt); break;
                    case 9u: xt_ar_set(cpu, r, (vs << 1) + vt); break;
                    case 10u: xt_ar_set(cpu, r, (vs << 2) + vt); break;
                    case 11u: xt_ar_set(cpu, r, (vs << 3) + vt); break;
                    case 12u: xt_ar_set(cpu, r, vs - vt); break;
                    case 13u: xt_ar_set(cpu, r, (vs << 1) - vt); break;
                    case 14u: xt_ar_set(cpu, r, (vs << 2) - vt); break;
                    case 15u: xt_ar_set(cpu, r, (vs << 3) - vt); break;
                    default: break;
                }
                break;
            }
            if (op1 == 1u) {
                uint32_t vs = xt_ar_get(cpu, s), vt = xt_ar_get(cpu, t);
                switch (op2) {
                    case 0u:
                    case 1u: xt_ar_set(cpu, r, vs << (32u - (t | ((op2 & 1u) << 4)))); break; /* SLLI */
                    case 2u:
                    case 3u: xt_ar_set(cpu, r, (uint32_t)((int32_t)vt >> (s | ((op2 & 1u) << 4)))); break; /* SRAI */
                    case 4u: xt_ar_set(cpu, r, vt >> s); break;                                            /* SRLI */
                    case 6u: {                                                                             /* XSR */
                        uint32_t sr = s | (r << 4), old = 0u;
                        if (!xt_sr_read(cpu, sr, &old) || !xt_sr_write(cpu, sr, vt)) {
                            xt_take_exception(cpu, XT_EXC_ILLEGAL_INSN, pc, pc, event);
                            return EMU_OK;
                        }
                        xt_ar_set(cpu, t, old);
                        break;
                    }
                    case 8u: { /* SRC */
                        uint64_t comb = ((uint64_t)vs << 32) | vt;
                        xt_ar_set(cpu, r, (uint32_t)(comb >> (cpu->sar & 31u)));
                        break;
                    }
                    case 9u: xt_ar_set(cpu, r, (cpu->sar >= 32u) ? 0u : (vt >> cpu->sar)); break;                     /* SRL */
                    case 10u: xt_ar_set(cpu, r, (cpu->sar >= 32u) ? 0u : (vs << (32u - cpu->sar))); break;            /* SLL */
                    case 11u: xt_ar_set(cpu, r, (uint32_t)((int32_t)vt >> (cpu->sar > 31u ? 31u : cpu->sar))); break; /* SRA */
                    case 12u: xt_ar_set(cpu, r, (vs & 0xFFFFu) * (vt & 0xFFFFu)); break;                              /* MUL16U */
                    case 13u: xt_ar_set(cpu, r, (uint32_t)((int32_t)(int16_t)vs * (int32_t)(int16_t)vt)); break;      /* MUL16S */
                    default: break;
                }
                break;
            }
            if (op1 == 2u) {
                uint32_t vs = xt_ar_get(cpu, s), vt = xt_ar_get(cpu, t);
                if (op2 <= 4u) { /* ANDB/ANDBC/ORB/ORBC/XORB */
                    uint32_t bs = (cpu->br >> s) & 1u, bt = (cpu->br >> t) & 1u, res = 0u;
                    if (op2 == 0u)
                        res = bs & bt;
                    else if (op2 == 1u)
                        res = bs & (bt ^ 1u);
                    else if (op2 == 2u)
                        res = bs | bt;
                    else if (op2 == 3u)
                        res = bs | (bt ^ 1u);
                    else
                        res = bs ^ bt;
                    cpu->br = (cpu->br & ~(1u << r)) | (res << r);
                } else if (op2 == 8u) {
                    xt_ar_set(cpu, r, vs * vt);
                } else if (op2 == 10u) {
                    xt_ar_set(cpu, r, (uint32_t)(((uint64_t)vs * (uint64_t)vt) >> 32));
                } else if (op2 == 11u) {
                    xt_ar_set(cpu, r, (uint32_t)(((int64_t)(int32_t)vs * (int64_t)(int32_t)vt) >> 32));
                } else if (op2 >= 12u) {
                    if (vt == 0u) {
                        xt_take_exception(cpu, XT_EXC_INT_DIVIDE_BY_ZERO, pc, pc, event);
                        return EMU_OK;
                    }
                    if (op2 == 12u)
                        xt_ar_set(cpu, r, vs / vt);
                    else if (op2 == 13u)
                        xt_ar_set(cpu, r, (vs == 0x80000000u && vt == 0xFFFFFFFFu) ? 0x80000000u : (uint32_t)((int32_t)vs / (int32_t)vt));
                    else if (op2 == 14u)
                        xt_ar_set(cpu, r, vs % vt);
                    else
                        xt_ar_set(cpu, r, (vs == 0x80000000u && vt == 0xFFFFFFFFu) ? 0u : (uint32_t)((int32_t)vs % (int32_t)vt));
                }
                break;
            }
            if (op1 == 3u) {
                uint32_t vs = xt_ar_get(cpu, s), vt = xt_ar_get(cpu, t);
                switch (op2) {
                    case 0u: { /* RSR */
                        uint32_t sr = s | (r << 4), val = 0u;
                        if (!xt_sr_read(cpu, sr, &val)) {
                            xt_take_exception(cpu, XT_EXC_ILLEGAL_INSN, pc, pc, event);
                            return EMU_OK;
                        }
                        xt_ar_set(cpu, t, val);
                        break;
                    }
                    case 1u: { /* WSR */
                        uint32_t sr = s | (r << 4);
                        if (!xt_sr_write(cpu, sr, vt)) {
                            xt_take_exception(cpu, XT_EXC_ILLEGAL_INSN, pc, pc, event);
                            return EMU_OK;
                        }
                        break;
                    }
                    case 2u: xt_ar_set(cpu, r, (uint32_t)xt_sext(vs, t + 8u)); break; /* SEXT */
                    case 3u: {                                                        /* CLAMPS */
                        int32_t hi = (int32_t)((1u << (t + 7u)) - 1u), lo = -(int32_t)(1u << (t + 7u)), sv = (int32_t)vs;
                        xt_ar_set(cpu, r, (uint32_t)(sv > hi ? hi : sv < lo ? lo : sv));
                        break;
                    }
                    case 4u: xt_ar_set(cpu, r, (int32_t)vs < (int32_t)vt ? vs : vt); break;
                    case 5u: xt_ar_set(cpu, r, (int32_t)vs > (int32_t)vt ? vs : vt); break;
                    case 6u: xt_ar_set(cpu, r, vs < vt ? vs : vt); break;
                    case 7u: xt_ar_set(cpu, r, vs > vt ? vs : vt); break;
                    case 8u:
                        if (vt == 0u) xt_ar_set(cpu, r, vs);
                        break;
                    case 9u:
                        if (vt != 0u) xt_ar_set(cpu, r, vs);
                        break;
                    case 10u:
                        if ((int32_t)vt < 0) xt_ar_set(cpu, r, vs);
                        break;
                    case 11u:
                        if ((int32_t)vt >= 0) xt_ar_set(cpu, r, vs);
                        break;
                    case 12u:
                        if (!((cpu->br >> t) & 1u)) xt_ar_set(cpu, r, vs);
                        break;
                    case 13u:
                        if ((cpu->br >> t) & 1u) xt_ar_set(cpu, r, vs);
                        break;
                    case 14u: { /* RUR */
                        uint32_t ur = (s << 4) | t;
                        uint32_t v = (ur == XT_UR_THREADPTR) ? cpu->threadptr
                                     : (ur == XT_UR_FCR)     ? cpu->fcr
                                     : (ur == XT_UR_FSR)     ? cpu->fsr
                                                             : 0u;
                        xt_ar_set(cpu, r, v);
                        break;
                    }
                    case 15u: { /* WUR */
                        uint32_t ur = (r << 4) | s;
                        if (ur == XT_UR_THREADPTR)
                            cpu->threadptr = vt;
                        else if (ur == XT_UR_FCR)
                            cpu->fcr = vt & 0x7Fu;
                        else if (ur == XT_UR_FSR)
                            cpu->fsr = vt & 0xF80u;
                        break;
                    }
                }
                break;
            }
            if (op1 == 4u || op1 == 5u) { /* EXTUI */
                uint32_t sh = s | ((op1 & 1u) << 4);
                uint32_t mask = (1u << (op2 + 1u)) - 1u;
                xt_ar_set(cpu, r, (xt_ar_get(cpu, t) >> sh) & mask);
                break;
            }
            if (op1 == 8u) { /* LSX / SSX / LSXU / SSXU */
                if (!(cpu->cpenable & 1u)) {
                    xt_take_exception(cpu, XT_EXC_CP0_DISABLED, pc, pc, event);
                    return EMU_OK;
                }
                uint32_t addr = xt_ar_get(cpu, s) + xt_ar_get(cpu, t);
                if (addr & 3u) {
                    xt_take_exception(cpu, XT_EXC_LOAD_STORE_ALIGN, addr, pc, event);
                    return EMU_OK;
                }
                if (op2 == 0u || op2 == 1u) {
                    uint32_t val = 0u;
                    if (xt_read(cpu, addr, 4u, &val) != EMU_OK) {
                        xt_take_exception(cpu, xt_memory_exception(cpu, EMU_READ, addr), addr, pc, event);
                        return EMU_OK;
                    }
                    cpu->f[r] = val;
                } else {
                    if (xt_write(cpu, addr, 4u, cpu->f[r]) != EMU_OK) {
                        xt_take_exception(cpu, xt_memory_exception(cpu, EMU_WRITE, addr), addr, pc, event);
                        return EMU_OK;
                    }
                }
                if (op2 == 1u || op2 == 5u) xt_ar_set(cpu, s, addr);
                break;
            }
            if (op1 == 10u || op1 == 11u) { /* FP0 / FP1 (SoftFloat) */
                if (!(cpu->cpenable & 1u)) {
                    xt_take_exception(cpu, XT_EXC_CP0_DISABLED, pc, pc, event);
                    return EMU_OK;
                }
                xt_fp_setup_rm(cpu);
                if (op1 == 10u) {
                    float32_t fs = {cpu->f[s]}, ft = {cpu->f[t]}, fr = {cpu->f[r]};
                    switch (op2) {
                        case 0u: cpu->f[r] = f32_add(fs, ft).v; break;
                        case 1u: cpu->f[r] = f32_sub(fs, ft).v; break;
                        case 2u: cpu->f[r] = f32_mul(fs, ft).v; break;
                        case 4u: cpu->f[r] = f32_mulAdd(fs, ft, fr).v; break;                                         /* MADD.S */
                        case 5u: cpu->f[r] = f32_mulAdd((float32_t){fs.v ^ 0x80000000u}, ft, fr).v; break;            /* MSUB.S */
                        case 8u: xt_ar_set(cpu, r, (uint32_t)f32_to_i32(fs, softfloat_round_near_even, true)); break; /* ROUND.S */
                        case 9u: xt_ar_set(cpu, r, (uint32_t)f32_to_i32(fs, softfloat_round_minMag, true)); break;    /* TRUNC.S */
                        case 10u: xt_ar_set(cpu, r, (uint32_t)f32_to_i32(fs, softfloat_round_min, true)); break;      /* FLOOR.S */
                        case 11u: xt_ar_set(cpu, r, (uint32_t)f32_to_i32(fs, softfloat_round_max, true)); break;      /* CEIL.S */
                        case 12u: cpu->f[r] = i32_to_f32((int32_t)xt_ar_get(cpu, s)).v; break;                        /* FLOAT.S */
                        case 13u: cpu->f[r] = ui32_to_f32(xt_ar_get(cpu, s)).v; break;                                /* UFLOAT.S */
                        case 14u: xt_ar_set(cpu, r, (uint32_t)f32_to_ui32(fs, softfloat_round_minMag, true)); break;  /* UTRUNC.S */
                        case 15u:
                            if (t == 0u)
                                cpu->f[r] = cpu->f[s]; /* MOV.S */
                            else if (t == 1u)
                                cpu->f[r] = cpu->f[s] & 0x7FFFFFFFu; /* ABS.S */
                            else if (t == 4u)
                                xt_ar_set(cpu, r, cpu->f[s]); /* RFR */
                            else if (t == 5u)
                                cpu->f[r] = xt_ar_get(cpu, s); /* WFR */
                            else if (t == 6u)
                                cpu->f[r] = cpu->f[s] ^ 0x80000000u; /* NEG.S */
                            break;
                        default: break;
                    }
                    xt_fp_record_flags(cpu);
                } else { /* FP1 comparisons -> BR[r] */
                    uint32_t a = cpu->f[s], b = cpu->f[t];
                    int un = xt_f32_nan(a) || xt_f32_nan(b);
                    int eq = !un && (a == b || (((a | b) & 0x7FFFFFFFu) == 0u));
                    int sa = (int)(a >> 31), sb = (int)(b >> 31);
                    int lt = !un && !eq && (sa != sb ? sa > sb : (sa ? a > b : a < b));
                    uint32_t res = 0u;
                    if (op2 == 1u)
                        res = (uint32_t)un;
                    else if (op2 == 2u)
                        res = (uint32_t)eq;
                    else if (op2 == 3u)
                        res = (uint32_t)(un || eq);
                    else if (op2 == 4u)
                        res = (uint32_t)lt;
                    else if (op2 == 5u)
                        res = (uint32_t)(un || lt);
                    else if (op2 == 6u)
                        res = (uint32_t)(lt || eq);
                    else if (op2 == 7u)
                        res = (uint32_t)(un || lt || eq);
                    cpu->br = (cpu->br & ~(1u << r)) | (res << r);
                }
                break;
            }
            break;
        }
        case 1u: { /* L32R */
            uint32_t imm16 = (insn >> 8) & 0xFFFFu;
            uint32_t base = (cpu->litbase & 1u) ? (cpu->litbase & ~0xFFFu) : ((pc + 3u) & ~3u);
            uint32_t addr = base + ((0xFFFF0000u | imm16) << 2);
            uint32_t val = 0u;
            if (xt_read(cpu, addr, 4u, &val) != EMU_OK) {
                xt_take_exception(cpu, xt_memory_exception(cpu, EMU_READ, addr), addr, pc, event);
                return EMU_OK;
            }
            xt_ar_set(cpu, t, val);
            break;
        }
        case 2u: { /* LSAI */
            uint32_t imm8 = (insn >> 16) & 0xFFu;
            uint32_t vs = xt_ar_get(cpu, s);
            if (r == 0u || r == 1u || r == 2u || r == 9u) {
                unsigned w = (r == 0u) ? 1u : (r == 2u) ? 4u : 2u;
                uint32_t addr = vs + (imm8 * w);
                if (addr & (w - 1u)) {
                    xt_take_exception(cpu, XT_EXC_LOAD_STORE_ALIGN, addr, pc, event);
                    return EMU_OK;
                }
                uint32_t val = 0u;
                if (xt_read(cpu, addr, w, &val) != EMU_OK) {
                    xt_take_exception(cpu, xt_memory_exception(cpu, EMU_READ, addr), addr, pc, event);
                    return EMU_OK;
                }
                xt_ar_set(cpu, t, (r == 9u) ? (uint32_t)xt_sext(val, 16u) : val);
            } else if (r == 4u || r == 5u || r == 6u) {
                unsigned w = (r == 4u) ? 1u : (r == 6u) ? 4u : 2u;
                uint32_t addr = vs + (imm8 * w);
                if (addr & (w - 1u)) {
                    xt_take_exception(cpu, XT_EXC_LOAD_STORE_ALIGN, addr, pc, event);
                    return EMU_OK;
                }
                if (xt_write(cpu, addr, w, xt_ar_get(cpu, t)) != EMU_OK) {
                    xt_take_exception(cpu, xt_memory_exception(cpu, EMU_WRITE, addr), addr, pc, event);
                    return EMU_OK;
                }
            } else if (r == 10u) { /* MOVI */
                xt_ar_set(cpu, t, (uint32_t)xt_sext(imm8 | (s << 8), 12u));
            } else if (r == 12u) { /* ADDI */
                xt_ar_set(cpu, t, vs + (uint32_t)xt_sext(imm8, 8u));
            } else if (r == 13u) { /* ADDMI */
                xt_ar_set(cpu, t, vs + ((uint32_t)xt_sext(imm8, 8u) << 8));
            } else if (r == 14u) { /* S32C1I atomic compare-and-swap */
                uint32_t addr = vs + (imm8 << 2);
                if (addr & 3u) {
                    xt_take_exception(cpu, XT_EXC_LOAD_STORE_ALIGN, addr, pc, event);
                    return EMU_OK;
                }
                uint32_t old = 0u;
                if (xt_read(cpu, addr, 4u, &old) != EMU_OK) {
                    xt_take_exception(cpu, xt_memory_exception(cpu, EMU_READ, addr), addr, pc, event);
                    return EMU_OK;
                }
                if (old == cpu->scompare1) {
                    if (xt_write(cpu, addr, 4u, xt_ar_get(cpu, t)) != EMU_OK) {
                        xt_take_exception(cpu, xt_memory_exception(cpu, EMU_WRITE, addr), addr, pc, event);
                        return EMU_OK;
                    }
                }
                xt_ar_set(cpu, t, old);
            }
            break;
        }
        case 3u: { /* LSCI: LSI/SSI/LSIU/SSIU */
            if (!(cpu->cpenable & 1u)) {
                xt_take_exception(cpu, XT_EXC_CP0_DISABLED, pc, pc, event);
                return EMU_OK;
            }
            uint32_t addr = xt_ar_get(cpu, s) + (((insn >> 16) & 0xFFu) << 2);
            if (addr & 3u) {
                xt_take_exception(cpu, XT_EXC_LOAD_STORE_ALIGN, addr, pc, event);
                return EMU_OK;
            }
            if (r == 0u || r == 8u) {
                uint32_t val = 0u;
                if (xt_read(cpu, addr, 4u, &val) != EMU_OK) {
                    xt_take_exception(cpu, xt_memory_exception(cpu, EMU_READ, addr), addr, pc, event);
                    return EMU_OK;
                }
                cpu->f[t] = val;
            } else {
                if (xt_write(cpu, addr, 4u, cpu->f[t]) != EMU_OK) {
                    xt_take_exception(cpu, xt_memory_exception(cpu, EMU_WRITE, addr), addr, pc, event);
                    return EMU_OK;
                }
            }
            if (r == 8u || r == 12u) xt_ar_set(cpu, s, addr);
            break;
        }
        case 4u: { /* MAC16: signed/unsigned 16x16 multiply-accumulate into 40-bit ACC */
            int32_t x = (int16_t)(xt_ar_get(cpu, s) >> ((op2 & 2u) ? 16u : 0u));
            int32_t y = (int16_t)(xt_ar_get(cpu, t) >> ((op2 & 1u) ? 16u : 0u));
            int64_t prod = (int64_t)x * (int64_t)y;
            int64_t acc = ((int64_t)(int8_t)(cpu->acchi & 0xFFu) << 32) | (uint64_t)cpu->acclo;
            if ((op1 & 3u) == 3u)
                acc -= prod;
            else if ((op1 & 3u) == 2u)
                acc += prod;
            else
                acc = prod;
            cpu->acclo = (uint32_t)acc;
            cpu->acchi = (uint32_t)xt_sext((uint32_t)(acc >> 32), 8u);
            break;
        }
        case 5u: { /* CALL0 / CALL4 / CALL8 / CALL12 */
            uint32_t n = t & 3u;
            if (n == 0u) {
                xt_ar_set(cpu, 0u, next_pc);
            } else {
                xt_ar_set(cpu, n * 4u, (n << 30) | (next_pc & 0x3FFFFFFFu));
                cpu->ps = (cpu->ps & ~XT_PS_CALLINC_MASK) | (n << XT_PS_CALLINC_SHIFT);
            }
            next_pc = (uint32_t)meta.target;
            break;
        }
        case 6u: { /* SI */
            uint32_t n = t & 3u, m = (t >> 2) & 3u;
            if (n == 0u) { /* J */
                next_pc = (uint32_t)meta.target;
            } else if (n == 1u) { /* BEQZ/BNEZ/BLTZ/BGEZ */
                uint32_t vs = xt_ar_get(cpu, s);
                int taken = (m == 0u) ? (vs == 0u) : (m == 1u) ? (vs != 0u) : (m == 2u) ? ((int32_t)vs < 0) : ((int32_t)vs >= 0);
                if (taken) {
                    next_pc = (uint32_t)meta.target;
                    cyc = 2u;
                }
            } else if (n == 2u) { /* BEQI/BNEI/BLTI/BGEI */
                int32_t vs = (int32_t)xt_ar_get(cpu, s);
                int32_t c = (r == 0u) ? -1 : (int32_t)xt_b4const[r];
                int taken = (m == 0u) ? (vs == c) : (m == 1u) ? (vs != c) : (m == 2u) ? (vs < c) : (vs >= c);
                if (taken) {
                    next_pc = (uint32_t)meta.target;
                    cyc = 2u;
                }
            } else if (m == 0u) { /* ENTRY */
                uint32_t callinc = (cpu->ps & XT_PS_CALLINC_MASK) >> XT_PS_CALLINC_SHIFT;
                if (callinc && xt_window_overflow_check(cpu, callinc, pc, event)) return EMU_OK;
                uint32_t sp_val = xt_ar_get(cpu, s) - (((insn >> 12) & 0xFFFu) << 3);
                uint32_t nwin = cpu->num_aregs >> 2;
                cpu->windowbase = (cpu->windowbase + callinc) & (nwin - 1u);
                cpu->windowstart |= (1u << cpu->windowbase);
                xt_ar_set(cpu, s, sp_val);
            } else if (m == 1u && (r == 0u || r == 1u)) { /* BF / BT */
                int bit = (int)((cpu->br >> s) & 1u);
                if ((r == 0u && !bit) || (r == 1u && bit)) {
                    next_pc = (uint32_t)meta.target;
                    cyc = 2u;
                }
            } else if (m == 1u && (r >= 8u && r <= 10u)) { /* LOOP / LOOPNEZ / LOOPGTZ */
                uint32_t vs = xt_ar_get(cpu, s);
                int skip = (r == 9u && vs == 0u) || (r == 10u && (int32_t)vs <= 0);
                if (skip) {
                    next_pc = (uint32_t)meta.target;
                } else {
                    cpu->lbeg = next_pc;
                    cpu->lend = (uint32_t)meta.target;
                    cpu->lcount = vs - 1u;
                }
            } else { /* BLTUI / BGEUI */
                uint32_t vs = xt_ar_get(cpu, s), c = xt_b4constu[r];
                int taken = (m == 2u) ? (vs < c) : (vs >= c);
                if (taken) {
                    next_pc = (uint32_t)meta.target;
                    cyc = 2u;
                }
            }
            break;
        }
        case 7u: { /* B: BNONE..BBC/BBS/BBCI/BBSI */
            uint32_t vs = xt_ar_get(cpu, s), vt = xt_ar_get(cpu, t);
            int taken = 0;
            switch (r) {
                case 0u: taken = ((vs & vt) == 0u); break;
                case 1u: taken = (vs == vt); break;
                case 2u: taken = ((int32_t)vs < (int32_t)vt); break;
                case 3u: taken = (vs < vt); break;
                case 4u: taken = ((vs & vt) == vt); break;
                case 5u: taken = ((vs & (1u << (vt & 31u))) == 0u); break;
                case 6u:
                case 7u: taken = ((vs & (1u << (t | ((r & 1u) << 4)))) == 0u); break;
                case 8u: taken = ((vs & vt) != 0u); break;
                case 9u: taken = (vs != vt); break;
                case 10u: taken = ((int32_t)vs >= (int32_t)vt); break;
                case 11u: taken = (vs >= vt); break;
                case 12u: taken = ((vs & vt) != vt); break;
                case 13u: taken = ((vs & (1u << (vt & 31u))) != 0u); break;
                case 14u:
                case 15u: taken = ((vs & (1u << (t | ((r & 1u) << 4)))) != 0u); break;
            }
            if (taken) {
                next_pc = (uint32_t)meta.target;
                cyc = 2u;
            }
            break;
        }
        default: break;
    }

finish_step:
    /* Zero-overhead hardware loop back-edge check (LX6 LOOP option) */
    if (xt_has(cpu, EMU_XTENSA_FEATURE_LOOP) && next_pc == cpu->lend && cpu->lcount > 0u) {
        cpu->lcount--;
        next_pc = cpu->lbeg;
    }

    uint32_t old_ccount = cpu->ccount;
    cpu->ccount += cyc;
    if (xt_has(cpu, EMU_XTENSA_FEATURE_TIMER_INT) && cpu->ccompare[0] != 0u) {
        if ((uint32_t)(cpu->ccount - cpu->ccompare[0]) < cyc && old_ccount != cpu->ccount) cpu->interrupt |= (1u << 6);
    }

    cpu->pc = next_pc;
    event->address = pc;
    event->next_address = next_pc;
    event->length = len;
    event->cycles = cyc;
    event->outcome = EMU_INSN;
    event->insn_class = meta.kind;
    event->mem_ops = meta.mem_ops;
    event->flags = (uint16_t)meta.flags;
    return EMU_OK;
}
