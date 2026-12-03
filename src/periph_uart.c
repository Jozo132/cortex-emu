#include "cortex_emu_internal.h"
static uint32_t uart_base(int32_t idx);
static int uart_clock_enabled(const cortex_emu_t *emu, int32_t u);
static int uart_transmitter_enabled(const cortex_emu_t *emu, int32_t u);
static void uart_update_status(cortex_emu_t *emu, int32_t u);
static void uart_start_shift(cortex_emu_t *emu, int32_t u);
static void uart_complete_byte(cortex_emu_t *emu, int32_t u);
static void uart_rx_set_level(cortex_emu_t *emu, uint8_t level);
static void uart_rx_start_next(cortex_emu_t *emu);

typedef struct {
    uint32_t base;
    uint32_t clock_mask;
    uint32_t gpio_port;
    uint32_t gpio_pin;
    uint32_t gpio_af;
    int timed_sr_dr;
} uart_profile_t;

static const uart_profile_t generic_uarts[UART_COUNT] = {{0x40013800u, 0x00, 0x00, 0x00, 0x00, 0x00},
                                                         {0x40004400u, 0x00, 0x00, 0x00, 0x00, 0x00}};
static const uart_profile_t stm32c0_uarts[UART_COUNT] = {{0x40013800u, 0x4000u, 0x01u, 0x06u, 0x00u, 0x00u},
                                                         {0x00, 0x00, 0x00, 0x00, 0x00, 0x00}};
static const uart_profile_t stm32f401_uarts[UART_COUNT] = {{0x00, 0x00, 0x00, 0x00, 0x00, 0x00},
                                                           {0x40004400u, 0x20000u, 0x00, 0x02, 0x07, 0x01}};

static const uart_profile_t *uart_profiles(const cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) return stm32c0_uarts;
    return emu->device_type == CORTEX_EMU_DEVICE_STM32F401 ? stm32f401_uarts : generic_uarts;
}

static void uart_c0_update(cortex_emu_t *emu, uint32_t uart) {
    static const uint8_t thresholds[6] = {1, 2, 4, 6, 7, 8};
    uint32_t control = emu->uart_cr1[uart];
    uint32_t fifo = control & 0x20000000u;
    uint32_t receive = emu->uart_rx_fifo_count[uart];
    uint32_t transmit = emu->uart_tx_pending[uart];
    uint32_t status = emu->uart_isr[uart] & ~0x0D8000A0u;
    if (receive) status |= 0x20u;
    if (transmit < (fifo ? 8u : 1u)) status |= 0x80u;
    if (fifo) {
        uint32_t receive_threshold = (emu->uart_cr3[uart] >> 25) & 7u;
        uint32_t transmit_threshold = (emu->uart_cr3[uart] >> 29) & 7u;
        if (!transmit) status |= 0x800000u;
        if (receive == 8u) status |= 0x1000000u;
        if (receive_threshold < 6u && receive >= thresholds[receive_threshold]) status |= 0x4000000u;
        if (transmit_threshold < 6u && transmit <= (transmit_threshold == 5u ? 0u : thresholds[transmit_threshold])) status |= 0x8000000u;
    }
    emu->uart_isr[uart] = status;
    if (!(control & 1u)) return;
    uint32_t configuration = emu->uart_cr3[uart];
    if ((status & control & 0xF0u) || ((status & 0x4000000u) && (configuration & 0x10000000u)) ||
        ((status & 0x8000000u) && (configuration & 0x800000u)) || ((status & 0x800000u) && (control & 0x40000000u)) ||
        ((status & 0x1000000u) && (control & 0x80000000u)) || ((status & 0x0Fu) && (configuration & 1u)))
        emu_set_pending_exception(emu, 16u + 27u);
}

void emu_uart_c0_receive(cortex_emu_t *emu, uint32_t uart, uint32_t data) {
    if (uart != 0u || !(emu->rcc_apb2enr & 0x4000u) || (emu->uart_cr1[uart] & 5u) != 5u) return;
    uint32_t count = emu->uart_rx_fifo_count[uart];
    uint32_t capacity = (emu->uart_cr1[uart] & 0x20000000u) ? 8u : 1u;
    if (count == capacity) {
        if (!(emu->uart_cr3[uart] & 0x1000u)) emu->uart_isr[uart] |= 8u;
    } else {
        emu->uart_rx_fifo[uart][(emu->uart_rx_fifo_head[uart] + count) % 8u] = data & 0x1FFu;
        emu->uart_rx_fifo_count[uart]++;
    }
    uart_c0_update(emu, uart);
}

