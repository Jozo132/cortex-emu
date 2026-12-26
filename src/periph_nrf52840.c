/* SPDX-License-Identifier: MIT */
#include "cortex_emu_internal.h"
#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t running, mode, bitmode, prescaler, shorts, inten;
    uint32_t counter, cc[6], events_compare[6], acc;
} nrf_timer_t;

typedef struct {
    uint32_t running, prescaler, inten, evten;
    uint32_t counter, cc[4], events_compare[4], acc;
} nrf_rtc_t;

typedef struct {
    uint32_t enable, psel_txd, psel_rxd, baudrate;
    uint32_t txd_ptr, txd_maxcnt, txd_amount;
    uint32_t rxd_ptr, rxd_maxcnt, rxd_amount;
    uint32_t ev_endtx, ev_endrx;
} nrf_uarte_t;

typedef struct {
    uint32_t enable, psel_sck, psel_mosi, psel_miso, freq, config;
    uint32_t txd_ptr, txd_maxcnt, txd_amount;
    uint32_t rxd_ptr, rxd_maxcnt, rxd_amount;
    uint32_t ev_end;
} nrf_spim_t;

typedef struct {
    uint32_t enable, mode, countertop, prescaler, decoder, loop;
    uint32_t seq0_ptr, seq0_cnt, seq0_refresh, seq0_enddelay;
    uint32_t psel_out[4], ev_seqend0;
} nrf_pwm_t;

struct nrf52840_state {
    /* CLOCK & POWER */
    uint32_t hfclkstat, ev_hfclkstarted;
    uint32_t lfclksrc, lfclkstat, ev_lfclkstarted;
    uint32_t resetreas;

    /* GPIO P0 & P1 */
    uint32_t gpio_out[2], gpio_dir[2], gpio_in_ext[2], gpio_cnf[2][32];

    /* GPIOTE (8 ch) & PPI (20 ch) */
    uint32_t gpiote_cfg[8], gpiote_ev_in[8];
    uint32_t ppi_chen, ppi_eep[20], ppi_tep[20];

    /* Timers 0..4 & RTCs 0..2 */
    nrf_timer_t tim[5];
    nrf_rtc_t rtc[3];

    /* TEMP, RNG, ECB */
    uint32_t temp_ev_rdy;
    int32_t temp_val;
    uint32_t rng_running, rng_config, rng_ev_rdy, rng_state, rng_val;
    uint32_t ecb_dataptr, ecb_ev_end;

    /* SAADC */
    uint32_t saadc_enable, saadc_pselp, saadc_pseln, saadc_cfg, saadc_res;
    uint32_t saadc_res_ptr, saadc_res_maxcnt, saadc_ev_started, saadc_ev_end, saadc_ev_cal;
    uint32_t saadc_ch_mv[16];

    /* PWM0..3, UARTE0..1, SPIM0..3 */
    nrf_pwm_t pwm[4];
    nrf_uarte_t uarte[2];
    nrf_spim_t spim[4];

    /* NVMC, RADIO, QDEC, COMP, USBD */
    uint32_t nvmc_config, nvmc_icache;
    /* Full 2.4 GHz multiprotocol RADIO (0x40001000) */
    uint32_t radio_power, radio_state;
    uint32_t radio_events[32]; /* indexed by (reg - 0x100u) >> 2 */
    uint32_t radio_shorts, radio_inten;
    uint32_t radio_crcstatus, radio_rxmatch, radio_rxcrc, radio_dai, radio_pdustat;
    uint32_t radio_packetptr, radio_freq, radio_txpower, radio_mode;
    uint32_t radio_pcnf0, radio_pcnf1, radio_base0, radio_base1, radio_prefix0, radio_prefix1;
    uint32_t radio_txaddress, radio_rxaddresses;
    uint32_t radio_crccnf, radio_crcpoly, radio_crcinit, radio_tifs;
    uint32_t radio_rssisample, radio_datawhiteiv, radio_bcc;
    uint32_t radio_dab[8], radio_dap[8], radio_dacnf;
    uint32_t radio_mhrmatchconf, radio_mhrmatchmas, radio_modecnf0;
    uint32_t radio_sfd, radio_edcnt, radio_edsample, radio_ccactrl;
    /* Cycle-accurate RADIO phase timers & virtual-air buffers */
    uint32_t radio_phase_rem;
    uint32_t radio_bc_rem;
    uint32_t radio_rssi_rem;
    uint32_t radio_ed_rem;
    uint32_t radio_cca_rem;
    uint8_t  radio_bc_active;
    uint8_t  radio_tx_buf[260];
    uint32_t radio_tx_len;
    uint32_t radio_tx_crc;
    uint32_t radio_tx_count;
    uint8_t  radio_rx_stage[260];
    uint32_t radio_rx_pending_len;
    uint32_t radio_rx_pending_rssi;
    uint32_t radio_rx_pending_crc_ok;
    uint8_t  radio_rx_pending;
    uint32_t qdec_enable, qdec_sampleper, qdec_acc, qdec_psel_led, qdec_psel_a, qdec_psel_b;
    uint32_t comp_enable, comp_psel, comp_refsel, comp_th, comp_ev_ready, comp_ev_up, comp_ev_down;
    uint32_t usbd_enable;
};

/* Standard AES-128 ECB (NIST FIPS-197) for nRF52840 ECB peripheral */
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
static inline uint8_t aes_xtime(uint8_t x) { return (uint8_t)((x << 1) ^ ((x & 0x80u) ? 0x1bu : 0u)); }
static void nrf_aes128_ecb(const uint8_t key[16], const uint8_t in[16], uint8_t out[16]) {
    static const uint8_t rcon[10] = {0x01,0x02,0x04,0x08,0x10,0x20,0x40,0x80,0x1b,0x36};
    uint8_t rk[176], s[16];
    memcpy(rk, key, 16);
    for (int i = 16; i < 176; i += 4) {
        uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
        if ((i & 15) == 0) {
            uint8_t tmp = t[0];
            t[0] = aes_sbox[t[1]] ^ rcon[(i >> 4) - 1];
            t[1] = aes_sbox[t[2]];
            t[2] = aes_sbox[t[3]];
            t[3] = aes_sbox[tmp];
        }
        for (int k = 0; k < 4; k++) rk[i + k] = rk[i - 16 + k] ^ t[k];
    }
    for (int i = 0; i < 16; i++) s[i] = in[i] ^ rk[i];
    for (int r = 1; r <= 10; r++) {
        uint8_t t[16];
        for (int i = 0; i < 16; i++) t[i] = aes_sbox[s[i]];
        /* ShiftRows */
        s[0]=t[0];  s[1]=t[5];  s[2]=t[10]; s[3]=t[15];
        s[4]=t[4];  s[5]=t[9];  s[6]=t[14]; s[7]=t[3];
        s[8]=t[8];  s[9]=t[13]; s[10]=t[2]; s[11]=t[7];
        s[12]=t[12];s[13]=t[1]; s[14]=t[6]; s[15]=t[11];
        if (r < 10) {
            for (int c = 0; c < 4; c++) {
                uint8_t *col = &s[c * 4];
                uint8_t a0 = col[0], a1 = col[1], a2 = col[2], a3 = col[3];
                uint8_t e = a0 ^ a1 ^ a2 ^ a3;
                col[0] ^= e ^ aes_xtime(a0 ^ a1);
                col[1] ^= e ^ aes_xtime(a1 ^ a2);
                col[2] ^= e ^ aes_xtime(a2 ^ a3);
                col[3] ^= e ^ aes_xtime(a3 ^ a0);
            }
        }
        for (int i = 0; i < 16; i++) s[i] ^= rk[r * 16 + i];
    }
    memcpy(out, s, 16);
}

static nrf52840_state_t *nrf_state(cortex_emu_t *emu) {
    if (!emu->nrf52840) {
        emu->nrf52840 = (nrf52840_state_t *)calloc(1, sizeof(nrf52840_state_t));
        if (emu->nrf52840) emu_nrf52840_reset(emu);
    }
    return emu->nrf52840;
}

