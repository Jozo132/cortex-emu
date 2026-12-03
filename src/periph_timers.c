#include "cortex_emu_internal.h"

typedef struct {
    uint32_t register_mask;
    uint32_t clock_mask;
    uint32_t reset_arr;
    uint32_t zero_compare_flags;
    int32_t update_irq;
    int update_only;
} timer_profile_t;

static const timer_profile_t generic_timer = { 0xffffffffu, 0, 0, 0, -1, 0 };
static const timer_profile_t stm32f401_tim2 = {
    (1u << 0) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 9) | (1u << 10) | (1u << 11),
    1u, 0xffffffffu, 0x1eu, 28, 1
};

typedef struct {
    uint32_t base;
    const timer_profile_t *profile;
} timer_binding_t;

static const timer_binding_t generic_timers[TIM_N] = {
    { 0x40012c00u, &generic_timer }, { 0x40000400u, &generic_timer },
    { 0x40014000u, &generic_timer }, { 0x40000000u, &generic_timer },
    { 0x40000800u, &generic_timer }, { 0x40002000u, &generic_timer }
};

static const timer_binding_t stm32f401_timers[TIM_N] = {
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0x40000000u, &stm32f401_tim2 }, { 0, 0 }, { 0, 0 }
};

static const timer_binding_t *timer_bindings(const cortex_emu_t *emu) {
    return emu->device_type == CORTEX_EMU_DEVICE_STM32F401 ? stm32f401_timers : generic_timers;
}

static const timer_profile_t *timer_profile(const cortex_emu_t *emu, int32_t timer) {
    return timer_bindings(emu)[timer].profile;
}

static int timer_register_supported(const timer_profile_t *profile, uint32_t reg) {
    return !profile->update_only || (!(reg & 3u) && reg < 128u && (profile->register_mask & (1u << (reg >> 2))));
}

static int timer_clock_enabled(const cortex_emu_t *emu, const timer_profile_t *profile) {
    return !profile->clock_mask || (emu->rcc_apb1enr & profile->clock_mask);
}

int32_t emu_timer_index(const cortex_emu_t *emu, uint32_t addr) {
    const timer_binding_t *bindings = timer_bindings(emu);
    for (int32_t timer = 0; timer < TIM_N; timer++) {
        if (bindings[timer].profile && addr >= bindings[timer].base && addr < bindings[timer].base + 0x400u) return timer;
    }
    return -1;
}

uint32_t emu_timer_read(cortex_emu_t *emu, uint32_t addr) {
    int32_t t = emu_timer_index(emu, addr);
    if (t < 0) return 0;
    uint32_t r = addr & 0x3FF;
    const timer_profile_t *profile = timer_profile(emu, t);
    if (!profile) { emu->unhandled_peripheral = addr; emu->halted = 1; return 0; }
    if (!timer_clock_enabled(emu, profile)) return 0;
    if (!timer_register_supported(profile, r)) { emu->unhandled_peripheral = addr; emu->halted = 1; return 0; }
    if (r == 0x00) return emu->tim_cr1[t];
    if (r == 0x04) return emu->tim_cr2[t];
    if (r == 0x08) return emu->tim_smcr[t];
    if (r == 0x0C) return emu->tim_dier[t];
    if (r == 0x10) return emu->tim_sr[t];
    if (r == 0x18) return emu->tim_ccmr1[t];
    if (r == 0x1C) return emu->tim_ccmr2[t];
    if (r == 0x20) return emu->tim_ccer[t];
    if (r == 0x24) return emu->tim_cnt[t];
    if (r == 0x28) return emu->tim_psc[t];
    if (r == 0x2C) return emu->tim_arr[t];
    if (r == 0x30) return emu->tim_rcr[t];
    if (r == 0x34) return emu->tim_ccr[t * 4 + 0];
    if (r == 0x38) return emu->tim_ccr[t * 4 + 1];
    if (r == 0x3C) return emu->tim_ccr[t * 4 + 2];
    if (r == 0x40) return emu->tim_ccr[t * 4 + 3];
    if (r == 0x44) return emu->tim_bdtr[t];
    return 0;
}

