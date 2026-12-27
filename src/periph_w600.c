/* SPDX-License-Identifier: MIT */
#include "cortex_emu_internal.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t src, dst, src_wrap, dst_wrap, wrap_size, chnl_ctrl, mode, ctrl, status;
    uint32_t current_src, current_dst;
} w600_dma_ch_t;

typedef struct {
    uint32_t data, data_en, dir, pullen, afsel, afs1, afs0;
    uint32_t is, ibe, iev, ie, ris, ext_in;
} w600_gpio_t;

typedef struct {
    uint32_t lc, fc, dma, fifo, baud, imask, isrc;
    uint8_t rx_buf[32];
    uint32_t rx_head, rx_tail;
} w600_uart_t;

struct w600_state {
    /* Clock & Reset (0x40000700) */
    uint32_t clk_mask, clk_soft_mask, clk_bbp_ctrl, clk_rst_ctl, clk_div_ctl, clk_i2s_ctl;

    /* PMU & RTC (0x40000600) */
    uint32_t pmu_ps_cr, pmu_timer0, pmu_timer1, pmu_rtc_ctrl1, pmu_rtc_ctrl2;
    uint32_t pmu_int_src, pmu_int_mask, pmu_wlan_stts;

    /* DMA (0x40000400) */
    uint32_t dma_int_mask, dma_int_src, dma_chnl_sel;
    w600_dma_ch_t dma[8];
    uint32_t dma_pending;
    uint64_t dma_ticks;

    /* QSPI Flash Controller (0x40002000) */
    uint32_t qspi_cmd, qspi_start, qspi_cfg;
    uint8_t qspi_buf[256];
    uint32_t rsa_b[64], rsa_m[64], rsa_d[64], rsa_con, rsa_mc, rsa_n;
    uint8_t flash_sr1, flash_sr2, flash_wren;

    /* Crypto Engine (0x40003200) */
    uint32_t crypto_src, crypto_dst, crypto_cfg, crypto_ctrl, crypto_sts;
    uint32_t crypto_key[6], crypto_iv0[2], crypto_iv1[2];
    uint32_t crypto_dig[5], crypto_rng;
    uint32_t crypto_pending_cycles;

    /* I2C (0x40010000) */
    uint32_t i2c_prer_lo, i2c_prer_hi, i2c_ctrl, i2c_txr, i2c_cr, i2c_sr;

    /* SD_ADC (0x40010200) */
    uint32_t adc_result, adc_config;

    /* LSPI (0x40010400) */
    uint32_t spi_chcfg, spi_spicfg, spi_clkcfg, spi_modecfg;
    uint32_t spi_imask, spi_isrc, spi_status, spi_timeout, spi_translen, spi_slvlen;
    uint32_t spi_rxdata;

    /* UART0 (0x40010800), UART1 (0x40010A00), UART2 (0x40011C00) */
    w600_uart_t uart[3];

    /* GPIOA (0x40010C00) & GPIOB (0x40011200) */
    w600_gpio_t gpio[2];

    /* Timers 0..5 (0x40010E00) */
    uint32_t tmr_cfg, tmr_csr;
    uint32_t tmr_prd[6], tmr_cnt[6], tmr_acc[6];

    /* Watchdog (0x40011000) */
    uint32_t wdg_load, wdg_cur, wdg_ctrl, wdg_int_src, wdg_lock, wdg_acc;

    /* PWM 5-ch (0x40011800) */
    uint32_t pwm[15];

    /* Wi-Fi Memory Manager (0x40000800) */
    uint32_t mem_txbuf_base, mem_rxbuf_base, mem_buf_num, mem_buf_size, mem_aggr_cfg, mem_buf_en;

    /* Baseband Processor BBP (0x40000A00..0x40000BFF) */
    uint32_t bbp_regs[64];
    uint32_t bbp_ctrl[4];
    uint32_t iq_words[1024], iq_seed, iq_ticks, iq_filled;

    /* 802.11 b/g/n MAC & Security Engine (0x40001400..0x40001EFF) */
    uint32_t mac_regs[64];
    uint32_t mac_sec_ram[432];
    uint32_t mac_dma_regs[16];
    uint64_t mac_tsf_us;
    uint32_t mac_tsf_acc;
    uint32_t mac_tx_count, mac_rx_count;

    /* 2.4 GHz RF Transceiver SPI (0x40011400..0x4001140F) */
    uint32_t rf_spi_cfg_sts, rf_spi_txdata, rf_spi_rxdata;
    uint32_t rf_spi_busy_cycles;
    uint16_t rf_regs[32];
};

static struct w600_state *w600_ensure(cortex_emu_t *emu) {
    if (!emu->w600) {
        emu->w600 = (struct w600_state *)calloc(1, sizeof(struct w600_state));
        if (emu->w600) emu_w600_reset(emu);
    }
    return emu->w600;
}

uint32_t w600_cpu_div(const cortex_emu_t *emu) {
    if (!emu || !emu->w600) return 4u;
    uint32_t d = emu->w600->clk_div_ctl & 0xfu;
    return d ? d : 4u;
}

void emu_w600_free(cortex_emu_t *emu) {
    if (emu && emu->w600) {
        free(emu->w600);
        emu->w600 = NULL;
    }
}

void emu_w600_reset(cortex_emu_t *emu) {
    if (!emu) return;
    if (!emu->w600) {
        emu->w600 = (struct w600_state *)calloc(1, sizeof(struct w600_state));
        if (!emu->w600) return;
    } else {
        memset(emu->w600, 0, sizeof(struct w600_state));
    }
    struct w600_state *s = emu->w600;
    s->clk_mask = 0x00007fffu;
    s->clk_soft_mask = 0x0000007eu;
    s->clk_rst_ctl = 0x01ffffffu;
    s->clk_div_ctl = 0x00020114u; /* CPU_DIV=4 (40 MHz), WLAN_DIV=1 (APB=40 MHz) */
    s->pmu_ps_cr = 0x00000002u;
    s->pmu_rtc_ctrl1 = 0x66a00001u;
    s->pmu_wlan_stts = 0x000003e4u;
    s->dma_int_mask = 0x0000ffffu;
    s->mem_buf_num = 0x00001906u;
    s->mem_buf_size = 0x06600660u;
    s->mem_aggr_cfg = 0x0000000au;
    s->bbp_regs[0] = 0x58505000u;
    s->bbp_regs[1] = 0x64707059u;
    s->bbp_regs[2] = 0x35000d49u;
    s->bbp_regs[3] = 0x03b0153du;
    s->bbp_ctrl[0] = 0x00040200u;
    s->bbp_ctrl[1] = 0x01ffe000u;
    s->bbp_ctrl[2] = 0x05ffe000u;
    s->mac_regs[0] = 0x004c0800u;        /* 0x40001400 */
    s->mac_regs[0x68 >> 2] = 0x00500001u;/* 0x40001468 MAC_RX_CTRL */
    s->mac_regs[0x94 >> 2] = 0x000000ffu;/* 0x40001494 MAC_INT_MASK */
    s->rf_spi_cfg_sts = 0x00010009u;
    {
        static const uint16_t rf_init[22] = {
            0x0502,0x39f3,0x12db,0x0e40,0x5171,0x72ae,0x0003,0x0162,
            0x0446,0x807f,0x410a,0x818c,0xce54,0xf975,0x7a35,0xa4cd,
            0x2487,0xf29b,0x9007,0x6466,0x1924,0xeb4f
        };
        for (int i = 0; i < 22; i++) s->rf_regs[i] = rf_init[i];
        for (int i = 22; i < 32; i++) s->rf_regs[i] = 0x0502u;
    }
    s->qspi_cfg = 0x0000000cu;
    s->flash_sr2 = 0x02u; /* QE bit */
    s->i2c_prer_lo = 0xffu;
    s->i2c_prer_hi = 0xffu;
    s->i2c_ctrl = 0x40u;
    s->adc_result = 8192u;
    s->spi_spicfg = 0x04u;
    s->uart[0].lc = 0xc3u;
    s->gpio[0].data_en = 0x0000ffffu;
    s->gpio[0].pullen = 0x0000ffffu;
    s->gpio[1].data_en = 0xffffffffu;
    s->gpio[1].pullen = 0xffffffffu;
    s->tmr_cfg = 39u;
    s->wdg_load = 0xffffffffu;
    s->wdg_cur = 0xffffffffu;
    s->crypto_rng = 0x57363030u;
    /* W600 Cortex-M3 r2p1: CPUID=0x412fc231, DWT_CTRL.NOCYCCNT=1 (0x4f000000) */
    emu->dwt_control = 0x4f000000u;
}

static void w600_raise_irq(cortex_emu_t *emu, int irqn) {
    if (irqn >= 0 && irqn < 64) emu_set_pending_exception(emu, 16 + irqn);
}

