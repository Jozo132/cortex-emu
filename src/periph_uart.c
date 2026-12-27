#include "cortex_emu_internal.h"
static int uart_transmitter_enabled(const cortex_emu_t *emu, int32_t u);
static void uart_update_status(cortex_emu_t *emu, int32_t u);
static void uart_start_shift(cortex_emu_t *emu, int32_t u);
static void uart_complete_byte(cortex_emu_t *emu, int32_t u);
static void uart_rx_set_level(cortex_emu_t *emu, uint8_t level);
static void uart_rx_start_next(cortex_emu_t *emu);

typedef enum { UART_IMMEDIATE, UART_FIFO, UART_BUFFERED, UART_CAPTURE, UART_PIN_SERIAL } uart_mode_t;
typedef enum { UART_CLOCK_NONE, UART_CLOCK_APB1, UART_CLOCK_APB2 } uart_clock_t;

typedef struct {
    uint32_t base;
    uint32_t clock_mask;
    uint32_t gpio_port;
    uint32_t gpio_pin;
    uint32_t gpio_af;
    uart_mode_t mode;
    uart_clock_t clock;
} uart_profile_t;

static const uart_profile_t generic_uarts[UART_COUNT] = {{.base = 0x40013800u}, {.base = 0x40004400u}};
static const uart_profile_t stm32c0_uarts[UART_COUNT] = {{0x40013800u, 1u << 14, 1, 6, 0, UART_FIFO, UART_CLOCK_APB2}, {0}};
static const uart_profile_t stm32f401_uarts[UART_COUNT] = {{0}, {0x40004400u, 1u << 17, 0, 2, 7, UART_CAPTURE, UART_CLOCK_APB1}};
static const uart_profile_t stm32f103_uarts[UART_COUNT] = {{0x40013800u, 1u << 14, 0, 10, 0, UART_PIN_SERIAL, UART_CLOCK_APB2},
                                                           {0x40004400u, 1u << 17, 0, 3, 0, UART_PIN_SERIAL, UART_CLOCK_APB1},
                                                           {0x40004800u, 1u << 18, 1, 11, 0, UART_PIN_SERIAL, UART_CLOCK_APB1}};
static const uart_profile_t mm32f0010_uarts[UART_COUNT] = {{0x40013800u, 1u << 16, 0, 0, 0, UART_BUFFERED, UART_CLOCK_APB1},
                                                           {0x40004400u, 1u << 17, 0, 0, 0, UART_BUFFERED, UART_CLOCK_APB1}};
static const uart_profile_t absent_uarts[UART_COUNT] = {{0}};

static const uart_profile_t *uart_profiles(const cortex_emu_t *emu) {
    switch (emu->device_type) {
        case CORTEX_EMU_DEVICE_GENERIC: return generic_uarts;
        case CORTEX_EMU_DEVICE_STM32C0: return stm32c0_uarts;
        case CORTEX_EMU_DEVICE_STM32F401: return stm32f401_uarts;
        case CORTEX_EMU_DEVICE_STM32F103: return stm32f103_uarts;
        case CORTEX_EMU_DEVICE_MM32F0010: return mm32f0010_uarts;
        default: return absent_uarts;
    }
}

static int uart_clock_enabled(const cortex_emu_t *emu, const uart_profile_t *profile) {
    switch (profile->clock) {
        case UART_CLOCK_APB1: return (emu->rcc_apb1enr & profile->clock_mask) != 0u;
        case UART_CLOCK_APB2: return (emu->rcc_apb2enr & profile->clock_mask) != 0u;
        default: return profile->base != 0u;
    }
}

static unsigned uart_serial_width(uint32_t control) { return 8u + ((control >> 12) & 1u) - ((control >> 10) & 1u); }

static unsigned uart_serial_parity(uint32_t data, unsigned width, uint32_t control) {
    unsigned parity = (control >> 9) & 1u;
    for (unsigned bit = 0; bit < width; ++bit) parity ^= (data >> bit) & 1u;
    return parity;
}

