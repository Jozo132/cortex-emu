#include "cortex_emu_internal.h"
static int mm32f0010_peripheral_address_valid(uint32_t addr);
static int mm32f0010_peripheral_clock_enabled(const cortex_emu_t *emu, uint32_t addr);

static uint32_t dwt_cycles(const cortex_emu_t *emu) {
    return emu->dwt_cycles +
           (((emu->dwt_control & 1u) && (emu->debug_control & 0x01000000u)) ? (uint32_t)(emu->total_cycles - emu->dwt_anchor) : 0u);
}

static int f401_hsi_pll_valid(uint32_t value) {
    uint32_t m = value & 0x3fu;
    uint32_t n = (value >> 6) & 0x1ffu;
    uint32_t p = 2u * (((value >> 16) & 3u) + 1u);
    uint32_t q = (value >> 24) & 0x0fu;
    return !(value & ~0x0f037fffu) && m >= 8u && m <= 16u && n >= 50u && n <= 432u && q >= 2u && 16u * n >= 192u * m &&
           16u * n <= 432u * m && 16u * n <= 84u * m * p;
}

static int f401_gpio_register(emu_reg_offset_t reg) {
    return reg == 0x00 || reg == 0x04 || reg == 0x08 || reg == 0x0c || reg == 0x10 || reg == 0x14 || reg == 0x18 || reg == 0x20 ||
           reg == 0x24;
}

static uint32_t f401_gpio_read(cortex_emu_t *emu, uint32_t port, emu_reg_offset_t reg) {
    uint32_t outputs = 0;
    for (uint32_t pin = 0; pin < 16; pin++) {
        uint32_t bit = 1u << pin;
        if (((emu->gpio_moder[port] >> (pin * 2)) & 3u) == 1u && (!(emu->gpio_otyper[port] & bit) || !(emu->gpio_odr[port] & bit)))
            outputs |= bit;
    }
    switch (reg) {
        case 0x00: return emu->gpio_moder[port];
        case 0x04: return emu->gpio_otyper[port];
        case 0x08: return emu->gpio_ospeedr[port];
        case 0x0c: return emu->gpio_pupdr[port];
        case 0x10: return (emu->gpio_idr[port] & ~outputs) | (emu->gpio_odr[port] & outputs);
        case 0x14: return emu->gpio_odr[port];
        case 0x20: return emu->gpio_afrl[port];
        case 0x24: return emu->gpio_afrh[port];
        default: return 0;
    }
}

static void f401_gpio_write(cortex_emu_t *emu, uint32_t port, emu_reg_offset_t reg, uint32_t val) {
    switch (reg) {
        case 0x00: emu->gpio_moder[port] = val; break;
        case 0x04: emu->gpio_otyper[port] = val & 0xffffu; break;
        case 0x08: emu->gpio_ospeedr[port] = val; break;
        case 0x0c: emu->gpio_pupdr[port] = val; break;
        case 0x14: emu->gpio_odr[port] = val & 0xffffu; break;
        case 0x18: emu->gpio_odr[port] = (emu->gpio_odr[port] & ~(val >> 16)) | (val & 0xffffu); break;
        case 0x20: emu->gpio_afrl[port] = val; break;
        case 0x24: emu->gpio_afrh[port] = val; break;
    }
}

