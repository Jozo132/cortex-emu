#include "cortex_emu_internal.h"
#if defined(_MSC_VER)
#define EMU_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define EMU_NOINLINE __attribute__((noinline))
#else
#define EMU_NOINLINE
#endif
static EMU_NOINLINE uint32_t emu_clock_divide(uint32_t numerator, uint32_t divisor, uint32_t fallback);

uint32_t emu_rcc_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40021000u;
        if (reg == 0x00) return emu->rcc_cr;
        if (reg == 0x04) return emu->rcc_cfgr;
        if (reg == 0x08) return emu->rcc_cir;
        if (reg == 0x0C) return 0;
        if (reg == 0x10) return emu->rcc_apb1rstr;
        if (reg == 0x14) return emu->rcc_ahbenr;
        if (reg == 0x18) return 0;
        if (reg == 0x1C) return emu->rcc_apb1enr;
        if (reg == 0x24) return emu->rcc_csr;
        if (reg == 0x28) return emu->rcc_ahbrstr;
        return 0;
    }
    emu_reg_offset_t reg = addr - 0x40021000u;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x34) return emu->rcc_ahb2enr;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x38) return emu->rcc_ahbenr;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x3C) return emu->rcc_apb1enr;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x40) return emu->rcc_apb2enr;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x2C) return emu->rcc_apb1rstr;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x30) return emu->rcc_apb2rstr;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x60) return emu->rcc_csr;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x08) return emu->rcc_cfgr;
    if (reg == 0x00) return emu->rcc_cr;
    if (reg == 0x04) return emu->rcc_cfgr;
    if (reg == 0x08) return emu->rcc_cir;
    if (reg == 0x0C) return emu->rcc_apb2rstr;
    if (reg == 0x10) return emu->rcc_apb1rstr;
    if (reg == 0x14) return emu->rcc_ahbenr;
    if (reg == 0x18) return emu->rcc_apb2enr;
    if (reg == 0x1C) return emu->rcc_apb1enr;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && reg == 0x24) return emu->rcc_csr;
    return 0;
}