static void timer_com_event(cortex_emu_t *emu, int32_t t) {
    emu->tim_ccmr1_eff[t] = emu->tim_ccmr1[t];
    emu->tim_ccmr2_eff[t] = emu->tim_ccmr2[t];
    emu->tim_ccer_eff[t]  = emu->tim_ccer[t];
    emu->tim_sr[t] |= (1u << 5);  /* COMIF */
}

static int is_ccpc(const cortex_emu_t *emu, int32_t t) {
    return (emu->tim_cr2[t] & 1) != 0;
}

static void timer_update_irq(cortex_emu_t *emu, int32_t timer, const timer_profile_t *profile) {
    if (profile->update_irq < 0) return;
    uint32_t asserted = (emu->tim_sr[timer] & emu->tim_dier[timer]) & 1u;
    if (asserted && !emu->tim_irq_asserted[timer]) emu->nvic_pending |= 1u << profile->update_irq;
    emu->tim_irq_asserted[timer] = asserted;
}

void emu_timer_exception_return(cortex_emu_t *emu, int32_t exception) {
    for (int32_t timer = 0; timer < TIM_N; timer++) {
        const timer_profile_t *profile = timer_profile(emu, timer);
        if (profile && profile->update_irq >= 0 && exception == profile->update_irq + 16 &&
            (emu->tim_sr[timer] & emu->tim_dier[timer] & 1u)) emu->nvic_pending |= 1u << profile->update_irq;
    }
}

static void timer_tick_update(cortex_emu_t *emu, int32_t timer, const timer_profile_t *profile, uint32_t cycles) {
    if (!timer_clock_enabled(emu, profile) || !(emu->tim_cr1[timer] & 1u) || !emu->tim_arr[timer]) return;
    uint32_t prescaler = (emu->rcc_cfgr >> 10) & 7u;
    uint32_t divider = prescaler < 4u ? 1u : 1u << (prescaler - 4u);
    uint32_t clocks = emu->tim_clock_phase[timer] + cycles;
    emu->tim_clock_phase[timer] = clocks % divider;
    clocks /= divider;
    while (clocks--) {
        if (emu->tim_pscnt[timer]++ < emu->tim_active_psc[timer]) continue;
        emu->tim_pscnt[timer] = 0;
        if (emu->tim_cnt[timer] >= emu->tim_arr[timer]) {
            emu->tim_cnt[timer] = 0;
            emu->tim_active_psc[timer] = emu->tim_psc[timer];
            emu->tim_sr[timer] |= 1u | profile->zero_compare_flags;
            timer_update_irq(emu, timer, profile);
        } else emu->tim_cnt[timer]++;
    }
}

