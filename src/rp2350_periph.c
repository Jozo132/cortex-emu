/* SPDX-License-Identifier: MIT */
#include "rp2350_periph.h"
#include "rp2350_device.h"
#include <string.h>

static uint32_t atomic_op(uint32_t addr, uint32_t cur, uint32_t val) {
    switch ((addr >> 12) & 3u) {
        case 1: return cur ^ val;
        case 2: return cur | val;
        case 3: return cur & ~val;
        default: return val;
    }
}

static uint32_t bswap32(uint32_t x) {
    return ((x & 0x000000FFu) << 24) | ((x & 0x0000FF00u) << 8) |
           ((x & 0x00FF0000u) >> 8) | ((x & 0xFF000000u) >> 24);
}

static uint32_t rotr32(uint32_t x, unsigned n) {
    return (x >> n) | (x << (32u - n));
}

/* ---------- SHA256 (FIPS 180-4) ---------- */
static const uint32_t sha256_init_h[8] = {
    0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
    0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u
};

static const uint32_t sha256_k[64] = {
    0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
    0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
    0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
    0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
    0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
    0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
    0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
    0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u
};

static void sha256_compress(rp2350_sha256_t *s) {
    uint32_t w[64];
    for (int i = 0; i < 16; ++i) w[i] = s->block[i];
    for (int i = 16; i < 64; ++i) {
        uint32_t s0 = rotr32(w[i - 15], 7) ^ rotr32(w[i - 15], 18) ^ (w[i - 15] >> 3);
        uint32_t s1 = rotr32(w[i - 2], 17) ^ rotr32(w[i - 2], 19) ^ (w[i - 2] >> 10);
        w[i] = w[i - 16] + s0 + w[i - 7] + s1;
    }
    uint32_t a = s->state[0], b = s->state[1], c = s->state[2], d = s->state[3];
    uint32_t e = s->state[4], f = s->state[5], g = s->state[6], h = s->state[7];
    for (int i = 0; i < 64; ++i) {
        uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
        uint32_t ch = (e & f) ^ ((~e) & g);
        uint32_t temp1 = h + S1 + ch + sha256_k[i] + w[i];
        uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
        uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
        uint32_t temp2 = S0 + maj;
        h = g; g = f; f = e; e = d + temp1;
        d = c; c = b; b = a; a = temp1 + temp2;
    }
    s->state[0] += a; s->state[1] += b; s->state[2] += c; s->state[3] += d;
    s->state[4] += e; s->state[5] += f; s->state[6] += g; s->state[7] += h;
}

static void sha256_reset(rp2350_sha256_t *s) {
    memset(s, 0, sizeof(*s));
    s->csr = 1u << 12; /* BSWAP defaults to 1 on RP2350 */
    s->wdata_rdy = 1;
}

/* ---------- TRNG ---------- */
static uint32_t trng_next32(rp2350_trng_t *t) {
    uint64_t x = t->prng_state;
    if (!x) x = UINT64_C(0x9e3779b97f4a7c15);
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    t->prng_state = x;
    return (uint32_t)((x * UINT64_C(0x2545f4914f6cdd1d)) >> 32);
}

static void trng_reset(rp2350_trng_t *t) {
    uint64_t seed = t->prng_state ? t->prng_state : UINT64_C(0x525032353054524e);
    memset(t, 0, sizeof(*t));
    t->imr = 0xFu;
    t->sample_cnt = 0xFFFFu;
    t->prng_state = seed;
}

/* ---------- UART (PL011) ---------- */
static void uart_reset(rp2350_uart_t *u) {
    memset(u, 0, sizeof(*u));
    u->cr = 0x0300u; /* TXE | RXE default on PL011 */
    u->ifls = 0x12u;
    u->tx_pin_level = 1;
}

static uint32_t uart_fr(const rp2350_uart_t *u) {
    uint32_t fr = 0;
    if (u->tx_active || u->tx_count) fr |= 1u << 3; /* BUSY */
    if (!u->rx_count) fr |= 1u << 4;                /* RXFE */
    if (u->tx_count >= 32u) fr |= 1u << 5;          /* TXFF */
    if (u->rx_count >= 32u) fr |= 1u << 6;          /* RXFF */
    if (!u->tx_count) fr |= 1u << 7;                /* TXFE */
    return fr;
}

static uint32_t uart_byte_cycles(const rp2350_uart_t *u) {
    uint32_t bits = 5u + ((u->lcr_h >> 5) & 3u) + 2u + ((u->lcr_h >> 3) & 1u);
    uint32_t div16 = u->ibrd * 16u + (u->fbrd >> 2);
    if (!div16) div16 = 16u;
    return bits * div16;
}

/* ---------- SPI (PL022) ---------- */
static void spi_reset(rp2350_spi_t *s) {
    memset(s, 0, sizeof(*s));
}

static uint32_t spi_sr(const rp2350_spi_t *s) {
    uint32_t sr = 0;
    if (!s->tx_count) sr |= 1u << 0;             /* TFE */
    if (s->tx_count < 8u) sr |= 1u << 1;         /* TNF */
    if (s->rx_count) sr |= 1u << 2;              /* RNE */
    if (s->rx_count >= 8u) sr |= 1u << 3;        /* RFF */
    if (s->tx_active || s->tx_count) sr |= 1u << 4; /* BSY */
    return sr;
}

static uint32_t spi_word_cycles(const rp2350_spi_t *s) {
    uint32_t bits = (s->cr0 & 0xFu) + 1u;
    uint32_t cpsr = s->cpsr & 0xFEu;
    uint32_t scr = ((s->cr0 >> 8) & 0xFFu) + 1u;
    if (cpsr < 2u) cpsr = 2u;
    return bits * cpsr * scr;
}

/* ---------- I2C (DW_apb_i2c) ---------- */
static void i2c_reset(rp2350_i2c_t *i2c) {
    memset(i2c, 0, sizeof(*i2c));
    i2c->con = 0x65u;
    i2c->tar = 0x55u;
    i2c->sar = 0x55u;
    i2c->ss_hcnt = 0x28u;
    i2c->ss_lcnt = 0x2Fu;
    i2c->fs_hcnt = 0x06u;
    i2c->fs_lcnt = 0x0Du;
    i2c->intr_mask = 0x8FFu;
    i2c->sda_hold = 1u;
}

