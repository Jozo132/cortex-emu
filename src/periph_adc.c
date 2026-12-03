#include "cortex_emu_internal.h"
static uint32_t emu_adc_read_result(cortex_emu_t *emu, uint32_t channel, int include_channel);
#define ADC_ADSTA_ADIF (1u << 0)
#define ADC_ADSTA_BUSY (1u << 2)
#define ADC_ADSTA_CHANNEL_MASK (0x0fu << 4)
#define ADC_ADSTA_VALID(ch) (1u << (8u + (ch)))
#define ADC_ADSTA_OVERRUN(ch) (1u << (20u + (ch)))
#define ADC_RESULT_OVERRUN (1u << 20)
#define ADC_RESULT_VALID (1u << 21)

static int adc_select_legacy_channel(const cortex_emu_t *emu) {
    uint32_t mask = emu->adc_chselr;
    for (int ch = 0; ch < ADC_CHANNELS; ch++) {
        if (mask & (1u << ch)) return ch;
    }
    return -1;
}

uint32_t emu_adc_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40012400u;
        if (emu->adc_legacy_layout) {
            if (reg == 0x00) {
                uint32_t status = emu->adc_isr;
                if (emu->adc_conversion_cycles == 0 && (status & ADC_ADSTA_ADIF))
                    status |= 1u << 2;
                else
                    status &= ~(1u << 2);
                return status;
            }
            if (reg == 0x04) return emu->adc_ier;
            if (reg == 0x08) return emu->adc_cr;
            if (reg == 0x0C) return emu->adc_cfgr1;
            if (reg == 0x14) return emu->adc_smpr;
            if (reg == 0x28) return emu->adc_chselr;
            if (reg == 0x40) return emu_adc_read_result(emu, emu->adc_chselr & 0x0fu, 0);
        }
        if (reg == 0x00) {
            uint32_t channel = (emu->adc_isr >> 4) & 0x0fu;
            uint32_t value = emu_adc_read_result(emu, channel, 1);
            emu->adc_isr &= ~ADC_ADSTA_ADIF;
            return value;
        }
        if (reg == 0x04) return emu->adc_cfgr1;
        if (reg == 0x08) return emu->adc_cr;
        if (reg == 0x14) return emu->adc_isr;
        if (reg >= 0x18 && reg <= 0x38 && (reg & 0x03u) == 0x00) {
            return emu_adc_read_result(emu, (reg - 0x18) >> 2, 0);
        }
        if (reg == 0x5C) return emu->adc_chselr;
        if (reg == 0x60) return emu->adc_sqr3;
        if (reg == 0x64) return emu->adc_sqr1;
        if (reg == 0x68) return emu->adc_smpr;
        if (reg == 0x4C) {
            uint32_t channel = (emu->adc_isr >> 4) & 0x0fu;
            uint32_t value = emu_adc_read_result(emu, channel, 1);
            emu->adc_isr &= ~ADC_ADSTA_ADIF;
            return value;
        }
        return 0;
    }
    emu_reg_offset_t reg = addr - 0x40012400u;
    if (reg == 0x00) return emu->adc_isr;
    if (reg == 0x04) return emu->adc_ier;
    if (reg == 0x08) return emu->adc_cr;
    if (reg == 0x0C) return emu->adc_cfgr1;
    if (reg == 0x10) return emu->adc_smpr; /* F103 SMPR2 */
    if (reg == 0x14) return emu->adc_smpr; /* Cortex-M0 0xCC4350D1 profile SMPR */
    if (reg == 0x28) return emu->adc_chselr;
    if (reg == 0x2C) return emu->adc_sqr1;
    if (reg == 0x34) return emu->adc_sqr3;
    if (reg == 0x40) return emu->adc_dr; /* Cortex-M0 0xCC4350D1 profile DR */
    if (reg == 0x4C) {                   /* F103 DR — clear EOC on read */
        emu->adc_isr &= ~(1u << 1);
        return emu->adc_dr;
    }
    return 0;
}

