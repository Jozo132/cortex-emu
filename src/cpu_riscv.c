/* SPDX-License-Identifier: MIT */
#include "riscv_internal.h"
#include "platform.h"
#include "softfloat.h"
#include <string.h>

static inline int32_t sign_ext(uint32_t val, unsigned bits) {
    uint32_t shift = 32u - bits;
    return (int32_t)(val << shift) >> shift;
}

static inline uint32_t rv_clz32(uint32_t v) {
    if (!v) return 32u;
    uint32_t n = 0;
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

static inline uint32_t rv_ctz32(uint32_t v) {
    if (!v) return 32u;
    uint32_t n = 0;
    if (!(v & 0x0000FFFFu)) {
        n += 16u;
        v >>= 16;
    }
    if (!(v & 0x000000FFu)) {
        n += 8u;
        v >>= 8;
    }
    if (!(v & 0x0000000Fu)) {
        n += 4u;
        v >>= 4;
    }
    if (!(v & 0x00000003u)) {
        n += 2u;
        v >>= 2;
    }
    if (!(v & 0x00000001u)) n += 1u;
    return n;
}

static inline uint32_t rv_cpop32(uint32_t v) {
    v = v - ((v >> 1) & 0x55555555u);
    v = (v & 0x33333333u) + ((v >> 2) & 0x33333333u);
    return (((v + (v >> 4)) & 0x0F0F0F0Fu) * 0x01010101u) >> 24;
}

static inline uint32_t rv_brev8(uint32_t v) {
    v = ((v & 0x55555555u) << 1) | ((v & 0xAAAAAAAAu) >> 1);
    v = ((v & 0x33333333u) << 2) | ((v & 0xCCCCCCCCu) >> 2);
    v = ((v & 0x0F0F0F0Fu) << 4) | ((v & 0xF0F0F0F0u) >> 4);
    return v;
}

static inline uint32_t rv_rev8(uint32_t v) {
    return ((v & 0x000000FFu) << 24) | ((v & 0x0000FF00u) << 8) | ((v & 0x00FF0000u) >> 8) | ((v & 0xFF000000u) >> 24);
}

static inline uint32_t rv_orc_b(uint32_t v) {
    uint32_t r = 0;
    if (v & 0x000000FFu) r |= 0x000000FFu;
    if (v & 0x0000FF00u) r |= 0x0000FF00u;
    if (v & 0x00FF0000u) r |= 0x00FF0000u;
    if (v & 0xFF000000u) r |= 0xFF000000u;
    return r;
}

static inline uint32_t rv_zip(uint32_t v) {
    uint32_t r = 0;
    for (unsigned i = 0; i < 16u; ++i) {
        r |= ((v >> i) & 1u) << (2u * i);
        r |= ((v >> (i + 16u)) & 1u) << (2u * i + 1u);
    }
    return r;
}

static inline uint32_t rv_unzip(uint32_t v) {
    uint32_t r = 0;
    for (unsigned i = 0; i < 16u; ++i) {
        r |= ((v >> (2u * i)) & 1u) << i;
        r |= ((v >> (2u * i + 1u)) & 1u) << (i + 16u);
    }
    return r;
}

static inline uint32_t rv_rol32(uint32_t v, uint32_t sh) {
    sh &= 31u;
    return sh ? ((v << sh) | (v >> (32u - sh))) : v;
}

static inline uint32_t rv_ror32(uint32_t v, uint32_t sh) {
    sh &= 31u;
    return sh ? ((v >> sh) | (v << (32u - sh))) : v;
}

static inline int rv_has(const emu_riscv_cpu_t *cpu, uint32_t feat) { return (cpu->config.features & feat) != 0u; }

static inline int rv_is_hazard3(const emu_riscv_cpu_t *cpu) { return cpu->config.model == EMU_RISCV_MODEL_HAZARD3; }

static inline int rv_is_qingke(const emu_riscv_cpu_t *cpu) {
    return cpu->config.model == EMU_RISCV_MODEL_QINGKE_V2A || cpu->config.model == EMU_RISCV_MODEL_QINGKE_V3 ||
           cpu->config.model == EMU_RISCV_MODEL_QINGKE_V4 || rv_has(cpu, EMU_RISCV_FEATURE_QINGKE_PFIC);
}

static inline int rv_is_qingke_v2a(const emu_riscv_cpu_t *cpu) { return cpu->config.model == EMU_RISCV_MODEL_QINGKE_V2A; }

static inline int rv_is_qingke_v4c(const emu_riscv_cpu_t *cpu) {
    return cpu->config.model == EMU_RISCV_MODEL_QINGKE_V4 && !rv_has(cpu, EMU_RISCV_FEATURE_F);
}

static inline int rv_is_esp32c3(const emu_riscv_cpu_t *cpu) {
    return cpu->config.model == EMU_RISCV_MODEL_ESP32C3 || rv_has(cpu, EMU_RISCV_FEATURE_ESP_INTC);
}

static inline int rv_reg_ok(const emu_riscv_cpu_t *cpu, uint32_t reg) { return reg < cpu->num_gprs; }

/* ── Espressif ESP32-C3 31-line prioritized INTC helpers ──────────────── */

void riscv_esp_intc_set_enable(emu_riscv_cpu_t *cpu, uint32_t mask) {
    if (cpu) cpu->esp_irq_enable = mask & 0xFFFFFFFEu;
}

void riscv_esp_intc_set_prio(emu_riscv_cpu_t *cpu, uint32_t cpu_irq, uint32_t prio) {
    if (cpu && cpu_irq >= 1u && cpu_irq < RV_ESP_MAX_CPU_IRQS) cpu->esp_irq_prio[cpu_irq] = (uint8_t)(prio & 0xFu);
}

void riscv_esp_intc_set_thresh(emu_riscv_cpu_t *cpu, uint32_t thresh) {
    if (cpu) cpu->esp_irq_thresh = thresh & 0xFu;
}

static int esp_find_best_irq(const emu_riscv_cpu_t *cpu, uint32_t *out_irq) {
    uint32_t active = cpu->esp_irq_pending & cpu->esp_irq_enable & 0xFFFFFFFEu;
    if (!active) return 0;
    int found = 0;
    uint32_t best_irq = 0u, best_prio = 0u;
    while (active) {
        uint32_t irq = rv_ctz32(active);
        uint32_t prio = cpu->esp_irq_prio[irq] & 0xFu;
        /* ESP32-C3 TRM: priority 1..15, higher number = higher urgency, must be >= threshold */
        if (prio > 0u && prio >= cpu->esp_irq_thresh && (!found || prio > best_prio || (prio == best_prio && irq > best_irq))) {
            found = 1;
            best_irq = irq;
            best_prio = prio;
        }
        active &= active - 1u;
    }
    if (found && out_irq) *out_irq = best_irq;
    return found;
}

/* QingKe V2A flash wait-state fetch penalty (0 or 1 cycle on flash addresses < 0x20000000). */
static inline uint32_t qk_fetch_extra(const emu_riscv_cpu_t *cpu, uint32_t pc) {
    if (!rv_is_qingke_v2a(cpu) || !cpu->qk_flash_ws) return 0u;
    return (pc < 0x20000000u) ? cpu->qk_flash_ws : 0u;
}

static inline uint32_t qk_data_extra(const emu_riscv_cpu_t *cpu, uint32_t addr) {
    if (rv_is_qingke_v4c(cpu)) {
        if (addr >= 0x40000000u && addr < 0xE0000000u) return 1u;
        if (addr < 0x20000000u) return 2u; /* Flash data load penalty measured on CH32V208 silicon */
        return 1u;                         /* SRAM load latency measured on CH32V208 silicon */
    }
    if (!rv_is_qingke_v2a(cpu)) return 0u;
    if (addr >= 0x40000000u && addr < 0xE0000000u) return 1u; /* APB peripheral bridge latency */
    if (addr < 0x20000000u) return cpu->qk_flash_ws;          /* Flash data read wait state */
    return 0u;
}

/* ── QingKe PFIC / HPE / VTF helpers (V2A/V3/V4 reusable) ────────────── */

static const uint8_t qk_hpe_regs_e[10] = {1u, 5u, 6u, 7u, 10u, 11u, 12u, 13u, 14u, 15u};
static const uint8_t qk_hpe_regs_i[16] = {1u, 5u, 6u, 7u, 10u, 11u, 12u, 13u, 14u, 15u, 16u, 17u, 28u, 29u, 30u, 31u};

static uint32_t qk_irq_mask_word(const emu_riscv_cpu_t *cpu, unsigned word) {
    uint32_t start = word * 32u;
    if (start >= cpu->num_ext_irqs) return 0u;
    uint32_t rem = cpu->num_ext_irqs - start;
    return rem >= 32u ? 0xFFFFFFFFu : ((1u << rem) - 1u);
}

static uint32_t qk_irq_prio(const emu_riscv_cpu_t *cpu, uint32_t irq) {
    if (irq >= RV_QK_MAX_IRQS) return 0xFFu;
    uint32_t shift = 8u - cpu->qk_prio_bits;
    return (uint32_t)(cpu->qk_pfic_iprior[irq] >> shift);
}

static int qk_find_best_irq(const emu_riscv_cpu_t *cpu, uint32_t *out_irq, uint32_t *out_prio) {
    if (cpu->qk_nest_depth > 0u) {
        if (!(cpu->qk_intsyscr & RV_QK_INTSYSCR_INESTEN)) return 0;
        if (cpu->qk_nest_depth >= cpu->qk_max_hpe_depth) return 0;
    }
    uint32_t shift = 8u - cpu->qk_prio_bits;
    uint32_t thresh = (cpu->qk_pfic_ithresdr & 0xFFu) >> shift;
    int has_thresh = (cpu->qk_pfic_ithresdr & 0xFFu) != 0u;
    uint32_t active_prio = cpu->qk_nest_depth > 0u ? cpu->qk_active_prio[cpu->qk_nest_depth - 1u] : 0xFFu;

    int found = 0;
    uint32_t best_irq = 0u, best_prio = 0xFFu;
    for (unsigned w = 0u; w < RV_QK_IRQ_WORDS; ++w) {
        uint32_t elig = cpu->qk_pfic_ipr[w] & cpu->qk_pfic_ienr[w] & ~cpu->qk_pfic_iactr[w] & qk_irq_mask_word(cpu, w);
        while (elig) {
            uint32_t bit = rv_ctz32(elig);
            uint32_t irq = w * 32u + bit;
            uint32_t prio = qk_irq_prio(cpu, irq);
            int ok = 1;
            if (has_thresh && prio >= thresh) ok = 0;
            if (cpu->qk_nest_depth > 0u && prio >= active_prio) ok = 0;
            /* Lower priority number = higher urgency; ties break by lower IRQ number */
            if (ok && (!found || prio < best_prio || (prio == best_prio && irq < best_irq))) {
                found = 1;
                best_irq = irq;
                best_prio = prio;
            }
            elig &= elig - 1u;
        }
    }
    if (found) {
        if (out_irq) *out_irq = best_irq;
        if (out_prio) *out_prio = best_prio;
    }
    return found;
}

static int qk_any_wakeup_irq(const emu_riscv_cpu_t *cpu) {
    for (unsigned w = 0u; w < RV_QK_IRQ_WORDS; ++w) {
        uint32_t mask = qk_irq_mask_word(cpu, w);
        uint32_t pend = cpu->qk_pfic_ipr[w] & mask;
        if (cpu->qk_pfic_sctlr & RV_QK_SCTLR_SEVONPEND) {
            if (pend) return 1;
        } else {
            if (pend & cpu->qk_pfic_ienr[w]) return 1;
        }
    }
    return 0;
}

static void qk_hpe_push(emu_riscv_cpu_t *cpu, uint32_t irq, uint32_t prio) {
    if (cpu->qk_hpe_depth >= cpu->qk_max_hpe_depth) return;
    rv_qk_hpe_frame_t *f = &cpu->qk_hpe_stack[cpu->qk_hpe_depth++];
    unsigned n = rv_has(cpu, EMU_RISCV_FEATURE_E) ? 10u : 16u;
    const uint8_t *map = rv_has(cpu, EMU_RISCV_FEATURE_E) ? qk_hpe_regs_e : qk_hpe_regs_i;
    for (unsigned i = 0u; i < n; ++i) f->gpr[i] = cpu->x[map[i]];
    f->mepc = cpu->mepc;
    f->mstatus = cpu->mstatus;
    f->irq_num = irq;
    f->prio = prio;
}

static void qk_hpe_pop(emu_riscv_cpu_t *cpu) {
    if (cpu->qk_hpe_depth == 0u) return;
    const rv_qk_hpe_frame_t *f = &cpu->qk_hpe_stack[--cpu->qk_hpe_depth];
    unsigned n = rv_has(cpu, EMU_RISCV_FEATURE_E) ? 10u : 16u;
    const uint8_t *map = rv_has(cpu, EMU_RISCV_FEATURE_E) ? qk_hpe_regs_e : qk_hpe_regs_i;
    for (unsigned i = 0u; i < n; ++i) cpu->x[map[i]] = f->gpr[i];
    cpu->x[0] = 0u;
    cpu->mepc = f->mepc;
    cpu->mstatus = f->mstatus;
}

void riscv_qingke_signal_event(emu_riscv_cpu_t *cpu) {
    if (!cpu || !rv_is_qingke(cpu)) return;
    cpu->qk_event_flag = 1u;
    if (cpu->run_state == EMU_SLEEPING) cpu->run_state = EMU_RUNNING;
}

emu_result_t riscv_qingke_pfic_access(emu_riscv_cpu_t *cpu, emu_access_t op, uint32_t offset, unsigned width, uint64_t *value) {
    if (!cpu || !value) return EMU_INVALID;
    /* Byte-accessible IPRIOR registers at 0x400..0x47F (up to 128 IRQs) */
    if (offset >= 0x400u && offset < 0x400u + RV_QK_MAX_IRQS) {
        uint32_t idx = offset - 0x400u;
        if (op == EMU_READ) {
            uint64_t v = 0u;
            for (unsigned i = 0u; i < width && idx + i < RV_QK_MAX_IRQS; ++i) v |= (uint64_t)cpu->qk_pfic_iprior[idx + i] << (8u * i);
            *value = v;
        } else if (op == EMU_WRITE) {
            uint8_t pmask = (uint8_t)(0xFFu << (8u - cpu->qk_prio_bits));
            for (unsigned i = 0u; i < width && idx + i < RV_QK_MAX_IRQS; ++i)
                cpu->qk_pfic_iprior[idx + i] = (uint8_t)(((*value >> (8u * i)) & 0xFFu) & pmask);
        }
        return EMU_OK;
    }

    uint32_t reg = offset & ~3u;
    if (op == EMU_READ) {
        uint32_t v = 0u;
        if (reg < 0x010u)
            v = cpu->qk_pfic_ienr[reg >> 2];
        else if (reg >= 0x020u && reg < 0x030u)
            v = cpu->qk_pfic_ipr[(reg - 0x020u) >> 2];
        else if (reg >= 0x100u && reg < 0x110u)
            v = cpu->qk_pfic_ienr[(reg - 0x100u) >> 2];
        else if (reg >= 0x180u && reg < 0x190u)
            v = cpu->qk_pfic_ienr[(reg - 0x180u) >> 2];
        else if (reg >= 0x200u && reg < 0x210u)
            v = cpu->qk_pfic_ipr[(reg - 0x200u) >> 2];
        else if (reg >= 0x280u && reg < 0x290u)
            v = cpu->qk_pfic_ipr[(reg - 0x280u) >> 2];
        else if (reg >= 0x300u && reg < 0x310u)
            v = cpu->qk_pfic_iactr[(reg - 0x300u) >> 2];
        else
            switch (reg) {
                case 0x040u: v = cpu->qk_pfic_ithresdr; break;
                case 0x048u: v = 0u; break; /* CFGR write-only */
                case 0x04Cu: {              /* GISR: NESTSTA[7:0], GACTSTA[8], GPENDSTA[9] */
                    uint32_t nest_bits = cpu->qk_nest_depth ? ((1u << cpu->qk_nest_depth) - 1u) : 0u;
                    uint32_t gact = cpu->qk_nest_depth ? (1u << 8) : 0u;
                    uint32_t gpend = 0u;
                    for (unsigned w = 0u; w < RV_QK_IRQ_WORDS; ++w)
                        if (cpu->qk_pfic_ipr[w] & cpu->qk_pfic_ienr[w]) gpend = (1u << 9);
                    v = nest_bits | gact | gpend;
                    break;
                }
                case 0x060u: v = cpu->qk_pfic_vtfidr; break;
                case 0x080u: v = cpu->qk_pfic_vtfaddr[0]; break;
                case 0x084u: v = cpu->qk_pfic_vtfaddr[1]; break;
                case 0x088u: v = (cpu->qk_num_vtf > 2u) ? cpu->qk_pfic_vtfaddr[2] : 0u; break;
                case 0x08Cu: v = (cpu->qk_num_vtf > 3u) ? cpu->qk_pfic_vtfaddr[3] : 0u; break;
                case 0xD10u: v = cpu->qk_pfic_sctlr; break;
                default: v = 0u; break;
            }
        uint32_t shift = (offset & 3u) * 8u;
        uint32_t mask = (width == 1u) ? 0xFFu : (width == 2u) ? 0xFFFFu : 0xFFFFFFFFu;
        *value = (v >> shift) & mask;
        return EMU_OK;
    }

    if (op == EMU_WRITE) {
        uint32_t wv = (uint32_t)*value;
        if (reg >= 0x100u && reg < 0x110u) {
            unsigned w = (reg - 0x100u) >> 2;
            cpu->qk_pfic_ienr[w] |= (wv & qk_irq_mask_word(cpu, w));
            return EMU_OK;
        }
        if (reg >= 0x180u && reg < 0x190u) {
            unsigned w = (reg - 0x180u) >> 2;
            cpu->qk_pfic_ienr[w] &= ~wv;
            return EMU_OK;
        }
        if (reg >= 0x200u && reg < 0x210u) {
            unsigned w = (reg - 0x200u) >> 2;
            cpu->qk_pfic_ipr[w] |= (wv & qk_irq_mask_word(cpu, w));
            if (cpu->run_state == EMU_SLEEPING && qk_any_wakeup_irq(cpu)) cpu->run_state = EMU_RUNNING;
            return EMU_OK;
        }
        if (reg >= 0x280u && reg < 0x290u) {
            unsigned w = (reg - 0x280u) >> 2;
            cpu->qk_pfic_ipr[w] &= ~wv;
            return EMU_OK;
        }
        switch (reg) {
            case 0x040u: cpu->qk_pfic_ithresdr = wv & 0xFFu; break;
            case 0x048u: /* CFGR: KEYCODE=0xFA05, bit 7 SYSRESET */
                if ((wv >> 16) == 0xFA05u && (wv & (1u << 7))) cpu->qk_sysreset_req = 1u;
                break;
            case 0x060u: cpu->qk_pfic_vtfidr = wv; break;
            case 0x080u: cpu->qk_pfic_vtfaddr[0] = wv; break;
            case 0x084u: cpu->qk_pfic_vtfaddr[1] = wv; break;
            case 0x088u:
                if (cpu->qk_num_vtf > 2u) cpu->qk_pfic_vtfaddr[2] = wv;
                break;
            case 0x08Cu:
                if (cpu->qk_num_vtf > 3u) cpu->qk_pfic_vtfaddr[3] = wv;
                break;
            case 0xD10u:
                if (wv & RV_QK_SCTLR_SETEVENT) riscv_qingke_signal_event(cpu);
                if (wv & RV_QK_SCTLR_SYSRESET) cpu->qk_sysreset_req = 1u;
                cpu->qk_pfic_sctlr = wv & (RV_QK_SCTLR_SLEEPONEXIT | RV_QK_SCTLR_SLEEPDEEP | RV_QK_SCTLR_WFITOWFE | RV_QK_SCTLR_SEVONPEND);
                break;
            default: break;
        }
        return EMU_OK;
    }
    return EMU_FAULT;
}

/* ── Hazard3 Xh3irq helpers ───────────────────────────────────────────── */

static uint32_t h3_irq_mask_word(const emu_riscv_cpu_t *cpu, unsigned word) {
    uint32_t start = word * 32u;
    if (start >= cpu->num_ext_irqs) return 0u;
    uint32_t rem = cpu->num_ext_irqs - start;
    return rem >= 32u ? 0xFFFFFFFFu : ((1u << rem) - 1u);
}

static int h3_find_best_irq(const emu_riscv_cpu_t *cpu, uint32_t *out_irq, uint32_t *out_prio) {
    uint32_t preempt = (cpu->h3_meicontext >> 16) & 0x1Fu;
    int found = 0;
    uint32_t best_irq = 0, best_prio = 0;
    for (unsigned w = 0; w < 2u; ++w) {
        uint32_t active = (cpu->h3_meip[w] | cpu->h3_meif[w]) & cpu->h3_meie[w] & h3_irq_mask_word(cpu, w);
        while (active) {
            uint32_t bit = rv_ctz32(active);
            uint32_t irq = w * 32u + bit;
            uint32_t prio = cpu->h3_meipr[irq] & 0xFu;
            if (prio >= preempt && (!found || prio > best_prio)) {
                found = 1;
                best_irq = irq;
                best_prio = prio;
            }
            active &= active - 1u;
        }
    }
    if (found) {
        if (out_irq) *out_irq = best_irq;
        if (out_prio) *out_prio = best_prio;
    }
    return found;
}

static void h3_update_meip(emu_riscv_cpu_t *cpu) {
    if (!rv_has(cpu, EMU_RISCV_FEATURE_XH3IRQ)) {
        if (cpu->ext_irq_line)
            cpu->mip |= RV_MIE_MEIE;
        else
            cpu->mip &= ~RV_MIE_MEIE;
        return;
    }
    if (h3_find_best_irq(cpu, NULL, NULL))
        cpu->mip |= RV_MIE_MEIE;
    else
        cpu->mip &= ~RV_MIE_MEIE;
}

/* ── PMP permission check ─────────────────────────────────────────────── */

static int pmp_check(const emu_riscv_cpu_t *cpu, uint32_t addr, unsigned width, emu_access_t op) {
    if (!cpu->num_pmp || !rv_has(cpu, EMU_RISCV_FEATURE_PMP)) return 1;
    uint32_t eff_priv = cpu->priv;
    if (op != EMU_FETCH && (cpu->mstatus & RV_MSTATUS_MPRV)) eff_priv = (cpu->mstatus & RV_MSTATUS_MPP_MASK) >> RV_MSTATUS_MPP_SHIFT;
    uint64_t acc_lo = addr;
    uint64_t acc_hi = (uint64_t)addr + width;
    for (uint32_t i = 0; i < cpu->num_pmp; ++i) {
        uint8_t cfg = cpu->pmpcfg[i];
        uint8_t a = cfg & RV_PMP_A_MASK;
        if (a == RV_PMP_A_OFF) continue;
        uint64_t lo = 0, hi = 0;
        if (a == RV_PMP_A_TOR) {
            lo = i ? ((uint64_t)cpu->pmpaddr[i - 1u] << 2) : 0u;
            hi = (uint64_t)cpu->pmpaddr[i] << 2;
        } else if (a == RV_PMP_A_NA4) {
            lo = (uint64_t)cpu->pmpaddr[i] << 2;
            hi = lo + 4u;
        } else {
            /* NAPOT */
            uint32_t p = cpu->pmpaddr[i];
            uint32_t tz = rv_ctz32(~p);
            uint64_t size = UINT64_C(8) << tz;
            lo = ((uint64_t)(p & ~((1u << tz) - 1u))) << 2;
            hi = lo + size;
        }
        if (acc_lo >= hi || acc_hi <= lo) continue;
        /* Partial overlap is always a fault if enforced */
        int full = (acc_lo >= lo && acc_hi <= hi);
        int enforce =
            (eff_priv == RV_PRIV_U) || (cfg & RV_PMP_L) || (rv_has(cpu, EMU_RISCV_FEATURE_XH3PMPM) && (cpu->h3_pmpcfgm0 & (1u << i)));
        if (!enforce) return 1;
        if (!full) return 0;
        if (op == EMU_FETCH) return (cfg & RV_PMP_X) != 0u;
        if (op == EMU_READ) return (cfg & RV_PMP_R) != 0u;
        return (cfg & RV_PMP_W) != 0u;
    }
    return eff_priv == RV_PRIV_M;
}

/* ── Bus access wrappers ──────────────────────────────────────────────── */

static emu_result_t rv_mem_fetch(const emu_riscv_cpu_t *cpu, uint32_t addr, unsigned width, uint32_t *out) {
    if (!pmp_check(cpu, addr, width, EMU_FETCH)) return EMU_FAULT;
    uint64_t v = 0;
    emu_result_t r = cpu->bus->access(cpu->bus->context, cpu->core, EMU_FETCH, addr, width, &v);
    if (r != EMU_OK) return r;
    *out = (uint32_t)v;
    return EMU_OK;
}

static emu_result_t rv_mem_read(const emu_riscv_cpu_t *cpu, uint32_t addr, unsigned width, uint32_t *out) {
    if (!pmp_check(cpu, addr, width, EMU_READ)) return EMU_FAULT;
    uint64_t v = 0;
    emu_result_t r = cpu->bus->access(cpu->bus->context, cpu->core, EMU_READ, addr, width, &v);
    if (r != EMU_OK) return r;
    *out = (uint32_t)v;
    return EMU_OK;
}

static emu_result_t rv_mem_write(const emu_riscv_cpu_t *cpu, uint32_t addr, unsigned width, uint32_t val) {
    if (!pmp_check(cpu, addr, width, EMU_WRITE)) return EMU_FAULT;
    uint64_t v = val;
    return cpu->bus->access(cpu->bus->context, cpu->core, EMU_WRITE, addr, width, &v);
}

/* ── Trap & Interrupt entry ───────────────────────────────────────────── */

static uint32_t qk_resolve_vector(const emu_riscv_cpu_t *cpu, uint32_t vec_index, int is_irq, int *used_vtf) {
    if (used_vtf) *used_vtf = 0;
    if (is_irq) {
        for (uint32_t k = 0u; k < cpu->qk_num_vtf; ++k) {
            uint32_t addr = cpu->qk_pfic_vtfaddr[k];
            uint32_t id = (cpu->qk_pfic_vtfidr >> (8u * k)) & 0xFFu;
            if ((addr & 1u) && id == vec_index) {
                if (used_vtf) *used_vtf = 1;
                return addr & ~1u;
            }
        }
    }
    uint32_t base = cpu->mtvec & ~3u;
    uint32_t mode = cpu->mtvec & 3u;
    uint32_t entry_addr = ((mode & 1u) && (is_irq || mode == 3u)) ? (base + 4u * vec_index) : base;
    if (mode & 2u) {
        /* MODE1 = 1: vector table holds 32-bit absolute handler addresses */
        uint32_t target = 0u;
        if (rv_mem_read(cpu, entry_addr, 4u, &target) == EMU_OK) return target & ~1u;
    }
    return entry_addr;
}

static void rv_take_trap(emu_riscv_cpu_t *cpu, uint32_t cause, uint32_t tval, int is_irq, uint32_t trap_pc, emu_execution_event_t *event) {
    int qk = rv_is_qingke(cpu);
    int used_vtf = 0;

    if (qk && is_irq) {
        uint32_t prio = qk_irq_prio(cpu, cause);
        cpu->mepc = trap_pc & ~1u;
        cpu->mcause = RV_MCAUSE_IRQ_BIT | cause;
        cpu->mtval = 0u;
        uint32_t mie = (cpu->mstatus & RV_MSTATUS_MIE) ? 1u : 0u;
        cpu->mstatus = (cpu->mstatus & ~(RV_MSTATUS_MIE | RV_MSTATUS_MPIE | RV_MSTATUS_MPP_MASK)) | (mie ? RV_MSTATUS_MPIE : 0u) |
                       ((cpu->priv & 3u) << RV_MSTATUS_MPP_SHIFT);
        /* Hardware Prologue/Epilogue (HPE) when INTSYSCR.HWSTKEN is enabled */
        int use_hpe = (cpu->qk_intsyscr & RV_QK_INTSYSCR_HWSTKEN) && (cpu->qk_hpe_depth < cpu->qk_max_hpe_depth);
        if (use_hpe) qk_hpe_push(cpu, cause, prio);
        /* Track active IRQ and nesting level; enable MIE inside ISR if INESTEN is set */
        if (cpu->qk_nest_depth < RV_QK_MAX_HPE_DEPTH) {
            cpu->qk_active_irq[cpu->qk_nest_depth] = cause;
            cpu->qk_active_prio[cpu->qk_nest_depth] = prio;
            cpu->qk_active_hpe[cpu->qk_nest_depth] = use_hpe ? 1u : 0u;
            cpu->qk_nest_depth++;
        }
        if (cause < RV_QK_MAX_IRQS) {
            cpu->qk_pfic_iactr[cause >> 5] |= (1u << (cause & 31u));
            cpu->qk_pfic_ipr[cause >> 5] &= ~(1u << (cause & 31u));
        }
        if (cpu->qk_intsyscr & RV_QK_INTSYSCR_INESTEN) cpu->mstatus |= RV_MSTATUS_MIE;
        cpu->priv = RV_PRIV_M;
        cpu->lr_valid = 0u;
        cpu->last_load_rd = 0u;
        cpu->run_state = EMU_RUNNING;

        uint32_t next_pc = qk_resolve_vector(cpu, cause, 1, &used_vtf);
        cpu->pc = next_pc;
        uint32_t cyc = (use_hpe ? 4u : 5u) - (used_vtf ? 1u : 0u) + qk_fetch_extra(cpu, next_pc);
        if (!(cpu->mcountinhibit & 1u)) cpu->mcycle += cyc;

        event->address = trap_pc;
        event->next_address = next_pc;
        event->length = 0u;
        event->cycles = cyc;
        event->outcome = EMU_INTERRUPT;
        event->fault = 0u;
        event->exception = cause;
        event->insn_class = EMU_INSN_SYSTEM;
        event->mem_ops = used_vtf ? 0u : ((cpu->mtvec & 2u) ? 1u : 0u);
        event->flags = EMU_INSN_FLAG_PRIVILEGED;
        return;
    }

    cpu->mepc = trap_pc & (rv_has(cpu, EMU_RISCV_FEATURE_C) ? ~1u : ~3u);
    cpu->mcause = is_irq ? (RV_MCAUSE_IRQ_BIT | cause) : cause;
    cpu->mtval = is_irq ? 0u : tval;
    uint32_t mie = (cpu->mstatus & RV_MSTATUS_MIE) ? 1u : 0u;
    cpu->mstatus = (cpu->mstatus & ~(RV_MSTATUS_MIE | RV_MSTATUS_MPIE | RV_MSTATUS_MPP_MASK)) | (mie ? RV_MSTATUS_MPIE : 0u) |
                   ((cpu->priv & 3u) << RV_MSTATUS_MPP_SHIFT);
    cpu->priv = RV_PRIV_M;
    cpu->lr_valid = 0u;
    cpu->last_load_rd = 0u;
    cpu->run_state = EMU_RUNNING;

    uint32_t next_pc = 0u;
    if (qk) {
        /* QingKe synchronous exceptions route to vector entry 3 (HardFault_Handler) in address-table mode 3 */
        uint32_t exc_vec = ((cpu->mtvec & 3u) == 3u) ? 3u : 0u;
        next_pc = qk_resolve_vector(cpu, exc_vec, 0, NULL);
    } else {
        uint32_t base = cpu->mtvec & ~3u;
        uint32_t mode = cpu->mtvec & 3u;
        next_pc = (is_irq && mode == 1u) ? (base + 4u * cause) : base;
    }
    cpu->pc = next_pc;

    uint32_t cyc = rv_is_hazard3(cpu) ? 3u : (rv_is_esp32c3(cpu) ? 4u : (qk ? (4u + qk_fetch_extra(cpu, next_pc)) : 1u));
    if (!(cpu->mcountinhibit & 1u)) cpu->mcycle += cyc;

    event->address = trap_pc;
    event->next_address = next_pc;
    event->length = 0u;
    event->cycles = cyc;
    event->outcome = is_irq ? EMU_INTERRUPT : EMU_EXCEPTION;
    event->fault = is_irq ? 0u : cause;
    event->exception = cause;
    event->insn_class = EMU_INSN_SYSTEM;
    event->mem_ops = 0u;
    event->flags = EMU_INSN_FLAG_PRIVILEGED;
}

static int rv_pending_irq(const emu_riscv_cpu_t *cpu, uint32_t *out_cause) {
    if (rv_is_esp32c3(cpu)) {
        if (!(cpu->mstatus & RV_MSTATUS_MIE)) return 0;
        return esp_find_best_irq(cpu, out_cause);
    }
    if (rv_is_qingke(cpu)) {
        /* NMI (IRQ 2) is non-maskable when enabled/pending; all other PFIC IRQs gated by mstatus.MIE */
        if (cpu->priv == RV_PRIV_M && !(cpu->mstatus & RV_MSTATUS_MIE)) {
            if ((cpu->qk_pfic_ipr[0] & (1u << 2)) && (cpu->qk_pfic_ienr[0] & (1u << 2)) && !(cpu->qk_pfic_iactr[0] & (1u << 2))) {
                *out_cause = 2u;
                return 1;
            }
            return 0;
        }
        uint32_t best_irq = 0u, best_prio = 0u;
        if (qk_find_best_irq(cpu, &best_irq, &best_prio)) {
            *out_cause = best_irq;
            return 1;
        }
        return 0;
    }
    uint32_t pending = cpu->mip & cpu->mie;
    if (!pending) return 0;
    /* Interrupts are always globally enabled when in U-mode; in M-mode gated by mstatus.MIE */
    if (cpu->priv == RV_PRIV_M && !(cpu->mstatus & RV_MSTATUS_MIE)) return 0;
    if (pending & RV_MIE_MEIE) {
        *out_cause = RV_IRQ_MEI;
        return 1;
    }
    if (pending & RV_MIE_MSIE) {
        *out_cause = RV_IRQ_MSI;
        return 1;
    }
    if (pending & RV_MIE_MTIE) {
        *out_cause = RV_IRQ_MTI;
        return 1;
    }
    return 0;
}

/* ── CSR read/write ───────────────────────────────────────────────────── */

static int rv_csr_read_write(emu_riscv_cpu_t *cpu, uint32_t csr, uint32_t funct3, uint32_t rs1_val, uint32_t rs1_idx, uint32_t *out_val) {
    uint32_t min_priv = (csr >> 8) & 3u;
    int read_only = ((csr >> 10) & 3u) == 3u;
    int is_write = (funct3 == 1u || funct3 == 5u) || (rs1_idx != 0u);
    if (cpu->priv < min_priv) return 0;
    if (read_only && is_write) return 0;

    /* Hazard3 windowed array CSRs (meiea/meipa/meifa/meipra) have special index-in-rs1 semantics */
    if (rv_has(cpu, EMU_RISCV_FEATURE_XH3IRQ)) {
        if (csr == RV_CSR_H3_MEIEA || csr == RV_CSR_H3_MEIPA || csr == RV_CSR_H3_MEIFA) {
            uint32_t idx = rs1_val & 0x1Fu;
            uint32_t data = (rs1_val >> 16) & 0xFFFFu;
            uint32_t *arr = csr == RV_CSR_H3_MEIEA ? cpu->h3_meie : csr == RV_CSR_H3_MEIPA ? cpu->h3_meip : cpu->h3_meif;
            uint32_t cur = 0u;
            if (idx < 4u) {
                unsigned w = idx >> 1, sh = (idx & 1u) * 16u;
                cur = (arr[w] >> sh) & 0xFFFFu;
                if (is_write && csr != RV_CSR_H3_MEIPA) {
                    uint32_t next = cur;
                    if (funct3 == 1u || funct3 == 5u)
                        next = data;
                    else if (funct3 == 2u || funct3 == 6u)
                        next = cur | data;
                    else
                        next = cur & ~data;
                    uint32_t wmask = h3_irq_mask_word(cpu, w);
                    arr[w] = ((arr[w] & ~(0xFFFFu << sh)) | ((next & 0xFFFFu) << sh)) & wmask;
                    h3_update_meip(cpu);
                }
            }
            *out_val = cur << 16;
            return 1;
        }
        if (csr == RV_CSR_H3_MEIPRA) {
            uint32_t idx = rs1_val & 0x0Fu;
            uint32_t data = (rs1_val >> 16) & 0xFFFFu;
            uint32_t cur = 0u;
            uint32_t base = idx * 4u;
            if (base < cpu->num_ext_irqs) {
                for (unsigned k = 0; k < 4u && base + k < cpu->num_ext_irqs; ++k)
                    cur |= (uint32_t)(cpu->h3_meipr[base + k] & 0xFu) << (4u * k);
                if (is_write) {
                    uint32_t next = cur;
                    if (funct3 == 1u || funct3 == 5u)
                        next = data;
                    else if (funct3 == 2u || funct3 == 6u)
                        next = cur | data;
                    else
                        next = cur & ~data;
                    for (unsigned k = 0; k < 4u && base + k < cpu->num_ext_irqs; ++k)
                        cpu->h3_meipr[base + k] = (uint8_t)((next >> (4u * k)) & 0xFu);
                    h3_update_meip(cpu);
                }
            }
            *out_val = cur << 16;
            return 1;
        }
        if (csr == RV_CSR_H3_MEINEXT) {
            uint32_t best_irq = 0, best_prio = 0;
            int found = h3_find_best_irq(cpu, &best_irq, &best_prio);
            uint32_t cur = found ? (best_irq << 2) : 0x80000000u;
            *out_val = cur;
            if (is_write) {
                uint32_t new_v = 0u;
                if (funct3 == 1u || funct3 == 5u)
                    new_v = rs1_val;
                else if (funct3 == 2u || funct3 == 6u)
                    new_v = cur | rs1_val;
                else
                    new_v = cur & ~rs1_val;
                if (new_v & 1u) {
                    /* Update meicontext: shift preempt -> ppreempt, set new preempt/irq/noirq */
                    uint32_t old_ctx = cpu->h3_meicontext;
                    uint32_t old_preempt = (old_ctx >> 16) & 0x1Fu;
                    uint32_t new_preempt = found ? (best_prio + 1u) : 16u;
                    uint32_t next_ctx = (old_ctx & 0x0000000Fu) | ((old_preempt & 0x1Fu) << 24) | ((new_preempt & 0x1Fu) << 16) |
                                        (found ? ((best_irq & 0x1FFu) << 4) : (1u << 15));
                    if (old_ctx & 2u) {
                        /* clearts: save and clear MTIE/MSIE */
                        uint32_t mtie = (cpu->mie & RV_MIE_MTIE) ? 1u : 0u;
                        uint32_t msie = (cpu->mie & RV_MIE_MSIE) ? 1u : 0u;
                        next_ctx = (next_ctx & ~0xCu) | (mtie << 2) | (msie << 3);
                        cpu->mie &= ~(RV_MIE_MTIE | RV_MIE_MSIE);
                    }
                    cpu->h3_meicontext = next_ctx;
                    if (found) cpu->h3_meif[best_irq >> 5] &= ~(1u << (best_irq & 31u));
                    h3_update_meip(cpu);
                }
            }
            return 1;
        }
    }

    /* Read current value */
    uint32_t cur = 0u;
    switch (csr) {
        case RV_CSR_FFLAGS:
            if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK)) return 0;
            cur = cpu->fcsr & 0x1Fu;
            break;
        case RV_CSR_FRM:
            if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK)) return 0;
            cur = (cpu->fcsr >> 5) & 0x7u;
            break;
        case RV_CSR_FCSR:
            if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK)) return 0;
            cur = cpu->fcsr & 0xFFu;
            break;
        case RV_CSR_MSTATUS: {
            uint32_t sd = ((cpu->mstatus & RV_MSTATUS_FS_MASK) == RV_MSTATUS_FS_MASK) ? RV_MSTATUS_SD : 0u;
            cur = (cpu->mstatus & ~RV_MSTATUS_SD) | sd;
            break;
        }
        case RV_CSR_MSTATUSH: cur = 0u; break;
        case RV_CSR_MISA: cur = cpu->misa; break;
        case RV_CSR_MIE: cur = cpu->mie; break;
        case RV_CSR_MTVEC: cur = cpu->mtvec; break;
        case RV_CSR_MCOUNTEREN: cur = cpu->mcounteren; break;
        case RV_CSR_MENVCFG: cur = cpu->menvcfg; break;
        case RV_CSR_MENVCFGH: cur = 0u; break;
        case RV_CSR_MCOUNTINHIBIT: cur = cpu->mcountinhibit; break;
        case RV_CSR_MSCRATCH: cur = cpu->mscratch; break;
        case RV_CSR_MEPC: cur = cpu->mepc; break;
        case RV_CSR_MCAUSE: cur = cpu->mcause; break;
        case RV_CSR_MTVAL: cur = cpu->mtval; break;
        case RV_CSR_MIP: cur = cpu->mip; break;
        case RV_CSR_MCYCLE: cur = (uint32_t)cpu->mcycle; break;
        case RV_CSR_MCYCLEH: cur = (uint32_t)(cpu->mcycle >> 32); break;
        case RV_CSR_MINSTRET: cur = (uint32_t)cpu->minstret; break;
        case RV_CSR_MINSTRETH: cur = (uint32_t)(cpu->minstret >> 32); break;
        case RV_CSR_CYCLE:
            if (cpu->priv == RV_PRIV_U && !(cpu->mcounteren & 1u)) return 0;
            cur = (uint32_t)cpu->mcycle;
            break;
        case RV_CSR_CYCLEH:
            if (cpu->priv == RV_PRIV_U && !(cpu->mcounteren & 1u)) return 0;
            cur = (uint32_t)(cpu->mcycle >> 32);
            break;
        case RV_CSR_TIME:
            if (cpu->priv == RV_PRIV_U && !(cpu->mcounteren & 2u)) return 0;
            cur = (uint32_t)cpu->mcycle;
            break;
        case RV_CSR_TIMEH:
            if (cpu->priv == RV_PRIV_U && !(cpu->mcounteren & 2u)) return 0;
            cur = (uint32_t)(cpu->mcycle >> 32);
            break;
        case RV_CSR_INSTRET:
            if (cpu->priv == RV_PRIV_U && !(cpu->mcounteren & 4u)) return 0;
            cur = (uint32_t)cpu->minstret;
            break;
        case RV_CSR_INSTRETH:
            if (cpu->priv == RV_PRIV_U && !(cpu->mcounteren & 4u)) return 0;
            cur = (uint32_t)(cpu->minstret >> 32);
            break;
        case RV_CSR_MVENDORID: cur = cpu->mvendorid; break;
        case RV_CSR_MARCHID: cur = cpu->marchid; break;
        case RV_CSR_MIMPID: cur = cpu->mimpid; break;
        case RV_CSR_MHARTID: cur = cpu->core; break;
        case RV_CSR_MCONFIGPTR: cur = 0u; break;
        case RV_CSR_TSELECT: cur = cpu->tselect; break;
        case RV_CSR_TDATA1: cur = cpu->tdata1; break;
        case RV_CSR_TDATA2: cur = cpu->tdata2; break;
        case RV_CSR_TINFO: cur = 0x00000004u; break;
        case RV_CSR_DCSR: cur = cpu->dcsr; break;
        case RV_CSR_DPC: cur = cpu->dpc; break;
        case RV_CSR_DSCRATCH0: cur = cpu->dscratch0; break;
        case RV_CSR_DSCRATCH1: cur = cpu->dscratch1; break;
        case RV_CSR_QK_GINTENR:
            if (!rv_is_qingke(cpu)) return 0;
            cur = cpu->mstatus & (RV_MSTATUS_MIE | RV_MSTATUS_MPIE);
            break;
        case 0x804u: /* QingKe INTSYSCR or ESP32-C3 MCPU_GPIO_IN */
            if (rv_is_qingke(cpu))
                cur = cpu->qk_intsyscr;
            else if (rv_is_esp32c3(cpu))
                cur = cpu->esp_gpio_in;
            else
                return 0;
            break;
        case RV_CSR_QK_CORECFGR:
            if (!rv_is_qingke(cpu)) return 0;
            cur = cpu->qk_corecfgr;
            break;
        case RV_CSR_ESP_MPCER:
            if (!rv_is_esp32c3(cpu)) return 0;
            cur = cpu->esp_mpcer;
            break;
        case RV_CSR_ESP_MPCMR:
            if (!rv_is_esp32c3(cpu)) return 0;
            cur = cpu->esp_mpcmr;
            break;
        case RV_CSR_ESP_MPCCR:
            if (!rv_is_esp32c3(cpu)) return 0;
            cur = cpu->esp_mpccr;
            break;
        case RV_CSR_ESP_MCPU_GPIO_OEN:
            if (!rv_is_esp32c3(cpu)) return 0;
            cur = cpu->esp_gpio_oen;
            break;
        case RV_CSR_ESP_MCPU_GPIO_OUT:
            if (!rv_is_esp32c3(cpu)) return 0;
            cur = cpu->esp_gpio_out;
            break;
        case RV_CSR_QK_CGCR:
            if (!rv_is_qingke(cpu)) return 0;
            cur = cpu->qk_cgcr;
            break;
        case RV_CSR_H3_PMPCFGM0:
            if (!rv_has(cpu, EMU_RISCV_FEATURE_XH3PMPM)) return 0;
            cur = cpu->h3_pmpcfgm0;
            break;
        case RV_CSR_H3_MEICONTEXT:
            if (!rv_has(cpu, EMU_RISCV_FEATURE_XH3IRQ)) return 0;
            cur = cpu->h3_meicontext;
            break;
        case RV_CSR_H3_MSLEEP:
            if (!rv_has(cpu, EMU_RISCV_FEATURE_XH3IRQ) && !rv_has(cpu, EMU_RISCV_FEATURE_XH3POWER)) return 0;
            cur = cpu->h3_msleep;
            break;
        case RV_CSR_H3_DMDATA0:
            if (!rv_is_hazard3(cpu)) return 0;
            cur = cpu->h3_dmdata0;
            break;
        default:
            if (csr >= RV_CSR_PMPCFG0 && csr <= RV_CSR_PMPCFG3) {
                if (!rv_has(cpu, EMU_RISCV_FEATURE_PMP)) return 0;
                uint32_t base = (csr - RV_CSR_PMPCFG0) * 4u;
                cur = 0u;
                for (unsigned k = 0; k < 4u && base + k < cpu->num_pmp; ++k) cur |= (uint32_t)cpu->pmpcfg[base + k] << (8u * k);
                break;
            }
            if (csr >= RV_CSR_PMPADDR0 && csr <= RV_CSR_PMPADDR15) {
                if (!rv_has(cpu, EMU_RISCV_FEATURE_PMP)) return 0;
                uint32_t idx = csr - RV_CSR_PMPADDR0;
                cur = idx < cpu->num_pmp ? cpu->pmpaddr[idx] : 0u;
                break;
            }
            return 0;
    }

    *out_val = cur;
    if (!is_write) return 1;

    uint32_t next = cur;
    if (funct3 == 1u || funct3 == 5u)
        next = rs1_val;
    else if (funct3 == 2u || funct3 == 6u)
        next = cur | rs1_val;
    else
        next = cur & ~rs1_val;

    switch (csr) {
        case RV_CSR_FFLAGS:
            cpu->fcsr = (cpu->fcsr & ~0x1Fu) | (next & 0x1Fu);
            cpu->mstatus |= RV_MSTATUS_FS_MASK;
            break;
        case RV_CSR_FRM:
            cpu->fcsr = (cpu->fcsr & ~0xE0u) | ((next & 0x7u) << 5);
            cpu->mstatus |= RV_MSTATUS_FS_MASK;
            break;
        case RV_CSR_FCSR:
            cpu->fcsr = next & 0xFFu;
            cpu->mstatus |= RV_MSTATUS_FS_MASK;
            break;
        case RV_CSR_MSTATUS: {
            uint32_t mask = RV_MSTATUS_MIE | RV_MSTATUS_MPIE;
            if (rv_has(cpu, EMU_RISCV_FEATURE_U)) mask |= RV_MSTATUS_MPRV | RV_MSTATUS_TW;
            if (rv_has(cpu, EMU_RISCV_FEATURE_F)) mask |= RV_MSTATUS_FS_MASK;
            uint32_t mpp = (next & RV_MSTATUS_MPP_MASK) >> RV_MSTATUS_MPP_SHIFT;
            if (mpp != RV_PRIV_M && !(rv_has(cpu, EMU_RISCV_FEATURE_U) && mpp == RV_PRIV_U)) mpp = RV_PRIV_M;
            cpu->mstatus = (next & mask) | (mpp << RV_MSTATUS_MPP_SHIFT);
            break;
        }
        case RV_CSR_MSTATUSH:
        case RV_CSR_MISA:
        case RV_CSR_MENVCFGH: break;
        case RV_CSR_MIE: cpu->mie = next & (RV_MIE_MSIE | RV_MIE_MTIE | RV_MIE_MEIE); break;
        case RV_CSR_MTVEC:
            if (rv_is_qingke(cpu))
                cpu->mtvec = next;
            else
                cpu->mtvec = (next & ~3u) | ((next & 3u) == 1u ? 1u : 0u);
            break;
        case RV_CSR_MCOUNTEREN: cpu->mcounteren = next & 0x7u; break;
        case RV_CSR_MENVCFG: cpu->menvcfg = next; break;
        case RV_CSR_MCOUNTINHIBIT: cpu->mcountinhibit = next & 0x5u; break;
        case RV_CSR_MSCRATCH: cpu->mscratch = next; break;
        case RV_CSR_MEPC: cpu->mepc = next & (rv_has(cpu, EMU_RISCV_FEATURE_C) ? ~1u : ~3u); break;
        case RV_CSR_MCAUSE: cpu->mcause = next; break;
        case RV_CSR_MTVAL: cpu->mtval = next; break;
        case RV_CSR_MIP: /* MSIP/MTIP/MEIP are driven by external interrupt lines in machine mode */ break;
        case RV_CSR_MCYCLE: cpu->mcycle = (cpu->mcycle & UINT64_C(0xFFFFFFFF00000000)) | next; break;
        case RV_CSR_MCYCLEH: cpu->mcycle = (cpu->mcycle & UINT64_C(0x00000000FFFFFFFF)) | ((uint64_t)next << 32); break;
        case RV_CSR_MINSTRET: cpu->minstret = (cpu->minstret & UINT64_C(0xFFFFFFFF00000000)) | next; break;
        case RV_CSR_MINSTRETH: cpu->minstret = (cpu->minstret & UINT64_C(0x00000000FFFFFFFF)) | ((uint64_t)next << 32); break;
        case RV_CSR_TSELECT: cpu->tselect = next; break;
        case RV_CSR_TDATA1: cpu->tdata1 = next; break;
        case RV_CSR_TDATA2: cpu->tdata2 = next; break;
        case RV_CSR_DCSR: cpu->dcsr = next; break;
        case RV_CSR_DPC: cpu->dpc = next; break;
        case RV_CSR_DSCRATCH0: cpu->dscratch0 = next; break;
        case RV_CSR_DSCRATCH1: cpu->dscratch1 = next; break;
        case RV_CSR_QK_GINTENR:
            cpu->mstatus = (cpu->mstatus & ~(RV_MSTATUS_MIE | RV_MSTATUS_MPIE)) | (next & (RV_MSTATUS_MIE | RV_MSTATUS_MPIE));
            break;
        case 0x804u: /* QingKe INTSYSCR or ESP32-C3 MCPU_GPIO_IN (RO) */
            if (rv_is_qingke(cpu)) cpu->qk_intsyscr = next & 0x3Fu;
            break;
        case RV_CSR_QK_CORECFGR: cpu->qk_corecfgr = next; break;
        case RV_CSR_QK_CGCR: cpu->qk_cgcr = next; break;
        case RV_CSR_ESP_MPCER: cpu->esp_mpcer = next; break;
        case RV_CSR_ESP_MPCMR: cpu->esp_mpcmr = next & 3u; break;
        case RV_CSR_ESP_MPCCR: cpu->esp_mpccr = next; break;
        case RV_CSR_ESP_MCPU_GPIO_OEN: cpu->esp_gpio_oen = next & 0xFFu; break;
        case RV_CSR_ESP_MCPU_GPIO_OUT: cpu->esp_gpio_out = next & 0xFFu; break;
        case RV_CSR_H3_PMPCFGM0: cpu->h3_pmpcfgm0 = next & ((1u << cpu->num_pmp) - 1u); break;
        case RV_CSR_H3_MEICONTEXT:
            cpu->h3_meicontext = next & 0x1F1F9FFFu;
            h3_update_meip(cpu);
            break;
        case RV_CSR_H3_MSLEEP: cpu->h3_msleep = next & 0x7u; break;
        case RV_CSR_H3_DMDATA0: cpu->h3_dmdata0 = next; break;
        default:
            if (csr >= RV_CSR_PMPCFG0 && csr <= RV_CSR_PMPCFG3) {
                uint32_t base = (csr - RV_CSR_PMPCFG0) * 4u;
                for (unsigned k = 0; k < 4u && base + k < cpu->num_pmp; ++k) {
                    if (cpu->pmpcfg[base + k] & RV_PMP_L) continue;
                    uint8_t byte = (uint8_t)((next >> (8u * k)) & 0x9Fu);
                    if ((byte & (RV_PMP_R | RV_PMP_W)) == RV_PMP_W) byte &= ~RV_PMP_W;
                    cpu->pmpcfg[base + k] = byte;
                }
            } else if (csr >= RV_CSR_PMPADDR0 && csr <= RV_CSR_PMPADDR15) {
                uint32_t idx = csr - RV_CSR_PMPADDR0;
                if (idx < cpu->num_pmp && !(cpu->pmpcfg[idx] & RV_PMP_L)) {
                    int next_tor_locked = (idx + 1u < cpu->num_pmp) && (cpu->pmpcfg[idx + 1u] & RV_PMP_L) &&
                                          ((cpu->pmpcfg[idx + 1u] & RV_PMP_A_MASK) == RV_PMP_A_TOR);
                    if (!next_tor_locked) cpu->pmpaddr[idx] = next;
                }
            }
            break;
    }
    return 1;
}