static int uart_c0_rx_pin_active(const cortex_emu_t *emu) {
    return (emu->rcc_ahb2enr & 2u) && (emu->rcc_apb2enr & 0x4000u) && (emu->uart_cr1[0] & 5u) == 5u &&
           ((emu->gpio_moder[1] >> 14) & 3u) == 2u && !(emu->gpio_afrl[1] & 0xF0000000u);
}

static void uart_c0_rx_tick(cortex_emu_t *emu, uint32_t cycles) {
    if (!emu->uart_rx_wave_active || !emu->clock_hclk_hz) return;
    if (!uart_c0_rx_pin_active(emu)) emu->uart_rx_frame_valid = 0;
    emu->uart_rx_wave_phase += (uint64_t)cycles * emu->uart_rx_wave_current_baud;
    while (emu->uart_rx_wave_active && emu->uart_rx_wave_phase >= emu->clock_hclk_hz) {
        emu->uart_rx_wave_phase -= emu->clock_hclk_hz;
        emu->uart_rx_wave_bit++;
        if (emu->uart_rx_wave_bit <= 8u)
            uart_rx_set_level(emu, (emu->uart_rx_wave_current_data >> (emu->uart_rx_wave_bit - 1u)) & 1u);
        else if (emu->uart_rx_wave_bit == 9u)
            uart_rx_set_level(emu, emu->uart_rx_wave_current_stop);
        else {
            if (emu->uart_rx_frame_valid) {
                uint64_t expected = (uint64_t)emu->uart_brr[0] * emu->uart_rx_wave_current_baud;
                uint64_t error = expected > emu->clock_pclk_hz ? expected - emu->clock_pclk_hz : emu->clock_pclk_hz - expected;
                if (!emu->uart_rx_wave_current_stop || !emu->uart_brr[0] || error * 100u > (uint64_t)emu->clock_pclk_hz * 3u)
                    emu->uart_isr[0] |= 2u;
                emu_uart_c0_receive(emu, 0, emu->uart_rx_wave_current_data);
            }
            uint64_t remainder = emu->uart_rx_wave_phase;
            uart_rx_start_next(emu);
            emu->uart_rx_wave_phase = remainder;
        }
    }
}

int32_t emu_uart_index(const cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (addr >= 0x40013800u && addr < 0x40013C00u) return 0; /* UART1 */
        if (addr >= 0x40004400u && addr < 0x40004800u) return 1; /* UART2 */
        return -1;
    }
    const uart_profile_t *profiles = uart_profiles(emu);
    for (int32_t uart = 0; uart < UART_COUNT; uart++) {
        uint32_t base = profiles[uart].base;
        if (base && addr >= base && addr < base + 0x400u) return uart;
    }
    return -1;
}

