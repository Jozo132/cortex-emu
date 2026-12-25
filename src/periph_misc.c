#include "cortex_emu_internal.h"
static double wrap_unit(double value);
static double trapezoid(double angle);
static uint32_t clamp_adc(double value);
static void update_halls(cortex_emu_t *emu, double electrical_angle);
#define TWO_PI 6.28318530717958647692
#define DM_SHUNT_OHMS 0.01
#define DM_FILTER_SECONDS 0.00001
#define ADC_REFERENCE_VOLTS 5.0

/* ── IWDG ─────────────────────────────────────────────────────────────── */

uint32_t emu_iwdg_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (addr == 0x40003000u || addr >= 0x40003010u)) return 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40003000u;
        if (reg == 0x00) return emu->iwdg_kr;
        if (reg == 0x04) return emu->iwdg_pr;
        if (reg == 0x08) return emu->iwdg_rlr;
        if (reg == 0x0C) return emu->iwdg_sr;
        if (reg == 0x10) return emu->iwdg_winr;
        return 0;
    }
    emu_reg_offset_t reg = addr - 0x40003000u;
    if (reg == 0x00) return emu->iwdg_kr;
    if (reg == 0x04) return emu->iwdg_pr;
    if (reg == 0x08) return emu->iwdg_rlr;
    if (reg == 0x0C) return emu->iwdg_sr;
    if (reg == 0x10) return emu->iwdg_winr;
    return 0;
}

void emu_iwdg_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (addr >= 0x40003010u) return;
        val &= 0xffffu;
        if (addr == 0x40003000u) {
            if (val == 0xcccc) {
                emu->iwdg_running = 1;
                emu->rcc_csr |= 2u;
            }
            if (val == 0xaaaa) {
                emu->iwdg_counter = emu->iwdg_rlr;
                emu->iwdg_prescaler_remainder = 0;
            }
            emu->iwdg_unlocked = val == 0x5555;
            return;
        }
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40003000u;
        if (reg == 0x00) {
            emu->iwdg_kr = val & 0xFFFF;
            if (val == 0x5555) {
                emu->iwdg_unlocked = 1;
            } else if (val == 0xAAAA) {
                emu->iwdg_counter = emu->iwdg_rlr;
                emu->iwdg_unlocked = 0;
            } else if (val == 0xCCCC) {
                emu->iwdg_running = 1;
                emu->iwdg_counter = emu->iwdg_rlr;
                emu->iwdg_unlocked = 0;
            }
            return;
        }
        if (reg == 0x04 && emu->iwdg_unlocked) {
            emu->iwdg_pr = val & 0x07;
            return;
        }
        if (reg == 0x08 && emu->iwdg_unlocked) {
            emu->iwdg_rlr = val & 0x0FFF;
            return;
        }
        if (reg == 0x10 && emu->iwdg_unlocked) {
            emu->iwdg_winr = val & 0x0FFF;
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0x40003000u;
    if (reg == 0x00) {
        emu->iwdg_kr = val & 0xFFFF;
        if (val == 0x5555) {
            emu->iwdg_unlocked = 1;
        } else if (val == 0xAAAA) {
            emu->iwdg_counter = emu->iwdg_rlr;
            emu->iwdg_unlocked = 0;
        } else if (val == 0xCCCC) {
            emu->iwdg_running = 1;
            emu->iwdg_counter = emu->iwdg_rlr;
            emu->iwdg_unlocked = 0;
        }
        return;
    }
    if (reg == 0x04 && emu->iwdg_unlocked) {
        emu->iwdg_pr = val & 0x07;
        return;
    }
    if (reg == 0x08 && emu->iwdg_unlocked) {
        emu->iwdg_rlr = val & 0x0FFF;
        return;
    }
    if (reg == 0x10 && emu->iwdg_unlocked) {
        emu->iwdg_winr = val & 0x0FFF;
        return;
    }
}

void emu_iwdg_reset(cortex_emu_t *emu) {
    emu->iwdg_cycle_remainder = emu->iwdg_prescaler_remainder = 0;
    emu->watchdog_cause = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->iwdg_kr = 0;
        emu->iwdg_pr = 0;
        emu->iwdg_rlr = 0x0FFF;
        emu->iwdg_sr = 0;
        emu->iwdg_winr = 0x0FFF;
        emu->iwdg_counter = 0x0FFF;
        emu->iwdg_cycle_remainder = 0;
        emu->iwdg_prescaler_remainder = 0;
        emu->iwdg_running = 0;
        emu->iwdg_unlocked = 0;
        return;
    }
    emu->iwdg_kr = 0;
    emu->iwdg_pr = 0;
    emu->iwdg_rlr = 0x0FFF;
    emu->iwdg_sr = 0;
    emu->iwdg_winr = 0x0FFF;
    emu->iwdg_counter = 0x0FFF;
    emu->iwdg_running = 0;
    emu->iwdg_unlocked = 0;
}

/* ── WWDG ─────────────────────────────────────────────────────────────── */

static int wwdg_clocked(const cortex_emu_t *emu) {
    return (emu->rcc_apb1enr & (1u << 11)) && !(emu->rcc_apb1rstr & (1u << 11));
}

uint32_t emu_wwdg_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && !wwdg_clocked(emu)) return 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40002C00u;
        if (reg == 0x00) return emu->wwdg_cr;
        if (reg == 0x04) return emu->wwdg_cfr;
        if (reg == 0x08) return emu->wwdg_sr;
        return 0;
    }
    emu_reg_offset_t reg = addr - 0x40002C00u;
    if (reg == 0x00) return emu->wwdg_cr;
    if (reg == 0x04) return emu->wwdg_cfr;
    if (reg == 0x08) return emu->wwdg_sr;
    return 0;
}