uint32_t emu_periph_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr >= 0x40021800u && addr < 0x40021900u) return emu_exti_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr >= 0x40020800u && addr < 0x4002080Cu) return emu_dma_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr >= 0x50000000u && addr < 0x50000800u) return emu_gpio_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (!mm32f0010_peripheral_address_valid(addr)) return 0;
        if (addr >= 0xE000E100u && addr < 0xE000E500u) return emu_nvic_read(emu, addr);
        if (addr >= 0xE000E010u && addr < 0xE000E020u) return emu_systick_read(emu, addr);
        if (addr >= 0xE000ED00u && addr < 0xE000ED40u) return emu_scb_read(emu, addr);
        if (!mm32f0010_peripheral_clock_enabled(emu, addr)) return 0;
        if (addr >= 0x48000000u && addr < 0x48002000u) return emu_gpio_read(emu, addr);
        if (addr >= 0x40010800u && addr < 0x40011400u) return emu_gpio_read(emu, addr);
        if (addr >= 0x40020000u && addr < 0x40020400u) return emu_dma_read(emu, addr);
        if (addr >= 0x40021000u && addr < 0x40021400u) return emu_rcc_read(emu, addr);
        if (addr >= 0x40012400u && addr < 0x40012800u) return emu_adc_read(emu, addr);
        if (addr >= 0x40022000u && addr < 0x40022400u) return emu_flash_read(emu, addr);
        if (emu_uart_index(emu, addr) >= 0) return emu_uart_read(emu, addr);
        if (addr >= 0x40013000u && addr < 0x40013400u) return emu_spi_read(emu, addr);
        if (addr >= 0x40005400u && addr < 0x40005800u) return emu_i2c_read(emu, addr);
        if (addr >= 0x40003000u && addr < 0x40003400u) return emu_iwdg_read(emu, addr);
        if (addr >= 0x40002C00u && addr < 0x40003000u) return emu_wwdg_read(emu, addr);
        if (addr >= 0x40010400u && addr < 0x40010800u) return emu_exti_read(emu, addr);
        if (addr >= 0x40010000u && addr < 0x40010400u) return emu_syscfg_read(emu, addr);
        if (addr >= 0x40007000u && addr < 0x40007400u) return emu_pwr_read(emu, addr);
        if (addr >= 0x40023000u && addr < 0x40023400u) return emu_crc_read(emu, addr);
        if (addr == 0x40013400u) return 0x8C4350D1u;
        if (addr == 0x1FFFF7E0u) return 0;
        if (addr == 0xE0042000u) return 0;
        if (addr == 0x40015800u) return 0u;
        if (addr == 0x40015804u) return 0u;
        if (emu_timer_index(emu, addr) >= 0) return emu_timer_read(emu, addr);
        return PERIPH_NOT_HANDLED;
    }
    if (emu->core_type >= CORTEX_EMU_CORE_M3 && addr == 0xe0001000u) return emu->dwt_control;
    if (emu->core_type >= CORTEX_EMU_CORE_M3 && addr == 0xe0001004u) return dwt_cycles(emu);
    if (emu->core_type >= CORTEX_EMU_CORE_M3 && addr == 0xe000edfcu) return emu->debug_control;
    if (emu->core_type >= CORTEX_EMU_CORE_M3 && addr >= 0xe000ed90u && addr <= 0xe000eda0u) return emu_scb_read(emu, addr);
    if ((emu->core_type == CORTEX_EMU_CORE_M4 || (emu->cpu_features & EMU_FEATURE_FPU)) && addr == 0xe000ef34u) return emu->fpu_fpccr;
    if (emu_timer_index(emu, addr) >= 0) return emu_timer_read(emu, addr);
    if (emu_uart_index(emu, addr) >= 0) return emu_uart_read(emu, addr);
    if ((emu->cpu_features & EMU_FEATURE_FPU) && addr == 0xe000ed88u) return emu_scb_read(emu, addr);
    if (addr >= 0x40013000u && addr < 0x40013400u) return emu_spi_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr >= 0x40026400u && addr < 0x40026800u) return emu_dma_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) {
        if (addr == 0x40023800u) return emu->rcc_cr;
        if (addr == 0x40023804u) return emu->rcc_pllcfgr;
        if (addr == 0x40023808u) return emu->rcc_cfgr;
        if (addr == 0x4002380cu) return 0;
        if (addr == 0x40023830u) return emu->rcc_ahb1enr;
        if (addr == 0x40023834u) return emu->rcc_ahb2enr;
        if (addr == 0x40023840u) return emu->rcc_apb1enr;
        if (addr == 0x40023844u) return emu->rcc_apb2enr;
        if (addr == 0x40007000u) return (emu->rcc_apb1enr & 0x10000000u) ? 0x8000u : 0;
        if (addr == 0x40023c00u) return emu->flash_acr;
        if (addr == 0x40023c10u) return emu->flash_locked ? 0x80000000u : 0;
        if (addr >= 0x40023000u && addr < 0x40023400u) {
            if (addr != 0x40023000u && addr != 0x40023004u && addr != 0x40023008u) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
                return 0;
            }
            return (emu->rcc_ahb1enr & 0x1000u) ? emu_crc_read(emu, addr) : 0;
        }
        if (addr == 0x50000008u || addr == 0x5000000cu || addr == 0x50000010u || addr == 0x50000018u || addr == 0x50000038u ||
            addr == 0x50000040u || addr == 0x50000804u || addr == 0x50000e00u) {
            if (!(emu->rcc_ahb2enr & 0x80u)) return 0;
            if (addr == 0x50000008u) return emu->otg_fs_gahbcfg;
            if (addr == 0x5000000cu) return emu->otg_fs_gusbcfg;
            if (addr == 0x50000010u) return 0x80000000u;
            if (addr == 0x50000018u) return emu->otg_fs_gintmsk;
            if (addr == 0x50000038u) return emu->otg_fs_gccfg;
            if (addr == 0x50000804u) return emu->otg_fs_dctl;
            if (addr == 0x50000e00u) return 0;
            return 0x4f54281au;
        }
        if (addr >= 0x40020000u && addr < 0x40020c00u) {
            uint32_t port = (addr - 0x40020000u) / 0x400u, reg = (addr - 0x40020000u) % 0x400u;
            if (!f401_gpio_register(reg)) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
                return 0;
            }
            return (emu->rcc_ahb1enr & (1u << port)) ? f401_gpio_read(emu, port, reg) : 0;
        }
        if (addr >= 0x40013800u && addr < 0x40013c00u) return (emu->rcc_apb2enr & (1u << 14)) ? emu_syscfg_read(emu, addr) : 0;
        if (addr >= 0x40013c00u && addr < 0x40014000u) return emu_exti_read(emu, addr);
        if (addr >= 0x40000000u && addr < 0x60000000u) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return 0;
        }
    }
    if (addr >= 0xE000E100u && addr < 0xE000E500u) return emu_nvic_read(emu, addr);
    if (addr >= 0xE000E010u && addr < 0xE000E020u) return emu_systick_read(emu, addr);
    if (addr >= 0xE000ED00u && addr < 0xE000ED40u) return emu_scb_read(emu, addr);
    if (addr >= 0x48000000u && addr < 0x48002000u) return emu_gpio_read(emu, addr);
    if (addr >= 0x40010800u && addr < 0x40011400u) return emu_gpio_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40011400u && addr < 0x40011c00u) return emu_gpio_read(emu, addr);
    if (addr >= 0x40020000u && addr < 0x40020400u) return emu_dma_read(emu, addr);
    if (addr >= 0x40021000u && addr < 0x40021400u) return emu_rcc_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40012800u && addr < 0x40012c00u) return emu_adc_read(emu, addr);
    if (addr >= 0x40012400u && addr < 0x40012800u) return emu_adc_read(emu, addr);
    if (addr >= 0x40022000u && addr < 0x40022400u) return emu_flash_read(emu, addr);
    if (addr >= 0x40005400u && addr < 0x40005800u) return emu_i2c_read(emu, addr);
    if (addr >= 0x40002800u && addr < 0x40002C00u) return emu_rtc_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40006C00u && addr < 0x40007000u) return emu_bkp_read(emu, addr);
    if (addr >= 0x40003000u && addr < 0x40003400u) return emu_iwdg_read(emu, addr);
    if (addr >= 0x40002C00u && addr < 0x40003000u) return emu_wwdg_read(emu, addr);
    if (addr >= 0x40010400u && addr < 0x40010800u) return emu_exti_read(emu, addr);
    if (addr >= 0x40010000u && addr < 0x40010400u) return emu_syscfg_read(emu, addr);
    if (addr >= 0x40007000u && addr < 0x40007400u) return emu_pwr_read(emu, addr);
    if (addr >= 0x40023000u && addr < 0x40023400u) return emu_crc_read(emu, addr);
    if (addr == 0x40013400u) return 0xCC4350D1u;
    if (addr == 0x1FFFF7E0u) return 0x0040u;
    if (addr == 0xE0042000u) return 0x20036410u;
    if (addr == 0x40015800u) return 0u;
    if (addr == 0x40015804u) return 0u;
    return PERIPH_NOT_HANDLED;
}