/* ── Minimal FIPS-197 AES-128 (encrypt & decrypt) ──────────────────── */
static const uint8_t aes_sbox[256] = {
    0x63,0x7c,0x77,0x7b,0xf2,0x6b,0x6f,0xc5,0x30,0x01,0x67,0x2b,0xfe,0xd7,0xab,0x76,
    0xca,0x82,0xc9,0x7d,0xfa,0x59,0x47,0xf0,0xad,0xd4,0xa2,0xaf,0x9c,0xa4,0x72,0xc0,
    0xb7,0xfd,0x93,0x26,0x36,0x3f,0xf7,0xcc,0x34,0xa5,0xe5,0xf1,0x71,0xd8,0x31,0x15,
    0x04,0xc7,0x23,0xc3,0x18,0x96,0x05,0x9a,0x07,0x12,0x80,0xe2,0xeb,0x27,0xb2,0x75,
    0x09,0x83,0x2c,0x1a,0x1b,0x6e,0x5a,0xa0,0x52,0x3b,0xd6,0xb3,0x29,0xe3,0x2f,0x84,
    0x53,0xd1,0x00,0xed,0x20,0xfc,0xb1,0x5b,0x6a,0xcb,0xbe,0x39,0x4a,0x4c,0x58,0xcf,
    0xd0,0xef,0xaa,0xfb,0x43,0x4d,0x33,0x85,0x45,0xf9,0x02,0x7f,0x50,0x3c,0x9f,0xa8,
    0x51,0xa3,0x40,0x8f,0x92,0x9d,0x38,0xf5,0xbc,0xb6,0xda,0x21,0x10,0xff,0xf3,0xd2,
    0xcd,0x0c,0x13,0xec,0x5f,0x97,0x44,0x17,0xc4,0xa7,0x7e,0x3d,0x64,0x5d,0x19,0x73,
    0x60,0x81,0x4f,0xdc,0x22,0x2a,0x90,0x88,0x46,0xee,0xb8,0x14,0xde,0x5e,0x0b,0xdb,
    0xe0,0x32,0x3a,0x0a,0x49,0x06,0x24,0x5c,0xc2,0xd3,0xac,0x62,0x91,0x95,0xe4,0x79,
    0xe7,0xc8,0x37,0x6d,0x8d,0xd5,0x4e,0xa9,0x6c,0x56,0xf4,0xea,0x65,0x7a,0xae,0x08,
    0xba,0x78,0x25,0x2e,0x1c,0xa6,0xb4,0xc6,0xe8,0xdd,0x74,0x1f,0x4b,0xbd,0x8b,0x8a,
    0x70,0x3e,0xb5,0x66,0x48,0x03,0xf6,0x0e,0x61,0x35,0x57,0xb9,0x86,0xc1,0x1d,0x9e,
    0xe1,0xf8,0x98,0x11,0x69,0xd9,0x8e,0x94,0x9b,0x1e,0x87,0xe9,0xce,0x55,0x28,0xdf,
    0x8c,0xa1,0x89,0x0d,0xbf,0xe6,0x42,0x68,0x41,0x99,0x2d,0x0f,0xb0,0x54,0xbb,0x16
};

static const uint8_t aes_rsbox[256] = {
    0x52,0x09,0x6a,0xd5,0x30,0x36,0xa5,0x38,0xbf,0x40,0xa3,0x9e,0x81,0xf3,0xd7,0xfb,
    0x7c,0xe3,0x39,0x82,0x9b,0x2f,0xff,0x87,0x34,0x8e,0x43,0x44,0xc4,0xde,0xe9,0xcb,
    0x54,0x7b,0x94,0x32,0xa6,0xc2,0x23,0x3d,0xee,0x4c,0x95,0x0b,0x42,0xfa,0xc3,0x4e,
    0x08,0x2e,0xa1,0x66,0x28,0xd9,0x24,0xb2,0x76,0x5b,0xa2,0x49,0x6d,0x8b,0xd1,0x25,
    0x72,0xf8,0xf6,0x64,0x86,0x68,0x98,0x16,0xd4,0xa4,0x5c,0xcc,0x5d,0x65,0xb6,0x92,
    0x6c,0x70,0x48,0x50,0xfd,0xed,0xb9,0xda,0x5e,0x15,0x46,0x57,0xa7,0x8d,0x9d,0x84,
    0x90,0xd8,0xab,0x00,0x8c,0xbc,0xd3,0x0a,0xf7,0xe4,0x58,0x05,0xb8,0xb3,0x45,0x06,
    0xd0,0x2c,0x1e,0x8f,0xca,0x3f,0x0f,0x02,0xc1,0xaf,0xbd,0x03,0x01,0x13,0x8a,0x6b,
    0x3a,0x91,0x11,0x41,0x4f,0x67,0xdc,0xea,0x97,0xf2,0xcf,0xce,0xf0,0xb4,0xe6,0x73,
    0x96,0xac,0x74,0x22,0xe7,0xad,0x35,0x85,0xe2,0xf9,0x37,0xe8,0x1c,0x75,0xdf,0x6e,
    0x47,0xf1,0x1a,0x71,0x1d,0x29,0xc5,0x89,0x6f,0xb7,0x62,0x0e,0xaa,0x18,0xbe,0x1b,
    0xfc,0x56,0x3e,0x4b,0xc6,0xd2,0x79,0x20,0x9a,0xdb,0xc0,0xfe,0x78,0xcd,0x5a,0xf4,
    0x1f,0xdd,0xa8,0x33,0x88,0x07,0xc7,0x31,0xb1,0x12,0x10,0x59,0x27,0x80,0xec,0x5f,
    0x60,0x51,0x7f,0xa9,0x19,0xb5,0x4a,0x0d,0x2d,0xe5,0x7a,0x9f,0x93,0xc9,0x9c,0xef,
    0xa0,0xe0,0x3b,0x4d,0xae,0x2a,0xf5,0xb0,0xc8,0xeb,0xbb,0x3c,0x83,0x53,0x99,0x61,
    0x17,0x2b,0x04,0x7e,0xba,0x77,0xd6,0x26,0xe1,0x69,0x14,0x63,0x55,0x21,0x0c,0x7d
};

static uint8_t gmul(uint8_t a, uint8_t b) {
    uint8_t p = 0;
    for (int i = 0; i < 8; i++) {
        if (b & 1u) p ^= a;
        uint8_t hi = a & 0x80u;
        a <<= 1;
        if (hi) a ^= 0x1bu;
        b >>= 1;
    }
    return p;
}

static void aes128_expand(const uint8_t key[16], uint8_t rk[176]) {
    static const uint8_t rcon[10] = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};
    memcpy(rk, key, 16);
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = {rk[i-4], rk[i-3], rk[i-2], rk[i-1]};
        if ((i & 15) == 0) {
            uint8_t tmp = t[0];
            t[0] = aes_sbox[t[1]] ^ rcon[i / 16 - 1];
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[tmp];
        }
        for (int j = 0; j < 4; j++) rk[i + j] = rk[i - 16 + j] ^ t[j];
    }
}

static void aes128_enc_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]) {
    uint8_t st[16];
    for (int i = 0; i < 16; i++) st[i] = in[i] ^ rk[i];
    for (int r = 1; r <= 10; r++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) st[i] = aes_sbox[st[i]];
        t[0]=st[0]; t[1]=st[5]; t[2]=st[10]; t[3]=st[15];
        t[4]=st[4]; t[5]=st[9]; t[6]=st[14]; t[7]=st[3];
        t[8]=st[8]; t[9]=st[13]; t[10]=st[2]; t[11]=st[7];
        t[12]=st[12]; t[13]=st[1]; t[14]=st[6]; t[15]=st[11];
        if (r < 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = t + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                st[c*4+0] = gmul(a0,2) ^ gmul(a1,3) ^ a2 ^ a3;
                st[c*4+1] = a0 ^ gmul(a1,2) ^ gmul(a2,3) ^ a3;
                st[c*4+2] = a0 ^ a1 ^ gmul(a2,2) ^ gmul(a3,3);
                st[c*4+3] = gmul(a0,3) ^ a1 ^ a2 ^ gmul(a3,2);
            }
        } else {
            memcpy(st, t, 16);
        }
        for (int i = 0; i < 16; i++) st[i] ^= rk[r * 16 + i];
    }
    memcpy(out, st, 16);
}

static void aes128_dec_block(const uint8_t rk[176], const uint8_t in[16], uint8_t out[16]) {
    uint8_t st[16];
    for (int i = 0; i < 16; i++) st[i] = in[i] ^ rk[160 + i];
    for (int r = 9; r >= 0; r--) {
        uint8_t t[16];
        t[0]=st[0]; t[5]=st[1]; t[10]=st[2]; t[15]=st[3];
        t[4]=st[4]; t[9]=st[5]; t[14]=st[6]; t[3]=st[7];
        t[8]=st[8]; t[13]=st[9]; t[2]=st[10]; t[7]=st[11];
        t[12]=st[12]; t[1]=st[13]; t[6]=st[14]; t[11]=st[15];
        for (int i = 0; i < 16; i++) st[i] = aes_rsbox[t[i]] ^ rk[r * 16 + i];
        if (r > 0) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = st + c * 4;
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                t[c*4+0] = gmul(a0,14) ^ gmul(a1,11) ^ gmul(a2,13) ^ gmul(a3,9);
                t[c*4+1] = gmul(a0,9) ^ gmul(a1,14) ^ gmul(a2,11) ^ gmul(a3,13);
                t[c*4+2] = gmul(a0,13) ^ gmul(a1,9) ^ gmul(a2,14) ^ gmul(a3,11);
                t[c*4+3] = gmul(a0,11) ^ gmul(a1,13) ^ gmul(a2,9) ^ gmul(a3,14);
            }
            memcpy(st, t, 16);
        }
    }
    memcpy(out, st, 16);
}

/* ── SHA-1 & MD5 64-byte compression blocks ────────────────────────── */
static inline uint32_t rol32(uint32_t v, unsigned n) { return (v << n) | (v >> (32u - n)); }