void emu_nrf52840_free(cortex_emu_t *emu) {
    if (emu && emu->nrf52840) {
        free(emu->nrf52840);
        emu->nrf52840 = NULL;
    }
}

int nrf52840_icache_enabled(const cortex_emu_t *emu) {
    return (emu && emu->nrf52840 && (emu->nrf52840->nvmc_icache & 1u)) ? 1 : 0;
}

static void nrf52_radio_reset_regs(nrf52840_state_t *n) {
    n->radio_state = 0u;
    memset(n->radio_events, 0, sizeof(n->radio_events));
    n->radio_shorts = 0u;
    n->radio_inten = 0u;
    n->radio_crcstatus = 0u;
    n->radio_rxmatch = 0u;
    n->radio_rxcrc = 0u;
    n->radio_dai = 0u;
    n->radio_pdustat = 0u;
    n->radio_packetptr = 0u;
    n->radio_freq = 2u;
    n->radio_txpower = 0u;
    n->radio_mode = 0u;
    n->radio_pcnf0 = 0u;
    n->radio_pcnf1 = 0u;
    n->radio_base0 = 0u;
    n->radio_base1 = 0u;
    n->radio_prefix0 = 0u;
    n->radio_prefix1 = 0u;
    n->radio_txaddress = 0u;
    n->radio_rxaddresses = 0u;
    n->radio_crccnf = 0u;
    n->radio_crcpoly = 0u;
    n->radio_crcinit = 0u;
    n->radio_tifs = 0u;
    n->radio_rssisample = 98u;
    n->radio_datawhiteiv = 0x40u;
    n->radio_bcc = 0u;
    memset(n->radio_dab, 0, sizeof(n->radio_dab));
    memset(n->radio_dap, 0, sizeof(n->radio_dap));
    n->radio_dacnf = 0u;
    n->radio_mhrmatchconf = 0u;
    n->radio_mhrmatchmas = 0u;
    n->radio_modecnf0 = 0x0200u;
    n->radio_sfd = 0xA7u;
    n->radio_edcnt = 0u;
    n->radio_edsample = 0u;
    n->radio_ccactrl = 0x052D0000u;
    n->radio_phase_rem = 0u;
    n->radio_bc_rem = 0u;
    n->radio_rssi_rem = 0u;
    n->radio_ed_rem = 0u;
    n->radio_cca_rem = 0u;
    n->radio_bc_active = 0u;
}

void emu_nrf52840_reset(cortex_emu_t *emu) {
    if (!emu->nrf52840) {
        emu->nrf52840 = (nrf52840_state_t *)calloc(1, sizeof(nrf52840_state_t));
        if (!emu->nrf52840) return;
    }
    nrf52840_state_t *n = emu->nrf52840;
    memset(n, 0, sizeof(*n));
    n->radio_power = 1u;
    nrf52_radio_reset_regs(n);
    n->hfclkstat = 0x00010000u; /* HFINT running */
    n->temp_val = 106;          /* 26.5 C in 0.25 C steps */
    n->rng_state = 0x52840CAFu;
    for (int p = 0; p < 2; p++)
        for (int i = 0; i < 32; i++) n->gpio_cnf[p][i] = 2u; /* Input disconnected */
    n->saadc_ch_mv[9] = 2772u;  /* VDD (~3154 raw at 1/6 gain, 0.6V ref) */
    n->saadc_ch_mv[13] = 562u;  /* VDDHDIV5 (~639 raw) */
    for (int i = 0; i < 4; i++) {
        n->spim[i].psel_sck = 0xFFFFFFFFu;
        n->spim[i].psel_mosi = 0xFFFFFFFFu;
        n->spim[i].psel_miso = 0xFFFFFFFFu;
    }
}

static void nrf_fire_ppi(cortex_emu_t *emu, nrf52840_state_t *n, uint32_t event_addr) {
    for (unsigned ch = 0; ch < 20u; ch++) {
        if (!(n->ppi_chen & (1u << ch))) continue;
        if (n->ppi_eep[ch] == event_addr && n->ppi_tep[ch]) {
            emu_nrf52840_write(emu, n->ppi_tep[ch], 1u);
        }
    }
}

static uint32_t nrf52_radio_crc(const nrf52840_state_t *n, const uint8_t *buf, uint32_t len) {
    uint32_t crc_len = n->radio_crccnf & 3u;
    if (crc_len == 0u || crc_len > 3u) return 0u;
    uint32_t bits = crc_len * 8u;
    uint32_t mask = (bits == 24u) ? 0xFFFFFFu : ((1u << bits) - 1u);
    uint32_t top  = 1u << (bits - 1u);
    uint32_t poly = n->radio_crcpoly & mask;
    uint32_t crc  = n->radio_crcinit & mask;
    int msb_first = (n->radio_pcnf1 >> 24) & 1u;
    for (uint32_t i = 0; i < len; i++) {
        uint8_t b = buf[i];
        for (int k = 0; k < 8; k++) {
            uint32_t bit = msb_first ? ((b >> (7 - k)) & 1u) : ((b >> k) & 1u);
            uint32_t fb = ((crc & top) ? 1u : 0u) ^ bit;
            crc = (crc << 1) & mask;
            if (fb) crc ^= poly;
        }
    }
    return crc;
}

static uint32_t nrf52_radio_pkt_len(const nrf52840_state_t *n, const uint8_t *buf) {
    uint32_t lflen = n->radio_pcnf0 & 0xFu;
    uint32_t s0len = (n->radio_pcnf0 >> 8) & 1u;
    uint32_t s1len = (n->radio_pcnf0 >> 16) & 0xFu;
    uint32_t s1incl = (n->radio_pcnf0 >> 20) & 1u;
    uint32_t s1bytes = (s1len > 0u || s1incl) ? 1u : 0u;
    uint32_t maxlen = n->radio_pcnf1 & 0xFFu;
    uint32_t statlen = (n->radio_pcnf1 >> 8) & 0xFFu;
    uint32_t pay_len = statlen;
    uint32_t hdr = s0len + (lflen ? 1u : 0u) + s1bytes;
    if (lflen > 0u) {
        uint32_t lf_mask = (1u << lflen) - 1u;
        uint32_t dyn = buf[s0len] & lf_mask;
        if (maxlen > 0u && dyn > maxlen) dyn = maxlen;
        pay_len += dyn;
    }
    uint32_t total = hdr + pay_len;
    if (total > 258u) total = 258u;
    return total;
}

static uint32_t nrf52_radio_air_cycles(const nrf52840_state_t *n, uint32_t pkt_bytes) {
    uint32_t crc_len = n->radio_crccnf & 3u;
    uint32_t balen = (n->radio_pcnf1 >> 16) & 7u;
    switch (n->radio_mode) {
        case 3u: /* Ble_1Mbit */
            return (1u + 4u + pkt_bytes + crc_len) * 8u * 64u;
        case 4u: /* Ble_2Mbit */
            return (2u + 4u + pkt_bytes + crc_len) * 4u * 64u;
        case 5u: /* Ble_LR125Kbit (S=8) */
            return (80u + 256u + 16u + 24u + (pkt_bytes + crc_len) * 64u + 24u) * 64u;
        case 6u: /* Ble_LR500Kbit (S=2) */
            return (80u + 256u + 16u + 24u + (pkt_bytes + crc_len) * 16u + 21u) * 64u;
        case 1u: /* Nrf_2Mbit */
            return (1u + (balen + 1u) + pkt_bytes + crc_len) * 4u * 64u;
        case 15u: /* Ieee802154_250Kbit (CRC included in length) */
            return (4u + 1u + pkt_bytes) * 32u * 64u;
        default: /* Nrf_1Mbit */
            return (1u + (balen + 1u) + pkt_bytes + crc_len) * 8u * 64u;
    }
}

static void nrf52_radio_task(cortex_emu_t *emu, nrf52840_state_t *n, uint32_t reg);