/* ── RV32F SoftFloat helpers ──────────────────────────────────────────── */

static inline int rv_f32_is_nan(uint32_t v) { return ((v & 0x7F800000u) == 0x7F800000u) && ((v & 0x007FFFFFu) != 0u); }
static inline int rv_f32_is_snan(uint32_t v) { return rv_f32_is_nan(v) && !(v & 0x00400000u); }
static inline uint32_t rv_f32_canon(uint32_t v) { return rv_f32_is_nan(v) ? 0x7FC00000u : v; }

static int rv_fp_setup_rm(const emu_riscv_cpu_t *cpu, uint32_t rm) {
    if (rm == 7u) rm = (cpu->fcsr >> 5) & 7u;
    if (rm > 4u) return -1;
    softfloat_roundingMode = (uint_fast8_t)rm;
    softfloat_exceptionFlags = 0u;
    softfloat_detectTininess = softfloat_tininess_afterRounding;
    return (int)rm;
}

static uint32_t rv_f32_classify(uint32_t v) {
    uint32_t sign = v >> 31, exp = (v >> 23) & 0xFFu, frac = v & 0x7FFFFFu;
    if (exp == 0xFFu) {
        if (!frac) return sign ? (1u << 0) : (1u << 7);
        return (frac & 0x400000u) ? (1u << 9) : (1u << 8);
    }
    if (!exp) {
        if (!frac) return sign ? (1u << 3) : (1u << 4);
        return sign ? (1u << 2) : (1u << 5);
    }
    return sign ? (1u << 1) : (1u << 6);
}

