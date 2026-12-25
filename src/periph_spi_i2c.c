#include "cortex_emu_internal.h"
static void emu_i2c_update_interrupt(cortex_emu_t *emu);

/* ── SPI ──────────────────────────────────────────────────────────────── */

static int spi_pins_disconnected(const cortex_emu_t *emu) {
    for (uint32_t port = 0; port < 2; port++) {
        uint32_t first = port ? 3u : 5u;
        for (uint32_t pin = first; pin < first + 3u; pin++) {
            if (((emu->gpio_moder[port] >> (pin * 2u)) & 3u) == 2u && ((emu->gpio_afrl[port] >> (pin * 4u)) & 15u) == 5u) return 0;
        }
    }
    return 1;
}

static void spi2_irq(cortex_emu_t *emu) {
    uint32_t mask = emu->spi2_cr2;
    if (((mask & 0x80u) && (emu->spi2_sr & 2u)) || ((mask & 0x40u) && (emu->spi2_sr & 1u)) ||
        ((mask & 0x20u) && (emu->spi2_sr & 0x40u)))
        emu_set_pending_exception(emu, 16u + 36u);
}

static unsigned spi2_width(const cortex_emu_t *emu) { return emu->spi2_cr1 & 0x800u ? 16u : 8u; }

static unsigned spi2_position(const cortex_emu_t *emu) {
    return emu->spi2_cr1 & 0x80u ? emu->spi2_bits : spi2_width(emu) - 1u - emu->spi2_bits;
}

static void spi2_start(cortex_emu_t *emu) {
    uint32_t divider = (emu->rcc_cfgr >> 8) & 7u;
    divider = divider < 4u ? 1u : 1u << (divider - 3u);
    emu->spi2_half_cycles = divider << ((emu->spi2_cr1 >> 3) & 7u);
    emu->spi2_countdown = emu->spi2_half_cycles;
    emu->spi2_tx_shift = emu->spi2_dr;
    emu->spi2_rx_shift = 0;
    emu->spi2_bits = 0;
    emu->spi2_sck = (emu->spi2_cr1 >> 1) & 1u;
    if (!(emu->spi2_cr1 & 1u)) emu->spi2_mosi = (emu->spi2_tx_shift >> spi2_position(emu)) & 1u;
    emu->spi2_tx_pending = 0;
    emu->spi2_sr |= 0x82u;
    spi2_irq(emu);
}

static uint32_t spi2_read(cortex_emu_t *emu, uint32_t addr) {
    if (!(emu->rcc_apb1enr & (1u << 14)) || (emu->rcc_apb1rstr & (1u << 14))) return 0;
    switch (addr - 0x40003800u) {
        case 0x00: return emu->spi2_cr1;
        case 0x04: return emu->spi2_cr2;
        case 0x08: {
            uint32_t status = emu->spi2_sr;
            if (emu->spi2_overrun_read) emu->spi2_sr &= ~(1u << 6);
            emu->spi2_overrun_read = 0;
            return status;
        }
        case 0x0c:
            emu->spi2_sr &= ~1u;
            emu->spi2_overrun_read = (emu->spi2_sr & (1u << 6)) != 0;
            return emu->spi2_rx_data;
        default: return 0;
    }
}

static void spi2_write(cortex_emu_t *emu, uint32_t addr, uint32_t value) {
    if (!(emu->rcc_apb1enr & (1u << 14)) || (emu->rcc_apb1rstr & (1u << 14))) return;
    switch (addr - 0x40003800u) {
        case 0x00:
            if (!emu->spi2_countdown) {
                emu->spi2_cr1 = value;
                emu->spi2_sck = (value >> 1) & 1u;
            }
            return;
        case 0x04: emu->spi2_cr2 = value; spi2_irq(emu); return;
        case 0x0c:
            if ((emu->spi2_cr1 & 0x344u) != 0x344u || (emu->spi2_cr1 & 0xf400u) || (emu->spi2_cr2 & ~0xe3u) || !(emu->spi2_sr & 2u)) {
                emu->unhandled_peripheral = addr;
                emu->halted = 1;
                return;
            }
            emu->spi2_dr = value & (spi2_width(emu) == 16u ? 0xffffu : 0xffu);
            emu->spi2_sr &= ~2u;
            emu->spi2_tx_pending = 1;
            if (!emu->spi2_countdown) spi2_start(emu);
            return;
        default: return;
    }
}

