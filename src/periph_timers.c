#include "cortex_emu_internal.h"
#include <stdbool.h>
static void timer_trace(cortex_emu_t *emu, uint32_t event, uint32_t data);
static void tim3_trace_access(cortex_emu_t *emu, uint32_t access, emu_reg_offset_t reg, uint32_t value);
static int timer_adc_uses_tim1_trgo(const cortex_emu_t *emu);
static void timer_trgo_set(cortex_emu_t *emu, uint32_t level);
static void timer_trgo_pulse(cortex_emu_t *emu);
static int timer_slot_clock_enabled(const cortex_emu_t *emu, int32_t t);
static int channel_preload(const cortex_emu_t *emu, int32_t t, int ch);
static int channel_is_input(const cortex_emu_t *emu, int32_t t, int ch);
static uint32_t timer_oc_ref(const cortex_emu_t *emu, int32_t t, int ch);
static void timer_desired_outputs(const cortex_emu_t *emu, uint32_t *state_out, uint32_t *enable_out);
static uint32_t timer_deadtime_ticks(uint32_t dtg);
static void timer_update_outputs(cortex_emu_t *emu, uint32_t elapsed_ticks);
static void timer_update_transfer(cortex_emu_t *emu, int32_t t);
static uint32_t f103_encoder_mode(const cortex_emu_t *emu, unsigned slot);
static void f103_encoder_sample(cortex_emu_t *emu, unsigned slot, unsigned mode, uint32_t ticks);
static uint32_t f103_timer_irq_lines(const cortex_emu_t *emu, unsigned slot);
static void f103_timer_irq_sync(cortex_emu_t *emu, unsigned slot);
static void timer_latch_compare(cortex_emu_t *emu, int32_t timer, uint32_t count);
static void timer_latch_forced_mode(cortex_emu_t *emu, int32_t timer, unsigned first_channel, uint32_t config);
enum {
    TIM1_TRACE_UPDATE = 1,
    TIM1_TRACE_COMPARE,
    TIM1_TRACE_COM,
    TIM1_TRACE_TRIGGER,
    TIM1_TRACE_BREAK,
    TIM1_TRACE_REFERENCE,
    TIM1_TRACE_OUTPUT
};

typedef struct {
    uint32_t register_mask;
    uint32_t clock_mask;
    uint32_t reset_arr;
    uint32_t zero_compare_flags;
    int32_t update_irq;
    int update_only;
    int clock_apb2;
} timer_profile_t;

static const timer_profile_t generic_timer = {0xffffffffu, 0, 0, 0, -1, 0, 0};
static const timer_profile_t stm32c0_tim1 = {0xffffffffu, 0x0800u, 0xFFFFu, 0, 13, 0, 1};
static const timer_profile_t stm32c0_tim3 = {0xffffffffu, 0x02u, 0xFFFFu, 0, 16, 0, 0};
static const timer_profile_t stm32c0_tim14 = {0xffffffffu, 0x8000u, 0xFFFFu, 0, 19, 0, 1};
static const timer_profile_t stm32c0_tim16 = {0xffffffffu, 0x20000u, 0xFFFFu, 0, 21, 0, 1};
static const timer_profile_t stm32c0_tim17 = {0xffffffffu, 0x40000u, 0xFFFFu, 0, 22, 0, 1};
static const timer_profile_t stm32f401_tim2 = {
    (1u << 0) | (1u << 3) | (1u << 4) | (1u << 5) | (1u << 9) | (1u << 10) | (1u << 11), 1u, 0xffffffffu, 0x1eu, 28, 1, 0};

typedef struct {
    uint32_t base;
    const timer_profile_t *profile;
} timer_binding_t;

static const timer_binding_t generic_timers[TIM_N] = {{0x40012c00u, &generic_timer}, {0x40000400u, &generic_timer},
                                                      {0x40014000u, &generic_timer}, {0x40000000u, &generic_timer},
                                                      {0x40000800u, &generic_timer}, {0x40002000u, &generic_timer}};

static const timer_binding_t stm32f401_timers[TIM_N] = {{0, 0}, {0, 0}, {0, 0}, {0x40000000u, &stm32f401_tim2}, {0, 0}, {0, 0}};

static const timer_binding_t stm32c0_timers[TIM_N] = {
    {0x40012c00u, &stm32c0_tim1},  {0x40000400u, &stm32c0_tim3}, {0, 0}, {0, 0}, {0, 0}, {0x40002000u, &stm32c0_tim14},
    {0x40014800u, &stm32c0_tim17}, {0x40014400u, &stm32c0_tim16}};

static const timer_binding_t *timer_bindings(const cortex_emu_t *emu) {
    if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0)) return stm32c0_timers;
    return emu->device_type == CORTEX_EMU_DEVICE_STM32F401 ? stm32f401_timers : generic_timers;
}

static const timer_profile_t *timer_profile(const cortex_emu_t *emu, int32_t timer) { return timer_bindings(emu)[timer].profile; }

static int timer_register_supported(const timer_profile_t *profile, emu_reg_offset_t reg) {
    return !profile->update_only || (!(reg & 0x03u) && reg < 0x80u && (profile->register_mask & (1u << (reg >> 2))));
}

static int timer_clock_enabled(const cortex_emu_t *emu, const timer_profile_t *profile) {
    uint32_t enabled = profile->clock_apb2 ? emu->rcc_apb2enr : emu->rcc_apb1enr;
    return !profile->clock_mask || (enabled & profile->clock_mask);
}

int32_t emu_timer_index(const cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (addr >= 0x40012C00u && addr < 0x40013000u) return 0; /* TIM1  */
        if (addr >= 0x40000400u && addr < 0x40000800u) return 1; /* TIM3  */
        if (addr >= 0x40014000u && addr < 0x40014400u) return 2; /* MM32F0010 TIM14 */
        return -1;
    }
    const timer_binding_t *bindings = timer_bindings(emu);
    for (int32_t timer = 0; timer < TIM_N; timer++) {
        if (bindings[timer].profile && addr >= bindings[timer].base && addr < bindings[timer].base + 0x400u) return timer;
    }
    return -1;
}

uint32_t emu_timer_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        int32_t t = emu_timer_index(emu, addr);
        if (t < 0) return 0;
        uint32_t r = addr & 0x3FF;
        if (r == 0x00) return emu->tim_cr1[t];
        if (r == 0x04) return emu->tim_cr2[t];
        if (r == 0x08) return emu->tim_smcr[t];
        if (r == 0x0C) {
            if (t == 1) tim3_trace_access(emu, 0, r, emu->tim_dier[t]);
            return emu->tim_dier[t];
        }
        if (r == 0x10) {
            if (t == 1) tim3_trace_access(emu, 0, r, emu->tim_sr[t]);
            return emu->tim_sr[t];
        }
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
        if (r >= 0x50 && r <= 0x70) return emu->tim_ext[t * 9 + (r - 0x50) / 4];
        return 0;
    }
    int32_t t = emu_timer_index(emu, addr);
    if (t < 0) return 0;
    uint32_t r = addr & 0x3FF;
    const timer_profile_t *profile = timer_profile(emu, t);
    if (!profile) {
        emu->unhandled_peripheral = addr;
        emu->halted = 1;
        return 0;
    }
    if (!timer_clock_enabled(emu, profile)) return 0;
    if (!timer_register_supported(profile, r)) {
        emu->unhandled_peripheral = addr;
        emu->halted = 1;
        return 0;
    }
    if (r == 0x00 && t == 0 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (emu->tim_cr1[t] & 0x60u))
        return (emu->tim_cr1[t] & ~0x10u) | (emu->tim_dir[t] < 0 ? 0x10u : 0u);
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
    if (r >= 0x34 && r <= 0x40 && !(r & 3u)) {
        unsigned channel = (r - 0x34) / 4;
        uint32_t mode = (channel < 2 ? emu->tim_ccmr1[t] : emu->tim_ccmr2[t]) >> (8 * (channel & 1u));
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (mode & 3u)) {
            emu->tim_sr[t] &= ~(2u << channel);
            f103_timer_irq_sync(emu, (unsigned)t);
        }
        return emu->tim_ccr[t * 4 + channel];
    }
    if (r == 0x44) return emu->tim_bdtr[t];
    return 0;
}

static void timer_com_event(cortex_emu_t *emu, int32_t t) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->tim_ccmr1_eff[t] = emu->tim_ccmr1[t];
        emu->tim_ccmr2_eff[t] = emu->tim_ccmr2[t];
        emu->tim_ccer_eff[t] = emu->tim_ccer[t];
        emu->tim_sr[t] |= (1u << 5); /* COMIF */
        if (t == 0) {
            timer_trace(emu, TIM1_TRACE_COM, emu->tim_ccer_eff[t]);
            timer_update_outputs(emu, 0);
        }
        return;
    }
    emu->tim_ccmr1_eff[t] = emu->tim_ccmr1[t];
    emu->tim_ccmr2_eff[t] = emu->tim_ccmr2[t];
    emu->tim_ccer_eff[t] = emu->tim_ccer[t];
    emu->tim_sr[t] |= (1u << 5); /* COMIF */
}

static int is_ccpc(const cortex_emu_t *emu, int32_t t) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return (emu->tim_cr2[t] & 1) != 0;
    }
    return (emu->tim_cr2[t] & 1) != 0;
}