static void sha1_compress(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = ((uint32_t)block[i*4] << 24) | ((uint32_t)block[i*4+1] << 16) |
               ((uint32_t)block[i*4+2] << 8) | (uint32_t)block[i*4+3];
    }
    for (int i = 16; i < 80; i++) w[i] = rol32(w[i-3] ^ w[i-8] ^ w[i-14] ^ w[i-16], 1);
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) { f = (b & c) | ((~b) & d); k = 0x5A827999u; }
        else if (i < 40) { f = b ^ c ^ d; k = 0x6ED9EBA1u; }
        else if (i < 60) { f = (b & c) | (b & d) | (c & d); k = 0x8F1BBCDCu; }
        else { f = b ^ c ^ d; k = 0xCA62C1D6u; }
        uint32_t tmp = rol32(a, 5) + f + e + k + w[i];
        e = d; d = c; c = rol32(b, 30); b = a; a = tmp;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d; state[4] += e;
}

static void md5_compress(uint32_t state[4], const uint8_t block[64]) {
    static const uint32_t k[64] = {
        0xd76aa478,0xe8c7b756,0x242070db,0xc1bdceee,0xf57c0faf,0x4787c62a,0xa8304613,0xfd469501,
        0x698098d8,0x8b44f7af,0xffff5bb1,0x895cd7be,0x6b901122,0xfd987193,0xa679438e,0x49b40821,
        0xf61e2562,0xc040b340,0x265e5a51,0xe9b6c7aa,0xd62f105d,0x02441453,0xd8a1e681,0xe7d3fbc8,
        0x21e1cde6,0xc33707d6,0xf4d50d87,0x455a14ed,0xa9e3e905,0xfcefa3f8,0x676f02d9,0x8d2a4c8a,
        0xfffa3942,0x8771f681,0x6d9d6122,0xfde5380c,0xa4beea44,0x4bdecfa9,0xf6bb4b60,0xbebfbc70,
        0x289b7ec6,0xeaa127fa,0xd4ef3085,0x04881d05,0xd9d4d039,0xe6db99e5,0x1fa27cf8,0xc4ac5665,
        0xf4292244,0x432aff97,0xab9423a7,0xfc93a039,0x655b59c3,0x8f0ccc92,0xffeff47d,0x85845dd1,
        0x6fa87e4f,0xfe2ce6e0,0xa3014314,0x4e0811a1,0xf7537e82,0xbd3af235,0x2ad7d2bb,0xeb86d391
    };
    static const uint8_t r[64] = {
        7,12,17,22,7,12,17,22,7,12,17,22,7,12,17,22,
        5,9,14,20,5,9,14,20,5,9,14,20,5,9,14,20,
        4,11,16,23,4,11,16,23,4,11,16,23,4,11,16,23,
        6,10,15,21,6,10,15,21,6,10,15,21,6,10,15,21
    };
    uint32_t m[16];
    for (int i = 0; i < 16; i++) {
        m[i] = (uint32_t)block[i*4] | ((uint32_t)block[i*4+1] << 8) |
               ((uint32_t)block[i*4+2] << 16) | ((uint32_t)block[i*4+3] << 24);
    }
    uint32_t a = state[0], b = state[1], c = state[2], d = state[3];
    for (int i = 0; i < 64; i++) {
        uint32_t f, g;
        if (i < 16) { f = (b & c) | ((~b) & d); g = (uint32_t)i; }
        else if (i < 32) { f = (d & b) | ((~d) & c); g = (uint32_t)((5*i + 1) & 15); }
        else if (i < 48) { f = b ^ c ^ d; g = (uint32_t)((3*i + 5) & 15); }
        else { f = c ^ (b | (~d)); g = (uint32_t)((7*i) & 15); }
        uint32_t tmp = d;
        d = c; c = b; b = b + rol32(a + f + k[i] + m[g], r[i]); a = tmp;
    }
    state[0] += a; state[1] += b; state[2] += c; state[3] += d;
}

static uint32_t bit_reflect(uint32_t v, int bits) {
    uint32_t out = 0;
    for (int i = 0; i < bits; i++) {
        if (v & (1u << i)) out |= (1u << (bits - 1 - i));
    }
    return out;
}

static void w600_run_crypto(cortex_emu_t *emu, struct w600_state *s) {
    uint32_t cfg = s->crypto_cfg;
    uint32_t method = (cfg >> 16) & 0x7u;
    uint32_t len = cfg & 0xffffu;
    uint32_t dec = (cfg >> 20) & 1u;
    uint32_t mode = (cfg >> 21) & 3u;

    if (method == 6u) { /* CRC */
        uint32_t crc_type = (cfg >> 21) & 3u;
        uint32_t crc_mode = (cfg >> 23) & 3u;
        int width = (crc_type == 0) ? 8 : (crc_type == 3 ? 32 : 16);
        uint32_t poly = (crc_type == 0) ? 0x07u : (crc_type == 1 ? 0x8005u : (crc_type == 2 ? 0x1021u : 0x04C11DB7u));
        uint32_t mask = (width == 32) ? 0xffffffffu : ((1u << width) - 1u);
        uint32_t top = 1u << (width - 1);
        uint32_t crc = s->crypto_dig[4] & mask;
        for (uint32_t i = 0; i < len; i++) {
            uint8_t b = cortex_emu_read8(emu, s->crypto_src + i);
            if (crc_mode & 2u) b = (uint8_t)bit_reflect(b, 8);
            crc ^= ((uint32_t)b << (width - 8));
            for (int bit = 0; bit < 8; bit++) {
                if (crc & top) crc = ((crc << 1) ^ poly) & mask;
                else crc = (crc << 1) & mask;
            }
        }
        if (crc_mode & 1u) crc = bit_reflect(crc, width);
        s->crypto_dig[4] = crc & mask;
        s->crypto_pending_cycles = 64u;
    } else if (method == 2u) { /* SHA-1 */
        uint8_t blk[64];
        for (uint32_t off = 0; off + 64u <= len; off += 64u) {
            for (int i = 0; i < 64; i++) blk[i] = cortex_emu_read8(emu, s->crypto_src + off + (uint32_t)i);
            sha1_compress(s->crypto_dig, blk);
        }
        s->crypto_pending_cycles = 260u;
    } else if (method == 7u) { /* MD5 */
        uint8_t blk[64];
        for (uint32_t off = 0; off + 64u <= len; off += 64u) {
            for (int i = 0; i < 64; i++) blk[i] = cortex_emu_read8(emu, s->crypto_src + off + (uint32_t)i);
            md5_compress(s->crypto_dig, blk);
        }
        s->crypto_pending_cycles = 220u;
    } else if (method == 3u) { /* AES-128 */
        uint8_t key[16], rk[176], iv[16];
        for (int i = 0; i < 4; i++) {
            key[i*4+0] = (uint8_t)(s->crypto_key[i] & 0xffu);
            key[i*4+1] = (uint8_t)((s->crypto_key[i] >> 8) & 0xffu);
            key[i*4+2] = (uint8_t)((s->crypto_key[i] >> 16) & 0xffu);
            key[i*4+3] = (uint8_t)((s->crypto_key[i] >> 24) & 0xffu);
        }
        for (int i = 0; i < 2; i++) {
            iv[i*4+0] = (uint8_t)(s->crypto_iv0[i] & 0xffu);
            iv[i*4+1] = (uint8_t)((s->crypto_iv0[i] >> 8) & 0xffu);
            iv[i*4+2] = (uint8_t)((s->crypto_iv0[i] >> 16) & 0xffu);
            iv[i*4+3] = (uint8_t)((s->crypto_iv0[i] >> 24) & 0xffu);
            iv[8+i*4+0] = (uint8_t)(s->crypto_iv1[i] & 0xffu);
            iv[8+i*4+1] = (uint8_t)((s->crypto_iv1[i] >> 8) & 0xffu);
            iv[8+i*4+2] = (uint8_t)((s->crypto_iv1[i] >> 16) & 0xffu);
            iv[8+i*4+3] = (uint8_t)((s->crypto_iv1[i] >> 24) & 0xffu);
        }
        aes128_expand(key, rk);
        for (uint32_t off = 0; off + 16u <= len; off += 16u) {
            uint8_t in[16], out[16], tmp[16];
            for (int i = 0; i < 16; i++) in[i] = cortex_emu_read8(emu, s->crypto_src + off + (uint32_t)i);
            if (mode == 0u) { /* ECB */
                if (!dec) aes128_enc_block(rk, in, out);
                else aes128_dec_block(rk, in, out);
            } else if (mode == 1u) { /* CBC */
                if (!dec) {
                    for (int i = 0; i < 16; i++) tmp[i] = in[i] ^ iv[i];
                    aes128_enc_block(rk, tmp, out);
                    memcpy(iv, out, 16);
                } else {
                    aes128_dec_block(rk, in, tmp);
                    for (int i = 0; i < 16; i++) out[i] = tmp[i] ^ iv[i];
                    memcpy(iv, in, 16);
                }
            } else { /* CTR */
                aes128_enc_block(rk, iv, tmp);
                for (int i = 0; i < 16; i++) out[i] = in[i] ^ tmp[i];
                for (int i = 15; i >= 0; i--) { if (++iv[i]) break; }
            }
            for (int i = 0; i < 16; i++) cortex_emu_write8(emu, s->crypto_dst + off + (uint32_t)i, out[i]);
        }
        s->crypto_pending_cycles = 80u;
    } else {
        s->crypto_pending_cycles = 32u;
    }
    s->crypto_sts |= 0x10000u;
    w600_raise_irq(emu, 39);
}