uint32_t emu_uart_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        int32_t u = emu_uart_index(emu, addr);
        if (u < 0) return 0;
        emu_reg_offset_t reg = addr - uart_base(u);
        if (reg == 0x00) return emu->uart_tdr[u];
        if (reg == 0x04) {
            uint32_t val = emu->uart_rdr[u];
            emu->uart_isr[u] &= ~(1u << 1);
            return val;
        }
        if (reg == 0x08) {
            uint32_t status = emu->uart_isr[u];

            return status;
        }
        if (reg == 0x0C) return emu->uart_cr1[u];
        if (reg == 0x10) return emu->uart_cr2[u];
        if (reg == 0x14) return emu->uart_icr[u];
        if (reg == 0x18) return emu->uart_cr3[u];
        if (reg == 0x1C) return emu->uart_gtpr[u];
        if (reg == 0x20) return emu->uart_brr[u];
        if (reg == 0x24) return emu->uart_rtor[u];
        return 0;
    }
    int32_t u = emu_uart_index(emu, addr);
    if (u < 0) return 0;
    const uart_profile_t *profile = &uart_profiles(emu)[u];
    emu_reg_offset_t reg = addr - profile->base;
    if (profile->timed_sr_dr) {
        if ((reg & 0x03u) || reg > 0x18u) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return 0;
        }
        if (!(emu->rcc_apb1enr & profile->clock_mask)) return 0;
        switch (reg) {
            case 0x00: return emu->uart_isr[u];
            case 0x04: return emu->uart_rdr[u];
            case 0x08: return emu->uart_brr[u];
            case 0x0c: return emu->uart_cr1[u];
            case 0x10: return emu->uart_cr2[u];
            case 0x14: return emu->uart_cr3[u];
            case 0x18: return emu->uart_gtpr[u];
        }
    }
    if (reg == 0x00) return emu->uart_cr1[u];
    if (reg == 0x04) return emu->uart_cr2[u];
    if (reg == 0x08) return emu->uart_cr3[u];
    if (reg == 0x0C) return emu->uart_brr[u];
    if (reg == 0x10) return emu->uart_gtpr[u];
    if (reg == 0x14) return emu->uart_rtor[u];
    if (reg == 0x18) return emu->uart_rqr[u];
    if (reg == 0x1C) return emu->uart_isr[u];
    if (reg == 0x20) return emu->uart_icr[u];
    if (reg == 0x24) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
            if (emu->uart_rx_fifo_count[u]) {
                uint32_t head = emu->uart_rx_fifo_head[u];
                emu->uart_rdr[u] = emu->uart_rx_fifo[u][head];
                emu->uart_rx_fifo_head[u] = (head + 1u) % 8u;
                emu->uart_rx_fifo_count[u]--;
            }
            uart_c0_update(emu, u);
            return emu->uart_rdr[u];
        }
        uint32_t val = emu->uart_rdr[u];
        emu->uart_isr[u] &= ~(1u << 5); /* clear RXNE */
        return val;
    }
    if (reg == 0x28) return emu->uart_tdr[u];
    return 0;
}