static void nrf52_radio_event(cortex_emu_t *emu, nrf52840_state_t *n, uint32_t idx) {
    if (idx >= 32u) return;
    n->radio_events[idx] = 1u;
    if (n->radio_inten & (1u << idx)) cortex_emu_trigger_irq(emu, 1u);
    nrf_fire_ppi(emu, n, 0x40001100u + (idx << 2));
}

static void nrf52_radio_deliver_rx(cortex_emu_t *emu, nrf52840_state_t *n,
                                   const uint8_t *data, uint32_t len, uint32_t rssi_dbm, uint32_t crc_valid) {
    if (len > 258u) len = 258u;
    for (uint32_t i = 0; i < len; i++) {
        cortex_emu_write8(emu, n->radio_packetptr + i, data[i]);
    }
    n->radio_rssisample = rssi_dbm & 0x7Fu;
    n->radio_rxmatch = 0u;
    for (uint32_t a = 0; a < 8u; a++) {
        if (n->radio_rxaddresses & (1u << a)) { n->radio_rxmatch = a; break; }
    }
    uint32_t crc_len = n->radio_crccnf & 3u;
    uint32_t calc_crc = nrf52_radio_crc(n, data, len);
    n->radio_rxcrc = crc_valid ? calc_crc : (calc_crc ^ 1u);
    n->radio_crcstatus = crc_valid ? 1u : 0u;

    nrf52_radio_event(emu, n, 1u); /* ADDRESS */
    if (n->radio_mode == 15u) nrf52_radio_event(emu, n, 14u); /* FRAMESTART */
    if (n->radio_shorts & (1u << 4)) nrf52_radio_task(emu, n, 0x014u); /* ADDRESS_RSSISTART */
    if (n->radio_shorts & (1u << 6)) nrf52_radio_task(emu, n, 0x01Cu); /* ADDRESS_BCSTART */
    if (n->radio_bc_active) {
        n->radio_bc_active = 0u;
        nrf52_radio_event(emu, n, 10u); /* BCMATCH */
    }
    /* BLE Device Address Match (DAB[0..7] / DAP[0..7] / DACNF) on AdvA at bytes [2..7] */
    if ((n->radio_dacnf & 0xFFu) && len >= 8u) {
        uint32_t adv_lo = (uint32_t)data[2] | ((uint32_t)data[3] << 8) |
                          ((uint32_t)data[4] << 16) | ((uint32_t)data[5] << 24);
        uint32_t adv_hi = (uint32_t)data[6] | ((uint32_t)data[7] << 8);
        int matched = 0;
        for (uint32_t i = 0; i < 8u; i++) {
            if (!(n->radio_dacnf & (1u << i))) continue;
            if (n->radio_dab[i] == adv_lo && (n->radio_dap[i] & 0xFFFFu) == adv_hi) {
                n->radio_dai = i;
                matched = 1;
                break;
            }
        }
        nrf52_radio_event(emu, n, matched ? 5u : 6u); /* DEVMATCH : DEVMISS */
    }
    nrf52_radio_event(emu, n, 2u); /* PAYLOAD */
    if (crc_len > 0u) nrf52_radio_event(emu, n, crc_valid ? 12u : 13u); /* CRCOK : CRCERROR */
    n->radio_state = 2u; /* RXIDLE */
    nrf52_radio_event(emu, n, 3u); /* END */
    if (n->radio_mode == 5u || n->radio_mode == 6u || n->radio_mode == 15u) {
        nrf52_radio_event(emu, n, 27u); /* PHYEND */
    }
    if ((n->radio_shorts & (1u << 1)) || ((n->radio_mode >= 5u) && (n->radio_shorts & (1u << 20)))) {
        nrf52_radio_task(emu, n, 0x010u); /* END_DISABLE / PHYEND_DISABLE */
    } else if ((n->radio_shorts & (1u << 5)) || ((n->radio_mode >= 5u) && (n->radio_shorts & (1u << 21)))) {
        nrf52_radio_task(emu, n, 0x008u); /* END_START / PHYEND_START */
    }
}

static void nrf52_radio_task(cortex_emu_t *emu, nrf52840_state_t *n, uint32_t reg) {
    if (!n->radio_power) return;
    uint32_t fast_ru = n->radio_modecnf0 & 1u;
    switch (reg) {
        case 0x000u: /* TASKS_TXEN */
            n->radio_state = 9u; /* TXRU */
            n->radio_phase_rem = fast_ru ? 2624u : 8320u;
            break;
        case 0x004u: /* TASKS_RXEN */
            n->radio_state = 1u; /* RXRU */
            n->radio_phase_rem = fast_ru ? 2624u : 8000u;
            break;
        case 0x008u: /* TASKS_START */
            if (n->radio_state == 10u) { /* TXIDLE -> TX */
                n->radio_state = 11u;
                uint8_t tmp[260];
                for (uint32_t i = 0; i < 4u; i++) tmp[i] = (uint8_t)cortex_emu_read8(emu, n->radio_packetptr + i);
                uint32_t plen = nrf52_radio_pkt_len(n, tmp);
                for (uint32_t i = 0; i < plen; i++) n->radio_tx_buf[i] = (uint8_t)cortex_emu_read8(emu, n->radio_packetptr + i);
                n->radio_tx_len = plen;
                n->radio_tx_crc = nrf52_radio_crc(n, n->radio_tx_buf, plen);
                n->radio_phase_rem = nrf52_radio_air_cycles(n, plen);
                nrf52_radio_event(emu, n, 1u); /* ADDRESS */
                if (n->radio_mode == 15u) nrf52_radio_event(emu, n, 14u); /* FRAMESTART */
                if (n->radio_shorts & (1u << 6)) nrf52_radio_task(emu, n, 0x01Cu); /* ADDRESS_BCSTART */
            } else if (n->radio_state == 2u) { /* RXIDLE -> RX */
                n->radio_state = 3u;
                n->radio_phase_rem = 0u;
                if (n->radio_rx_pending) {
                    n->radio_rx_pending = 0u;
                    nrf52_radio_deliver_rx(emu, n, n->radio_rx_stage, n->radio_rx_pending_len,
                                           n->radio_rx_pending_rssi, n->radio_rx_pending_crc_ok);
                }
            }
            break;
        case 0x00Cu: /* TASKS_STOP */
            if (n->radio_state == 11u) n->radio_state = 10u;
            else if (n->radio_state == 3u) n->radio_state = 2u;
            n->radio_phase_rem = 0u;
            break;
        case 0x010u: /* TASKS_DISABLE */
            if (n->radio_state != 0u) {
                n->radio_state = (n->radio_state >= 9u) ? 12u : 4u; /* TXDISABLE / RXDISABLE */
                n->radio_phase_rem = 384u; /* ~6 us disable */
            }
            break;
        case 0x014u: /* TASKS_RSSISTART */
            n->radio_rssi_rem = 40u;
            break;
        case 0x018u: /* TASKS_RSSISTOP */
            n->radio_rssi_rem = 0u;
            break;
        case 0x01Cu: /* TASKS_BCSTART */ {
            n->radio_bc_active = 1u;
            uint32_t balen = (n->radio_pcnf1 >> 16) & 7u;
            uint32_t bit_cyc = (n->radio_mode == 1u || n->radio_mode == 4u) ? 32u :
                               (n->radio_mode == 15u) ? 256u : 64u;
            uint32_t pre_addr_bits = (1u + balen + 1u) * 8u;
            n->radio_bc_rem = (pre_addr_bits + n->radio_bcc) * bit_cyc;
            break;
        }
        case 0x020u: /* TASKS_BCSTOP */
            n->radio_bc_active = 0u;
            n->radio_bc_rem = 0u;
            break;
        case 0x024u: /* TASKS_EDSTART */
            n->radio_ed_rem = (n->radio_edcnt + 1u) * 8192u; /* 128 us per step */
            break;
        case 0x028u: /* TASKS_EDSTOP */
            if (n->radio_ed_rem) {
                n->radio_ed_rem = 0u;
                nrf52_radio_event(emu, n, 16u); /* EDSTOPPED */
            }
            break;
        case 0x02Cu: /* TASKS_CCASTART */
            n->radio_cca_rem = 8192u; /* 8 symbols = 128 us */
            break;
        case 0x030u: /* TASKS_CCASTOP */
            if (n->radio_cca_rem) {
                n->radio_cca_rem = 0u;
                nrf52_radio_event(emu, n, 19u); /* CCASTOPPED */
            }
            break;
        default:
            break;
    }
}