static void w600_run_qspi(cortex_emu_t *emu, struct w600_state *s, uint32_t start_val) {
    uint8_t opcode = (uint8_t)(s->qspi_cmd & 0xffu);
    uint32_t flash_off = (start_val >> 8) & 0xfffffu;
    uint32_t xfer_len = ((s->qspi_cmd >> 16) & 0xffu) + 1u;
    if (opcode == 0x9fu) { /* RDID: Puya P25Q80H 1 MiB */
        s->qspi_buf[0] = 0x85; s->qspi_buf[1] = 0x60; s->qspi_buf[2] = 0x14; s->qspi_buf[3] = 0x00;
    } else if (opcode == 0x06u) {
        s->flash_wren = 1u;
    } else if (opcode == 0x05u) {
        s->qspi_buf[0] = s->flash_sr1; s->qspi_buf[1] = 0; s->qspi_buf[2] = 0; s->qspi_buf[3] = 0;
    } else if (opcode == 0x35u) {
        s->qspi_buf[0] = s->flash_sr2; s->qspi_buf[1] = 0; s->qspi_buf[2] = 0; s->qspi_buf[3] = 0;
    } else if (opcode == 0x01u && s->flash_wren) {
        s->flash_sr1 = s->qspi_buf[0]; s->flash_sr2 = s->qspi_buf[1]; s->flash_wren = 0u;
    } else if (opcode == 0x20u && s->flash_wren) { /* 4 KiB sector erase */
        uint32_t sec = flash_off & ~0xfffu;
        if (emu->flash_ptr && sec + 4096u <= emu->flash_size) memset(emu->flash_ptr + sec, 0xff, 4096u);
        s->flash_wren = 0u;
    } else if (opcode == 0x02u && s->flash_wren) { /* Page program */
        if (emu->flash_ptr && flash_off + xfer_len <= emu->flash_size) {
            for (uint32_t i = 0; i < xfer_len; i++) emu->flash_ptr[flash_off + i] &= s->qspi_buf[i];
        }
        s->flash_wren = 0u;
    }
    s->qspi_start = start_val & ~0x10000000u;
}

/* BBP receive capture, factory RX sequence only. Synthetic offset-binary
 * samples exercise the two 10-bit lanes without pretending to model RF.
 * The live aperture follows the write head, then holds the last word.
 * Freezing exposes the addressed words. Time is in 160 MHz source ticks. */
static int w600_iq_state(uint32_t value, uint32_t expected) {
    /* The default pattern and individual clears of bits 13..24 all
     * reached the same terminal word. Other selectors are unqualified. */
    if (value == (expected | 0x80000000u)) return 1;
    uint32_t changed = value ^ expected;
    return !(changed & ~0x01ffe000u) && !(changed & (changed - 1u));
}

static int w600_iq_live(const struct w600_state *s) {
    return w600_iq_state(s->bbp_ctrl[2], 0x11ffe000u);
}

static void w600_iq_advance(struct w600_state *s, uint64_t ticks) {
    uint32_t div = (s->clk_div_ctl >> 4) & 15u;
    uint32_t limit = 4096u * (div ? div : 1u);
    uint64_t next = s->iq_ticks + ticks;
    s->iq_ticks = next < limit ? (uint32_t)next : limit;
    /* An early freeze preserves the preceding acquisition's unwritten tail. */
    uint32_t head = s->iq_ticks / (4u * (div ? div : 1u));
    while (s->iq_filled <= head && s->iq_filled < 1024u) {
        s->iq_seed = s->iq_seed * 1664525u + 1013904223u;
        s->iq_words[s->iq_filled++] = s->iq_seed >> 12;
    }
}

static uint32_t w600_iq_read(const struct w600_state *s, uint32_t addr) {
    if (w600_iq_live(s)) {
        uint32_t div = (s->clk_div_ctl >> 4) & 15u;
        uint32_t i = s->iq_ticks / (4u * (div ? div : 1u));
        return s->iq_words[i < 1024u ? i : 1023u];
    }
    return w600_iq_state(s->bbp_ctrl[2], 0x15ffe000u) ? s->iq_words[(addr - 0x4001c000u) >> 2] : 0u;
}

static void w600_iq_control(struct w600_state *s, uint32_t val) {
    if (w600_iq_state(val, 0x11ffe000u) && !w600_iq_live(s)) {
        s->iq_ticks = 0;
        s->iq_filled = 0;
        w600_iq_advance(s, 0);
    }
}

static uint32_t w600_dma_next(uint32_t addr, uint32_t flags, uint32_t step,
                              uint32_t base, uint32_t size) {
    if (!(flags & 1u)) return addr;
    addr += step;
    return (flags & 2u) && size && addr == base + size ? base : addr;
}

static void w600_dma_finish(cortex_emu_t *emu, struct w600_state *s, unsigned ch) {
    s->dma[ch].chnl_ctrl = 0;
    s->dma_pending &= ~(1u << ch);
    s->dma_int_src |= 3u << (ch * 2);
    if (!(s->dma_int_mask & (3u << (ch * 2)))) {
        w600_raise_irq(emu, ch < 4 ? (13 + ch) : 17);
    }
}

static void w600_dma_beat(cortex_emu_t *emu, struct w600_state *s, unsigned ch) {
    w600_dma_ch_t *d = &s->dma[ch];
    uint32_t width = (d->ctrl >> 5) & 3u;
    uint32_t step = width == 2 ? 4u : width == 1 ? 2u : 1u;
    uint32_t src = d->current_src, dst = d->current_dst;
    if (step == 4u) cortex_emu_write32(emu, dst, cortex_emu_read32(emu, src));
    else if (step == 2u) cortex_emu_write16(emu, dst, cortex_emu_read16(emu, src));
    else cortex_emu_write8(emu, dst, cortex_emu_read8(emu, src));
    d->current_src = w600_dma_next(src, d->ctrl >> 1, step, d->src_wrap, d->wrap_size & 0xffffu);
    d->current_dst = w600_dma_next(dst, d->ctrl >> 3, step, d->dst_wrap, d->wrap_size >> 16);
    d->status += step;
    s->dma_int_src |= 1u << (ch * 2);
    uint32_t len = (d->ctrl >> 8) & 0xffffu;
    if (d->ctrl & 1u) {
        /* Reload keeps advancing addresses, independently of wrap. Do not
         * synthesize out-of-range bus accesses after the observed loss of
         * source wrap at counter rollover. Stop this unqualified case. */
        if (d->status >= 65536u && (d->ctrl & 6u) == 6u) {
            w600_dma_finish(emu, s, ch);
            return;
        }
        d->status &= 0xffffu;
        if (len && !(d->status % len)) s->dma_int_src |= 2u << (ch * 2);
    } else if (d->status >= len) {
        w600_dma_finish(emu, s, ch);
    }
}

static void w600_run_dma(cortex_emu_t *emu, struct w600_state *s, unsigned ch) {
    w600_dma_ch_t *d = &s->dma[ch];
    d->current_src = d->src;
    d->current_dst = d->dst;
    d->status = 0;
    if (!(d->ctrl & 0xffff00u)) {
        w600_dma_finish(emu, s, ch);
        return;
    }
    /* Schedule wrapped word transfers and reload on the peripheral clock.
     * Keep the established immediate behavior for ordinary one-shot copies. */
    if ((d->ctrl & 1u) || ((d->ctrl & 0x60u) == 0x40u && (d->ctrl & 0x14u))) {
        if (!s->dma_pending) s->dma_ticks = 0;
        s->dma_pending |= 1u << ch;
        return;
    }
    int live = ch == 0 && (d->ctrl & 0xe0u) == 0xc0u && w600_iq_live(s) &&
               d->src >= 0x4001c000u && d->src < 0x4001d000u;
    /* Fixed-source DMA0, four words per burst. The APB divider follows
     * WLAN in the measured configurations. Each group samples four
     * positions two apart, then skips ahead during bus turnaround. */
    static const uint8_t first[] = {0, 9, 5, 4, 3, 3, 3, 3};
    static const uint8_t stride[] = {0, 15, 12, 11, 10, 10, 10, 9};
    unsigned div = (s->clk_div_ctl >> 4) & 15u;
    int grouped = live && d->ctrl == 0x1000c8u && d->src == 0x4001c000u &&
                  div >= 1 && div <= 7 && ((s->clk_div_ctl >> 8) & 15u) == div * 2;
    if (live) w600_iq_advance(s, grouped ? 4u * div * first[div] : 44u);
    uint32_t limit = (d->ctrl >> 8) & 0xffffu;
    while ((d->chnl_ctrl & 1u) && limit--) {
        w600_dma_beat(emu, s, ch);
        if (grouped) {
            unsigned step = d->status % 16u ? 2u : stride[div] - 6u;
            w600_iq_advance(s, 4u * div * step);
        } else if (live) {
            w600_iq_advance(s, 15u);
        }
    }
}

/* Measured RX arbitration at CPU /2 and WLAN /1. A four-word read
 * samples every two ADC positions within the burst. The other channel
 * writes the freeze/rearm pattern between bursts. */