uint32_t emu_spi_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40003800u && addr < 0x40003c00u) return spi2_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40013000u;
        if (reg == 0x00) return emu->spi_cr1;
        if (reg == 0x04) return emu->spi_cr2;
        if (reg == 0x08) return emu->spi_sr;
        if (reg == 0x0C) {
            emu->spi_sr &= ~1u; /* clear RXNE */
            return emu->spi_rx_data;
        }
        if (reg == 0x10) return emu->spi_crcpr;
        if (reg == 0x14) return emu->spi_rxcrcr;
        if (reg == 0x18) return emu->spi_txcrcr;
        if (reg == 0x1C) return emu->spi_i2scfgr;
        if (reg == 0x20) return emu->spi_i2spr;
        return 0;
    }
    emu_reg_offset_t reg = addr - 0x40013000u;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) {
        if (reg != 0x00 && reg != 0x04 && reg != 0x08 && reg != 0x0C) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return 0;
        }
        if (!(emu->rcc_apb2enr & 0x1000u)) return 0;
        if (reg == 0x00) return emu->spi_cr1;
        if (reg == 0x04) return emu->spi_cr2;
        if (reg == 0x0C) {
            emu->spi_sr &= ~1u;
            return emu->spi_rx_data;
        }
        return emu->spi_sr;
    }
    if (reg == 0x00) return emu->spi_cr1;
    if (reg == 0x04) return emu->spi_cr2;
    if (reg == 0x08) return emu->spi_sr;
    if (reg == 0x0C) {
        emu->spi_sr &= ~1u; /* clear RXNE */
        return emu->spi_rx_data;
    }
    if (reg == 0x10) return emu->spi_crcpr;
    if (reg == 0x14) return emu->spi_rxcrcr;
    if (reg == 0x18) return emu->spi_txcrcr;
    if (reg == 0x1C) return emu->spi_i2scfgr;
    if (reg == 0x20) return emu->spi_i2spr;
    return 0;
}

void emu_spi_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr >= 0x40003800u && addr < 0x40003c00u) {
        spi2_write(emu, addr, val);
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40013000u;
        if (reg == 0x00) {
            emu->spi_cr1 = val;
            return;
        }
        if (reg == 0x04) {
            emu->spi_cr2 = val;
            return;
        }
        if (reg == 0x08) {
            emu->spi_sr = val;
            return;
        }
        if (reg == 0x0C) {
            emu->spi_dr = val;
            emu->spi_sr |= 0x0002u; /* TXE */
            emu->spi_sr |= 0x0001u; /* RXNE — loopback in emulation */
            emu->spi_rx_data = val;
            if ((emu->spi_cr2 & (1u << 7)) || (emu->spi_cr2 & (1u << 6))) emu->nvic_pending |= (1u << 25); /* SPI1 = IRQ25 */
            return;
        }
        if (reg == 0x10) {
            emu->spi_crcpr = val;
            return;
        }
        if (reg == 0x1C) {
            emu->spi_i2scfgr = val;
            return;
        }
        if (reg == 0x20) {
            emu->spi_i2spr = val;
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0x40013000u;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) {
        if (reg != 0x00 && reg != 0x04 && reg != 0x0C) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return;
        }
        if (!(emu->rcc_apb2enr & 0x1000u)) return;
        if (reg == 0x00 && !(val & ~0x3ffu) && !emu->spi_tx_remaining && (!(val & 0x40u) || (val & 0x304u) == 0x304u))
            emu->spi_cr1 = val;
        else if (reg == 0x04 && val == 0 && !emu->spi_tx_remaining)
            emu->spi_cr2 = val;
        else if (reg == 0x0C && !(val & ~0xffu) && (emu->spi_cr1 & 0x344u) == 0x344u && !emu->spi_tx_remaining && !(emu->spi_sr & 1u) &&
                 spi_pins_disconnected(emu)) {
            uint32_t prescaler = (emu->rcc_cfgr >> 13) & 7u;
            uint32_t divider = prescaler < 4u ? 1u : 1u << (prescaler - 3u);
            emu->spi_dr = val;
            emu->spi_tx_remaining = 8u * (2u << ((emu->spi_cr1 >> 3) & 7u)) * divider;
            emu->spi_sr = (emu->spi_sr & ~2u) | 0x80u;
        } else {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
        }
        return;
    }
    if (reg == 0x00) {
        emu->spi_cr1 = val;
        return;
    }
    if (reg == 0x04) {
        emu->spi_cr2 = val;
        return;
    }
    if (reg == 0x08) {
        emu->spi_sr = val;
        return;
    }
    if (reg == 0x0C) {
        emu->spi_dr = val;
        emu->spi_sr |= 0x0002u; /* TXE */
        emu->spi_sr |= 0x0001u; /* RXNE — loopback in emulation */
        emu->spi_rx_data = val;
        if ((emu->spi_cr2 & (1u << 7)) || (emu->spi_cr2 & (1u << 6))) emu->nvic_pending |= (1u << 25); /* SPI1 = IRQ25 */
        return;
    }
    if (reg == 0x10) {
        emu->spi_crcpr = val;
        return;
    }
    if (reg == 0x1C) {
        emu->spi_i2scfgr = val;
        return;
    }
    if (reg == 0x20) {
        emu->spi_i2spr = val;
        return;
    }
}