void emu_uart_pins_changed(cortex_emu_t *emu, uint32_t port, uint32_t old, uint32_t pins) {
    const uart_profile_t *profiles = uart_profiles(emu);
    for (unsigned uart = 0; uart < UART_COUNT; ++uart) {
        const uart_profile_t *profile = &profiles[uart];
        uint32_t rx_port = profile->gpio_port, rx_pin = profile->gpio_pin;
        if (uart == 2u && (emu->afio_mapr & (3u << 4))) continue;
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && uart == 0u && (emu->afio_mapr & (1u << 2))) {
            rx_port = 1u;
            rx_pin = 7u; /* USART1_REMAP=1 -> PB7 */
        }
        if (profile->mode != UART_PIN_SERIAL || rx_port != port) continue;
        uint32_t mask = 1u << rx_pin;
        uint32_t period = emu->uart_brr[uart];
        uart_serial_rx_t *rx = &emu->uart_serial_rx[uart];
        if (!(old & ~pins & mask) || rx->state != UART_RX_IDLE || !uart_clock_enabled(emu, profile) ||
            (emu->uart_cr1[uart] & 0x2004u) != 0x2004u || period < 16u)
            continue;
        *rx = (uart_serial_rx_t){.wait = period / 2u, .state = UART_RX_START};
    }
}

static void uart_tick_serial(cortex_emu_t *emu, unsigned uart, const uart_profile_t *profile, uint32_t cycles) {
    uint32_t control = emu->uart_cr1[uart], period = emu->uart_brr[uart];
    if (period < 16u) return;
    unsigned width = uart_serial_width(control), parity = (control >> 10) & 1u;
    unsigned stops = ((emu->uart_cr2[uart] >> 12) & 3u) == 2u ? 2u : 1u;
    if ((control & 0x2008u) == 0x2008u && emu->uart_tx_shift_active[uart]) {
        emu->uart_tx_phase[uart] += cycles;
        while (emu->uart_tx_phase[uart] >= period && emu->uart_tx_shift_active[uart]) {
            emu->uart_tx_phase[uart] -= period;
            unsigned index = ++emu->uart_tx_bit[uart];
            if (index <= width)
                emu->uart_tx_level[uart] = (emu->uart_tx_shift[uart] >> (index - 1)) & 1u;
            else if (parity && index == width + 1u)
                emu->uart_tx_level[uart] = uart_serial_parity(emu->uart_tx_shift[uart], width, control);
            else
                emu->uart_tx_level[uart] = 1;
            if (index >= 1u + width + parity + stops) {
                emu->uart_tx_shift_active[uart] = 0;
                emu->uart_isr[uart] |= 0xc0u;
            }
        }
    }
    uart_serial_rx_t *rx = &emu->uart_serial_rx[uart];
    if ((control & 0x2004u) != 0x2004u || rx->state == UART_RX_IDLE) return;
    uint32_t rx_port = profile->gpio_port, rx_pin = profile->gpio_pin;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && uart == 0u && (emu->afio_mapr & (1u << 2))) {
        rx_port = 1u;
        rx_pin = 7u;
    }
    unsigned level = (emu->gpio_idr[rx_port] >> rx_pin) & 1u;
    while (cycles >= rx->wait) {
        cycles -= rx->wait;
        rx->wait = period;
        switch (rx->state) {
            case UART_RX_START: rx->state = level ? UART_RX_IDLE : UART_RX_DATA; break;
            case UART_RX_DATA:
                rx->data |= level << rx->index++;
                if (rx->index >= width) {
                    rx->index = 0;
                    rx->state = parity ? UART_RX_PARITY : UART_RX_STOP;
                }
                break;
            case UART_RX_PARITY:
                if (level != uart_serial_parity(rx->data, width, control)) rx->errors |= 1u;
                rx->state = UART_RX_STOP;
                break;
            case UART_RX_STOP:
                if (!level) rx->errors |= 2u;
                if (++rx->index < stops) break;
                if (emu->uart_isr[uart] & 0x20u)
                    emu->uart_isr[uart] |= 8u;
                else {
                    emu->uart_rdr[uart] = rx->data;
                    emu->uart_isr[uart] |= 0x20u | rx->errors;
                }
                rx->state = UART_RX_IDLE;
                break;
            case UART_RX_IDLE: return;
        }
        if (rx->state == UART_RX_IDLE) return;
    }
    rx->wait -= cycles;
}

