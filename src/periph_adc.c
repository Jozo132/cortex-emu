#include "cortex_emu_internal.h"
static unsigned f103_adc_divider(const cortex_emu_t *emu) {
    unsigned apb = (emu->rcc_cfgr >> 11) & 7u;
    unsigned divider = apb < 4u ? 1u : 1u << (apb - 3u);
    return divider * (2u + 2u * ((emu->rcc_cfgr >> 14) & 3u));
}

static uint32_t f103_slot_cycles(const cortex_emu_t *emu, uint32_t channel, uint32_t smpr) {
    static const uint16_t cycles[] = {14, 20, 26, 41, 54, 68, 84, 252};
    return cycles[(smpr >> (3u * (channel % 10u))) & 7u] * f103_adc_divider(emu);
}

static int f103_regular_dual(const cortex_emu_t *emu) { return ((emu->adc_ier >> 16) & 15u) == 6u; }

static void f103_adc2_start(cortex_emu_t *emu, unsigned slot) {
    uint32_t *r = emu->adc_secondary_regs;
    if (!(emu->rcc_apb2enr & (1u << 10)) || !(r[2] & 1u) || emu->adc2_cycles) return;
    unsigned channel = (r[13 - slot / 6] >> (5u * (slot % 6))) & 31u;
    if (channel >= ADC_CHANNELS) return;
    emu->adc2_slot = slot;
    emu->adc2_sample = emu->adc_channel_values[channel];
    emu->adc2_cycles = f103_slot_cycles(emu, channel, r[channel < 10u ? 4 : 3]);
    r[0] |= 0x10u;
}

static void f103_adc2_tick(cortex_emu_t *emu, uint32_t cycles) {
    if (!(emu->rcc_apb2enr & (1u << 10))) return;
    uint32_t *r = emu->adc_secondary_regs;
    while (emu->adc2_cycles && cycles >= emu->adc2_cycles) {
        cycles -= emu->adc2_cycles;
        emu->adc2_cycles = 0;
        r[19] = (r[2] & 0x800u) ? emu->adc2_sample << 4 : emu->adc2_sample;
        r[0] |= 2u;
        if (r[1] & 0x20u) emu_set_pending_exception(emu, 16u + 18u);
        if (f103_regular_dual(emu)) break;
        if ((r[1] & 0x100u) && emu->adc2_slot < ((r[11] >> 20) & 15u))
            f103_adc2_start(emu, emu->adc2_slot + 1);
        else if (r[2] & 2u)
            f103_adc2_start(emu, 0);
    }
    if (emu->adc2_cycles) emu->adc2_cycles -= cycles;
}

static void f103_schedule_adc_slot(cortex_emu_t *emu, uint32_t slot);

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

static int adc_sequence_channel(const cortex_emu_t *emu, uint32_t index) {
    if (emu->adc_cfgr1 & 0x200000u) {
        if (index >= 8u) return -1;
        uint32_t channel = (emu->adc_chselr >> (index * 4u)) & 0x0Fu;
        return channel < 15u ? (int)channel : -1;
    }
    for (uint32_t position = 0u; position < ADC_CHANNELS; position++) {
        uint32_t channel = (emu->adc_cfgr1 & 4u) ? ADC_CHANNELS - 1u - position : position;
        if ((emu->adc_chselr & (1u << channel)) && index-- == 0u) return (int)channel;
    }
    return -1;
}

static void adc_schedule_conversion(cortex_emu_t *emu) {
    static const uint16_t sampling_half_cycles[8] = {3, 7, 15, 25, 39, 79, 159, 321};
    int channel = adc_sequence_channel(emu, emu->adc_sequence_index);
    if (channel < 0 || channel >= ADC_CHANNELS) {
        emu->adc_cr &= ~4u;
        return;
    }
    uint32_t selected = (emu->adc_smpr >> (8u + (uint32_t)channel)) & 1u;
    uint32_t sample = (emu->adc_smpr >> (selected * 4u)) & 7u;
    uint32_t resolution = (emu->adc_cfgr1 >> 3) & 3u;
    uint32_t ratio = (emu->adc_cfgr2 & 1u) ? 2u << ((emu->adc_cfgr2 >> 2) & 7u) : 1u;
    uint32_t clock_mode = emu->adc_cfgr2 >> 30;
    uint32_t divider = clock_mode == 2u ? 4u : 2u;
    uint32_t prescaler = (emu->rcc_cfgr >> 12) & 7u;
    if (prescaler >= 4u) divider *= 1u << (prescaler - 3u);
    emu->adc_sample_channel = (uint32_t)channel;
    emu->adc_sample_value = emu->adc_channel_values[channel];
    emu->adc_conversion_cycles = (sampling_half_cycles[sample] + 25u - resolution * 4u) * divider * ratio / 2u;
}