static void nrf52_radio_tick(cortex_emu_t *emu, nrf52840_state_t *n, uint32_t cycles) {
    if (!n->radio_power) return;
    if (n->radio_rssi_rem) {
        if (cycles >= n->radio_rssi_rem) {
            n->radio_rssi_rem = 0u;
            nrf52_radio_event(emu, n, 7u); /* RSSIEND */
        } else n->radio_rssi_rem -= cycles;
    }
    if (n->radio_bc_active && n->radio_bc_rem) {
        if (cycles >= n->radio_bc_rem) {
            n->radio_bc_rem = 0u;
            n->radio_bc_active = 0u;
            nrf52_radio_event(emu, n, 10u); /* BCMATCH */
        } else n->radio_bc_rem -= cycles;
    }
    if (n->radio_ed_rem) {
        if (cycles >= n->radio_ed_rem) {
            n->radio_ed_rem = 0u;
            nrf52_radio_event(emu, n, 15u); /* EDEND */
            if (n->radio_shorts & (1u << 16)) nrf52_radio_task(emu, n, 0x010u); /* EDEND_DISABLE */
        } else n->radio_ed_rem -= cycles;
    }
    if (n->radio_cca_rem) {
        if (cycles >= n->radio_cca_rem) {
            n->radio_cca_rem = 0u;
            uint32_t ed_thresh = (n->radio_ccactrl >> 8) & 0xFFu;
            if (n->radio_edsample < ed_thresh) {
                nrf52_radio_event(emu, n, 17u); /* CCAIDLE */
                if (n->radio_shorts & (1u << 12)) nrf52_radio_task(emu, n, 0x000u); /* CCAIDLE_TXEN */
                else if (n->radio_shorts & (1u << 17)) nrf52_radio_task(emu, n, 0x00Cu); /* CCAIDLE_STOP */
            } else {
                nrf52_radio_event(emu, n, 18u); /* CCABUSY */
                if (n->radio_shorts & (1u << 13)) nrf52_radio_task(emu, n, 0x010u); /* CCABUSY_DISABLE */
            }
        } else n->radio_cca_rem -= cycles;
    }
    if (n->radio_phase_rem) {
        if (cycles >= n->radio_phase_rem) {
            n->radio_phase_rem = 0u;
            if (n->radio_state == 9u) { /* TXRU -> TXIDLE */
                n->radio_state = 10u;
                nrf52_radio_event(emu, n, 0u);  /* READY */
                nrf52_radio_event(emu, n, 21u); /* TXREADY */
                if ((n->radio_shorts & (1u << 0)) || (n->radio_shorts & (1u << 18))) {
                    nrf52_radio_task(emu, n, 0x008u); /* READY_START / TXREADY_START */
                }
            } else if (n->radio_state == 1u) { /* RXRU -> RXIDLE */
                n->radio_state = 2u;
                nrf52_radio_event(emu, n, 0u);  /* READY */
                nrf52_radio_event(emu, n, 22u); /* RXREADY */
                if ((n->radio_shorts & (1u << 0)) || (n->radio_shorts & (1u << 19))) {
                    nrf52_radio_task(emu, n, 0x008u); /* READY_START / RXREADY_START */
                } else if (n->radio_shorts & (1u << 11)) {
                    nrf52_radio_task(emu, n, 0x02Cu); /* RXREADY_CCASTART */
                } else if (n->radio_shorts & (1u << 15)) {
                    nrf52_radio_task(emu, n, 0x024u); /* READY_EDSTART */
                }
            } else if (n->radio_state == 11u) { /* TX -> TXIDLE */
                n->radio_state = 10u;
                n->radio_tx_count++;
                nrf52_radio_event(emu, n, 2u); /* PAYLOAD */
                nrf52_radio_event(emu, n, 3u); /* END */
                if (n->radio_mode == 5u || n->radio_mode == 6u || n->radio_mode == 15u) {
                    nrf52_radio_event(emu, n, 27u); /* PHYEND */
                }
                if ((n->radio_shorts & (1u << 1)) || ((n->radio_mode >= 5u) && (n->radio_shorts & (1u << 20)))) {
                    nrf52_radio_task(emu, n, 0x010u); /* END_DISABLE / PHYEND_DISABLE */
                } else if ((n->radio_shorts & (1u << 5)) || ((n->radio_mode >= 5u) && (n->radio_shorts & (1u << 21)))) {
                    nrf52_radio_task(emu, n, 0x008u); /* END_START / PHYEND_START */
                }
            } else if (n->radio_state == 4u || n->radio_state == 12u) { /* DISABLE -> DISABLED */
                n->radio_state = 0u;
                nrf52_radio_event(emu, n, 4u); /* DISABLED */
                if (n->radio_shorts & (1u << 8)) nrf52_radio_task(emu, n, 0x018u); /* DISABLED_RSSISTOP */
                if (n->radio_shorts & (1u << 2)) nrf52_radio_task(emu, n, 0x000u); /* DISABLED_TXEN */
                else if (n->radio_shorts & (1u << 3)) nrf52_radio_task(emu, n, 0x004u); /* DISABLED_RXEN */
            }
        } else {
            n->radio_phase_rem -= cycles;
        }
    }
}

static int nrf_timer_index(uint32_t base) {
    switch (base) {
        case 0x40008000u: return 0;
        case 0x40009000u: return 1;
        case 0x4000A000u: return 2;
        case 0x4001A000u: return 3;
        case 0x4001B000u: return 4;
        default: return -1;
    }
}
static int nrf_rtc_index(uint32_t base) {
    switch (base) {
        case 0x4000B000u: return 0;
        case 0x40011000u: return 1;
        case 0x40024000u: return 2;
        default: return -1;
    }
}
static int nrf_pwm_index(uint32_t base) {
    switch (base) {
        case 0x4001C000u: return 0;
        case 0x40021000u: return 1;
        case 0x40022000u: return 2;
        case 0x4002D000u: return 3;
        default: return -1;
    }
}
static int nrf_spim_index(uint32_t base) {
    switch (base) {
        case 0x40003000u: return 0;
        case 0x40004000u: return 1;
        case 0x40023000u: return 2;
        case 0x4002F000u: return 3;
        default: return -1;
    }
}