void emu_uart_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        int32_t u = emu_uart_index(emu, addr);
        if (u < 0) return;
        emu_reg_offset_t reg = addr - uart_base(u);
        if (reg == 0x0C) {
            emu->uart_cr1[u] = val;
            return;
        }
        if (reg == 0x10) {
            emu->uart_cr2[u] = val;
            return;
        }
        if (reg == 0x14) {
            emu->uart_isr[u] &= ~val; /* ICR: write-1-to-clear */
            return;
        }
        if (reg == 0x18) {
            emu->uart_cr3[u] = val;
            return;
        }
        if (reg == 0x1C) {
            emu->uart_gtpr[u] = val;
            return;
        }
        if (reg == 0x20) {
            emu->uart_brr[u] = val;
            return;
        }
        if (reg == 0x24) {
            emu->uart_rtor[u] = val;
            return;
        }
        if (reg == 0x00) {
            emu->uart_tdr[u] = val & 0x1FFu;
            if (emu->uart_tx_holding_full[u] != 0u) return;
            emu->uart_tx_holding[u] = (uint16_t)(val & 0x1ffu);
            emu->uart_tx_holding_full[u] = 1u;
            uart_start_shift(emu, u);
            uart_update_status(emu, u);
            uint32_t ier = emu->uart_cr2[u];
            if (ier & ((1u << 0) | (1u << 2))) {
                uint32_t irq = (u == 0) ? 27u : 28u;
                emu->nvic_pending |= (1u << irq);
            }
            return;
        }
        return;
    }
    int32_t u = emu_uart_index(emu, addr);
    if (u < 0) return;
    const uart_profile_t *profile = &uart_profiles(emu)[u];
    emu_reg_offset_t reg = addr - profile->base;
    if (profile->timed_sr_dr) {
        if ((reg & 0x03u) || reg > 0x18u) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return;
        }
        if (!(emu->rcc_apb1enr & profile->clock_mask)) return;
        if (reg == 0x04u && (emu->uart_cr1[u] & 0x2008u) == 0x2008u && emu->uart_brr[u] && !emu->uart_tx_pending[u]) {
            emu->uart_tdr[u] = val & 0xffu;
            emu->uart_tx_pending[u] = 1;
            emu->uart_isr[u] &= ~0xc0u;
        } else if (reg == 0x08u && !(val & ~0xffffu) && !emu->uart_tx_remaining[u] && !emu->uart_tx_pending[u])
            emu->uart_brr[u] = val;
        else if (reg == 0x0cu && !(val & ~0x2008u) && !emu->uart_tx_remaining[u] && !emu->uart_tx_pending[u])
            emu->uart_cr1[u] = val;
        else if ((reg == 0x10u || reg == 0x14u || reg == 0x18u) && val == 0)
            return;
        else {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
        }
        return;
    }
    if (reg == 0x00) {
        emu->uart_cr1[u] = val;
        if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0)) {
            if (!(val & 1u)) {
                emu->uart_rx_fifo_head[u] = emu->uart_rx_fifo_count[u] = emu->uart_tx_fifo_head[u] = 0;
                emu->uart_tx_pending[u] = emu->uart_tx_remaining[u] = 0;
            }
            emu->uart_isr[u] &= ~((1u << 21) | (1u << 22));
            if ((val & 9u) == 9u) emu->uart_isr[u] |= 1u << 21;
            if ((val & 5u) == 5u) emu->uart_isr[u] |= 1u << 22;
            uart_c0_update(emu, u);
        }
        return;
    }
    if (reg == 0x04) {
        emu->uart_cr2[u] = val;
        return;
    }
    if (reg == 0x08) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && (emu->uart_cr1[u] & 1u))
            val = (val & ~0xEE000000u) | (emu->uart_cr3[u] & 0xEE000000u);
        emu->uart_cr3[u] = val;
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) uart_c0_update(emu, u);
        return;
    }
    if (reg == 0x0C) {
        emu->uart_brr[u] = val;
        return;
    }
    if (reg == 0x10) {
        emu->uart_gtpr[u] = val;
        return;
    }
    if (reg == 0x14) {
        emu->uart_rtor[u] = val;
        return;
    }
    if (reg == 0x18) {
        emu->uart_rqr[u] = val;
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
            if (val & 8u) emu->uart_rx_fifo_count[u] = 0;
            if (val & 16u) emu->uart_tx_pending[u] = 0;
            uart_c0_update(emu, u);
        }
        return;
    }
    if (reg == 0x20) {
        emu->uart_isr[u] &= ~val; /* ICR: write-1-to-clear */
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) uart_c0_update(emu, u);
        return;
    }
    if (reg == 0x28) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
            uint32_t count = emu->uart_tx_pending[u];
            uint32_t capacity = (emu->uart_cr1[u] & 0x20000000u) ? 8u : 1u;
            if ((emu->rcc_apb2enr & 0x4000u) && (emu->uart_cr1[u] & 9u) == 9u && emu->uart_brr[u] && count < capacity) {
                emu->uart_tdr[u] = val & 0x1FFu;
                emu->uart_tx_fifo[u][(emu->uart_tx_fifo_head[u] + count) % 8u] = val & 0x1FFu;
                emu->uart_tx_pending[u]++;
                emu->uart_isr[u] &= ~0xC0u;
                uart_c0_update(emu, u);
            }
            return;
        }
        emu->uart_tdr[u] = val & 0x1FFu;
        /* Store in TX buffer */
        int32_t count = emu->uart_tx_count[u];
        if (count < UART_TX_BUF_SIZE) {
            int32_t head = emu->uart_tx_head[u];
            emu->uart_tx_buf[u * UART_TX_BUF_SIZE + head] = (uint8_t)(val & 0xFF);
            emu->uart_tx_head[u] = (head + 1) % UART_TX_BUF_SIZE;
            emu->uart_tx_count[u] = count + 1;
        }
        emu->uart_isr[u] |= (1u << 7) | (1u << 6); /* TXE | TC */
        uint32_t cr1 = emu->uart_cr1[u];
        if ((cr1 & (1u << 7)) || (cr1 & (1u << 6))) {
            uint32_t irq = (u == 0) ? 27u : 28u;
            emu->nvic_pending |= (1u << irq);
        }
        return;
    }
}