static void timer_update_irq(cortex_emu_t *emu, int32_t timer, const timer_profile_t *profile) {
    if (profile->update_irq < 0) return;
    uint32_t asserted = (emu->tim_sr[timer] & emu->tim_dier[timer]) & 1u;
    if (asserted && !emu->tim_irq_asserted[timer]) emu->nvic_pending |= 1u << profile->update_irq;
    emu->tim_irq_asserted[timer] = asserted;
}

void emu_timer_exception_return(cortex_emu_t *emu, int32_t exception) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (exception >= 40 && exception <= 46) {
            uint32_t line = 1u << (exception - 16);
            for (unsigned t = 0; t < TIM_N; t++) emu->nvic_pending |= f103_timer_irq_lines(emu, t) & line;
        }
        return;
    }
    for (int32_t timer = 0; timer < TIM_N; timer++) {
        const timer_profile_t *profile = timer_profile(emu, timer);
        if (profile && profile->update_irq >= 0 && exception == profile->update_irq + 16 &&
            (emu->tim_sr[timer] & emu->tim_dier[timer] & 1u))
            emu->nvic_pending |= 1u << profile->update_irq;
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
        } else
            emu->tim_cnt[timer]++;
    }
}

static void mm32_timer_irq(cortex_emu_t *emu, int32_t timer) {
    uint32_t pending = emu->tim_sr[timer] & emu->tim_dier[timer];
    uint32_t raised = pending & ~emu->tim_irq_asserted[timer];
    emu->tim_irq_asserted[timer] = pending;
    if (!raised) return;
    if (timer == 0) {
        if (raised & 0xe1u) emu->nvic_pending |= 1u << 13;
        if (raised & 0x1eu) emu->nvic_pending |= 1u << 14;
    } else if (timer == 1) {
        emu->nvic_pending |= 1u << 16;
    } else if (timer == 2 || timer == 5) {
        emu->nvic_pending |= 1u << 19;
    }
}

static int mm32_break_active(const cortex_emu_t *emu) {
    uint32_t bdtr = emu->tim_bdtr[0];
    unsigned mode = (emu->gpio_crl[0] >> 16) & 15u;
    unsigned af = (emu->gpio_afrl[0] >> 16) & 15u;
    unsigned input = (af == 2u && !(mode & 3u) && (mode & 12u)) ? (emu->gpio_idr[0] >> 4) & 1u : 0u;
    return (bdtr & (1u << 12)) && input == ((bdtr >> 13) & 1u);
}

static void mm32_apply_break(cortex_emu_t *emu) {
    emu->tim_bdtr[0] &= ~(1u << 15);
    emu->tim_sr[0] |= 1u << 7;
    mm32_timer_irq(emu, 0);
    timer_update_outputs(emu, 0);
}

void emu_timer_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        int32_t t = emu_timer_index(emu, addr);
        if (t < 0) return;
        uint32_t r = addr & 0x3FF;
        if (t == 2 && r == 0x18) val &= 0xffu;
        if (t == 2 && r == 0x1c) return;
        if (t == 1 && (r == 0x0C || r == 0x10)) tim3_trace_access(emu, 1, r, val);
        unsigned lock = t == 0 ? (emu->tim_bdtr[t] >> 8) & 3u : 0;
        if (r == 0x00) {
            emu->tim_cr1[t] = val;
            if (val & 1u)
                emu->tim_active_mask |= (uint8_t)(1u << t);
            else
                emu->tim_active_mask &= (uint8_t)~(1u << t);
            if (t == 0) timer_update_outputs(emu, 0);
            return;
        }
        if (r == 0x04) {
            emu->tim_cr2[t] = val;
            if (t == 0) timer_update_outputs(emu, 0);
            return;
        }
        if (r == 0x08) {
            emu->tim_smcr[t] = val;
            return;
        }
        if (r == 0x0C) {
            emu->tim_dier[t] = val;
            return;
        }
        if (r == 0x10) {
            emu->tim_sr[t] &= val; /* rc_w0 */
            emu->tim_irq_asserted[t] &= emu->tim_sr[t];
            return;
        }
        if (r == 0x14) { /* EGR */
            if (t == 0) emu->tim_sr[t] |= val & (1u << 16);
            if (t == 2) val &= 0xa3u;
            if (t == 1) val &= 0x5fu;
            if (val & 0x40u) emu->tim_sr[t] |= 1u;
            if (val & 1) { /* UG */
                timer_update_transfer(emu, t);
                emu->tim_cnt[t] = 0;
                emu->tim_pscnt[t] = 0;
                emu->tim_dir[t] = 1;
                emu->tim_rcr_cnt[t] = emu->tim_rcr[t] & 0xFF;
                emu->tim_sr[t] |= 1;
                if (t == 0) {
                    timer_trace(emu, TIM1_TRACE_UPDATE, 0);
                    if (((emu->tim_cr2[t] >> 4) & 7u) == 2u) timer_trgo_pulse(emu);
                }
            }
            if (val & (1u << 5)) timer_com_event(emu, t); /* COMG */
            for (int ch = 0; ch < 4; ch++) {
                if (val & (uint32_t)(1u << (ch + 1))) emu->tim_sr[t] |= (uint32_t)(1u << (ch + 1));
            }
            if (val & (1u << 7)) { /* BG immediately removes the main output enable. */
                if (t != 0 || (emu->tim_bdtr[t] & (1u << 12))) emu->tim_bdtr[t] &= ~(1u << 15);
                emu->tim_sr[t] |= (1u << 7);
                if (t == 0) {
                    timer_trace(emu, TIM1_TRACE_BREAK, 1);
                    timer_update_outputs(emu, 0);
                }
            }
            if (val & (1u << 6)) emu->tim_sr[t] |= (1u << 6); /* TG */
            if (t == 0 && (val & (1u << 6))) timer_trgo_pulse(emu);
            mm32_timer_irq(emu, t);
            return;
        }
        if (r == 0x18) {
            if (lock == 3) val = (val & ~0x7878u) | (emu->tim_ccmr1[t] & 0x7878u);
            emu->tim_ccmr1[t] = val;
            if (!is_ccpc(emu, t)) emu->tim_ccmr1_eff[t] = val;
            if (t == 0) timer_update_outputs(emu, 0);
            return;
        }
        if (r == 0x1C) {
            if (lock == 3) val = (val & ~0x7878u) | (emu->tim_ccmr2[t] & 0x7878u);
            emu->tim_ccmr2[t] = val;
            if (!is_ccpc(emu, t)) emu->tim_ccmr2_eff[t] = val;
            if (t == 0) timer_update_outputs(emu, 0);
            return;
        }
        if (r == 0x20) {
            if (lock >= 2) val = (val & ~0x2aaau) | (emu->tim_ccer[t] & 0x2aaau);
            emu->tim_ccer[t] = val;
            if (!is_ccpc(emu, t)) emu->tim_ccer_eff[t] = val;
            if (t == 0) timer_update_outputs(emu, 0);
            return;
        }
        if (r == 0x24) {
            emu->tim_cnt[t] = val;
            if (t == 0) timer_update_outputs(emu, 0);
            return;
        }
        if (r == 0x28) {
            emu->tim_psc[t] = val;
            return;
        }
        if (r == 0x2C) {
            emu->tim_arr[t] = val;
            if (!(emu->tim_cr1[t] & (1u << 7))) emu->tim_arr_eff[t] = val;
            return;
        }
        if (r == 0x30) {
            emu->tim_rcr[t] = val;
            return;
        }
        if (r >= 0x34 && r <= 0x40) {
            int ch = (int)((r - 0x34) / 4);
            emu->tim_ccr[t * 4 + ch] = val;
            if (!channel_preload(emu, t, ch)) emu->tim_ccr_eff[t * 4 + ch] = val;
            if (t == 0) timer_update_outputs(emu, 0);
            return;
        }
        if (r == 0x44) {
            uint32_t protected = lock >= 2 ? 0x7fffu : lock == 1 ? 0x73ffu : 0;
            val = (val & ~protected) | (emu->tim_bdtr[t] & protected);
            emu->tim_bdtr[t] = val;
            if (t == 0) {
                if (mm32_break_active(emu))
                    mm32_apply_break(emu);
                else
                    timer_update_outputs(emu, 0);
            }
            return;
        }
        if (r >= 0x50 && r <= 0x70) {
            emu->tim_ext[t * 9 + (r - 0x50) / 4] = val;
            return;
        }
        return;
    }
    int32_t t = emu_timer_index(emu, addr);
    if (t < 0) return;
    uint32_t r = addr & 0x3FF;
    const timer_profile_t *profile = timer_profile(emu, t);
    if (!profile) {
        emu->unhandled_peripheral = addr;
        emu->halted = 1;
        return;
    }
    if (!timer_clock_enabled(emu, profile)) return;
    if (!timer_register_supported(profile, r) ||
        (profile->update_only && (((r == 0x00 || r == 0x0c || r == 0x14) && (val & ~1u)) || (r == 0x28 && (val & ~0xffffu))))) {
        emu->unhandled_peripheral = addr;
        emu->halted = 1;
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && (r == 0x24 || r == 0x28 || r == 0x2C)) val &= 0xFFFFu;
    if (f103_encoder_mode(emu, (unsigned)t) && (r == 0x24 || r == 0x28 || r == 0x2c)) val &= 0xffffu;
    if (r == 0x00) {
        if (!(val & 1u)) emu->tim_encoder[t].valid = 0;
        if (f103_encoder_mode(emu, (unsigned)t)) val = (val & ~0x10u) | (emu->tim_cr1[t] & 0x10u);
        emu->tim_cr1[t] = val;
        if (val & 1u)
            emu->tim_active_mask |= (uint8_t)(1u << t);
        else
            emu->tim_active_mask &= (uint8_t)~(1u << t);
        return;
    }
    if (r == 0x04) {
        emu->tim_cr2[t] = val;
        return;
    }
    if (r == 0x08) {
        if ((emu->tim_smcr[t] ^ val) & 7u) emu->tim_encoder[t].valid = 0;
        emu->tim_smcr[t] = val;
        return;
    }
    if (r == 0x0C) {
        emu->tim_dier[t] = val;
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) f103_timer_irq_sync(emu, (unsigned)t);
        timer_update_irq(emu, t, profile);
        return;
    }
    if (r == 0x10) {
        emu->tim_sr[t] &= val;
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) f103_timer_irq_sync(emu, (unsigned)t);
        timer_update_irq(emu, t, profile);
        return;
    } /* rc_w0 */
    if (r == 0x14) {   /* EGR */
        if (val & 1) { /* UG */
            if (emu->tim_cnt[t] != 0) emu->tim_sr[t] |= profile->zero_compare_flags;
            emu->tim_cnt[t] = 0;
            emu->tim_pscnt[t] = 0;
            emu->tim_dir[t] = 1;
            emu->tim_rcr_cnt[t] = emu->tim_rcr[t] & 0xFF;
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
                if (emu->tim_cr1[t] & 0x10u) emu->tim_cnt[t] = emu->tim_arr_eff[t];
                emu->tim_clock_remainder[t] = 0;
                if (!(emu->tim_cr1[t] & 2u)) {
                    timer_update_transfer(emu, t);
                    if (!(emu->tim_cr1[t] & 4u)) emu->tim_sr[t] |= 1u;
                }
            } else if (f103_encoder_mode(emu, (unsigned)t)) {
                if (emu->tim_cr1[t] & 0x10u) emu->tim_cnt[t] = emu->tim_arr_eff[t];
                if (!(emu->tim_cr1[t] & 2u)) {
                    timer_update_transfer(emu, t);
                    if (!(emu->tim_cr1[t] & 4u)) emu->tim_sr[t] |= 1u;
                }
            } else {
                if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && !(emu->tim_cr1[t] & 2u)) timer_update_transfer(emu, t);
                emu->tim_sr[t] |= 1;
            }
            if (profile->update_only) emu->tim_active_psc[t] = emu->tim_psc[t];
        }
        if (val & (1u << 5)) timer_com_event(emu, t); /* COMG */
        for (int ch = 0; ch < 4; ch++) {
            if (val & (uint32_t)(1u << (ch + 1))) emu->tim_sr[t] |= (uint32_t)(1u << (ch + 1));
        }
        if (val & (1u << 7)) emu->tim_sr[t] |= (1u << 7); /* BG */
        if (val & (1u << 6)) emu->tim_sr[t] |= (1u << 6); /* TG */
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) f103_timer_irq_sync(emu, (unsigned)t);
        timer_update_irq(emu, t, profile);
        return;
    }
    if (r == 0x18) {
        emu->tim_ccmr1[t] = val;
        if (!is_ccpc(emu, t)) emu->tim_ccmr1_eff[t] = val;
        if (t == 0 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103) timer_latch_forced_mode(emu, t, 0, emu->tim_ccmr1_eff[t]);
        return;
    }
    if (r == 0x1C) {
        emu->tim_ccmr2[t] = val;
        if (!is_ccpc(emu, t)) emu->tim_ccmr2_eff[t] = val;
        if (t == 0 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103) timer_latch_forced_mode(emu, t, 2, emu->tim_ccmr2_eff[t]);
        return;
    }
    if (r == 0x20) {
        emu->tim_ccer[t] = val;
        if (!is_ccpc(emu, t)) emu->tim_ccer_eff[t] = val;
        return;
    }
    if (r == 0x24) {
        if (emu->tim_cnt[t] != 0 && val == 0) emu->tim_sr[t] |= profile->zero_compare_flags;
        emu->tim_cnt[t] = val;
        return;
    }
    if (r == 0x28) {
        emu->tim_psc[t] = val;
        return;
    }
    if (r == 0x2C) {
        emu->tim_arr[t] = val;
        if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0 || emu->device_type == CORTEX_EMU_DEVICE_STM32F103) &&
            !(emu->tim_cr1[t] & 0x80u))
            emu->tim_arr_eff[t] = val;
        return;
    }
    if (r == 0x30) {
        emu->tim_rcr[t] = val;
        return;
    }
    if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0 || (t == 0 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103)) && r >= 0x34 &&
        r <= 0x40 && !(r & 3u)) {
        uint32_t channel = (r - 0x34) / 4u;
        emu->tim_ccr[t * 4 + channel] = val & 0xFFFFu;
        if (!channel_preload(emu, t, channel)) emu->tim_ccr_eff[t * 4 + channel] = val & 0xFFFFu;
        return;
    }
    if (r == 0x34) {
        emu->tim_ccr[t * 4 + 0] = val;
        return;
    }
    if (r == 0x38) {
        emu->tim_ccr[t * 4 + 1] = val;
        return;
    }
    if (r == 0x3C) {
        emu->tim_ccr[t * 4 + 2] = val;
        return;
    }
    if (r == 0x40) {
        emu->tim_ccr[t * 4 + 3] = val;
        return;
    }
    if (r == 0x44) {
        emu->tim_bdtr[t] = val;
        if (t == 0 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103) timer_update_outputs(emu, 0);
        return;
    }
}

