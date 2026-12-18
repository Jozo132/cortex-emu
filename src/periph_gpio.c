#include "cortex_emu_internal.h"
static uint32_t gpio_visible_state(const cortex_emu_t *emu, uint32_t port);

/* GPIO port index: 0=A, 1=B, 2=C, 3=F, 4=D, 5=E */
static int gpio_port_index(uint32_t addr) {
    if (addr >= 0x50000000u && addr < 0x50000C00u) return (int)((addr - 0x50000000u) / 0x400u);
    if (addr >= 0x50001400u && addr < 0x50001800u) return 3;
    /* STM32F1: GPIOA=0x40010800, GPIOB=0x40010C00, GPIOC=0x40011000 */
    if (addr >= 0x40010800u && addr < 0x40010C00u) return 0;
    if (addr >= 0x40010C00u && addr < 0x40011000u) return 1;
    if (addr >= 0x40011000u && addr < 0x40011400u) return 2;
    if (addr >= 0x40011400u && addr < 0x40011c00u) return 4 + (int)((addr - 0x40011400u) / 0x400u);
    /* 0x48000xxx Cortex-M0 layout */
    if (addr >= 0x48000000u && addr < 0x48000400u) return 0;
    if (addr >= 0x48000400u && addr < 0x48000800u) return 1;
    if (addr >= 0x48001400u && addr < 0x48001800u) return 3;
    return -1;
}

static int is_f1_gpio(uint32_t addr) { return addr >= 0x40010800u && addr < 0x40011c00u; }

enum { GPIO_LOCK_KEY = 1u << 16, LOCK_FIRST_KEY = 1, LOCK_WITHOUT_KEY, LOCK_PENDING, LOCK_ACTIVE };

static void gpio_write_lock_sequence(cortex_emu_t *emu, int port, uint32_t value) {
    uint8_t *phase = &emu->gpio_f1_lock_phase[port];
    if (*phase == LOCK_ACTIVE) return;
    uint32_t pins = value & 0xffffu;
    int key = (value & GPIO_LOCK_KEY) != 0;
    if (*phase == LOCK_FIRST_KEY && !key && pins == emu->gpio_lckr[port]) {
        *phase = LOCK_WITHOUT_KEY;
    } else if (*phase == LOCK_WITHOUT_KEY && key && pins == emu->gpio_lckr[port]) {
        *phase = LOCK_PENDING;
    } else {
        *phase = key ? LOCK_FIRST_KEY : 0;
        emu->gpio_lckr[port] = pins;
    }
}

static uint32_t gpio_merge_unlocked_config(const cortex_emu_t *emu, int port, unsigned first_pin, uint32_t prior, uint32_t value) {
    if (emu->device_type != CORTEX_EMU_DEVICE_STM32F103 || emu->gpio_f1_lock_phase[port] != LOCK_ACTIVE) return value;
    uint32_t nibbles = 0;
    uint32_t pins = emu->gpio_lckr[port] >> first_pin;
    for (unsigned pin = 0; pin < 8; ++pin) {
        if (pins & (1u << pin)) nibbles |= 15u << (pin * 4);
    }
    return (value & ~nibbles) | (prior & nibbles);
}

uint32_t emu_gpio_c0_visible_state(const cortex_emu_t *emu, int port) {
    if (port < 0 || port >= GPIO_PORTS) return 0;
    uint32_t state = emu->gpio_idr[port];
    for (uint32_t pin = 0u; pin < 16u; pin++) {
        uint32_t mask = 1u << pin;
        uint32_t mode = (emu->gpio_moder[port] >> (pin * 2u)) & 3u;
        if (mode == 3u) state &= ~mask;
        if (port == 0 && pin == 2u && mode == 2u && ((emu->gpio_afrl[0] >> 8) & 15u) == 5u)
            state = (state & ~mask) | (emu_gpio_output_state(emu, 0) & mask);
        if (mode == 1u && (!(emu->gpio_otyper[port] & mask) || !(emu->gpio_odr[port] & mask)))
            state = (state & ~mask) | (emu->gpio_odr[port] & mask);
    }
    return state & 0xFFFFu;
}