void emu_uart_reset(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu->uart_rx_frame_valid = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        for (int u = 0; u < UART_COUNT; u++) emu_uart_reset_one(emu, u);
        return;
    }
    for (int u = 0; u < UART_COUNT; u++) {
        emu->uart_tx_remaining[u] = 0;
        emu->uart_tx_pending[u] = 0;
        emu->uart_tx_shift[u] = 0;
        emu->uart_tx_pin_active[u] = 0;
        emu->uart_rx_fifo_head[u] = emu->uart_rx_fifo_count[u] = emu->uart_tx_fifo_head[u] = 0;
        emu->uart_cr1[u] = 0;
        emu->uart_cr2[u] = 0;
        emu->uart_cr3[u] = 0;
        emu->uart_brr[u] = 0;
        emu->uart_gtpr[u] = 0;
        emu->uart_rtor[u] = 0;
        emu->uart_rqr[u] = 0;
        emu->uart_isr[u] = 0x000000C0u; /* TXE=1, TC=1 at reset */
        emu->uart_icr[u] = 0;
        emu->uart_rdr[u] = 0;
        emu->uart_tdr[u] = 0;
        if (emu->device_type != CORTEX_EMU_DEVICE_STM32C0) {
            emu->uart_tx_head[u] = 0;
            emu->uart_tx_tail[u] = 0;
            emu->uart_tx_count[u] = 0;
        }
    }
}

static int uart_tx_pin_active(const cortex_emu_t *emu, const uart_profile_t *profile) {
    uint32_t port = profile->gpio_port, pin = profile->gpio_pin;
    uint32_t alternate = pin < 8u ? emu->gpio_afrl[port] : emu->gpio_afrh[port];
    uint32_t clock = emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? emu->rcc_ahb2enr : emu->rcc_ahb1enr;
    return (clock & (1u << port)) && ((emu->gpio_moder[port] >> (pin * 2u)) & 3u) == 2u &&
           ((alternate >> ((pin & 7u) * 4u)) & 15u) == profile->gpio_af;
}

static void uart_tick_timed(cortex_emu_t *emu, int32_t u, const uart_profile_t *profile, uint32_t cycles) {
    while (cycles) {
        if (!emu->uart_tx_remaining[u] && emu->uart_tx_pending[u]) {
            uint32_t prescaler = (emu->rcc_cfgr >> (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 ? 12 : 10)) & 7u;
            uint32_t divider = prescaler < 4u ? 1u : 1u << (prescaler - 3u);
            emu->uart_tx_shift[u] = emu->uart_tdr[u] & 0xffu;
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
                uint32_t head = emu->uart_tx_fifo_head[u];
                emu->uart_tx_shift[u] = emu->uart_tx_fifo[u][head] & 0xFFu;
                emu->uart_tx_fifo_head[u] = (head + 1u) % 8u;
                emu->uart_tx_pending[u]--;
            } else
                emu->uart_tx_pending[u] = 0;
            emu->uart_tx_pin_active[u] = uart_tx_pin_active(emu, profile);
            emu->uart_tx_remaining[u] = emu->uart_brr[u] * divider * 10u;
            emu->uart_isr[u] |= 0x80u;
        }
        if (!emu->uart_tx_remaining[u]) return;
        if (!uart_tx_pin_active(emu, profile)) emu->uart_tx_pin_active[u] = 0;
        if (cycles < emu->uart_tx_remaining[u]) {
            emu->uart_tx_remaining[u] -= cycles;
            return;
        }
        cycles -= emu->uart_tx_remaining[u];
        emu->uart_tx_remaining[u] = 0;
        if (emu->uart_tx_pin_active[u]) {
            if (emu->uart_tx_count[u] >= UART_TX_BUF_SIZE) {
                emu->unhandled_peripheral = profile->base + 4u;
                emu->halted = 1;
                return;
            }
            int32_t head = emu->uart_tx_head[u];
            emu->uart_tx_buf[u * UART_TX_BUF_SIZE + head] = (uint8_t)emu->uart_tx_shift[u];
            emu->uart_tx_head[u] = (head + 1) % UART_TX_BUF_SIZE;
            emu->uart_tx_count[u]++;
        }
        if (!emu->uart_tx_pending[u]) emu->uart_isr[u] |= 0x40u;
    }
}