static void w600_dma_tick(cortex_emu_t *emu, struct w600_state *s, uint64_t ticks) {
    s->dma_ticks += ticks;
    while (s->dma_pending) {
        uint32_t mask = s->dma_pending;
        int paired = mask == 3u && s->dma[0].src == 0x4001c000u && s->dma[1].dst == 0x40000b08u;
        int four = paired && (s->dma[0].ctrl & s->dma[1].ctrl & 0x80u);
        int mixed = paired && !(s->dma[0].ctrl & 0x80u) && (s->dma[1].ctrl & 0x80u);
        uint32_t cost = four ? 120u : paired ? 52u : 30u;
        if (mixed) cost = s->dma[0].status % 12u == 8u ? 90u : 91u;
        if (s->dma_ticks < cost) return;
        s->dma_ticks -= cost;
        /* Alignment from the wrapped eight-KiB transfer. The pulse occurs
         * after the read, leaving indices 1 (single) or 7 (burst) next. */
        uint32_t tail = four || mixed ? 28u : paired ? 4u : 0u;
        if (!paired && w600_iq_live(s)) w600_iq_advance(s, cost);
        for (unsigned ch = 0; ch < 8; ++ch) {
            if (ch == 1 && paired && w600_iq_live(s))
                w600_iq_advance(s, cost - tail - (four ? 24u : 0u));
            if (!(mask & (1u << ch))) continue;
            unsigned beats = four || (mixed && ch == 1) ? 4u : 1u;
            for (unsigned i = 0; i < beats && (s->dma_pending & (1u << ch)); ++i) {
                if (!ch && i && w600_iq_live(s)) w600_iq_advance(s, 8u);
                w600_dma_beat(emu, s, ch);
            }
        }
        if (w600_iq_live(s)) w600_iq_advance(s, tail);
    }
    if (w600_iq_live(s)) w600_iq_advance(s, s->dma_ticks);
    s->dma_ticks = 0;
}

/* The SDK alternates A and D as accumulators. A shares the flash data
 * window. Model functional completion only, for reduced operands and
 * the caller-supplied Montgomery constant -M[0]^-1 mod 2^32. */
static void w600_rsa_command(cortex_emu_t *emu, struct w600_state *s, uint32_t cmd) {
    uint32_t n = s->rsa_n;
    s->rsa_con = 0;
    if (n < 4 || n > 64) return;
    uint32_t a[64];
    memcpy(a, s->qspi_buf, n * sizeof(uint32_t));
    const uint32_t *x, *y;
    switch (cmd) {
        case 0x20: x = y = s->rsa_d; break;
        case 0x24: x = a; y = s->rsa_b; break;
        case 0x28: x = s->rsa_d; y = s->rsa_b; break;
        case 0x2c: x = y = a; break;
        default: return;
    }

    /* Add one product row, then cancel its low word with a multiple
     * of M. Keep the extra carry through the final subtraction. */
    uint32_t t[130] = {0};
    for (uint32_t i = 0; i < n; ++i) {
        for (int pass = 0; pass < 2; ++pass) {
            uint32_t factor = pass ? t[i] * s->rsa_mc : x[i];
            const uint32_t *row = pass ? s->rsa_m : y;
            uint64_t carry = 0;
            for (uint32_t j = 0; j < n; ++j) {
                carry += (uint64_t)factor * row[j] + t[i+j];
                t[i+j] = (uint32_t)carry;
                carry >>= 32;
            }
            carry += t[i+n];
            t[i+n] = (uint32_t)carry;
            t[i+n+1] += (uint32_t)(carry >> 32);
        }
    }
    uint32_t reduced[64], borrow = 0;
    for (uint32_t i = 0; i < n; ++i) {
        uint64_t diff = (uint64_t)t[n+i] - s->rsa_m[i] - borrow;
        reduced[i] = (uint32_t)diff;
        borrow = (uint32_t)(diff >> 63);
    }
    const uint32_t *result = t[2*n] || !borrow ? reduced : t+n;
    if (cmd & 4u) memcpy(s->rsa_d, result, n * sizeof(uint32_t));
    else memcpy(s->qspi_buf, result, n * sizeof(uint32_t));
    s->rsa_con = (cmd & 12u) | 1u;
    w600_raise_irq(emu, 38);
}

/* Deliver host bytes to the same FIFO that FIFO_STATUS and RX_WINDOW
 * expose. Retain the oldest bytes when the model ring fills. */
void emu_w600_uart_receive(cortex_emu_t *emu, uint32_t uart, uint32_t data) {
    struct w600_state *s = w600_ensure(emu);
    if (!s || uart >= 3u) return;
    w600_uart_t *u = &s->uart[uart];
    if (((u->rx_head + 1u - u->rx_tail) & 31u) == 0) return;
    u->rx_buf[u->rx_head++ & 31u] = (uint8_t)data;
}