static int rv_f32_lt(uint32_t a, uint32_t b, int quiet, uint8_t *flags) {
    if (rv_f32_is_nan(a) || rv_f32_is_nan(b)) {
        if (!quiet || rv_f32_is_snan(a) || rv_f32_is_snan(b)) *flags |= softfloat_flag_invalid;
        return 0;
    }
    if (((a | b) & 0x7FFFFFFFu) == 0u) return 0; /* +0 == -0 */
    int32_t sa = (a & 0x80000000u) ? -(int32_t)(a & 0x7FFFFFFFu) : (int32_t)a;
    int32_t sb = (b & 0x80000000u) ? -(int32_t)(b & 0x7FFFFFFFu) : (int32_t)b;
    return sa < sb;
}

static int rv_f32_eq(uint32_t a, uint32_t b, uint8_t *flags) {
    if (rv_f32_is_nan(a) || rv_f32_is_nan(b)) {
        if (rv_f32_is_snan(a) || rv_f32_is_snan(b)) *flags |= softfloat_flag_invalid;
        return 0;
    }
    if (((a | b) & 0x7FFFFFFFu) == 0u) return 1;
    return a == b;
}

/* ── Zcmp register list helper ────────────────────────────────────────── */

static const uint8_t zcmp_sreg_map[8] = {8u, 9u, 18u, 19u, 20u, 21u, 22u, 23u};

static unsigned zcmp_decode_rlist(uint32_t rlist, uint32_t spimm, uint8_t regs[13], uint32_t *stack_adj) {
    if (rlist < 4u || rlist > 15u) return 0u;
    unsigned count = 0u;
    regs[count++] = 1u; /* ra */
    static const uint8_t saved[12] = {8u, 9u, 18u, 19u, 20u, 21u, 22u, 23u, 24u, 25u, 26u, 27u};
    unsigned n_saved = (rlist == 15u) ? 12u : (rlist - 4u);
    for (unsigned i = 0; i < n_saved; ++i) regs[count++] = saved[i];
    uint32_t base = rlist <= 7u ? 16u : rlist <= 11u ? 32u : rlist <= 14u ? 48u : 64u;
    *stack_adj = base + (spimm & 3u) * 16u;
    return count;
}

/* ── Hazard3 divider cycle estimate ───────────────────────────────────── */

static uint32_t rv_div_cycles(const emu_riscv_cpu_t *cpu, uint32_t dividend, uint32_t divisor, int is_signed) {
    (void)dividend;
    (void)is_signed;
    if (rv_is_qingke_v4c(cpu)) return divisor == 0u ? 2u : 10u;
    if (!rv_is_hazard3(cpu)) return 1u;
    if (divisor == 0u) return 2u;
    /* Hazard3 radix-4 (2 bits/cycle) iterative divider: silicon-calibrated constant 19 cycles on RP2350A */
    return 19u;
}

/* ── Authoritative static instruction metadata decoder ────────────────── */