void emu_timer_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    int32_t t = emu_timer_index(emu, addr);
    if (t < 0) return;
    uint32_t r = addr & 0x3FF;
    const timer_profile_t *profile = timer_profile(emu, t);
    if (!profile) { emu->unhandled_peripheral = addr; emu->halted = 1; return; }
    if (!timer_clock_enabled(emu, profile)) return;
    if (!timer_register_supported(profile, r) || (profile->update_only &&
        (((r == 0x00 || r == 0x0c || r == 0x14) && (val & ~1u)) || (r == 0x28 && (val & ~0xffffu))))) {
        emu->unhandled_peripheral = addr; emu->halted = 1; return;
    }
    if (r == 0x00) { emu->tim_cr1[t] = val; return; }
    if (r == 0x04) { emu->tim_cr2[t] = val; return; }
    if (r == 0x08) { emu->tim_smcr[t] = val; return; }
    if (r == 0x0C) { emu->tim_dier[t] = val; timer_update_irq(emu, t, profile); return; }
    if (r == 0x10) { emu->tim_sr[t] &= val; timer_update_irq(emu, t, profile); return; }  /* rc_w0 */
    if (r == 0x14) {  /* EGR */
        if (val & 1) {  /* UG */
            if (emu->tim_cnt[t] != 0) emu->tim_sr[t] |= profile->zero_compare_flags;
            emu->tim_cnt[t]     = 0;
            emu->tim_pscnt[t]   = 0;
            emu->tim_dir[t]     = 1;
            emu->tim_rcr_cnt[t] = emu->tim_rcr[t] & 0xFF;
            emu->tim_sr[t]     |= 1;
            if (profile->update_only) emu->tim_active_psc[t] = emu->tim_psc[t];
        }
        if (val & (1u << 5)) timer_com_event(emu, t);  /* COMG */
        for (int ch = 0; ch < 4; ch++) {
            if (val & (uint32_t)(1u << (ch + 1)))
                emu->tim_sr[t] |= (uint32_t)(1u << (ch + 1));
        }
        if (val & (1u << 7)) emu->tim_sr[t] |= (1u << 7);  /* BG */
        if (val & (1u << 6)) emu->tim_sr[t] |= (1u << 6);  /* TG */
        timer_update_irq(emu, t, profile);
        return;
    }
    if (r == 0x18) { emu->tim_ccmr1[t] = val; if (!is_ccpc(emu,t)) emu->tim_ccmr1_eff[t]=val; return; }
    if (r == 0x1C) { emu->tim_ccmr2[t] = val; if (!is_ccpc(emu,t)) emu->tim_ccmr2_eff[t]=val; return; }
    if (r == 0x20) { emu->tim_ccer[t]  = val; if (!is_ccpc(emu,t)) emu->tim_ccer_eff[t] =val; return; }
    if (r == 0x24) {
        if (emu->tim_cnt[t] != 0 && val == 0) emu->tim_sr[t] |= profile->zero_compare_flags;
        emu->tim_cnt[t] = val;
        return;
    }
    if (r == 0x28) { emu->tim_psc[t]  = val; return; }
    if (r == 0x2C) { emu->tim_arr[t]  = val; return; }
    if (r == 0x30) { emu->tim_rcr[t]  = val; return; }
    if (r == 0x34) { emu->tim_ccr[t * 4 + 0] = val; return; }
    if (r == 0x38) { emu->tim_ccr[t * 4 + 1] = val; return; }
    if (r == 0x3C) { emu->tim_ccr[t * 4 + 2] = val; return; }
    if (r == 0x40) { emu->tim_ccr[t * 4 + 3] = val; return; }
    if (r == 0x44) { emu->tim_bdtr[t] = val; return; }
}

