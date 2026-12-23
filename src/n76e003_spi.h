/* SPDX-License-Identifier: MIT */
#ifndef EMU_N76E003_SPI_H
#define EMU_N76E003_SPI_H

#include <stdint.h>
#include "emu_machine.h"

typedef struct {
    uint8_t control, status, interval, tx, tx_buffer, rx, rx_shift;
    uint8_t edges, active, filled, receive_full, prev_clock, prev_select;
    uint8_t phase_clocks, finish_clocks;
} n76e003_spi_t;

void n76e003_spi_advance(n76e003_spi_t *, uint64_t clocks, uint8_t p0, uint8_t p1);
uint8_t n76e003_spi_output(const n76e003_spi_t *, unsigned port, uint8_t gpio);
emu_result_t n76e003_spi_access(n76e003_spi_t *, unsigned address, emu_access_t, uint64_t *);

#endif