uint32_t emu_w600_read(cortex_emu_t *emu, uint32_t addr) {
    struct w600_state *s = w600_ensure(emu);
    if (!s) return 0u;

    /* DMA (0x40000400) */
    if (addr >= 0x40000400u && addr < 0x40000600u) {
        uint32_t off = addr - 0x40000400u;
        if (off == 0x00) return s->dma_int_mask;
        if (off == 0x04) return s->dma_int_src;
        if (off == 0x08) return s->dma_chnl_sel;
        if (off >= 0x10u) {
            uint32_t ch = (off - 0x10u) / 0x30u;
            uint32_t r = (off - 0x10u) % 0x30u;
            if (ch < 8u) {
                w600_dma_ch_t *d = &s->dma[ch];
                switch (r) {
                    case 0x00: return d->src;
                    case 0x04: return d->dst;
                    case 0x08: return d->src_wrap;
                    case 0x0c: return d->dst_wrap;
                    case 0x10: return d->wrap_size;
                    case 0x14: return d->chnl_ctrl;
                    case 0x18: return d->mode;
                    case 0x1c: return d->ctrl;
                    case 0x20: return d->status;
                    case 0x24: return d->current_src;
                    case 0x28: return d->current_dst;
                }
            }
        }
        return 0u;
    }
    /* PMU & RTC (0x40000600) */
    if (addr >= 0x40000600u && addr < 0x40000700u) {
        switch (addr - 0x40000600u) {
            case 0x00: return s->pmu_ps_cr;
            case 0x04: return s->pmu_timer0;
            case 0x08: return s->pmu_timer1;
            case 0x0c: return s->pmu_rtc_ctrl1;
            case 0x10: return s->pmu_rtc_ctrl2;
            case 0x14: return s->pmu_int_src;
            case 0x18: return s->pmu_int_mask;
            case 0x1c: return s->pmu_wlan_stts;
        }
        return 0u;
    }
    /* Clock & Reset (0x40000700) */
    if (addr >= 0x40000700u && addr < 0x40000800u) {
        switch (addr - 0x40000700u) {
            case 0x00: return s->clk_mask;
            case 0x04: return s->clk_soft_mask;
            case 0x08: return s->clk_bbp_ctrl;
            case 0x0c: return s->clk_rst_ctl;
            case 0x10: return s->clk_div_ctl;
            case 0x18: return s->clk_i2s_ctl;
        }
        return 0u;
    }
    /* Wi-Fi Memory Manager (0x40000800) */
    if (addr >= 0x40000800u && addr < 0x40000900u) {
        switch (addr - 0x40000800u) {
            case 0x00: return s->mem_txbuf_base;
            case 0x04: return s->mem_rxbuf_base;
            case 0x08: return s->mem_buf_num;
            case 0x0c: return s->mem_buf_size;
            case 0x10: return s->mem_aggr_cfg;
            case 0x14: return s->mem_buf_en;
        }
        return 0u;
    }
    if (addr >= 0x4001c000u && addr < 0x4001d000u) return w600_iq_read(s, addr);
    /* Baseband Processor BBP (0x40000A00..0x40000BFF) */
    if (addr >= 0x40000A00u && addr < 0x40000B00u) {
        return s->bbp_regs[(addr - 0x40000A00u) >> 2];
    }
    if (addr >= 0x40000B00u && addr < 0x40000B10u) {
        return s->bbp_ctrl[(addr - 0x40000B00u) >> 2];
    }
    /* 802.11 b/g/n MAC & Security Engine (0x40001400..0x40001EFF) */
    if (addr >= 0x40001400u && addr < 0x40001500u) {
        uint32_t off = addr - 0x40001400u;
        if (off == 0x98u) return (uint32_t)(s->mac_tsf_us & 0xffffffffu);
        if (off == 0x9cu) return (uint32_t)(s->mac_tsf_us >> 32);
        return s->mac_regs[off >> 2];
    }
    if (addr >= 0x40001800u && addr < 0x40001EC0u) {
        return s->mac_sec_ram[(addr - 0x40001800u) >> 2];
    }
    if (addr >= 0x40001EC0u && addr < 0x40001F00u) {
        return s->mac_dma_regs[(addr - 0x40001EC0u) >> 2];
    }
    /* QSPI Flash Controller (0x40002000..0x400023FF) */
    if (addr >= 0x40002000u && addr < 0x40002300u) {
        uint32_t off = addr - 0x40002000u;
        if (off == 0x00) return s->qspi_cmd;
        if (off == 0x04) return s->qspi_start;
        if (off == 0x08) return s->qspi_cfg;
        if (off >= 0x200u && off < 0x300u) {
            uint32_t i = off - 0x200u;
            return (uint32_t)s->qspi_buf[i] | ((uint32_t)s->qspi_buf[i+1] << 8) |
                   ((uint32_t)s->qspi_buf[i+2] << 16) | ((uint32_t)s->qspi_buf[i+3] << 24);
        }
        return 0u;
    }
    if (addr >= 0x40002300u && addr <= 0x40002608u) {
        uint32_t i = (addr >> 2) & 63u;
        if (addr < 0x40002400u) return s->rsa_b[i];
        if (addr < 0x40002500u) return s->rsa_m[i];
        if (addr < 0x40002600u) return s->rsa_d[i];
        if (addr == 0x40002600u) return s->rsa_con;
        if (addr == 0x40002604u) return s->rsa_mc;
        if (addr == 0x40002608u) return s->rsa_n;
    }
    /* Hardware Crypto Engine (0x40003200) */
    if (addr >= 0x40003200u && addr < 0x40003300u) {
        uint32_t off = addr - 0x40003200u;
        switch (off) {
            case 0x00: return s->crypto_src;
            case 0x04: return s->crypto_dst;
            case 0x08: return s->crypto_cfg;
            case 0x0c: return s->crypto_ctrl;
            case 0x10: case 0x14: case 0x18: case 0x1c: case 0x20: case 0x24:
                return s->crypto_key[(off - 0x10u) >> 2];
            case 0x28: case 0x2c: return s->crypto_iv0[(off - 0x28u) >> 2];
            case 0x30: return s->crypto_sts;
            case 0x34: case 0x38: case 0x3c: case 0x40: case 0x44:
                return s->crypto_dig[(off - 0x34u) >> 2];
            case 0x48: {
                uint32_t x = s->crypto_rng ? s->crypto_rng : 0x57363030u;
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                s->crypto_rng = x;
                return (s->crypto_cfg & (1u << 28)) ? x : (x & 0xffffu);
            }
        }
        return 0u;
    }
    /* I2C (0x40010000) */
    if (addr >= 0x40010000u && addr < 0x40010200u) {
        switch (addr - 0x40010000u) {
            case 0x00: return s->i2c_prer_lo;
            case 0x04: return s->i2c_prer_hi;
            case 0x08: return s->i2c_ctrl;
            case 0x0c: return 0u;
            case 0x10: return s->i2c_sr;
            case 0x14: return s->i2c_txr;
            case 0x18: return s->i2c_cr;
        }
        return 0u;
    }
    /* SD_ADC (0x40010200) */
    if (addr >= 0x40010200u && addr < 0x40010400u) {
        uint32_t off = addr - 0x40010200u;
        if (off == 0x00) return s->adc_result;
        if (off == 0x04) return s->adc_config;
        return 0u;
    }
    /* LSPI (0x40010400) */
    if (addr >= 0x40010400u && addr < 0x40010600u) {
        switch (addr - 0x40010400u) {
            case 0x00: return s->spi_chcfg;
            case 0x04: return s->spi_spicfg;
            case 0x08: return s->spi_clkcfg;
            case 0x0c: return s->spi_modecfg;
            case 0x10: return s->spi_imask;
            case 0x14: return s->spi_isrc;
            case 0x18: return s->spi_status;
            case 0x1c: return s->spi_timeout;
            case 0x24: return s->spi_translen;
            case 0x28: return s->spi_slvlen;
            case 0x30: return s->spi_rxdata;
        }
        return 0u;
    }
    /* UART0/1/2 */
    int u_idx = -1;
    uint32_t u_off = 0;
    if (addr >= 0x40010800u && addr < 0x40010A00u) { u_idx = 0; u_off = addr - 0x40010800u; }
    else if (addr >= 0x40010A00u && addr < 0x40010C00u) { u_idx = 1; u_off = addr - 0x40010A00u; }
    else if (addr >= 0x40011C00u && addr < 0x40011E00u) { u_idx = 2; u_off = addr - 0x40011C00u; }
    if (u_idx >= 0) {
        w600_uart_t *u = &s->uart[u_idx];
        switch (u_off) {
            case 0x00: return u->lc;
            case 0x04: return u->fc;
            case 0x08: return u->dma;
            case 0x0c: return u->fifo;
            case 0x10: return u->baud;
            case 0x14: return u->imask;
            case 0x18: return u->isrc;
            case 0x1c: {
                uint32_t rxc = (u->rx_head - u->rx_tail) & 31u;
                return (rxc << 6);
            }
            case 0x30: {
                if (u->rx_head == u->rx_tail) return 0u;
                uint8_t ch = u->rx_buf[u->rx_tail & 31u];
                u->rx_tail = (u->rx_tail + 1u) & 31u;
                return ch;
            }
        }
        return 0u;
    }
    /* GPIOA (0x40010C00) & GPIOB (0x40011200) */
    int g_idx = -1;
    uint32_t g_off = 0;
    if (addr >= 0x40010C00u && addr < 0x40010E00u) { g_idx = 0; g_off = addr - 0x40010C00u; }
    else if (addr >= 0x40011200u && addr < 0x40011400u) { g_idx = 1; g_off = addr - 0x40011200u; }
    if (g_idx >= 0) {
        w600_gpio_t *g = &s->gpio[g_idx];
        switch (g_off) {
            case 0x00: return (g->data & g->dir) | (g->ext_in & ~g->dir);
            case 0x04: return g->data_en;
            case 0x08: return g->dir;
            case 0x0c: return g->pullen;
            case 0x10: return g->afsel;
            case 0x14: return g->afs1;
            case 0x18: return g->afs0;
            case 0x20: return g->is;
            case 0x24: return g->ibe;
            case 0x28: return g->iev;
            case 0x2c: return g->ie;
            case 0x30: return g->ris;
            case 0x34: return g->ris & g->ie;
        }
        return 0u;
    }
    /* TIMER0..5 (0x40010E00) */
    if (addr >= 0x40010E00u && addr < 0x40011000u) {
        uint32_t off = addr - 0x40010E00u;
        if (off == 0x00) return s->tmr_cfg;
        if (off == 0x04) return s->tmr_csr;
        if (off >= 0x08u && off < 0x20u) return s->tmr_prd[(off - 0x08u) >> 2];
        return 0u;
    }
    /* WDG (0x40011000) */
    if (addr >= 0x40011000u && addr < 0x40011200u) {
        switch (addr - 0x40011000u) {
            case 0x00: return s->wdg_load;
            case 0x04: return s->wdg_cur;
            case 0x08: return s->wdg_ctrl;
            case 0x10: return s->wdg_int_src;
            case 0x14: return s->wdg_int_src & (s->wdg_ctrl & 1u);
            case 0x40: return s->wdg_lock;
        }
        return 0u;
    }
    /* 2.4 GHz RF Transceiver SPI (0x40011400) */
    if (addr >= 0x40011400u && addr < 0x40011410u) {
        switch (addr - 0x40011400u) {
            case 0x00: return 0u;
            case 0x04: return s->rf_spi_cfg_sts | (s->rf_spi_busy_cycles ? 0x40000u : 0u);
            case 0x08: return s->rf_spi_txdata;
            case 0x0c: return s->rf_spi_rxdata;
        }
        return 0u;
    }
    /* PWM (0x40011800) */
    if (addr >= 0x40011800u && addr < 0x4001183Cu) {
        return s->pwm[(addr - 0x40011800u) >> 2];
    }
    return 0u;
}