static uint32_t i2c_status(const rp2350_i2c_t *i2c) {
    uint32_t st = 0;
    if (i2c->active) st |= (1u << 0) | (1u << 5); /* ACTIVITY | MST_ACTIVITY */
    if (i2c->tx_count < 16u) st |= 1u << 1;       /* TFNF */
    if (!i2c->tx_count) st |= 1u << 2;            /* TFE */
    if (i2c->rx_count) st |= 1u << 3;             /* RFNE */
    if (i2c->rx_count >= 16u) st |= 1u << 4;      /* RFF */
    return st;
}

/* ---------- ADC ---------- */
static void adc_reset(rp2350_adc_t *a) {
    uint16_t saved_mv[4];
    uint8_t saved_mask = a->analog_override_mask;
    memcpy(saved_mv, a->analog_mv, sizeof(saved_mv));
    memset(a, 0, sizeof(*a));
    memcpy(a->analog_mv, saved_mv, sizeof(saved_mv));
    a->analog_override_mask = saved_mask;
}

static uint16_t adc_sample_channel(const rp2350_device_t *d, unsigned ch) {
    const rp2350_adc_t *a = &d->periph.adc;
    if (ch < 4u) {
        if (a->analog_override_mask & (1u << ch)) {
            uint32_t val = ((uint32_t)a->analog_mv[ch] * 4095u + 1650u) / 3300u;
            return (uint16_t)(val > 4095u ? 4095u : val);
        }
        return rp2350_gpio_input(d, 26u + ch) ? 4095u : 6u;
    }
    if (ch == 4u) return (a->cs & 2u) ? 862u : 0u; /* Calibrated ~27C room temp on RP2350A */
    return 0u;
}

/* ---------- PWM ---------- */
static void pwm_reset(rp2350_pwm_t *pwm) {
    memset(pwm, 0, sizeof(*pwm));
    for (unsigned i = 0; i < 12; ++i) {
        pwm->slice[i].div = 0x10u; /* 1.0 */
        pwm->slice[i].top = 0xFFFFu;
    }
}

static void pwm_update_outputs(rp2350_pwm_slice_t *s) {
    uint16_t cc_a = (uint16_t)(s->cc & 0xFFFFu);
    uint16_t cc_b = (uint16_t)(s->cc >> 16);
    unsigned a = (s->ctr < cc_a) ? 1u : 0u;
    unsigned b = (s->ctr < cc_b) ? 1u : 0u;
    if (s->csr & (1u << 2)) a ^= 1u; /* A_INV */
    if (s->csr & (1u << 3)) b ^= 1u; /* B_INV */
    s->out_a = (uint8_t)a;
    s->out_b = (uint8_t)b;
}

/* ---------- HSTX ---------- */
static void hstx_reset(rp2350_hstx_t *h) {
    memset(h, 0, sizeof(*h));
    h->csr = (1u << 28) | (16u << 16) | (2u << 8);
}

/* ---------- Reset all / RESETS integration ---------- */
void rp2350_periph_reset_all(rp2350_periph_state_t *p) {
    memset(p->gpout, 0, sizeof(p->gpout));
    for (int i = 0; i < 4; ++i) p->gpout[i][1] = 0x10000u;
    uart_reset(&p->uart[0]);
    uart_reset(&p->uart[1]);
    spi_reset(&p->spi[0]);
    spi_reset(&p->spi[1]);
    i2c_reset(&p->i2c[0]);
    i2c_reset(&p->i2c[1]);
    adc_reset(&p->adc);
    pwm_reset(&p->pwm);
    hstx_reset(&p->hstx);
    trng_reset(&p->trng);
    sha256_reset(&p->sha256);
}

void rp2350_periph_handle_resets(rp2350_periph_state_t *p, uint32_t asserted) {
    if (asserted & (1u << 0)) adc_reset(&p->adc);
    if (asserted & (1u << 3)) hstx_reset(&p->hstx);
    if (asserted & (1u << 4)) i2c_reset(&p->i2c[0]);
    if (asserted & (1u << 5)) i2c_reset(&p->i2c[1]);
    if (asserted & (1u << 16)) pwm_reset(&p->pwm);
    if (asserted & (1u << 17)) sha256_reset(&p->sha256);
    if (asserted & (1u << 18)) spi_reset(&p->spi[0]);
    if (asserted & (1u << 19)) spi_reset(&p->spi[1]);
    if (asserted & (1u << 25)) trng_reset(&p->trng);
    if (asserted & (1u << 26)) uart_reset(&p->uart[0]);
    if (asserted & (1u << 27)) uart_reset(&p->uart[1]);
}

int rp2350_periph_active(const rp2350_periph_state_t *p) {
    if (p->sha256.busy_cycles) return 1;
    if (p->trng.src_en & 1u) return 1;
    if (p->adc.converting || (p->adc.cs & (1u << 3))) return 1;
    if ((p->hstx.csr & 1u) && (p->hstx.fifo_count || p->hstx.shift_rem)) return 1;
    for (int i = 0; i < 2; ++i) {
        if (p->uart[i].tx_active || p->uart[i].tx_count) return 1;
        if (p->spi[i].tx_active || p->spi[i].tx_count) return 1;
        if (p->i2c[i].active || p->i2c[i].tx_count) return 1;
    }
    for (int i = 0; i < 12; ++i) {
        if (p->pwm.slice[i].csr & 1u) return 1;
    }
    return 0;
}