#define UART_FIFO_ERROR_MASK 0x0000080Fu
#define UART_FIFO_ICR_CLEAR_MASK 0x00123BDFu

static uint32_t uart_fifo_frame_cycles(const cortex_emu_t *emu, uint32_t uart) {
    uint32_t prescaler = (emu->rcc_cfgr >> 12) & 7u;
    uint32_t divider = prescaler < 4u ? 1u : 1u << (prescaler - 3u);
    return emu->uart_brr[uart] * divider * 10u;
}

static void uart_update_fifo_status(cortex_emu_t *emu, uint32_t uart) {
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
        ((status & 0x1000000u) && (control & 0x80000000u)) || ((status & 0x01u) && (control & 0x100u)) ||
        ((status & 0x0Eu) && (configuration & 1u)) || ((status & 0x08u) && ((control & 0x20u) || (configuration & 0x10000000u))) ||
        ((status & 0x800u) && (control & 0x4000000u)) || ((status & 0x20000u) && (control & 0x4000u)))
        emu_set_pending_exception(emu, 16u + 27u);
}

static void uart_receive_fifo(cortex_emu_t *emu, uint32_t uart, uint32_t data, const uart_profile_t *profile) {
    if (profile->mode != UART_FIFO || !uart_clock_enabled(emu, profile) || (emu->uart_cr1[uart] & 5u) != 5u) return;
    uint32_t count = emu->uart_rx_fifo_count[uart];
    uint32_t capacity = (emu->uart_cr1[uart] & 0x20000000u) ? 8u : 1u;
    if (count == capacity) {
        if (!(emu->uart_cr3[uart] & 0x1000u)) emu->uart_isr[uart] |= 8u;
    } else {
        emu->uart_rx_fifo[uart][(emu->uart_rx_fifo_head[uart] + count) % 8u] = data & 0x1FFu;
        emu->uart_rx_fifo_count[uart]++;
        if ((data & 0xFFu) == ((emu->uart_cr2[uart] >> 24) & 0xFFu)) emu->uart_isr[uart] |= 0x20000u;
    }
    emu->uart_rx_idle_remaining[uart] = uart_fifo_frame_cycles(emu, uart);
    uart_update_fifo_status(emu, uart);
}

void cortex_emu_uart_inject_error(cortex_emu_t *emu, uint32_t uart, uint32_t isr_error_mask) {
    if (!emu || uart >= UART_COUNT) return;
    const uart_profile_t *profile = &uart_profiles(emu)[uart];
    if (!uart_clock_enabled(emu, profile)) return;
    if (profile->mode == UART_FIFO) {
        if ((emu->uart_cr1[uart] & 5u) != 5u) return;
        uint32_t mask = isr_error_mask & UART_FIFO_ERROR_MASK;
        if (emu->uart_cr3[uart] & 0x1000u) mask &= ~0x08u;
        if (!mask) return;
        emu->uart_isr[uart] |= mask;
        uart_update_fifo_status(emu, uart);
        return;
    }
    if (profile->mode == UART_PIN_SERIAL) {
        if ((emu->uart_cr1[uart] & 0x2004u) != 0x2004u) return;
        uint32_t mask = isr_error_mask & 0x0Fu;
        if (mask) emu->uart_isr[uart] |= mask;
        return;
    }
    if (profile->mode == UART_IMMEDIATE) {
        uint32_t mask = isr_error_mask & UART_FIFO_ERROR_MASK;
        if (emu->uart_cr3[uart] & 0x1000u) mask &= ~0x08u;
        if (!mask) return;
        emu->uart_isr[uart] |= mask;
        uint32_t control = emu->uart_cr1[uart];
        uint32_t configuration = emu->uart_cr3[uart];
        if (((mask & 0x01u) && (control & 0x100u)) || ((mask & 0x0Eu) && (configuration & 1u)) || ((mask & 0x08u) && (control & 0x20u)) ||
            ((mask & 0x800u) && (control & 0x4000000u)))
            emu->nvic_pending |= 1u << (27u + uart);
    }
}