static uint32_t f103_encoder_mode(const cortex_emu_t *emu, unsigned slot) {
    if (emu->device_type != CORTEX_EMU_DEVICE_STM32F103 || (slot != 0 && slot != 1 && slot != 3 && slot != 4)) return 0;
    uint32_t mode = emu->tim_smcr[slot] & 7u;
    return mode <= 3 ? mode : 0;
}

void emu_timer_tick(cortex_emu_t *emu, uint32_t ticks) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        for (int32_t t = 0; t < TIM_N; t++) {
            if (!timer_slot_clock_enabled(emu, t)) continue;
            uint32_t timer_ticks = ticks;
            if (emu->core_type < CORTEX_EMU_CORE_M3 && emu->clock_hclk_hz != 0) {
                uint64_t scaled = (uint64_t)ticks * emu->clock_tim_hz + emu->tim_clock_remainder[t];
                timer_ticks = (uint32_t)(scaled / emu->clock_hclk_hz);
                emu->tim_clock_remainder[t] = (uint32_t)(scaled % emu->clock_hclk_hz);
            }
            uint32_t cr1 = emu->tim_cr1[t];
            if (!(cr1 & 1) || timer_ticks == 0) continue; /* CEN not set */

            uint32_t psc = emu->tim_psc_eff[t];
            uint32_t pscnt = emu->tim_pscnt[t];
            uint32_t remaining = timer_ticks;

            while (remaining > 0) {
                uint32_t psc_left = (psc + 1) - pscnt;
                if (remaining < psc_left) {
                    pscnt += remaining;
                    remaining = 0;
                    break;
                }
                remaining -= psc_left;
                pscnt = 0;
                if (t == 0) emu->tim1_event_cycle = emu->total_cycles + (timer_ticks - remaining);

                uint32_t arr = emu->tim_arr_eff[t];
                if (arr == 0) break;
                uint32_t cnt = emu->tim_cnt[t];
                uint32_t sr = emu->tim_sr[t];
                uint32_t cms = (cr1 >> 5) & 3;
                int update_event = 0;
                int can_fire = 1;

                if (cms != 0) {
                    /* Center-aligned */
                    int32_t dir = emu->tim_dir[t];
                    if (dir >= 0) {
                        cnt++;
                        if (cnt >= arr) {
                            cnt = arr;
                            dir = -1;
                            uint32_t rcr_cnt = emu->tim_rcr_cnt[t];
                            if (rcr_cnt == 0) {
                                update_event = 1;
                                rcr_cnt = emu->tim_rcr[t] & 0xFF;
                            } else
                                rcr_cnt--;
                            emu->tim_rcr_cnt[t] = rcr_cnt;
                        }
                    } else {
                        if (cnt > 0) cnt--;
                        if (cnt == 0) {
                            dir = 1;
                            uint32_t rcr_cnt = emu->tim_rcr_cnt[t];
                            if (rcr_cnt == 0) {
                                update_event = 1;
                                rcr_cnt = emu->tim_rcr[t] & 0xFF;
                            } else
                                rcr_cnt--;
                            emu->tim_rcr_cnt[t] = rcr_cnt;
                        }
                    }
                    emu->tim_dir[t] = dir;
                    /* At a turning point compare uses the new direction. */
                    can_fire = cms == 3 || (cms == 1 && dir < 0) || (cms == 2 && dir > 0);
                    if (can_fire) {
                        for (int ch = 0; ch < (t == 2 ? 1 : 4); ch++) {
                            if (!channel_is_input(emu, t, ch) && cnt == emu->tim_ccr_eff[t * 4 + ch]) {
                                sr |= (uint32_t)(1u << (ch + 1));
                                if (t == 0) {
                                    timer_trace(emu, TIM1_TRACE_COMPARE, (uint32_t)ch + 1u);
                                    if (((emu->tim_cr2[t] >> 4) & 7u) == 3u) timer_trgo_pulse(emu);
                                }
                                if (t == 0 && ch == 3 && (emu->adc_cr & (1u << 2)) != 0 &&
                                    (emu->adc_cr & ((3u << 17) | (7u << 4))) == (2u << 17))
                                    emu_adc_toggle_trigger(emu);
                            }
                        }
                    }
                } else {
                    /* Edge-aligned upcounting */
                    cnt++;
                    if (cnt > arr) {
                        cnt = 0;
                        uint32_t rcr_cnt = emu->tim_rcr_cnt[t];
                        if (rcr_cnt == 0) {
                            update_event = 1;
                            rcr_cnt = emu->tim_rcr[t] & 0xFF;
                        } else
                            rcr_cnt--;
                        emu->tim_rcr_cnt[t] = rcr_cnt;
                    }
                    for (int ch = 0; ch < (t == 2 ? 1 : 4); ch++) {
                        if (!channel_is_input(emu, t, ch) && cnt == emu->tim_ccr_eff[t * 4 + ch]) {
                            sr |= (uint32_t)(1u << (ch + 1));
                            if (t == 0) {
                                timer_trace(emu, TIM1_TRACE_COMPARE, (uint32_t)ch + 1u);
                                if (((emu->tim_cr2[t] >> 4) & 7u) == 3u) timer_trgo_pulse(emu);
                            }
                        }
                    }
                }

                if (t == 0 && can_fire && cnt == (emu->tim_ext[2] & 0xffffu)) sr |= 1u << 16;
                if (update_event) {
                    sr |= 1;
                    timer_update_transfer(emu, t);
                    if (t == 0) {
                        timer_trace(emu, TIM1_TRACE_UPDATE, cnt);
                        if (((emu->tim_cr2[t] >> 4) & 7u) == 2u) timer_trgo_pulse(emu);
                    }
                    if (is_ccpc(emu, t) && (emu->tim_cr2[t] & (1u << 2))) timer_com_event(emu, t);
                }

                emu->tim_cnt[t] = cnt;
                emu->tim_sr[t] = sr;
                if (t == 0) {
                    timer_update_outputs(emu, 1);
                    emu_bldc_tick(emu, 1);
                }

                mm32_timer_irq(emu, t);
                if (update_event && (cr1 & 8u)) {
                    emu->tim_cr1[t] &= ~1u;
                    emu->tim_active_mask &= (uint8_t)~(1u << t);
                    break;
                }
            }
            emu->tim_pscnt[t] = pscnt;
        }
        uint32_t adc_ticks = ticks;
        if (emu->core_type < CORTEX_EMU_CORE_M3 && emu->clock_hclk_hz != 0) {
            uint64_t scaled = (uint64_t)ticks * emu->clock_adc_hz + emu->adc_clock_remainder;
            adc_ticks = (uint32_t)(scaled / emu->clock_hclk_hz);
            emu->adc_clock_remainder = (uint32_t)(scaled % emu->clock_hclk_hz);
        }
        emu_adc_tick(emu, adc_ticks);
        return;
    }
    for (int32_t t = 0; t < TIM_N; t++) {
        const timer_profile_t *profile = timer_profile(emu, t);
        if (!profile) continue;
        if (profile->update_only) {
            timer_tick_update(emu, t, profile, ticks);
            continue;
        }
        uint32_t cr1 = emu->tim_cr1[t];
        if (!(cr1 & 1)) continue; /* CEN not set */
        unsigned encoder = f103_encoder_mode(emu, (unsigned)t);
        if (encoder) {
            f103_encoder_sample(emu, (unsigned)t, encoder, ticks);
            continue;
        }

        uint32_t timer_ticks = ticks;
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
            if (!timer_clock_enabled(emu, profile) || !emu->clock_hclk_hz) continue;
            uint64_t scaled = (uint64_t)ticks * emu->clock_tim_hz + emu->tim_clock_remainder[t];
            timer_ticks = scaled / emu->clock_hclk_hz;
            emu->tim_clock_remainder[t] = scaled % emu->clock_hclk_hz;
        }
        uint32_t psc = emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? emu->tim_psc_eff[t] : emu->tim_psc[t];
        uint32_t pscnt = emu->tim_pscnt[t];
        uint32_t remaining = timer_ticks;

        while (remaining > 0) {
            uint32_t psc_left = (psc + 1) - pscnt;
            if (remaining < psc_left) {
                pscnt += remaining;
                remaining = 0;
                break;
            }
            remaining -= psc_left;
            pscnt = 0;

            int f103_advanced = t == 0 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103;
            uint32_t arr =
                emu->device_type == CORTEX_EMU_DEVICE_STM32C0 || (f103_advanced && (cr1 & 0x80u)) ? emu->tim_arr_eff[t] : emu->tim_arr[t];
            if (arr == 0) break;
            uint32_t cnt = emu->tim_cnt[t];
            uint32_t sr = emu->tim_sr[t];
            uint32_t cms = (cr1 >> 5) & 3;
            int update_event = 0;
            uint32_t output_channels = 0xf;
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
                for (unsigned channel = 0; channel < 4; ++channel) {
                    uint32_t ccmr = channel < 2 ? emu->tim_ccmr1_eff[t] : emu->tim_ccmr2_eff[t];
                    if ((ccmr >> (8u * (channel & 1u))) & 3u) output_channels &= ~(1u << channel);
                }
            }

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
                        if (rcr_cnt == 0) {
                            update_event = 1;
                            rcr_cnt = emu->tim_rcr[t] & 0xFF;
                        } else
                            rcr_cnt--;
                        emu->tim_rcr_cnt[t] = rcr_cnt;
                    }
                } else {
                    if (cnt > 0) cnt--;
                    if (cnt == 0) {
                        dir = 1;
                        uint32_t rcr_cnt = emu->tim_rcr_cnt[t];
                        if (rcr_cnt == 0) {
                            update_event = 1;
                            rcr_cnt = emu->tim_rcr[t] & 0xFF;
                        } else
                            rcr_cnt--;
                        emu->tim_rcr_cnt[t] = rcr_cnt;
                    }
                }
                emu->tim_dir[t] = dir;
                int can_fire = (cms == 3) || (cms == 1 && !was_up) || (cms == 2 && was_up);
                if (can_fire) {
                    for (int ch = 0; ch < 4; ch++) {
                        if ((output_channels & (1u << ch)) && cnt == emu->tim_ccr[t * 4 + ch]) sr |= (uint32_t)(1u << (ch + 1));
                    }
                }
            } else {
                /* Edge-aligned upcounting */
                uint32_t down = emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && (cr1 & 0x10u);
                uint32_t overflow = down ? cnt == 0u : cnt >= arr;
                cnt = down ? (overflow ? arr : cnt - 1u) : (overflow ? 0u : cnt + 1u);
                if (overflow) {
                    uint32_t rcr_cnt = emu->tim_rcr_cnt[t];
                    if (rcr_cnt == 0) {
                        update_event = 1;
                        rcr_cnt = emu->tim_rcr[t] & 0xFF;
                    } else
                        rcr_cnt--;
                    emu->tim_rcr_cnt[t] = rcr_cnt;
                }
                for (int ch = 0; ch < 4; ch++) {
                    if ((output_channels & (1u << ch)) && cnt == emu->tim_ccr[t * 4 + ch]) sr |= (uint32_t)(1u << (ch + 1));
                }
            }

            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && update_event && (cr1 & 2u)) update_event = 0;
            if (update_event) {
                sr |= 1;
                if (!(cr1 & 2u) && ((emu->tim_cr2[t] >> 4) & 7u) == 2u) emu_adc_timer_trigger(emu, (unsigned)t);
                if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
                    timer_update_transfer(emu, t);
                    psc = emu->tim_psc_eff[t];
                    if (cr1 & 8u) {
                        emu->tim_cr1[t] &= ~1u;
                        emu->tim_active_mask &= (uint8_t)~(1u << t);
                        emu->tim_active_mask &= (uint8_t)~(1u << t);
                    }
                }
                if (f103_advanced && !(cr1 & 2u)) timer_update_transfer(emu, t);
                if (is_ccpc(emu, t) && (emu->tim_cr2[t] & (1u << 2))) timer_com_event(emu, t);
            }

            if (t == 0 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103) timer_latch_compare(emu, t, cnt);
            emu->tim_cnt[t] = cnt;
            emu->tim_sr[t] = sr;
            if (f103_advanced && !psc) timer_update_outputs(emu, 1);
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) timer_update_irq(emu, t, profile);

            uint32_t dier = emu->tim_dier[t];
            uint32_t pending = sr & dier;
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
                f103_timer_irq_sync(emu, (unsigned)t);
            } else if (pending != 0) {
                if (emu->core_type >= CORTEX_EMU_CORE_M3) {
                    /* STM32F103 IRQ mapping */
                    if (t == 0) {
                        if (pending & 1) emu->nvic_pending |= (1u << 25);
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
                    } else if (t == 6 && (emu->device_type == CORTEX_EMU_DEVICE_STM32C0)) {
                        emu->nvic_pending |= (1u << 22);
                    }
                }
            }
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && !(emu->tim_cr1[t] & 1u)) break;
        }
        emu->tim_pscnt[t] = pscnt;
    }
}