void emu_wwdg_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (!wwdg_clocked(emu)) return;
        if (addr == 0x40002c00u) {
            if ((emu->wwdg_cr & 0x80u) && (emu->wwdg_cr & 0x7fu) > (emu->wwdg_cfr & 0x7fu)) emu->watchdog_cause = 1u << 30;
            if (((val | emu->wwdg_cr) & 0x80u) && !(val & 0x40u)) emu->watchdog_cause = 1u << 30;
        }
        if (addr == 0x40002c04u) val |= emu->wwdg_cfr & 0x200u;
        if (addr == 0x40002c08u) {
            emu->wwdg_sr &= val & 1u;
            return;
        }
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40002C00u;
        if (reg == 0x00) {
            emu->wwdg_cr = (emu->wwdg_cr & 0x80) | (val & 0xFF);
            if (val & 0x80) emu->wwdg_cr |= 0x80; /* WDGA sticky */
            return;
        }
        if (reg == 0x04) {
            emu->wwdg_cfr = val & 0x03FFu;
            return;
        }
        if (reg == 0x08) {
            emu->wwdg_sr &= ~(val & 1);
            return;
        } /* rc_w0 EWIF */
        return;
    }
    emu_reg_offset_t reg = addr - 0x40002C00u;
    if (reg == 0x00) {
        emu->wwdg_cr = (emu->wwdg_cr & 0x80) | (val & 0xFF);
        if (val & 0x80) emu->wwdg_cr |= 0x80; /* WDGA sticky */
        return;
    }
    if (reg == 0x04) {
        emu->wwdg_cfr = val & (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? 0x3A7Fu : 0x03FFu);
        return;
    }
    if (reg == 0x08) {
        emu->wwdg_sr &= ~(val & 1);
        return;
    } /* rc_w0 EWIF */
}

void emu_wwdg_reset(cortex_emu_t *emu) {
    emu->wwdg_phase = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->wwdg_cr = 0x7F;
        emu->wwdg_cfr = 0x7F;
        emu->wwdg_sr = 0;
        return;
    }
    emu->wwdg_cr = 0x7F;
    emu->wwdg_cfr = 0x7F;
    emu->wwdg_sr = 0;
}

/* ── EXTI ─────────────────────────────────────────────────────────────── */

uint32_t emu_exti_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        emu_reg_offset_t reg = addr - 0x40021800u;
        if (reg == 0x00) return emu->exti_rtsr;
        if (reg == 0x04) return emu->exti_ftsr;
        if (reg == 0x0C) return emu->exti_pr;
        if (reg == 0x10) return emu->exti_fpr;
        if (reg >= 0x60 && reg <= 0x6C && !(reg & 0x03u)) return emu->exti_exticr[(reg - 0x60u) >> 2];
        if (reg == 0x80) return emu->exti_imr;
        if (reg == 0x84) return emu->exti_emr;
        return 0;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40010400u;
        if (reg == 0x00) return emu->exti_imr;
        if (reg == 0x04) return emu->exti_emr;
        if (reg == 0x08) return emu->exti_rtsr;
        if (reg == 0x0C) return emu->exti_ftsr;
        if (reg == 0x10) return emu->exti_swier;
        if (reg == 0x14) return emu->exti_pr;
        return 0;
    }
    emu_reg_offset_t reg = addr & 0x3FFu;
    if (reg == 0x00) return emu->exti_imr;
    if (reg == 0x04) return emu->exti_emr;
    if (reg == 0x08) return emu->exti_rtsr;
    if (reg == 0x0C) return emu->exti_ftsr;
    if (reg == 0x10) return emu->exti_swier;
    if (reg == 0x14) return emu->exti_pr;
    return 0;
}

void emu_exti_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        emu_reg_offset_t reg = addr - 0x40021800u;
        if (reg == 0x00) emu->exti_rtsr = val;
        if (reg == 0x04) emu->exti_ftsr = val;
        if (reg == 0x0C) emu->exti_pr &= ~val;
        if (reg == 0x10) emu->exti_fpr &= ~val;
        if (reg >= 0x60 && reg <= 0x6C && !(reg & 0x03u)) emu->exti_exticr[(reg - 0x60u) >> 2] = val;
        if (reg == 0x80) emu->exti_imr = val;
        if (reg == 0x84) emu->exti_emr = val;
        if (reg == 0x08) {
            uint32_t triggered = val & emu->exti_imr & 0xFFFFu;
            emu->exti_pr |= triggered;
            if (triggered & 0x03u) emu->nvic_pending |= 1u << 5;
            if (triggered & 0x0Cu) emu->nvic_pending |= 1u << 6;
            if (triggered & 0xFFF0u) emu->nvic_pending |= 1u << 7;
        }
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40010400u;
        if (reg == 0x00) {
            emu->exti_imr = val;
            return;
        }
        if (reg == 0x04) {
            emu->exti_emr = val;
            return;
        }
        if (reg == 0x08) {
            emu->exti_rtsr = val;
            return;
        }
        if (reg == 0x0C) {
            emu->exti_ftsr = val;
            return;
        }
        if (reg == 0x10) {
            emu->exti_swier = val;
            emu->exti_pr |= val;
            uint32_t triggered = val & emu->exti_imr;
            if (triggered & 0x03u) emu->nvic_pending |= (1u << 5);
            if (triggered & 0x0Cu) emu->nvic_pending |= (1u << 6);
            if (triggered & 0xFFF0u) emu->nvic_pending |= (1u << 7);
            return;
        }
        if (reg == 0x14) {
            emu->exti_pr &= ~val;
            emu->exti_swier &= ~val;
            return;
        } /* rc_w1 */
        return;
    }
    emu_reg_offset_t reg = addr & 0x3FFu;
    if (reg == 0x00) {
        emu->exti_imr = val;
        return;
    }
    if (reg == 0x04) {
        emu->exti_emr = val;
        return;
    }
    if (reg == 0x08) {
        emu->exti_rtsr = val;
        return;
    }
    if (reg == 0x0C) {
        emu->exti_ftsr = val;
        return;
    }
    if (reg == 0x10) {
        emu->exti_swier = val;
        uint32_t triggered = val & emu->exti_imr;
        emu->exti_pr |= triggered;
        if (triggered & 0x03u) emu->nvic_pending |= (1u << 5);
        if (triggered & 0x0Cu) emu->nvic_pending |= (1u << 6);
        if (triggered & 0xFFF0u) emu->nvic_pending |= (1u << 7);
        return;
    }
    if (reg == 0x14) {
        emu->exti_pr &= ~val;
        return;
    } /* rc_w1 */
}