uint32_t emu_nrf52840_read(cortex_emu_t *emu, uint32_t addr) {
    nrf52840_state_t *n = nrf_state(emu);
    if (!n) return 0u;

    /* FICR (0x10000000) & UICR (0x10001000) */
    if (addr >= 0x10000000u && addr < 0x10001000u) {
        switch (addr - 0x10000000u) {
            case 0x010u: return 4096u;      /* CODEPAGESIZE */
            case 0x014u: return 256u;       /* CODESIZE */
            case 0x060u: return 0x6E7D4410u;/* DEVICEID[0] */
            case 0x064u: return 0x3B86801Eu;/* DEVICEID[1] */
            case 0x100u: return 0x00052840u;/* INFO.PART */
            case 0x104u: return 0x41414430u;/* INFO.VARIANT */
            case 0x108u: return 0x00002004u;/* INFO.PACKAGE */
            case 0x10Cu: return 256u;       /* INFO.RAM */
            case 0x110u: return 1024u;      /* INFO.FLASH */
            default: return 0xFFFFFFFFu;
        }
    }
    if (addr >= 0x10001000u && addr < 0x10002000u) {
        switch (addr - 0x10001000u) {
            case 0x200u: case 0x204u: return 0x00000012u; /* PSELRESET */
            case 0x208u: return 0xFFFFFFFFu;              /* APPROTECT unlocked */
            case 0x20Cu: return 0xFFFFFFFEu;              /* NFCPINS GPIO */
            case 0x304u: return 0xFFFFFFFDu;              /* REGOUT0 3.3V */
            default: return 0xFFFFFFFFu;
        }
    }

    /* GPIO P0 (0x50000000..0x500007FF) & P1 (0x50000300 base -> regs at 0x50000800..0x50000AFF) */
    if (addr >= 0x50000000u && addr < 0x50000B00u) {
        unsigned p = (addr >= 0x50000800u) ? 1u : 0u;
        uint32_t reg = addr - (p ? 0x50000300u : 0x50000000u);
        if (reg == 0x504u) return n->gpio_out[p];
        if (reg == 0x510u) return (n->gpio_out[p] & n->gpio_dir[p]) | (n->gpio_in_ext[p] & ~n->gpio_dir[p]);
        if (reg == 0x514u) return n->gpio_dir[p];
        if (reg >= 0x700u && reg < 0x780u) return n->gpio_cnf[p][(reg - 0x700u) >> 2];
        return 0u;
    }

    uint32_t base = addr & 0xFFFFF000u;
    uint32_t reg  = addr & 0x00000FFCu;

    /* CLOCK / POWER (0x40000000) */
    if (base == 0x40000000u) {
        switch (reg) {
            case 0x100u: return n->ev_hfclkstarted;
            case 0x104u: return n->ev_lfclkstarted;
            case 0x400u: return n->resetreas;
            case 0x40Cu: return n->hfclkstat;
            case 0x418u: return n->lfclkstat;
            case 0x518u: return n->lfclksrc;
            default: return 0u;
        }
    }
    /* RADIO (0x40001000) */
    if (base == 0x40001000u) {
        if (reg >= 0x100u && reg < 0x180u) return n->radio_events[(reg - 0x100u) >> 2];
        if (reg >= 0x600u && reg < 0x620u) return n->radio_dab[(reg - 0x600u) >> 2];
        if (reg >= 0x620u && reg < 0x640u) return n->radio_dap[(reg - 0x620u) >> 2];
        switch (reg) {
            case 0x200u: return n->radio_shorts;
            case 0x304u: case 0x308u: return n->radio_inten;
            case 0x400u: return n->radio_crcstatus;
            case 0x408u: return n->radio_rxmatch;
            case 0x40Cu: return n->radio_rxcrc;
            case 0x410u: return n->radio_dai;
            case 0x414u: return n->radio_pdustat;
            case 0x504u: return n->radio_packetptr;
            case 0x508u: return n->radio_freq;
            case 0x50Cu: return n->radio_txpower;
            case 0x510u: return n->radio_mode;
            case 0x514u: return n->radio_pcnf0;
            case 0x518u: return n->radio_pcnf1;
            case 0x51Cu: return n->radio_base0;
            case 0x520u: return n->radio_base1;
            case 0x524u: return n->radio_prefix0;
            case 0x528u: return n->radio_prefix1;
            case 0x52Cu: return n->radio_txaddress;
            case 0x530u: return n->radio_rxaddresses;
            case 0x534u: return n->radio_crccnf;
            case 0x538u: return n->radio_crcpoly;
            case 0x53Cu: return n->radio_crcinit;
            case 0x544u: return n->radio_tifs;
            case 0x548u: return n->radio_rssisample;
            case 0x550u: return n->radio_state;
            case 0x554u: return n->radio_datawhiteiv;
            case 0x560u: return n->radio_bcc;
            case 0x640u: return n->radio_dacnf;
            case 0x644u: return n->radio_mhrmatchconf;
            case 0x648u: return n->radio_mhrmatchmas;
            case 0x650u: return n->radio_modecnf0;
            case 0x660u: return n->radio_sfd;
            case 0x664u: return n->radio_edcnt;
            case 0x668u: return n->radio_edsample;
            case 0x66Cu: return n->radio_ccactrl;
            case 0xFFCu: return n->radio_power;
            default: return 0u;
        }
    }
    /* UARTE0 (0x40002000) & UARTE1 (0x40028000) */
    if (base == 0x40002000u || base == 0x40028000u) {
        nrf_uarte_t *u = &n->uarte[base == 0x40028000u ? 1 : 0];
        switch (reg) {
            case 0x110u: return u->ev_endrx;
            case 0x120u: return u->ev_endtx;
            case 0x500u: return u->enable;
            case 0x50Cu: return u->psel_txd;
            case 0x514u: return u->psel_rxd;
            case 0x524u: return u->baudrate;
            case 0x53Cu: return u->rxd_amount;
            case 0x54Cu: return u->txd_amount;
            default: return 0u;
        }
    }
    /* SPIM0..3 */
    int si = nrf_spim_index(base);
    if (si >= 0) {
        nrf_spim_t *s = &n->spim[si];
        switch (reg) {
            case 0x118u: return s->ev_end;
            case 0x500u: return s->enable;
            case 0x508u: return s->psel_sck;
            case 0x50Cu: return s->psel_mosi;
            case 0x510u: return s->psel_miso;
            case 0x524u: return s->freq;
            case 0x54Cu: return s->txd_amount;
            case 0x53Cu: return s->rxd_amount;
            case 0x554u: return s->config;
            default: return 0u;
        }
    }
    /* GPIOTE (0x40006000) */
    if (base == 0x40006000u) {
        if (reg >= 0x100u && reg < 0x120u) return n->gpiote_ev_in[(reg - 0x100u) >> 2];
        if (reg >= 0x510u && reg < 0x530u) return n->gpiote_cfg[(reg - 0x510u) >> 2];
        return 0u;
    }
    /* SAADC (0x40007000) */
    if (base == 0x40007000u) {
        switch (reg) {
            case 0x100u: return n->saadc_ev_started;
            case 0x104u: return n->saadc_ev_end;
            case 0x110u: return n->saadc_ev_cal;
            case 0x500u: return n->saadc_enable;
            case 0x510u: return n->saadc_pselp;
            case 0x5F0u: return n->saadc_res;
            default: return 0u;
        }
    }
    /* TIMER0..4 */
    int ti = nrf_timer_index(base);
    if (ti >= 0) {
        nrf_timer_t *t = &n->tim[ti];
        if (reg >= 0x140u && reg < 0x158u) return t->events_compare[(reg - 0x140u) >> 2];
        if (reg >= 0x540u && reg < 0x558u) return t->cc[(reg - 0x540u) >> 2];
        if (reg == 0x200u) return t->shorts;
        if (reg == 0x304u) return t->inten;
        if (reg == 0x504u) return t->mode;
        if (reg == 0x508u) return t->bitmode;
        if (reg == 0x510u) return t->prescaler;
        return 0u;
    }
    /* RTC0..2 */
    int ri = nrf_rtc_index(base);
    if (ri >= 0) {
        nrf_rtc_t *r = &n->rtc[ri];
        if (reg >= 0x140u && reg < 0x150u) return r->events_compare[(reg - 0x140u) >> 2];
        if (reg == 0x504u) return r->counter & 0xFFFFFFu;
        if (reg == 0x508u) return r->prescaler;
        if (reg >= 0x540u && reg < 0x550u) return r->cc[(reg - 0x540u) >> 2];
        return 0u;
    }
    /* TEMP (0x4000C000) */
    if (base == 0x4000C000u) {
        if (reg == 0x100u) return n->temp_ev_rdy;
        if (reg == 0x508u) return (uint32_t)n->temp_val;
        return 0u;
    }
    /* RNG (0x4000D000) */
    if (base == 0x4000D000u) {
        if (reg == 0x100u) return n->rng_ev_rdy;
        if (reg == 0x504u) return n->rng_config;
        if (reg == 0x508u) return n->rng_val & 0xFFu;
        return 0u;
    }
    /* ECB (0x4000E000) */
    if (base == 0x4000E000u) {
        if (reg == 0x100u) return n->ecb_ev_end;
        if (reg == 0x504u) return n->ecb_dataptr;
        return 0u;
    }
    /* QDEC (0x40012000) & COMP (0x40013000) */
    if (base == 0x40012000u) {
        if (reg == 0x500u) return n->qdec_enable;
        if (reg == 0x514u) return n->qdec_acc;
        return 0u;
    }
    if (base == 0x40013000u) {
        if (reg == 0x100u) return n->comp_ev_ready;
        if (reg == 0x104u) return n->comp_ev_down;
        if (reg == 0x108u) return n->comp_ev_up;
        if (reg == 0x500u) return n->comp_enable;
        return 0u;
    }
    /* PWM0..3 */
    int pi = nrf_pwm_index(base);
    if (pi >= 0) {
        nrf_pwm_t *p = &n->pwm[pi];
        if (reg == 0x110u) return p->ev_seqend0;
        if (reg == 0x500u) return p->enable;
        return 0u;
    }
    /* NVMC (0x4001E000) */
    if (base == 0x4001E000u) {
        if (reg == 0x400u || reg == 0x408u) return 1u; /* READY = 1 */
        if (reg == 0x504u) return n->nvmc_config;
        if (reg == 0x540u) return n->nvmc_icache;
        return 0u;
    }
    /* PPI (0x4001F000) */
    if (base == 0x4001F000u) {
        if (reg == 0x500u) return n->ppi_chen;
        if (reg >= 0x510u && reg < 0x5B0u) {
            unsigned idx = (reg - 0x510u) >> 3;
            return ((reg - 0x510u) & 4u) ? n->ppi_tep[idx] : n->ppi_eep[idx];
        }
        return 0u;
    }
    if (base == 0x40027000u) return (reg == 0x500u) ? n->usbd_enable : 0u;
    return 0u;
}