void emu_timer_reset(cortex_emu_t *emu) {
    emu->tim_active_mask = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        for (int32_t t = 0; t < TIM_N; t++) emu_timer_reset_one(emu, t);
        return;
    }
    for (int32_t t = 0; t < TIM_N; t++) {
        const timer_profile_t *profile = timer_profile(emu, t);
        emu->tim_cr1[t] = 0;
        emu->tim_oc_ref_latch[t] = 0;
        emu->tim_cr2[t] = 0;
        emu->tim_smcr[t] = 0;
        emu->tim_dier[t] = 0;
        emu->tim_sr[t] = 0;
        emu->tim_ccmr1[t] = 0;
        emu->tim_ccmr2[t] = 0;
        emu->tim_ccer[t] = 0;
        emu->tim_cnt[t] = 0;
        emu->tim_psc[t] = 0;
        emu->tim_arr[t] = emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (t == 0 || t == 1 || t == 3 || t == 4)
                              ? 0xffffu
                              : (profile ? profile->reset_arr : 0);
        emu->tim_rcr[t] = 0;
        emu->tim_bdtr[t] = 0;
        emu->tim_pscnt[t] = 0;
        emu->tim_active_psc[t] = 0;
        emu->tim_psc_eff[t] = 0;
        emu->tim_arr_eff[t] = emu->tim_arr[t];
        emu->tim_encoder[t].valid = 0;
        emu->tim_clock_remainder[t] = 0;
        emu->tim_clock_phase[t] = 0;
        emu->tim_irq_asserted[t] = 0;
        emu->tim_dir[t] = 1;
        emu->tim_ccmr1_eff[t] = 0;
        emu->tim_ccmr2_eff[t] = 0;
        emu->tim_ccer_eff[t] = 0;
        emu->tim_rcr_cnt[t] = 0;
        for (int ch = 0; ch < 4; ch++) {
            emu->tim_ccr[t * 4 + ch] = 0;
            emu->tim_ccr_eff[t * 4 + ch] = 0;
        }
    }
}