void emu_w600_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    struct w600_state *s = w600_ensure(emu);
    if (!s) return;

    /* DMA (0x40000400) */
    if (addr >= 0x40000400u && addr < 0x40000600u) {
        uint32_t off = addr - 0x40000400u;
        if (off == 0x00) { s->dma_int_mask = val; return; }
        if (off == 0x04) { s->dma_int_src &= ~val; return; }
        if (off == 0x08) { s->dma_chnl_sel = val; return; }
        if (off >= 0x10u) {
            uint32_t ch = (off - 0x10u) / 0x30u;
            uint32_t r = (off - 0x10u) % 0x30u;
            if (ch < 8u) {
                w600_dma_ch_t *d = &s->dma[ch];
                switch (r) {
                    case 0x00: d->src = val; break;
                    case 0x04: d->dst = val; break;
                    case 0x08: d->src_wrap = val; break;
                    case 0x0c: d->dst_wrap = val; break;
                    case 0x10: d->wrap_size = val; break;
                    case 0x14:
                        s->dma_pending &= ~(1u << ch);
                        d->chnl_ctrl = (val & 2u) ? 0u : val;
                        if (d->chnl_ctrl & 1u) w600_run_dma(emu, s, ch);
                        break;
                    case 0x18: d->mode = val; break;
                    case 0x1c: d->ctrl = val; break;
                    case 0x20: d->status = val; break;
                }
            }
        }
        return;
    }
    /* PMU & RTC (0x40000600) */
    if (addr >= 0x40000600u && addr < 0x40000700u) {
        switch (addr - 0x40000600u) {
            case 0x00: s->pmu_ps_cr = val; break;
            case 0x04: s->pmu_timer0 = val; break;
            case 0x08: s->pmu_timer1 = val; break;
            case 0x0c: s->pmu_rtc_ctrl1 = val; break;
            case 0x10: s->pmu_rtc_ctrl2 = val; break;
            case 0x14: s->pmu_int_src &= ~val; break;
            case 0x18: s->pmu_int_mask = val; break;
            case 0x1c: s->pmu_wlan_stts = val; break;
        }
        return;
    }
    /* Clock & Reset (0x40000700) */
    if (addr >= 0x40000700u && addr < 0x40000800u) {
        switch (addr - 0x40000700u) {
            case 0x00: s->clk_mask = val; break;
            case 0x04: s->clk_soft_mask = val; break;
            case 0x08: s->clk_bbp_ctrl = val; break;
            case 0x0c: s->clk_rst_ctl = val; break;
            case 0x10: s->clk_div_ctl = val & ~0x80000000u; break;
            case 0x18: s->clk_i2s_ctl = val; break;
        }
        return;
    }
    /* Wi-Fi Memory Manager (0x40000800) */
    if (addr >= 0x40000800u && addr < 0x40000900u) {
        switch (addr - 0x40000800u) {
            case 0x00: s->mem_txbuf_base = val; break;
            case 0x04: s->mem_rxbuf_base = val; break;
            case 0x08: s->mem_buf_num = val; break;
            case 0x0c: s->mem_buf_size = val; break;
            case 0x10: s->mem_aggr_cfg = val; break;
            case 0x14: s->mem_buf_en = val; break;
        }
        return;
    }
    /* Baseband Processor BBP (0x40000A00..0x40000BFF) */
    if (addr >= 0x40000A00u && addr < 0x40000B00u) {
        s->bbp_regs[(addr - 0x40000A00u) >> 2] = val;
        return;
    }
    if (addr >= 0x40000B00u && addr < 0x40000B10u) {
        if (addr == 0x40000b08u) w600_iq_control(s, val);
        s->bbp_ctrl[(addr - 0x40000B00u) >> 2] = val;
        return;
    }
    /* 802.11 b/g/n MAC & Security Engine (0x40001400..0x40001EFF) */
    if (addr >= 0x40001400u && addr < 0x40001500u) {
        uint32_t off = addr - 0x40001400u;
        if (off == 0x90u) { s->mac_regs[0x90u >> 2] &= ~val; return; }
        if (off == 0x98u) { s->mac_tsf_us = (s->mac_tsf_us & 0xffffffff00000000ULL) | val; return; }
        if (off == 0x9cu) { s->mac_tsf_us = (s->mac_tsf_us & 0x00000000ffffffffULL) | ((uint64_t)val << 32); return; }
        s->mac_regs[off >> 2] = val;
        return;
    }
    if (addr >= 0x40001800u && addr < 0x40001EC0u) {
        s->mac_sec_ram[(addr - 0x40001800u) >> 2] = val;
        return;
    }
    if (addr >= 0x40001EC0u && addr < 0x40001F00u) {
        uint32_t off = addr - 0x40001EC0u;
        if (off == 0x30u) { /* 0x40001EF0 MAC_RX_EN (write-only trigger/enable) */
            s->mac_dma_regs[off >> 2] = 0u;
            return;
        }
        s->mac_dma_regs[off >> 2] = val;
        if ((off == 0x18u || off == 0x24u) && (val & 1u)) { /* 0x40001ED8 TX_TRIG / 0x40001EE4 MGMT_TRIG */
            uint32_t bd_base = (off == 0x18u) ? s->mac_dma_regs[0x14u >> 2] : s->mac_dma_regs[0x20u >> 2];
            if (bd_base >= emu->sram_base && bd_base + 20u <= emu->sram_base + emu->sram_size) {
                uint32_t ctrl = cortex_emu_read32(emu, bd_base);
                if (ctrl & 0x80000000u) {
                    /* MAC DMA clears HW_OWN and writes back TX completion status 0x0000f000 */
                    cortex_emu_write32(emu, bd_base, 0x0000f000u);
                    s->mac_tx_count++;
                }
            }
            s->mac_dma_regs[off >> 2] = 0u;
        }
        return;
    }
    /* Virtual-air 802.11 RX injection doorbell (0x40001F00: write frame_len to deliver into active RX_BD) */
    if (addr == 0x40001F00u) {
        uint32_t rx_bd = s->mac_dma_regs[0x2cu >> 2]; /* 0x40001EEC MAC_RX_BD_BASE */
        if ((s->mac_regs[0x68u >> 2] & 1u) && rx_bd >= emu->sram_base && rx_bd + 16u <= emu->sram_base + emu->sram_size) {
            uint32_t ctrl = cortex_emu_read32(emu, rx_bd);
            if (ctrl & 0x80000000u) {
                cortex_emu_write32(emu, rx_bd, val & 0x7fffffffu);
                s->mac_rx_count++;
                w600_raise_irq(emu, 6); /* SEC_RX_IRQn */
            }
        }
        return;
    }
    /* QSPI Flash Controller (0x40002000..0x400023FF) */
    if (addr >= 0x40002000u && addr < 0x40002300u) {
        uint32_t off = addr - 0x40002000u;
        if (off == 0x00) { s->qspi_cmd = val; return; }
        if (off == 0x04) {
            s->qspi_start = val;
            if (val & 0x10000000u) w600_run_qspi(emu, s, val);
            return;
        }
        if (off == 0x08) { s->qspi_cfg = val; return; }
        if (off >= 0x200u && off < 0x300u) {
            uint32_t i = off - 0x200u;
            s->qspi_buf[i] = (uint8_t)(val & 0xffu);
            s->qspi_buf[i+1] = (uint8_t)((val >> 8) & 0xffu);
            s->qspi_buf[i+2] = (uint8_t)((val >> 16) & 0xffu);
            s->qspi_buf[i+3] = (uint8_t)((val >> 24) & 0xffu);
        }
        return;
    }
    if (addr >= 0x40002300u && addr <= 0x40002608u) {
        uint32_t i = (addr >> 2) & 63u;
        if (addr < 0x40002400u) s->rsa_b[i] = val;
        else if (addr < 0x40002500u) s->rsa_m[i] = val;
        else if (addr < 0x40002600u) s->rsa_d[i] = val;
        else if (addr == 0x40002600u) w600_rsa_command(emu, s, val);
        else if (addr == 0x40002604u) s->rsa_mc = val;
        else if (addr == 0x40002608u) s->rsa_n = val;
        return;
    }
    /* Hardware Crypto Engine (0x40003200) */
    if (addr >= 0x40003200u && addr < 0x40003300u) {
        uint32_t off = addr - 0x40003200u;
        switch (off) {
            case 0x00: s->crypto_src = val; break;
            case 0x04: s->crypto_dst = val; break;
            case 0x08:
                s->crypto_cfg = val;
                if (val & (1u << 29)) s->crypto_rng = s->crypto_key[0] ? s->crypto_key[0] : 0x57363030u;
                break;
            case 0x0c:
                s->crypto_ctrl = val;
                if (val & 1u) w600_run_crypto(emu, s);
                break;
            case 0x10: case 0x14: case 0x18: case 0x1c:
                s->crypto_key[(off - 0x10u) >> 2] = val;
                break;
            case 0x20: case 0x24:
                s->crypto_key[(off - 0x10u) >> 2] = val;
                s->crypto_iv1[(off - 0x20u) >> 2] = val;
                break;
            case 0x28: case 0x2c:
                s->crypto_iv0[(off - 0x28u) >> 2] = val;
                break;
            case 0x30: s->crypto_sts &= ~val; break;
            case 0x34: case 0x38: case 0x3c: case 0x40: case 0x44:
                s->crypto_dig[(off - 0x34u) >> 2] = val;
                break;
        }
        return;
    }
    /* I2C (0x40010000) */
    if (addr >= 0x40010000u && addr < 0x40010200u) {
        switch (addr - 0x40010000u) {
            case 0x00: s->i2c_prer_lo = val & 0xffu; break;
            case 0x04: s->i2c_prer_hi = val & 0xffu; break;
            case 0x08: s->i2c_ctrl = val & 0xffu; break;
            case 0x0c: s->i2c_txr = val & 0xffu; break;
            case 0x10: s->i2c_cr = val & 0xffu; if (val & 1u) s->i2c_sr &= ~1u; break;
            case 0x14: s->i2c_txr = val & 0xffu; break;
            case 0x18: s->i2c_cr = val & 0xffu; break;
        }
        return;
    }
    /* SD_ADC (0x40010200) */
    if (addr >= 0x40010200u && addr < 0x40010400u) {
        if (addr == 0x40010204u) {
            s->adc_config = val;
            if (val & 1u) s->adc_result = 8192u;
        }
        return;
    }
    /* LSPI (0x40010400) */
    if (addr >= 0x40010400u && addr < 0x40010600u) {
        switch (addr - 0x40010400u) {
            case 0x00:
                s->spi_chcfg = val & ~((1u << 22) | 1u);
                if (val & 1u) {
                    s->spi_isrc |= (1u << 6) | 3u; /* TRANSFER_DONE | RX/TX RDY */
                    if (!(s->spi_imask & (1u << 6))) w600_raise_irq(emu, 21);
                }
                break;
            case 0x04: s->spi_spicfg = val; break;
            case 0x08: s->spi_clkcfg = val; break;
            case 0x0c: s->spi_modecfg = val; break;
            case 0x10: s->spi_imask = val; break;
            case 0x14: s->spi_isrc &= ~val; break;
            case 0x1c: s->spi_timeout = val; break;
            case 0x20: s->spi_rxdata = 0u; break;
            case 0x24: s->spi_translen = val; break;
            case 0x28: s->spi_slvlen = val; break;
        }
        return;
    }
    /* UART0/1/2 */
    int u_idx = -1;
    uint32_t u_off = 0;
    if (addr >= 0x40010800u && addr < 0x40010A00u) { u_idx = 0; u_off = addr - 0x40010800u; }
    else if (addr >= 0x40010A00u && addr < 0x40010C00u) { u_idx = 1; u_off = addr - 0x40010A00u; }
    else if (addr >= 0x40011C00u && addr < 0x40011E00u) { u_idx = 2; u_off = addr - 0x40011C00u; }
    if (u_idx >= 0) {
        w600_uart_t *u = &s->uart[u_idx];
        switch (u_off) {
            case 0x00: u->lc = val; break;
            case 0x04: u->fc = val; break;
            case 0x08: u->dma = val; break;
            case 0x0c:
                u->fifo = val & ~3u;
                if (val & 2u) u->rx_head = u->rx_tail = 0u;
                break;
            case 0x10: u->baud = val; break;
            case 0x14: u->imask = val; break;
            case 0x18: u->isrc &= ~val; break;
            case 0x20:
                u->isrc |= 1u; /* TX_FIFO_EMPTY */
                if (u_idx < 2) {
                    uint32_t head = emu->uart_tx_head[u_idx] % UART_TX_BUF_SIZE;
                    emu->uart_tx_buf[u_idx * UART_TX_BUF_SIZE + head] = (uint8_t)(val & 0xffu);
                    emu->uart_tx_head[u_idx] = (head + 1u) % UART_TX_BUF_SIZE;
                    if (emu->uart_tx_count[u_idx] < UART_TX_BUF_SIZE) emu->uart_tx_count[u_idx]++;
                }
                break;
        }
        return;
    }
    /* GPIOA (0x40010C00) & GPIOB (0x40011200) */
    int g_idx = -1;
    uint32_t g_off = 0;
    if (addr >= 0x40010C00u && addr < 0x40010E00u) { g_idx = 0; g_off = addr - 0x40010C00u; }
    else if (addr >= 0x40011200u && addr < 0x40011400u) { g_idx = 1; g_off = addr - 0x40011200u; }
    if (g_idx >= 0) {
        w600_gpio_t *g = &s->gpio[g_idx];
        uint32_t pmask = g_idx == 0 ? 0xffffu : 0xffffffffu;
        switch (g_off) {
            case 0x00: g->data = (g->data & ~g->data_en) | (val & g->data_en & pmask); break;
            case 0x04: g->data_en = val & pmask; break;
            case 0x08: g->dir = val & pmask; break;
            case 0x0c: g->pullen = val & pmask; break;
            case 0x10: g->afsel = val & pmask; break;
            case 0x14: g->afs1 = val & pmask; break;
            case 0x18: g->afs0 = val & pmask; break;
            case 0x20: g->is = val & pmask; break;
            case 0x24: g->ibe = val & pmask; break;
            case 0x28: g->iev = val & pmask; break;
            case 0x2c: g->ie = val & pmask; break;
            case 0x38: g->ris &= ~val; break;
        }
        return;
    }
    /* TIMER0..5 (0x40010E00) */
    if (addr >= 0x40010E00u && addr < 0x40011000u) {
        uint32_t off = addr - 0x40010E00u;
        if (off == 0x00) { s->tmr_cfg = val & 0x3fu; return; }
        if (off == 0x04) {
            for (int i = 0; i < 6; i++) {
                uint32_t shift = (uint32_t)(i * 5);
                uint32_t clr = (val >> (shift + 4u)) & 1u;
                uint32_t was_en = (s->tmr_csr >> (shift + 2u)) & 1u;
                uint32_t now_en = (val >> (shift + 2u)) & 1u;
                uint32_t bits = (val >> shift) & 0x0fu;
                uint32_t prev_flag = (s->tmr_csr >> (shift + 4u)) & 1u;
                uint32_t new_flag = clr ? 0u : prev_flag;
                s->tmr_csr = (s->tmr_csr & ~(0x1fu << shift)) | ((bits | (new_flag << 4)) << shift);
                if (!was_en && now_en) {
                    s->tmr_cnt[i] = 0u;
                    s->tmr_acc[i] = 0u;
                }
            }
            return;
        }
        if (off >= 0x08u && off < 0x20u) {
            uint32_t idx = (off - 0x08u) >> 2;
            s->tmr_prd[idx] = val;
        }
        return;
    }
    /* WDG (0x40011000) */
    if (addr >= 0x40011000u && addr < 0x40011200u) {
        switch (addr - 0x40011000u) {
            case 0x00: s->wdg_load = val; s->wdg_cur = val; s->wdg_acc = 0u; break;
            case 0x08: s->wdg_ctrl = val; break;
            case 0x0c: s->wdg_int_src = 0u; s->wdg_cur = s->wdg_load; break;
            case 0x40: s->wdg_lock = val; break;
        }
        return;
    }
    /* 2.4 GHz RF Transceiver SPI (0x40011400) */
    if (addr >= 0x40011400u && addr < 0x40011410u) {
        switch (addr - 0x40011400u) {
            case 0x00:
                if (val & 1u) {
                    uint32_t reg = (s->rf_spi_txdata >> 27) & 31u;
                    if (s->rf_spi_txdata & 0x04000000u) {
                        s->rf_spi_rxdata = ((uint32_t)s->rf_regs[reg]) << 16;
                    } else {
                        s->rf_regs[reg] = (uint16_t)((s->rf_spi_txdata >> 10) & 0xffffu);
                    }
                    /* Silicon-calibrated RF SPI transaction duration (~520 cycles @ 40 MHz) */
                    s->rf_spi_busy_cycles = 500u;
                }
                break;
            case 0x04: s->rf_spi_cfg_sts = val & ~0x40000u; break;
            case 0x08: s->rf_spi_txdata = val; break;
        }
        return;
    }
    /* PWM (0x40011800) */
    if (addr >= 0x40011800u && addr < 0x4001183Cu) {
        s->pwm[(addr - 0x40011800u) >> 2] = val;
        return;
    }
}