void emu_spi_pins_changed(cortex_emu_t *emu, uint32_t port, uint32_t old, uint32_t pins) {
    static const struct {
        uint32_t port, nss, sck, mosi, clock_mask, irq;
    } pin_routes[] = {
        [CORTEX_EMU_DEVICE_STM32F103] = {0, 1u << 4, 1u << 5, 1u << 7, 1u << 12, 35},
    };
    if (emu->device_type >= sizeof pin_routes / sizeof pin_routes[0]) return;
    uint32_t device = emu->device_type;
    if (!pin_routes[device].clock_mask || port != pin_routes[device].port) return;
    uint32_t nss = pin_routes[device].nss, sck = pin_routes[device].sck, mosi = pin_routes[device].mosi;
    const uint32_t control = emu->spi_cr1;
    if (!(emu->rcc_apb2enr & pin_routes[device].clock_mask) || (control & 0x244u) != 0x40u || ((old | pins) & nss)) {
        emu->spi_slave_rx_bits = 0;
        emu->spi_slave_rx_shift = 0;
        return;
    }
    unsigned leading = ((pins & sck) != 0u) != ((control & 2u) != 0u);
    if (!((old ^ pins) & sck) || leading == (control & 1u)) return;
    unsigned bit = (pins & mosi) != 0u;
    unsigned position = emu->spi_slave_rx_bits++;
    if (control & (1u << 7))
        emu->spi_slave_rx_shift |= bit << position;
    else
        emu->spi_slave_rx_shift = (emu->spi_slave_rx_shift << 1) | bit;
    if (emu->spi_slave_rx_bits != ((control & (1u << 11)) ? 16u : 8u)) return;
    if (emu->spi_sr & 1u)
        emu->spi_sr |= 1u << 6;
    else {
        emu->spi_rx_data = emu->spi_slave_rx_shift;
        emu->spi_sr |= 1u;
    }
    if (emu->spi_cr2 & (1u << 6)) emu_set_pending_exception(emu, 16u + pin_routes[device].irq);
    emu->spi_slave_rx_bits = 0;
    emu->spi_slave_rx_shift = 0;
}

void emu_spi2_reset(cortex_emu_t *emu) {
    emu->spi2_cr1 = emu->spi2_cr2 = emu->spi2_dr = emu->spi2_rx_data = 0;
    emu->spi2_half_cycles = emu->spi2_countdown = emu->spi2_tx_shift = emu->spi2_rx_shift = 0;
    emu->spi2_bits = emu->spi2_sck = emu->spi2_mosi = emu->spi2_tx_pending = 0;
    emu->spi2_overrun_read = 0;
    emu->spi2_sr = 2u;
}