static void timer_trace(cortex_emu_t *emu, uint32_t event, uint32_t data) {
    if (!emu->tim1_trace_enabled || emu->tim1_trace_count >= TIM1_TRACE_MAX) return;
    uint32_t i = emu->tim1_trace_count++ * 4u;
    emu->tim1_trace_log[i] = (uint32_t)emu->tim1_event_cycle;
    emu->tim1_trace_log[i + 1] = (uint32_t)(emu->tim1_event_cycle >> 32);
    emu->tim1_trace_log[i + 2] = event;
    emu->tim1_trace_log[i + 3] = data;
}

static void tim3_trace_access(cortex_emu_t *emu, uint32_t access, emu_reg_offset_t reg, uint32_t value) {
    if (!emu->tim3_trace_enabled || emu->tim3_trace_count >= TIM3_TRACE_MAX) return;
    uint32_t index = emu->tim3_trace_count++ * 4u;
    emu->tim3_trace_log[index] = (uint32_t)emu->total_cycles;
    emu->tim3_trace_log[index + 1] = (uint32_t)(emu->total_cycles >> 32);
    emu->tim3_trace_log[index + 2] = access;
    emu->tim3_trace_log[index + 3] = (reg << 24) | (value & 0x00ffffffu);
}

static int timer_adc_uses_tim1_trgo(const cortex_emu_t *emu) {
    return (emu->adc_cr & (1u << 2)) && (emu->adc_cr & ((3u << 17) | (7u << 4))) == (1u << 17);
}

static void timer_trgo_set(cortex_emu_t *emu, uint32_t level) {
    level &= 1u;
    if (level == emu->tim1_trgo_level) return;
    emu->tim1_trgo_level = level;
    timer_trace(emu, TIM1_TRACE_TRIGGER, level);
    if (timer_adc_uses_tim1_trgo(emu)) emu_adc_toggle_trigger(emu);
}

static void timer_trgo_pulse(cortex_emu_t *emu) {
    timer_trgo_set(emu, 1);
    timer_trgo_set(emu, 0);
}

static int timer_slot_clock_enabled(const cortex_emu_t *emu, int32_t t) {
    if (emu->core_type >= CORTEX_EMU_CORE_M3) return 1;
    if (t == 0) return (emu->rcc_apb1enr & (1u << 2)) != 0;
    if (t == 1) return (emu->rcc_apb1enr & (1u << 1)) != 0;           /* MM32F0010 TIM3 */
    if (t == 2 || t == 5) return (emu->rcc_apb1enr & (1u << 3)) != 0; /* MM32F0010 TIM14 */
    return 1;
}

static int channel_preload(const cortex_emu_t *emu, int32_t t, int ch) {
    uint32_t ccmr = ch < 2 ? emu->tim_ccmr1[t] : emu->tim_ccmr2[t];
    return (ccmr & (1u << (((ch & 1) * 8) + 3))) != 0;
}

static int channel_is_input(const cortex_emu_t *emu, int32_t t, int ch) {
    uint32_t ccmr = ch < 2 ? emu->tim_ccmr1[t] : emu->tim_ccmr2[t];
    return ((ccmr >> ((uint32_t)(ch & 1) * 8u)) & 3u) != 0u;
}

static void timer_latch_forced_mode(cortex_emu_t *emu, int32_t timer, unsigned first_channel, uint32_t config) {
    for (unsigned channel = first_channel; channel < first_channel + 2; ++channel, config >>= 8) {
        if (config & 3u) continue;
        unsigned mode = (config >> 4) & 7u;
        if (mode == 4) emu->tim_oc_ref_latch[timer] &= ~(1u << channel);
        if (mode == 5) emu->tim_oc_ref_latch[timer] |= 1u << channel;
    }
}

static void timer_latch_compare(cortex_emu_t *emu, int32_t timer, uint32_t count) {
    for (unsigned channel = 0; channel < 4; ++channel) {
        uint32_t config = (channel < 2 ? emu->tim_ccmr1_eff[timer] : emu->tim_ccmr2_eff[timer]) >> (8 * (channel & 1u));
        if ((config & 3u) || count != emu->tim_ccr[4 * timer + channel]) continue;
        unsigned mode = (config >> 4) & 7u;
        if (mode == 1) emu->tim_oc_ref_latch[timer] |= 1u << channel;
        if (mode == 2) emu->tim_oc_ref_latch[timer] &= ~(1u << channel);
        if (mode == 3) emu->tim_oc_ref_latch[timer] ^= 1u << channel;
    }
}

static uint32_t timer_oc_ref(const cortex_emu_t *emu, int32_t t, int ch) {
    uint32_t ccmr = ch < 2 ? emu->tim_ccmr1_eff[t] : emu->tim_ccmr2_eff[t];
    uint32_t shift = (uint32_t)(ch & 1) * 8u;
    if (((ccmr >> shift) & 3u) != 0u) return 0; /* Input channel. */

    uint32_t mode = (ccmr >> (shift + 4u)) & 7u;
    uint32_t cnt = emu->tim_cnt[t];
    uint32_t ccr = emu->tim_ccr_eff[t * 4 + ch];
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (mode < 4) return (emu->tim_oc_ref_latch[t] >> ch) & 1u;
        if (mode >= 6 && (emu->tim_cr1[t] & 0x60u) && emu->tim_dir[t] < 0) return mode == 6 ? cnt <= ccr : cnt > ccr;
    }
    switch (mode) {
        case 0: return 0;          /* Frozen; match-event state is not retained yet. */
        case 4: return 0;          /* Forced inactive. */
        case 5: return 1;          /* Forced active. */
        case 6: return cnt < ccr;  /* PWM mode 1. */
        case 7: return cnt >= ccr; /* PWM mode 2. */
        default: return 0;         /* Match-driven modes need retained state. */
    }
}

uint32_t emu_mm32_timer_pin_level(const cortex_emu_t *emu, unsigned timer, unsigned channel, unsigned complement) {
    unsigned shift = 4u * channel;
    uint32_t control = emu->tim_ccer_eff[timer] >> shift;
    if (timer == 0) {
        if (channel < 3) {
            uint32_t bit = 1u << (channel * 2u + complement);
            return (emu->tim1_output_enable & emu->tim1_output_state & bit) != 0;
        }
        if (!(emu->tim_bdtr[0] & 0x8000u)) return 0;
    }
    if (!(control & 1u)) return 0;
    return timer_oc_ref(emu, (int32_t)timer, (int)channel) ^ ((control >> 1) & 1u);
}

uint32_t emu_tim1_reference_state(const cortex_emu_t *emu) {
    uint32_t state = 0;
    for (int ch = 0; ch < 3; ch++) state |= timer_oc_ref(emu, 0, ch) << ch;
    return state;
}