void emu_exti_gpio_update(cortex_emu_t *emu, int port, uint32_t new_state) {
    if (emu->device_type != CORTEX_EMU_DEVICE_STM32C0 || port < 0 || port >= GPIO_PORTS) return;
    new_state &= 0xFFFFu;
    uint32_t old_state = emu->gpio_c0_pin_state[port] & 0xFFFFu;
    emu->gpio_c0_pin_state[port] = new_state;
    uint32_t changed = old_state ^ new_state;
    if (!changed) return;
    uint32_t triggered = 0u;
    for (uint32_t pin = 0u; pin < 16u; pin++) {
        uint32_t mask = 1u << pin;
        if (!(changed & mask)) continue;
        uint32_t selected_port = (emu->exti_exticr[pin >> 2] >> ((pin & 3u) * 8u)) & 0xFFu;
        if (selected_port != (uint32_t)port) continue;
        if ((new_state & mask) && (emu->exti_rtsr & mask)) {
            emu->exti_pr |= mask;
            triggered |= mask;
        }
        if (!(new_state & mask) && (emu->exti_ftsr & mask)) {
            emu->exti_fpr |= mask;
            triggered |= mask;
        }
    }
    triggered &= emu->exti_imr & 0xFFFFu;
    if (triggered & 0x03u) emu->nvic_pending |= 1u << 5;
    if (triggered & 0x0Cu) emu->nvic_pending |= 1u << 6;
    if (triggered & 0xFFF0u) emu->nvic_pending |= 1u << 7;
}

void emu_exti_reset(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->exti_imr = 0;
        emu->exti_emr = 0;
        emu->exti_rtsr = 0;
        emu->exti_ftsr = 0;
        emu->exti_swier = 0;
        emu->exti_pr = 0;
        return;
    }
    emu->exti_imr = 0;
    emu->exti_emr = 0;
    emu->exti_rtsr = 0;
    emu->exti_ftsr = 0;
    emu->exti_swier = 0;
    emu->exti_pr = 0;
    emu->exti_fpr = 0;
    for (int i = 0; i < 4; i++) emu->exti_exticr[i] = 0;
}

/* ── SYSCFG ───────────────────────────────────────────────────────────── */

uint32_t emu_syscfg_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40010000u;
        if (reg == 0x00) return emu->syscfg_cfgr1;
        if (reg == 0x08) return emu->syscfg_exticr[0];
        if (reg == 0x0C) return emu->syscfg_exticr[1];
        if (reg == 0x10) return emu->syscfg_exticr[2];
        if (reg == 0x14) return emu->syscfg_exticr[3];
        if (reg == 0x18) return emu->syscfg_cfgr2;
        return 0;
    }
    emu_reg_offset_t reg = addr & 0x3FFu;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg >= 0x80u && reg <= 0xFCu && !(reg & 0x03u)) {
        uint32_t line = (reg - 0x80u) >> 2;
        switch (line) {
            case 5u: return ((emu->exti_pr | emu->exti_fpr) & emu->exti_imr & 0x03u);
            case 6u: return (((emu->exti_pr | emu->exti_fpr) & emu->exti_imr & 0x0Cu) >> 2);
            case 7u: return (((emu->exti_pr | emu->exti_fpr) & emu->exti_imr & 0xFFF0u) >> 4);
            case 9u: return (emu->dma_isr & 0x0Fu) ? 1u : 0u;
            case 10u: return ((emu->dma_isr & 0x0F0u) ? 1u : 0u) | ((emu->dma_isr & 0xF00u) ? 2u : 0u);
            case 12u: return (emu->adc_isr & emu->adc_ier) ? 1u : 0u;
            case 13u: return (emu->tim_sr[0] & emu->tim_dier[0] & 0xE1u) ? 1u : 0u;
            case 14u: return (emu->tim_sr[0] & emu->tim_dier[0] & 0x1Eu) ? 1u : 0u;
            case 16u: return (emu->tim_sr[1] & emu->tim_dier[1]) ? 1u : 0u;
            case 19u: return (emu->tim_sr[5] & emu->tim_dier[5]) ? 1u : 0u;
            case 21u: return (emu->tim_sr[7] & emu->tim_dier[7]) ? 1u : 0u;
            case 22u: return (emu->tim_sr[6] & emu->tim_dier[6]) ? 1u : 0u;
            case 27u: return (emu->nvic_pending & (1u << 27)) ? 1u : 0u;
            default: return (emu->nvic_pending & (1u << line)) ? 1u : 0u;
        }
    }
    if (reg == 0x00) return emu->syscfg_cfgr1;
    if (reg == 0x04 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103) return emu->afio_mapr;
    if (reg == 0x08) return emu->syscfg_exticr[0];
    if (reg == 0x0C) return emu->syscfg_exticr[1];
    if (reg == 0x10) return emu->syscfg_exticr[2];
    if (reg == 0x14) return emu->syscfg_exticr[3];
    if (reg == 0x18) return emu->syscfg_cfgr2;
    return 0;
}

void emu_syscfg_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40010000u;
        if (reg == 0x00) {
            emu->syscfg_cfgr1 = val;
            return;
        }
        if (reg == 0x08) {
            emu->syscfg_exticr[0] = val;
            return;
        }
        if (reg == 0x0C) {
            emu->syscfg_exticr[1] = val;
            return;
        }
        if (reg == 0x10) {
            emu->syscfg_exticr[2] = val;
            return;
        }
        if (reg == 0x14) {
            emu->syscfg_exticr[3] = val;
            return;
        }
        if (reg == 0x18) {
            emu->syscfg_cfgr2 = val;
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr & 0x3FFu;
    if (reg == 0x00) {
        emu->syscfg_cfgr1 = val;
        return;
    }
    if (reg == 0x04 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        emu->afio_mapr = val & 0x00ffffffu;
        return;
    }
    if (reg == 0x08) {
        emu->syscfg_exticr[0] = val;
        return;
    }
    if (reg == 0x0C) {
        emu->syscfg_exticr[1] = val;
        return;
    }
    if (reg == 0x10) {
        emu->syscfg_exticr[2] = val;
        return;
    }
    if (reg == 0x14) {
        emu->syscfg_exticr[3] = val;
        return;
    }
    if (reg == 0x18) {
        emu->syscfg_cfgr2 = val;
        return;
    }
}

void emu_syscfg_reset(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->syscfg_cfgr1 = 0;
        emu->syscfg_cfgr2 = 0;
        for (int i = 0; i < 4; i++) emu->syscfg_exticr[i] = 0;
        return;
    }
    emu->syscfg_cfgr1 = 0;
    emu->afio_mapr = 0;
    emu->syscfg_cfgr2 = 0;
    for (int i = 0; i < 4; i++) emu->syscfg_exticr[i] = 0;
}

/* ── PWR ──────────────────────────────────────────────────────────────── */