static int rv_classify_16(uint32_t pc, uint32_t hw, uint32_t features, int hazard3, emu_insn_meta_t *out) {
    uint32_t q = hw & 3u;
    uint32_t funct3 = (hw >> 13) & 7u;
    uint32_t num_gprs = (features & EMU_RISCV_FEATURE_E) ? 16u : 32u;

    out->address = pc;
    out->target = 0u;
    out->length = 2u;
    out->next_address = pc + 2u;
    out->kind = EMU_INSN_CLASS_COUNT; /* Fail-closed: unknown until matched */
    out->flags = 0u;
    out->mem_ops = 0u;
    out->base_cycles = 0u;

    if (hw == 0u || !(features & EMU_RISCV_FEATURE_C)) return 0;

    if (q == 0u) {
        if (funct3 == 0u) { /* C.ADDI4SPN */
            uint32_t nzuimm = (((hw >> 6) & 1u) << 2) | (((hw >> 5) & 1u) << 3) | (((hw >> 11) & 3u) << 4) | (((hw >> 7) & 0xFu) << 6);
            if (!nzuimm) return 0;
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 1u && (features & EMU_RISCV_FEATURE_XW)) { /* XW: C.LBU */
            out->kind = EMU_INSN_LOAD;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 2u || (funct3 == 3u && (features & EMU_RISCV_FEATURE_F))) { /* C.LW / C.FLW */
            out->kind = EMU_INSN_LOAD;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 5u && (features & EMU_RISCV_FEATURE_XW)) { /* XW: C.SB */
            out->kind = EMU_INSN_STORE;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 6u || (funct3 == 7u && (features & EMU_RISCV_FEATURE_F))) { /* C.SW / C.FSW */
            out->kind = EMU_INSN_STORE;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 4u && (features & EMU_RISCV_FEATURE_XW)) {
            if (((hw >> 11) & 3u) != 0u) return 0;
            uint32_t sub = (hw >> 5) & 3u;
            out->kind = (sub < 2u) ? EMU_INSN_LOAD : EMU_INSN_STORE;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 4u && (features & EMU_RISCV_FEATURE_ZCB)) { /* Zcb C.LBU/C.LHU/C.LH/C.SB/C.SH */
            uint32_t sub = (hw >> 10) & 7u;
            if (sub <= 1u) {
                out->kind = EMU_INSN_LOAD;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            }
            if (sub == 2u || (sub == 3u && !(hw & (1u << 6)))) {
                out->kind = EMU_INSN_STORE;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            }
        }
        return 0;
    }

    if (q == 1u) {
        uint32_t rd = (hw >> 7) & 0x1Fu;
        if (funct3 == 0u || funct3 == 2u) { /* C.NOP / C.ADDI / C.LI */
            if (rd >= num_gprs) return 0;
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 3u) { /* C.ADDI16SP / C.LUI */
            if (rd >= num_gprs) return 0;
            uint32_t nzimm = (rd == 2u) ? ((((hw >> 12) & 1u) << 9) | (((hw >> 3) & 3u) << 7) | (((hw >> 5) & 1u) << 6) |
                                           (((hw >> 2) & 1u) << 5) | (((hw >> 6) & 1u) << 4))
                                        : ((((hw >> 12) & 1u) << 17) | (((hw >> 2) & 0x1Fu) << 12));
            if (!nzimm) return 0;
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 1u || funct3 == 5u) { /* C.JAL / C.J */
            uint32_t imm = (((hw >> 12) & 1u) << 11) | (((hw >> 8) & 1u) << 10) | (((hw >> 9) & 3u) << 8) | (((hw >> 6) & 1u) << 7) |
                           (((hw >> 7) & 1u) << 6) | (((hw >> 2) & 1u) << 5) | (((hw >> 11) & 1u) << 4) | (((hw >> 3) & 7u) << 1);
            out->target = (uint32_t)((int32_t)pc + sign_ext(imm, 12u));
            int is_call = (funct3 == 1u);
            out->kind = is_call ? EMU_INSN_CALL : EMU_INSN_BRANCH;
            out->flags = EMU_INSN_FLAG_HAS_TARGET | (is_call ? EMU_INSN_FLAG_FALLS_THROUGH : 0u);
            out->base_cycles = hazard3 ? 2u : 1u;
            return 1;
        }
        if (funct3 == 6u || funct3 == 7u) { /* C.BEQZ / C.BNEZ */
            uint32_t imm = (((hw >> 12) & 1u) << 8) | (((hw >> 5) & 3u) << 6) | (((hw >> 2) & 1u) << 5) | (((hw >> 10) & 3u) << 3) |
                           (((hw >> 3) & 3u) << 1);
            out->target = (uint32_t)((int32_t)pc + sign_ext(imm, 9u));
            out->kind = EMU_INSN_COND_BRANCH;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 4u) {
            uint32_t op = (hw >> 10) & 3u;
            if (op == 0u || op == 1u) { /* C.SRLI / C.SRAI */
                if ((hw >> 12) & 1u) return 0;
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            }
            if (op == 2u) { /* C.ANDI */
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            }
            uint32_t bit12 = (hw >> 12) & 1u;
            uint32_t f2 = (hw >> 5) & 3u;
            if (!bit12) { /* C.SUB / C.XOR / C.OR / C.AND */
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            }
            if (!(features & EMU_RISCV_FEATURE_ZCB)) return 0;
            if (f2 == 2u && (features & EMU_RISCV_FEATURE_M)) { /* C.MUL */
                out->kind = EMU_INSN_MUL_DIV;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            }
            if (f2 == 3u) {
                uint32_t sub = (hw >> 2) & 7u;
                if (sub <= 3u || sub == 5u) { /* C.ZEXT.B/SEXT.B/ZEXT.H/SEXT.H/NOT */
                    out->kind = EMU_INSN_ALU;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                    out->base_cycles = 1u;
                    return 1;
                }
            }
        }
        return 0;
    }

    if (q == 2u) {
        uint32_t rd = (hw >> 7) & 0x1Fu;
        uint32_t rs2 = (hw >> 2) & 0x1Fu;
        if (funct3 == 0u) { /* C.SLLI */
            if (rd >= num_gprs || ((hw >> 12) & 1u)) return 0;
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 1u && (features & EMU_RISCV_FEATURE_XW)) { /* XW: C.LHU */
            out->kind = EMU_INSN_LOAD;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 2u) { /* C.LWSP */
            if (rd == 0u || rd >= num_gprs) return 0;
            out->kind = EMU_INSN_LOAD;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 3u && (features & EMU_RISCV_FEATURE_F)) { /* C.FLWSP */
            out->kind = EMU_INSN_LOAD;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 4u) {
            uint32_t bit12 = (hw >> 12) & 1u;
            if (rs2 == 0u) {
                if (rd == 0u) {
                    if (!bit12) return 0; /* Reserved */
                    /* C.EBREAK */
                    out->kind = EMU_INSN_SYSTEM;
                    out->flags = EMU_INSN_FLAG_PRIVILEGED;
                    out->base_cycles = 1u;
                    return 1;
                }
                if (rd >= num_gprs) return 0;
                if (!bit12) { /* C.JR */
                    out->kind = (rd == 1u || rd == 5u) ? EMU_INSN_RETURN : EMU_INSN_INDIRECT_BRANCH;
                    out->flags = EMU_INSN_FLAG_INDIRECT;
                } else { /* C.JALR */
                    out->kind = EMU_INSN_INDIRECT_CALL;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_INDIRECT;
                }
                out->base_cycles = hazard3 ? 2u : 1u;
                return 1;
            }
            if (rd >= num_gprs || rs2 >= num_gprs) return 0;
            /* C.MV / C.ADD */
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 5u) {
            if (features & EMU_RISCV_FEATURE_XW) { /* XW: C.SH */
                out->kind = EMU_INSN_STORE;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                out->mem_ops = 1u;
                out->base_cycles = 1u;
                return 1;
            }
            if (!(features & EMU_RISCV_FEATURE_ZCMP)) return 0;
            if ((hw & 0xFC63u) == 0xAC22u || (hw & 0xFC63u) == 0xAC62u) { /* CM.MVSA01 / CM.MVA01S */
                if ((hw & 0xFC63u) == 0xAC22u && (((hw >> 7) & 7u) == ((hw >> 2) & 7u))) return 0;
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = hazard3 ? 2u : 1u;
                return 1;
            }
            if ((hw & 0xF803u) == 0xB802u) {
                uint32_t sub = (hw >> 8) & 7u;
                uint32_t rlist = (hw >> 4) & 0xFu;
                uint8_t regs[13];
                uint32_t adj = 0;
                unsigned n = zcmp_decode_rlist(rlist, (hw >> 2) & 3u, regs, &adj);
                if (n > 0u) {
                    if (sub == 0u) { /* CM.PUSH */
                        out->kind = EMU_INSN_STORE_MULTI;
                        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                        out->mem_ops = (uint16_t)n;
                        out->base_cycles = (uint16_t)n;
                        return 1;
                    }
                    if (sub == 2u) { /* CM.POP */
                        out->kind = EMU_INSN_LOAD_MULTI;
                        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
                        out->mem_ops = (uint16_t)n;
                        out->base_cycles = (uint16_t)n;
                        return 1;
                    }
                    if (sub == 4u || sub == 6u) { /* CM.POPRETZ / CM.POPRET */
                        out->kind = EMU_INSN_RETURN;
                        out->flags = EMU_INSN_FLAG_MEMORY | EMU_INSN_FLAG_INDIRECT;
                        out->mem_ops = (uint16_t)n;
                        out->base_cycles = (uint16_t)(n + (hazard3 ? 2u : 1u));
                        return 1;
                    }
                }
            }
            return 0;
        }
        if (funct3 == 6u) { /* C.SWSP */
            if (rs2 >= num_gprs) return 0;
            out->kind = EMU_INSN_STORE;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
        if (funct3 == 7u && (features & EMU_RISCV_FEATURE_F)) { /* C.FSWSP */
            out->kind = EMU_INSN_STORE;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;
        }
    }
    return 0;
}

static int rv_classify_32(uint32_t pc, uint32_t insn, uint32_t features, int hazard3, emu_insn_meta_t *out) {
    uint32_t opcode = insn & 0x7Fu;
    uint32_t rd = (insn >> 7) & 0x1Fu;
    uint32_t funct3 = (insn >> 12) & 7u;
    uint32_t rs1 = (insn >> 15) & 0x1Fu;
    uint32_t rs2 = (insn >> 20) & 0x1Fu;
    uint32_t funct7 = (insn >> 25) & 0x7Fu;
    uint32_t num_gprs = (features & EMU_RISCV_FEATURE_E) ? 16u : 32u;

    out->address = pc;
    out->target = 0u;
    out->length = 4u;
    out->next_address = pc + 4u;
    out->kind = EMU_INSN_CLASS_COUNT; /* Fail-closed: unknown until matched */
    out->flags = 0u;
    out->mem_ops = 0u;
    out->base_cycles = 0u;

    switch (opcode) {
        case 0x37u: /* LUI */
        case 0x17u: /* AUIPC */
            if (rd >= num_gprs) return 0;
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;

        case 0x6Fu: { /* JAL */
            if (rd >= num_gprs) return 0;
            uint32_t imm =
                (((insn >> 31) & 1u) << 20) | (((insn >> 12) & 0xFFu) << 12) | (((insn >> 20) & 1u) << 11) | (((insn >> 21) & 0x3FFu) << 1);
            out->target = (uint32_t)((int32_t)pc + sign_ext(imm, 21u));
            int is_call = (rd == 1u || rd == 5u);
            out->kind = is_call ? EMU_INSN_CALL : EMU_INSN_BRANCH;
            out->flags = EMU_INSN_FLAG_HAS_TARGET | (is_call ? EMU_INSN_FLAG_FALLS_THROUGH : 0u);
            out->base_cycles = hazard3 ? 2u : 1u;
            return 1;
        }
        case 0x67u: { /* JALR */
            if (funct3 != 0u || rd >= num_gprs || rs1 >= num_gprs) return 0;
            if (rd == 0u && (rs1 == 1u || rs1 == 5u)) {
                out->kind = EMU_INSN_RETURN;
                out->flags = EMU_INSN_FLAG_INDIRECT;
            } else if (rd == 1u || rd == 5u) {
                out->kind = EMU_INSN_INDIRECT_CALL;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_INDIRECT;
            } else {
                out->kind = EMU_INSN_INDIRECT_BRANCH;
                out->flags = EMU_INSN_FLAG_INDIRECT;
            }
            out->base_cycles = hazard3 ? 2u : 1u;
            return 1;
        }
        case 0x63u: { /* BRANCH */
            if (funct3 == 2u || funct3 == 3u || rs1 >= num_gprs || rs2 >= num_gprs) return 0;
            uint32_t imm =
                (((insn >> 31) & 1u) << 12) | (((insn >> 7) & 1u) << 11) | (((insn >> 25) & 0x3Fu) << 5) | (((insn >> 8) & 0xFu) << 1);
            out->target = (uint32_t)((int32_t)pc + sign_ext(imm, 13u));
            out->kind = EMU_INSN_COND_BRANCH;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
            out->base_cycles = 1u;
            return 1;
        }
        case 0x03u: /* LOAD */
            if (funct3 == 3u || funct3 >= 6u || rd >= num_gprs || rs1 >= num_gprs) return 0;
            out->kind = EMU_INSN_LOAD;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;

        case 0x07u: /* FLW */
            if (!(features & EMU_RISCV_FEATURE_F) || funct3 != 2u || rs1 >= num_gprs) return 0;
            out->kind = EMU_INSN_LOAD;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;

        case 0x23u: /* STORE */
            if (funct3 > 2u || rs1 >= num_gprs || rs2 >= num_gprs) return 0;
            out->kind = EMU_INSN_STORE;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;

        case 0x27u: /* FSW */
            if (!(features & EMU_RISCV_FEATURE_F) || funct3 != 2u || rs1 >= num_gprs) return 0;
            out->kind = EMU_INSN_STORE;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 1u;
            return 1;

        case 0x13u: { /* OP-IMM + Zbb/Zbs/Zbkb immediate ops */
            if (rd >= num_gprs || rs1 >= num_gprs) return 0;
            int valid = 0;
            if (funct3 == 0u || funct3 == 2u || funct3 == 3u || funct3 == 4u || funct3 == 6u || funct3 == 7u) {
                valid = 1;
            } else if (funct3 == 1u) {
                valid = (funct7 == 0x00u) ||
                        ((funct7 == 0x14u || funct7 == 0x24u || funct7 == 0x34u) && (features & EMU_RISCV_FEATURE_ZBS)) ||
                        (funct7 == 0x30u && (features & EMU_RISCV_FEATURE_ZBB) && (rs2 <= 2u || rs2 == 4u || rs2 == 5u)) ||
                        (funct7 == 0x04u && rs2 == 0x0Fu && (features & EMU_RISCV_FEATURE_ZBKB));
            } else if (funct3 == 5u) {
                uint32_t imm12 = insn >> 20;
                valid = (funct7 == 0x00u || funct7 == 0x20u) ||
                        (funct7 == 0x30u && (features & (EMU_RISCV_FEATURE_ZBB | EMU_RISCV_FEATURE_ZBKB))) ||
                        (funct7 == 0x24u && (features & EMU_RISCV_FEATURE_ZBS)) ||
                        (imm12 == 0x287u && (features & EMU_RISCV_FEATURE_ZBB)) ||
                        (imm12 == 0x698u && (features & (EMU_RISCV_FEATURE_ZBB | EMU_RISCV_FEATURE_ZBKB))) ||
                        (imm12 == 0x687u && (features & EMU_RISCV_FEATURE_ZBKB)) ||
                        (funct7 == 0x04u && rs2 == 0x0Fu && (features & EMU_RISCV_FEATURE_ZBKB));
            }
            if (!valid) return 0;
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;
        }
        case 0x33u: { /* OP + M + Zba/Zbb/Zbs/Zbkb */
            if (rd >= num_gprs || rs1 >= num_gprs || rs2 >= num_gprs) return 0;
            if (funct7 == 0x01u) {
                if (!(features & EMU_RISCV_FEATURE_M)) return 0;
                out->kind = EMU_INSN_MUL_DIV;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = (funct3 >= 4u) ? (hazard3 ? 18u : 1u) : 1u;
                return 1;
            }
            int valid =
                (funct7 == 0x00u) ||
                (funct7 == 0x20u &&
                 (funct3 == 0u || funct3 == 5u ||
                  ((funct3 == 4u || funct3 == 6u || funct3 == 7u) && (features & (EMU_RISCV_FEATURE_ZBB | EMU_RISCV_FEATURE_ZBKB))))) ||
                (funct7 == 0x10u && (features & EMU_RISCV_FEATURE_ZBA) && (funct3 == 2u || funct3 == 4u || funct3 == 6u)) ||
                (funct7 == 0x05u && (features & EMU_RISCV_FEATURE_ZBB) && funct3 >= 4u) ||
                (funct7 == 0x30u && (features & (EMU_RISCV_FEATURE_ZBB | EMU_RISCV_FEATURE_ZBKB)) && (funct3 == 1u || funct3 == 5u)) ||
                (funct7 == 0x04u && ((funct3 == 4u && rs2 == 0u && (features & EMU_RISCV_FEATURE_ZBB)) ||
                                     ((funct3 == 4u || funct3 == 7u) && (features & EMU_RISCV_FEATURE_ZBKB)))) ||
                ((funct7 == 0x14u || funct7 == 0x24u || funct7 == 0x34u) && funct3 == 1u && (features & EMU_RISCV_FEATURE_ZBS)) ||
                (funct7 == 0x24u && funct3 == 5u && (features & EMU_RISCV_FEATURE_ZBS));
            if (!valid) return 0;
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;
        }
        case 0x0Fu: /* FENCE / FENCE.I */
            if (funct3 == 0u || (funct3 == 1u && (features & EMU_RISCV_FEATURE_ZIFENCEI))) {
                out->kind = EMU_INSN_ALU;
                out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
                out->base_cycles = 1u;
                return 1;
            }
            return 0;

        case 0x2Fu: { /* AMO / LR / SC */
            if (!(features & EMU_RISCV_FEATURE_A) || funct3 != 2u || rd >= num_gprs || rs1 >= num_gprs || rs2 >= num_gprs) return 0;
            uint32_t f5 = funct7 >> 2;
            if (f5 != 0x00u && f5 != 0x01u && f5 != 0x02u && f5 != 0x03u && f5 != 0x04u && f5 != 0x08u && f5 != 0x0Cu && f5 != 0x10u &&
                f5 != 0x14u && f5 != 0x18u && f5 != 0x1Cu)
                return 0;
            if (f5 == 0x02u && rs2 != 0u) return 0;
            out->kind = (f5 == 0x03u) ? EMU_INSN_STORE : EMU_INSN_LOAD;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = (f5 == 0x02u || f5 == 0x03u) ? 1u : 2u;
            out->base_cycles = out->mem_ops;
            return 1;
        }
        case 0x0Bu: /* Hazard3 Xh3bextm custom-0 */
            if (!(features & EMU_RISCV_FEATURE_XH3BEXTM) || (insn & 0xE2000000u) != 0u || (funct3 != 0u && funct3 != 4u)) return 0;
            if (rd >= num_gprs || rs1 >= num_gprs || (funct3 == 0u && rs2 >= num_gprs)) return 0;
            out->kind = EMU_INSN_ALU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 1u;
            return 1;

        case 0x43u:
        case 0x47u:
        case 0x4Bu:
        case 0x4Fu: /* FMADD.S / FMSUB.S / FNMSUB.S / FNMADD.S */
            if (!(features & EMU_RISCV_FEATURE_F) || ((insn >> 25) & 3u) != 0u || (funct3 > 4u && funct3 != 7u)) return 0;
            out->kind = EMU_INSN_FPU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = 2u;
            return 1;

        case 0x53u: { /* OP-FP (RV32F) — strict encoding & rounding mode validation */
            if (!(features & EMU_RISCV_FEATURE_F)) return 0;
            int valid_rm = (funct3 <= 4u || funct3 == 7u);
            int valid = 0;
            switch (funct7) {
                case 0x00u:
                case 0x04u:
                case 0x08u:
                case 0x0Cu: valid = valid_rm; break;
                case 0x2Cu: valid = (rs2 == 0u && valid_rm); break;
                case 0x10u: valid = (funct3 <= 2u); break;
                case 0x14u: valid = (funct3 <= 1u); break;
                case 0x50u: valid = (funct3 <= 2u && rd < num_gprs); break;
                case 0x60u: valid = (rs2 <= 1u && valid_rm && rd < num_gprs); break;
                case 0x68u: valid = (rs2 <= 1u && valid_rm && rs1 < num_gprs); break;
                case 0x70u: valid = (rs2 == 0u && funct3 <= 1u && rd < num_gprs); break;
                case 0x78u: valid = (rs2 == 0u && funct3 == 0u && rs1 < num_gprs); break;
                default: valid = 0; break;
            }
            if (!valid) return 0;
            out->kind = EMU_INSN_FPU;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
            out->base_cycles = (funct7 == 0x0Cu || funct7 == 0x2Cu) ? 14u : 2u;
            return 1;
        }

        case 0x73u:
            if (funct3 == 0u) {
                if (insn == 0x30200073u) { /* MRET */
                    out->kind = EMU_INSN_EXCEPTION_RETURN;
                    out->flags = EMU_INSN_FLAG_PRIVILEGED;
                    out->base_cycles = hazard3 ? 2u : 1u;
                    return 1;
                }
                if (insn == 0x00000073u || insn == 0x00100073u || insn == 0x10500073u) { /* ECALL / EBREAK / WFI */
                    out->kind = EMU_INSN_SYSTEM;
                    out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED;
                    out->base_cycles = 1u;
                    return 1;
                }
                return 0;
            }
            if (funct3 == 4u || !(features & EMU_RISCV_FEATURE_ZICSR)) return 0;
            if (rd >= num_gprs || (funct3 < 5u && rs1 >= num_gprs)) return 0;
            out->kind = EMU_INSN_SYSTEM;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED;
            out->base_cycles = 1u;
            return 1;

        default: return 0;
    }
}

emu_result_t riscv_decode_meta(const emu_riscv_cpu_t *cpu, const emu_bus_t *bus, uint64_t address, emu_insn_meta_t *out) {
    if (!bus || !bus->access || !out || address > UINT32_MAX || (address & 1u)) return EMU_INVALID;
    uint32_t core = cpu ? cpu->core : 0u;
    uint32_t features = cpu ? cpu->config.features : EMU_RISCV_HAZARD3_FEATURES;
    int hazard3 = cpu ? rv_is_hazard3(cpu) : 1;
    uint64_t raw1 = 0;
    emu_result_t r = bus->access(bus->context, core, EMU_FETCH, address, 2u, &raw1);
    if (r != EMU_OK) return r;
    uint32_t hw = (uint32_t)raw1 & 0xFFFFu;
    memset(out, 0, sizeof(*out));
    if ((hw & 3u) != 3u) {
        rv_classify_16((uint32_t)address, hw, features, hazard3, out);
        return EMU_OK;
    }
    uint64_t raw2 = 0;
    r = bus->access(bus->context, core, EMU_FETCH, address + 2u, 2u, &raw2);
    if (r != EMU_OK) return r;
    uint32_t insn = hw | (((uint32_t)raw2 & 0xFFFFu) << 16);
    rv_classify_32((uint32_t)address, insn, features, hazard3, out);
    return EMU_OK;
}

/* ── CPU init / reset / interrupt / bus snooping ──────────────────────── */

emu_result_t riscv_cpu_init(emu_riscv_cpu_t *cpu, const emu_cpu_config_t *cfg, const emu_bus_t *bus, uint32_t core) {
    if (!cpu || !cfg || !bus || !bus->access) return EMU_INVALID;
    if (cfg->architecture != EMU_ARCH_RISCV) return EMU_INVALID;
    if (cfg->model > EMU_RISCV_MODEL_ESP32C3) return EMU_UNSUPPORTED;
    if (cfg->features & ~EMU_RISCV_FEATURE_ALL_MASK) return EMU_UNSUPPORTED;

    uint32_t features = cfg->features;
    if (cfg->model == EMU_RISCV_MODEL_HAZARD3) {
        if (features == 0u) features = EMU_RISCV_HAZARD3_FEATURES;
        /* RP2350 Hazard3 does not implement floating-point extensions or RV32E/XW/ESP_INTC. */
        if (features &
            (EMU_RISCV_FEATURE_F | EMU_RISCV_FEATURE_E | EMU_RISCV_FEATURE_XW | EMU_RISCV_FEATURE_QINGKE_PFIC | EMU_RISCV_FEATURE_ESP_INTC))
            return EMU_UNSUPPORTED;
    } else if (cfg->model == EMU_RISCV_MODEL_QINGKE_V2A) {
        if (features == 0u) features = EMU_RISCV_QINGKE_V2A_FEATURES;
        /* QingKe V2A (CH32V003) is RV32EC + XW + PFIC; M, A, F are explicitly absent. */
        if (features & (EMU_RISCV_FEATURE_M | EMU_RISCV_FEATURE_A | EMU_RISCV_FEATURE_F | EMU_RISCV_FEATURE_ESP_INTC))
            return EMU_UNSUPPORTED;
        features |= EMU_RISCV_FEATURE_E | EMU_RISCV_FEATURE_QINGKE_PFIC;
    } else if (cfg->model == EMU_RISCV_MODEL_QINGKE_V3 || cfg->model == EMU_RISCV_MODEL_QINGKE_V4) {
        if (features == 0u)
            features = (cfg->model == EMU_RISCV_MODEL_QINGKE_V4)
                           ? EMU_RISCV_QINGKE_V4F_FEATURES
                           : (EMU_RISCV_FEATURE_M | EMU_RISCV_FEATURE_A | EMU_RISCV_FEATURE_C | EMU_RISCV_FEATURE_ZICSR |
                              EMU_RISCV_FEATURE_ZIFENCEI | EMU_RISCV_FEATURE_XW | EMU_RISCV_FEATURE_QINGKE_PFIC);
        if (features & EMU_RISCV_FEATURE_ESP_INTC) return EMU_UNSUPPORTED;
        features |= EMU_RISCV_FEATURE_QINGKE_PFIC;
    } else if (cfg->model == EMU_RISCV_MODEL_ESP32C3) {
        if (features == 0u) features = EMU_RISCV_ESP32C3_FEATURES;
        /* ESP32-C3 is strictly RV32IMC + Zicsr + Zifencei + PMP + ESP_INTC; A, F, E, U, XW, Xh3* are absent. */
        if (features & (EMU_RISCV_FEATURE_A | EMU_RISCV_FEATURE_F | EMU_RISCV_FEATURE_E | EMU_RISCV_FEATURE_U | EMU_RISCV_FEATURE_XW |
                        EMU_RISCV_FEATURE_QINGKE_PFIC | EMU_RISCV_FEATURE_XH3IRQ | EMU_RISCV_FEATURE_XH3BEXTM | EMU_RISCV_FEATURE_ZCB |
                        EMU_RISCV_FEATURE_ZCMP))
            return EMU_UNSUPPORTED;
        features |= EMU_RISCV_FEATURE_ESP_INTC;
    }
    /* Zcmp conflicts with RV32C floating-point compressed encodings when F is enabled. */
    if ((features & EMU_RISCV_FEATURE_F) && (features & EMU_RISCV_FEATURE_ZCMP)) return EMU_UNSUPPORTED;
    /* Zcb/Zcmp require C (Zca). */
    if ((features & (EMU_RISCV_FEATURE_ZCB | EMU_RISCV_FEATURE_ZCMP)) && !(features & EMU_RISCV_FEATURE_C)) return EMU_UNSUPPORTED;
    /* WCH XW requires C and occupies encodings overlapping F compressed, Zcb, and Zcmp. */
    if (features & EMU_RISCV_FEATURE_XW) {
        if (!(features & EMU_RISCV_FEATURE_C)) return EMU_UNSUPPORTED;
        if (features & (EMU_RISCV_FEATURE_ZCB | EMU_RISCV_FEATURE_ZCMP)) return EMU_UNSUPPORTED;
    }

    memset(cpu, 0, sizeof(*cpu));
    cpu->config = *cfg;
    cpu->config.features = features;
    cpu->bus = bus;
    cpu->core = core;
    cpu->num_gprs = (features & EMU_RISCV_FEATURE_E) ? 16u : 32u;

    if (cfg->model == EMU_RISCV_MODEL_HAZARD3) {
        cpu->num_pmp = (features & EMU_RISCV_FEATURE_PMP) ? 8u : 0u;
        cpu->num_ext_irqs = (features & EMU_RISCV_FEATURE_XH3IRQ) ? RV_H3_RP2350_IRQS : 0u;
        cpu->mvendorid = RV_H3_MVENDORID;
        cpu->marchid = RV_H3_MARCHID;
        cpu->mimpid = RV_H3_MIMPID;
    } else if (cfg->model == EMU_RISCV_MODEL_QINGKE_V2A) {
        cpu->num_pmp = 0u;
        cpu->num_ext_irqs = RV_QK_V2A_IRQS;
        cpu->qk_max_hpe_depth = RV_QK_V2A_HPE_DEPTH;
        cpu->qk_num_vtf = RV_QK_V2A_VTF_COUNT;
        cpu->qk_prio_bits = 2u;
        cpu->mvendorid = 0u;
        cpu->marchid = 0u;
        cpu->mimpid = 0u;
    } else if (cfg->model == EMU_RISCV_MODEL_QINGKE_V3 || cfg->model == EMU_RISCV_MODEL_QINGKE_V4) {
        cpu->num_pmp = (features & EMU_RISCV_FEATURE_PMP) ? 4u : 0u;
        cpu->num_ext_irqs = (cfg->model == EMU_RISCV_MODEL_QINGKE_V4) ? RV_QK_V4F_IRQS : RV_QK_MAX_IRQS;
        cpu->qk_max_hpe_depth = (cfg->model == EMU_RISCV_MODEL_QINGKE_V4) ? 3u : 2u;
        cpu->qk_num_vtf = 4u;
        cpu->qk_prio_bits = 4u;
    } else if (cfg->model == EMU_RISCV_MODEL_ESP32C3) {
        cpu->num_pmp = (features & EMU_RISCV_FEATURE_PMP) ? 16u : 0u;
        cpu->num_ext_irqs = 31u;
        cpu->mvendorid = 0u;
        cpu->marchid = 0u;
        cpu->mimpid = 0u;
    } else {
        cpu->num_pmp = (features & EMU_RISCV_FEATURE_PMP) ? RV_MAX_PMP : 0u;
        cpu->num_ext_irqs = (features & EMU_RISCV_FEATURE_XH3IRQ)        ? RV_H3_MAX_IRQS
                            : (features & EMU_RISCV_FEATURE_QINGKE_PFIC) ? RV_QK_MAX_IRQS
                                                                         : 0u;
        if (features & EMU_RISCV_FEATURE_QINGKE_PFIC) {
            cpu->qk_max_hpe_depth = RV_QK_V2A_HPE_DEPTH;
            cpu->qk_num_vtf = RV_QK_V2A_VTF_COUNT;
            cpu->qk_prio_bits = 2u;
        }
    }

    uint32_t misa = (1u << 30) | ((features & EMU_RISCV_FEATURE_E) ? (1u << 4) : (1u << 8)); /* RV32E or RV32I */
    if (features & EMU_RISCV_FEATURE_M) misa |= (1u << 12);
    if (features & EMU_RISCV_FEATURE_A) misa |= (1u << 0);
    if (features & EMU_RISCV_FEATURE_F) misa |= (1u << 5);
    if (features & EMU_RISCV_FEATURE_C) misa |= (1u << 2);
    if (features & EMU_RISCV_FEATURE_U) misa |= (1u << 20);
    if (features & (EMU_RISCV_FEATURE_XH3BEXTM | EMU_RISCV_FEATURE_XH3IRQ | EMU_RISCV_FEATURE_XH3PMPM | EMU_RISCV_FEATURE_XH3POWER |
                    EMU_RISCV_FEATURE_XW | EMU_RISCV_FEATURE_QINGKE_PFIC))
        misa |= (1u << 23);
    cpu->misa = misa;
    return EMU_OK;
}

emu_result_t riscv_cpu_reset(emu_riscv_cpu_t *cpu, uint64_t entry) {
    if (!cpu || entry > UINT32_MAX) return EMU_INVALID;
    if ((entry & 1u) || (!rv_has(cpu, EMU_RISCV_FEATURE_C) && (entry & 3u))) return EMU_INVALID;

    memset(cpu->x, 0, sizeof(cpu->x));
    memset(cpu->f, 0, sizeof(cpu->f));
    cpu->pc = (uint32_t)entry;
    cpu->priv = RV_PRIV_M;
    cpu->run_state = EMU_RUNNING;
    cpu->mstatus = (RV_PRIV_M << RV_MSTATUS_MPP_SHIFT) | (rv_has(cpu, EMU_RISCV_FEATURE_F) ? (1u << RV_MSTATUS_FS_SHIFT) : 0u);
    cpu->mie = 0u;
    cpu->mip = 0u;
    cpu->mtvec = 0u;
    cpu->mcounteren = 0u;
    cpu->menvcfg = 0u;
    cpu->mcountinhibit = 0u;
    cpu->mscratch = 0u;
    cpu->mepc = 0u;
    cpu->mcause = 0u;
    cpu->mtval = 0u;
    cpu->fcsr = 0u;
    cpu->mcycle = 0u;
    cpu->minstret = 0u;
    memset(cpu->pmpcfg, 0, sizeof(cpu->pmpcfg));
    memset(cpu->pmpaddr, 0, sizeof(cpu->pmpaddr));
    cpu->h3_pmpcfgm0 = 0u;
    cpu->tselect = 0u;
    cpu->tdata1 = 0u;
    cpu->tdata2 = 0u;
    cpu->dcsr = 0x40000003u;
    cpu->dpc = 0u;
    cpu->dscratch0 = 0u;
    cpu->dscratch1 = 0u;
    memset(cpu->h3_meie, 0, sizeof(cpu->h3_meie));
    memset(cpu->h3_meip, 0, sizeof(cpu->h3_meip));
    memset(cpu->h3_meif, 0, sizeof(cpu->h3_meif));
    memset(cpu->h3_meipr, 0, sizeof(cpu->h3_meipr));
    cpu->h3_meicontext = 0u;
    cpu->h3_msleep = 0u;
    cpu->h3_dmdata0 = 0u;
    cpu->qk_intsyscr = 0u;
    cpu->qk_corecfgr = 0x1Fu;
    cpu->qk_cgcr = 0u;
    memset(cpu->qk_pfic_ienr, 0, sizeof(cpu->qk_pfic_ienr));
    memset(cpu->qk_pfic_ipr, 0, sizeof(cpu->qk_pfic_ipr));
    memset(cpu->qk_pfic_iactr, 0, sizeof(cpu->qk_pfic_iactr));
    memset(cpu->qk_pfic_iprior, 0, sizeof(cpu->qk_pfic_iprior));
    if (rv_is_qingke(cpu)) cpu->qk_pfic_ienr[0] = (1u << 2) | (1u << 3);
    cpu->qk_pfic_ithresdr = 0u;
    cpu->qk_pfic_vtfidr = 0u;
    memset(cpu->qk_pfic_vtfaddr, 0, sizeof(cpu->qk_pfic_vtfaddr));
    cpu->qk_pfic_sctlr = 0u;
    cpu->qk_hpe_depth = 0u;
    cpu->qk_nest_depth = 0u;
    memset(cpu->qk_active_irq, 0, sizeof(cpu->qk_active_irq));
    memset(cpu->qk_active_prio, 0, sizeof(cpu->qk_active_prio));
    memset(cpu->qk_active_hpe, 0, sizeof(cpu->qk_active_hpe));
    memset(cpu->qk_hpe_stack, 0, sizeof(cpu->qk_hpe_stack));
    cpu->qk_event_flag = 0u;
    cpu->qk_flash_ws = 0u;
    cpu->qk_sysreset_req = 0u;
    cpu->qk_sdi_dmdata0 = 0u;
    cpu->qk_sdi_dmdata1 = 0u;
    cpu->esp_irq_enable = 0u;
    cpu->esp_irq_pending = 0u;
    memset(cpu->esp_irq_prio, 0, sizeof(cpu->esp_irq_prio));
    cpu->esp_irq_thresh = 0u;
    cpu->esp_mpcer = 0u;
    cpu->esp_mpcmr = 0u;
    cpu->esp_mpccr = 0u;
    cpu->esp_gpio_oen = 0u;
    cpu->esp_gpio_in = 0u;
    cpu->esp_gpio_out = 0u;
    cpu->ext_irq_line = 0u;
    cpu->h3_event_flag = 0u;
    cpu->lr_valid = 0u;
    cpu->lr_addr = 0u;
    cpu->last_load_rd = 0u;
    return EMU_OK;
}

emu_result_t riscv_cpu_interrupt(emu_riscv_cpu_t *cpu, uint32_t source, int asserted) {
    if (!cpu) return EMU_INVALID;
    if (rv_is_esp32c3(cpu)) {
        if (source < 1u || source >= RV_ESP_MAX_CPU_IRQS) return EMU_INVALID;
        if (asserted)
            cpu->esp_irq_pending |= (1u << source);
        else
            cpu->esp_irq_pending &= ~(1u << source);
        if (asserted && cpu->run_state == EMU_SLEEPING && (cpu->esp_irq_enable & (1u << source))) cpu->run_state = EMU_RUNNING;
        return EMU_OK;
    }
    if (rv_is_qingke(cpu)) {
        if (source >= cpu->num_ext_irqs) return EMU_INVALID;
        unsigned w = source >> 5, b = source & 31u;
        if (asserted)
            cpu->qk_pfic_ipr[w] |= (1u << b);
        else
            cpu->qk_pfic_ipr[w] &= ~(1u << b);
        if (asserted && cpu->run_state == EMU_SLEEPING && qk_any_wakeup_irq(cpu)) cpu->run_state = EMU_RUNNING;
        return EMU_OK;
    }
    if (source == EMU_RISCV_IRQ_MSIP) {
        if (asserted)
            cpu->mip |= RV_MIE_MSIE;
        else
            cpu->mip &= ~RV_MIE_MSIE;
        if (asserted && cpu->run_state == EMU_SLEEPING) cpu->run_state = EMU_RUNNING;
        return EMU_OK;
    }
    if (source == EMU_RISCV_IRQ_MTIP) {
        if (asserted)
            cpu->mip |= RV_MIE_MTIE;
        else
            cpu->mip &= ~RV_MIE_MTIE;
        if (asserted && cpu->run_state == EMU_SLEEPING) cpu->run_state = EMU_RUNNING;
        return EMU_OK;
    }
    if (source == EMU_RISCV_IRQ_MEIP) {
        cpu->ext_irq_line = asserted ? 1u : 0u;
        h3_update_meip(cpu);
        if (asserted && cpu->run_state == EMU_SLEEPING) cpu->run_state = EMU_RUNNING;
        return EMU_OK;
    }
    if (rv_has(cpu, EMU_RISCV_FEATURE_XH3IRQ)) {
        if (source >= cpu->num_ext_irqs) return EMU_INVALID;
        unsigned w = source >> 5, b = source & 31u;
        if (asserted)
            cpu->h3_meip[w] |= (1u << b);
        else
            cpu->h3_meip[w] &= ~(1u << b);
        h3_update_meip(cpu);
        if (asserted && cpu->run_state == EMU_SLEEPING && (cpu->h3_meie[w] & (1u << b))) cpu->run_state = EMU_RUNNING;
        return EMU_OK;
    }
    /* Generic RV32 without Xh3irq: any source 0..511 drives MEIP */
    if (source < 512u) {
        cpu->ext_irq_line = asserted ? 1u : 0u;
        h3_update_meip(cpu);
        if (asserted && cpu->run_state == EMU_SLEEPING) cpu->run_state = EMU_RUNNING;
        return EMU_OK;
    }
    return EMU_INVALID;
}

void riscv_cpu_memory_written(emu_riscv_cpu_t *cpu, uint64_t address, unsigned width) {
    if (!cpu || !cpu->lr_valid) return;
    uint64_t res = cpu->lr_addr & ~3u;
    if (address < res + 4u && address + width > res) cpu->lr_valid = 0u;
}

/* ── Compressed (16-bit) instruction execution ────────────────────────── */

static void rv_exec_16(emu_riscv_cpu_t *cpu, uint32_t pc, uint32_t hw, emu_execution_event_t *event) {
    uint32_t q = hw & 3u;
    uint32_t funct3 = (hw >> 13) & 7u;
    uint32_t next_pc = pc + 2u;
    uint32_t cyc = 1u + qk_fetch_extra(cpu, pc);
    uint32_t new_load_rd = 0u;
    int hazard3 = rv_is_hazard3(cpu);
    int qkv2 = rv_is_qingke_v2a(cpu);
    emu_insn_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    rv_classify_16(pc, hw, cpu->config.features, hazard3, &meta);

    if (hw == 0u) {
        rv_take_trap(cpu, RV_CAUSE_ILLEGAL_INSN, hw, 0, pc, event);
        return;
    }

    if (q == 0u) {
        uint32_t rd_p = 8u + ((hw >> 2) & 7u);
        uint32_t rs1_p = 8u + ((hw >> 7) & 7u);
        switch (funct3) {
            case 0u: { /* C.ADDI4SPN */
                uint32_t nzuimm = (((hw >> 6) & 1u) << 2) | (((hw >> 5) & 1u) << 3) | (((hw >> 11) & 3u) << 4) | (((hw >> 7) & 0xFu) << 6);
                if (!nzuimm) goto illegal;
                if (hazard3 && cpu->last_load_rd == 2u) cyc += 1u;
                cpu->x[rd_p] = cpu->x[2] + nzuimm;
                break;
            }
            case 1u: { /* XW: C.LBU rd', uimm(rs1') */
                if (!rv_has(cpu, EMU_RISCV_FEATURE_XW)) goto illegal;
                uint32_t uimm = (((hw >> 12) & 1u) << 0) | (((hw >> 5) & 1u) << 1) | (((hw >> 6) & 1u) << 2) | (((hw >> 10) & 1u) << 3) |
                                (((hw >> 11) & 1u) << 4);
                uint32_t addr = cpu->x[rs1_p] + uimm;
                uint32_t val = 0u;
                if (rv_mem_read(cpu, addr, 1u, &val) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                cyc += qk_data_extra(cpu, addr);
                cpu->x[rd_p] = val & 0xFFu;
                new_load_rd = rd_p;
                break;
            }
            case 2u: { /* C.LW */
                uint32_t uimm = (((hw >> 6) & 1u) << 2) | (((hw >> 10) & 7u) << 3) | (((hw >> 5) & 1u) << 6);
                uint32_t addr = cpu->x[rs1_p] + uimm;
                if (addr & 3u) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                    return;
                }
                uint32_t val = 0;
                if (rv_mem_read(cpu, addr, 4u, &val) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                if (hazard3 && cpu->last_load_rd == rs1_p) cyc += 1u;
                cyc += qk_data_extra(cpu, addr);
                cpu->x[rd_p] = val;
                new_load_rd = rd_p;
                break;
            }
            case 3u: { /* C.FLW (RV32FC) */
                if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK)) goto illegal;
                uint32_t uimm = (((hw >> 6) & 1u) << 2) | (((hw >> 10) & 7u) << 3) | (((hw >> 5) & 1u) << 6);
                uint32_t addr = cpu->x[rs1_p] + uimm;
                if (addr & 3u) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                    return;
                }
                uint32_t val = 0;
                if (rv_mem_read(cpu, addr, 4u, &val) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                cpu->f[rd_p] = val;
                cpu->mstatus |= RV_MSTATUS_FS_MASK;
                break;
            }
            case 4u: { /* XW SP-relative (C.LBUSP/C.LHUSP/C.SBSP/C.SHSP) or Zcb */
                if (rv_has(cpu, EMU_RISCV_FEATURE_XW)) {
                    if (((hw >> 11) & 3u) != 0u) goto illegal;
                    uint32_t sub = (hw >> 5) & 3u;
                    if (sub == 0u) { /* C.LBUSP */
                        uint32_t uimm = (hw >> 7) & 0xFu;
                        uint32_t addr = cpu->x[2] + uimm;
                        uint32_t val = 0u;
                        if (rv_mem_read(cpu, addr, 1u, &val) != EMU_OK) {
                            rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                            return;
                        }
                        cyc += qk_data_extra(cpu, addr);
                        cpu->x[rd_p] = val & 0xFFu;
                        new_load_rd = rd_p;
                    } else if (sub == 1u) { /* C.LHUSP */
                        uint32_t uimm = (((hw >> 8) & 7u) << 1) | (((hw >> 7) & 1u) << 4);
                        uint32_t addr = cpu->x[2] + uimm;
                        if (addr & 1u) {
                            rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                            return;
                        }
                        uint32_t val = 0u;
                        if (rv_mem_read(cpu, addr, 2u, &val) != EMU_OK) {
                            rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                            return;
                        }
                        cyc += qk_data_extra(cpu, addr);
                        cpu->x[rd_p] = val & 0xFFFFu;
                        new_load_rd = rd_p;
                    } else if (sub == 2u) { /* C.SBSP */
                        uint32_t uimm = (hw >> 7) & 0xFu;
                        uint32_t addr = cpu->x[2] + uimm;
                        if (rv_mem_write(cpu, addr, 1u, cpu->x[rd_p] & 0xFFu) != EMU_OK) {
                            rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                            return;
                        }
                        cyc += qk_data_extra(cpu, addr);
                    } else { /* C.SHSP */
                        uint32_t uimm = (((hw >> 8) & 7u) << 1) | (((hw >> 7) & 1u) << 4);
                        uint32_t addr = cpu->x[2] + uimm;
                        if (addr & 1u) {
                            rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                            return;
                        }
                        if (rv_mem_write(cpu, addr, 2u, cpu->x[rd_p] & 0xFFFFu) != EMU_OK) {
                            rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                            return;
                        }
                        cyc += qk_data_extra(cpu, addr);
                    }
                    break;
                }
                if (!rv_has(cpu, EMU_RISCV_FEATURE_ZCB)) goto illegal;
                uint32_t sub = (hw >> 10) & 7u;
                if (hazard3 && cpu->last_load_rd == rs1_p) cyc += 1u;
                if (sub == 0u) { /* C.LBU */
                    uint32_t uimm = (((hw >> 6) & 1u) << 0) | (((hw >> 5) & 1u) << 1);
                    uint32_t addr = cpu->x[rs1_p] + uimm;
                    uint32_t val = 0;
                    if (rv_mem_read(cpu, addr, 1u, &val) != EMU_OK) {
                        rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                        return;
                    }
                    cpu->x[rd_p] = val & 0xFFu;
                    new_load_rd = rd_p;
                } else if (sub == 1u) { /* C.LHU / C.LH */
                    uint32_t uimm = ((hw >> 5) & 1u) << 1;
                    uint32_t addr = cpu->x[rs1_p] + uimm;
                    if (addr & 1u) {
                        rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                        return;
                    }
                    uint32_t val = 0;
                    if (rv_mem_read(cpu, addr, 2u, &val) != EMU_OK) {
                        rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                        return;
                    }
                    cpu->x[rd_p] = (hw & (1u << 6)) ? (uint32_t)sign_ext(val, 16u) : (val & 0xFFFFu);
                    new_load_rd = rd_p;
                } else if (sub == 2u) { /* C.SB */
                    uint32_t uimm = (((hw >> 6) & 1u) << 0) | (((hw >> 5) & 1u) << 1);
                    uint32_t addr = cpu->x[rs1_p] + uimm;
                    if (rv_mem_write(cpu, addr, 1u, cpu->x[rd_p] & 0xFFu) != EMU_OK) {
                        rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                        return;
                    }
                } else if (sub == 3u && !(hw & (1u << 6))) { /* C.SH */
                    uint32_t uimm = ((hw >> 5) & 1u) << 1;
                    uint32_t addr = cpu->x[rs1_p] + uimm;
                    if (addr & 1u) {
                        rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                        return;
                    }
                    if (rv_mem_write(cpu, addr, 2u, cpu->x[rd_p] & 0xFFFFu) != EMU_OK) {
                        rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                        return;
                    }
                } else {
                    goto illegal;
                }
                break;
            }
            case 5u: { /* XW: C.SB rs2', uimm(rs1') */
                if (!rv_has(cpu, EMU_RISCV_FEATURE_XW)) goto illegal;
                uint32_t uimm = (((hw >> 12) & 1u) << 0) | (((hw >> 5) & 1u) << 1) | (((hw >> 6) & 1u) << 2) | (((hw >> 10) & 1u) << 3) |
                                (((hw >> 11) & 1u) << 4);
                uint32_t addr = cpu->x[rs1_p] + uimm;
                if (rv_mem_write(cpu, addr, 1u, cpu->x[rd_p] & 0xFFu) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                cyc += qk_data_extra(cpu, addr);
                break;
            }
            case 6u: { /* C.SW */
                uint32_t uimm = (((hw >> 6) & 1u) << 2) | (((hw >> 10) & 7u) << 3) | (((hw >> 5) & 1u) << 6);
                uint32_t addr = cpu->x[rs1_p] + uimm;
                if (addr & 3u) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                    return;
                }
                if (rv_mem_write(cpu, addr, 4u, cpu->x[rd_p]) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                if (hazard3 && cpu->last_load_rd == rs1_p) cyc += 1u;
                cyc += qk_data_extra(cpu, addr);
                break;
            }
            case 7u: { /* C.FSW (RV32FC) */
                if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK)) goto illegal;
                uint32_t uimm = (((hw >> 6) & 1u) << 2) | (((hw >> 10) & 7u) << 3) | (((hw >> 5) & 1u) << 6);
                uint32_t addr = cpu->x[rs1_p] + uimm;
                if (addr & 3u) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                    return;
                }
                if (rv_mem_write(cpu, addr, 4u, cpu->f[rd_p]) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                break;
            }
            default: goto illegal;
        }
    } else if (q == 1u) {
        uint32_t rd = (hw >> 7) & 0x1Fu;
        switch (funct3) {
            case 0u: { /* C.NOP / C.ADDI */
                if (!rv_reg_ok(cpu, rd)) goto illegal;
                int32_t imm = sign_ext((((hw >> 12) & 1u) << 5) | ((hw >> 2) & 0x1Fu), 6u);
                if (rd != 0u) {
                    if (hazard3 && cpu->last_load_rd == rd) cyc += 1u;
                    cpu->x[rd] += (uint32_t)imm;
                }
                break;
            }
            case 1u: { /* C.JAL */
                cpu->x[1] = next_pc;
                next_pc = (uint32_t)meta.target;
                if (hazard3) cyc = 2u;
                if (qkv2) cyc += 1u + qk_fetch_extra(cpu, next_pc);
                break;
            }
            case 2u: { /* C.LI */
                if (!rv_reg_ok(cpu, rd)) goto illegal;
                int32_t imm = sign_ext((((hw >> 12) & 1u) << 5) | ((hw >> 2) & 0x1Fu), 6u);
                if (rd != 0u) cpu->x[rd] = (uint32_t)imm;
                break;
            }
            case 3u: { /* C.ADDI16SP / C.LUI */
                if (!rv_reg_ok(cpu, rd)) goto illegal;
                if (rd == 2u) {
                    uint32_t imm = (((hw >> 12) & 1u) << 9) | (((hw >> 3) & 3u) << 7) | (((hw >> 5) & 1u) << 6) | (((hw >> 2) & 1u) << 5) |
                                   (((hw >> 6) & 1u) << 4);
                    if (!imm) goto illegal;
                    if (hazard3 && cpu->last_load_rd == 2u) cyc += 1u;
                    cpu->x[2] += (uint32_t)sign_ext(imm, 10u);
                } else {
                    uint32_t nzimm = (((hw >> 12) & 1u) << 17) | (((hw >> 2) & 0x1Fu) << 12);
                    if (!nzimm) goto illegal;
                    if (rd != 0u) cpu->x[rd] = (uint32_t)sign_ext(nzimm, 18u);
                }
                break;
            }
            case 4u: { /* C.SRLI / C.SRAI / C.ANDI / C.SUB / C.XOR / C.OR / C.AND / Zcb */
                uint32_t op = (hw >> 10) & 3u;
                uint32_t rd_p = 8u + ((hw >> 7) & 7u);
                if (op == 0u || op == 1u) {            /* C.SRLI / C.SRAI */
                    if ((hw >> 12) & 1u) goto illegal; /* shamt[5] must be 0 in RV32 */
                    uint32_t shamt = (hw >> 2) & 0x1Fu;
                    if (hazard3 && cpu->last_load_rd == rd_p) cyc += 1u;
                    cpu->x[rd_p] = (op == 0u) ? (cpu->x[rd_p] >> shamt) : (uint32_t)((int32_t)cpu->x[rd_p] >> shamt);
                } else if (op == 2u) { /* C.ANDI */
                    int32_t imm = sign_ext((((hw >> 12) & 1u) << 5) | ((hw >> 2) & 0x1Fu), 6u);
                    if (hazard3 && cpu->last_load_rd == rd_p) cyc += 1u;
                    cpu->x[rd_p] &= (uint32_t)imm;
                } else {
                    uint32_t rs2_p = 8u + ((hw >> 2) & 7u);
                    uint32_t bit12 = (hw >> 12) & 1u;
                    uint32_t f2 = (hw >> 5) & 3u;
                    if (!bit12) {
                        if (hazard3 && (cpu->last_load_rd == rd_p || cpu->last_load_rd == rs2_p)) cyc += 1u;
                        if (f2 == 0u)
                            cpu->x[rd_p] -= cpu->x[rs2_p];
                        else if (f2 == 1u)
                            cpu->x[rd_p] ^= cpu->x[rs2_p];
                        else if (f2 == 2u)
                            cpu->x[rd_p] |= cpu->x[rs2_p];
                        else
                            cpu->x[rd_p] &= cpu->x[rs2_p];
                    } else {
                        if (!rv_has(cpu, EMU_RISCV_FEATURE_ZCB)) goto illegal;
                        if (f2 == 2u) { /* C.MUL */
                            if (!rv_has(cpu, EMU_RISCV_FEATURE_M)) goto illegal;
                            if (hazard3 && (cpu->last_load_rd == rd_p || cpu->last_load_rd == rs2_p)) cyc += 1u;
                            cpu->x[rd_p] *= cpu->x[rs2_p];
                        } else if (f2 == 3u) {
                            uint32_t sub = (hw >> 2) & 7u;
                            if (hazard3 && cpu->last_load_rd == rd_p) cyc += 1u;
                            if (sub == 0u)
                                cpu->x[rd_p] &= 0xFFu; /* C.ZEXT.B */
                            else if (sub == 1u)
                                cpu->x[rd_p] = (uint32_t)sign_ext(cpu->x[rd_p], 8u); /* C.SEXT.B */
                            else if (sub == 2u)
                                cpu->x[rd_p] &= 0xFFFFu; /* C.ZEXT.H */
                            else if (sub == 3u)
                                cpu->x[rd_p] = (uint32_t)sign_ext(cpu->x[rd_p], 16u); /* C.SEXT.H */
                            else if (sub == 5u)
                                cpu->x[rd_p] = ~cpu->x[rd_p]; /* C.NOT */
                            else
                                goto illegal;
                        } else {
                            goto illegal;
                        }
                    }
                }
                break;
            }
            case 5u: { /* C.J */
                next_pc = (uint32_t)meta.target;
                if (hazard3) cyc = 2u;
                if (qkv2) cyc += 1u + qk_fetch_extra(cpu, next_pc);
                break;
            }
            case 6u:
            case 7u: { /* C.BEQZ / C.BNEZ */
                uint32_t rs1_p = 8u + ((hw >> 7) & 7u);
                if (hazard3 && cpu->last_load_rd == rs1_p) cyc += 1u;
                int taken = (funct3 == 6u) ? (cpu->x[rs1_p] == 0u) : (cpu->x[rs1_p] != 0u);
                if (taken) {
                    next_pc = (uint32_t)meta.target;
                    if (hazard3) cyc += 1u;
                    if (qkv2) cyc += 1u + qk_fetch_extra(cpu, next_pc);
                    else if (rv_is_qingke_v4c(cpu)) cyc += 1u;
                }
                break;
            }
            default: goto illegal;
        }
    } else if (q == 2u) {
        uint32_t rd = (hw >> 7) & 0x1Fu;
        uint32_t rs2 = (hw >> 2) & 0x1Fu;
        switch (funct3) {
            case 0u: { /* C.SLLI */
                if (!rv_reg_ok(cpu, rd)) goto illegal;
                if ((hw >> 12) & 1u) goto illegal;
                uint32_t shamt = (hw >> 2) & 0x1Fu;
                if (rd != 0u) {
                    if (hazard3 && cpu->last_load_rd == rd) cyc += 1u;
                    cpu->x[rd] <<= shamt;
                }
                break;
            }
            case 1u: { /* XW: C.LHU rd', uimm(rs1') */
                if (!rv_has(cpu, EMU_RISCV_FEATURE_XW)) goto illegal;
                uint32_t rd_p = 8u + ((hw >> 2) & 7u);
                uint32_t rs1_p = 8u + ((hw >> 7) & 7u);
                uint32_t uimm = (((hw >> 5) & 1u) << 1) | (((hw >> 6) & 1u) << 2) | (((hw >> 10) & 1u) << 3) | (((hw >> 11) & 1u) << 4) |
                                (((hw >> 12) & 1u) << 5);
                uint32_t addr = cpu->x[rs1_p] + uimm;
                if (addr & 1u) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                    return;
                }
                uint32_t val = 0u;
                if (rv_mem_read(cpu, addr, 2u, &val) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                cyc += qk_data_extra(cpu, addr);
                cpu->x[rd_p] = val & 0xFFFFu;
                new_load_rd = rd_p;
                break;
            }
            case 2u: { /* C.LWSP */
                if (rd == 0u || !rv_reg_ok(cpu, rd)) goto illegal;
                uint32_t uimm = (((hw >> 4) & 7u) << 2) | (((hw >> 12) & 1u) << 5) | (((hw >> 2) & 3u) << 6);
                uint32_t addr = cpu->x[2] + uimm;
                if (addr & 3u) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                    return;
                }
                uint32_t val = 0;
                if (rv_mem_read(cpu, addr, 4u, &val) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                if (hazard3 && cpu->last_load_rd == 2u) cyc += 1u;
                cyc += qk_data_extra(cpu, addr);
                cpu->x[rd] = val;
                new_load_rd = rd;
                break;
            }
            case 3u: { /* C.FLWSP (RV32FC) */
                if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK)) goto illegal;
                uint32_t uimm = (((hw >> 4) & 7u) << 2) | (((hw >> 12) & 1u) << 5) | (((hw >> 2) & 3u) << 6);
                uint32_t addr = cpu->x[2] + uimm;
                if (addr & 3u) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                    return;
                }
                uint32_t val = 0;
                if (rv_mem_read(cpu, addr, 4u, &val) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                cpu->f[rd] = val;
                cpu->mstatus |= RV_MSTATUS_FS_MASK;
                break;
            }
            case 4u: { /* C.JR / C.MV / C.EBREAK / C.JALR / C.ADD */
                uint32_t bit12 = (hw >> 12) & 1u;
                if (!bit12) {
                    if (rs2 == 0u) { /* C.JR */
                        if (rd == 0u || !rv_reg_ok(cpu, rd)) goto illegal;
                        if (hazard3 && cpu->last_load_rd == rd) cyc += 1u;
                        next_pc = cpu->x[rd] & ~1u;
                        if (hazard3) cyc += 1u;
                        if (qkv2) cyc += 1u + qk_fetch_extra(cpu, next_pc);
                    } else { /* C.MV */
                        if (!rv_reg_ok(cpu, rd) || !rv_reg_ok(cpu, rs2)) goto illegal;
                        if (hazard3 && cpu->last_load_rd == rs2) cyc += 1u;
                        if (rd != 0u) cpu->x[rd] = cpu->x[rs2];
                    }
                } else {
                    if (rd == 0u && rs2 == 0u) { /* C.EBREAK */
                        rv_take_trap(cpu, RV_CAUSE_BREAKPOINT, pc, 0, pc, event);
                        return;
                    } else if (rs2 == 0u) { /* C.JALR */
                        if (!rv_reg_ok(cpu, rd)) goto illegal;
                        if (hazard3 && cpu->last_load_rd == rd) cyc += 1u;
                        uint32_t target = cpu->x[rd] & ~1u;
                        cpu->x[1] = next_pc;
                        next_pc = target;
                        if (hazard3) cyc += 1u;
                        if (qkv2) cyc += 1u + qk_fetch_extra(cpu, next_pc);
                    } else { /* C.ADD */
                        if (!rv_reg_ok(cpu, rd) || !rv_reg_ok(cpu, rs2)) goto illegal;
                        if (hazard3 && (cpu->last_load_rd == rd || cpu->last_load_rd == rs2)) cyc += 1u;
                        if (rd != 0u) cpu->x[rd] += cpu->x[rs2];
                    }
                }
                break;
            }
            case 5u: { /* XW: C.SH rs2', uimm(rs1') or Zcmp */
                if (rv_has(cpu, EMU_RISCV_FEATURE_XW)) {
                    uint32_t rs2_p = 8u + ((hw >> 2) & 7u);
                    uint32_t rs1_p = 8u + ((hw >> 7) & 7u);
                    uint32_t uimm = (((hw >> 5) & 1u) << 1) | (((hw >> 6) & 1u) << 2) | (((hw >> 10) & 1u) << 3) |
                                    (((hw >> 11) & 1u) << 4) | (((hw >> 12) & 1u) << 5);
                    uint32_t addr = cpu->x[rs1_p] + uimm;
                    if (addr & 1u) {
                        rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                        return;
                    }
                    if (rv_mem_write(cpu, addr, 2u, cpu->x[rs2_p] & 0xFFFFu) != EMU_OK) {
                        rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                        return;
                    }
                    cyc += qk_data_extra(cpu, addr);
                    break;
                }
                if (!rv_has(cpu, EMU_RISCV_FEATURE_ZCMP)) goto illegal;
                if ((hw & 0xFC63u) == 0xAC22u) { /* CM.MVSA01 */
                    uint32_t s1 = zcmp_sreg_map[(hw >> 7) & 7u];
                    uint32_t s2 = zcmp_sreg_map[(hw >> 2) & 7u];
                    if (s1 == s2) goto illegal;
                    cpu->x[s1] = cpu->x[10];
                    cpu->x[s2] = cpu->x[11];
                    cyc = hazard3 ? 2u : 1u;
                } else if ((hw & 0xFC63u) == 0xAC62u) { /* CM.MVA01S */
                    uint32_t s1 = zcmp_sreg_map[(hw >> 7) & 7u];
                    uint32_t s2 = zcmp_sreg_map[(hw >> 2) & 7u];
                    cpu->x[10] = cpu->x[s1];
                    cpu->x[11] = cpu->x[s2];
                    cyc = hazard3 ? 2u : 1u;
                } else if ((hw & 0xF803u) == 0xB802u) {
                    uint32_t sub = (hw >> 8) & 7u;
                    uint32_t rlist = (hw >> 4) & 0xFu;
                    uint8_t regs[13];
                    uint32_t adj = 0u;
                    unsigned n = zcmp_decode_rlist(rlist, (hw >> 2) & 3u, regs, &adj);
                    if (!n || (sub != 0u && sub != 2u && sub != 4u && sub != 6u)) goto illegal;
                    if (sub == 0u) { /* CM.PUSH */
                        uint32_t addr = cpu->x[2];
                        for (int i = (int)n - 1; i >= 0; --i) {
                            addr -= 4u;
                            if (addr & 3u) {
                                rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                                return;
                            }
                            if (rv_mem_write(cpu, addr, 4u, cpu->x[regs[i]]) != EMU_OK) {
                                rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                                return;
                            }
                        }
                        cpu->x[2] -= adj;
                        cyc = n;
                    } else { /* CM.POP / CM.POPRETZ / CM.POPRET */
                        uint32_t addr = cpu->x[2] + adj;
                        uint32_t loaded[13];
                        for (int i = (int)n - 1; i >= 0; --i) {
                            addr -= 4u;
                            if (addr & 3u) {
                                rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                                return;
                            }
                            if (rv_mem_read(cpu, addr, 4u, &loaded[i]) != EMU_OK) {
                                rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                                return;
                            }
                        }
                        for (unsigned i = 0; i < n; ++i) cpu->x[regs[i]] = loaded[i];
                        cpu->x[2] += adj;
                        if (sub == 4u) cpu->x[10] = 0u; /* CM.POPRETZ */
                        if (sub == 4u || sub == 6u) {
                            next_pc = cpu->x[1] & ~1u;
                            cyc = n + (hazard3 ? 2u : 1u);
                        } else {
                            cyc = n;
                        }
                    }
                } else {
                    goto illegal;
                }
                break;
            }
            case 6u: { /* C.SWSP */
                if (!rv_reg_ok(cpu, rs2)) goto illegal;
                uint32_t uimm = (((hw >> 9) & 0xFu) << 2) | (((hw >> 7) & 3u) << 6);
                uint32_t addr = cpu->x[2] + uimm;
                if (addr & 3u) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                    return;
                }
                if (rv_mem_write(cpu, addr, 4u, cpu->x[rs2]) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                if (hazard3 && cpu->last_load_rd == 2u) cyc += 1u;
                cyc += qk_data_extra(cpu, addr);
                break;
            }
            case 7u: { /* C.FSWSP (RV32FC) */
                if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK)) goto illegal;
                uint32_t uimm = (((hw >> 9) & 0xFu) << 2) | (((hw >> 7) & 3u) << 6);
                uint32_t addr = cpu->x[2] + uimm;
                if (addr & 3u) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                    return;
                }
                if (rv_mem_write(cpu, addr, 4u, cpu->f[rs2]) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                break;
            }
            default: goto illegal;
        }
    } else {
        goto illegal;
    }

    cpu->x[0] = 0u;
    cpu->pc = next_pc;
    cpu->last_load_rd = new_load_rd;
    if (!(cpu->mcountinhibit & 1u)) cpu->mcycle += cyc;
    if (!(cpu->mcountinhibit & 4u)) cpu->minstret += 1u;
    if (rv_is_esp32c3(cpu) && (cpu->esp_mpcmr & 1u)) cpu->esp_mpccr += (cpu->esp_mpcer & 2u) ? 1u : cyc;

    event->address = pc;
    event->next_address = next_pc;
    event->length = 2u;
    event->cycles = cyc;
    event->outcome = EMU_INSN;
    event->insn_class = meta.kind;
    event->mem_ops = meta.mem_ops;
    event->flags = (uint16_t)meta.flags;
    return;