void emu_nrf52840_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    nrf52840_state_t *n = nrf_state(emu);
    if (!n) return;

    /* GPIO P0 (0x50000000..0x500007FF) & P1 (0x50000300 base -> regs at 0x50000800..0x50000AFF) */
    if (addr >= 0x50000000u && addr < 0x50000B00u) {
        unsigned p = (addr >= 0x50000800u) ? 1u : 0u;
        uint32_t reg = addr - (p ? 0x50000300u : 0x50000000u);
        if (reg == 0x504u) n->gpio_out[p] = val;
        else if (reg == 0x508u) n->gpio_out[p] |= val;
        else if (reg == 0x50Cu) n->gpio_out[p] &= ~val;
        else if (reg == 0x514u) n->gpio_dir[p] = val;
        else if (reg == 0x518u) n->gpio_dir[p] |= val;
        else if (reg == 0x51Cu) n->gpio_dir[p] &= ~val;
        else if (reg >= 0x700u && reg < 0x780u) {
            unsigned pin = (reg - 0x700u) >> 2;
            n->gpio_cnf[p][pin] = val;
            if (val & 1u) n->gpio_dir[p] |= (1u << pin);
            else n->gpio_dir[p] &= ~(1u << pin);
        }
        return;
    }

    uint32_t base = addr & 0xFFFFF000u;
    uint32_t reg  = addr & 0x00000FFCu;

    /* CLOCK / POWER (0x40000000) */
    if (base == 0x40000000u) {
        if (reg == 0x000u && val) { n->hfclkstat = 0x00010001u; n->ev_hfclkstarted = 1u; }
        else if (reg == 0x004u && val) { n->hfclkstat = 0x00010000u; }
        else if (reg == 0x008u && val) { n->lfclkstat = 0x00010000u | (n->lfclksrc & 3u); n->ev_lfclkstarted = 1u; }
        else if (reg == 0x00Cu && val) { n->lfclkstat = 0u; }
        else if (reg == 0x100u) n->ev_hfclkstarted = val;
        else if (reg == 0x104u) n->ev_lfclkstarted = val;
        else if (reg == 0x400u) n->resetreas &= ~val;
        else if (reg == 0x518u) n->lfclksrc = val & 3u;
        return;
    }
    /* RADIO (0x40001000) */
    if (base == 0x40001000u) {
        if (reg == 0xFFCu) {
            uint32_t pwr = val & 1u;
            if (!pwr) nrf52_radio_reset_regs(n);
            n->radio_power = pwr;
            return;
        }
        if (!n->radio_power) return;
        if (reg < 0x040u && val) { nrf52_radio_task(emu, n, reg); return; }
        if (reg >= 0x100u && reg < 0x180u) { n->radio_events[(reg - 0x100u) >> 2] = val & 1u; return; }
        if (reg >= 0x600u && reg < 0x620u) { n->radio_dab[(reg - 0x600u) >> 2] = val; return; }
        if (reg >= 0x620u && reg < 0x640u) { n->radio_dap[(reg - 0x620u) >> 2] = val & 0xFFFFu; return; }
        switch (reg) {
            case 0x200u: n->radio_shorts = val; break;
            case 0x304u: n->radio_inten |= val; break;
            case 0x308u: n->radio_inten &= ~val; break;
            case 0x504u: n->radio_packetptr = val; break;
            case 0x508u: n->radio_freq = val & 0x17Fu; break;
            case 0x50Cu: n->radio_txpower = val & 0xFFu; break;
            case 0x510u: n->radio_mode = val & 0xFu; break;
            case 0x514u: n->radio_pcnf0 = val; break;
            case 0x518u: n->radio_pcnf1 = val; break;
            case 0x51Cu: n->radio_base0 = val; break;
            case 0x520u: n->radio_base1 = val; break;
            case 0x524u: n->radio_prefix0 = val; break;
            case 0x528u: n->radio_prefix1 = val; break;
            case 0x52Cu: n->radio_txaddress = val & 7u; break;
            case 0x530u: n->radio_rxaddresses = val & 0xFFu; break;
            case 0x534u: n->radio_crccnf = val & 0x303u; break;
            case 0x538u: n->radio_crcpoly = val & 0xFFFFFFu; break;
            case 0x53Cu: n->radio_crcinit = val & 0xFFFFFFu; break;
            case 0x544u: n->radio_tifs = val & 0x3FFu; break;
            case 0x554u: n->radio_datawhiteiv = val & 0x7Fu; break;
            case 0x560u: n->radio_bcc = val; break;
            case 0x640u: n->radio_dacnf = val & 0xFFFFu; break;
            case 0x644u: n->radio_mhrmatchconf = val; break;
            case 0x648u: n->radio_mhrmatchmas = val; break;
            case 0x650u: n->radio_modecnf0 = val; break;
            case 0x660u: n->radio_sfd = val & 0xFFu; break;
            case 0x664u: n->radio_edcnt = val & 0x1FFFFFu; break;
            case 0x66Cu: n->radio_ccactrl = val; break;
            default: break;
        }
        return;
    }
    /* UARTE0 / UARTE1 */
    if (base == 0x40002000u || base == 0x40028000u) {
        nrf_uarte_t *u = &n->uarte[base == 0x40028000u ? 1 : 0];
        if (reg == 0x008u && val && u->enable == 8u) { u->txd_amount = u->txd_maxcnt; u->ev_endtx = 1u; }
        else if (reg == 0x110u) u->ev_endrx = val;
        else if (reg == 0x120u) u->ev_endtx = val;
        else if (reg == 0x500u) u->enable = val;
        else if (reg == 0x50Cu) u->psel_txd = val;
        else if (reg == 0x514u) u->psel_rxd = val;
        else if (reg == 0x524u) u->baudrate = val;
        else if (reg == 0x534u) u->rxd_ptr = val;
        else if (reg == 0x538u) u->rxd_maxcnt = val;
        else if (reg == 0x544u) u->txd_ptr = val;
        else if (reg == 0x548u) u->txd_maxcnt = val;
        return;
    }
    /* SPIM0..3 */
    int si = nrf_spim_index(base);
    if (si >= 0) {
        nrf_spim_t *s = &n->spim[si];
        if (reg == 0x010u && val && s->enable == 7u && !(s->psel_sck & 0x80000000u)) {
            s->txd_amount = s->txd_maxcnt;
            s->rxd_amount = s->rxd_maxcnt;
            s->ev_end = 1u;
        } else if (reg == 0x118u) s->ev_end = val;
        else if (reg == 0x500u) s->enable = val;
        else if (reg == 0x508u) s->psel_sck = val;
        else if (reg == 0x50Cu) s->psel_mosi = val;
        else if (reg == 0x510u) s->psel_miso = val;
        else if (reg == 0x524u) s->freq = val;
        else if (reg == 0x534u) s->rxd_ptr = val;
        else if (reg == 0x538u) s->rxd_maxcnt = val;
        else if (reg == 0x544u) s->txd_ptr = val;
        else if (reg == 0x548u) s->txd_maxcnt = val;
        else if (reg == 0x554u) s->config = val;
        return;
    }
    /* GPIOTE (0x40006000) */
    if (base == 0x40006000u) {
        if (reg < 0x20u && val) {
            unsigned ch = reg >> 2;
            uint32_t cfg = n->gpiote_cfg[ch];
            if ((cfg & 3u) == 3u) {
                unsigned pin = (cfg >> 8) & 31u, port = (cfg >> 13) & 1u, pol = (cfg >> 16) & 3u;
                n->gpio_dir[port] |= (1u << pin);
                if (pol == 1u) n->gpio_out[port] |= (1u << pin);
                else if (pol == 2u) n->gpio_out[port] &= ~(1u << pin);
                else if (pol == 3u) n->gpio_out[port] ^= (1u << pin);
            }
        } else if (reg >= 0x100u && reg < 0x120u) n->gpiote_ev_in[(reg - 0x100u) >> 2] = val;
        else if (reg >= 0x510u && reg < 0x530u) n->gpiote_cfg[(reg - 0x510u) >> 2] = val;
        return;
    }
    /* SAADC (0x40007000) */
    if (base == 0x40007000u) {
        if (reg == 0x000u && val) n->saadc_ev_started = 1u;
        else if (reg == 0x004u && val && n->saadc_enable) {
            uint32_t ch = n->saadc_pselp & 0xFu;
            uint32_t mv = n->saadc_ch_mv[ch];
            int16_t raw = (int16_t)((mv * 4095u + 1800u) / 3600u);
            if (n->saadc_res_ptr >= emu->sram_base && n->saadc_res_ptr + 2u <= emu->sram_base + emu->sram_size) {
                uint32_t off = n->saadc_res_ptr - emu->sram_base;
                emu->sram_ptr[off] = (uint8_t)(raw & 0xFF);
                emu->sram_ptr[off + 1u] = (uint8_t)((raw >> 8) & 0xFF);
            }
            n->saadc_ev_end = 1u;
        } else if (reg == 0x00Cu && val) n->saadc_ev_cal = 1u;
        else if (reg == 0x100u) n->saadc_ev_started = val;
        else if (reg == 0x104u) n->saadc_ev_end = val;
        else if (reg == 0x110u) n->saadc_ev_cal = val;
        else if (reg == 0x500u) n->saadc_enable = val & 1u;
        else if (reg == 0x510u) n->saadc_pselp = val;
        else if (reg == 0x514u) n->saadc_pseln = val;
        else if (reg == 0x518u) n->saadc_cfg = val;
        else if (reg == 0x5F0u) n->saadc_res = val;
        else if (reg == 0x62Cu) n->saadc_res_ptr = val;
        else if (reg == 0x630u) n->saadc_res_maxcnt = val;
        return;
    }
    /* TIMER0..4 */
    int ti = nrf_timer_index(base);
    if (ti >= 0) {
        nrf_timer_t *t = &n->tim[ti];
        if (reg == 0x000u && val) t->running = 1u;
        else if (reg == 0x004u && val) t->running = 0u;
        else if (reg == 0x008u && val && t->running && t->mode == 1u) t->counter++;
        else if (reg == 0x00Cu && val) { t->counter = 0u; t->acc = 0u; }
        else if (reg >= 0x040u && reg < 0x058u && val) t->cc[(reg - 0x040u) >> 2] = t->counter;
        else if (reg >= 0x140u && reg < 0x158u) t->events_compare[(reg - 0x140u) >> 2] = val;
        else if (reg == 0x200u) t->shorts = val;
        else if (reg == 0x304u) t->inten |= val;
        else if (reg == 0x308u) t->inten &= ~val;
        else if (reg == 0x504u) t->mode = val & 3u;
        else if (reg == 0x508u) t->bitmode = val & 3u;
        else if (reg == 0x510u) t->prescaler = val & 0xFu;
        else if (reg >= 0x540u && reg < 0x558u) t->cc[(reg - 0x540u) >> 2] = val;
        return;
    }
    /* RTC0..2 */
    int ri = nrf_rtc_index(base);
    if (ri >= 0) {
        nrf_rtc_t *r = &n->rtc[ri];
        if (reg == 0x000u && val) r->running = 1u;
        else if (reg == 0x004u && val) r->running = 0u;
        else if (reg == 0x008u && val) { r->counter = 0u; r->acc = 0u; }
        else if (reg >= 0x140u && reg < 0x150u) r->events_compare[(reg - 0x140u) >> 2] = val;
        else if (reg == 0x304u) r->inten |= val;
        else if (reg == 0x308u) r->inten &= ~val;
        else if (reg == 0x344u) r->evten |= val;
        else if (reg == 0x348u) r->evten &= ~val;
        else if (reg == 0x508u) r->prescaler = val & 0xFFFu;
        else if (reg >= 0x540u && reg < 0x550u) r->cc[(reg - 0x540u) >> 2] = val & 0xFFFFFFu;
        return;
    }
    /* TEMP */
    if (base == 0x4000C000u) {
        if (reg == 0x000u && val) n->temp_ev_rdy = 1u;
        else if (reg == 0x100u) n->temp_ev_rdy = val;
        return;
    }
    /* RNG */
    if (base == 0x4000D000u) {
        if (reg == 0x000u && val) { n->rng_running = 1u; n->rng_ev_rdy = 1u; }
        else if (reg == 0x004u && val) n->rng_running = 0u;
        else if (reg == 0x100u) {
            n->rng_ev_rdy = val;
            if (val == 0u && n->rng_running) {
                uint32_t x = n->rng_state;
                x ^= x << 13; x ^= x >> 17; x ^= x << 5;
                n->rng_state = x;
                n->rng_val = x & 0xFFu;
                n->rng_ev_rdy = 1u;
            }
        } else if (reg == 0x504u) n->rng_config = val & 1u;
        return;
    }
    /* ECB AES-128 */
    if (base == 0x4000E000u) {
        if (reg == 0x504u) n->ecb_dataptr = val;
        else if (reg == 0x100u) n->ecb_ev_end = val;
        else if (reg == 0x000u && val) {
            if (n->ecb_dataptr >= emu->sram_base && n->ecb_dataptr + 48u <= emu->sram_base + emu->sram_size) {
                uint8_t *p = emu->sram_ptr + (n->ecb_dataptr - emu->sram_base);
                nrf_aes128_ecb(p, p + 16, p + 32);
            }
            n->ecb_ev_end = 1u;
        }
        return;
    }
    /* QDEC / COMP */
    if (base == 0x40012000u) {
        if (reg == 0x500u) n->qdec_enable = val & 1u;
        else if (reg == 0x508u) n->qdec_sampleper = val;
        else if (reg == 0x51Cu) n->qdec_psel_led = val;
        else if (reg == 0x520u) n->qdec_psel_a = val;
        else if (reg == 0x524u) n->qdec_psel_b = val;
        return;
    }
    if (base == 0x40013000u) {
        if (reg == 0x000u && val) n->comp_ev_ready = 1u;
        else if (reg == 0x100u) n->comp_ev_ready = val;
        else if (reg == 0x104u) n->comp_ev_down = val;
        else if (reg == 0x108u) n->comp_ev_up = val;
        else if (reg == 0x500u) n->comp_enable = val;
        else if (reg == 0x504u) n->comp_psel = val;
        else if (reg == 0x508u) n->comp_refsel = val;
        else if (reg == 0x530u) n->comp_th = val;
        return;
    }
    /* PWM0..3 */
    int pi = nrf_pwm_index(base);
    if (pi >= 0) {
        nrf_pwm_t *p = &n->pwm[pi];
        if (reg == 0x008u && val && p->enable) p->ev_seqend0 = 1u;
        else if (reg == 0x110u) p->ev_seqend0 = val;
        else if (reg == 0x500u) p->enable = val & 1u;
        else if (reg == 0x504u) p->mode = val;
        else if (reg == 0x508u) p->countertop = val;
        else if (reg == 0x50Cu) p->prescaler = val;
        else if (reg == 0x510u) p->decoder = val;
        else if (reg == 0x514u) p->loop = val;
        else if (reg == 0x520u) p->seq0_ptr = val;
        else if (reg == 0x524u) p->seq0_cnt = val;
        else if (reg >= 0x560u && reg < 0x570u) p->psel_out[(reg - 0x560u) >> 2] = val;
        return;
    }
    /* NVMC (0x4001E000) */
    if (base == 0x4001E000u) {
        if (reg == 0x504u) n->nvmc_config = val & 3u;
        else if (reg == 0x50Cu && n->nvmc_config == 2u) {
            uint32_t paddr = val & ~0xFFFu;
            if (paddr + 4096u <= emu->flash_size && emu->flash_ptr) {
                memset(emu->flash_ptr + paddr, 0xFF, 4096u);
            }
        } else if (reg == 0x540u) n->nvmc_icache = val;
        return;
    }
    /* PPI (0x4001F000) */
    if (base == 0x4001F000u) {
        if (reg == 0x500u) n->ppi_chen = val;
        else if (reg == 0x504u) n->ppi_chen |= val;
        else if (reg == 0x508u) n->ppi_chen &= ~val;
        else if (reg >= 0x510u && reg < 0x5B0u) {
            unsigned idx = (reg - 0x510u) >> 3;
            if ((reg - 0x510u) & 4u) n->ppi_tep[idx] = val;
            else n->ppi_eep[idx] = val;
        }
        return;
    }
    if (base == 0x40027000u && reg == 0x500u) n->usbd_enable = val;
}