uint32_t emu_pwr_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40007000u;
        if (reg == 0x00) return emu->pwr_cr;
        if (reg == 0x04) return emu->pwr_csr;
        return 0;
    }
    emu_reg_offset_t reg = addr - 0x40007000u;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        if (reg == 0x00) return emu->pwr_cr;
        if (reg == 0x08) return emu->pwr_cr3;
        if (reg == 0x0C) return emu->pwr_cr4;
        if (reg == 0x10) return emu->pwr_sr1;
        if (reg == 0x14) return emu->pwr_sr2;
        if (reg >= 0x20 && reg < 0x50 && !(reg & 0x03u)) {
            uint32_t port = (reg - 0x20u) >> 3;
            return (reg & 0x04u) ? emu->pwr_pdcr[port] : emu->pwr_pucr[port];
        }
        return 0;
    }
    if (reg == 0x00) return emu->pwr_cr;
    if (reg == 0x04) return emu->pwr_csr;
    return 0;
}

void emu_pwr_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40007000u;
        if (reg == 0x00) {
            emu->pwr_cr = val;
            return;
        }
        if (reg == 0x04) {
            emu->pwr_csr = val;
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0x40007000u;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        if (reg == 0x00) emu->pwr_cr = val & 0x0000002Fu;
        if (reg == 0x08) emu->pwr_cr3 = val & 0x0000843Fu;
        if (reg == 0x0C) emu->pwr_cr4 = val & 0x0000003Fu;
        if (reg == 0x18) emu->pwr_sr1 &= ~(val & 0x0000013Fu);
        if (reg >= 0x20 && reg < 0x50 && !(reg & 0x03u)) {
            uint32_t port = (reg - 0x20u) >> 3;
            if (reg & 0x04u)
                emu->pwr_pdcr[port] = val & 0xFFFFu;
            else
                emu->pwr_pucr[port] = val & 0xFFFFu;
        }
        return;
    }
    if (reg == 0x00) {
        emu->pwr_cr = val;
        return;
    }
    if (reg == 0x04) {
        emu->pwr_csr = val;
        return;
    }
}

void emu_pwr_reset(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->pwr_cr = 0;
        emu->pwr_csr = 0;
        return;
    }
    emu->pwr_cr = emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? 0x00000008u : 0u;
    emu->pwr_csr = 0;
    emu->pwr_cr3 = emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? 0x00008000u : 0u;
    emu->pwr_cr4 = 0;
    emu->pwr_sr1 = 0;
    emu->pwr_sr2 = emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? 0x00000080u : 0u;
    for (int i = 0; i < 6; i++) {
        emu->pwr_pucr[i] = 0;
        emu->pwr_pdcr[i] = 0;
    }
}

/* ── CRC ──────────────────────────────────────────────────────────────── */

static uint32_t crc_reverse(uint32_t value, uint32_t bits) {
    uint32_t reversed = 0;
    for (uint32_t index = 0; index < bits; index++) {
        reversed = (reversed << 1) | (value & 1u);
        value >>= 1;
    }
    return reversed;
}

void emu_crc_write_data(cortex_emu_t *emu, uint32_t value, uint32_t bits) {
    static const uint32_t widths[] = {32u, 16u, 8u, 7u};
    uint32_t width = widths[(emu->crc_cr >> 3) & 3u];
    uint32_t mask = width == 32u ? 0xFFFFFFFFu : (1u << width) - 1u;
    uint32_t reversal = (emu->crc_cr >> 5) & 3u;
    if (reversal) {
        uint32_t group = 4u << reversal;
        if (group > bits) group = bits;
        uint32_t reversed = 0;
        for (uint32_t offset = 0; offset < bits; offset += group) reversed |= crc_reverse(value >> offset, group) << offset;
        value = reversed;
    }
    uint32_t crc = emu->crc_dr & mask;
    for (uint32_t bit = bits; bit > 0; bit--) {
        uint32_t feedback = ((crc >> (width - 1u)) ^ (value >> (bit - 1u))) & 1u;
        crc = (crc << 1) & mask;
        if (feedback) crc ^= emu->crc_poly & mask;
    }
    emu->crc_dr = crc;
}

uint32_t emu_crc_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        emu_reg_offset_t reg = addr - 0x40023000u;
        if (reg == 0x00) return emu->crc_cr & 0x80u ? crc_reverse(emu->crc_dr, 32u) : emu->crc_dr;
        if (reg == 0x04) return emu->crc_idr;
        if (reg == 0x08) return emu->crc_cr;
        if (reg == 0x10) return emu->crc_init;
        if (reg == 0x14) return emu->crc_poly;
        return 0;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40023000u;
        if (reg == 0x00) return emu->crc_dr;
        if (reg == 0x04) return emu->crc_idr;
        if (reg == 0x08) return emu->crc_cr;
        return 0;
    }
    emu_reg_offset_t reg = addr - 0x40023000u;
    if (reg == 0x00) return emu->crc_dr;
    if (reg == 0x04) return emu->crc_idr;
    if (reg == 0x08) return emu->crc_cr;
    if (reg == 0x10) return emu->crc_init;
    return 0;
}

void emu_crc_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        emu_reg_offset_t reg = addr - 0x40023000u;
        if (reg == 0x00) emu_crc_write_data(emu, val, 32u);
        if (reg == 0x04) emu->crc_idr = val;
        if (reg == 0x08) {
            emu->crc_cr = val & 0xF8u;
            if (val & 1u) emu->crc_dr = emu->crc_init;
        }
        if (reg == 0x10) emu->crc_init = val;
        if (reg == 0x14) emu->crc_poly = val;
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40023000u;
        if (reg == 0x00) {
            uint32_t crc = emu->crc_dr;
            crc ^= val;
            for (int bit = 0; bit < 32; bit++) {
                if (crc & 0x80000000u)
                    crc = (crc << 1) ^ 0x04C11DB7u;
                else
                    crc <<= 1;
            }
            emu->crc_dr = crc;
            return;
        }
        if (reg == 0x04) {
            emu->crc_idr = val & 0xFF;
            return;
        }
        if (reg == 0x08) {
            if (val & 1) emu->crc_dr = 0xFFFFFFFFu; /* RESET */
            emu->crc_cr = val & ~1u;
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0x40023000u;
    if (reg == 0x00) {
        uint32_t crc = emu->crc_dr;
        crc ^= val;
        for (int bit = 0; bit < 32; bit++) {
            if (crc & 0x80000000u)
                crc = (crc << 1) ^ 0x04C11DB7u;
            else
                crc <<= 1;
        }
        emu->crc_dr = crc;
        return;
    }
    if (reg == 0x04) {
        emu->crc_idr = val & 0xFF;
        return;
    }
    if (reg == 0x08) {
        if (val & 1) emu->crc_dr = emu->crc_init; /* RESET */
        emu->crc_cr = val & ~1u;
        return;
    }
    if (reg == 0x10) {
        emu->crc_init = val;
        return;
    }
}