void emu_uart_tick(cortex_emu_t *emu, uint32_t cycles) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        for (int32_t u = 0; u < UART_COUNT; u++) {
            uart_start_shift(emu, u);
            if (emu->uart_tx_shift_active[u] == 0u || emu->uart_brr[u] == 0u || emu->clock_hclk_hz == 0u || emu->clock_pclk_hz == 0u)
                continue;
            uint32_t divider = 16u * emu->uart_brr[u] + (emu->uart_rtor[u] & 0x0fu);
            if (divider == 0u) continue;
            uint64_t threshold = (uint64_t)emu->clock_hclk_hz * divider;
            emu->uart_tx_phase[u] += (uint64_t)cycles * emu->clock_pclk_hz;
            while (emu->uart_tx_phase[u] >= threshold && emu->uart_tx_shift_active[u] != 0u) {
                emu->uart_tx_phase[u] -= threshold;
                emu->uart_tx_bit[u]++;
                if (emu->uart_tx_bit[u] <= 8u) {
                    emu->uart_tx_level[u] = (uint8_t)((emu->uart_tx_shift[u] >> (emu->uart_tx_bit[u] - 1u)) & 1u);
                } else if (emu->uart_tx_bit[u] == 9u) {
                    emu->uart_tx_level[u] = 1u; /* Stop bit. */
                } else {
                    uart_complete_byte(emu, u);
                }
            }
        }

        if (emu->uart_rx_wave_active != 0u && emu->clock_hclk_hz != 0u) {
            emu->uart_rx_wave_phase += (uint64_t)cycles * emu->uart_rx_wave_current_baud;
            while (emu->uart_rx_wave_active != 0u && emu->uart_rx_wave_phase >= emu->clock_hclk_hz) {
                emu->uart_rx_wave_phase -= emu->clock_hclk_hz;
                emu->uart_rx_wave_bit++;
                if (emu->uart_rx_wave_bit <= 8u) {
                    uart_rx_set_level(emu, (uint8_t)((emu->uart_rx_wave_current_data >> (emu->uart_rx_wave_bit - 1u)) & 1u));
                } else if (emu->uart_rx_wave_bit == 9u) {
                    uart_rx_set_level(emu, emu->uart_rx_wave_current_stop);
                } else {
                    uart_rx_start_next(emu);
                }
            }
        }
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) uart_c0_rx_tick(emu, cycles);
    const uart_profile_t *profiles = uart_profiles(emu);
    for (int32_t u = 0; u < UART_COUNT; u++) {
        const uart_profile_t *profile = &profiles[u];
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && profile->base && (emu->rcc_apb2enr & profile->clock_mask) &&
            (emu->uart_cr1[u] & 9u) == 9u) {
            uart_tick_timed(emu, u, profile, cycles);
            uart_c0_update(emu, u);
        }
        if (profile->base && profile->timed_sr_dr && (emu->rcc_apb1enr & profile->clock_mask)) uart_tick_timed(emu, u, profile, cycles);
        if (emu->halted) return;
    }
}

static uint32_t uart_base(int32_t idx) { return (idx == 0) ? 0x40013800u : 0x40004400u; }

static int uart_clock_enabled(const cortex_emu_t *emu, int32_t u) {
    if (emu->core_type >= CORTEX_EMU_CORE_M3) return 1;
    return (emu->rcc_apb1enr & (1u << (u == 0 ? 16 : 17))) != 0u;
}

static int uart_transmitter_enabled(const cortex_emu_t *emu, int32_t u) {
    return uart_clock_enabled(emu, u) && (emu->uart_cr3[u] & ((1u << 0) | (1u << 4))) == ((1u << 0) | (1u << 4));
}

static void uart_update_status(cortex_emu_t *emu, int32_t u) {
    emu->uart_isr[u] &= ~((1u << 0) | (1u << 2) | (1u << 3));
    if (emu->uart_tx_holding_full[u] != 0u) emu->uart_isr[u] |= 1u << 2;
    if (emu->uart_tx_holding_full[u] == 0u && emu->uart_tx_shift_active[u] == 0u) emu->uart_isr[u] |= (1u << 0) | (1u << 3);
}

static void uart_start_shift(cortex_emu_t *emu, int32_t u) {
    if (emu->uart_tx_shift_active[u] != 0u || emu->uart_tx_holding_full[u] == 0u || !uart_transmitter_enabled(emu, u)) return;
    emu->uart_tx_shift[u] = emu->uart_tx_holding[u];
    emu->uart_tx_holding_full[u] = 0u;
    emu->uart_tx_shift_active[u] = 1u;
    emu->uart_tx_bit[u] = 0u;
    emu->uart_tx_level[u] = 0u; /* Start bit. */
    emu->uart_tx_phase[u] = 0u;
    uart_update_status(emu, u);
}