uint32_t emu_gpio_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        int port = gpio_port_index(addr);
        if (port < 0) return 0;
        emu_reg_offset_t reg = addr & 0x3FFu;
        if (reg == 0x00) return emu->gpio_moder[port];
        if (reg == 0x04) return emu->gpio_otyper[port];
        if (reg == 0x08) return emu->gpio_ospeedr[port];
        if (reg == 0x0C) return emu->gpio_pupdr[port];
        if (reg == 0x10) return emu_gpio_c0_visible_state(emu, port);
        if (reg == 0x14) return emu->gpio_odr[port];
        if (reg == 0x20) return emu->gpio_afrl[port];
        if (reg == 0x24) return emu->gpio_afrh[port];
        return 0;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        int port = gpio_port_index(addr);
        if (port < 0) return 0;
        emu_reg_offset_t reg = addr & 0x3FF;
        if (is_f1_gpio(addr)) {
            if (reg == 0x00) return emu->gpio_crl[port];
            if (reg == 0x04) return emu->gpio_crh[port];
            if (reg == 0x08) return gpio_visible_state(emu, (uint32_t)port);
            if (reg == 0x0C) return emu->gpio_odr[port];
            return 0;
        }
        if (emu->core_type < CORTEX_EMU_CORE_M3) {
            if (reg == 0x00) return emu->gpio_crl[port];
            if (reg == 0x04) return emu->gpio_crh[port];
            if (reg == 0x08) {
                if (port == 0) emu_uart_note_pa11_sample(emu);
                return gpio_visible_state(emu, (uint32_t)port);
            }
            if (reg == 0x0C) return emu->gpio_odr[port];
            if (reg == 0x18) return emu->gpio_lckr[port];
            if (reg == 0x20) return emu->gpio_afrl[port];
            if (reg == 0x24) return emu->gpio_afrh[port];
            return 0;
        }
        if (reg == 0x00) return emu->gpio_moder[port];
        if (reg == 0x04) return emu->gpio_otyper[port];
        /* +0x08: OSPEEDR (std F0) or IDR (MM32F0010) — return IDR|ODR for both */
        if (reg == 0x08) return gpio_visible_state(emu, (uint32_t)port);
        /* +0x0C: PUPDR (std F0) or ODR (MM32F0010) */
        if (reg == 0x0C) return emu->gpio_odr[port];
        if (reg == 0x10 || reg == 0x14) return 0; /* MM32F0010 BSRR/BRR are write-only. */
        if (reg == 0x18) return 0;                /* BSRR write-only */
        if (reg == 0x1C) return emu->gpio_lckr[port];
        if (reg == 0x20) return emu->gpio_afrl[port];
        if (reg == 0x24) return emu->gpio_afrh[port];
        return 0;
    }
    int port = gpio_port_index(addr);
    if (port < 0) return 0;
    emu_reg_offset_t reg = addr & 0x3FF;
    if (is_f1_gpio(addr)) {
        if (reg == 0x00) return emu->gpio_crl[port];
        if (reg == 0x04) return emu->gpio_crh[port];
        if (reg == 0x08) {
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
                uint32_t idr = emu->gpio_idr[port], odr = emu->gpio_odr[port], state = 0;
                uint32_t af_out = cortex_emu_get_gpio_output(emu, (uint32_t)port);
                for (uint32_t pin = 0; pin < 16u; ++pin) {
                    uint32_t cfg = ((pin < 8u ? emu->gpio_crl[port] : emu->gpio_crh[port]) >> ((pin & 7u) * 4u)) & 0xfu;
                    uint32_t mode = cfg & 3u, cnf = (cfg >> 2u) & 3u;
                    uint32_t bit = 1u << pin;
                    if (mode == 0u) {
                        if (cnf == 0u) { /* Analog: Schmitt trigger disabled -> reads 0 */
                        } else if (cnf == 1u)
                            state |= idr & bit; /* Floating input */
                        else if (cnf == 2u)
                            state |= (idr | odr) & bit; /* Input PU/PD */
                    } else {
                        if (cnf == 0u)
                            state |= odr & bit; /* Output PP */
                        else if (cnf == 1u)
                            state |= (odr & idr) & bit; /* Output OD: ODR=0 pulls low, ODR=1 releases */
                        else if (cnf == 2u)
                            state |= af_out & bit; /* AF PP */
                        else
                            state |= idr & bit; /* AF OD */
                    }
                }
                return state;
            }
            return emu->gpio_idr[port] | emu->gpio_odr[port];
        }
        if (reg == 0x0C) return emu->gpio_odr[port];
        if (reg == 0x18 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
            uint8_t *phase = &emu->gpio_f1_lock_phase[port];
            if (*phase == LOCK_PENDING)
                *phase = LOCK_ACTIVE;
            else if (*phase != LOCK_ACTIVE)
                *phase = 0;
            return emu->gpio_lckr[port] | (*phase == LOCK_ACTIVE ? GPIO_LOCK_KEY : 0);
        }
        return 0;
    }
    if (reg == 0x00) return emu->gpio_moder[port];
    if (reg == 0x04) return emu->gpio_otyper[port];
    /* +0x08: OSPEEDR (std F0) or IDR (Cortex-M0 0xCC4350D1 profile) — return IDR|ODR for both */
    if (reg == 0x08) return emu->gpio_idr[port] | emu->gpio_odr[port];
    /* +0x0C: PUPDR (std F0) or ODR (legacy Cortex-M0) */
    if (reg == 0x0C) return emu->gpio_odr[port];
    if (reg == 0x10) return emu->gpio_idr[port] | emu->gpio_odr[port];
    if (reg == 0x14) return emu->gpio_odr[port];
    if (reg == 0x18) return 0; /* BSRR write-only */
    if (reg == 0x1C) return emu->gpio_lckr[port];
    if (reg == 0x20) return emu->gpio_afrl[port];
    if (reg == 0x24) return emu->gpio_afrh[port];
    return 0;
}