int emu_nrf52840_flash_write32(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    nrf52840_state_t *n = emu->nrf52840;
    if (!n || n->nvmc_config != 1u || addr + 4u > emu->flash_size || !emu->flash_ptr) return 0;
    uint32_t cur = mem_load32(emu->flash_ptr, addr);
    mem_store32(emu->flash_ptr, addr, cur & val);
    return 1;
}

void emu_nrf52840_tick(cortex_emu_t *emu, uint32_t cycles) {
    nrf52840_state_t *n = emu->nrf52840;
    if (!n || !cycles) return;

    static const uint32_t tim_bases[5] = {0x40008000u, 0x40009000u, 0x4000A000u, 0x4001A000u, 0x4001B000u};
    static const uint32_t tim_irqs[5]  = {8u, 9u, 10u, 26u, 27u};
    for (int i = 0; i < 5; i++) {
        nrf_timer_t *t = &n->tim[i];
        if (!t->running || t->mode != 0u) continue;
        /* Timer base clock is 16 MHz (= 64 MHz / 4), divided by 2^prescaler */
        uint32_t div = 4u << (t->prescaler & 0xFu);
        t->acc += cycles;
        uint32_t steps = t->acc / div;
        t->acc %= div;
        if (!steps) continue;
        uint32_t prev = t->counter;
        t->counter += steps;
        for (int c = 0; c < 6; c++) {
            if (t->cc[c] > 0u && prev < t->cc[c] && t->counter >= t->cc[c]) {
                t->events_compare[c] = 1u;
                if (t->inten & (1u << (16 + c))) cortex_emu_trigger_irq(emu, tim_irqs[i]);
                nrf_fire_ppi(emu, n, tim_bases[i] + 0x140u + (uint32_t)c * 4u);
                if (t->shorts & (1u << c)) t->counter = 0u;
                if (t->shorts & (1u << (8 + c))) t->running = 0u;
            }
        }
    }

    nrf52_radio_tick(emu, n, cycles);

    static const uint32_t rtc_irqs[3] = {11u, 17u, 36u};
    for (int i = 0; i < 3; i++) {
        nrf_rtc_t *r = &n->rtc[i];
        if (!r->running) continue;
        /* 32.768 kHz relative to 64 MHz = 1953 cycles/tick */
        uint32_t div = 1953u * (r->prescaler + 1u);
        r->acc += cycles;
        uint32_t steps = r->acc / div;
        r->acc %= div;
        if (!steps) continue;
        uint32_t prev = r->counter;
        r->counter = (r->counter + steps) & 0xFFFFFFu;
        for (int c = 0; c < 4; c++) {
            if (r->cc[c] > 0u && prev < r->cc[c] && r->counter >= r->cc[c]) {
                r->events_compare[c] = 1u;
                if (r->inten & (1u << (16 + c))) cortex_emu_trigger_irq(emu, rtc_irqs[i]);
            }
        }
    }
}