uint32_t cortex_emu_uart_tx_aborted_on_reset(const cortex_emu_t *emu, uint32_t uart) {
    if (!emu || uart >= UART_COUNT) return 0u;
    return emu->uart_tx_aborted_on_reset[uart];
}

void cortex_emu_uart_receive(cortex_emu_t *emu, uint32_t uart, uint32_t data) {
    if (!emu) return;
    if (emu->device_type == CORTEX_EMU_DEVICE_W600) {
        emu_w600_uart_receive(emu, uart, data);
        return;
    }
    if (uart >= UART_COUNT) return;
    const uart_profile_t *profiles = uart_profiles(emu);
    if (profiles[0].mode == UART_FIFO) {
        uart_receive_fifo(emu, uart, data, &profiles[uart]);
        return;
    }
    if (profiles[uart].mode == UART_BUFFERED && !uart_clock_enabled(emu, &profiles[uart])) return;
    emu->uart_rdr[uart] = data & 0x1ffu;
    emu->uart_isr[uart] |= 1u << 5;
    if (emu->uart_cr1[uart] & (1u << 5)) emu->nvic_pending |= 1u << (27u + uart);
}

static int uart_fifo_rx_pin_active(const cortex_emu_t *emu, const uart_profile_t *profile) {
    return (emu->rcc_ahb2enr & 2u) && uart_clock_enabled(emu, profile) && (emu->uart_cr1[0] & 5u) == 5u &&
           ((emu->gpio_moder[1] >> 14) & 3u) == 2u && !(emu->gpio_afrl[1] & 0xF0000000u);
}

static void uart_tick_fifo_input(cortex_emu_t *emu, const uart_profile_t *profile, uint32_t cycles) {
    if (!emu->uart_rx_wave_active || !emu->clock_hclk_hz) return;
    if (!uart_fifo_rx_pin_active(emu, profile)) emu->uart_rx_frame_valid = 0;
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
                uart_receive_fifo(emu, 0, emu->uart_rx_wave_current_data, profile);
            }
            uint64_t remainder = emu->uart_rx_wave_phase;
            uart_rx_start_next(emu);
            emu->uart_rx_wave_phase = remainder;
        }
    }
}

int32_t emu_uart_index(const cortex_emu_t *emu, uint32_t addr) {
    const uart_profile_t *profiles = uart_profiles(emu);
    for (int32_t uart = 0; uart < UART_COUNT; uart++) {
        uint32_t base = profiles[uart].base;
        if (base && addr >= base && addr < base + 0x400u) return uart;
    }
    return -1;
}

