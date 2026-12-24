/* SPDX-License-Identifier: MIT */
#include "n76e003_uart.h"

enum { RI = 1, TI = 2, RB8 = 4, TB8 = 8, REN = 16, SM2 = 32 };

static unsigned uart_mode(const n76e003_uart_t *uart) { return uart->control >> 6; }

static void receive(n76e003_uart_t *uart, unsigned stop) {
    unsigned ninth = uart_mode(uart) >= 2 ? (uart->rx_shift >> 8) & 1u : stop;
    uint8_t data = (uint8_t)uart->rx_shift;
    if (!stop) uart->framing_error = 0x80;
    unsigned broadcast = uart->address | uart->address_mask;
    int address_match = !((uart->address ^ data) & uart->address_mask) || (data & broadcast) == broadcast;
    if (!(uart->control & RI) && (!(uart->control & SM2) || (ninth && address_match))) {
        uart->rx_data = data;
        uart->control = (uint8_t)((uart->control & ~RB8) | (ninth ? RB8 : 0) | RI);
    }
}

void n76e003_uart_advance(n76e003_uart_t *uart, uint64_t ticks, unsigned divider, unsigned rx) {
    if (!uart_mode(uart)) {
        if (uart->tx_remaining && ticks) {
            uint64_t bits = ticks / divider;
            unsigned fraction = (unsigned)(ticks % divider) + uart->tx_phase;
            bits += fraction / divider;
            uart->tx_phase = (uint8_t)(fraction % divider);
            if (bits >= uart->tx_remaining) {
                uart->control |= TI;
                uart->tx_remaining = 0;
            } else {
                uart->tx_remaining -= (uint8_t)bits;
                uart->tx_frame >>= bits;
            }
        } else if ((uart->control & REN) && !(uart->control & RI) && ticks) {
            if (!uart->rx_bit) {
                uart->rx_bit = 1;
                uart->rx_phase = (uint8_t)divider;
                uart->rx_shift = 0;
            }
            while (uart->rx_bit && ticks >= uart->rx_phase) {
                ticks -= uart->rx_phase;
                uart->rx_phase = (uint8_t)divider;
                if (rx) uart->rx_shift |= (uint16_t)(1u << (uart->rx_bit - 1));
                if (uart->rx_bit == 8) {
                    uart->rx_data = (uint8_t)uart->rx_shift;
                    uart->control |= RI;
                    uart->rx_bit = 0;
                } else {
                    ++uart->rx_bit;
                }
            }
            if (uart->rx_bit) uart->rx_phase -= (uint8_t)ticks;
        }
        uart->last_rx = (uint8_t)rx;
        return;
    }
    if (uart->tx_remaining && ticks) {
        uint64_t bits = ticks / divider;
        unsigned fraction = (unsigned)(ticks % divider) + uart->tx_phase;
        bits += fraction / divider;
        uart->tx_phase = (uint8_t)(fraction % divider);
        if (bits >= uart->tx_remaining && uart->tx_next_remaining) {
            uart->control |= TI;
            bits -= uart->tx_remaining;
            uart->tx_frame = uart->tx_next_frame;
            uart->tx_remaining = uart->tx_next_remaining;
            uart->tx_next_remaining = 0;
        }
        if (bits >= uart->tx_remaining) {
            uart->control |= TI;
            uart->tx_remaining = 0;
        } else {
            uart->tx_remaining -= (uint8_t)bits;
            uart->tx_frame >>= bits;
        }
    }

    if (!(uart->control & REN)) {
        uart->rx_bit = 0;
    } else {
        unsigned stop_bit = uart_mode(uart) == 1 ? 10 : 11;
        while (uart->rx_bit && ticks >= uart->rx_phase) {
            ticks -= uart->rx_phase;
            uart->rx_phase = (uint8_t)divider;
            if (uart->rx_bit == 1 && rx) {
                uart->rx_bit = 0;
            } else if (uart->rx_bit == stop_bit) {
                receive(uart, rx);
                uart->rx_bit = 0;
            } else {
                if (uart->rx_bit >= 2 && rx) uart->rx_shift |= (uint16_t)(1u << (uart->rx_bit - 2));
                ++uart->rx_bit;
            }
        }
        if (uart->rx_bit) {
            uart->rx_phase -= (uint8_t)ticks;
        } else if (uart->last_rx && !rx) {
            uart->rx_bit = 1;
            uart->rx_phase = (uint8_t)(divider / 2);
            uart->rx_shift = 0;
        }
    }
    uart->last_rx = (uint8_t)rx;
}

emu_result_t n76e003_uart_access(n76e003_uart_t *uart, unsigned sfr, unsigned framing_access, emu_access_t access, uint64_t *value) {
    if (sfr == 0x98 || sfr == 0xf8) {
        if (access == EMU_WRITE) {
            uint8_t data = (uint8_t)*value;
            if (framing_access) {
                uart->framing_error = data & 0x80;
                data = (data & 0x7f) | (uart->control & 0x80);
            }
            uart->control = data;
        } else {
            *value = framing_access ? (uart->control & 0x7f) | uart->framing_error : uart->control;
        }
    } else if (sfr == 0x99 || sfr == 0x9a) {
        if (access == EMU_WRITE) {
            unsigned mode = uart_mode(uart);
            if (!mode) {
                if (uart->tx_remaining) return EMU_UNSUPPORTED;
                uart->tx_remaining = (uart->control & SM2) ? 10 : 9;
                uart->tx_frame = (uint16_t)(((uint16_t)(uint8_t)*value << 1) | 1u);
                uart->tx_phase = 0;
                return EMU_OK;
            }
            if (uart->tx_remaining > 1 || uart->tx_next_remaining) return EMU_UNSUPPORTED;
            unsigned bits = mode == 1 ? 10 : 11;
            uint16_t frame = (uint16_t)(((uint16_t)(uint8_t)*value << 1) | (1u << (bits - 1)));
            if (mode >= 2 && (uart->control & TB8)) frame |= 1u << 9;
            if (uart->tx_remaining) {
                uart->tx_next_remaining = (uint8_t)bits;
                uart->tx_next_frame = frame;
            } else {
                uart->tx_remaining = (uint8_t)bits;
                uart->tx_frame = frame;
                uart->tx_phase = 0;
            }
        } else {
            *value = uart->rx_data;
        }
    } else {
        uint8_t *reg = sfr == 0xa9 || sfr == 0xbb ? &uart->address : &uart->address_mask;
        if (access == EMU_WRITE)
            *reg = (uint8_t)*value;
        else
            *value = *reg;
    }
    return EMU_OK;
}