void emu_gpio_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        int port = gpio_port_index(addr);
        uint32_t clk_bit = (port == 3) ? (1u << 5) : (1u << port);
        if (port < 0 || !(emu->rcc_ahb2enr & clk_bit)) return;
        uint32_t pin_mask = (port == 3) ? 0x0004u : 0xFFFFu;
        uint32_t field_mask = (port == 3) ? 0x00000030u : 0xFFFFFFFFu;
        emu_reg_offset_t reg = addr & 0x3FFu;
        if (reg == 0x00) emu->gpio_moder[port] = val & field_mask;
        if (reg == 0x04) emu->gpio_otyper[port] = val & pin_mask;
        if (reg == 0x08) emu->gpio_ospeedr[port] = val & field_mask;
        if (reg == 0x0C) emu->gpio_pupdr[port] = val & field_mask;
        if (reg == 0x14) emu->gpio_odr[port] = val & pin_mask;
        if (reg == 0x18) emu->gpio_odr[port] = ((emu->gpio_odr[port] & ~(val >> 16)) | (val & 0xFFFFu)) & pin_mask;
        if (reg == 0x20) emu->gpio_afrl[port] = val;
        if (reg == 0x24) emu->gpio_afrh[port] = val;
        if (reg == 0x28) emu->gpio_odr[port] &= ~(val & pin_mask);
        emu_exti_gpio_update(emu, port, emu_gpio_c0_visible_state(emu, port));
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        int port = gpio_port_index(addr);
        if (port < 0) return;
        emu_reg_offset_t reg = addr & 0x3FF;
        if (port == 0 && reg >= 0x08)
            emu_gpio_trace_record(emu, port, reg, val); /* trace GPIOA only (matches reference for commutation debug) */
        if (is_f1_gpio(addr)) {
            if (reg == 0x00) {
                emu->gpio_crl[port] = val;
                return;
            }
            if (reg == 0x04) {
                emu->gpio_crh[port] = val;
                return;
            }
            if (reg == 0x0C) {
                emu->gpio_odr[port] = val & 0xFFFF;
                return;
            }
            if (reg == 0x10) { /* BSRR */
                uint32_t odr = emu->gpio_odr[port];
                odr |= val & 0xFFFF;
                odr &= ~((val >> 16) & 0xFFFF);
                emu->gpio_odr[port] = odr;
                return;
            }
            if (reg == 0x14) {
                emu->gpio_odr[port] &= ~(val & 0xFFFF);
                return;
            } /* BRR */
            return;
        }
        if (emu->core_type < CORTEX_EMU_CORE_M3) {
            if (port == 1 && (reg == 0x0c || reg == 0x10)) val &= 0x00030003u;
            if (reg == 0x00) {
                emu->gpio_crl[port] = val;
                return;
            }
            if (reg == 0x04) {
                emu->gpio_crh[port] = val;
                return;
            }
            if (reg == 0x0C) {
                emu->gpio_odr[port] = val & 0xffffu;
                return;
            }
            if (reg == 0x10) {
                uint32_t odr = emu->gpio_odr[port];
                odr &= ~((val >> 16) & 0xffffu);
                odr |= val & 0xffffu;
                emu->gpio_odr[port] = odr;
                return;
            }
            if (reg == 0x14) {
                emu->gpio_odr[port] &= ~(val & 0xffffu);
                return;
            }
            if (reg == 0x18) {
                emu->gpio_lckr[port] = val;
                return;
            }
            if (reg == 0x20) {
                emu->gpio_afrl[port] = val;
                return;
            }
            if (reg == 0x24) {
                emu->gpio_afrh[port] = val;
                return;
            }
            return;
        }
        if (reg == 0x00) {
            emu->gpio_moder[port] = val;
            return;
        }
        if (reg == 0x04) {
            emu->gpio_otyper[port] = val;
            return;
        }
        if (reg == 0x08) {
            emu->gpio_ospeedr[port] = val;
            return;
        } /* OSPEEDR / MM32F0010 IDR read-only */
        if (reg == 0x0C) {
            /* PUPDR (std F0) / ODR (MM32F0010) */
            emu->gpio_odr[port] = val & 0xFFFF;
            emu->gpio_pupdr[port] = val;
            return;
        }
        if (reg == 0x10) {
            /* MM32F0010 BSRR: low half sets, high half resets. */
            uint32_t odr = emu->gpio_odr[port];
            odr |= val & 0xFFFF;
            odr &= ~((val >> 16) & 0xFFFF);
            emu->gpio_odr[port] = odr;
            return;
        }
        if (reg == 0x14) {
            /* MM32F0010 BRR. */
            emu->gpio_odr[port] &= ~(val & 0xFFFF);
            return;
        }
        if (reg == 0x18) { /* BSRR */
            uint32_t odr = emu->gpio_odr[port];
            odr |= val & 0xFFFF;
            odr &= ~((val >> 16) & 0xFFFF);
            emu->gpio_odr[port] = odr;
            return;
        }
        if (reg == 0x1C) {
            emu->gpio_lckr[port] = val;
            return;
        }
        if (reg == 0x20) {
            emu->gpio_afrl[port] = val;
            return;
        }
        if (reg == 0x24) {
            emu->gpio_afrh[port] = val;
            return;
        }
        if (reg == 0x28) { /* BRR (std STM32F0 separate register) */
            emu->gpio_odr[port] &= ~(val & 0xFFFF);
            return;
        }
        return;
    }
    int port = gpio_port_index(addr);
    if (port < 0) return;
    emu_reg_offset_t reg = addr & 0x3FF;
    if (port == 0 && reg >= 0x08)
        emu_gpio_trace_record(emu, port, reg, val); /* trace GPIOA only (matches reference for commutation debug) */
    if (is_f1_gpio(addr)) {
        if (reg == 0x00) {
            emu->gpio_crl[port] = gpio_merge_unlocked_config(emu, port, 0, emu->gpio_crl[port], val);
            return;
        }
        if (reg == 0x04) {
            emu->gpio_crh[port] = gpio_merge_unlocked_config(emu, port, 8, emu->gpio_crh[port], val);
            return;
        }
        if (reg == 0x18 && emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
            gpio_write_lock_sequence(emu, port, val);
            return;
        }
        if (reg == 0x0C) {
            emu->gpio_odr[port] = val & 0xFFFF;
            return;
        }
        if (reg == 0x10) { /* BSRR */
            uint32_t odr = emu->gpio_odr[port];
            odr |= val & 0xFFFF;
            odr &= ~((val >> 16) & 0xFFFF);
            emu->gpio_odr[port] = odr;
            return;
        }
        if (reg == 0x14) {
            emu->gpio_odr[port] &= ~(val & 0xFFFF);
            return;
        } /* BRR */
        return;
    }
    if (reg == 0x00) {
        emu->gpio_moder[port] = val;
        return;
    }
    if (reg == 0x04) {
        emu->gpio_otyper[port] = val;
        return;
    }
    if (reg == 0x08) {
        emu->gpio_ospeedr[port] = val;
        return;
    } /* OSPEEDR / legacy IDR read-only */
    if (reg == 0x0C) {
        /* PUPDR (std F0) / ODR (legacy Cortex-M0) */
        emu->gpio_odr[port] = val & 0xFFFF;
        emu->gpio_pupdr[port] = val;
        return;
    }
    if (reg == 0x10) {
        /* IDR (std F0, ro) / BRR (legacy Cortex-M0) — treat as bit-reset */
        emu->gpio_odr[port] &= ~(val & 0xFFFF);
        return;
    }
    if (reg == 0x14) {
        /* ODR (std F0) / BSR (legacy Cortex-M0) — treat as bit-set */
        emu->gpio_odr[port] |= val & 0xFFFF;
        return;
    }
    if (reg == 0x18) { /* BSRR */
        uint32_t odr = emu->gpio_odr[port];
        odr |= val & 0xFFFF;
        odr &= ~((val >> 16) & 0xFFFF);
        emu->gpio_odr[port] = odr;
        return;
    }
    if (reg == 0x1C) {
        emu->gpio_lckr[port] = val;
        return;
    }
    if (reg == 0x20) {
        emu->gpio_afrl[port] = val;
        return;
    }
    if (reg == 0x24) {
        emu->gpio_afrh[port] = val;
        return;
    }
    if (reg == 0x28) { /* BRR (std STM32F0 separate register) */
        emu->gpio_odr[port] &= ~(val & 0xFFFF);
        return;
    }
}