uint32_t emu_uart_read(cortex_emu_t *emu, uint32_t addr) {
    int32_t u = emu_uart_index(emu, addr);
    if (u < 0) return 0;
    const uart_profile_t *profile = &uart_profiles(emu)[u];
    emu_reg_offset_t reg = addr - profile->base;
    if (profile->mode == UART_BUFFERED) {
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
    if (profile->mode == UART_PIN_SERIAL) {
        if (!uart_clock_enabled(emu, profile)) return 0;
        switch (reg) {
            case 0x00: return emu->uart_isr[u];
            case 0x04: emu->uart_isr[u] &= ~0x3fu; return emu->uart_rdr[u];
            case 0x08: return emu->uart_brr[u];
            case 0x0c: return emu->uart_cr1[u];
            case 0x10: return emu->uart_cr2[u];
            case 0x14: return emu->uart_cr3[u];
            default: return 0;
        }
    }
    if (profile->mode == UART_CAPTURE) {
        if ((reg & 0x03u) || reg > 0x18u) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return 0;
        }
        if (!uart_clock_enabled(emu, profile)) return 0;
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
        if (profile->mode == UART_FIFO) {
            if (emu->uart_rx_fifo_count[u]) {
                uint32_t head = emu->uart_rx_fifo_head[u];
                emu->uart_rdr[u] = emu->uart_rx_fifo[u][head];
                emu->uart_rx_fifo_head[u] = (head + 1u) % 8u;
                emu->uart_rx_fifo_count[u]--;
            }
            uart_update_fifo_status(emu, u);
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
    int32_t u = emu_uart_index(emu, addr);
    if (u < 0) return;
    const uart_profile_t *profile = &uart_profiles(emu)[u];
    emu_reg_offset_t reg = addr - profile->base;
    if (profile->mode == UART_PIN_SERIAL) {
        if (!uart_clock_enabled(emu, profile)) return;
        switch (reg) {
            case 0x00: emu->uart_isr[u] &= val | ~0x60u; break;
            case 0x04:
                if ((emu->uart_cr1[u] & 0x2008u) != 0x2008u || emu->uart_tx_shift_active[u]) break;
                emu->uart_tx_shift[u] = val & 0x1ffu;
                emu->uart_tx_shift_active[u] = 1;
                emu->uart_tx_phase[u] = 0;
                emu->uart_tx_bit[u] = 0;
                emu->uart_tx_level[u] = 0;
                emu->uart_isr[u] &= ~0xc0u;
                break;
            case 0x08: emu->uart_brr[u] = val & 0xffffu; break;
            case 0x0c:
                emu->uart_cr1[u] = val;
                if ((val & 0x2004u) != 0x2004u) emu->uart_serial_rx[u].state = UART_RX_IDLE;
                if ((val & 0x2008u) != 0x2008u) emu->uart_tx_shift_active[u] = 0;
                break;
            case 0x10: emu->uart_cr2[u] = val; break;
            case 0x14: emu->uart_cr3[u] = val; break;
        }
        return;
    }
    if (profile->mode == UART_BUFFERED) {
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
    if (profile->mode == UART_CAPTURE) {
        if ((reg & 0x03u) || reg > 0x18u) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return;
        }
        if (!uart_clock_enabled(emu, profile)) return;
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
        if (profile->mode == UART_FIFO) {
            if (!(val & 1u)) {
                emu->uart_rx_fifo_head[u] = emu->uart_rx_fifo_count[u] = emu->uart_tx_fifo_head[u] = 0;
                emu->uart_tx_pending[u] = emu->uart_tx_remaining[u] = 0;
            }
            if ((val & 5u) != 5u) emu->uart_rx_idle_remaining[u] = 0;
            emu->uart_isr[u] &= ~((1u << 21) | (1u << 22));
            if ((val & 9u) == 9u) emu->uart_isr[u] |= 1u << 21;
            if ((val & 5u) == 5u) emu->uart_isr[u] |= 1u << 22;
            uart_update_fifo_status(emu, u);
        }
        return;
    }
    if (reg == 0x04) {
        emu->uart_cr2[u] = val;
        return;
    }
    if (reg == 0x08) {
        if (profile->mode == UART_FIFO && (emu->uart_cr1[u] & 1u)) val = (val & ~0xEE000000u) | (emu->uart_cr3[u] & 0xEE000000u);
        emu->uart_cr3[u] = val;
        if (profile->mode == UART_FIFO) uart_update_fifo_status(emu, u);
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
        if (profile->mode == UART_FIFO) {
            if (val & 8u) emu->uart_rx_fifo_count[u] = 0;
            if (val & 16u) emu->uart_tx_pending[u] = 0;
            uart_update_fifo_status(emu, u);
        }
        return;
    }
    if (reg == 0x20) {
        if (profile->mode == UART_FIFO) {
            emu->uart_isr[u] &= ~(val & UART_FIFO_ICR_CLEAR_MASK); /* ICR: clearable flags only */
            uart_update_fifo_status(emu, u);
        } else {
            emu->uart_isr[u] &= ~val; /* ICR: write-1-to-clear */
        }
        return;
    }
    if (reg == 0x28) {
        if (profile->mode == UART_FIFO) {
            uint32_t count = emu->uart_tx_pending[u];
            uint32_t capacity = (emu->uart_cr1[u] & 0x20000000u) ? 8u : 1u;
            if (uart_clock_enabled(emu, profile) && (emu->uart_cr1[u] & 9u) == 9u && emu->uart_brr[u] && count < capacity) {
                emu->uart_tdr[u] = val & 0x1FFu;
                emu->uart_tx_fifo[u][(emu->uart_tx_fifo_head[u] + count) % 8u] = val & 0x1FFu;
                emu->uart_tx_pending[u]++;
                emu->uart_isr[u] &= ~0xC0u;
                uart_update_fifo_status(emu, u);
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
    uart_mode_t mode = uart_profiles(emu)[0].mode;
    if (mode == UART_FIFO) emu->uart_rx_frame_valid = 0;
    if (mode == UART_BUFFERED) {
        for (int u = 0; u < UART_COUNT; u++) emu_uart_reset_one(emu, u);
        return;
    }
    for (int u = 0; u < UART_COUNT; u++) {
        if (emu->uart_tx_remaining[u] > 0u || emu->uart_tx_shift_active[u] != 0u) emu->uart_tx_aborted_on_reset[u]++;
        emu->uart_serial_rx[u] = (uart_serial_rx_t){0};
        emu->uart_tx_shift_active[u] = 0;
        emu->uart_tx_remaining[u] = 0;
        emu->uart_rx_idle_remaining[u] = 0;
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
        if (mode != UART_FIFO) {
            emu->uart_tx_head[u] = 0;
            emu->uart_tx_tail[u] = 0;
            emu->uart_tx_count[u] = 0;
        }
    }
}

static int uart_tx_pin_active(const cortex_emu_t *emu, const uart_profile_t *profile) {
    uint32_t port = profile->gpio_port, pin = profile->gpio_pin;
    uint32_t alternate = pin < 8u ? emu->gpio_afrl[port] : emu->gpio_afrh[port];
    uint32_t clock = profile->mode == UART_FIFO ? emu->rcc_ahb2enr : emu->rcc_ahb1enr;
    return (clock & (1u << port)) && ((emu->gpio_moder[port] >> (pin * 2u)) & 3u) == 2u &&
           ((alternate >> ((pin & 7u) * 4u)) & 15u) == profile->gpio_af;
}

static void uart_tick_timed(cortex_emu_t *emu, int32_t u, const uart_profile_t *profile, uint32_t cycles) {
    while (cycles) {
        if (!emu->uart_tx_remaining[u] && emu->uart_tx_pending[u]) {
            uint32_t prescaler = (emu->rcc_cfgr >> (profile->mode == UART_FIFO ? 12 : 10)) & 7u;
            uint32_t divider = prescaler < 4u ? 1u : 1u << (prescaler - 3u);
            emu->uart_tx_shift[u] = emu->uart_tdr[u] & 0xffu;
            if (profile->mode == UART_FIFO) {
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
    const uart_profile_t *profiles = uart_profiles(emu);
    if (profiles[0].mode == UART_BUFFERED) {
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
    if (profiles[0].mode == UART_FIFO) uart_tick_fifo_input(emu, &profiles[0], cycles);
    for (int32_t u = 0; u < UART_COUNT; u++) {
        const uart_profile_t *profile = &profiles[u];
        if (!uart_clock_enabled(emu, profile)) continue;
        switch (profile->mode) {
            case UART_PIN_SERIAL: uart_tick_serial(emu, u, profile, cycles); break;
            case UART_FIFO:
                if ((emu->uart_cr1[u] & 9u) == 9u) {
                    uart_tick_timed(emu, u, profile, cycles);
                    uart_update_fifo_status(emu, u);
                }
                if ((emu->uart_cr1[u] & 5u) == 5u && emu->uart_rx_idle_remaining[u] && !(u == 0 && emu->uart_rx_wave_active)) {
                    if (cycles < emu->uart_rx_idle_remaining[u]) {
                        emu->uart_rx_idle_remaining[u] -= cycles;
                    } else {
                        emu->uart_rx_idle_remaining[u] = 0;
                        emu->uart_isr[u] |= 0x10u; /* IDLE */
                        uart_update_fifo_status(emu, u);
                    }
                }
                break;
            case UART_CAPTURE: uart_tick_timed(emu, u, profile, cycles); break;
            default: break;
        }
        if (emu->halted) return;
    }
}

static int uart_transmitter_enabled(const cortex_emu_t *emu, int32_t u) {
    return uart_clock_enabled(emu, &uart_profiles(emu)[u]) && (emu->uart_cr3[u] & ((1u << 0) | (1u << 4))) == ((1u << 0) | (1u << 4));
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
    if (uart_profiles(emu)[0].mode == UART_FIFO) {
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
    const uart_profile_t *profile = &uart_profiles(emu)[0];
    if (profile->mode == UART_FIFO) {
        emu->uart_rx_frame_valid = uart_fifo_rx_pin_active(emu, profile);
        emu->uart_rx_idle_remaining[0] = 0;
    }
    uart_rx_set_level(emu, 0u);
}

void cortex_emu_uart_clear_pa11_metrics(cortex_emu_t *emu) {
    if (uart_profiles(emu)[0].mode != UART_BUFFERED) return;
    emu->uart_rx_sample_count = 0u;
    emu->uart_rx_sample_last_displacement = 0u;
    emu->uart_rx_sample_max_displacement = 0u;
}

uint32_t cortex_emu_uart_pa11_sample_count(const cortex_emu_t *emu) {
    if (uart_profiles(emu)[0].mode != UART_BUFFERED) return 0;
    return emu->uart_rx_sample_count;
}

uint32_t cortex_emu_uart_pa11_last_displacement(const cortex_emu_t *emu) {
    if (uart_profiles(emu)[0].mode != UART_BUFFERED) return 0;
    return emu->uart_rx_sample_last_displacement;
}

uint32_t cortex_emu_uart_pa11_max_displacement(const cortex_emu_t *emu) {
    if (uart_profiles(emu)[0].mode != UART_BUFFERED) return 0;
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
    if (uart_profiles(emu)[0].mode != UART_BUFFERED) return 0;
    return cortex_emu_uart_schedule_pin(emu, 11u, data, baud, stop_high);
}

int cortex_emu_uart_schedule_pin(cortex_emu_t *emu, uint32_t pin, uint32_t data, uint32_t baud, int stop_high) {
    uart_mode_t mode = uart_profiles(emu)[0].mode;
    if (mode == UART_FIFO) {
        if (pin != 23u) return 0;
    } else {
        if (mode != UART_BUFFERED) return 0;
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
    if (emu->uart_tx_remaining[u] > 0u || emu->uart_tx_shift_active[u] != 0u) emu->uart_tx_aborted_on_reset[u]++;
    emu->uart_rx_idle_remaining[u] = 0;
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
    if (u == 1) { /* MM32 USART2 reset also clears the input waveform. */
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