uint32_t cortex_emu_nrf52_radio_tx_count(const cortex_emu_t *emu) {
    return (emu && emu->nrf52840) ? emu->nrf52840->radio_tx_count : 0u;
}

uint32_t cortex_emu_nrf52_radio_tx_len(const cortex_emu_t *emu) {
    return (emu && emu->nrf52840) ? emu->nrf52840->radio_tx_len : 0u;
}

uint32_t cortex_emu_nrf52_radio_tx_crc(const cortex_emu_t *emu) {
    return (emu && emu->nrf52840) ? emu->nrf52840->radio_tx_crc : 0u;
}

uint32_t cortex_emu_nrf52_radio_tx_byte(const cortex_emu_t *emu, uint32_t index) {
    if (!emu || !emu->nrf52840 || index >= emu->nrf52840->radio_tx_len) return 0u;
    return emu->nrf52840->radio_tx_buf[index];
}

int32_t cortex_emu_nrf52_radio_inject_rx_word(cortex_emu_t *emu, uint32_t word_index, uint32_t value) {
    nrf52840_state_t *n = nrf_state(emu);
    if (!n || word_index >= 65u) return -1;
    uint32_t off = word_index * 4u;
    n->radio_rx_stage[off + 0u] = (uint8_t)(value & 0xFFu);
    n->radio_rx_stage[off + 1u] = (uint8_t)((value >> 8) & 0xFFu);
    n->radio_rx_stage[off + 2u] = (uint8_t)((value >> 16) & 0xFFu);
    n->radio_rx_stage[off + 3u] = (uint8_t)((value >> 24) & 0xFFu);
    return 0;
}

int32_t cortex_emu_nrf52_radio_commit_rx(cortex_emu_t *emu, uint32_t len, uint32_t rssi_dbm, uint32_t crc_valid) {
    nrf52840_state_t *n = nrf_state(emu);
    if (!n || len > 258u) return -1;
    if (n->radio_state == 3u) {
        nrf52_radio_deliver_rx(emu, n, n->radio_rx_stage, len, rssi_dbm, crc_valid);
        return 1;
    }
    n->radio_rx_pending = 1u;
    n->radio_rx_pending_len = len;
    n->radio_rx_pending_rssi = rssi_dbm;
    n->radio_rx_pending_crc_ok = crc_valid;
    return 0;
}

int32_t cortex_emu_nrf52_radio_inject_rx(cortex_emu_t *emu, const uint8_t *data, uint32_t len, uint32_t rssi_dbm, uint32_t crc_valid) {
    nrf52840_state_t *n = nrf_state(emu);
    if (!n || !data || len > 258u) return -1;
    memcpy(n->radio_rx_stage, data, len);
    return cortex_emu_nrf52_radio_commit_rx(emu, len, rssi_dbm, crc_valid);
}