static void uart_complete_byte(cortex_emu_t *emu, int32_t u) {
    if (emu->uart_tx_count[u] < UART_TX_BUF_SIZE) {
        int32_t head = emu->uart_tx_head[u];
        emu->uart_tx_buf[u * UART_TX_BUF_SIZE + head] = (uint8_t)emu->uart_tx_shift[u];
        emu->uart_tx_head[u] = (head + 1) % UART_TX_BUF_SIZE;
        emu->uart_tx_count[u]++;
    }
    emu->uart_tx_shift_active[u] = 0u;
    emu->uart_tx_level[u] = 1u;
    uart_start_shift(emu, u);
    uart_update_status(emu, u);
}

static void uart_rx_set_level(cortex_emu_t *emu, uint8_t level) {
    uint8_t previous = emu->uart_rx_wave_level;
    emu->uart_rx_wave_level = level;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        emu->gpio_idr[1] = (emu->gpio_idr[1] & ~0x80u) | ((uint32_t)level << 7);
        return;
    }
    uint32_t pin = emu->uart_rx_wave_current_pin;
    uint32_t input = emu->gpio_idr[0];
    if (level != 0u)
        input |= 1u << pin;
    else
        input &= ~(1u << pin);
    cortex_emu_set_gpio_input(emu, 0, input);
    /* PA11 AF4 feeds TIM3 TI1. MM32F0010 PWM-input routing can map CH1 directly to
       TI1 and CH2 indirectly to the same TI1, permitting opposite-polarity
       hardware timestamps without relying on CC1NP. */
    if (pin == 11u && previous != 0u && level == 0u && (emu->tim_ccmr1[1] & 3u) == 1u &&
        (emu->tim_ccer[1] & ((1u << 0) | (1u << 1))) == ((1u << 0) | (1u << 1))) {
        emu->tim_ccr[4] = emu->tim_cnt[1];
        emu->tim_sr[1] |= 1u << 1;
        if ((emu->tim_dier[1] & (1u << 1)) != 0u) emu->nvic_pending |= 1u << 16;
    }
    if (pin == 11u && previous == 0u && level != 0u && ((emu->tim_ccmr1[1] >> 8) & 3u) == 2u &&
        (emu->tim_ccer[1] & ((1u << 4) | (1u << 5))) == (1u << 4)) {
        emu->tim_ccr[5] = emu->tim_cnt[1];
        emu->tim_sr[1] |= 1u << 2;
        if ((emu->tim_dier[1] & (1u << 2)) != 0u) emu->nvic_pending |= 1u << 16;
    }
}

static void uart_rx_start_next(cortex_emu_t *emu) {
    if (emu->uart_rx_wave_count == 0u) {
        emu->uart_rx_wave_active = 0u;
        uart_rx_set_level(emu, 1u);
        return;
    }
    uint8_t tail = emu->uart_rx_wave_tail;
    emu->uart_rx_wave_current_data = emu->uart_rx_wave_data[tail];
    emu->uart_rx_wave_current_stop = emu->uart_rx_wave_stop[tail];
    emu->uart_rx_wave_current_pin = emu->uart_rx_wave_pin[tail];
    emu->uart_rx_wave_current_baud = emu->uart_rx_wave_baud[tail];
    emu->uart_rx_wave_tail = (uint8_t)((tail + 1u) % UART_RX_QUEUE_SIZE);
    emu->uart_rx_wave_count--;
    emu->uart_rx_wave_active = 1u;
    emu->uart_rx_wave_bit = 0u;
    emu->uart_rx_wave_phase = 0u;
    emu->uart_rx_wave_start_cycle = emu->total_cycles;
    emu->uart_rx_sample_index = 0u;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu->uart_rx_frame_valid = uart_c0_rx_pin_active(emu);
    uart_rx_set_level(emu, 0u);
}

void cortex_emu_uart_clear_pa11_metrics(cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    emu->uart_rx_sample_count = 0u;
    emu->uart_rx_sample_last_displacement = 0u;
    emu->uart_rx_sample_max_displacement = 0u;
}

uint32_t cortex_emu_uart_pa11_sample_count(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return emu->uart_rx_sample_count;
}

uint32_t cortex_emu_uart_pa11_last_displacement(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return emu->uart_rx_sample_last_displacement;
}

uint32_t cortex_emu_uart_pa11_max_displacement(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return emu->uart_rx_sample_max_displacement;
}