static void timer_desired_outputs(const cortex_emu_t *emu, uint32_t *state_out, uint32_t *enable_out) {
    uint32_t state = 0, enable = 0;
    uint32_t ccer = emu->tim_ccer_eff[0];
    uint32_t bdtr = emu->tim_bdtr[0];
    uint32_t moe = (bdtr >> 15) & 1u;
    for (int ch = 0; ch < 3; ch++) {
        uint32_t shift = (uint32_t)ch * 4u;
        uint32_t pair_shift = (uint32_t)ch * 2u;
        uint32_t main_enabled = (ccer >> shift) & 1u;
        uint32_t comp_enabled = (ccer >> (shift + 2u)) & 1u;
        uint32_t ref = timer_oc_ref(emu, 0, ch);
        if (moe) {
            if (main_enabled) {
                enable |= 1u << pair_shift;
                state |= (ref ^ ((ccer >> (shift + 1u)) & 1u)) << pair_shift;
            } else if ((bdtr & (1u << 11)) && comp_enabled) { /* OSSR */
                enable |= 1u << pair_shift;
                state |= ((ccer >> (shift + 1u)) & 1u) << pair_shift;
            }
            if (comp_enabled) {
                enable |= 1u << (pair_shift + 1u);
                state |= ((ref ^ 1u) ^ ((ccer >> (shift + 3u)) & 1u)) << (pair_shift + 1u);
            } else if ((bdtr & (1u << 11)) && main_enabled) { /* OSSR */
                enable |= 1u << (pair_shift + 1u);
                state |= ((ccer >> (shift + 3u)) & 1u) << (pair_shift + 1u);
            }
        } else if ((bdtr & (1u << 10)) && (main_enabled || comp_enabled)) { /* OSSI */
            enable |= 3u << pair_shift;
            state |= ((emu->tim_cr2[0] >> (8u + pair_shift)) & 3u) << pair_shift;
        }
    }
    *state_out = state;
    *enable_out = enable;
}

static uint32_t timer_deadtime_ticks(uint32_t dtg) {
    if (dtg == 0) return 0;
    if ((dtg & 0x80u) == 0) return dtg + 1u;
    if ((dtg & 0xc0u) == 0x80u) return ((dtg & 0x3fu) + 65u) * 2u;
    if ((dtg & 0xe0u) == 0xc0u) return ((dtg & 0x1fu) + 33u) * 8u;
    return ((dtg & 0x1fu) + 33u) * 16u;
}

static void timer_update_outputs(cortex_emu_t *emu, uint32_t elapsed_ticks) {
    uint32_t old_state = emu->tim1_output_state;
    uint32_t old_enable = emu->tim1_output_enable;
    uint32_t references = emu_tim1_reference_state(emu);
    if (references != emu->tim1_reference_last) {
        emu->tim1_reference_last = references;
        timer_trace(emu, TIM1_TRACE_REFERENCE, references);
    }
    uint32_t desired, desired_enable;
    timer_desired_outputs(emu, &desired, &desired_enable);
    uint32_t code = emu->tim_bdtr[0] & 0xffu;
    uint32_t deadtime = timer_deadtime_ticks(code);
    int f103 = emu->device_type == CORTEX_EMU_DEVICE_STM32F103;
    if (f103 && code) {
        uint32_t scale = code < 128 ? 1u : code < 192 ? 2u : code < 224 ? 8u : 16u;
        uint32_t ckd = (emu->tim_cr1[0] >> 8) & 3u;
        deadtime = (deadtime - scale) << (ckd < 3 ? ckd : 2u);
    }

    for (int ch = 0; ch < 3; ch++) {
        uint32_t mask = 3u << (ch * 2);
        uint32_t wanted = desired & mask;
        uint32_t enabled = desired_enable & mask;
        uint32_t inactive =
            f103 ? (((emu->tim_ccer_eff[0] >> (ch * 4 + 1)) & 1u) | ((emu->tim_ccer_eff[0] >> (ch * 4 + 2)) & 2u)) << (ch * 2) : 0;
        if (enabled == 0) { /* MOE/OSSI shutdown must be asynchronous. */
            emu->tim1_output_state &= ~mask;
            emu->tim1_output_enable &= ~mask;
            emu->tim1_pending_state[ch] = 0;
            emu->tim1_deadtime_count[ch] = 0;
            continue;
        }
        if (deadtime == 0 || (enabled & mask) != mask) {
            emu->tim1_output_state = (emu->tim1_output_state & ~mask) | wanted;
            emu->tim1_output_enable = (emu->tim1_output_enable & ~mask) | enabled;
            emu->tim1_pending_state[ch] = wanted;
            emu->tim1_deadtime_count[ch] = 0;
            continue;
        }
        if (emu->tim1_deadtime_count[ch] != 0) {
            if (f103 && emu->tim1_pending_state[ch] != wanted) {
                emu->tim1_pending_state[ch] = wanted;
                emu->tim1_deadtime_count[ch] = deadtime;
                continue;
            }
            emu->tim1_pending_state[ch] = wanted;
            uint32_t count = emu->tim1_deadtime_count[ch];
            count = elapsed_ticks >= count ? 0 : count - elapsed_ticks;
            emu->tim1_deadtime_count[ch] = count;
            if (count == 0) emu->tim1_output_state = (emu->tim1_output_state & ~mask) | wanted;
            continue;
        }
        if ((emu->tim1_output_state & mask) != wanted) {
            emu->tim1_output_state = (emu->tim1_output_state & ~mask) | inactive;
            emu->tim1_output_enable = (emu->tim1_output_enable & ~mask) | enabled;
            emu->tim1_pending_state[ch] = wanted;
            emu->tim1_deadtime_count[ch] = deadtime;
        }
    }
    if (old_state != emu->tim1_output_state || old_enable != emu->tim1_output_enable)
        timer_trace(emu, TIM1_TRACE_OUTPUT, (emu->tim1_output_enable << 8) | emu->tim1_output_state);

    uint32_t mms = (emu->tim_cr2[0] >> 4) & 7u;
    if (mms == 1)
        timer_trgo_set(emu, emu->tim_cr1[0] & 1u);
    else if (mms >= 4) {
        uint32_t ch = mms - 4u;
        timer_trgo_set(emu, timer_oc_ref(emu, 0, (int)ch));
    } else
        timer_trgo_set(emu, 0); /* Pulse modes idle low between events. */
}

uint32_t emu_tim1_output_state(const cortex_emu_t *emu) { return emu->tim1_output_state; }

uint32_t emu_tim1_output_enable(const cortex_emu_t *emu) { return emu->tim1_output_enable; }

static void timer_update_transfer(cortex_emu_t *emu, int32_t t) {
    emu->tim_psc_eff[t] = emu->tim_psc[t];
    if (emu->tim_cr1[t] & (1u << 7)) emu->tim_arr_eff[t] = emu->tim_arr[t];
    for (int ch = 0; ch < 4; ch++) {
        if (channel_preload(emu, t, ch)) emu->tim_ccr_eff[t * 4 + ch] = emu->tim_ccr[t * 4 + ch];
    }
}

void emu_timer_reset_one(cortex_emu_t *emu, int32_t t) {
    if (t < 0 || t >= TIM_N) return;
    emu->tim_oc_ref_latch[t] = 0;
    emu->tim_cr1[t] = 0;
    emu->tim_active_mask &= (uint8_t)~(1u << t);
    emu->tim_cr2[t] = 0;
    emu->tim_smcr[t] = 0;
    emu->tim_dier[t] = 0;
    emu->tim_sr[t] = 0;
    emu->tim_ccmr1[t] = 0;
    emu->tim_ccmr2[t] = 0;
    emu->tim_ccer[t] = 0;
    emu->tim_cnt[t] = 0;
    emu->tim_psc[t] = 0;
    emu->tim_arr[t] = (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 || emu->device_type == CORTEX_EMU_DEVICE_STM32F103) ? 0xffffu : 0;
    emu->tim_rcr[t] = 0;
    emu->tim_bdtr[t] = 0;
    emu->tim_pscnt[t] = 0;
    emu->tim_psc_eff[t] = 0;
    emu->tim_arr_eff[t] = emu->tim_arr[t];
    emu->tim_encoder[t].valid = 0;
    emu->tim_active_psc[t] = 0;
    emu->tim_clock_phase[t] = 0;
    emu->tim_dir[t] = 1;
    emu->tim_ccmr1_eff[t] = 0;
    emu->tim_ccmr2_eff[t] = 0;
    emu->tim_ccer_eff[t] = 0;
    emu->tim_rcr_cnt[t] = 0;
    emu->tim_irq_asserted[t] = 0;
    emu->tim_clock_remainder[t] = 0;
    for (int ch = 0; ch < 4; ch++) {
        emu->tim_ccr[t * 4 + ch] = 0;
        emu->tim_ccr_eff[t * 4 + ch] = 0;
    }
    for (int ext = 0; ext < 9; ext++) emu->tim_ext[t * 9 + ext] = 0;
    if (t != 0) return;
    emu->tim1_output_state = 0;
    emu->tim1_output_enable = 0;
    for (int ch = 0; ch < 3; ch++) {
        emu->tim1_pending_state[ch] = 0;
        emu->tim1_deadtime_count[ch] = 0;
    }
    emu->tim1_reference_last = 0;
    emu->tim1_trgo_level = 0;
    emu->tim1_event_cycle = 0;
    emu->tim1_trace_count = 0;
    emu->tim1_trace_enabled = 0;
}

typedef struct {
    uint8_t port, pin;
} f103_timer_pin;

