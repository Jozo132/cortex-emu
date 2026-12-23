/* SPDX-License-Identifier: MIT */
#ifndef N76E003_I2C_H
#define N76E003_I2C_H

#include "emu_machine.h"

typedef struct {
    uint16_t remaining;
    uint8_t control, address, data, status, clock;
    uint8_t state, bit, high, scl_low, sda_low, master, read, last;
} n76e003_i2c_t;

void n76e003_i2c_advance(n76e003_i2c_t *, uint64_t clocks, int scl_released, int sda_released);
emu_result_t n76e003_i2c_access(n76e003_i2c_t *, unsigned sfr, emu_access_t, uint64_t *);
#endif