void rp2350_periph_advance(rp2350_device_t *d, uint64_t cycles) {
    rp2350_periph_state_t *p = &d->periph;
    /* SHA256 */
    if (p->sha256.busy_cycles) {
        if (cycles >= p->sha256.busy_cycles) {
            p->sha256.busy_cycles = 0;
            p->sha256.sum_valid = 1;
            p->sha256.wdata_rdy = 1;
        } else {
            p->sha256.busy_cycles -= (uint32_t)cycles;
        }
    }
    /* TRNG */
    if ((p->trng.src_en & 1u) && !p->trng.valid) {
        uint32_t target = 192u * (p->trng.sample_cnt < 17u ? 17u : p->trng.sample_cnt);
        p->trng.busy = 1;
        p->trng.phase += (uint32_t)cycles;
        if (p->trng.phase >= target) {
            p->trng.phase = 0;
            for (int i = 0; i < 6; ++i) p->trng.ehr[i] = trng_next32(&p->trng);
            p->trng.valid = 1;
            p->trng.busy = 0;
            p->trng.isr |= 1u; /* EHR_VALID */
        }
    }
    /* PWM (12 slices) */
    for (unsigned i = 0; i < 12; ++i) {
        rp2350_pwm_slice_t *s = &p->pwm.slice[i];
        if (!(s->csr & 1u)) continue;
        uint32_t div = s->div & 0xFFFu;
        if (div < 0x10u) div = 0x10u; /* min 1.0 (0 = 256.0 on HW, treat <0x10 as 1.0 unless 0) */
        if ((s->div & 0xFFFu) == 0u) div = 0x1000u;
        uint64_t accum = (uint64_t)s->div_accum + cycles * 16u;
        uint64_t ticks = accum / div;
        s->div_accum = (uint32_t)(accum % div);
        if (ticks) {
            uint32_t top = s->top & 0xFFFFu;
            uint32_t ph = (s->csr >> 1) & 1u;
            if (!ph) {
                uint64_t period = (uint64_t)top + 1u;
                uint64_t pos = (uint64_t)s->ctr + ticks;
                if (pos >= period) {
                    p->pwm.intr |= 1u << i;
                    pos %= period;
                }
                s->ctr = (uint32_t)pos;
            } else {
                uint64_t period = top ? (uint64_t)top * 2u : 1u;
                uint64_t cur = s->dir_down ? (period - s->ctr) : s->ctr;
                if (cur >= period) cur = 0;
                uint64_t pos = cur + ticks;
                if (pos >= period) {
                    p->pwm.intr |= 1u << i;
                    pos %= period;
                }
                if (pos <= top) {
                    s->ctr = (uint32_t)pos;
                    s->dir_down = 0;
                } else {
                    s->ctr = (uint32_t)(period - pos);
                    s->dir_down = 1;
                }
            }
            pwm_update_outputs(s);
        }
    }
    /* UART0 & UART1 */
    for (int i = 0; i < 2; ++i) {
        rp2350_uart_t *u = &p->uart[i];
        if (!(u->cr & 1u)) continue; /* UARTEN */
        if (!u->tx_active && u->tx_count && (u->cr & (1u << 8))) {
            u->tx_shift = u->tx_fifo[u->tx_head];
            u->tx_head = (uint8_t)((u->tx_head + 1u) & 31u);
            --u->tx_count;
            u->tx_active = 1;
            u->tx_phase = uart_byte_cycles(u);
            u->tx_pin_level = 0; /* start bit */
        }
        if (u->tx_active) {
            if (cycles >= u->tx_phase) {
                u->tx_phase = 0;
                u->tx_active = 0;
                u->tx_pin_level = 1; /* stop/idle */
                if ((u->cr & (1u << 7)) && (u->cr & (1u << 9))) { /* LBE | RXE */
                    if (u->rx_count < 32u) {
                        u->rx_fifo[(u->rx_head + u->rx_count++) & 31u] = u->tx_shift & 0xFFu;
                        u->ris |= 1u << 4; /* RXRIS */
                    }
                }
                if (!u->tx_count) u->ris |= 1u << 5; /* TXRIS */
            } else {
                u->tx_phase -= (uint32_t)cycles;
            }
        }
    }
    /* SPI0 & SPI1 */
    for (int i = 0; i < 2; ++i) {
        rp2350_spi_t *s = &p->spi[i];
        if (!(s->cr1 & (1u << 1))) continue; /* SSE */
        if (!s->tx_active && s->tx_count) {
            s->tx_shift = s->tx_fifo[s->tx_head];
            s->tx_head = (uint8_t)((s->tx_head + 1u) & 7u);
            --s->tx_count;
            s->tx_active = 1;
            s->tx_phase = spi_word_cycles(s);
        }
        if (s->tx_active) {
            if (cycles >= s->tx_phase) {
                s->tx_phase = 0;
                s->tx_active = 0;
                uint16_t mask = (uint16_t)((1u << ((s->cr0 & 0xFu) + 1u)) - 1u);
                uint16_t rx_val = (s->cr1 & 1u) ? (s->tx_shift & mask) : 0xFFFFu; /* LBM */
                if (s->rx_count < 8u) {
                    s->rx_fifo[(s->rx_head + s->rx_count++) & 7u] = rx_val;
                    s->ris |= 1u << 2; /* RXRIS */
                }
                if (s->tx_count <= 4u) s->ris |= 1u << 3; /* TXRIS */
            } else {
                s->tx_phase -= (uint32_t)cycles;
            }
        }
    }
    /* I2C0 & I2C1 */
    for (int i = 0; i < 2; ++i) {
        rp2350_i2c_t *i2c = &p->i2c[i];
        if (!(i2c->enable & 1u)) continue;
        if (!i2c->active && i2c->tx_count) {
            uint16_t cmd = i2c->tx_fifo[i2c->tx_head];
            i2c->tx_head = (uint8_t)((i2c->tx_head + 1u) & 15u);
            --i2c->tx_count;
            i2c->active = 1;
            uint32_t bit_cyc = (i2c->ss_hcnt + i2c->ss_lcnt);
            if (bit_cyc < 10u) bit_cyc = 120u;
            i2c->phase = bit_cyc * 9u;
            (void)cmd;
        }
        if (i2c->active) {
            if (cycles >= i2c->phase) {
                i2c->phase = 0;
                i2c->active = 0;
                /* Unacknowledged on open bus -> TX_ABRT (ABRT_7B_ADDR_NOACK) */
                i2c->tx_abrt_source |= 1u;
                i2c->raw_intr_stat |= (1u << 6) | (1u << 9); /* TX_ABRT | STOP_DET */
            } else {
                i2c->phase -= (uint32_t)cycles;
            }
        }
    }
    /* ADC */
    {
        rp2350_adc_t *a = &p->adc;
        if (a->cs & 1u) {
            if (a->converting) {
                if (cycles >= a->conv_remaining) {
                    a->conv_remaining = 0;
                    a->converting = 0;
                    unsigned ch = (a->cs >> 12) & 7u;
                    uint16_t val = adc_sample_channel(d, ch);
                    a->result = val;
                    if (a->fcs & 1u) { /* FIFO EN */
                        if (a->fifo_count < 8u) {
                            uint16_t fval = (a->fcs & 2u) ? (uint16_t)(val >> 4) : val;
                            a->fifo[(a->fifo_head + a->fifo_count++) & 7u] = fval;
                        } else {
                            a->fcs |= 1u << 11; /* OVER */
                        }
                        unsigned thresh = (a->fcs >> 24) & 0xFu;
                        if (thresh && a->fifo_count >= thresh) a->intr |= 1u;
                    }
                    /* Round-robin advance */
                    unsigned rrobin = (a->cs >> 16) & 0x1Fu;
                    if (rrobin) {
                        for (unsigned step = 1; step <= 5u; ++step) {
                            unsigned next = (ch + step) % 5u;
                            if (rrobin & (1u << next)) {
                                a->cs = (a->cs & ~(7u << 12)) | (next << 12);
                                break;
                            }
                        }
                    }
                } else {
                    a->conv_remaining -= (uint32_t)cycles;
                }
            }
            if (!a->converting && (a->cs & (1u << 3))) { /* START_MANY */
                uint32_t period = (a->div >> 8) & 0xFFFFu;
                if (period < 96u) period = 96u;
                a->converting = 1;
                a->conv_remaining = period;
            }
        }
    }
    /* HSTX */
    {
        rp2350_hstx_t *h = &p->hstx;
        if (h->csr & 1u) {
            uint32_t clkdiv = (h->csr >> 28) & 0xFu;
            if (!clkdiv) clkdiv = 16u;
            uint32_t n_shifts = (h->csr >> 16) & 0x1Fu;
            if (!n_shifts) n_shifts = 32u;
            uint64_t shifts = ((uint64_t)h->clk_phase + cycles) / clkdiv;
            h->clk_phase = (uint32_t)(((uint64_t)h->clk_phase + cycles) % clkdiv);
            while (shifts > 0) {
                if (!h->shift_rem) {
                    if (!h->fifo_count) break;
                    h->shift_reg = h->fifo[h->fifo_head];
                    h->fifo_head = (uint8_t)((h->fifo_head + 1u) & 7u);
                    --h->fifo_count;
                    h->shift_rem = n_shifts;
                }
                uint64_t take = shifts < h->shift_rem ? shifts : h->shift_rem;
                h->shift_rem -= (uint32_t)take;
                shifts -= take;
                h->pin_levels = (uint8_t)(h->shift_reg & 0xFFu);
                uint32_t sh = (h->csr >> 8) & 0x1Fu;
                if (sh) h->shift_reg = rotr32(h->shift_reg, sh);
            }
        }
    }
}