void emu_spi_reset(cortex_emu_t *emu) {
    emu_spi2_reset(emu);
    emu->spi_slave_rx_bits = 0;
    emu->spi_slave_rx_shift = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->spi_cr1 = 0;
        emu->spi_cr2 = 0;
        emu->spi_sr = 1u;
        emu->spi_dr = 0;
        emu->spi_crcpr = 0;
        emu->spi_rxcrcr = 0;
        emu->spi_txcrcr = 0;
        emu->spi_i2scfgr = 0;
        emu->spi_i2spr = 0x0002u;
        emu->spi_rx_data = 0;
        return;
    }
    emu->spi_cr1 = 0;
    emu->spi_cr2 = emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? 0x0700u : 0u;
    emu->spi_sr = 0x0002u; /* TXE=1 */
    emu->spi_dr = 0;
    emu->spi_crcpr = 0x0007u;
    emu->spi_rxcrcr = 0;
    emu->spi_txcrcr = 0;
    emu->spi_i2scfgr = 0;
    emu->spi_i2spr = 0x0002u;
    emu->spi_rx_data = 0;
    emu->spi_tx_remaining = 0;
}

void emu_spi_tick(cortex_emu_t *emu, uint32_t cycles) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (!(emu->rcc_apb1enr & (1u << 14))) return;
        while (emu->spi2_countdown && cycles >= emu->spi2_countdown) {
            cycles -= emu->spi2_countdown;
            emu->spi2_countdown = emu->spi2_half_cycles;
            emu->spi2_sck ^= 1u;
            unsigned leading = emu->spi2_sck ^ ((emu->spi2_cr1 >> 1) & 1u);
            unsigned phase = emu->spi2_cr1 & 1u;
            if (leading != phase) {
                emu->spi2_rx_shift |= ((emu->gpio_idr[1] >> 14) & 1u) << spi2_position(emu);
                /* RXNE follows the last sample. BSY lasts through the trailing edge. */
                if (emu->spi2_bits + 1u == spi2_width(emu)) {
                    if (emu->spi2_sr & 1u)
                        emu->spi2_sr |= 1u << 6;
                    else {
                        emu->spi2_rx_data = emu->spi2_rx_shift;
                        emu->spi2_sr |= 1u;
                    }
                    spi2_irq(emu);
                }
            } else if (leading) {
                emu->spi2_mosi = (emu->spi2_tx_shift >> spi2_position(emu)) & 1u;
            }
            if (leading) continue;
            if (++emu->spi2_bits == spi2_width(emu)) {
                emu->spi2_countdown = 0;
                emu->spi2_sr &= ~0x80u;
                spi2_irq(emu);
                if (emu->spi2_tx_pending) spi2_start(emu);
            } else if (!phase) {
                emu->spi2_mosi = (emu->spi2_tx_shift >> spi2_position(emu)) & 1u;
            }
        }
        if (emu->spi2_countdown) emu->spi2_countdown -= cycles;
        return;
    }
    if (emu->device_type != CORTEX_EMU_DEVICE_STM32F401 || !(emu->rcc_apb2enr & 0x1000u) || !emu->spi_tx_remaining) return;
    if (!spi_pins_disconnected(emu)) {
        emu->unhandled_peripheral = 0x4001300cu;
        emu->halted = 1;
        return;
    }
    if (cycles < emu->spi_tx_remaining) {
        emu->spi_tx_remaining -= cycles;
        return;
    }
    emu->spi_tx_remaining = 0;
    emu->spi_rx_data = 0;
    emu->spi_sr = (emu->spi_sr & ~0x80u) | 3u;
}

/* ── I2C ──────────────────────────────────────────────────────────────── */