void emu_rcc_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40021000u;
        if (reg == 0x00) {
            emu->rcc_cr = val;
            if (emu->rcc_cr & 0x01u)
                emu->rcc_cr |= 0x02u; /* HSION → HSIRDY */
            else
                emu->rcc_cr &= ~0x02u;
            if (emu->rcc_cr & (1u << 16))
                emu->rcc_cr |= (1u << 17); /* HSEON → HSERDY */
            else
                emu->rcc_cr &= ~(1u << 17);
            return;
        }
        if (reg == 0x04) {
            emu->rcc_cfgr = val;
            uint32_t sw = emu->rcc_cfgr & 3u;
            int ready;
            if (sw == 0u || sw == 2u)
                ready = (emu->rcc_cr & 2u) != 0u;
            else if (sw == 1u)
                ready = (emu->rcc_cr & (1u << 17)) != 0u;
            else
                ready = (emu->rcc_csr & 2u) != 0u;
            if (ready) emu->rcc_cfgr = (emu->rcc_cfgr & ~0x0cu) | (sw << 2);
            emu_clock_update(emu);
            return;
        }
        if (reg == 0x08) {
            emu->rcc_cir = 0;
            return;
        }
        if (reg == 0x0C) return;
        if (reg == 0x10) {
            uint32_t rising = val & ~emu->rcc_apb1rstr;
            emu->rcc_apb1rstr = val;
            if (rising & (1u << 1)) emu_timer_reset_one(emu, 1);
            if (rising & (1u << 2)) emu_timer_reset_one(emu, 0);
            if (rising & (1u << 3)) {
                emu_timer_reset_one(emu, 2); /* MM32F0010 TIM14 at 0x40014000. */
                emu_timer_reset_one(emu, 5); /* Legacy MM32F0020 TIM14 mapping. */
            }
            if (rising & (1u << 9)) {
                emu->adc_isr = emu->adc_cr = emu->adc_cfgr1 = emu->adc_chselr = 0;
                emu->adc_legacy_layout = 0;
                emu->adc_conversion_cycles = 0;
            }
            if (rising & (1u << 11)) emu_wwdg_reset(emu);
            if (rising & (1u << 12)) emu_spi_reset(emu);
            if (rising & (1u << 16)) emu_uart_reset_one(emu, 0);
            if (rising & (1u << 17)) emu_uart_reset_one(emu, 1);
            if (rising & (1u << 21)) emu_i2c_reset(emu);
            if (rising & (1u << 30)) emu_syscfg_reset(emu);
            return;
        }
        if (reg == 0x14) {
            emu->rcc_ahbenr = val;
            return;
        }
        if (reg == 0x18) return;
        if (reg == 0x1C) {
            emu->rcc_apb1enr = val;
            return;
        }
        if (reg == 0x24) {
            emu->rcc_csr = val;
            if (val & 1u)
                emu->rcc_csr |= 2u;
            else
                emu->rcc_csr &= ~2u;
            return;
        }
        if (reg == 0x28) {
            uint32_t rising = val & ~emu->rcc_ahbrstr;
            emu->rcc_ahbrstr = val;
            for (int port = 0; port < 2; port++) {
                if ((rising & (1u << (17 + port))) == 0) continue;
                emu->gpio_idr[port] = emu->gpio_odr[port] = 0;
                emu->gpio_crl[port] = emu->gpio_crh[port] = 0x44444444u;
                emu->gpio_lckr[port] = emu->gpio_afrl[port] = emu->gpio_afrh[port] = 0;
            }
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0x40021000u;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x34) {
        emu->rcc_ahb2enr = val;
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && reg == 0x38) {
        emu->rcc_ahbenr = val;
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && (reg == 0x3C || reg == 0x40)) {
        if (reg == 0x3C)
            emu->rcc_apb1enr = val;
        else
            emu->rcc_apb2enr = val;
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && (reg == 0x2C || reg == 0x30)) {
        uint32_t *reset = reg == 0x2C ? &emu->rcc_apb1rstr : &emu->rcc_apb2rstr;
        uint32_t rising = val & ~*reset;
        *reset = val;
        if (reg == 0x2C) {
            if (rising & 0x02u) emu_timer_reset_one(emu, 1);
        } else {
            if (rising & 0x0800u) emu_timer_reset_one(emu, 0);
            if (rising & 0x8000u) emu_timer_reset_one(emu, 5);
            if (rising & 0x20000u) emu_timer_reset_one(emu, 7);
            if (rising & 0x40000u) emu_timer_reset_one(emu, 6);
        }
        return;
    }
    if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0) && reg == 0x60) {
        emu->rcc_csr = (val & ~2u) | ((val & 1u) << 1);
        return;
    }
    if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0) && reg == 0x08) {
        emu->rcc_cfgr = (val & ~0x38u) | ((val & 7u) << 3);
        emu_clock_update(emu);
        return;
    }
    if (reg == 0x00) {
        emu->rcc_cr = val;
        if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0)) {
            if (val & (1u << 8))
                emu->rcc_cr |= 1u << 10;
            else
                emu->rcc_cr &= ~(1u << 10);
            emu_clock_update(emu);
            return;
        }
        if (emu->rcc_cr & 0x01u)
            emu->rcc_cr |= 0x02u; /* HSION → HSIRDY */
        else
            emu->rcc_cr &= ~0x02u;
        if (emu->rcc_cr & (1u << 16))
            emu->rcc_cr |= (1u << 17); /* HSEON → HSERDY */
        else
            emu->rcc_cr &= ~(1u << 17);
        if (emu->rcc_cr & (1u << 24))
            emu->rcc_cr |= (1u << 25); /* PLLON → PLLRDY */
        else
            emu->rcc_cr &= ~(1u << 25);
        return;
    }
    if (reg == 0x04) {
        emu->rcc_cfgr = val;
        uint32_t sw = emu->rcc_cfgr & 3;
        emu->rcc_cfgr = (emu->rcc_cfgr & ~0x0Cu) | (sw << 2); /* SWS mirrors SW */
        return;
    }
    if (reg == 0x08) {
        emu->rcc_cir = 0;
        return;
    }
    if (reg == 0x0C) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (val & ~emu->rcc_apb2rstr & (1u << 11))) emu_timer_reset_one(emu, 0);
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (val & ~emu->rcc_apb2rstr & (1u << 9)))
            emu_profile_reset_instance(emu, 0x40012400u);
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (val & (1u << 10))) {
            emu->adc2_cycles = 0;
            for (unsigned index = 0; index < sizeof emu->adc_secondary_regs / sizeof emu->adc_secondary_regs[0]; ++index)
                emu->adc_secondary_regs[index] = 0;
        }
        emu->rcc_apb2rstr = val;
        return;
    }
    if (reg == 0x10) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
            uint32_t rising = val & ~emu->rcc_apb1rstr;
            if (rising & 1u) emu_timer_reset_one(emu, 3);
            if (rising & 2u) emu_timer_reset_one(emu, 1);
            if (rising & 4u) emu_timer_reset_one(emu, 4);
            if (rising & (1u << 14)) emu_spi2_reset(emu);
            if (rising & (1u << 25)) emu_can_reset(emu);
            if (rising & (1u << 11)) emu_wwdg_reset(emu);
        }
        emu->rcc_apb1rstr = val;
        return;
    }
    if (reg == 0x14) {
        emu->rcc_ahbenr = val;
        return;
    }
    if (reg == 0x18) {
        if ((emu->rcc_apb2enr ^ val) & (1u << 11)) emu->tim_encoder[0].valid = 0;
        emu->rcc_apb2enr = val;
        return;
    }
    if (reg == 0x1C) {
        uint32_t changed = emu->rcc_apb1enr ^ val;
        if (changed & 1u) emu->tim_encoder[3].valid = 0;
        if (changed & 2u) emu->tim_encoder[1].valid = 0;
        if (changed & 4u) emu->tim_encoder[4].valid = 0;
        emu->rcc_apb1enr = val;
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && reg == 0x24) {
        uint32_t flags = val & (1u << 24) ? 0u : emu->rcc_csr & 0xfc000000u;
        emu->rcc_csr = flags | (val & 1u) | (((val & 1u) || emu->iwdg_running) ? 2u : 0u);
    }
}