int emu_periph_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr >= 0x40021800u && addr < 0x40021900u) {
        emu_exti_write(emu, addr, val);
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr >= 0x40020800u && addr < 0x4002080Cu) {
        emu_dma_write(emu, addr, val);
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr >= 0x50000000u && addr < 0x50000800u) {
        emu_gpio_write(emu, addr, val);
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (!mm32f0010_peripheral_address_valid(addr)) return 1;
        if (addr >= 0xE000E100u && addr < 0xE000E500u) {
            emu_nvic_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0xE000E010u && addr < 0xE000E020u) {
            emu_systick_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0xE000ED00u && addr < 0xE000ED40u) {
            emu_scb_write(emu, addr, val);
            return 1;
        }
        if (!mm32f0010_peripheral_clock_enabled(emu, addr)) return 1;
        if (addr >= 0x48000000u && addr < 0x48002000u) {
            emu_gpio_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40010800u && addr < 0x40011400u) {
            emu_gpio_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40020000u && addr < 0x40020400u) {
            emu_dma_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40021000u && addr < 0x40021400u) {
            emu_rcc_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40012400u && addr < 0x40012800u) {
            emu_adc_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40022000u && addr < 0x40022400u) {
            emu_flash_write(emu, addr, val);
            return 1;
        }
        if (emu_uart_index(emu, addr) >= 0) {
            emu_uart_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40013000u && addr < 0x40013400u) {
            emu_spi_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40005400u && addr < 0x40005800u) {
            emu_i2c_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40003000u && addr < 0x40003400u) {
            emu_iwdg_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40002C00u && addr < 0x40003000u) {
            emu_wwdg_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40010400u && addr < 0x40010800u) {
            emu_exti_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40010000u && addr < 0x40010400u) {
            emu_syscfg_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40007000u && addr < 0x40007400u) {
            emu_pwr_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40023000u && addr < 0x40023400u) {
            emu_crc_write(emu, addr, val);
            return 1;
        }
        if (emu_timer_index(emu, addr) >= 0) {
            emu_timer_write(emu, addr, val);
            return 1;
        }
        return 0;
    }
    if (emu->core_type >= CORTEX_EMU_CORE_M3 && (addr == 0xe0001000u || addr == 0xe0001004u || addr == 0xe000edfcu)) {
        emu->dwt_cycles = dwt_cycles(emu);
        emu->dwt_anchor = emu->total_cycles;
        if (addr == 0xe0001000u)
            emu->dwt_control = val & 1u;
        else if (addr == 0xe0001004u)
            emu->dwt_cycles = val;
        else
            emu->debug_control = val & 0x01000000u;
        return 1;
    }
    if ((emu->core_type == CORTEX_EMU_CORE_M4 || (emu->cpu_features & EMU_FEATURE_FPU)) && addr == 0xe000ef34u) {
        emu->fpu_fpccr = val & 0xc0000000u;
        return 1;
    }
    if (emu_timer_index(emu, addr) >= 0) {
        emu_timer_write(emu, addr, val);
        return 1;
    }
    if (emu_uart_index(emu, addr) >= 0) {
        emu_uart_write(emu, addr, val);
        return 1;
    }
    if ((emu->cpu_features & EMU_FEATURE_FPU) && addr == 0xe000ed88u) {
        emu_scb_write(emu, addr, val);
        return 1;
    }
    if (emu->core_type >= CORTEX_EMU_CORE_M3 && addr >= 0xe000ed90u && addr <= 0xe000eda0u) {
        emu_scb_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40013000u && addr < 0x40013400u) {
        emu_spi_write(emu, addr, val);
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr >= 0x40026400u && addr < 0x40026800u) {
        emu_dma_write(emu, addr, val);
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) {
        if (addr == 0x40023800u) {
            if ((val & ~0x03000000u) == 0x83u && ((val & 0x01000000u) || (emu->rcc_cfgr & 0x0cu) != 8u) &&
                (!(val & 0x01000000u) || f401_hsi_pll_valid(emu->rcc_pllcfgr))) {
                emu->rcc_cr = 0x83u | ((val & 0x01000000u) ? 0x03000000u : 0);
            } else {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            }
            return 1;
        }
        if (addr == 0x40023808u) {
            uint32_t source = val & 3u;
            if (!(val & ~0xfcffu) && (source == 0u || (source == 2u && (emu->rcc_cr & 0x02000000u))))
                emu->rcc_cfgr = (val & ~0x0cu) | (source << 2);
            else {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            }
            return 1;
        }
        if (addr == 0x40023800u || addr == 0x40023804u || addr == 0x40023808u || addr == 0x4002380cu) {
            if ((addr == 0x40023804u && !(emu->rcc_cr & 0x01000000u) && (val == 0x24003010u || f401_hsi_pll_valid(val))) ||
                (addr == 0x4002380cu && val == 0x00bf0000u)) {
                if (addr == 0x40023804u) emu->rcc_pllcfgr = val;
                return 1;
            }
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return 1;
        }
        if (addr == 0x40023830u) {
            if (val & ~0x401007u) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            } else
                emu->rcc_ahb1enr = val;
            return 1;
        }
        if (addr == 0x40023834u) {
            if (val & ~0x80u) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            } else
                emu->rcc_ahb2enr = val;
            return 1;
        }
        if (addr >= 0x40023000u && addr < 0x40023400u) {
            if ((addr != 0x40023000u && addr != 0x40023004u && addr != 0x40023008u) || (addr == 0x40023008u && (val & ~1u))) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            } else if (emu->rcc_ahb1enr & 0x1000u)
                emu_crc_write(emu, addr, val);
            return 1;
        }
        if (addr == 0x40023840u || addr == 0x40023844u) {
            uint32_t mask = addr == 0x40023840u ? 0x10020001u : 0x5000u;
            if (val & ~mask) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            } else if (addr == 0x40023840u)
                emu->rcc_apb1enr = val;
            else
                emu->rcc_apb2enr = val;
            return 1;
        }
        if (addr == 0x40023c00u) {
            if (val & ~0x707u) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            } else
                emu->flash_acr = val;
            return 1;
        }
        if (addr == 0x40023c04u) {
            if (emu->flash_locked && emu->flash_key_stage == 0 && val == 0x45670123u)
                emu->flash_key_stage = 1;
            else if (emu->flash_locked && emu->flash_key_stage == 1 && val == 0xcdef89abu) {
                emu->flash_locked = 0;
                emu->flash_key_stage = 0;
            } else {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            }
            return 1;
        }
        if (addr == 0x40023c10u) {
            if (val == 0x80000000u) {
                emu->flash_locked = 1;
                emu->flash_key_stage = 0;
            } else {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            }
            return 1;
        }
        if (addr == 0x40007000u) {
            if (!(emu->rcc_apb1enr & 0x10000000u) || val == 0x8000u) return 1;
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return 1;
        }
        if (addr == 0x50000010u) {
            if (!(emu->rcc_ahb2enr & 0x80u)) return 1;
            if ((val & ~0x80000001u) || !(val & 1u) || !(emu->rcc_cr & 0x02000000u)) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            } else {
                emu->otg_fs_gahbcfg &= 1u;
                emu->otg_fs_gusbcfg = 0x1440u | (emu->otg_fs_gusbcfg & 0x40000000u);
                emu->otg_fs_gintmsk = 0;
                emu->otg_fs_dctl = 0;
            }
            return 1;
        }
        if (addr == 0x50000008u || addr == 0x5000000cu || addr == 0x50000018u || addr == 0x50000038u || addr == 0x50000804u ||
            addr == 0x50000e00u) {
            if (!(emu->rcc_ahb2enr & 0x80u)) return 1;
            if (addr == 0x50000008u && !(val & ~0x181u))
                emu->otg_fs_gahbcfg = val;
            else if (addr == 0x5000000cu && (val & ~0x40000f00u) == 0x1040u)
                emu->otg_fs_gusbcfg = val;
            else if (addr == 0x50000018u && !(val & ~0xc3010u))
                emu->otg_fs_gintmsk = val;
            else if (addr == 0x50000038u && !(val & ~0x1ffffu))
                emu->otg_fs_gccfg = 0xffffu | (val & 0x10000u);
            else if (addr == 0x50000804u && !(val & ~2u))
                emu->otg_fs_dctl = val;
            else if (addr == 0x50000e00u && val == 0)
                return 1;
            else {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
            }
            return 1;
        }
        if (addr >= 0x40020000u && addr < 0x40020c00u) {
            uint32_t port = (addr - 0x40020000u) / 0x400u, reg = (addr - 0x40020000u) % 0x400u;
            if (!f401_gpio_register(reg)) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
                return 1;
            }
            if (emu->rcc_ahb1enr & (1u << port)) f401_gpio_write(emu, port, reg, val);
            return 1;
        }
        if (addr >= 0x40013800u && addr < 0x40013c00u) {
            if (emu->rcc_apb2enr & (1u << 14)) emu_syscfg_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40013c00u && addr < 0x40014000u) {
            emu_exti_write(emu, addr, val);
            return 1;
        }
        if (addr >= 0x40000000u && addr < 0x60000000u) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return 1;
        }
    }
    if (addr >= 0xE000E100u && addr < 0xE000E500u) {
        emu_nvic_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0xE000E010u && addr < 0xE000E020u) {
        emu_systick_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0xE000ED00u && addr < 0xE000ED40u) {
        emu_scb_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x48000000u && addr < 0x48002000u) {
        emu_gpio_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40010800u && addr < 0x40011400u) {
        emu_gpio_write(emu, addr, val);
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40011400u && addr < 0x40011c00u) {
        emu_gpio_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40020000u && addr < 0x40020400u) {
        emu_dma_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40021000u && addr < 0x40021400u) {
        emu_rcc_write(emu, addr, val);
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40012800u && addr < 0x40012c00u) {
        emu_adc_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40012400u && addr < 0x40012800u) {
        emu_adc_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40022000u && addr < 0x40022400u) {
        emu_flash_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40005400u && addr < 0x40005800u) {
        emu_i2c_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40002800u && addr < 0x40002C00u) {
        emu_rtc_write(emu, addr, val);
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40006C00u && addr < 0x40007000u) {
        emu_bkp_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40003000u && addr < 0x40003400u) {
        emu_iwdg_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40002C00u && addr < 0x40003000u) {
        emu_wwdg_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40010400u && addr < 0x40010800u) {
        emu_exti_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40010000u && addr < 0x40010400u) {
        emu_syscfg_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40007000u && addr < 0x40007400u) {
        emu_pwr_write(emu, addr, val);
        return 1;
    }
    if (addr >= 0x40023000u && addr < 0x40023400u) {
        emu_crc_write(emu, addr, val);
        return 1;
    }
    return 0;
}

