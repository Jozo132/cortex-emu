/* SPDX-License-Identifier: MIT */
#ifndef N76E003_UART_H
#define N76E003_UART_H

#include "emu_machine.h"

typedef struct {
    uint16_t tx_frame, tx_next_frame, rx_shift;
    uint8_t control, rx_data, address, address_mask, framing_error;
    uint8_t tx_remaining, tx_next_remaining, tx_phase, rx_bit, rx_phase, last_rx;
} n76e003_uart_t;

void n76e003_uart_advance(n76e003_uart_t *, uint64_t ticks, unsigned divider, unsigned rx);
emu_result_t n76e003_uart_access(n76e003_uart_t *, unsigned sfr, unsigned framing_access, emu_access_t, uint64_t *);
#endif