void emu_crc_reset(cortex_emu_t *emu) {
    emu->crc_poly = 0x04C11DB7u;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->crc_dr = 0xFFFFFFFFu;
        emu->crc_idr = 0;
        emu->crc_cr = 0;
        emu->crc_init = 0xFFFFFFFFu;
        return;
    }
    emu->crc_dr = 0xFFFFFFFFu;
    emu->crc_idr = 0;
    emu->crc_cr = 0;
    emu->crc_init = 0xFFFFFFFFu;
}

/* ── RTC & BKP ────────────────────────────────────────────────────────── */

uint32_t emu_rtc_read(cortex_emu_t *emu, uint32_t addr) {
    emu_reg_offset_t reg = addr & 0x3FFu;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (reg == 0x00) return emu->rtc_cr & 0x07u;
        if (reg == 0x04) return (emu->rtc_sr & 0x1Fu) | 0x28u; /* RTOFF=1, RSF=1 */
        if (reg == 0x08) return (emu->rtc_prl >> 16) & 0x0Fu;
        if (reg == 0x0C) return emu->rtc_prl & 0xFFFFu;
        if (reg == 0x10) return (emu->rtc_prl >> 16) & 0x0Fu;
        if (reg == 0x14) return emu->rtc_prl & 0xFFFFu;
        if (reg == 0x18) return (emu->rtc_cnt >> 16) & 0xFFFFu;
        if (reg == 0x1C) return emu->rtc_cnt & 0xFFFFu;
        if (reg == 0x20) return (emu->rtc_alr >> 16) & 0xFFFFu;
        if (reg == 0x24) return emu->rtc_alr & 0xFFFFu;
        return 0;
    }
    if (reg == 0x00) return emu->rtc_tr;
    if (reg == 0x04) return emu->rtc_dr;
    if (reg == 0x08) return 0;
    if (reg == 0x0C) return emu->rtc_icsr;
    if (reg == 0x10) return emu->rtc_prer;
    if (reg == 0x18) return emu->rtc_cr;
    if (reg == 0x40) return emu->rtc_alrmar;
    if (reg == 0x50) return emu->rtc_sr;
    return 0;
}

void emu_rtc_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    emu_reg_offset_t reg = addr & 0x3FFu;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (reg == 0x00) emu->rtc_cr = val & 0x07u;
        if (reg == 0x04) emu->rtc_sr = (emu->rtc_sr & (val & 0x0Fu)) | (val & 0x10u);
        if (!(emu->rtc_sr & 0x10u)) return; /* CNF required for PRL/CNT/ALR writes */
        if (reg == 0x08) emu->rtc_prl = (emu->rtc_prl & 0xFFFFu) | ((val & 0x0Fu) << 16);
        if (reg == 0x0C) emu->rtc_prl = (emu->rtc_prl & 0xFFFF0000u) | (val & 0xFFFFu);
        if (reg == 0x18) emu->rtc_cnt = (emu->rtc_cnt & 0xFFFFu) | ((val & 0xFFFFu) << 16);
        if (reg == 0x1C) emu->rtc_cnt = (emu->rtc_cnt & 0xFFFF0000u) | (val & 0xFFFFu);
        if (reg == 0x20) emu->rtc_alr = (emu->rtc_alr & 0xFFFFu) | ((val & 0xFFFFu) << 16);
        if (reg == 0x24) emu->rtc_alr = (emu->rtc_alr & 0xFFFF0000u) | (val & 0xFFFFu);
        return;
    }
    if (reg == 0x24) {
        uint8_t key = (uint8_t)(val & 0xFFu);
        if (key == 0xCAu) {
            emu->rtc_wpr_stage = 1;
        } else if (key == 0x53u && emu->rtc_wpr_stage == 1) {
            emu->rtc_unlocked = 1;
            emu->rtc_wpr_stage = 0;
        } else {
            emu->rtc_unlocked = 0;
            emu->rtc_wpr_stage = 0;
        }
        return;
    }
    if (!emu->rtc_unlocked) return;
    if (reg == 0x0C) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
            uint32_t inits = emu->rtc_icsr & 0x10u;
            emu->rtc_icsr = (val & 0x80u) ? (inits | 0xC7u) : (inits | 0x07u);
        } else {
            emu->rtc_icsr = (val & 0x80u) ? ((val & 0x80u) | 0x60u) : 0x20u; /* INIT -> INITF|RSF */
        }
        return;
    }
    if (reg == 0x18) emu->rtc_cr = val;
    if (reg == 0x40) emu->rtc_alrmar = val;
    if (reg == 0x5C) emu->rtc_sr &= ~val;
    if (emu->rtc_icsr & 0x40u) {
        if (reg == 0x00) emu->rtc_tr = val & 0x007F7F7Fu;
        if (reg == 0x04) {
            emu->rtc_dr = val & 0x00FFFF3Fu;
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
                if (emu->rtc_dr >> 16)
                    emu->rtc_icsr |= 0x10u;
                else
                    emu->rtc_icsr &= ~0x10u;
            }
        }
        if (reg == 0x10) emu->rtc_prer = val & 0x007F7FFFu;
    }
}

void emu_rtc_reset(cortex_emu_t *emu) {
    emu->rtc_tr = 0;
    emu->rtc_dr = 0x00002101u;
    emu->rtc_icsr = emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? 0x00000007u : 0x20u;
    emu->rtc_prer = 0x007F00FFu;
    emu->rtc_cr = 0;
    emu->rtc_alrmar = 0;
    emu->rtc_sr = 0;
    emu->rtc_cnt = 0;
    emu->rtc_alr = 0xFFFFFFFFu;
    emu->rtc_prl = 0x00008000u;
    emu->rtc_wpr_stage = 0;
    emu->rtc_unlocked = 0;
}

uint32_t emu_bkp_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && !(emu->rcc_apb1enr & (1u << 27))) return 0;
    emu_reg_offset_t reg = addr & 0x3FFu;
    if (reg >= 0x04 && reg <= 0x28 && (reg & 0x03u) == 0x00u) return emu->bkp_dr[(reg - 0x04) / 4u];
    if (reg == 0x2C) return emu->bkp_rtccr;
    if (reg == 0x30) return emu->bkp_cr;
    if (reg == 0x34) return emu->bkp_csr;
    return 0;
}