void emu_uart_note_pa11_sample(cortex_emu_t *emu) {
    if (emu->uart_rx_wave_active == 0u || emu->active_exception != 32 || emu->uart_rx_sample_index >= 9u ||
        emu->uart_rx_wave_current_baud == 0u)
        return;
    uint64_t numerator = (uint64_t)(3u + 2u * emu->uart_rx_sample_index) * emu->clock_hclk_hz;
    uint64_t ideal = emu->uart_rx_wave_start_cycle + (numerator + emu->uart_rx_wave_current_baud) / (2u * emu->uart_rx_wave_current_baud);
    uint64_t actual = emu->total_cycles;
    uint64_t difference = actual >= ideal ? actual - ideal : ideal - actual;
    uint32_t displacement = difference > 0xffffffffu ? 0xffffffffu : (uint32_t)difference;
    emu->uart_rx_sample_last_displacement = displacement;
    if (displacement > emu->uart_rx_sample_max_displacement) emu->uart_rx_sample_max_displacement = displacement;
    emu->uart_rx_sample_count++;
    emu->uart_rx_sample_index++;
}

int cortex_emu_uart_schedule_pa11(cortex_emu_t *emu, uint32_t data, uint32_t baud, int stop_high) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return cortex_emu_uart_schedule_pin(emu, 11u, data, baud, stop_high);
}

int cortex_emu_uart_schedule_pin(cortex_emu_t *emu, uint32_t pin, uint32_t data, uint32_t baud, int stop_high) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        if (pin != 23u) return 0;
    } else {
        if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
        if (pin != 4u && pin != 5u && pin != 11u) return 0;
    }
    if (baud == 0u || emu->uart_rx_wave_count >= UART_RX_QUEUE_SIZE) return 0;
    uint8_t head = emu->uart_rx_wave_head;
    emu->uart_rx_wave_data[head] = (uint8_t)data;
    emu->uart_rx_wave_stop[head] = stop_high != 0 ? 1u : 0u;
    emu->uart_rx_wave_pin[head] = (uint8_t)pin;
    emu->uart_rx_wave_baud[head] = baud;
    emu->uart_rx_wave_head = (uint8_t)((head + 1u) % UART_RX_QUEUE_SIZE);
    emu->uart_rx_wave_count++;
    if (emu->uart_rx_wave_active == 0u) uart_rx_start_next(emu);
    return 1;
}

void emu_uart_reset_one(cortex_emu_t *emu, int32_t u) {
    if (u < 0 || u >= UART_COUNT) return;
    emu->uart_cr1[u] = 0;
    emu->uart_cr2[u] = 0;
    emu->uart_cr3[u] = 0;
    emu->uart_brr[u] = 0;
    emu->uart_gtpr[u] = 0;
    emu->uart_rtor[u] = 0;
    emu->uart_rqr[u] = 0;
    emu->uart_isr[u] = 0x00000009u; /* TXC=1, TXEPT=1 at reset */
    emu->uart_icr[u] = 0;
    emu->uart_rdr[u] = 0;
    emu->uart_tdr[u] = 0;
    emu->uart_tx_head[u] = 0;
    emu->uart_tx_tail[u] = 0;
    emu->uart_tx_count[u] = 0;
    emu->uart_tx_holding[u] = emu->uart_tx_shift[u] = 0;
    emu->uart_tx_holding_full[u] = emu->uart_tx_shift_active[u] = 0;
    emu->uart_tx_bit[u] = 0;
    emu->uart_tx_level[u] = 1;
    emu->uart_tx_phase[u] = 0;
    if (u == UART_COUNT - 1) {
        emu->uart_rx_wave_head = emu->uart_rx_wave_tail = emu->uart_rx_wave_count = 0;
        emu->uart_rx_wave_active = emu->uart_rx_wave_bit = 0;
        emu->uart_rx_wave_level = 1;
        emu->uart_rx_wave_current_data = emu->uart_rx_wave_current_stop = 0;
        emu->uart_rx_wave_current_baud = 0;
        emu->uart_rx_wave_phase = 0;
        emu->uart_rx_wave_start_cycle = 0;
        emu->uart_rx_sample_index = 0;
        cortex_emu_uart_clear_pa11_metrics(emu);
        emu->gpio_idr[0] |= 1u << 11;
    }
}