void emu_w600_tick(cortex_emu_t *emu, uint32_t cycles) {
    struct w600_state *s = emu->w600;
    if (!s || !cycles) return;
    /* APB clock is fixed at 40 MHz; CPU clock is 160 MHz / cpu_div (40 MHz when div=4, 80 MHz when div=2) */
    uint32_t cpu_div = w600_cpu_div(emu);
    if (s->dma_pending) w600_dma_tick(emu, s, (uint64_t)cycles * cpu_div);
    else if (w600_iq_live(s)) w600_iq_advance(s, (uint64_t)cycles * cpu_div);
    uint32_t cpu_mhz = 160u / cpu_div;
    uint32_t apb_ratio = (cpu_mhz >= 40u) ? (cpu_mhz / 40u) : 1u; /* 1 at 40 MHz, 2 at 80 MHz */

    /* TIMER0..5 */
    uint32_t us_cycles = (s->tmr_cfg + 1u) * apb_ratio;
    if (!us_cycles) us_cycles = 1u;
    for (int i = 0; i < 6; i++) {
        uint32_t shift = (uint32_t)(i * 5);
        if (!((s->tmr_csr >> (shift + 2u)) & 1u)) continue;
        uint32_t tick_cycles = ((s->tmr_csr >> shift) & 1u) ? (us_cycles * 1000u) : us_cycles;
        s->tmr_acc[i] += cycles;
        while (s->tmr_acc[i] >= tick_cycles) {
            s->tmr_acc[i] -= tick_cycles;
            s->tmr_cnt[i]++;
            if (s->tmr_prd[i] > 0u && s->tmr_cnt[i] >= s->tmr_prd[i]) {
                s->tmr_cnt[i] = 0u;
                s->tmr_csr |= (1u << (shift + 4u)); /* INT_FLAG */
                if ((s->tmr_csr >> (shift + 3u)) & 1u) w600_raise_irq(emu, 26 + i);
                if ((s->tmr_csr >> (shift + 1u)) & 1u) {
                    s->tmr_csr &= ~(1u << (shift + 2u)); /* ONE_TIME -> stop */
                    break;
                }
            }
        }
    }

    /* Watchdog (decrements at 40 MHz APB clock) */
    if (s->wdg_ctrl & 1u) {
        s->wdg_acc += cycles;
        uint32_t apb_ticks = s->wdg_acc / apb_ratio;
        s->wdg_acc %= apb_ratio;
        if (apb_ticks > 0u) {
            if (apb_ticks >= s->wdg_cur) {
                s->wdg_cur = s->wdg_load;
                s->wdg_int_src = 1u;
                w600_raise_irq(emu, 32);
            } else {
                s->wdg_cur -= apb_ticks;
            }
        }
    }

    /* 2.4 GHz RF SPI transaction countdown */
    if (s->rf_spi_busy_cycles) {
        if (cycles >= s->rf_spi_busy_cycles) s->rf_spi_busy_cycles = 0u;
        else s->rf_spi_busy_cycles -= cycles;
    }

    /* 802.11 MAC 64-bit 1 us TSF counter (enabled when MAC_CLK_EN != 0) */
    if (s->mac_regs[0xb0u >> 2] & 1u) {
        uint32_t tsf_cyc_per_us = 40u * apb_ratio;
        s->mac_tsf_acc += cycles;
        if (s->mac_tsf_acc >= tsf_cyc_per_us) {
            uint32_t us = s->mac_tsf_acc / tsf_cyc_per_us;
            s->mac_tsf_acc %= tsf_cyc_per_us;
            s->mac_tsf_us += us;
        }
    }
}