void emu_bkp_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && !(emu->rcc_apb1enr & (1u << 27))) return;
    emu_reg_offset_t reg = addr & 0x3FFu;
    if (reg >= 0x04 && reg <= 0x28 && (reg & 0x03u) == 0x00u) {
        emu->bkp_dr[(reg - 0x04) / 4u] = (uint16_t)(val & 0xFFFFu);
        return;
    }
    if (reg == 0x2C) emu->bkp_rtccr = val & 0x03FFu;
    if (reg == 0x30) emu->bkp_cr = val & 0x03u;
    if (reg == 0x34) emu->bkp_csr = val & 0x03FFu;
}

void emu_bkp_reset(cortex_emu_t *emu) {
    memset(emu->bkp_dr, 0, sizeof(emu->bkp_dr));
    emu->bkp_rtccr = 0;
    emu->bkp_cr = 0;
    emu->bkp_csr = 0;
}

void emu_f103_watchdogs(cortex_emu_t *emu, uint32_t cycles) {
    if ((emu->wwdg_cr & 0x80u) && wwdg_clocked(emu)) {
        unsigned ppre = (emu->rcc_cfgr >> 8) & 7u;
        unsigned period = 4096u << (((emu->wwdg_cfr >> 7) & 3u) + (ppre < 4u ? 0u : ppre - 3u));
        emu->wwdg_phase += cycles;
        while (emu->wwdg_phase >= period) {
            emu->wwdg_phase -= period;
            if ((emu->wwdg_cr & 0x7fu) <= 0x40u) {
                emu->watchdog_cause = 1u << 30;
                return;
            }
            if (--emu->wwdg_cr == 0xc0u) {
                emu->wwdg_sr |= 1u;
                if (emu->wwdg_cfr & 0x200u) emu_set_pending_exception(emu, 16u);
            }
        }
    }
    if (!emu->iwdg_running) return;
    /* Nominal 40 kHz LSI. Preserve fractional phase at non-integral ratios. */
    unsigned per_ms = emu->systick_calib ? emu->systick_calib : 8000u;
    uint64_t phase = emu->iwdg_cycle_remainder + (uint64_t)cycles * 40u;
    unsigned divider = 4u << (emu->iwdg_pr < 6u ? emu->iwdg_pr : 6u);
    unsigned ticks = emu->iwdg_prescaler_remainder + (unsigned)(phase / per_ms);
    emu->iwdg_cycle_remainder = (uint32_t)(phase % per_ms);
    emu->iwdg_prescaler_remainder = ticks % divider;
    if (ticks / divider > emu->iwdg_counter)
        emu->watchdog_cause = 1u << 29;
    else
        emu->iwdg_counter -= ticks / divider;
}

void emu_iwdg_tick(cortex_emu_t *emu, uint32_t cycles) {
    uint32_t cycles_per_lsi_tick;
    uint32_t lsi_ticks;
    uint32_t prescaler;
    uint32_t counter_ticks;

    if (!emu->iwdg_running) return;
    cycles_per_lsi_tick = emu->systick_calib / 40u;
    if (cycles_per_lsi_tick == 0u) cycles_per_lsi_tick = 1u;
    emu->iwdg_cycle_remainder += cycles;
    lsi_ticks = emu->iwdg_cycle_remainder / cycles_per_lsi_tick;
    emu->iwdg_cycle_remainder %= cycles_per_lsi_tick;
    prescaler = 4u << emu->iwdg_pr;
    emu->iwdg_prescaler_remainder += lsi_ticks;
    counter_ticks = emu->iwdg_prescaler_remainder / prescaler;
    emu->iwdg_prescaler_remainder %= prescaler;
    if (counter_ticks > emu->iwdg_counter) {
        cortex_emu_reset(emu);
    } else {
        emu->iwdg_counter -= counter_ticks;
    }
}

static double wrap_unit(double value) {
    while (value >= 1.0) value -= 1.0;
    while (value < 0.0) value += 1.0;
    return value;
}

static double trapezoid(double angle) {
    angle = wrap_unit(angle);
    if (angle < 1.0 / 6.0) return angle * 6.0;
    if (angle < 1.0 / 3.0) return 1.0;
    if (angle < 2.0 / 3.0) return 3.0 - angle * 6.0;
    if (angle < 5.0 / 6.0) return -1.0;
    return angle * 6.0 - 6.0;
}

static uint32_t clamp_adc(double value) {
    if (value <= 0.0) return 0;
    if (value >= 4095.0) return 4095;
    return (uint32_t)(value + 0.5);
}

static void update_halls(cortex_emu_t *emu, double electrical_angle) {
    static const uint8_t sequence[6] = {1, 3, 2, 6, 4, 5};
    uint32_t sector = (uint32_t)(wrap_unit(electrical_angle) * 6.0);
    if (sector > 5) sector = 5;
    if (emu->bldc_hall_direction < 0) sector = (6u - sector) % 6u;
    uint32_t hall = sequence[sector];
    uint32_t changed = hall ^ emu->bldc_hall_state;
    emu->bldc_hall_state = hall;

    uint32_t old_a = emu->gpio_idr[0], old_b = emu->gpio_idr[1];
    emu->gpio_idr[0] = (old_a & ~(1u << 12)) | ((hall & 4u) ? (1u << 12) : 0u);
    emu->gpio_idr[1] = (old_b & ~3u) | (hall & 3u);
    if (changed & 1u) cortex_emu_trigger_exti(emu, 0, (hall & 1u) != 0);
    if (changed & 2u) cortex_emu_trigger_exti(emu, 1, (hall & 2u) != 0);
    if (changed & 4u) cortex_emu_trigger_exti(emu, 12, (hall & 4u) != 0);
}

void emu_bldc_reset(cortex_emu_t *emu) {
    emu->bldc_enabled = 0;
    emu->bldc_virtual_drive_enabled = 0;
    emu->bldc_hall_direction = 1;
    emu->bldc_phase_direction = 1;
    emu->bldc_virtual_duty_permille = 0;
    emu->bldc_pole_pairs = 7;
    emu->bldc_vbus_v = 12.0;
    emu->bldc_phase_r = 0.5;
    emu->bldc_phase_l = 0.0002;
    emu->bldc_kt = 0.02;
    emu->bldc_inertia = 0.0001;
    emu->bldc_friction = 0.00001;
    emu->bldc_load_torque = 0.0;
    emu->bldc_phase_current[0] = emu->bldc_phase_current[1] = emu->bldc_phase_current[2] = 0.0;
    emu->bldc_mechanical_angle = emu->bldc_motor_position = 0.0;
    emu->bldc_omega = emu->bldc_bus_current = emu->bldc_dm_filtered_current = 0.0;
    emu->bldc_hall_state = 0;
    emu->bldc_gear_ratio = 1.0;
    emu->bldc_backlash_rad = 0.0;
    emu->bldc_gear_stiffness = 1.0;
    emu->bldc_gear_damping = 0.01;
    emu->bldc_output_position = emu->bldc_output_omega = 0.0;
    emu->bldc_output_inertia = 0.001;
    emu->bldc_output_friction = 0.0001;
    emu->bldc_output_load = 0.0;
    emu->bldc_encoder_cpr = 4096;
    emu->bldc_ntc_resistance_ohm = 10000;
}