static EMU_NOINLINE uint32_t emu_clock_divide(uint32_t numerator, uint32_t divisor, uint32_t fallback) {
    if (divisor != 0u) return numerator / divisor;
    if (fallback != 0u) return numerator / fallback;
    return numerator;
}

void emu_clock_update(cortex_emu_t *emu) {
    static const uint16_t ahb_div[16] = {1, 1, 1, 1, 1, 1, 1, 1, 2, 4, 8, 16, 64, 128, 256, 512};
    static const uint8_t apb_div[8] = {1, 1, 1, 1, 2, 4, 8, 16};
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        uint32_t sysclk = 48000000u >> ((emu->rcc_cr >> 11) & 7u);
        uint32_t hdiv = ahb_div[(emu->rcc_cfgr >> 8) & 15u];
        uint32_t pdiv = apb_div[(emu->rcc_cfgr >> 12) & 7u];
        emu->clock_sysclk_hz = sysclk;
        emu->clock_hclk_hz = emu_clock_divide(sysclk, hdiv, 1u);
        emu->clock_pclk_hz = emu_clock_divide(emu->clock_hclk_hz, pdiv, 1u);
        emu->clock_tim_hz = emu->clock_pclk_hz * (pdiv == 1u ? 1u : 2u);
        emu->clock_adc_hz = emu->clock_pclk_hz / 2u;
        return;
    }
    uint32_t source = (emu->rcc_cfgr >> 2) & 3u;
    uint32_t sysclk;
    if (source == 0)
        sysclk = emu_clock_divide(emu->clock_hsi_hz, 6u, 6u);
    else if (source == 1)
        sysclk = emu->clock_hse_hz;
    else if (source == 2)
        sysclk = emu->clock_hsi_hz;
    else
        sysclk = 40000u;
    uint32_t hdiv = ahb_div[(emu->rcc_cfgr >> 4) & 15u];
    uint32_t pdiv = apb_div[(emu->rcc_cfgr >> 8) & 7u];
    emu->clock_sysclk_hz = sysclk;
    emu->clock_hclk_hz = emu_clock_divide(sysclk, hdiv, 1u);
    emu->clock_pclk_hz = emu_clock_divide(emu->clock_hclk_hz, pdiv, 1u);
    emu->clock_tim_hz = pdiv == 1 ? emu->clock_pclk_hz : emu->clock_pclk_hz * 2u;
    uint32_t adc_div = ((emu->adc_cfgr1 >> 4) & 7u) | ((emu->adc_cfgr1 >> 11) & 8u);
    uint32_t adc_divisor = adc_div + 2u;
    emu->clock_adc_hz = emu_clock_divide(emu->clock_pclk_hz, adc_divisor, 2u);
}