static bool f103_encoder_routes(const cortex_emu_t *emu, unsigned slot, f103_timer_pin pins[3]) {
    uint32_t remap = emu->afio_mapr;
    unsigned config;
    switch (slot) {
        case 0:
            config = (remap >> 6) & 3u;
            if (config == 2) return false;
            pins[0] = config == 3 ? (f103_timer_pin){5, 9} : (f103_timer_pin){0, 8};
            pins[1] = config == 3 ? (f103_timer_pin){5, 11} : (f103_timer_pin){0, 9};
            pins[2] = config == 3 ? (f103_timer_pin){5, 13} : (f103_timer_pin){0, 10};
            return true;
        case 1:
            config = (remap >> 10) & 3u;
            if (config == 1) return false;
            pins[0] = config == 2 ? (f103_timer_pin){1, 4} : (f103_timer_pin){config == 3 ? 2 : 0, 6};
            pins[1] = config == 2 ? (f103_timer_pin){1, 5} : (f103_timer_pin){config == 3 ? 2 : 0, 7};
            pins[2] = config == 3 ? (f103_timer_pin){2, 8} : (f103_timer_pin){1, 0};
            return true;
        case 3:
            config = (remap >> 8) & 3u;
            pins[0] = (f103_timer_pin){0, config & 1u ? 15 : 0};
            pins[1] = config & 1u ? (f103_timer_pin){1, 3} : (f103_timer_pin){0, 1};
            pins[2] = config & 2u ? (f103_timer_pin){1, 10} : (f103_timer_pin){0, 2};
            return true;
        case 4:
            config = (remap >> 12) & 1u;
            for (unsigned channel = 0; channel < 3; ++channel)
                pins[channel] = (f103_timer_pin){config ? 4 : 1, (config ? 12 : 6) + channel};
            return true;
        default: return false;
    }
}

static uint32_t f103_input_levels(const cortex_emu_t *emu, unsigned slot, const f103_timer_pin pins[3], unsigned changed_port,
                                  uint32_t snapshot) {
    uint32_t raw[3];
    for (unsigned channel = 0; channel < 3; ++channel) {
        f103_timer_pin pin = pins[channel];
        raw[channel] = ((pin.port == changed_port ? snapshot : emu->gpio_idr[pin.port]) >> pin.pin) & 1u;
    }
    if (emu->tim_cr2[slot] & (1u << 7)) raw[0] ^= raw[1] ^ raw[2];
    uint32_t ccer = emu->tim_ccer_eff[slot];
    uint32_t levels = 0;
    for (unsigned channel = 0; channel < 2; ++channel) {
        unsigned level = raw[channel] ^ ((ccer >> (4 * channel + 1)) & 1u);
        levels |= level << channel;
    }
    return levels;
}

static bool f103_encoder_clock(const cortex_emu_t *emu, unsigned slot) {
    return slot == 0 ? (emu->rcc_apb2enr & (1u << 11)) != 0 : (emu->rcc_apb1enr & (1u << (slot == 3 ? 0 : slot == 1 ? 1 : 2))) != 0;
}

static uint32_t f103_timer_irq_lines(const cortex_emu_t *emu, unsigned slot) {
    uint32_t pending = emu->tim_sr[slot] & emu->tim_dier[slot] & 0xffu;
    if (slot == 0) {
        return ((pending & 1u ? 1u : 0u) << 25) | ((pending & 0x1eu ? 1u : 0u) << 27) | ((pending & 0x60u ? 1u : 0u) << 26) |
               ((pending & 0x80u ? 1u : 0u) << 24);
    } else if (pending) {
        if (slot == 3) return 1u << 28;
        if (slot == 1) return 1u << 29;
        if (slot == 4) return 1u << 30;
    }
    return 0;
}

static void f103_timer_irq_sync(cortex_emu_t *emu, unsigned slot) {
    uint32_t asserted = f103_timer_irq_lines(emu, slot);
    emu->nvic_pending |= asserted & ~emu->tim_irq_asserted[slot];
    emu->tim_irq_asserted[slot] = asserted;
}

static void f103_encoder_edge(cortex_emu_t *emu, unsigned slot, uint32_t mode, uint32_t changed, uint32_t levels) {
    if (changed != 1u && changed != 2u) return;

    bool equal = levels == 0 || levels == 3;
    bool up = changed == 1u ? !equal : equal;
    emu->tim_cr1[slot] = (emu->tim_cr1[slot] & ~0x10u) | (up ? 0u : 0x10u);
    uint32_t cr1 = emu->tim_cr1[slot];
    uint32_t arr = ((cr1 & 0x80u) ? emu->tim_arr_eff[slot] : emu->tim_arr[slot]) & 0xffffu;
    if (arr && (mode == 3 || changed == (mode == 1 ? 2u : 1u))) {
        if (emu->tim_pscnt[slot]++ >= emu->tim_psc_eff[slot]) {
            emu->tim_pscnt[slot] = 0;
            uint32_t count = emu->tim_cnt[slot];
            bool wrap = up ? count >= arr : count == 0;
            emu->tim_cnt[slot] = up ? (wrap ? 0 : count + 1) : (wrap ? arr : count - 1);
            if (wrap) {
                if (slot == 0 && emu->tim_rcr_cnt[slot])
                    --emu->tim_rcr_cnt[slot];
                else if (!(cr1 & 2u)) {
                    emu->tim_rcr_cnt[slot] = emu->tim_rcr[slot] & 255u;
                    timer_update_transfer(emu, (int32_t)slot);
                    emu->tim_sr[slot] |= 1u;
                    if (cr1 & 8u) {
                        emu->tim_cr1[slot] &= ~1u;
                        emu->tim_encoder[slot].valid = 0;
                    }
                    if (((emu->tim_cr2[slot] >> 4) & 7u) == 2u) emu_adc_timer_trigger(emu, slot);
                }
            }
            for (unsigned channel = 2; channel < 4; ++channel)
                if (!channel_is_input(emu, (int32_t)slot, (int)channel) &&
                    emu->tim_cnt[slot] == (channel_preload(emu, (int32_t)slot, (int)channel) ? emu->tim_ccr_eff[4 * slot + channel]
                                                                                             : emu->tim_ccr[4 * slot + channel]))
                    emu->tim_sr[slot] |= 2u << channel;
        }
    }
    unsigned source = changed == 1 ? 0 : 1;
    uint32_t ccer = emu->tim_ccer_eff[slot];
    unsigned physical = ((levels >> source) ^ (ccer >> (4 * source + 1))) & 1u;
    for (unsigned channel = 0; channel < 2; ++channel) {
        unsigned config = emu->tim_ccmr1_eff[slot] >> (8 * channel);
        unsigned control = ccer >> (4 * channel);
        if ((config & 3u) != (source == channel ? 1u : 2u) || !(control & 1u) || physical == ((control >> 1) & 1u)) continue;
        unsigned prescale = (config >> 2) & 3u;
        if (++emu->tim_encoder[slot].captures[channel] == (1u << prescale)) {
            emu->tim_encoder[slot].captures[channel] = 0;
            uint32_t flag = 2u << channel;
            if (emu->tim_sr[slot] & flag) emu->tim_sr[slot] |= flag << 8;
            emu->tim_sr[slot] |= flag;
            emu->tim_ccr[4 * slot + channel] = emu->tim_cnt[slot];
        }
    }
    f103_timer_irq_sync(emu, slot);
}

static unsigned f103_filter_code(const cortex_emu_t *emu, unsigned slot, unsigned channel) {
    unsigned config = emu->tim_ccmr1_eff[slot] >> (8 * channel);
    return (config & 3u) ? (config >> 4) & 15u : 0;
}

static void f103_filter_sync(cortex_emu_t *emu, unsigned slot, unsigned mode, unsigned levels) {
    uint32_t ccer = emu->tim_ccer_eff[slot];
    uint32_t key = (emu->tim_ccmr1_eff[slot] & 0xffffu) | (((emu->afio_mapr >> 6) & 127u) << 16) |
                   (((ccer & 3u) | ((ccer >> 2) & 12u)) << 23) | ((emu->tim_cr1[slot] & 0x300u) << 19) |
                   ((emu->tim_cr2[slot] & 0x80u) << 22) | (mode << 30);
    if (emu->tim_encoder[slot].valid && emu->tim_encoder[slot].key == key) return;
    emu->tim_encoder[slot].key = key;
    emu->tim_encoder[slot].valid = 1;
    emu->tim_encoder[slot].levels = (uint8_t)levels;
    for (unsigned channel = 0; channel < 2; ++channel) {
        emu->tim_encoder[slot].phase[channel] = 0;
        emu->tim_encoder[slot].samples[channel] = 0;
        emu->tim_encoder[slot].captures[channel] = 0;
    }
}