void emu_bldc_tick(cortex_emu_t *emu, uint32_t timer_ticks) {
    if (!emu->bldc_enabled || timer_ticks == 0 || emu->clock_tim_hz == 0) return;
    double dt = (double)timer_ticks / (double)emu->clock_tim_hz;
    if (dt > 0.0001) dt = 0.0001; /* Keep the explicit RL integration stable. */
    double electrical = emu->bldc_mechanical_angle * emu->bldc_pole_pairs;
    double shape[3] = {trapezoid(electrical), trapezoid(electrical - 1.0 / 3.0), trapezoid(electrical - 2.0 / 3.0)};
    double applied[3], bemf[3], derivative[3];
    uint32_t pins = emu_gpio_output_state(emu, 0);
    uint32_t gates = ((pins & (1u << 8)) != 0u ? 1u << 0 : 0u) | ((pins & (1u << 7)) != 0u ? 1u << 1 : 0u) |
                     ((pins & (1u << 9)) != 0u ? 1u << 2 : 0u) | ((pins & (1u << 10)) != 0u ? 1u << 3 : 0u) |
                     ((pins & (1u << 6)) != 0u ? 1u << 4 : 0u) | ((pins & (1u << 0)) != 0u ? 1u << 5 : 0u);
    if (emu->bldc_phase_direction < 0) {
        uint32_t phase_b = (gates >> 2) & 3u;
        uint32_t phase_c = (gates >> 4) & 3u;
        gates = (gates & ~0x3cu) | (phase_c << 2) | (phase_b << 4);
    }
    double virtual_duty = 0.0;
    int virtual_high_phase = -1, virtual_low_phase = -1;
    if (emu->bldc_virtual_drive_enabled) {
        int32_t command = emu->bldc_virtual_duty_permille;
        if (command > 1000) command = 1000;
        if (command < -1000) command = -1000;
        virtual_duty = command < 0 ? -command / 1000.0 : command / 1000.0;
        if (command != 0) {
            virtual_high_phase = virtual_low_phase = 0;
            for (int phase = 1; phase < 3; phase++) {
                if (shape[phase] > shape[virtual_high_phase]) virtual_high_phase = phase;
                if (shape[phase] < shape[virtual_low_phase]) virtual_low_phase = phase;
            }
            if (command < 0) {
                int swap = virtual_high_phase;
                virtual_high_phase = virtual_low_phase;
                virtual_low_phase = swap;
            }
        }
    }
    for (int phase = 0; phase < 3; phase++) {
        uint32_t pair = (gates >> (phase * 2)) & 3u;
        bemf[phase] = emu->bldc_kt * emu->bldc_omega * shape[phase];
        if (emu->bldc_virtual_drive_enabled) {
            applied[phase] = phase == virtual_high_phase ? emu->bldc_vbus_v * virtual_duty : phase == virtual_low_phase ? 0.0 : bemf[phase];
        } else {
            applied[phase] = pair == 1 ? emu->bldc_vbus_v : pair == 2 ? 0.0 : bemf[phase];
        }
    }
    double neutral = (applied[0] + applied[1] + applied[2] - bemf[0] - bemf[1] - bemf[2]) / 3.0;
    double mean_derivative = 0.0;
    for (int phase = 0; phase < 3; phase++) {
        derivative[phase] =
            (applied[phase] - neutral - bemf[phase] - emu->bldc_phase_r * emu->bldc_phase_current[phase]) / emu->bldc_phase_l;
        mean_derivative += derivative[phase] / 3.0;
    }
    double torque = 0.0, bus_current = 0.0;
    for (int phase = 0; phase < 3; phase++) {
        emu->bldc_phase_current[phase] += (derivative[phase] - mean_derivative) * dt;
        torque += emu->bldc_kt * shape[phase] * emu->bldc_phase_current[phase];
        if (emu->bldc_virtual_drive_enabled) {
            if (phase == virtual_high_phase) bus_current += emu->bldc_phase_current[phase] * virtual_duty;
        } else if ((gates >> (phase * 2)) & 1u) {
            bus_current += emu->bldc_phase_current[phase];
        }
    }
    emu->bldc_bus_current = bus_current;
    /* PA3/DM observes MOS_GND across the unamplified 10 milliohm bridge-return
       shunt. A negative shunt voltage is outside the ADC input range. */
    double sensed_current = bus_current > 0.0 ? bus_current : 0.0;
    double filter_alpha = dt / (DM_FILTER_SECONDS + dt);
    emu->bldc_dm_filtered_current += (sensed_current - emu->bldc_dm_filtered_current) * filter_alpha;
    double gear_error = emu->bldc_motor_position / emu->bldc_gear_ratio - emu->bldc_output_position;
    double half_backlash = emu->bldc_backlash_rad * 0.5;
    double gear_torque = 0.0;
    if (gear_error > half_backlash || gear_error < -half_backlash) {
        double penetration = gear_error > 0.0 ? gear_error - half_backlash : gear_error + half_backlash;
        gear_torque = emu->bldc_gear_stiffness * penetration +
                      emu->bldc_gear_damping * (emu->bldc_omega / emu->bldc_gear_ratio - emu->bldc_output_omega);
    }
    emu->bldc_omega += (torque - emu->bldc_load_torque - emu->bldc_friction * emu->bldc_omega - gear_torque / emu->bldc_gear_ratio) /
                       emu->bldc_inertia * dt;
    emu->bldc_output_omega +=
        (gear_torque - emu->bldc_output_load - emu->bldc_output_friction * emu->bldc_output_omega) / emu->bldc_output_inertia * dt;
    emu->bldc_motor_position += emu->bldc_omega * dt;
    emu->bldc_output_position += emu->bldc_output_omega * dt;
    emu->bldc_mechanical_angle = wrap_unit(emu->bldc_motor_position / TWO_PI);
    update_halls(emu, emu->bldc_mechanical_angle * emu->bldc_pole_pairs);

    emu->adc_channel_values[2] = clamp_adc(emu->bldc_dm_filtered_current * DM_SHUNT_OHMS * (4095.0 / ADC_REFERENCE_VOLTS));
    emu->adc_channel_values[6] = clamp_adc(emu->bldc_vbus_v * (10.0 / 61.0) * (4095.0 / ADC_REFERENCE_VOLTS));
    emu->adc_channel_values[5] = clamp_adc(4095.0 * emu->bldc_ntc_resistance_ohm / (10000.0 + emu->bldc_ntc_resistance_ohm));
}