uint32_t emu_gpio_output_state(const cortex_emu_t *emu, uint32_t port) {
    if (port >= GPIO_PORTS) return 0;
    uint32_t state = emu->gpio_odr[port];
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        if (port == 0u && ((emu->gpio_moder[0] >> 4) & 3u) == 2u && ((emu->gpio_afrl[0] >> 8) & 15u) == 5u) {
            state &= ~4u;
            if ((emu->tim_ccer_eff[0] & 0x100u) && (emu->tim_bdtr[0] & 0x8000u)) {
                uint32_t level = ((emu_tim1_reference_state(emu) >> 2) ^ (emu->tim_ccer_eff[0] >> 9)) & 1u;
                state |= level << 2;
            } else if (emu->tim_bdtr[0] & 0x400u)
                state |= ((emu->tim_cr2[0] >> 12) & 1u) << 2;
        }
        return state;
    }
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010 || port != 0) return state;

    // MM32F0010 timer output routes observed on the bonded Port A pins.
    static const struct {
        uint8_t pin, af, timer, channel;
        unsigned complement;
    } routes[] = {
        {0, 2, 0, 2, 1},  {0, 4, 1, 2, 0},  {2, 2, 0, 1, 1},  {2, 4, 1, 1, 0},  {6, 1, 0, 0, 0},  {6, 2, 0, 0, 1},  {6, 4, 0, 2, 0},
        {7, 1, 0, 0, 1},  {7, 2, 0, 1, 1},  {7, 4, 0, 3, 0},  {8, 1, 0, 1, 0},  {8, 4, 1, 0, 0},  {9, 1, 0, 1, 1},  {9, 2, 0, 0, 0},
        {10, 1, 0, 2, 0}, {10, 2, 0, 1, 0}, {11, 2, 0, 1, 0}, {11, 4, 1, 0, 0}, {15, 1, 0, 2, 1}, {15, 4, 1, 2, 0},
    };
    for (unsigned i = 0; i < sizeof(routes) / sizeof(routes[0]); ++i) {
        unsigned pin = routes[i].pin;
        uint32_t mode = pin < 8 ? emu->gpio_crl[0] : emu->gpio_crh[0];
        uint32_t af = pin < 8 ? emu->gpio_afrl[0] : emu->gpio_afrh[0];
        unsigned shift = 4u * (pin & 7u);
        if (!((mode >> shift) & 8u) || !((mode >> shift) & 3u) || ((af >> shift) & 15u) != routes[i].af) continue;
        state &= ~(1u << pin);
        state |= emu_mm32_timer_pin_level(emu, routes[i].timer, routes[i].channel, routes[i].complement) << pin;
    }

    /* UART1_TX is PA12 AF1. UART2_TX is PA1 AF2. */
    if (((emu->gpio_crh[0] >> 16) & 0x0fu) == 0x0bu && ((emu->gpio_afrh[0] >> 16) & 0x0fu) == 1u) {
        state = (state & ~(1u << 12)) | ((uint32_t)(emu->uart_tx_level[0] != 0u) << 12);
    }
    if (((emu->gpio_crl[0] >> 4) & 0x0fu) == 0x0bu && ((emu->gpio_afrl[0] >> 4) & 0x0fu) == 2u) {
        state &= ~(1u << 1);
        if (emu->uart_tx_level[1] != 0u) state |= 1u << 1;
    }
    return state;
}

static uint32_t gpio_visible_state(const cortex_emu_t *emu, uint32_t port) {
    uint32_t output = emu_gpio_output_state(emu, port);
    if (emu->core_type >= CORTEX_EMU_CORE_M3) return emu->gpio_idr[port] | output;

    uint32_t state = 0;
    for (uint32_t pin = 0; pin < 16u; pin++) {
        uint32_t mode_reg = pin < 8u ? emu->gpio_crl[port] : emu->gpio_crh[port];
        uint32_t mode = (mode_reg >> ((pin & 7u) * 4u)) & 0x0fu;
        uint32_t mask = 1u << pin;
        if ((mode & 3u) == 0u)
            state |= emu->gpio_idr[port] & mask;
        else
            state |= output & mask;
    }
    return state;
}