illegal:
    rv_take_trap(cpu, RV_CAUSE_ILLEGAL_INSN, hw, 0, pc, event);
}

/* ── Standard (32-bit) instruction execution ──────────────────────────── */

static void rv_exec_32(emu_riscv_cpu_t *cpu, uint32_t pc, uint32_t insn, emu_execution_event_t *event) {
    uint32_t opcode = insn & 0x7Fu;
    uint32_t rd = (insn >> 7) & 0x1Fu;
    uint32_t funct3 = (insn >> 12) & 7u;
    uint32_t rs1 = (insn >> 15) & 0x1Fu;
    uint32_t rs2 = (insn >> 20) & 0x1Fu;
    uint32_t funct7 = (insn >> 25) & 0x7Fu;
    uint32_t next_pc = pc + 4u;
    uint32_t cyc = 1u + qk_fetch_extra(cpu, pc);
    uint32_t new_load_rd = 0u;
    int hazard3 = rv_is_hazard3(cpu);
    int qkv2 = rv_is_qingke_v2a(cpu);
    emu_insn_meta_t meta;
    memset(&meta, 0, sizeof(meta));
    rv_classify_32(pc, insn, cpu->config.features, hazard3, &meta);

    switch (opcode) {
        case 0x37u: /* LUI */
            if (!rv_reg_ok(cpu, rd)) goto illegal;
            if (rd) cpu->x[rd] = insn & 0xFFFFF000u;
            break;

        case 0x17u: /* AUIPC */
            if (!rv_reg_ok(cpu, rd)) goto illegal;
            if (rd) cpu->x[rd] = pc + (insn & 0xFFFFF000u);
            break;

        case 0x6Fu: { /* JAL */
            if (!rv_reg_ok(cpu, rd)) goto illegal;
            uint32_t target = (uint32_t)meta.target;
            if (!rv_has(cpu, EMU_RISCV_FEATURE_C) && (target & 3u)) {
                rv_take_trap(cpu, RV_CAUSE_INSN_MISALIGNED, target, 0, pc, event);
                return;
            }
            if (rd) cpu->x[rd] = next_pc;
            next_pc = target;
            if (hazard3) cyc = 2u;
            if (qkv2) cyc += 1u + qk_fetch_extra(cpu, next_pc);
            break;
        }

        case 0x67u: { /* JALR */
            if (funct3 != 0u || !rv_reg_ok(cpu, rd) || !rv_reg_ok(cpu, rs1)) goto illegal;
            if (hazard3 && cpu->last_load_rd == rs1 && rs1) cyc += 1u;
            int32_t imm = sign_ext(insn >> 20, 12u);
            uint32_t target = (cpu->x[rs1] + (uint32_t)imm) & ~1u;
            if (!rv_has(cpu, EMU_RISCV_FEATURE_C) && (target & 3u)) {
                rv_take_trap(cpu, RV_CAUSE_INSN_MISALIGNED, target, 0, pc, event);
                return;
            }
            if (rd) cpu->x[rd] = next_pc;
            next_pc = target;
            if (hazard3) cyc += 1u;
            if (qkv2) cyc += 1u + qk_fetch_extra(cpu, next_pc);
            break;
        }

        case 0x63u: { /* BRANCH */
            if (!rv_reg_ok(cpu, rs1) || !rv_reg_ok(cpu, rs2)) goto illegal;
            if (hazard3 && ((cpu->last_load_rd == rs1 && rs1) || (cpu->last_load_rd == rs2 && rs2))) cyc += 1u;
            uint32_t a = cpu->x[rs1], b = cpu->x[rs2];
            int taken = 0;
            switch (funct3) {
                case 0u: taken = (a == b); break;
                case 1u: taken = (a != b); break;
                case 4u: taken = ((int32_t)a < (int32_t)b); break;
                case 5u: taken = ((int32_t)a >= (int32_t)b); break;
                case 6u: taken = (a < b); break;
                case 7u: taken = (a >= b); break;
                default: goto illegal;
            }
            if (taken) {
                uint32_t target = (uint32_t)meta.target;
                if (!rv_has(cpu, EMU_RISCV_FEATURE_C) && (target & 3u)) {
                    rv_take_trap(cpu, RV_CAUSE_INSN_MISALIGNED, target, 0, pc, event);
                    return;
                }
                next_pc = target;
                if (hazard3) cyc += 2u;
                if (qkv2) {
                    uint32_t wait = qk_fetch_extra(cpu, next_pc);
                    /* V2A 32-bit backwards branches refill across a word boundary
                       for halfword-offset targets. Other transfers retain their estimates. */
                    if (target < pc && wait <= 1u)
                        cyc += 2u + ((target & 2u) ? 1u + wait : 0u);
                    else
                        cyc += 1u + wait;
                } else if (rv_is_qingke_v4c(cpu)) {
                    cyc += 1u;
                }
            }
            break;
        }

        case 0x03u: { /* LOAD */
            if (!rv_reg_ok(cpu, rd) || !rv_reg_ok(cpu, rs1)) goto illegal;
            if (hazard3 && cpu->last_load_rd == rs1 && rs1) cyc += 1u;
            uint32_t addr = cpu->x[rs1] + (uint32_t)sign_ext(insn >> 20, 12u);
            unsigned width = (funct3 == 0u || funct3 == 4u) ? 1u : (funct3 == 1u || funct3 == 5u) ? 2u : funct3 == 2u ? 4u : 0u;
            if (!width) goto illegal;
            if (addr & (width - 1u)) {
                rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                return;
            }
            uint32_t val = 0;
            if (rv_mem_read(cpu, addr, width, &val) != EMU_OK) {
                rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                return;
            }
            cyc += qk_data_extra(cpu, addr);
            if (qkv2 && width == 4u) {
                /* The counter read and SRAM LW each take at least two ticks.
                   SRAM execution at a halfword offset also competes for fetch. */
                unsigned data_sram = addr >= 0x20000000u && addr < 0x40000000u;
                if ((data_sram || addr == 0xe000f008u) && cyc < 2u) cyc = 2u;
                if (data_sram && pc >= 0x20000000u && pc < 0x40000000u && (pc & 2u)) ++cyc;
            }
            if (rd) {
                if (funct3 == 0u)
                    cpu->x[rd] = (uint32_t)sign_ext(val, 8u);
                else if (funct3 == 1u)
                    cpu->x[rd] = (uint32_t)sign_ext(val, 16u);
                else if (funct3 == 2u)
                    cpu->x[rd] = val;
                else if (funct3 == 4u)
                    cpu->x[rd] = val & 0xFFu;
                else
                    cpu->x[rd] = val & 0xFFFFu;
                new_load_rd = rd;
            }
            break;
        }

        case 0x23u: { /* STORE */
            if (!rv_reg_ok(cpu, rs1) || !rv_reg_ok(cpu, rs2)) goto illegal;
            if (hazard3 && cpu->last_load_rd == rs1 && rs1) cyc += 1u;
            int32_t imm = sign_ext(((insn >> 25) << 5) | ((insn >> 7) & 0x1Fu), 12u);
            uint32_t addr = cpu->x[rs1] + (uint32_t)imm;
            unsigned width = funct3 == 0u ? 1u : funct3 == 1u ? 2u : funct3 == 2u ? 4u : 0u;
            if (!width) goto illegal;
            if (addr & (width - 1u)) {
                rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                return;
            }
            if (rv_mem_write(cpu, addr, width, cpu->x[rs2]) != EMU_OK) {
                rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                return;
            }
            cyc += qk_data_extra(cpu, addr);
            break;
        }

        case 0x13u: { /* OP-IMM + Zbb/Zbs/Zbkb immediate ops */
            if (!rv_reg_ok(cpu, rd) || !rv_reg_ok(cpu, rs1)) goto illegal;
            if (hazard3 && cpu->last_load_rd == rs1 && rs1) cyc += 1u;
            uint32_t a = cpu->x[rs1];
            int32_t imm = sign_ext(insn >> 20, 12u);
            uint32_t shamt = rs2;
            uint32_t res = 0u;
            switch (funct3) {
                case 0u: res = a + (uint32_t)imm; break;             /* ADDI */
                case 2u: res = ((int32_t)a < imm) ? 1u : 0u; break;  /* SLTI */
                case 3u: res = (a < (uint32_t)imm) ? 1u : 0u; break; /* SLTIU */
                case 4u: res = a ^ (uint32_t)imm; break;             /* XORI */
                case 6u: res = a | (uint32_t)imm; break;             /* ORI */
                case 7u: res = a & (uint32_t)imm; break;             /* ANDI */
                case 1u:
                    if (funct7 == 0x00u)
                        res = a << shamt; /* SLLI */
                    else if (funct7 == 0x14u && rv_has(cpu, EMU_RISCV_FEATURE_ZBS))
                        res = a | (1u << shamt); /* BSETI */
                    else if (funct7 == 0x24u && rv_has(cpu, EMU_RISCV_FEATURE_ZBS))
                        res = a & ~(1u << shamt); /* BCLRI */
                    else if (funct7 == 0x34u && rv_has(cpu, EMU_RISCV_FEATURE_ZBS))
                        res = a ^ (1u << shamt); /* BINVI */
                    else if (funct7 == 0x30u && rv_has(cpu, EMU_RISCV_FEATURE_ZBB)) {
                        if (rs2 == 0u)
                            res = rv_clz32(a); /* CLZ */
                        else if (rs2 == 1u)
                            res = rv_ctz32(a); /* CTZ */
                        else if (rs2 == 2u)
                            res = rv_cpop32(a); /* CPOP */
                        else if (rs2 == 4u)
                            res = (uint32_t)sign_ext(a, 8u); /* SEXT.B */
                        else if (rs2 == 5u)
                            res = (uint32_t)sign_ext(a, 16u); /* SEXT.H */
                        else
                            goto illegal;
                    } else if (funct7 == 0x04u && rs2 == 0x0Fu && rv_has(cpu, EMU_RISCV_FEATURE_ZBKB))
                        res = rv_zip(a); /* ZIP */
                    else
                        goto illegal;
                    break;
                case 5u:
                    if (funct7 == 0x00u)
                        res = a >> shamt; /* SRLI */
                    else if (funct7 == 0x20u)
                        res = (uint32_t)((int32_t)a >> shamt); /* SRAI */
                    else if (funct7 == 0x30u && (rv_has(cpu, EMU_RISCV_FEATURE_ZBB) || rv_has(cpu, EMU_RISCV_FEATURE_ZBKB)))
                        res = rv_ror32(a, shamt); /* RORI */
                    else if (funct7 == 0x24u && rv_has(cpu, EMU_RISCV_FEATURE_ZBS))
                        res = (a >> shamt) & 1u; /* BEXTI */
                    else if (insn >> 20 == 0x287u && rv_has(cpu, EMU_RISCV_FEATURE_ZBB))
                        res = rv_orc_b(a); /* ORC.B */
                    else if (insn >> 20 == 0x698u && (rv_has(cpu, EMU_RISCV_FEATURE_ZBB) || rv_has(cpu, EMU_RISCV_FEATURE_ZBKB)))
                        res = rv_rev8(a); /* REV8 */
                    else if (insn >> 20 == 0x687u && rv_has(cpu, EMU_RISCV_FEATURE_ZBKB))
                        res = rv_brev8(a); /* BREV8 */
                    else if (funct7 == 0x04u && rs2 == 0x0Fu && rv_has(cpu, EMU_RISCV_FEATURE_ZBKB))
                        res = rv_unzip(a); /* UNZIP */
                    else
                        goto illegal;
                    break;
                default: goto illegal;
            }
            if (rd) cpu->x[rd] = res;
            break;
        }

        case 0x33u: { /* OP + M + Zba/Zbb/Zbs/Zbkb + Xh3power hints */
            if (!rv_reg_ok(cpu, rd) || !rv_reg_ok(cpu, rs1) || !rv_reg_ok(cpu, rs2)) goto illegal;
            /* Hazard3 Xh3power hints: h3.block = slt x0, x0, x0; h3.unblock = slt x0, x0, x1 */
            if (rd == 0u && funct3 == 2u && funct7 == 0x00u && rs1 == 0u && rv_has(cpu, EMU_RISCV_FEATURE_XH3POWER)) {
                if (rs2 == 0u) { /* h3.block */
                    if (cpu->h3_event_flag) {
                        cpu->h3_event_flag = 0u;
                    } else if (!(cpu->mip & cpu->mie)) {
                        cpu->run_state = EMU_SLEEPING;
                    }
                    break;
                }
                if (rs2 == 1u) { /* h3.unblock */
                    cpu->h3_event_flag = 1u;
                    break;
                }
            }
            if (hazard3 && ((cpu->last_load_rd == rs1 && rs1) || (cpu->last_load_rd == rs2 && rs2))) cyc += 1u;
            uint32_t a = cpu->x[rs1], b = cpu->x[rs2], res = 0u;
            if (funct7 == 0x00u) {
                switch (funct3) {
                    case 0u: res = a + b; break;
                    case 1u: res = a << (b & 31u); break;
                    case 2u: res = ((int32_t)a < (int32_t)b) ? 1u : 0u; break;
                    case 3u: res = (a < b) ? 1u : 0u; break;
                    case 4u: res = a ^ b; break;
                    case 5u: res = a >> (b & 31u); break;
                    case 6u: res = a | b; break;
                    case 7u: res = a & b; break;
                }
            } else if (funct7 == 0x20u) {
                if (funct3 == 0u)
                    res = a - b;
                else if (funct3 == 5u)
                    res = (uint32_t)((int32_t)a >> (b & 31u));
                else if (funct3 == 4u && (rv_has(cpu, EMU_RISCV_FEATURE_ZBB) || rv_has(cpu, EMU_RISCV_FEATURE_ZBKB)))
                    res = ~(a ^ b); /* XNOR */
                else if (funct3 == 6u && (rv_has(cpu, EMU_RISCV_FEATURE_ZBB) || rv_has(cpu, EMU_RISCV_FEATURE_ZBKB)))
                    res = a | ~b; /* ORN */
                else if (funct3 == 7u && (rv_has(cpu, EMU_RISCV_FEATURE_ZBB) || rv_has(cpu, EMU_RISCV_FEATURE_ZBKB)))
                    res = a & ~b; /* ANDN */
                else
                    goto illegal;
            } else if (funct7 == 0x01u) { /* M extension */
                if (!rv_has(cpu, EMU_RISCV_FEATURE_M)) goto illegal;
                switch (funct3) {
                    case 0u: res = a * b; break;                                                          /* MUL */
                    case 1u: res = (uint32_t)(((int64_t)(int32_t)a * (int64_t)(int32_t)b) >> 32); break;  /* MULH */
                    case 2u: res = (uint32_t)(((int64_t)(int32_t)a * (int64_t)(uint64_t)b) >> 32); break; /* MULHSU */
                    case 3u: res = (uint32_t)(((uint64_t)a * (uint64_t)b) >> 32); break;                  /* MULHU */
                    case 4u:                                                                              /* DIV */
                        cyc += rv_div_cycles(cpu, a, b, 1) - 1u;
                        if (b == 0u)
                            res = 0xFFFFFFFFu;
                        else if (a == 0x80000000u && b == 0xFFFFFFFFu)
                            res = 0x80000000u;
                        else
                            res = (uint32_t)((int32_t)a / (int32_t)b);
                        break;
                    case 5u: /* DIVU */
                        cyc += rv_div_cycles(cpu, a, b, 0) - 1u;
                        res = (b == 0u) ? 0xFFFFFFFFu : (a / b);
                        break;
                    case 6u: /* REM */
                        cyc += rv_div_cycles(cpu, a, b, 1) - 1u;
                        if (b == 0u)
                            res = a;
                        else if (a == 0x80000000u && b == 0xFFFFFFFFu)
                            res = 0u;
                        else
                            res = (uint32_t)((int32_t)a % (int32_t)b);
                        break;
                    case 7u: /* REMU */
                        cyc += rv_div_cycles(cpu, a, b, 0) - 1u;
                        res = (b == 0u) ? a : (a % b);
                        break;
                }
            } else if (funct7 == 0x10u && rv_has(cpu, EMU_RISCV_FEATURE_ZBA)) {
                if (funct3 == 2u)
                    res = (a << 1) + b; /* SH1ADD */
                else if (funct3 == 4u)
                    res = (a << 2) + b; /* SH2ADD */
                else if (funct3 == 6u)
                    res = (a << 3) + b; /* SH3ADD */
                else
                    goto illegal;
            } else if (funct7 == 0x05u && rv_has(cpu, EMU_RISCV_FEATURE_ZBB)) {
                if (funct3 == 4u)
                    res = ((int32_t)a < (int32_t)b) ? a : b; /* MIN */
                else if (funct3 == 5u)
                    res = (a < b) ? a : b; /* MINU */
                else if (funct3 == 6u)
                    res = ((int32_t)a > (int32_t)b) ? a : b; /* MAX */
                else if (funct3 == 7u)
                    res = (a > b) ? a : b; /* MAXU */
                else
                    goto illegal;
            } else if (funct7 == 0x30u && (rv_has(cpu, EMU_RISCV_FEATURE_ZBB) || rv_has(cpu, EMU_RISCV_FEATURE_ZBKB))) {
                if (funct3 == 1u)
                    res = rv_rol32(a, b); /* ROL */
                else if (funct3 == 5u)
                    res = rv_ror32(a, b); /* ROR */
                else
                    goto illegal;
            } else if (funct7 == 0x04u) {
                if (funct3 == 4u && rs2 == 0u && rv_has(cpu, EMU_RISCV_FEATURE_ZBB))
                    res = a & 0xFFFFu; /* ZEXT.H */
                else if (funct3 == 4u && rv_has(cpu, EMU_RISCV_FEATURE_ZBKB))
                    res = (a & 0xFFFFu) | ((b & 0xFFFFu) << 16); /* PACK */
                else if (funct3 == 7u && rv_has(cpu, EMU_RISCV_FEATURE_ZBKB))
                    res = (a & 0xFFu) | ((b & 0xFFu) << 8); /* PACKH */
                else
                    goto illegal;
            } else if (funct7 == 0x14u && funct3 == 1u && rv_has(cpu, EMU_RISCV_FEATURE_ZBS)) {
                res = a | (1u << (b & 31u)); /* BSET */
            } else if (funct7 == 0x24u && funct3 == 1u && rv_has(cpu, EMU_RISCV_FEATURE_ZBS)) {
                res = a & ~(1u << (b & 31u)); /* BCLR */
            } else if (funct7 == 0x34u && funct3 == 1u && rv_has(cpu, EMU_RISCV_FEATURE_ZBS)) {
                res = a ^ (1u << (b & 31u)); /* BINV */
            } else if (funct7 == 0x24u && funct3 == 5u && rv_has(cpu, EMU_RISCV_FEATURE_ZBS)) {
                res = (a >> (b & 31u)) & 1u; /* BEXT */
            } else {
                goto illegal;
            }
            if (rd) cpu->x[rd] = res;
            break;
        }

        case 0x0Fu: /* FENCE / FENCE.I */
            if (funct3 == 0u) {
                /* FENCE: architectural no-op in sequentially consistent single-step model */
            } else if (funct3 == 1u) {
                if (!rv_has(cpu, EMU_RISCV_FEATURE_ZIFENCEI)) goto illegal;
            } else {
                goto illegal;
            }
            break;

        case 0x2Fu: { /* A extension: LR.W / SC.W / AMO*.W */
            if (!rv_has(cpu, EMU_RISCV_FEATURE_A) || funct3 != 2u || !rv_reg_ok(cpu, rd) || !rv_reg_ok(cpu, rs1) || !rv_reg_ok(cpu, rs2))
                goto illegal;
            if (hazard3 && cpu->last_load_rd == rs1 && rs1) cyc += 1u;
            uint32_t addr = cpu->x[rs1];
            uint32_t f5 = funct7 >> 2;
            if (addr & 3u) {
                rv_take_trap(cpu, f5 == 0x02u ? RV_CAUSE_LOAD_MISALIGNED : RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                return;
            }
            if (f5 == 0x02u) { /* LR.W */
                if (rs2 != 0u) goto illegal;
                uint32_t val = 0;
                if (rv_mem_read(cpu, addr, 4u, &val) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                cpu->lr_valid = 1u;
                cpu->lr_addr = addr;
                if (rd) {
                    cpu->x[rd] = val;
                    new_load_rd = rd;
                }
                if (hazard3) cyc += 1u;
            } else if (f5 == 0x03u) { /* SC.W */
                if (cpu->lr_valid && cpu->lr_addr == addr) {
                    if (rv_mem_write(cpu, addr, 4u, cpu->x[rs2]) != EMU_OK) {
                        cpu->lr_valid = 0u;
                        rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                        return;
                    }
                    cpu->lr_valid = 0u;
                    if (rd) cpu->x[rd] = 0u;
                } else {
                    cpu->lr_valid = 0u;
                    if (rd) cpu->x[rd] = 1u;
                }
                if (hazard3) cyc += 1u;
            } else {
                uint32_t old_val = 0;
                if (rv_mem_read(cpu, addr, 4u, &old_val) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                uint32_t b = cpu->x[rs2], new_val = 0u;
                switch (f5) {
                    case 0x01u: new_val = b; break;                                             /* AMOSWAP.W */
                    case 0x00u: new_val = old_val + b; break;                                   /* AMOADD.W */
                    case 0x04u: new_val = old_val ^ b; break;                                   /* AMOXOR.W */
                    case 0x0Cu: new_val = old_val & b; break;                                   /* AMOAND.W */
                    case 0x08u: new_val = old_val | b; break;                                   /* AMOOR.W */
                    case 0x10u: new_val = ((int32_t)old_val < (int32_t)b) ? old_val : b; break; /* AMOMIN.W */
                    case 0x14u: new_val = ((int32_t)old_val > (int32_t)b) ? old_val : b; break; /* AMOMAX.W */
                    case 0x18u: new_val = (old_val < b) ? old_val : b; break;                   /* AMOMINU.W */
                    case 0x1Cu: new_val = (old_val > b) ? old_val : b; break;                   /* AMOMAXU.W */
                    default: goto illegal;
                }
                if (rv_mem_write(cpu, addr, 4u, new_val) != EMU_OK) {
                    rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                    return;
                }
                if (rd) {
                    cpu->x[rd] = old_val;
                    new_load_rd = rd;
                }
                cyc = hazard3 ? 4u : 2u;
            }
            break;
        }

        case 0x0Bu: { /* Hazard3 Xh3bextm custom-0 */
            if (!rv_has(cpu, EMU_RISCV_FEATURE_XH3BEXTM)) goto illegal;
            if ((insn & 0xE2000000u) != 0u) goto illegal;
            uint32_t width = ((insn >> 26) & 7u) + 1u;
            uint32_t mask = (1u << width) - 1u;
            if (funct3 == 0u) { /* h3.bextm rd, rs1, rs2, width */
                uint32_t sh = cpu->x[rs2] & 31u;
                if (rd) cpu->x[rd] = (cpu->x[rs1] >> sh) & mask;
            } else if (funct3 == 4u) { /* h3.bextmi rd, rs1, shamt, width */
                uint32_t sh = rs2 & 31u;
                if (rd) cpu->x[rd] = (cpu->x[rs1] >> sh) & mask;
            } else {
                goto illegal;
            }
            break;
        }

        case 0x07u: { /* FLW */
            if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK) || funct3 != 2u) goto illegal;
            uint32_t addr = cpu->x[rs1] + (uint32_t)sign_ext(insn >> 20, 12u);
            if (addr & 3u) {
                rv_take_trap(cpu, RV_CAUSE_LOAD_MISALIGNED, addr, 0, pc, event);
                return;
            }
            uint32_t val = 0;
            if (rv_mem_read(cpu, addr, 4u, &val) != EMU_OK) {
                rv_take_trap(cpu, RV_CAUSE_LOAD_ACCESS_FAULT, addr, 0, pc, event);
                return;
            }
            cpu->f[rd] = val;
            cpu->mstatus |= RV_MSTATUS_FS_MASK;
            break;
        }

        case 0x27u: { /* FSW */
            if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK) || funct3 != 2u) goto illegal;
            int32_t imm = sign_ext(((insn >> 25) << 5) | ((insn >> 7) & 0x1Fu), 12u);
            uint32_t addr = cpu->x[rs1] + (uint32_t)imm;
            if (addr & 3u) {
                rv_take_trap(cpu, RV_CAUSE_STORE_MISALIGNED, addr, 0, pc, event);
                return;
            }
            if (rv_mem_write(cpu, addr, 4u, cpu->f[rs2]) != EMU_OK) {
                rv_take_trap(cpu, RV_CAUSE_STORE_ACCESS_FAULT, addr, 0, pc, event);
                return;
            }
            break;
        }

        case 0x43u:
        case 0x47u:
        case 0x4Bu:
        case 0x4Fu: { /* FMADD.S / FMSUB.S / FNMSUB.S / FNMADD.S */
            if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK) || ((insn >> 25) & 3u) != 0u) goto illegal;
            if (rv_fp_setup_rm(cpu, funct3) < 0) goto illegal;
            uint32_t rs3 = insn >> 27;
            uint32_t a = cpu->f[rs1], b = cpu->f[rs2], c = cpu->f[rs3];
            if (opcode == 0x47u) c ^= 0x80000000u;
            if (opcode == 0x4Bu) a ^= 0x80000000u;
            if (opcode == 0x4Fu) {
                a ^= 0x80000000u;
                c ^= 0x80000000u;
            }
            float32_t r = f32_mulAdd((float32_t){a}, (float32_t){b}, (float32_t){c});
            cpu->f[rd] = rv_f32_canon(r.v);
            cpu->fcsr |= softfloat_exceptionFlags & 0x1Fu;
            cpu->mstatus |= RV_MSTATUS_FS_MASK;
            cyc = 2u;
            break;
        }

        case 0x53u: { /* OP-FP (RV32F) */
            if (!rv_has(cpu, EMU_RISCV_FEATURE_F) || !(cpu->mstatus & RV_MSTATUS_FS_MASK)) goto illegal;
            uint32_t a = cpu->f[rs1], b = cpu->f[rs2];
            cyc = 2u;
            switch (funct7) {
                case 0x00u: /* FADD.S */
                    if (rv_fp_setup_rm(cpu, funct3) < 0) goto illegal;
                    cpu->f[rd] = rv_f32_canon(f32_add((float32_t){a}, (float32_t){b}).v);
                    cpu->fcsr |= softfloat_exceptionFlags & 0x1Fu;
                    cpu->mstatus |= RV_MSTATUS_FS_MASK;
                    break;
                case 0x04u: /* FSUB.S */
                    if (rv_fp_setup_rm(cpu, funct3) < 0) goto illegal;
                    cpu->f[rd] = rv_f32_canon(f32_sub((float32_t){a}, (float32_t){b}).v);
                    cpu->fcsr |= softfloat_exceptionFlags & 0x1Fu;
                    cpu->mstatus |= RV_MSTATUS_FS_MASK;
                    break;
                case 0x08u: /* FMUL.S */
                    if (rv_fp_setup_rm(cpu, funct3) < 0) goto illegal;
                    cpu->f[rd] = rv_f32_canon(f32_mul((float32_t){a}, (float32_t){b}).v);
                    cpu->fcsr |= softfloat_exceptionFlags & 0x1Fu;
                    cpu->mstatus |= RV_MSTATUS_FS_MASK;
                    break;
                case 0x0Cu: /* FDIV.S */
                    if (rv_fp_setup_rm(cpu, funct3) < 0) goto illegal;
                    cpu->f[rd] = rv_f32_canon(f32_div((float32_t){a}, (float32_t){b}).v);
                    cpu->fcsr |= softfloat_exceptionFlags & 0x1Fu;
                    cpu->mstatus |= RV_MSTATUS_FS_MASK;
                    break;
                case 0x2Cu: /* FSQRT.S */
                    if (rs2 != 0u || rv_fp_setup_rm(cpu, funct3) < 0) goto illegal;
                    cpu->f[rd] = rv_f32_canon(f32_sqrt((float32_t){a}).v);
                    cpu->fcsr |= softfloat_exceptionFlags & 0x1Fu;
                    cpu->mstatus |= RV_MSTATUS_FS_MASK;
                    break;
                case 0x10u: /* FSGNJ / FSGNJN / FSGNJX */
                    if (funct3 == 0u)
                        cpu->f[rd] = (a & 0x7FFFFFFFu) | (b & 0x80000000u);
                    else if (funct3 == 1u)
                        cpu->f[rd] = (a & 0x7FFFFFFFu) | (~b & 0x80000000u);
                    else if (funct3 == 2u)
                        cpu->f[rd] = a ^ (b & 0x80000000u);
                    else
                        goto illegal;
                    cpu->mstatus |= RV_MSTATUS_FS_MASK;
                    break;
                case 0x14u: { /* FMIN.S / FMAX.S */
                    if (funct3 > 1u) goto illegal;
                    if (rv_f32_is_snan(a) || rv_f32_is_snan(b)) cpu->fcsr |= softfloat_flag_invalid;
                    int na = rv_f32_is_nan(a), nb = rv_f32_is_nan(b);
                    if (na && nb)
                        cpu->f[rd] = 0x7FC00000u;
                    else if (na)
                        cpu->f[rd] = b;
                    else if (nb)
                        cpu->f[rd] = a;
                    else if (((a | b) & 0x7FFFFFFFu) == 0u)
                        cpu->f[rd] = (funct3 == 0u) ? (a | b) : (a & b);
                    else {
                        uint8_t dummy = 0;
                        int lt = rv_f32_lt(a, b, 1, &dummy);
                        cpu->f[rd] = (funct3 == 0u) ? (lt ? a : b) : (lt ? b : a);
                    }
                    cpu->mstatus |= RV_MSTATUS_FS_MASK;
                    break;
                }
                case 0x50u: { /* FEQ.S / FLT.S / FLE.S */
                    uint8_t flags = 0;
                    uint32_t cmp = 0;
                    if (funct3 == 2u)
                        cmp = (uint32_t)rv_f32_eq(a, b, &flags);
                    else if (funct3 == 1u)
                        cmp = (uint32_t)rv_f32_lt(a, b, 0, &flags);
                    else if (funct3 == 0u)
                        cmp = (uint32_t)(rv_f32_lt(a, b, 0, &flags) || rv_f32_eq(a, b, &flags));
                    else
                        goto illegal;
                    cpu->fcsr |= flags;
                    if (rd) cpu->x[rd] = cmp;
                    break;
                }
                case 0x60u: { /* FCVT.W.S / FCVT.WU.S */
                    int rm = rv_fp_setup_rm(cpu, funct3);
                    if (rm < 0 || rs2 > 1u) goto illegal;
                    uint32_t out = 0;
                    if (rs2 == 0u) {
                        if (rv_f32_is_nan(a)) {
                            out = 0x7FFFFFFFu;
                            softfloat_exceptionFlags |= softfloat_flag_invalid;
                        } else {
                            out = (uint32_t)f32_to_i32((float32_t){a}, (uint_fast8_t)rm, true);
                        }
                    } else {
                        if (rv_f32_is_nan(a)) {
                            out = 0xFFFFFFFFu;
                            softfloat_exceptionFlags |= softfloat_flag_invalid;
                        } else if ((a & 0x80000000u) && (a & 0x7FFFFFFFu) != 0u) {
                            /* Check if rounds to 0 or negative */
                            int_fast32_t si = f32_to_i32((float32_t){a}, (uint_fast8_t)rm, true);
                            if (si < 0) {
                                out = 0u;
                                softfloat_exceptionFlags = softfloat_flag_invalid;
                            } else {
                                out = 0u;
                            }
                        } else {
                            out = (uint32_t)f32_to_ui32((float32_t){a}, (uint_fast8_t)rm, true);
                        }
                    }
                    cpu->fcsr |= softfloat_exceptionFlags & 0x1Fu;
                    if (rd) cpu->x[rd] = out;
                    break;
                }
                case 0x68u: { /* FCVT.S.W / FCVT.S.WU */
                    if (rs2 > 1u || rv_fp_setup_rm(cpu, funct3) < 0) goto illegal;
                    float32_t r = (rs2 == 0u) ? i32_to_f32((int32_t)cpu->x[rs1]) : ui32_to_f32(cpu->x[rs1]);
                    cpu->f[rd] = r.v;
                    cpu->fcsr |= softfloat_exceptionFlags & 0x1Fu;
                    cpu->mstatus |= RV_MSTATUS_FS_MASK;
                    break;
                }
                case 0x70u: /* FMV.X.W / FCLASS.S */
                    if (rs2 != 0u) goto illegal;
                    if (funct3 == 0u) {
                        if (rd) cpu->x[rd] = a;
                    } else if (funct3 == 1u) {
                        if (rd) cpu->x[rd] = rv_f32_classify(a);
                    } else {
                        goto illegal;
                    }
                    break;
                case 0x78u: /* FMV.W.X */
                    if (rs2 != 0u || funct3 != 0u) goto illegal;
                    cpu->f[rd] = cpu->x[rs1];
                    cpu->mstatus |= RV_MSTATUS_FS_MASK;
                    break;
                default: goto illegal;
            }
            break;
        }

        case 0x73u: { /* SYSTEM */
            if (funct3 == 0u) {
                if (insn == 0x00000073u) { /* ECALL */
                    rv_take_trap(cpu, cpu->priv == RV_PRIV_U ? RV_CAUSE_ECALL_U : RV_CAUSE_ECALL_M, 0u, 0, pc, event);
                    return;
                }
                if (insn == 0x00100073u) { /* EBREAK */
                    rv_take_trap(cpu, RV_CAUSE_BREAKPOINT, pc, 0, pc, event);
                    return;
                }
                if (insn == 0x30200073u) { /* MRET */
                    if (cpu->priv != RV_PRIV_M) goto illegal;
                    if (rv_is_qingke(cpu) && cpu->qk_nest_depth > 0u) {
                        cpu->qk_nest_depth--;
                        uint32_t irq = cpu->qk_active_irq[cpu->qk_nest_depth];
                        if (irq < RV_QK_MAX_IRQS) cpu->qk_pfic_iactr[irq >> 5] &= ~(1u << (irq & 31u));
                        if (cpu->qk_active_hpe[cpu->qk_nest_depth]) qk_hpe_pop(cpu);
                        if (cpu->qk_nest_depth == 0u && (cpu->qk_pfic_sctlr & RV_QK_SCTLR_SLEEPONEXIT)) cpu->run_state = EMU_SLEEPING;
                    }
                    uint32_t mpie = (cpu->mstatus & RV_MSTATUS_MPIE) ? 1u : 0u;
                    uint32_t mpp = (cpu->mstatus & RV_MSTATUS_MPP_MASK) >> RV_MSTATUS_MPP_SHIFT;
                    uint32_t prev_mprv = (mpp == RV_PRIV_M) ? (cpu->mstatus & RV_MSTATUS_MPRV) : 0u;
                    uint32_t new_mpp = rv_has(cpu, EMU_RISCV_FEATURE_U) ? RV_PRIV_U : RV_PRIV_M;
                    cpu->mstatus = (cpu->mstatus & ~(RV_MSTATUS_MIE | RV_MSTATUS_MPIE | RV_MSTATUS_MPP_MASK | RV_MSTATUS_MPRV)) |
                                   (mpie ? RV_MSTATUS_MIE : 0u) | RV_MSTATUS_MPIE | (new_mpp << RV_MSTATUS_MPP_SHIFT) | prev_mprv;
                    cpu->priv = mpp;
                    next_pc = cpu->mepc;
                    cpu->lr_valid = 0u;
                    if (hazard3) cyc = 2u;
                    if (qkv2) cyc += 1u + qk_fetch_extra(cpu, next_pc);
                    break;
                }
                if (insn == 0x10500073u) { /* WFI (or WFE when QingKe SCTLR.WFITOWFE=1) */
                    if (cpu->priv == RV_PRIV_U && (cpu->mstatus & RV_MSTATUS_TW)) goto illegal;
                    if (rv_is_esp32c3(cpu)) {
                        if (!(cpu->esp_irq_pending & cpu->esp_irq_enable)) cpu->run_state = EMU_SLEEPING;
                    } else if (rv_is_qingke(cpu)) {
                        if (cpu->qk_pfic_sctlr & RV_QK_SCTLR_WFITOWFE) {
                            if (cpu->qk_event_flag) {
                                cpu->qk_event_flag = 0u;
                            } else if (!qk_any_wakeup_irq(cpu)) {
                                cpu->run_state = EMU_SLEEPING;
                            }
                        } else if (!qk_any_wakeup_irq(cpu)) {
                            cpu->run_state = EMU_SLEEPING;
                        }
                    } else if (!(cpu->mip & cpu->mie)) {
                        cpu->run_state = EMU_SLEEPING;
                    }
                    break;
                }
                goto illegal;
            }
            if (funct3 == 4u || !rv_has(cpu, EMU_RISCV_FEATURE_ZICSR)) goto illegal;
            if (!rv_reg_ok(cpu, rd)) goto illegal;
            if (funct3 < 5u && !rv_reg_ok(cpu, rs1)) goto illegal;
            uint32_t csr = insn >> 20;
            uint32_t src = (funct3 >= 5u) ? rs1 : cpu->x[rs1];
            uint32_t old_val = 0;
            if (!rv_csr_read_write(cpu, csr, funct3, src, rs1, &old_val)) goto illegal;
            if (rd) cpu->x[rd] = old_val;
            break;
        }

        default: goto illegal;
    }

    cpu->x[0] = 0u;
    cpu->pc = next_pc;
    cpu->last_load_rd = new_load_rd;
    if (!(cpu->mcountinhibit & 1u)) cpu->mcycle += cyc;
    if (!(cpu->mcountinhibit & 4u)) cpu->minstret += 1u;
    if (rv_is_esp32c3(cpu) && (cpu->esp_mpcmr & 1u)) cpu->esp_mpccr += (cpu->esp_mpcer & 2u) ? 1u : cyc;

    event->address = pc;
    event->next_address = next_pc;
    event->length = 4u;
    event->cycles = cyc;
    event->outcome = EMU_INSN;
    event->insn_class = meta.kind;
    event->mem_ops = meta.mem_ops;
    event->flags = (uint16_t)meta.flags;
    return;