uint32_t emu_i2c_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40005400u;
        if (reg == 0x00) return emu->i2c_cr1;
        if (reg == 0x04) return emu->i2c_cr2;
        if (reg == 0x08) return emu->i2c_oar1;
        if (reg == 0x0c) return 1u;
        if (reg == 0x10) {
            emu->i2c_rxflr = 0u;
            emu->i2c_rawisr &= ~(1u << 2); /* RX_FULL */
            emu_i2c_update_interrupt(emu);
            return emu->i2c_dr;
        }
        if (reg == 0x14) return emu->i2c_sshr;
        if (reg == 0x18) return emu->i2c_sslr;
        if (reg == 0x1C) return emu->i2c_fshr;
        if (reg == 0x20) return emu->i2c_fslr;
        if (reg == 0x2C) return emu->i2c_isr;
        if (reg == 0x30) return emu->i2c_imr;
        if (reg == 0x34) return emu->i2c_rawisr;
        if (reg == 0x38) return emu->i2c_rxtlr;
        if (reg == 0x3C) return emu->i2c_txtlr;
        if (reg == 0x40) {
            emu->i2c_rawisr = 0u;
            emu_i2c_update_interrupt(emu);
            return 0u;
        }
        if (reg == 0x4C) {
            emu->i2c_rawisr &= ~(1u << 3); /* TX_OVER */
            emu_i2c_update_interrupt(emu);
            return 0u;
        }
        if (reg == 0x50) {
            emu->i2c_rawisr &= ~(1u << 5); /* RD_REQ */
            emu_i2c_update_interrupt(emu);
            return 0u;
        }
        if (reg == 0x54) {
            emu->i2c_rawisr &= ~(1u << 6); /* TX_ABRT */
            emu_i2c_update_interrupt(emu);
            return 0u;
        }
        if (reg == 0x60) {
            emu->i2c_rawisr &= ~(1u << 9); /* STOP_DET */
            emu_i2c_update_interrupt(emu);
            return 0u;
        }
        if (reg == 0x6C) return emu->i2c_enr;
        if (reg == 0x74) return emu->i2c_txflr;
        if (reg == 0x78) return emu->i2c_rxflr;
        if (reg == 0x7C) return emu->i2c_hold;
        if (reg == 0x94) return emu->i2c_setup;
        if (reg == 0x98) return emu->i2c_gcr;
        if (reg == 0xB0) return emu->i2c_slvmask;
        if (reg == 0xB4) return emu->i2c_slvrcvaddr;
        return 0;
    }
    emu_reg_offset_t reg = addr - 0x40005400u;
    if (reg == 0x00) return emu->i2c_cr1;
    if (reg == 0x04) return emu->i2c_cr2;
    if (reg == 0x08) return emu->i2c_oar1;
    if (reg == 0x0C) return emu->i2c_oar2;
    if (reg == 0x10) return emu->i2c_timingr;
    if (reg == 0x14) return emu->i2c_timeoutr;
    if (reg == 0x18) return emu->i2c_isr;
    if (reg == 0x1C) return emu->i2c_icr;
    if (reg == 0x20) return emu->i2c_pecr;
    if (reg == 0x24) {
        emu->i2c_isr &= ~(1u << 2); /* clear RXNE */
        return emu->i2c_rxdr;
    }
    if (reg == 0x28) return emu->i2c_txdr;
    return 0;
}