void cortex_emu_bldc_configure(cortex_emu_t *emu, uint32_t vbus_mv, uint32_t phase_resistance_mohm, uint32_t phase_inductance_uh,
                               uint32_t torque_constant_unm_per_amp, uint32_t inertia_ug_m2, uint32_t pole_pairs) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    if (vbus_mv) emu->bldc_vbus_v = vbus_mv / 1000.0;
    if (phase_resistance_mohm) emu->bldc_phase_r = phase_resistance_mohm / 1000.0;
    if (phase_inductance_uh) emu->bldc_phase_l = phase_inductance_uh / 1000000.0;
    if (torque_constant_unm_per_amp) emu->bldc_kt = torque_constant_unm_per_amp / 1000000.0;
    if (inertia_ug_m2) emu->bldc_inertia = inertia_ug_m2 / 1000000000.0;
    if (pole_pairs) emu->bldc_pole_pairs = pole_pairs;
}

void cortex_emu_bldc_set_enabled(cortex_emu_t *emu, int enabled) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->bldc_enabled = enabled != 0;
    if (emu->bldc_enabled) update_halls(emu, emu->bldc_mechanical_angle * emu->bldc_pole_pairs);
}

void cortex_emu_bldc_set_hall_direction(cortex_emu_t *emu, int direction) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->bldc_hall_direction = direction < 0 ? -1 : 1;
    if (emu->bldc_enabled) update_halls(emu, emu->bldc_mechanical_angle * emu->bldc_pole_pairs);
}

void cortex_emu_bldc_set_phase_direction(cortex_emu_t *emu, int direction) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->bldc_phase_direction = direction < 0 ? -1 : 1;
}

void cortex_emu_bldc_set_virtual_drive(cortex_emu_t *emu, int enabled, int32_t duty_permille) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->bldc_virtual_drive_enabled = enabled != 0;
    emu->bldc_virtual_duty_permille = duty_permille;
}

void cortex_emu_bldc_set_rotor(cortex_emu_t *emu, int32_t angle_mdeg, int32_t speed_mrpm) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->bldc_mechanical_angle = wrap_unit(angle_mdeg / 360000.0);
    emu->bldc_motor_position = emu->bldc_mechanical_angle * TWO_PI;
    emu->bldc_omega = (speed_mrpm / 1000.0) * TWO_PI / 60.0;
    emu->bldc_output_position = emu->bldc_motor_position / emu->bldc_gear_ratio;
    emu->bldc_output_omega = emu->bldc_omega / emu->bldc_gear_ratio;
    if (emu->bldc_enabled) update_halls(emu, emu->bldc_mechanical_angle * emu->bldc_pole_pairs);
}

void cortex_emu_bldc_set_load(cortex_emu_t *emu, int32_t torque_unm) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->bldc_load_torque = torque_unm / 1000000.0;
}

void cortex_emu_bldc_configure_gear(cortex_emu_t *emu, uint32_t ratio_milli, uint32_t backlash_mdeg, uint32_t output_inertia_ug_m2,
                                    uint32_t output_friction_unm_per_rad_s, uint32_t encoder_cpr) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    if (ratio_milli) emu->bldc_gear_ratio = ratio_milli / 1000.0;
    emu->bldc_backlash_rad = backlash_mdeg / 1000.0 * TWO_PI / 360.0;
    if (output_inertia_ug_m2) emu->bldc_output_inertia = output_inertia_ug_m2 / 1000000000.0;
    emu->bldc_output_friction = output_friction_unm_per_rad_s / 1000000.0;
    if (encoder_cpr) emu->bldc_encoder_cpr = encoder_cpr;
    emu->bldc_output_position = emu->bldc_motor_position / emu->bldc_gear_ratio;
    emu->bldc_output_omega = emu->bldc_omega / emu->bldc_gear_ratio;
}

void cortex_emu_bldc_set_output_load(cortex_emu_t *emu, int32_t torque_unm) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->bldc_output_load = torque_unm / 1000000.0;
}

void cortex_emu_bldc_set_output_rotor(cortex_emu_t *emu, int32_t angle_mdeg, int32_t speed_mrpm) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->bldc_output_position = angle_mdeg / 1000.0 * TWO_PI / 360.0;
    emu->bldc_output_omega = (speed_mrpm / 1000.0) * TWO_PI / 60.0;
}

void cortex_emu_bldc_set_ntc_resistance(cortex_emu_t *emu, uint32_t resistance_ohm) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->bldc_ntc_resistance_ohm = resistance_ohm;
    emu->adc_channel_values[5] = clamp_adc(4095.0 * resistance_ohm / (10000.0 + resistance_ohm));
}

int32_t cortex_emu_bldc_get_phase_current_ma(const cortex_emu_t *emu, uint32_t phase) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return phase < 3 ? (int32_t)(emu->bldc_phase_current[phase] * 1000.0) : 0;
}

int32_t cortex_emu_bldc_get_bus_current_ma(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return (int32_t)(emu->bldc_bus_current * 1000.0);
}

int32_t cortex_emu_bldc_get_speed_mrpm(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return (int32_t)(emu->bldc_omega * 60.0 / TWO_PI * 1000.0);
}

int32_t cortex_emu_bldc_get_angle_mdeg(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return (int32_t)(emu->bldc_mechanical_angle * 360000.0);
}

uint32_t cortex_emu_bldc_get_hall_state(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return emu->bldc_hall_state;
}

int32_t cortex_emu_bldc_get_output_angle_mdeg(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return (int32_t)(emu->bldc_output_position / TWO_PI * 360000.0);
}

int32_t cortex_emu_bldc_get_output_speed_mrpm(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return (int32_t)(emu->bldc_output_omega * 60.0 / TWO_PI * 1000.0);
}

int32_t cortex_emu_bldc_get_encoder_count(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return (int32_t)(emu->bldc_output_position / TWO_PI * emu->bldc_encoder_cpr);
}