uint64_t rp2350_periph_irq_lines(const rp2350_periph_state_t *p) {
    uint64_t lines = 0;
    if ((p->pwm.intr & p->pwm.irq0_inte) | p->pwm.irq0_intf) lines |= UINT64_C(1) << 8;
    if ((p->pwm.intr & p->pwm.irq1_inte) | p->pwm.irq1_intf) lines |= UINT64_C(1) << 9;
    if (p->spi[0].ris & p->spi[0].imsc) lines |= UINT64_C(1) << 31;
    if (p->spi[1].ris & p->spi[1].imsc) lines |= UINT64_C(1) << 32;
    if (p->uart[0].ris & p->uart[0].imsc) lines |= UINT64_C(1) << 33;
    if (p->uart[1].ris & p->uart[1].imsc) lines |= UINT64_C(1) << 34;
    if ((p->adc.intr & p->adc.inte) | p->adc.intf) lines |= UINT64_C(1) << 35;
    if (p->i2c[0].raw_intr_stat & p->i2c[0].intr_mask) lines |= UINT64_C(1) << 36;
    if (p->i2c[1].raw_intr_stat & p->i2c[1].intr_mask) lines |= UINT64_C(1) << 37;
    if (p->trng.isr & ~p->trng.imr & 0xFu) lines |= UINT64_C(1) << 45;
    return lines;
}

int rp2350_periph_gpio_drive(const rp2350_periph_state_t *p, unsigned pin, unsigned func, unsigned *dir, unsigned *val) {
    if (func == 4u && pin < 30u) { /* PWM */
        unsigned slice = (pin >> 1) & 7u;
        const rp2350_pwm_slice_t *s = &p->pwm.slice[slice];
        *dir = 1u;
        *val = (pin & 1u) ? s->out_b : s->out_a;
        return 1;
    }
    if (func == 2u && (pin == 0u || pin == 12u || pin == 16u || pin == 28u)) { /* UART0 TX */
        *dir = 1u;
        *val = p->uart[0].tx_pin_level;
        return 1;
    }
    if (func == 2u && (pin == 4u || pin == 8u || pin == 20u || pin == 24u)) { /* UART1 TX */
        *dir = 1u;
        *val = p->uart[1].tx_pin_level;
        return 1;
    }
    if (func == 0u && pin >= 12u && pin <= 19u) { /* HSTX */
        *dir = (p->hstx.csr & 1u) ? 1u : 0u;
        *val = (p->hstx.pin_levels >> (pin - 12u)) & 1u;
        return 1;
    }
    return 0;
}