illegal:
    rv_take_trap(cpu, RV_CAUSE_ILLEGAL_INSN, insn, 0, pc, event);
}

/* ── Top-level single-step ────────────────────────────────────────────── */

emu_result_t riscv_cpu_step(emu_riscv_cpu_t *cpu, emu_execution_event_t *event) {
    if (!cpu || !event) return EMU_INVALID;
    memset(event, 0, sizeof(*event));

    /* Check interrupts first */
    uint32_t irq_cause = 0;
    if (rv_pending_irq(cpu, &irq_cause)) {
        rv_take_trap(cpu, irq_cause, 0u, 1, cpu->pc, event);
        return EMU_OK;
    }

    if (cpu->run_state == EMU_SLEEPING) {
        int wake = rv_is_esp32c3(cpu)  ? ((cpu->esp_irq_pending & cpu->esp_irq_enable) != 0u)
                   : rv_is_qingke(cpu) ? (qk_any_wakeup_irq(cpu) || ((cpu->qk_pfic_sctlr & RV_QK_SCTLR_WFITOWFE) && cpu->qk_event_flag))
                                       : ((cpu->mip & cpu->mie) != 0u);
        if (wake) {
            if (rv_is_qingke(cpu) && (cpu->qk_pfic_sctlr & RV_QK_SCTLR_WFITOWFE) && cpu->qk_event_flag) cpu->qk_event_flag = 0u;
            cpu->run_state = EMU_RUNNING;
        } else {
            if (!(cpu->mcountinhibit & 1u)) cpu->mcycle += 1u;
            event->address = cpu->pc;
            event->next_address = cpu->pc;
            event->length = 0u;
            event->cycles = 1u;
            event->outcome = EMU_IDLE;
            event->insn_class = EMU_INSN_SYSTEM;
            return EMU_OK;
        }
    }

    uint32_t pc = cpu->pc;
    if ((pc & 1u) || (!rv_has(cpu, EMU_RISCV_FEATURE_C) && (pc & 3u))) {
        rv_take_trap(cpu, RV_CAUSE_INSN_MISALIGNED, pc, 0, pc, event);
        return EMU_OK;
    }

    uint32_t hw1 = 0;
    if (rv_mem_fetch(cpu, pc, 2u, &hw1) != EMU_OK) {
        rv_take_trap(cpu, RV_CAUSE_INSN_ACCESS_FAULT, pc, 0, pc, event);
        return EMU_OK;
    }
    hw1 &= 0xFFFFu;

    if ((hw1 & 3u) != 3u) {
        if (!rv_has(cpu, EMU_RISCV_FEATURE_C)) {
            rv_take_trap(cpu, RV_CAUSE_ILLEGAL_INSN, hw1, 0, pc, event);
            return EMU_OK;
        }
        rv_exec_16(cpu, pc, hw1, event);
        return EMU_OK;
    }

    uint32_t hw2 = 0;
    if (rv_mem_fetch(cpu, pc + 2u, 2u, &hw2) != EMU_OK) {
        rv_take_trap(cpu, RV_CAUSE_INSN_ACCESS_FAULT, pc + 2u, 0, pc, event);
        return EMU_OK;
    }
    uint32_t insn = hw1 | ((hw2 & 0xFFFFu) << 16);
    rv_exec_32(cpu, pc, insn, event);
    return EMU_OK;
}