static int mm32f0010_peripheral_address_valid(uint32_t addr) {
    static const uint32_t bases[] = {0x40000400u, 0x40002c00u, 0x40003000u, 0x40004400u, 0x40005400u, 0x40007000u,
                                     0x40010000u, 0x40010400u, 0x40012400u, 0x40012c00u, 0x40013000u, 0x40013800u,
                                     0x40014000u, 0x40021000u, 0x40022000u, 0x40023000u, 0x48000000u, 0x48000400u};
    if (addr < 0x40000000u || addr >= 0x60000000u) return 1;
    for (uint32_t index = 0; index < sizeof(bases) / sizeof(bases[0]); index++)
        if (addr >= bases[index] && addr < bases[index] + 0x400u) return 1;
    return 0;
}

static int mm32f0010_peripheral_clock_enabled(const cortex_emu_t *emu, uint32_t addr) {
    if (emu->core_type >= CORTEX_EMU_CORE_M3) return 1;
    if (addr >= 0x48000000u && addr < 0x48000400u) return (emu->rcc_ahbenr & (1u << 17)) != 0;
    if (addr >= 0x48000400u && addr < 0x48000800u) return (emu->rcc_ahbenr & (1u << 18)) != 0;
    if (addr >= 0x40023000u && addr < 0x40023400u) return (emu->rcc_ahbenr & (1u << 6)) != 0;
    if (addr >= 0x40012400u && addr < 0x40012800u) return (emu->rcc_apb1enr & (1u << 9)) != 0;
    if (addr >= 0x40013800u && addr < 0x40013c00u) return (emu->rcc_apb1enr & (1u << 16)) != 0;
    if (addr >= 0x40004400u && addr < 0x40004800u) return (emu->rcc_apb1enr & (1u << 17)) != 0;
    if (addr >= 0x40013000u && addr < 0x40013400u) return (emu->rcc_apb1enr & (1u << 12)) != 0;
    if (addr >= 0x40005400u && addr < 0x40005800u) return (emu->rcc_apb1enr & (1u << 21)) != 0;
    if (addr >= 0x40002c00u && addr < 0x40003000u) return (emu->rcc_apb1enr & (1u << 11)) != 0;
    if (addr >= 0x40010000u && addr < 0x40010400u) return (emu->rcc_apb1enr & (1u << 30)) != 0;
    if (addr >= 0x40007000u && addr < 0x40007400u) return (emu->rcc_apb1enr & (1u << 28)) != 0;
    int32_t timer = emu_timer_index(emu, addr);
    if (timer == 0) return (emu->rcc_apb1enr & (1u << 2)) != 0;
    if (timer == 1) return (emu->rcc_apb1enr & (1u << 1)) != 0;
    if (timer == 5) return (emu->rcc_apb1enr & (1u << 3)) != 0;
    return 1;
}