static void f103_encoder_sample(cortex_emu_t *emu, unsigned slot, unsigned mode, uint32_t ticks) {
    static const uint8_t divider[] = {1, 1, 1, 1, 2, 2, 4, 4, 8, 8, 16, 16, 16, 32, 32, 32};
    static const uint8_t required[] = {1, 2, 4, 8, 6, 8, 6, 8, 6, 8, 5, 6, 8, 5, 6, 8};
    f103_timer_pin pins[3];
    if (!f103_encoder_clock(emu, slot) || !f103_encoder_routes(emu, slot, pins)) {
        emu->tim_encoder[slot].valid = 0;
        return;
    }
    unsigned input = f103_input_levels(emu, slot, pins, GPIO_PORTS, 0);
    f103_filter_sync(emu, slot, mode, input);
    unsigned apb = (emu->rcc_cfgr >> (slot == 0 ? 11 : 8)) & 7u;
    unsigned ckd = (emu->tim_cr1[slot] >> 8) & 3u;
    unsigned stable = emu->tim_encoder[slot].levels;
    uint64_t when[2] = {UINT64_MAX, UINT64_MAX};
    for (unsigned channel = 0; channel < 2; ++channel) {
        unsigned code = f103_filter_code(emu, slot, channel);
        if (!code) continue;
        unsigned period = divider[code] << ((apb > 4 ? apb - 4 : 0) + (code >= 4 ? (ckd > 2 ? 2 : ckd) : 0));
        unsigned phase = emu->tim_encoder[slot].phase[channel] % period;
        uint64_t elapsed = (uint64_t)phase + ticks;
        emu->tim_encoder[slot].phase[channel] = (uint16_t)(elapsed % period);
        uint64_t samples = elapsed / period;
        if (samples == 0) continue;
        if (!((stable ^ input) & (1u << channel))) {
            emu->tim_encoder[slot].samples[channel] = 0;
            continue;
        }
        unsigned remaining = required[code] - emu->tim_encoder[slot].samples[channel];
        if (samples >= remaining) {
            when[channel] = (uint64_t)remaining * period - phase;
            emu->tim_encoder[slot].samples[channel] = 0;
        } else
            emu->tim_encoder[slot].samples[channel] += (uint8_t)samples;
    }
    for (unsigned event = 0; event < 2; ++event) {
        uint64_t next = when[0] < when[1] ? when[0] : when[1];
        if (next == UINT64_MAX) break;
        unsigned changed = 0;
        for (unsigned channel = 0; channel < 2; ++channel)
            if (when[channel] == next) {
                changed |= 1u << channel;
                when[channel] = UINT64_MAX;
            }
        stable ^= changed;
        if (emu->tim_cr1[slot] & 1u) f103_encoder_edge(emu, slot, mode, changed, stable);
    }
    emu->tim_encoder[slot].levels = (uint8_t)stable;
}

static void mm32_timer_inputs_changed(cortex_emu_t *emu, uint32_t port, uint32_t old, uint32_t value) {
    if (port != 0) return;
    static const struct {
        uint8_t pin, af, timer, input;
    } routes[] = {
        {6, 1, 0, 0}, {8, 1, 0, 1}, {10, 1, 0, 2}, {9, 2, 0, 0}, {6, 4, 0, 2}, {7, 4, 0, 3}, {2, 4, 1, 1},
    };
    for (unsigned i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        unsigned pin = routes[i].pin, slot = routes[i].timer;
        uint32_t bit = 1u << pin;
        if (!((old ^ value) & bit) || !timer_slot_clock_enabled(emu, (int32_t)slot) || !(emu->tim_cr1[slot] & 1u)) continue;
        unsigned shift = 4u * (pin & 7u);
        uint32_t mode = pin < 8 ? emu->gpio_crl[0] : emu->gpio_crh[0];
        uint32_t af = pin < 8 ? emu->gpio_afrl[0] : emu->gpio_afrh[0];
        if (((mode >> shift) & 3u) || !((mode >> shift) & 12u) || ((af >> shift) & 15u) != routes[i].af) continue;
        for (unsigned ch = 0; ch < 4; ++ch) {
            uint32_t ccmr = ch < 2 ? emu->tim_ccmr1_eff[slot] : emu->tim_ccmr2_eff[slot];
            uint32_t config = (ccmr >> (8u * (ch & 1u))) & 0xffu;
            if (config != 1u && config != 2u) continue;
            unsigned input = config == 1u ? ch : ch ^ 1u;
            uint32_t control = emu->tim_ccer_eff[slot] >> (4u * ch);
            if (input != routes[i].input || !(control & 1u)) continue;
            int falling = !(value & bit);
            if (falling != ((control & 2u) != 0u)) continue;
            emu->tim_ccr[slot * 4u + ch] = emu->tim_cnt[slot];
            emu->tim_sr[slot] |= 1u << (1u + ch);
            mm32_timer_irq(emu, (int32_t)slot);
        }
    }
}

void emu_timers_pins_changed(cortex_emu_t *emu, uint32_t port, uint32_t old, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        mm32_timer_inputs_changed(emu, port, old, val);
        if (port == 0 && ((old ^ val) & (1u << 4)) && timer_slot_clock_enabled(emu, 0) && mm32_break_active(emu)) mm32_apply_break(emu);
        return;
    }
    if (emu->device_type != CORTEX_EMU_DEVICE_STM32F103) return;
    uint32_t changed = (old ^ val) & 0xffffu;
    if (!changed) return;

    for (unsigned slot = 0; slot <= 4; ++slot) {
        unsigned mode = f103_encoder_mode(emu, slot);
        f103_timer_pin pins[3];
        if (!mode || !(emu->tim_cr1[slot] & 1u) || !f103_encoder_clock(emu, slot) || !f103_encoder_routes(emu, slot, pins)) continue;
        uint32_t before = f103_input_levels(emu, slot, pins, port, old);
        uint32_t after = f103_input_levels(emu, slot, pins, port, val);
        f103_filter_sync(emu, slot, mode, before);
        unsigned stable = emu->tim_encoder[slot].levels;
        unsigned immediate = (f103_filter_code(emu, slot, 0) ? 0u : 1u) | (f103_filter_code(emu, slot, 1) ? 0u : 2u);
        unsigned next = (stable & ~immediate) | (after & immediate);
        f103_encoder_edge(emu, slot, mode, stable ^ next, next);
        emu->tim_encoder[slot].levels = (uint8_t)next;
    }

    /* TIM1..TIM4 Input Capture on Profile A / LQFP48 default routes */
    static const struct {
        uint8_t port, pin, slot, ch;
    } ic_routes[] = {
        {0, 8, 0, 0}, {0, 9, 0, 1}, {0, 10, 0, 2},               /* TIM1 CH1..3: PA8..PA10 */
        {0, 0, 3, 0}, {0, 1, 3, 1}, {0, 2, 3, 2},  {0, 3, 3, 3}, /* TIM2 CH1..4: PA0..PA3 */
        {0, 6, 1, 0}, {0, 7, 1, 1}, {1, 0, 1, 2},                /* TIM3 CH1..3: PA6,PA7,PB0 */
        {1, 6, 4, 0}, {1, 7, 4, 1}, {1, 8, 4, 2},  {1, 9, 4, 3}  /* TIM4 CH1..4: PB6..PB9 */
    };
    for (unsigned i = 0; i < sizeof(ic_routes) / sizeof(ic_routes[0]); ++i) {
        if (ic_routes[i].port != port) continue;
        uint32_t bit = 1u << ic_routes[i].pin;
        if (!(changed & bit)) continue;
        unsigned slot = ic_routes[i].slot, ch = ic_routes[i].ch;
        uint32_t clk = slot == 0u ? (emu->rcc_apb2enr & (1u << 11)) : (emu->rcc_apb1enr & (1u << (slot == 3u ? 0u : slot == 1u ? 1u : 2u)));
        if (!clk || !(emu->tim_cr1[slot] & 1u)) continue;
        if (f103_encoder_mode(emu, slot) && ch < 2u) continue;
        uint32_t ccmr = ch < 2u ? emu->tim_ccmr1_eff[slot] : emu->tim_ccmr2_eff[slot];
        uint32_t ccs = (ccmr >> ((ch & 1u) * 8u)) & 3u;
        uint32_t ccer = emu->tim_ccer_eff[slot] >> (ch * 4u);
        if (ccs != 1u || !(ccer & 1u)) continue; /* CCxS=01 (TIx) & CCxE=1 */
        uint32_t falling = (ccer >> 1u) & 1u;
        uint32_t is_rise = !(old & bit) && (val & bit);
        uint32_t is_fall = (old & bit) && !(val & bit);
        if ((falling && is_fall) || (!falling && is_rise)) {
            emu->tim_ccr[slot * 4u + ch] = emu->tim_cnt[slot];
            emu->tim_sr[slot] |= 1u << (ch + 1u);
        }
    }

    /* TIM2 ETR External Clock Mode 2 on PA0 (TIM2_REMAP bit 0 == 0) */
    if (port == 0u && (changed & 1u) && !(emu->afio_mapr & (1u << 8)) && !f103_encoder_mode(emu, 3) && (emu->rcc_apb1enr & 1u) &&
        (emu->tim_cr1[3] & 1u) && (emu->tim_smcr[3] & (1u << 14))) {
        uint32_t etp = (emu->tim_smcr[3] >> 15u) & 1u;
        uint32_t active_edge = etp ? ((old & 1u) && !(val & 1u)) : (!(old & 1u) && (val & 1u));
        if (active_edge) {
            uint32_t arr = emu->tim_arr[3] ? emu->tim_arr[3] : 0xffffu;
            if (emu->tim_cnt[3] >= arr) {
                emu->tim_cnt[3] = 0u;
                emu->tim_sr[3] |= 1u;
            } else {
                emu->tim_cnt[3]++;
            }
        }
    }

    /* TIM1 BKIN on PA6 (TIM1_REMAP=01) or PB12 (TIM1_REMAP=00) */
    uint32_t tim1_remap = (emu->afio_mapr >> 6u) & 3u;
    uint32_t bkin_port = tim1_remap == 1u ? 0u : 1u;
    uint32_t bkin_pin = tim1_remap == 1u ? 6u : 12u;
    if (port == bkin_port && (emu->rcc_apb2enr & (1u << 11)) && (emu->tim_bdtr[0] & (1u << 12))) {
        uint32_t active_high = (emu->tim_bdtr[0] >> 13u) & 1u;
        uint32_t level = (val >> bkin_pin) & 1u;
        if (level == active_high) {
            emu->tim_bdtr[0] &= ~(1u << 15u); /* clear MOE */
            emu->tim_sr[0] |= 1u << 7u;       /* set BIF */
        }
    }
}