void emu_adc_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40012400u;
        if (emu->adc_legacy_layout) {
            if (reg == 0x00) {
                emu->adc_isr &= ~val;
                return;
            }
            if (reg == 0x04) {
                emu->adc_ier = val;
                return;
            }
            if (reg == 0x08) {
                emu->adc_cr = val;
                if (val & 1u) emu->adc_isr |= ADC_ADSTA_ADIF;
                if (val & (1u << 2)) emu_adc_trigger(emu);
                return;
            }
            if (reg == 0x0C) {
                emu->adc_cfgr1 = val;
                return;
            }
            if (reg == 0x14) {
                emu->adc_smpr = val;
                return;
            }
            if (reg == 0x28) {
                emu->adc_chselr = val;
                return;
            }
        }
        if (reg == 0x04) {
            emu->adc_cfgr1 = val;
            emu_clock_update(emu);
            return;
        }
        if (reg == 0x08) {
            emu->adc_cr = val;
            if (emu->adc_cr & 1u) emu->adc_isr |= ADC_ADSTA_ADIF;
            if (emu->adc_cr & ((1u << 8) | (1u << 2))) {
                emu_adc_trigger(emu);
            }
            return;
        }
        if (reg == 0x14) {
            emu->adc_isr &= ~(val & 3u);
            return;
        }
        if (reg == 0x5C) {
            emu->adc_chselr = val;
            return;
        }
        if (reg == 0x60) {
            emu->adc_sqr3 = val;
            return;
        }
        if (reg == 0x64) {
            emu->adc_sqr1 = val;
            return;
        }
        if (reg == 0x68) {
            emu->adc_smpr = val;
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0x40012400u;
    if (reg == 0x00) {
        emu->adc_isr &= ~val;
        return;
    } /* rc_w1 */
    if (reg == 0x04) {
        emu->adc_ier = val;
        return;
    }
    if (reg == 0x08) {
        emu->adc_cr = val;
        if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0) && (val & 2u)) {
            emu->adc_cr &= ~3u;
            emu->adc_isr &= ~1u;
        }
        if (emu->adc_cr & (1u << 31)) emu->adc_cr &= ~(1u << 31); /* ADCAL done */
        if (emu->adc_cr & 1u) emu->adc_isr |= 1u;                 /* ADEN → ADRDY */
        if (emu->adc_cr & 4u) {
            int legacy_channel = adc_select_legacy_channel(emu);
            if (legacy_channel >= 0) emu->adc_dr = emu->adc_channel_values[legacy_channel];
            emu->adc_isr |= 4u; /* ADSTART → EOC */
            emu->adc_cr &= ~4u; /* self-clearing */
        }
        if (emu->adc_cr & 8u) emu->adc_cr &= ~8u; /* RSTCAL done */
        if (emu->adc_cr & 1u) {
            emu->adc_isr |= (1u << 1); /* EOC */
            uint32_t ch = emu->adc_sqr3 & 0x1Fu;
            if (ch < ADC_CHANNELS) emu->adc_dr = emu->adc_channel_values[ch];
        }
        return;
    }
    if (reg == 0x0C) {
        emu->adc_cfgr1 = val;
        return;
    }
    if (reg == 0x10) {
        emu->adc_smpr = val;
        return;
    }
    if (reg == 0x14) {
        emu->adc_smpr = val;
        return;
    }
    if (reg == 0x28) {
        emu->adc_chselr = val;
        return;
    }
    if (reg == 0x2C) {
        emu->adc_sqr1 = val;
        return;
    }
    if (reg == 0x34) {
        emu->adc_sqr3 = val;
        return;
    }
}

static uint32_t emu_adc_read_result(cortex_emu_t *emu, uint32_t channel, int include_channel) {
    uint32_t valid = channel < 9u && (emu->adc_isr & ADC_ADSTA_VALID(channel));
    uint32_t overrun = channel < 9u && (emu->adc_isr & ADC_ADSTA_OVERRUN(channel));
    uint32_t value = emu->adc_dr & 0xffffu;
    if (channel < 9u) value = emu->adc_channel_results[channel] & 0xffffu;
    if (include_channel) value |= (channel & 0x0fu) << 16;
    if (overrun) value |= ADC_RESULT_OVERRUN;
    if (valid) value |= ADC_RESULT_VALID;
    if (channel < 9u) {
        emu->adc_isr &= ~(ADC_ADSTA_VALID(channel) | ADC_ADSTA_OVERRUN(channel));
    }
    return value;
}

void emu_adc_trigger(cortex_emu_t *emu) {
    int enabled = emu->adc_legacy_layout ? (emu->adc_cr & 1u) != 0 : (emu->rcc_apb1enr & (1u << 9)) != 0 && (emu->adc_cfgr1 & 1u) != 0;
    if (!enabled || emu->adc_conversion_cycles != 0) return;
    uint32_t channel = emu->adc_chselr & 0x0fu;
    emu->adc_sample_value = channel < ADC_CHANNELS ? emu->adc_channel_values[channel] : 0;
    emu->adc_sample_channel = channel;
    emu->adc_conversion_cycles = 30; /* 14.5 sample + 12.5 conversion clocks at ADCCLK=PCLK/2. */
    emu->adc_isr = (emu->adc_isr & ~ADC_ADSTA_CHANNEL_MASK) | ((channel & 0x0fu) << 4) | ADC_ADSTA_BUSY;
}

void emu_adc_toggle_trigger(cortex_emu_t *emu) {
    uint32_t old_level = emu->adc_trigger_level;
    uint32_t new_level = old_level ^ 1u;
    uint32_t edge = (emu->adc_cr >> 24) & 3u;
    emu->adc_trigger_level = new_level;

    if (edge == 3u) return;                    /* masked */
    if (edge == 1u && new_level != 0u) return; /* falling only */
    if (edge == 2u && new_level == 0u) return; /* rising only */
    emu_adc_trigger(emu);
}

void emu_adc_tick(cortex_emu_t *emu, uint32_t cycles) {
    if (emu->adc_conversion_cycles == 0) return;
    if (cycles < emu->adc_conversion_cycles) {
        emu->adc_conversion_cycles -= cycles;
        return;
    }
    emu->adc_conversion_cycles = 0;
    uint32_t channel = emu->adc_sample_channel;
    emu->adc_dr = emu->adc_sample_value & 0xffffu;
    if (channel < 9u) {
        if (emu->adc_isr & ADC_ADSTA_VALID(channel)) {
            emu->adc_isr |= ADC_ADSTA_OVERRUN(channel);
        }
        emu->adc_channel_results[channel] = emu->adc_dr;
        emu->adc_isr |= ADC_ADSTA_VALID(channel);
    }
    emu->adc_isr = (emu->adc_isr & ~ADC_ADSTA_BUSY) | ADC_ADSTA_ADIF;
    emu->adc_cr &= ~(1u << 8);
    if (emu->adc_cr & 1u) emu_set_pending_exception(emu, 16 + 12);
}
