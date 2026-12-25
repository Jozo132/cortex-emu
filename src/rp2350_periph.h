/* SPDX-License-Identifier: MIT */
#ifndef RP2350_PERIPH_H
#define RP2350_PERIPH_H

#include <stdint.h>

typedef struct {
    uint32_t dr, rsr, ibrd, fbrd, lcr_h, cr, ifls, imsc, ris, dmacr;
    uint16_t tx_fifo[32];
    uint16_t rx_fifo[32];
    uint8_t tx_head, tx_count, rx_head, rx_count;
    uint32_t tx_phase;
    uint8_t tx_active;
    uint16_t tx_shift;
    uint8_t tx_pin_level;
} rp2350_uart_t;

typedef struct {
    uint32_t cr0, cr1, cpsr, imsc, ris, dmacr;
    uint16_t tx_fifo[8];
    uint16_t rx_fifo[8];
    uint8_t tx_head, tx_count, rx_head, rx_count;
    uint32_t tx_phase;
    uint8_t tx_active;
    uint16_t tx_shift;
    uint8_t sck_level, mosi_level;
} rp2350_spi_t;

typedef struct {
    uint32_t con, tar, sar, ss_hcnt, ss_lcnt, fs_hcnt, fs_lcnt;
    uint32_t intr_mask, raw_intr_stat, rx_tl, tx_tl, enable, sda_hold;
    uint32_t tx_abrt_source, dma_cr;
    uint16_t tx_fifo[16];
    uint8_t rx_fifo[16];
    uint8_t tx_head, tx_count, rx_head, rx_count;
    uint32_t phase;
    uint8_t active;
} rp2350_i2c_t;

typedef struct {
    uint32_t cs, result, fcs, div, intr, inte, intf;
    uint16_t fifo[8];
    uint8_t fifo_head, fifo_count;
    uint32_t conv_remaining;
    uint32_t pacing_phase;
    uint8_t converting;
    uint16_t analog_mv[4];
    uint8_t analog_override_mask;
} rp2350_adc_t;

typedef struct {
    uint32_t csr, div, ctr, cc, top;
    uint32_t div_accum;
    uint8_t dir_down;
    uint8_t out_a, out_b;
} rp2350_pwm_slice_t;

typedef struct {
    rp2350_pwm_slice_t slice[12];
    uint32_t intr, irq0_inte, irq0_intf, irq1_inte, irq1_intf;
} rp2350_pwm_t;

typedef struct {
    uint32_t csr, bit[8], expand_shift, expand_tmds;
    uint32_t fifo[8];
    uint8_t fifo_head, fifo_count, wof;
    uint32_t shift_reg, shift_rem, clk_phase;
    uint8_t pin_levels;
} rp2350_hstx_t;

typedef struct {
    uint32_t imr, isr, config, valid, ehr[6], src_en, sample_cnt, debug_ctrl;
    uint32_t busy, phase;
    uint64_t prng_state;
} rp2350_trng_t;

typedef struct {
    uint32_t csr;
    uint32_t state[8];
    uint32_t block[16];
    uint8_t word_idx;
    uint8_t sum_valid;
    uint8_t wdata_rdy;
    uint32_t busy_cycles;
} rp2350_sha256_t;

typedef struct {
    uint32_t gpout[4][2]; /* CTRL, DIV for GPOUT0..3 */
    rp2350_uart_t uart[2];
    rp2350_spi_t spi[2];
    rp2350_i2c_t i2c[2];
    rp2350_adc_t adc;
    rp2350_pwm_t pwm;
    rp2350_hstx_t hstx;
    rp2350_trng_t trng;
    rp2350_sha256_t sha256;
} rp2350_periph_state_t;

struct rp2350_device_s;

void rp2350_periph_reset_all(rp2350_periph_state_t *p);
void rp2350_periph_handle_resets(rp2350_periph_state_t *p, uint32_t asserted_mask);
int rp2350_periph_active(const rp2350_periph_state_t *p);
void rp2350_periph_advance(struct rp2350_device_s *d, uint64_t cycles);
uint64_t rp2350_periph_irq_lines(const rp2350_periph_state_t *p);
int rp2350_periph_read(struct rp2350_device_s *d, uint32_t addr, uint32_t *out);
int rp2350_periph_write(struct rp2350_device_s *d, uint32_t addr, uint32_t val);
int rp2350_periph_gpio_drive(const rp2350_periph_state_t *p, unsigned pin, unsigned func, unsigned *dir, unsigned *val);

#endif