/* ---------- MMIO Read ---------- */
int rp2350_periph_read(rp2350_device_t *d, uint32_t addr, uint32_t *out) {
    rp2350_periph_state_t *p = &d->periph;
    uint32_t normal = addr & ~0x3000u;

    /* SYSINFO.CHIP_ID */
    if (normal == 0x40000000u) { *out = 0x20004927u; return 1; }

    /* CLOCKS GPOUT0..3 (0x40010000..0x4001002C) */
    if (normal >= 0x40010000u && normal < 0x40010030u && !(normal & 3u)) {
        unsigned word = (normal - 0x40010000u) >> 2;
        unsigned gp = word / 3u, field = word % 3u;
        *out = (field < 2u) ? p->gpout[gp][field] : 1u;
        return 1;
    }

    /* UART0 (0x40070000) / UART1 (0x40078000) */
    if ((normal & 0xFFFF7000u) == 0x40070000u) {
        unsigned idx = (normal >> 15) & 1u;
        if (d->rp2350_reset & (1u << (26u + idx))) { *out = 0; return 1; }
        rp2350_uart_t *u = &p->uart[idx];
        uint32_t off = normal & 0xFFFu;
        switch (off) {
            case 0x00u:
                if (u->rx_count) {
                    *out = u->rx_fifo[u->rx_head];
                    u->rx_head = (uint8_t)((u->rx_head + 1u) & 31u);
                    --u->rx_count;
                } else *out = 0;
                return 1;
            case 0x04u: *out = u->rsr; return 1;
            case 0x18u: *out = uart_fr(u); return 1;
            case 0x24u: *out = u->ibrd; return 1;
            case 0x28u: *out = u->fbrd; return 1;
            case 0x2Cu: *out = u->lcr_h; return 1;
            case 0x30u: *out = u->cr; return 1;
            case 0x34u: *out = u->ifls; return 1;
            case 0x38u: *out = u->imsc; return 1;
            case 0x3Cu: *out = u->ris; return 1;
            case 0x40u: *out = u->ris & u->imsc; return 1;
            case 0x48u: *out = u->dmacr; return 1;
            case 0xFE0u: *out = 0x11u; return 1;
            case 0xFE4u: *out = 0x10u; return 1;
            case 0xFE8u: *out = 0x34u; return 1;
            case 0xFECu: *out = 0x00u; return 1;
            default: return 0;
        }
    }

    /* SPI0 (0x40080000) / SPI1 (0x40088000) */
    if ((normal & 0xFFFF7000u) == 0x40080000u) {
        unsigned idx = (normal >> 15) & 1u;
        if (d->rp2350_reset & (1u << (18u + idx))) { *out = 0; return 1; }
        rp2350_spi_t *s = &p->spi[idx];
        switch (normal & 0xFFFu) {
            case 0x00u: *out = s->cr0; return 1;
            case 0x04u: *out = s->cr1; return 1;
            case 0x08u:
                if (s->rx_count) {
                    *out = s->rx_fifo[s->rx_head];
                    s->rx_head = (uint8_t)((s->rx_head + 1u) & 7u);
                    --s->rx_count;
                } else *out = 0;
                return 1;
            case 0x0Cu: *out = spi_sr(s); return 1;
            case 0x10u: *out = s->cpsr; return 1;
            case 0x14u: *out = s->imsc; return 1;
            case 0x18u: *out = s->ris; return 1;
            case 0x1Cu: *out = s->ris & s->imsc; return 1;
            case 0x24u: *out = s->dmacr; return 1;
            default: return 0;
        }
    }

    /* I2C0 (0x40090000) / I2C1 (0x40098000) */
    if ((normal & 0xFFFF7000u) == 0x40090000u) {
        unsigned idx = (normal >> 15) & 1u;
        if (d->rp2350_reset & (1u << (4u + idx))) { *out = 0; return 1; }
        rp2350_i2c_t *i2c = &p->i2c[idx];
        switch (normal & 0xFFFu) {
            case 0x00u: *out = i2c->con; return 1;
            case 0x04u: *out = i2c->tar; return 1;
            case 0x08u: *out = i2c->sar; return 1;
            case 0x10u:
                if (i2c->rx_count) {
                    *out = i2c->rx_fifo[i2c->rx_head];
                    i2c->rx_head = (uint8_t)((i2c->rx_head + 1u) & 15u);
                    --i2c->rx_count;
                } else *out = 0;
                return 1;
            case 0x14u: *out = i2c->ss_hcnt; return 1;
            case 0x18u: *out = i2c->ss_lcnt; return 1;
            case 0x1Cu: *out = i2c->fs_hcnt; return 1;
            case 0x20u: *out = i2c->fs_lcnt; return 1;
            case 0x2Cu: *out = i2c->raw_intr_stat & i2c->intr_mask; return 1;
            case 0x30u: *out = i2c->intr_mask; return 1;
            case 0x34u: *out = i2c->raw_intr_stat; return 1;
            case 0x38u: *out = i2c->rx_tl; return 1;
            case 0x3Cu: *out = i2c->tx_tl; return 1;
            case 0x40u: i2c->raw_intr_stat = 0; i2c->tx_abrt_source = 0; *out = 0; return 1;
            case 0x54u: i2c->raw_intr_stat &= ~(1u << 6); i2c->tx_abrt_source = 0; *out = 0; return 1;
            case 0x60u: i2c->raw_intr_stat &= ~(1u << 9); *out = 0; return 1;
            case 0x6Cu: *out = i2c->enable; return 1;
            case 0x70u: *out = i2c_status(i2c); return 1;
            case 0x74u: *out = i2c->tx_count; return 1;
            case 0x78u: *out = i2c->rx_count; return 1;
            case 0x7Cu: *out = i2c->sda_hold; return 1;
            case 0x80u: *out = i2c->tx_abrt_source; return 1;
            case 0x88u: *out = i2c->dma_cr; return 1;
            case 0x9Cu: *out = i2c->enable & 1u; return 1;
            case 0xF8u: *out = 0x3230312Au; return 1;
            case 0xFCu: *out = 0x44570140u; return 1;
            default: return 0;
        }
    }

    /* ADC (0x400A0000) */
    if ((normal & 0xFFFFF000u) == 0x400A0000u) {
        if (d->rp2350_reset & 1u) { *out = 0; return 1; }
        rp2350_adc_t *a = &p->adc;
        switch (normal & 0xFFFu) {
            case 0x00u: {
                uint32_t ready = ((a->cs & 1u) && !a->converting) ? (1u << 8) : 0u;
                *out = (a->cs & ~(1u << 8)) | ready;
                return 1;
            }
            case 0x04u: *out = a->result & 0xFFFu; return 1;
            case 0x08u: {
                uint32_t fcs = a->fcs & ~((1u << 8) | (1u << 9) | (0xFu << 16));
                if (!a->fifo_count) fcs |= 1u << 8;
                if (a->fifo_count >= 8u) fcs |= 1u << 9;
                fcs |= ((uint32_t)a->fifo_count & 0xFu) << 16;
                *out = fcs;
                return 1;
            }
            case 0x0Cu:
                if (a->fifo_count) {
                    *out = a->fifo[a->fifo_head];
                    a->fifo_head = (uint8_t)((a->fifo_head + 1u) & 7u);
                    --a->fifo_count;
                } else {
                    a->fcs |= 1u << 10; /* UNDER */
                    *out = 0;
                }
                return 1;
            case 0x10u: *out = a->div; return 1;
            case 0x14u: *out = a->intr; return 1;
            case 0x18u: *out = a->inte; return 1;
            case 0x1Cu: *out = a->intf; return 1;
            case 0x20u: *out = (a->intr & a->inte) | a->intf; return 1;
            default: return 0;
        }
    }

    /* PWM (0x400A8000) */
    if ((normal & 0xFFFFF000u) == 0x400A8000u) {
        if (d->rp2350_reset & (1u << 16)) { *out = 0; return 1; }
        uint32_t off = normal & 0xFFFu;
        if (off < 0xF0u && !(off & 3u)) {
            unsigned slice = off / 20u, reg = (off % 20u) >> 2;
            const rp2350_pwm_slice_t *s = &p->pwm.slice[slice];
            switch (reg) {
                case 0: *out = s->csr; return 1;
                case 1: *out = s->div; return 1;
                case 2: *out = s->ctr & 0xFFFFu; return 1;
                case 3: *out = s->cc; return 1;
                case 4: *out = s->top & 0xFFFFu; return 1;
                default: return 0;
            }
        }
        switch (off) {
            case 0xF0u: {
                uint32_t en = 0;
                for (unsigned i = 0; i < 12; ++i)
                    if (p->pwm.slice[i].csr & 1u) en |= 1u << i;
                *out = en;
                return 1;
            }
            case 0xF4u: *out = p->pwm.intr & 0xFFFu; return 1;
            case 0xF8u: *out = p->pwm.irq0_inte & 0xFFFu; return 1;
            case 0xFCu: *out = p->pwm.irq0_intf & 0xFFFu; return 1;
            case 0x100u: *out = ((p->pwm.intr & p->pwm.irq0_inte) | p->pwm.irq0_intf) & 0xFFFu; return 1;
            case 0x104u: *out = p->pwm.irq1_inte & 0xFFFu; return 1;
            case 0x108u: *out = p->pwm.irq1_intf & 0xFFFu; return 1;
            case 0x10Cu: *out = ((p->pwm.intr & p->pwm.irq1_inte) | p->pwm.irq1_intf) & 0xFFFu; return 1;
            default: return 0;
        }
    }

    /* HSTX_CTRL (0x400C0000) & HSTX_FIFO (0x50600000) */
    if ((normal & 0xFFFFF000u) == 0x400C0000u) {
        if (d->rp2350_reset & (1u << 3)) { *out = 0; return 1; }
        uint32_t off = normal & 0xFFFu;
        if (off == 0x00u) { *out = p->hstx.csr; return 1; }
        if (off >= 0x04u && off <= 0x20u && !(off & 3u)) { *out = p->hstx.bit[(off - 0x04u) >> 2]; return 1; }
        if (off == 0x24u) { *out = p->hstx.expand_shift; return 1; }
        if (off == 0x28u) { *out = p->hstx.expand_tmds; return 1; }
        return 0;
    }
    if ((normal & 0xFFFFF000u) == 0x50600000u) {
        if (d->rp2350_reset & (1u << 3)) { *out = 0; return 1; }
        if ((normal & 0xFFFu) == 0x00u) {
            uint32_t st = p->hstx.fifo_count & 0xFFu;
            if (p->hstx.fifo_count >= 8u) st |= 1u << 8;  /* FULL */
            if (!p->hstx.fifo_count) st |= 1u << 9;       /* EMPTY */
            if (p->hstx.wof) st |= 1u << 10;              /* WOF */
            *out = st;
            return 1;
        }
        return 0;
    }

    /* TRNG (0x400F0000) */
    if ((normal & 0xFFFFF000u) == 0x400F0000u) {
        if (d->rp2350_reset & (1u << 25)) { *out = 0; return 1; }
        rp2350_trng_t *t = &p->trng;
        uint32_t off = normal & 0xFFFu;
        if (off >= 0x114u && off <= 0x128u && !(off & 3u)) {
            unsigned idx = (off - 0x114u) >> 2;
            *out = t->ehr[idx];
            if (idx == 5u) t->valid = 0;
            return 1;
        }
        switch (off) {
            case 0x100u: *out = t->imr; return 1;
            case 0x104u: *out = t->isr; return 1;
            case 0x10Cu: *out = t->config; return 1;
            case 0x110u: *out = t->valid & 1u; return 1;
            case 0x12Cu: *out = t->src_en & 1u; return 1;
            case 0x130u: *out = t->sample_cnt; return 1;
            case 0x138u: *out = t->debug_ctrl; return 1;
            case 0x1B8u: *out = t->busy & 1u; return 1;
            case 0x1C0u: *out = 0x000000FFu; return 1;
            default: return 0;
        }
    }

    /* SHA256 (0x400F8000) */
    if ((normal & 0xFFFFF000u) == 0x400F8000u) {
        if (d->rp2350_reset & (1u << 17)) { *out = 0; return 1; }
        rp2350_sha256_t *s = &p->sha256;
        uint32_t off = normal & 0xFFFu;
        if (off == 0x00u) {
            uint32_t csr = (s->csr & 0x1300u);
            if (s->wdata_rdy) csr |= 1u << 1;
            if (s->sum_valid) csr |= 1u << 2;
            *out = csr;
            return 1;
        }
        if (off >= 0x08u && off <= 0x24u && !(off & 3u)) {
            *out = s->state[(off - 0x08u) >> 2];
            return 1;
        }
        return 0;
    }

    return 0;
}