uint32_t emu_adc_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40012800u) {
        uint32_t offset = addr - 0x40012800u;
        if (!(emu->rcc_apb2enr & (1u << 10)) || (emu->rcc_apb2rstr & (1u << 10)) || offset > 0x4cu || (offset & 3u)) return 0;
        if (offset == 0x4cu) emu->adc_secondary_regs[0] &= ~2u;
        return emu->adc_secondary_regs[offset / 4u];
    }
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
        if (reg == 0x0C) return 0;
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
    if (reg == 0x10) return emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? emu->adc_cfgr2 : emu->adc_smpr;
    if (reg == 0x14) return emu->adc_smpr; /* Cortex-M0 0xCC4350D1 profile SMPR */
    if (reg == 0x28) return emu->adc_chselr;
    if (reg == 0x2C) return emu->adc_sqr1;
    if (reg == 0x30) return emu->adc_sqr2;
    if (reg == 0x34) return emu->adc_sqr3;
    if (reg == 0x40) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu->adc_isr &= ~4u;
        return emu->adc_dr;
    }
    if (reg == 0x4C) { /* F103 DR — clear EOC on read */
        emu->adc_isr &= ~(1u << 1);
        return emu->adc_dr;
    }
    return 0;
}

void emu_adc_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40012800u) {
        uint32_t offset = addr - 0x40012800u;
        if (!(emu->rcc_apb2enr & (1u << 10)) || (emu->rcc_apb2rstr & (1u << 10)) || offset >= 0x4cu || (offset & 3u)) return;
        uint32_t *registers = emu->adc_secondary_regs;
        if (!offset)
            registers[0] &= val;
        else
            registers[offset / 4u] = val;
        if (offset == 8u) {
            registers[2] &= ~12u;
            if (!(val & 1u)) emu->adc2_cycles = 0;
            if ((val & 0x005e0001u) == 0x005e0001u && !f103_regular_dual(emu)) {
                registers[2] &= ~(1u << 22);
                if (!emu->adc2_cycles) {
                    f103_adc2_start(emu, 0);
                    /* The SRAM software-trigger window includes CR2 delivery and
                       synchronization. Model two ADCCLK periods before slot 0. */
                    if (emu->in_cpu_exec && emu->adc2_cycles)
                        emu->adc2_cycles += 2u * f103_adc_divider(emu);
                }
            }
        }
        return;
    }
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
            if (emu->adc_cr & ((1u << 8) | (1u << 2))) {
                emu_adc_trigger(emu);
            }
            return;
        }
        if (reg == 0x0C) {
            /* No channel mask at this offset on F0010. */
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
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
            emu->adc_isr &= val;
            return;
        }
        emu->adc_isr &= ~val;
        return;
    } /* rc_w1 */
    if (reg == 0x04) {
        emu->adc_ier = val;
        return;
    }
    if (reg == 0x08) {
        uint32_t previous = emu->adc_cr;
        emu->adc_cr = val;
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
            emu->adc_cr &= ~((1u << 3) | (1u << 2));
            if ((val & 0x005e0001u) == 0x005e0001u) {
                if (f103_regular_dual(emu)) {
                    emu->adc_cr &= ~(1u << 22);
                    if (!emu->adc_conversion_cycles && (emu->rcc_apb2enr & (1u << 9))) {
                        emu->adc_sequence_index = 0;
                        f103_schedule_adc_slot(emu, 0);
                    }
                    return;
                }
                uint32_t channel = emu->adc_sqr3 & 0x1fu;
                if (channel < ADC_CHANNELS)
                    emu->adc_dr = emu->adc_channel_values[channel];
                else if (channel < ADC_CHANNELS + 2u)
                    emu->adc_dr = emu->adc_internal_values[channel - ADC_CHANNELS];
                emu->adc_isr |= 0x12u;
                emu->adc_cr &= ~(1u << 22);
            }
            return;
        }
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
            emu->adc_cr |= previous & 1u;
            if (val & (1u << 31)) {
                emu->adc_cr &= ~(1u << 31);
                emu->adc_isr |= 1u << 11;
            }
            if (val & 2u) {
                emu->adc_cr &= ~7u;
                emu->adc_isr &= ~1u;
                emu->adc_conversion_cycles = 0u;
            }
            if (val & 0x10u) {
                emu->adc_cr &= ~0x14u;
                emu->adc_conversion_cycles = 0u;
            }
            if (emu->adc_cr & 1u) emu->adc_isr |= 1u;
            if ((emu->adc_cr & 5u) == 5u && !emu->adc_conversion_cycles) {
                emu->adc_sequence_index = 0u;
                adc_schedule_conversion(emu);
            }
            return;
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
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0)
            emu->adc_cfgr2 = val;
        else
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
    if (reg == 0x30) {
        emu->adc_sqr2 = val;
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

static uint32_t mm32_adc_slot_channel(const cortex_emu_t *emu, uint32_t idx) {
    if (emu->adc_smpr & 1u) {
        if (idx < 8u) return (emu->adc_chselr >> (idx * 4u)) & 0x0Fu;
        if (idx < 16u) return (emu->adc_sqr3 >> ((idx - 8u) * 4u)) & 0x0Fu;
        return 0u;
    }
    uint32_t mask = emu->adc_ier & 0xFFFFu;
    if (mask != 0u) {
        for (uint32_t ch = 0u; ch < ADC_CHANNELS; ch++) {
            if ((mask & (1u << ch)) && idx-- == 0u) return ch;
        }
    }
    return emu->adc_chselr & 0x0Fu;
}

static uint32_t mm32_adc_seq_len(const cortex_emu_t *emu) {
    if (!(emu->adc_cr & (3u << 9))) return 1u;
    if (emu->adc_smpr & 1u) return (emu->adc_sqr1 & 0x0Fu) + 1u;
    uint32_t mask = emu->adc_ier & 0xFFFFu;
    if (mask != 0u) {
        uint32_t count = 0u;
        for (uint32_t ch = 0u; ch < ADC_CHANNELS; ch++) {
            if (mask & (1u << ch)) count++;
        }
        return count;
    }
    return 1u;
}

static void mm32_adc_schedule_slot(cortex_emu_t *emu, uint32_t slot) {
    uint32_t channel = mm32_adc_slot_channel(emu, slot);
    emu->adc_sample_value = channel < ADC_CHANNELS ? emu->adc_channel_values[channel] : 0u;
    emu->adc_sample_channel = channel;
    emu->adc_conversion_cycles = 30u; /* 14.5 sample + 12.5 conversion clocks at ADCCLK=PCLK/2. */
    emu->adc_isr = (emu->adc_isr & ~ADC_ADSTA_CHANNEL_MASK) | ((channel & 0x0Fu) << 4) | ADC_ADSTA_BUSY;
}

void emu_adc_trigger(cortex_emu_t *emu) {
    int enabled = emu->adc_legacy_layout ? (emu->adc_cr & 1u) != 0 : (emu->rcc_apb1enr & (1u << 9)) != 0 && (emu->adc_cfgr1 & 1u) != 0;
    if (!enabled || emu->adc_conversion_cycles != 0) return;
    emu->adc_sequence_index = 0u;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010 && !emu->adc_legacy_layout) {
        if (!(emu->adc_smpr & 1u)) return;
        mm32_adc_schedule_slot(emu, 0u);
        return;
    }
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

static void f103_schedule_adc_slot(cortex_emu_t *emu, uint32_t slot) {
    uint32_t sequence = slot < 6u ? emu->adc_sqr3 : slot < 12u ? emu->adc_sqr2 : emu->adc_sqr1;
    uint32_t channel = (sequence >> (5u * (slot % 6u))) & 31u;
    if (channel >= ADC_CHANNELS && (!(emu->adc_cr & (1u << 23)) || channel >= ADC_CHANNELS + 2u)) return;
    emu->adc_sample_value = channel < ADC_CHANNELS ? emu->adc_channel_values[channel] : emu->adc_internal_values[channel - ADC_CHANNELS];
    emu->adc_conversion_cycles = f103_slot_cycles(emu, channel, channel >= 10u ? emu->adc_cfgr1 : emu->adc_smpr);
    if (f103_regular_dual(emu)) {
        f103_adc2_start(emu, slot);
        if (emu->adc2_cycles > emu->adc_conversion_cycles) emu->adc_conversion_cycles = emu->adc2_cycles;
    }
    emu->adc_isr |= 0x10u;
}

void emu_adc_timer_trigger(cortex_emu_t *emu, unsigned timer_slot) {
    switch (emu->device_type) {
        case CORTEX_EMU_DEVICE_STM32F103:
            if (timer_slot != 1u || !(emu->rcc_apb1enr & 2u)) return;
            break;
        default: return;
    }
    if (!f103_regular_dual(emu) && (emu->adc_secondary_regs[2] & 0x001e0001u) == 0x00180001u) f103_adc2_start(emu, 0);
    if (!(emu->rcc_apb2enr & (1u << 9)) || (emu->adc_cr & 0x001e0001u) != 0x00180001u || emu->adc_conversion_cycles) return;
    emu->adc_sequence_index = 0u;
    f103_schedule_adc_slot(emu, 0u);
}

void emu_adc_tick(cortex_emu_t *emu, uint32_t cycles) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (emu->adc2_cycles) f103_adc2_tick(emu, cycles);
        if (!(emu->adc_cr & 1u)) emu->adc_conversion_cycles = 0;
        if (!emu->adc_conversion_cycles) return;
        if (cycles < emu->adc_conversion_cycles) {
            emu->adc_conversion_cycles -= cycles;
            return;
        }
        emu->adc_conversion_cycles = 0;
        emu->adc_dr = emu->adc_cr & (1u << 11) ? emu->adc_sample_value << 4 : emu->adc_sample_value;
        if (f103_regular_dual(emu) && (emu->adc_cr & 0x100u)) emu->adc_dr |= emu->adc_secondary_regs[19] << 16;
        emu->adc_isr |= 2u;
        if (emu->adc_ier & 0x20u) emu_set_pending_exception(emu, 16u + 18u);
        if (emu->adc_ier & (1u << 8)) { /* SCAN mode */
            uint32_t seq_len = ((emu->adc_sqr1 >> 20) & 0xfu) + 1u;
            if (emu->adc_sequence_index + 1u < seq_len) {
                emu->adc_sequence_index++;
                f103_schedule_adc_slot(emu, emu->adc_sequence_index);
            } else {
                emu->adc_sequence_index = 0u;
            }
        }
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        if (!emu->adc_conversion_cycles) return;
        if (cycles < emu->adc_conversion_cycles) {
            emu->adc_conversion_cycles -= cycles;
            return;
        }
        emu->adc_conversion_cycles = 0u;
        uint32_t resolution = (emu->adc_cfgr1 >> 3) & 3u;
        uint32_t value = (emu->adc_sample_value & 0x0FFFu) >> (resolution * 2u);
        if (emu->adc_cfgr2 & 1u) value = value * (2u << ((emu->adc_cfgr2 >> 2) & 7u)) >> ((emu->adc_cfgr2 >> 5) & 0x0Fu);
        if (emu->adc_cfgr1 & 0x20u) value <<= 4u + resolution * 2u;
        if (emu->adc_isr & 4u) emu->adc_isr |= 0x10u;
        if (!(emu->adc_isr & 4u) || (emu->adc_cfgr1 & 0x1000u)) emu->adc_dr = value & 0xFFFFu;
        emu->adc_isr |= 6u;
        emu->adc_sequence_index++;
        if (adc_sequence_channel(emu, emu->adc_sequence_index) < 0) {
            emu->adc_isr |= 8u;
            emu->adc_sequence_index = 0u;
            if (!(emu->adc_cfgr1 & 0x2000u)) emu->adc_cr &= ~4u;
        }
        if (emu->adc_isr & emu->adc_ier) emu_set_pending_exception(emu, 16u + 12u);
        if (emu->adc_cr & 4u) adc_schedule_conversion(emu);
        return;
    }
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
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010 && !emu->adc_legacy_layout) {
        uint32_t seq_len = mm32_adc_seq_len(emu);
        if (emu->adc_sequence_index + 1u < seq_len) {
            emu->adc_sequence_index++;
            mm32_adc_schedule_slot(emu, emu->adc_sequence_index);
            return;
        }
        emu->adc_sequence_index = 0u;
        emu->adc_isr = (emu->adc_isr & ~ADC_ADSTA_BUSY) | ADC_ADSTA_ADIF;
        uint32_t admd = (emu->adc_cr >> 9) & 3u;
        if (admd != 2u) emu->adc_cr &= ~(1u << 8);
        if (emu->adc_cr & 1u) emu_set_pending_exception(emu, 16 + 12);
        if (admd == 2u && (emu->adc_cr & (1u << 8))) mm32_adc_schedule_slot(emu, 0u);
        return;
    }
    emu->adc_isr = (emu->adc_isr & ~ADC_ADSTA_BUSY) | ADC_ADSTA_ADIF;
    emu->adc_cr &= ~(1u << 8);
    if (emu->adc_cr & 1u) emu_set_pending_exception(emu, 16 + 12);
}