void emu_timer_tick(cortex_emu_t *emu, uint32_t ticks) {
    for (int32_t t = 0; t < TIM_N; t++) {
    const timer_profile_t *profile = timer_profile(emu, t);
    if (!profile) continue;
    if (profile->update_only) { timer_tick_update(emu, t, profile, ticks); continue; }
        uint32_t cr1 = emu->tim_cr1[t];
        if (!(cr1 & 1)) continue;  /* CEN not set */

        uint32_t psc = emu->tim_psc[t];
        uint32_t pscnt = emu->tim_pscnt[t];
        uint32_t remaining = ticks;

        while (remaining > 0) {
            uint32_t psc_left = (psc + 1) - pscnt;
            if (remaining < psc_left) {
                pscnt += remaining;
                remaining = 0;
                break;
            }
            remaining -= psc_left;
            pscnt = 0;

            uint32_t arr = emu->tim_arr[t];
            if (arr == 0) break;
            uint32_t cnt = emu->tim_cnt[t];
            uint32_t sr  = emu->tim_sr[t];
            uint32_t cms = (cr1 >> 5) & 3;
            int update_event = 0;

            if (cms != 0) {
                /* Center-aligned */
                int32_t dir = emu->tim_dir[t];
                int was_up = (dir >= 0);
                if (dir >= 0) {
                    cnt++;
                    if (cnt >= arr) {
                        cnt = arr;
                        dir = -1;
                        uint32_t rcr_cnt = emu->tim_rcr_cnt[t];
                        if (rcr_cnt == 0) { update_event = 1; rcr_cnt = emu->tim_rcr[t] & 0xFF; }
                        else rcr_cnt--;
                        emu->tim_rcr_cnt[t] = rcr_cnt;
                    }
                } else {
                    if (cnt > 0) cnt--;
                    if (cnt == 0) {
                        dir = 1;
                        uint32_t rcr_cnt = emu->tim_rcr_cnt[t];
                        if (rcr_cnt == 0) { update_event = 1; rcr_cnt = emu->tim_rcr[t] & 0xFF; }
                        else rcr_cnt--;
                        emu->tim_rcr_cnt[t] = rcr_cnt;
                    }
                }
                emu->tim_dir[t] = dir;
                int can_fire = (cms == 3) || (cms == 1 && !was_up) || (cms == 2 && was_up);
                if (can_fire) {
                    for (int ch = 0; ch < 4; ch++) {
                        if (cnt == emu->tim_ccr[t * 4 + ch])
                            sr |= (uint32_t)(1u << (ch + 1));
                    }
                }
            } else {
                /* Edge-aligned upcounting */
                cnt++;
                if (cnt > arr) {
                    cnt = 0;
                    uint32_t rcr_cnt = emu->tim_rcr_cnt[t];
                    if (rcr_cnt == 0) { update_event = 1; rcr_cnt = emu->tim_rcr[t] & 0xFF; }
                    else rcr_cnt--;
                    emu->tim_rcr_cnt[t] = rcr_cnt;
                }
                for (int ch = 0; ch < 4; ch++) {
                    if (cnt == emu->tim_ccr[t * 4 + ch])
                        sr |= (uint32_t)(1u << (ch + 1));
                }
            }

            if (update_event) {
                sr |= 1;
                if (is_ccpc(emu, t) && (emu->tim_cr2[t] & (1u << 2)))
                    timer_com_event(emu, t);
            }

            emu->tim_cnt[t] = cnt;
            emu->tim_sr[t]  = sr;

            uint32_t dier    = emu->tim_dier[t];
            uint32_t pending = sr & dier;
            if (pending != 0) {
                if (emu->core_type >= CORTEX_EMU_CORE_M3) {
                    /* STM32F103 IRQ mapping */
                    if (t == 0) {
                        if (pending & 1)    emu->nvic_pending |= (1u << 25);
                        if (pending & 0x1E) emu->nvic_pending |= (1u << 27);
                    } else if (t == 1) {
                        emu->nvic_pending |= (1u << 29);
                    } else if (t == 3) {
                        emu->nvic_pending |= (1u << 28);
                    } else if (t == 4) {
                        emu->nvic_pending |= (1u << 30);
                    }
                } else {
                    /* Cortex-M0 0xCC4350D1 profile IRQ mapping */
                    if (t == 0) {
                        if (pending & 0xE1u) emu->nvic_pending |= (1u << 13);
                        if (pending & 0x1Eu) emu->nvic_pending |= (1u << 14);
                    } else if (t == 1) {
                        emu->nvic_pending |= (1u << 16);
                    } else if (t == 5) {
                        emu->nvic_pending |= (1u << 19);
                    } else if (t == 2) {
                        emu->nvic_pending |= (1u << 20);
                    }
                }
            }
        }
        emu->tim_pscnt[t] = pscnt;
    }
}

void emu_timer_reset(cortex_emu_t *emu) {
    for (int32_t t = 0; t < TIM_N; t++) {
    const timer_profile_t *profile = timer_profile(emu, t);
        emu->tim_cr1[t] = 0;  emu->tim_cr2[t] = 0;
        emu->tim_smcr[t] = 0; emu->tim_dier[t] = 0;
        emu->tim_sr[t] = 0;   emu->tim_ccmr1[t] = 0;
        emu->tim_ccmr2[t] = 0; emu->tim_ccer[t] = 0;
        emu->tim_cnt[t] = 0;  emu->tim_psc[t] = 0;
        emu->tim_arr[t] = profile ? profile->reset_arr : 0;  emu->tim_rcr[t] = 0;
        emu->tim_bdtr[t] = 0; emu->tim_pscnt[t] = 0;
        emu->tim_active_psc[t] = 0; emu->tim_clock_phase[t] = 0; emu->tim_irq_asserted[t] = 0;
        emu->tim_dir[t] = 1;
        emu->tim_ccmr1_eff[t] = 0;
        emu->tim_ccmr2_eff[t] = 0;
        emu->tim_ccer_eff[t] = 0;
        emu->tim_rcr_cnt[t] = 0;
        for (int ch = 0; ch < 4; ch++) emu->tim_ccr[t * 4 + ch] = 0;
    }
}