/* ---------- MMIO Write ---------- */
int rp2350_periph_write(rp2350_device_t *d, uint32_t addr, uint32_t val) {
    rp2350_periph_state_t *p = &d->periph;
    uint32_t normal = addr & ~0x3000u;

    /* CLOCKS GPOUT0..3 */
    if (normal >= 0x40010000u && normal < 0x40010030u && !(normal & 3u)) {
        unsigned word = (normal - 0x40010000u) >> 2;
        if (word % 3u < 2u) {
            uint32_t *reg = &p->gpout[word / 3u][word % 3u];
            *reg = atomic_op(addr, *reg, val);
            return 1;
        }
    }

    /* UART0 / UART1 */
    if ((normal & 0xFFFF7000u) == 0x40070000u) {
        unsigned idx = (normal >> 15) & 1u;
        if (d->rp2350_reset & (1u << (26u + idx))) return 1;
        rp2350_uart_t *u = &p->uart[idx];
        switch (normal & 0xFFFu) {
            case 0x00u:
                if (u->tx_count < 32u) {
                    u->tx_fifo[(u->tx_head + u->tx_count++) & 31u] = (uint16_t)(val & 0xFFu);
                    u->ris &= ~(1u << 5);
                }
                return 1;
            case 0x04u: u->rsr = 0; return 1;
            case 0x24u: u->ibrd = atomic_op(addr, u->ibrd, val) & 0xFFFFu; return 1;
            case 0x28u: u->fbrd = atomic_op(addr, u->fbrd, val) & 0x3Fu; return 1;
            case 0x2Cu: u->lcr_h = atomic_op(addr, u->lcr_h, val) & 0xFFu; return 1;
            case 0x30u: u->cr = atomic_op(addr, u->cr, val) & 0xFFFFu; return 1;
            case 0x34u: u->ifls = atomic_op(addr, u->ifls, val) & 0x3Fu; return 1;
            case 0x38u: u->imsc = atomic_op(addr, u->imsc, val) & 0x7FFu; return 1;
            case 0x44u: u->ris &= ~(val & 0x7FFu); return 1;
            case 0x48u: u->dmacr = atomic_op(addr, u->dmacr, val) & 7u; return 1;
            default: return 0;
        }
    }

    /* SPI0 / SPI1 */
    if ((normal & 0xFFFF7000u) == 0x40080000u) {
        unsigned idx = (normal >> 15) & 1u;
        if (d->rp2350_reset & (1u << (18u + idx))) return 1;
        rp2350_spi_t *s = &p->spi[idx];
        switch (normal & 0xFFFu) {
            case 0x00u: s->cr0 = atomic_op(addr, s->cr0, val) & 0xFFFFu; return 1;
            case 0x04u: s->cr1 = atomic_op(addr, s->cr1, val) & 0xFu; return 1;
            case 0x08u:
                if (s->tx_count < 8u) {
                    s->tx_fifo[(s->tx_head + s->tx_count++) & 7u] = (uint16_t)(val & 0xFFFFu);
                }
                return 1;
            case 0x10u: s->cpsr = atomic_op(addr, s->cpsr, val) & 0xFEu; return 1;
            case 0x14u: s->imsc = atomic_op(addr, s->imsc, val) & 0xFu; return 1;
            case 0x20u: s->ris &= ~(val & 3u); return 1;
            case 0x24u: s->dmacr = atomic_op(addr, s->dmacr, val) & 3u; return 1;
            default: return 0;
        }
    }

    /* I2C0 / I2C1 */
    if ((normal & 0xFFFF7000u) == 0x40090000u) {
        unsigned idx = (normal >> 15) & 1u;
        if (d->rp2350_reset & (1u << (4u + idx))) return 1;
        rp2350_i2c_t *i2c = &p->i2c[idx];
        switch (normal & 0xFFFu) {
            case 0x00u: i2c->con = atomic_op(addr, i2c->con, val) & 0x7FFu; return 1;
            case 0x04u: i2c->tar = atomic_op(addr, i2c->tar, val) & 0x1FFFu; return 1;
            case 0x08u: i2c->sar = atomic_op(addr, i2c->sar, val) & 0x3FFu; return 1;
            case 0x10u:
                if (i2c->tx_count < 16u) {
                    i2c->tx_fifo[(i2c->tx_head + i2c->tx_count++) & 15u] = (uint16_t)(val & 0x7FFu);
                }
                return 1;
            case 0x14u: i2c->ss_hcnt = atomic_op(addr, i2c->ss_hcnt, val) & 0xFFFFu; return 1;
            case 0x18u: i2c->ss_lcnt = atomic_op(addr, i2c->ss_lcnt, val) & 0xFFFFu; return 1;
            case 0x1Cu: i2c->fs_hcnt = atomic_op(addr, i2c->fs_hcnt, val) & 0xFFFFu; return 1;
            case 0x20u: i2c->fs_lcnt = atomic_op(addr, i2c->fs_lcnt, val) & 0xFFFFu; return 1;
            case 0x30u: i2c->intr_mask = atomic_op(addr, i2c->intr_mask, val) & 0x1FFFu; return 1;
            case 0x38u: i2c->rx_tl = atomic_op(addr, i2c->rx_tl, val) & 0xFFu; return 1;
            case 0x3Cu: i2c->tx_tl = atomic_op(addr, i2c->tx_tl, val) & 0xFFu; return 1;
            case 0x6Cu: i2c->enable = atomic_op(addr, i2c->enable, val) & 7u; return 1;
            case 0x7Cu: i2c->sda_hold = atomic_op(addr, i2c->sda_hold, val) & 0xFFFFFFu; return 1;
            case 0x88u: i2c->dma_cr = atomic_op(addr, i2c->dma_cr, val) & 3u; return 1;
            default: return 0;
        }
    }

    /* ADC */
    if ((normal & 0xFFFFF000u) == 0x400A0000u) {
        if (d->rp2350_reset & 1u) return 1;
        rp2350_adc_t *a = &p->adc;
        switch (normal & 0xFFFu) {
            case 0x00u: {
                uint32_t next = atomic_op(addr, a->cs, val);
                if (next & (1u << 10)) next &= ~(1u << 10); /* W1C ERR_STICKY */
                int start_once = (next & (1u << 2)) != 0;
                a->cs = next & 0x001F700Bu; /* clear START_ONCE (SC) */
                if (start_once && (a->cs & 1u) && !a->converting) {
                    a->converting = 1;
                    a->conv_remaining = 96u;
                }
                return 1;
            }
            case 0x08u: {
                uint32_t next = atomic_op(addr, a->fcs, val);
                if (val & (1u << 10)) next &= ~(1u << 10);
                if (val & (1u << 11)) next &= ~(1u << 11);
                a->fcs = next & 0x0F000C0Fu;
                return 1;
            }
            case 0x10u: a->div = atomic_op(addr, a->div, val) & 0xFFFFFFu; return 1;
            case 0x18u: a->inte = atomic_op(addr, a->inte, val) & 1u; return 1;
            case 0x1Cu: a->intf = atomic_op(addr, a->intf, val) & 1u; return 1;
            default: return 0;
        }
    }

    /* PWM */
    if ((normal & 0xFFFFF000u) == 0x400A8000u) {
        if (d->rp2350_reset & (1u << 16)) return 1;
        uint32_t off = normal & 0xFFFu;
        if (off < 0xF0u && !(off & 3u)) {
            unsigned slice = off / 20u, reg = (off % 20u) >> 2;
            rp2350_pwm_slice_t *s = &p->pwm.slice[slice];
            switch (reg) {
                case 0:
                    s->csr = atomic_op(addr, s->csr, val) & 0xFFu;
                    if (!(s->csr & 1u)) { s->div_accum = 0; s->dir_down = 0; }
                    pwm_update_outputs(s);
                    return 1;
                case 1: s->div = atomic_op(addr, s->div, val) & 0xFFFu; return 1;
                case 2: s->ctr = atomic_op(addr, s->ctr, val) & 0xFFFFu; pwm_update_outputs(s); return 1;
                case 3: s->cc = atomic_op(addr, s->cc, val); pwm_update_outputs(s); return 1;
                case 4: s->top = atomic_op(addr, s->top, val) & 0xFFFFu; return 1;
                default: return 0;
            }
        }
        switch (off) {
            case 0xF0u: {
                uint32_t cur = 0;
                for (unsigned i = 0; i < 12; ++i)
                    if (p->pwm.slice[i].csr & 1u) cur |= 1u << i;
                uint32_t next = atomic_op(addr, cur, val) & 0xFFFu;
                for (unsigned i = 0; i < 12; ++i) {
                    if (next & (1u << i)) p->pwm.slice[i].csr |= 1u;
                    else { p->pwm.slice[i].csr &= ~1u; p->pwm.slice[i].div_accum = 0; }
                }
                return 1;
            }
            case 0xF4u: p->pwm.intr &= ~(val & 0xFFFu); return 1;
            case 0xF8u: p->pwm.irq0_inte = atomic_op(addr, p->pwm.irq0_inte, val) & 0xFFFu; return 1;
            case 0xFCu: p->pwm.irq0_intf = atomic_op(addr, p->pwm.irq0_intf, val) & 0xFFFu; return 1;
            case 0x104u: p->pwm.irq1_inte = atomic_op(addr, p->pwm.irq1_inte, val) & 0xFFFu; return 1;
            case 0x108u: p->pwm.irq1_intf = atomic_op(addr, p->pwm.irq1_intf, val) & 0xFFFu; return 1;
            default: return 0;
        }
    }

    /* HSTX_CTRL & HSTX_FIFO */
    if ((normal & 0xFFFFF000u) == 0x400C0000u) {
        if (d->rp2350_reset & (1u << 3)) return 1;
        uint32_t off = normal & 0xFFFu;
        if (off == 0x00u) { p->hstx.csr = atomic_op(addr, p->hstx.csr, val); return 1; }
        if (off >= 0x04u && off <= 0x20u && !(off & 3u)) {
            uint32_t *b = &p->hstx.bit[(off - 0x04u) >> 2];
            *b = atomic_op(addr, *b, val);
            return 1;
        }
        if (off == 0x24u) { p->hstx.expand_shift = atomic_op(addr, p->hstx.expand_shift, val); return 1; }
        if (off == 0x28u) { p->hstx.expand_tmds = atomic_op(addr, p->hstx.expand_tmds, val); return 1; }
        return 0;
    }
    if ((normal & 0xFFFFF000u) == 0x50600000u) {
        if (d->rp2350_reset & (1u << 3)) return 1;
        uint32_t off = normal & 0xFFFu;
        if (off == 0x00u) {
            if (val & (1u << 10)) p->hstx.wof = 0;
            return 1;
        }
        if (off == 0x04u) {
            if (p->hstx.fifo_count < 8u) {
                p->hstx.fifo[(p->hstx.fifo_head + p->hstx.fifo_count++) & 7u] = val;
            } else {
                p->hstx.wof = 1;
            }
            return 1;
        }
        return 0;
    }

    /* TRNG */
    if ((normal & 0xFFFFF000u) == 0x400F0000u) {
        if (d->rp2350_reset & (1u << 25)) return 1;
        rp2350_trng_t *t = &p->trng;
        switch (normal & 0xFFFu) {
            case 0x100u: t->imr = atomic_op(addr, t->imr, val) & 0xFu; return 1;
            case 0x108u: t->isr &= ~(val & 0xFu); return 1;
            case 0x10Cu: t->config = atomic_op(addr, t->config, val) & 3u; return 1;
            case 0x12Cu: t->src_en = atomic_op(addr, t->src_en, val) & 1u; return 1;
            case 0x130u: t->sample_cnt = atomic_op(addr, t->sample_cnt, val); return 1;
            case 0x138u: t->debug_ctrl = atomic_op(addr, t->debug_ctrl, val) & 0xEu; return 1;
            case 0x140u: if (val & 1u) trng_reset(t); return 1;
            case 0x1BCu: t->valid = 0; t->phase = 0; return 1;
            default: return 0;
        }
    }

    /* SHA256 */
    if ((normal & 0xFFFFF000u) == 0x400F8000u) {
        if (d->rp2350_reset & (1u << 17)) return 1;
        rp2350_sha256_t *s = &p->sha256;
        uint32_t off = normal & 0xFFFu;
        if (off == 0x00u) {
            uint32_t next = atomic_op(addr, s->csr, val);
            s->csr = next & 0x1300u; /* BSWAP (bit 12), DMA_SIZE (bits 9:8) */
            if (next & 1u) { /* START */
                memcpy(s->state, sha256_init_h, sizeof(sha256_init_h));
                s->word_idx = 0;
                s->sum_valid = 0;
                s->wdata_rdy = 1;
                s->busy_cycles = 0;
            }
            return 1;
        }
        if (off == 0x04u) {
            if (s->wdata_rdy && s->word_idx < 16u) {
                s->block[s->word_idx++] = (s->csr & (1u << 12)) ? bswap32(val) : val;
                if (s->word_idx == 16u) {
                    sha256_compress(s);
                    s->word_idx = 0;
                    s->wdata_rdy = 0;
                    s->sum_valid = 0;
                    s->busy_cycles = 57u;
                }
            }
            return 1;
        }
        return 0;
    }

    return 0;
}