void emu_i2c_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40005400u;
        if (reg == 0x00) {
            emu->i2c_cr1 = val;
            return;
        }
        if (reg == 0x04) {
            emu->i2c_cr2 = val;
            return;
        }
        if (reg == 0x08) {
            emu->i2c_oar1 = val;
            return;
        }
        if (reg == 0x10) {
            emu->i2c_dr = val & 0xffu;
            return;
        }
        if (reg == 0x14) {
            emu->i2c_sshr = val < 6u ? 6u : val;
            return;
        }
        if (reg == 0x18) {
            emu->i2c_sslr = val < 8u ? 8u : val;
            return;
        }
        if (reg == 0x1C) {
            emu->i2c_fshr = val;
            return;
        }
        if (reg == 0x20) {
            emu->i2c_fslr = val;
            return;
        }
        if (reg == 0x30) {
            emu->i2c_imr = val;
            emu_i2c_update_interrupt(emu);
            return;
        }
        if (reg == 0x38) {
            emu->i2c_rxtlr = val;
            return;
        }
        if (reg == 0x3C) {
            emu->i2c_txtlr = val;
            return;
        }
        if (reg == 0x6C) {
            emu->i2c_enr = val & 1u;
            return;
        }
        if (reg == 0x7C) {
            emu->i2c_hold = val;
            return;
        }
        if (reg == 0x94) {
            emu->i2c_setup = val;
            return;
        }
        if (reg == 0x98) {
            emu->i2c_gcr = val;
            return;
        }
        if (reg == 0xB0) {
            emu->i2c_slvmask = val;
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0x40005400u;
    if (reg == 0x00) {
        emu->i2c_cr1 = val;
        if (!(val & 1)) emu->i2c_isr = 0x00000001u; /* PE cleared → reset, TXE=1 */
        return;
    }
    if (reg == 0x04) {
        emu->i2c_cr2 = val;
        if (val & (1u << 13)) {         /* START */
            emu->i2c_isr |= (1u << 15); /* BUSY */
            emu->i2c_isr &= ~(1u << 5); /* clear STOPF */
            emu->i2c_isr |= (1u << 1);  /* TXIS */
        }
        if (val & (1u << 14)) {                                            /* STOP */
            emu->i2c_isr &= ~(1u << 15);                                   /* clear BUSY */
            emu->i2c_isr |= (1u << 5);                                     /* STOPF */
            if (emu->i2c_cr1 & (1u << 5)) emu->nvic_pending |= (1u << 23); /* I2C1 = IRQ23 */
        }
        return;
    }
    if (reg == 0x08) {
        emu->i2c_oar1 = val;
        return;
    }
    if (reg == 0x0C) {
        emu->i2c_oar2 = val;
        return;
    }
    if (reg == 0x10) {
        emu->i2c_timingr = val;
        return;
    }
    if (reg == 0x14) {
        emu->i2c_timeoutr = val;
        return;
    }
    if (reg == 0x1C) {
        emu->i2c_isr &= ~val;
        return;
    } /* ICR: write-1-to-clear */
    if (reg == 0x28) {
        emu->i2c_txdr = val & 0xFF;
        emu->i2c_isr |= (1u << 0); /* TXE */
        emu->i2c_isr |= (1u << 1); /* TXIS */
        if (emu->i2c_cr1 & (1u << 1)) emu->nvic_pending |= (1u << 23);
        return;
    }
}

void emu_i2c_reset(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->i2c_cr1 = 0x7fu;
        emu->i2c_cr2 = 0x55u;
        emu->i2c_oar1 = 0x55u;
        emu->i2c_dr = 0u;
        emu->i2c_sshr = 0x190u;
        emu->i2c_sslr = 0x1d6u;
        emu->i2c_fshr = 0x3cu;
        emu->i2c_fslr = 0x82u;
        emu->i2c_isr = 0u;
        emu->i2c_imr = 0x8ffu;
        emu->i2c_rawisr = 0u;
        emu->i2c_rxtlr = 0u;
        emu->i2c_txtlr = 0u;
        emu->i2c_enr = 0u;
        emu->i2c_txflr = 0u;
        emu->i2c_rxflr = 0u;
        emu->i2c_hold = 1u;
        emu->i2c_setup = 0x64u;
        emu->i2c_gcr = 1u;
        emu->i2c_slvmask = 0x3ffu;
        emu->i2c_slvrcvaddr = 0u;
        return;
    }
    emu->i2c_cr1 = 0;
    emu->i2c_cr2 = 0;
    emu->i2c_oar1 = 0;
    emu->i2c_oar2 = 0;
    emu->i2c_timingr = 0;
    emu->i2c_timeoutr = 0;
    emu->i2c_isr = 0x00000001u; /* TXE=1 */
    emu->i2c_icr = 0;
    emu->i2c_pecr = 0;
    emu->i2c_rxdr = 0;
    emu->i2c_txdr = 0;
}

static void emu_i2c_update_interrupt(cortex_emu_t *emu) {
    emu->i2c_isr = emu->i2c_rawisr & emu->i2c_imr;
    if (emu->i2c_isr != 0u) emu->nvic_pending |= (1u << 23); /* I2C1 = IRQ23 */
}
