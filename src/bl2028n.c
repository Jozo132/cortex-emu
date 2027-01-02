/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include "emu_aes128.h"
#include <stdlib.h>
#include <string.h>

enum { I2C1 = 0x802300, IRDA_BASE = 0x802400, I2C2 = 0x802600, SPI_BASE = 0x802700, SDIO_BASE = 0x802d00, LA_BASE = 0x808000, MPB_BASE = 0x01060000, AGC_UCODE_BASE = 0x0100a000, I2C_EN = 1, I2C_START = 2, I2C_STOP = 4, I2C_SI = 1 << 16, I2C_BUSY = 1 << 19 };
enum { GPIO_BASE = 0x802800, UART1_BASE = 0x802100, UART2_BASE = 0x802200, CHIP_ID = 0x800000 };
enum { FLASH_BASE = 0x803000, FLASH_SIZE = 0x400000, CODE_SIZE = 0x210000 };
enum { GPIO_COUNT = 29, TX_READY = 1u << 20 };
enum { TIMERS = 0x802a00, TIMER_BANK_SIZE = 0x40 };
enum { TIMER_FAST_HZ = 26000000, TIMER_NOMINAL_HZ = 32000, TIMER_CUCO_HZ = 29012 };
enum { ICU = 0x802000, IQ_MAX_PAIRS = 4096 };
static const uint32_t pads = 0x15f3cfc3u;

typedef struct {
    bool attached, unlocked;
    uint8_t address, command[6], used, sample[21], fifo[64], head, count;
    uint32_t config[12];
} meter_link;

typedef struct {
    uint32_t period[3], counter[3], control, selected, latch;
    unsigned capture_ticks;
    uint64_t phase;
} timer_bank;

typedef struct {
    emu_machine_t *machine;
    const emu_bus_t *bus;
    uint64_t mac_ticks, mac_phase, tsf_offset;
    uint32_t random_enabled, random_word;
    bool random_ready;
    uint32_t modem_stat[27], modem[40], agc[44], phy_control, agc_ucode[512];
    uint32_t ble[101], ip[99], ble_xvr[80];
    uint32_t watchdog, watchdog_key, watchdog_remaining, watchdog_resets;
    uint64_t watchdog_phase;
    uint32_t cal_config, cal_enable, cal_seconds, cal_subticks, cal_disabled_ticks;
    uint64_t cal_phase;
    uint32_t mpb_ctrl[12], mpb_txvec[19];
    uint32_t station[1024][2];
    uint32_t adc_sources, adc_phase;
    uint16_t adc_input[16];
    bool adc_irq;
    uint32_t adc[5], mac[0x560 / 4], mac_mib[256], mac_irq[9], mac_aux, doze, airtime[3], mac_dma[17];
    uint32_t pwm[3][12], pwm_counter[3][2];
    uint64_t pwm_phase[3];
    uint32_t dma[6][8], dma_left[6], dma_status, dma_next, dma_active, dma_fixed, dma_last;
    uint8_t *physical, *code;
    uint8_t program[32], queued;
    uint32_t flash_cmd, flash_id, flash_config, flash_status, status_byte, cursor, remaining;
    uint32_t hz;
    unsigned timer_profile, timer_accesses;
    timer_bank timers[2];
    uint32_t pins[GPIO_COUNT];
    uint32_t i2c_config, i2c_data, i2c2[3], spi[4], irda[4], sdio[14], la[5];
    uint32_t clocks[7], interrupt_enable[5], uart[2][8], gpio_mux[3], gpio_irq, gpio_mode[2], gpio_pending, gpio_extra;
    uint32_t system[89];
    uint32_t inputs, radio_control, radio_tail, radio[0x400 / 4];
    int16_t iq_source[IQ_MAX_PAIRS * 2];
    uint32_t iq_pairs, iq_frozen_smpsrc5;
    uint64_t iq_origin;
    meter_link meter[2];
    uint8_t last_tx[2];
    uint32_t tx_count[2];
} bl2028n;

static void mac_reset(bl2028n *d) {
    d->tsf_offset = 0 - d->mac_ticks / 40;
    memset(d->mac, 0, sizeof d->mac);
    memset(d->mac_mib, 0, sizeof d->mac_mib);
    // Preserve station RAM across a MAC-only reset. Full device reset clears it.
    memset(d->airtime, 0, sizeof d->airtime);
    memset(d->mac_dma, 0, sizeof d->mac_dma);
    d->mac_dma[16] = 0x100010;
    memset(d->mac_irq, 0, sizeof d->mac_irq);
    // Signature and version words observed through JTAG.
    d->mac[0] = 6;
    d->mac[1] = 0x17dfb;
    d->mac[2] = 0xc2b1;
    d->mac[0x4c / 4] = 0xc881;
    d->mac[0x60 / 4] = 0x15078788;
    d->mac[0x98 / 4] = 0x407;
    d->mac[0x9c / 4] = 0x8000000;
    d->mac[0xa0 / 4] = d->mac[0xa4 / 4] = 0x404;
    d->mac[0xdc / 4] = 0x150;
    d->mac[0x100 / 4] = 0x2166c621;
    d->mac[0x114 / 4] = 0xf0f9c;
    d->mac[0x150 / 4] = 0xffff;
    d->mac[0x310 / 4] = 0x20a18;
}

static void reset(void *context) {
    bl2028n *d = context;
    emu_machine_t *machine = d->machine;
    uint32_t hz = d->hz;
    unsigned timer_profile = d->timer_profile;
    const emu_bus_t *bus = d->bus;
    uint8_t *physical = d->physical, *code = d->code;
    memset(d, 0, sizeof(*d));
    d->machine = machine;
    d->physical = physical;
    d->code = code;
    d->bus = bus;
    d->flash_config = 0x0400000f;
    d->watchdog = 0xa5a000;
    d->watchdog_remaining = 0xa000;
    d->adc[0] = 0x40000000;
    d->adc[2] = 0xe0;
    mac_reset(d);
    d->modem_stat[0] = 0x28802111; // NXVERSION, read twice on silicon
    d->modem_stat[26] = 1; // no radar events
    d->ble[0x188 / 4] = 12; // DFIFCNTL
    d->ble_xvr[0x40 / 4] = 0x7231; // BLE XVR chip ID observed on silicon
    d->modem[0] = 0x31f;
    d->modem[1] = 7;
    d->modem[2] = 0xf3c0fbff;
    d->modem[7] = 0x8000110f;
    d->modem[8] = 0x202020;
    d->modem[13] = 0x160006;
    d->modem[14] = 0xb4;
    d->modem[18] = 8;
    d->modem[24] = 0xc110700;
    d->agc[24] = 0x1040f;
    d->flash_status = 0x38;
    d->hz = hz;
    d->timer_profile = timer_profile;
    // Power-on register observations in the UART downloader, not a silicon reset specification.
    for (unsigned i = 0; i < GPIO_COUNT; ++i) {
        if (pads & (1u << i)) d->pins[i] = 0x28;
    }
    d->pins[10] = 0x7c;
    d->pins[11] = 0x78;
    d->pins[20] = d->pins[22] = d->pins[23] = 0x68;
    d->pins[21] = 0x78;
    d->system[2] = 0x1400001;
    d->system[3] = 0x1ff;
    d->system[4] = 0x200;
    d->system[7] = 0x511;
    d->system[12] = 3;
    d->system[16] = 0x3c000000;
    d->system[33] = 0x83;
    d->system[22] = 0x01105b57;
    d->system[23] = 0x3cc019c0;
    d->system[24] = 0x50036000;
    d->system[25] = 0x58360884;
    d->system[26] = 0xa244a7f0;
    d->system[27] = 0x3b13b13b;
    d->system[28] = 0xb09350;
    d->system[65] = 0xa60000;
    d->system[66] = 0x40;
    d->system[70] = 0x1c;
    d->system[75] = 0x14f;
    d->system[76] = 0x00151510u;
    d->system[77] = 0x30;
    d->cal_enable = 1u;
    d->radio_tail = 0x03020003u;
    d->clocks[0] = 0x41;
    d->clocks[2] = 0xfffebe;
    d->clocks[3] = 0x1ffff;
    d->clocks[4] = 2;
    d->interrupt_enable[0] = d->interrupt_enable[1] = 1;
    d->gpio_mux[1] = 0x5500;
    d->uart[0][0] = 0xe01b;
    d->uart[0][1] = 0x5540;
    d->i2c2[0] = 0x3b;
    d->i2c2[1] = 0x10;
    d->i2c2[2] = 0x89;
    d->spi[2] = 0x3;
    d->irda[0] = 0x02000002u;
    d->sdio[2] = 0xffffffffu;
    d->sdio[4] = 0xffffffffu;
    d->sdio[12] = 0x02ae8020u;
    d->sdio[13] = 0x00fb0000u;
    d->la[3] = 0xfc35b036u;
}

static void uart_tx(bl2028n *d, unsigned uart, uint8_t byte) {
    d->last_tx[uart] = byte;
    ++d->tx_count[uart];
    meter_link *link = &d->meter[uart];
    if (!link->attached) return;
    unsigned pin = uart ? 0 : 10;
    if (!(d->uart[uart][0] & 1) || !(d->pins[pin] & d->pins[pin + 1] & 0x40) ||
        (d->gpio_mux[0] & (15u << (2 * pin)))) {
        link->used = 0;
        return;
    }
    uint8_t *cmd = link->command;
    if (!link->used && (byte & 0xfc) != 0x58 && (byte & 0xfc) != 0xa8) return;
    cmd[link->used++] = byte;
    bool write = cmd[0] & 0x80;
    if (link->used < (write ? 6 : 2)) return;
    link->used = 0;
    if ((cmd[0] & 3) != link->address) return;
    unsigned reg = cmd[1];
    uint8_t sum = cmd[0] + reg;
    if (write) {
        sum += cmd[2] + cmd[3] + cmd[4] + cmd[5];
        if (sum != 255) return;
        uint32_t word = cmd[2] | (cmd[3] << 8) | (cmd[4] << 16);
        if (reg == 0x1d) link->unlocked = word == 0x55;
        else if (reg == 0x1c && word == 0x5a5a5a) {
            memset(link->config, 0, sizeof link->config);
            link->unlocked = false;
        } else if (link->unlocked && reg >= 0x10 && reg < 0x1c) {
            link->config[reg - 0x10] = word;
        }
        return;
    }
    uint8_t frame[23];
    unsigned n;
    if (reg == 0xaa) {
        frame[0] = 0x55;
        memcpy(frame + 1, link->sample, sizeof link->sample);
        n = 22;
        sum = cmd[0];
    } else if (reg >= 0x10 && reg < 0x1c) {
        uint32_t word = link->config[reg - 0x10];
        for (unsigned i = 0; i < 3; ++i) frame[i] = word >> (8 * i);
        n = 3;
    } else return;
    for (unsigned i = 0; i < n; ++i) sum += frame[i];
    frame[n++] = (uint8_t)~sum;
    if (!(d->uart[uart][0] & 2)) return;
    uint32_t *status = &d->uart[uart][5];
    if (link->count + n > sizeof link->fifo) {
        *status |= 4; // Drop the whole reply on overflow.
        return;
    }
    for (unsigned i = 0; i < n; ++i) {
        link->fifo[(link->head + link->count) % sizeof link->fifo] = frame[i];
        ++link->count;
    }
    *status |= 1u << 6;
    if (link->count >= ((d->uart[uart][1] >> 8) & 255)) *status |= 2;
}

static bool radio_rx_active(const bl2028n *d) {
    return (d->radio[0x70 / 4] & 2u) != 0 && !(d->system[2] & (1u << 15));
}

static void iq_sample_at(const bl2028n *d, uint64_t tick, int16_t *i_out, int16_t *q_out) {
    if (!d->iq_pairs) {
        *i_out = *q_out = 0;
        return;
    }
    uint64_t idx = (tick >= d->iq_origin ? tick - d->iq_origin : 0) % d->iq_pairs;
    *i_out = d->iq_source[2 * idx];
    *q_out = d->iq_source[2 * idx + 1];
}

static uint32_t modem_debug_word(bl2028n *d, uint64_t tick) {
    uint32_t mux = d->system[13];
    unsigned smpsrc = (mux >> 16) & 7u;
    if (smpsrc == 5u) {
        if (d->system[2] & (1u << 15)) return d->iq_frozen_smpsrc5;
        if (radio_rx_active(d) && d->iq_pairs) {
            int16_t i, q;
            iq_sample_at(d, tick, &i, &q);
            uint32_t w = 0x2c000000u | (((uint32_t)i & 0xfffu) << 12) | ((uint32_t)q & 0xfffu);
            d->iq_frozen_smpsrc5 = w;
            return w;
        }
    } else if (smpsrc == 0u) {
        unsigned bank0 = (mux >> 2) & 7u, bank1 = (mux >> 8) & 31u;
        if (bank0 == 5u && bank1 == 21u && radio_rx_active(d) && d->iq_pairs) {
            int16_t i, q;
            iq_sample_at(d, tick, &i, &q);
            uint32_t strobe = ((tick >> 1) & 1u) ? 0x20002000u : 0u;
            return ((((uint32_t)q & 0xfffu) << 1) << 16) | (((uint32_t)i & 0xfffu) << 1) | strobe;
        }
    }
    return d->system[14];
}

static uint32_t rc_rxavg_word(const bl2028n *d) {
    uint32_t ctrl = d->radio[0xf0 / 4] & 0xf8000000u;
    if (!(ctrl & 0x80000000u) || !d->iq_pairs || !radio_rx_active(d)) return d->radio[0xf0 / 4] & 0xf8ffffffu;
    bool rect = (ctrl & 0x40000000u) != 0;
    int64_t sum_i = 0, sum_q = 0;
    for (uint32_t k = 0; k < d->iq_pairs; ++k) {
        int32_t si = d->iq_source[2 * k], sq = d->iq_source[2 * k + 1];
        if (rect) {
            if (si < 0) si = -si;
            if (sq < 0) sq = -sq;
        }
        sum_i += si;
        sum_q += sq;
    }
    int32_t ai = (int32_t)(sum_i / (int64_t)d->iq_pairs);
    int32_t aq = (int32_t)(sum_q / (int64_t)d->iq_pairs);
    if (ai > 2047) ai = 2047;
    if (ai < -2048) ai = -2048;
    if (aq > 2047) aq = 2047;
    if (aq < -2048) aq = -2048;
    return ctrl | (((uint32_t)ai & 0xfffu) << 12) | ((uint32_t)aq & 0xfffu);
}

static uint32_t rc_adc_rssi_word(const bl2028n *d) {
    if (!d->iq_pairs || !radio_rx_active(d)) return 0;
    uint64_t acc = 0;
    for (uint32_t k = 0; k < d->iq_pairs; ++k) {
        int32_t si = d->iq_source[2 * k], sq = d->iq_source[2 * k + 1];
        acc += (uint64_t)(si < 0 ? -si : si) + (uint64_t)(sq < 0 ? -sq : sq);
    }
    uint32_t env = (uint32_t)(acc / (2u * d->iq_pairs));
    return env > 0xfffu ? 0xfffu : env;
}

static bool rf_pll_unlocked(const bl2028n *d) {
    uint32_t t4 = d->radio[0x90 / 4], t2 = d->radio[0x88 / 4], t1 = d->radio[0x84 / 4];
    if (!(t4 & (1u << 14))) return false; // Stock fractional chspi mode
    if (((t1 >> 4) & 0xfu) >= 0xcu || (t1 & 0xfu) == 0xfu) return false; // Lock-detector threshold bypass quirk
    if (!(t2 & 8u)) return false; // Auto bandcal
    unsigned nint = (t4 >> 19) & 0xffu, bc = (t2 >> 4) & 0xffu;
    unsigned min_nint = ((t4 >> 8) & 0xfu) == 0xfu ? 168u : 169u;
    if (nint < min_nint || nint > 203u) return true;
    int target_bc = (int)((203u - nint) * 75u / 10u);
    int diff = (int)bc - target_bc;
    return diff < -20 || diff > 20;
}

// A functional round-robin grant per tick. No claim about bus arbitration latency.
static void dma_advance(bl2028n *d, uint64_t ticks) {
    uint64_t beat = 0;
    while (d->dma_active && ticks--) {
        unsigned ch = d->dma_fixed ? 0 : d->dma_next;
        while (!(d->dma_active & (1u << ch))) ch = (ch + 1) % 6;
        if (d->dma_fixed) {
            for (unsigned i = ch + 1; i < 6; ++i)
                if ((d->dma_active & (1u << i)) && (d->dma[i][0] & 0x3000) > (d->dma[ch][0] & 0x3000)) ch = i;
        }
        d->dma_next = (ch + 1) % 6;
        uint32_t *r = d->dma[ch];
        unsigned width = 1u << ((r[0] >> 4) & 3);
        unsigned size = (r[0] >> 16) + 1;
        unsigned done = size - d->dma_left[ch];
        // DTCM advances one word per request even for low-byte and halfword transfers.
        unsigned distance = (done / width) * 4;
        unsigned src = r[2] + ((r[0] & 0x100) ? distance : 0);
        unsigned dst = r[1] + ((r[0] & 0x200) ? distance : 0);
        // Word transfers can end in a partial beat. Never touch the next buffer.
        if (width > d->dma_left[ch]) width = d->dma_left[ch];
        if (src == 0x800038 || src == 0x010500f0) {
            uint64_t sample_tick = d->mac_ticks + (beat * 40000000u) / d->hz;
            uint32_t word = src == 0x800038 ? modem_debug_word(d, sample_tick) : rc_rxavg_word(d);
            uint8_t *output = d->bus->direct(d->bus->context, dst, width, 1);
            for (unsigned i = 0; i < width; ++i) output[i] = (uint8_t)(word >> (8 * i));
        } else {
            uint8_t *input = d->bus->direct(d->bus->context, src, width, 0);
            if (r[7] & 0xf0) {
                unsigned uart = dst == UART2_BASE + 12;
                uart_tx(d, uart, *input);
            } else {
                uint8_t *output = d->bus->direct(d->bus->context, dst, width, 1);
                for (unsigned i = 0; i < width; ++i) output[i] = input[i];
            }
        }
        ++beat;
        d->dma_left[ch] -= width;
        if ((r[0] & 4) && done < size / 2 && done + width >= size / 2) d->dma_status |= 0x100u << ch;
        if (!d->dma_left[ch]) {
            d->dma_last = ch;
            if (r[0] & 2) d->dma_status |= 1u << ch;
            r[0] &= ~1u;
            d->dma_active &= ~(1u << ch);
        }
    }
}

static emu_result_t dma_access(bl2028n *d, unsigned off, emu_access_t op, uint64_t *value) {
    if (off == 0xdc) {
        if (op == EMU_READ) *value = d->dma_fixed;
        else d->dma_fixed = *value & 1;
        return EMU_OK;
    }
    if (off == 0xe0) {
        if (op == EMU_READ) *value = d->dma_status | (d->dma_last << 16);
        else d->dma_status &= ~(uint32_t)*value;
        return EMU_OK;
    }
    if (off >= 0xc0) {
        if (off >= 0xd8 || op != EMU_READ) return EMU_FAULT;
        *value = d->dma_left[(off - 0xc0) / 4];
        return EMU_OK;
    }
    unsigned ch = off / 32, index = (off / 4) % 8;
    uint32_t *r = d->dma[ch];
    if (op == EMU_READ) {
        *value = r[index];
        return EMU_OK;
    }
    uint32_t ctrl = (uint32_t)*value;
    if ((r[0] & 1) && (index || (ctrl & 1))) return EMU_FAULT;
    if (!index && (ctrl & 1)) {
        unsigned width = 1u << ((ctrl >> 4) & 3), size = (ctrl >> 16) + 1;
        unsigned request = r[7] & 255;
        unsigned span = width == 4 ? size : size / width * 4;
        bool copy = width == 4 && !request && (ctrl & 0x300) == 0x300;
        bool mmio_src = width == 4 && !request && !(ctrl & 0x100) && (r[2] == 0x800038 || r[2] == 0x010500f0);
        if (r[7] > 255 || width > 4 || width != (1u << ((ctrl >> 6) & 3)) || (ctrl & 0xc08) ||
            (!copy && (((r[1] | r[2]) & 3) || (size & (width - 1)))) ||
            (!mmio_src && (r[2] < (copy ? 0x3f0000u : 0x400000u) || r[2] >= 0x430000 ||
                           !d->bus->direct(d->bus->context, r[2], (ctrl & 0x100) ? span : width, 0)))) return EMU_FAULT;
        if (!request) {
            if (r[1] < (copy ? 0x3f0000u : 0x400000u) || r[1] >= 0x430000 ||
                !d->bus->direct(d->bus->context, r[1], (ctrl & 0x200) ? span : width, 1)) return EMU_FAULT;
        } else if (width != 1 || (ctrl & 0x200) ||
                   !((request == 0x40 && r[1] == UART1_BASE + 12) || (request == 0x50 && r[1] == UART2_BASE + 12)))
            return EMU_FAULT;
        d->dma_left[ch] = size;
        d->dma_active |= 1u << ch;
    } else if (!index) {
        d->dma_active &= ~(1u << ch);
        d->dma_left[ch] = 0;
    }
    r[index] = ctrl;
    return EMU_OK;
}

// Single pending conversion, with synthetic latency. A full slot stalls sampling.
enum { ADC_ENABLE = 4, ADC_CLEAR = 256, ADC_EMPTY = 1u << 30, ADC_INTERVAL = 1024 };
static void adc_advance(bl2028n *d, uint64_t elapsed) {
    unsigned channel = (d->adc[0] >> 3) & 15;
    if (!(d->adc_sources & (1u << channel)) || (d->clocks[2] & (1u << 7)) ||
        !(d->adc[0] & ADC_EMPTY)) return;
    if (elapsed < ADC_INTERVAL - d->adc_phase) {
        d->adc_phase += elapsed;
        return;
    }
    d->adc_phase = 0;
    d->adc[1] = d->adc[4] = d->adc_input[channel];
    d->adc[0] &= ~ADC_EMPTY;
    d->adc_irq = true;
}

static void advance(void *context, uint64_t elapsed) {
    bl2028n *d = context;
    if ((d->adc[0] & ADC_ENABLE) && (d->adc[0] & 3u)) adc_advance(d, elapsed);
    if (d->dma_active) dma_advance(d, elapsed);
    // Nominal 40 MHz monotonic clock and its microsecond view.
    uint64_t phase = (elapsed % d->hz) * 40000000u + d->mac_phase;
    uint64_t before = d->mac_ticks / 40;
    d->mac_ticks += (elapsed / d->hz) * 40000000u + phase / d->hz;
    d->mac_phase = phase % d->hz;
    uint64_t delta = d->mac_ticks / 40 - before;
    if (delta) {
        // Primary beacon interval is in 1024 us time units.
        uint32_t interval = (d->mac[0x64 / 4] & 0xffff) << 10;
        if (interval && d->mac[14] == 0x33 && (d->mac_irq[2] & 1) &&
            (before + d->tsf_offset) % interval + delta >= interval)
            d->mac_irq[0] |= 1;
        for (unsigned i = 0; i < 10; ++i) {
            uint32_t distance = d->mac[0x128 / 4 + i] - (uint32_t)before;
            if (distance && distance <= delta) d->mac_irq[6] |= 1u << i;
        }
    }
    for (unsigned bank = 0; bank < 2; ++bank) {
        timer_bank *t = &d->timers[bank];
        if (d->timer_profile == EMU_BL2028N_TIMERS_CUCO_Z6_N &&
            (d->clocks[2] & (1u << (20 + bank)))) continue;
        if (!(t->control & 7) && !t->capture_ticks) continue;
        uint32_t source = bank ? (d->timer_profile == EMU_BL2028N_TIMERS_CUCO_Z6_N
                                     ? TIMER_CUCO_HZ : TIMER_NOMINAL_HZ) : TIMER_FAST_HZ;
        uint64_t divider = (uint64_t)d->hz * (((t->control >> 3) & 7) + 1);
        uint64_t clocks = (elapsed % divider) * source + t->phase;
        uint64_t ticks = (elapsed / divider) * source + clocks / divider;
        t->phase = clocks % divider;
        // A request can complete partway through a long instruction or idle span.
        // Latch the counter at completion, not at the end of the span.
        if (t->capture_ticks && ticks >= t->capture_ticks) {
            unsigned i = t->selected;
            t->latch = t->counter[i];
            if ((t->control & (1u << i)) && t->period[i])
                t->latch = ((uint64_t)t->latch + t->capture_ticks) % t->period[i];
            t->capture_ticks = 0;
        } else if (t->capture_ticks) {
            t->capture_ticks -= (unsigned)ticks;
        }
        for (unsigned i = 0; i < 3; ++i) {
            if (!(t->control & (1u << i)) || !t->period[i]) continue;
            uint64_t count = t->counter[i] + ticks;
            if (count >= t->period[i]) t->control |= 1u << (7 + i);
            t->counter[i] = count % t->period[i];
        }
    }
    // Modern PWM groups (0x802b00, 0x802b40, 0x802b80): 26 MHz base clock, gated per-group
    // by ICU 0x802008 bits 9, 11, and 13 respectively.
    if (d->hz) {
        for (unsigned g = 0; g < 3; ++g) {
            if (d->clocks[2] & (1u << (9u + 2u * g))) {
                d->pwm_phase[g] = 0;
                continue;
            }
            uint32_t ctl = d->pwm[g][0];
            if (!(ctl & 0x0808u)) {
                d->pwm_phase[g] = 0;
                continue;
            }
            uint64_t divider = (uint64_t)d->hz * (((ctl >> 16) & 0xffu) + 1u);
            uint64_t clocks = (elapsed % divider) * 26000000u + d->pwm_phase[g];
            uint64_t ticks = (elapsed / divider) * 26000000u + clocks / divider;
            d->pwm_phase[g] = clocks % divider;
            for (unsigned ch = 0; ch < 2; ++ch) {
                if (!(ctl & (0x08u << (ch * 8)))) {
                    d->pwm_counter[g][ch] = 0;
                    continue;
                }
                uint32_t period = d->pwm[g][ch ? 8 : 4];
                if (!period) {
                    d->pwm_counter[g][ch] += (uint32_t)ticks;
                } else {
                    uint64_t next = (uint64_t)d->pwm_counter[g][ch] + ticks;
                    if (next >= period) {
                        d->pwm[g][0] &= ~(0x80u << (ch * 8));
                        if (ctl & (0x10u << (ch * 8))) d->pwm[g][0] |= 1u << (30 + ch);
                    }
                    d->pwm_counter[g][ch] = (uint32_t)(next % period);
                }
            }
        }
    }
    // 32 kHz AON calendar (0x800154..0x800160): 32,000 sub-ticks (31.25 us) per second.
    if (d->hz) {
        uint64_t cclocks = (elapsed % d->hz) * 32000u + d->cal_phase;
        uint64_t cticks = (elapsed / d->hz) * 32000u + cclocks / d->hz;
        d->cal_phase = cclocks % d->hz;
        if (d->cal_enable & 1u) {
            uint64_t total = (uint64_t)d->cal_subticks + cticks;
            d->cal_seconds += (uint32_t)(total / 32000u);
            d->cal_subticks = (uint32_t)(total % 32000u);
        } else if (cticks) {
            uint64_t sum = (uint64_t)d->cal_disabled_ticks + cticks;
            d->cal_disabled_ticks = sum > 0xffffu ? 0xffffu : (uint32_t)sum;
        }
    }
    // Watchdog counts down in 1 ms ticks while its ICU clock gate (0x802008 bit 8) is clear.
    if (d->clocks[2] & 0x100u) {
        d->watchdog_phase = 0;
    } else if (d->watchdog_remaining && d->hz) {
        uint64_t scaled = (elapsed % d->hz) * 1000u + d->watchdog_phase;
        uint64_t ms = (elapsed / d->hz) * 1000u + scaled / d->hz;
        d->watchdog_phase = scaled % d->hz;
        if (ms >= d->watchdog_remaining) {
            uint32_t inputs = d->inputs;
            uint32_t adc_sources = d->adc_sources;
            uint16_t adc_input[16];
            memcpy(adc_input, d->adc_input, sizeof adc_input);
            meter_link meter[2];
            memcpy(meter, d->meter, sizeof meter);
            uint32_t resets = d->watchdog_resets + 1u;
            uint32_t cal_cfg = d->cal_config, cal_en = d->cal_enable, cal_sec = d->cal_seconds, cal_sub = d->cal_subticks;
            uint32_t sw_ret = d->system[84];
            reset(d);
            d->inputs = inputs;
            d->adc_sources = adc_sources;
            memcpy(d->adc_input, adc_input, sizeof adc_input);
            memcpy(d->meter, meter, sizeof meter);
            d->watchdog_resets = resets;
            d->cal_config = cal_cfg;
            d->cal_enable = cal_en;
            d->cal_seconds = cal_sec;
            d->cal_subticks = cal_sub;
            d->system[84] = sw_ret;
            if (d->machine && d->machine->count)
                emu_machine_reset_cpu(d->machine, 0u, d->machine->cpu[0].entry);
            return;
        }
        d->watchdog_remaining -= (uint32_t)ms;
    }
}

static emu_result_t timer_access(timer_bank *t, unsigned index, emu_access_t op, uint64_t *value, bool sync) {
    if (index < 3) {
        if (op == EMU_READ)
            *value = t->period[index];
        else
            t->period[index] = (uint32_t)*value;
    } else if (index == 3) {
        if (op == EMU_READ)
            *value = t->control;
        else {
            uint32_t next = (uint32_t)*value;
            if ((next ^ t->control) & 0x38) t->phase = 0;
            for (unsigned i = 0; i < 3; ++i)
                if (!(next & (1u << i))) t->counter[i] = 0;
            t->control = (next & 0x3f) | (t->control & ~next & 0x380);
        }
    } else if (index == 4) {
        if (op == EMU_READ)
            *value = (t->selected << 2) | (t->capture_ticks != 0);
        else {
            unsigned channel = (*value >> 2) & 3;
            if (channel == 3) return EMU_FAULT;
            if (t->capture_ticks) return EMU_OK;
            t->selected = channel;
            if (*value & 1) {
                // Approximate the observed busy interval with two bank ticks.
                // The exact synchronizer depth is not a measured bound.
                if (sync) t->capture_ticks = 2;
                else t->latch = t->counter[channel];
            }
        }
    } else if (index == 5 && op == EMU_READ)
        *value = t->latch;
    else
        return EMU_FAULT;
    return EMU_OK;
}

static emu_result_t config_register(uint32_t *reg, emu_access_t op, uint64_t *value) {
    if (op == EMU_READ) *value = *reg;
    else *reg = (uint32_t)*value;
    return EMU_OK;
}

// Synchronous controller transactions. The raw read FIFO uses physical offsets,
// including record trailers. Unimplemented mutating operations fault.
static emu_result_t flash_access(bl2028n *d, unsigned offset, emu_access_t op, uint64_t *value) {
    if (offset == 0x1c) return config_register(&d->flash_config, op, value);
    if (op == EMU_READ) {
        switch (offset) {
            case 0: *value = d->flash_cmd; break;
            case 8:
                if (!d->remaining) return EMU_FAULT;
                *value = 0;
                for (unsigned i = 0; i < 4; ++i) *value |= (uint64_t)d->physical[d->cursor++] << (8 * i);
                --d->remaining;
                break;
            case 0x10: *value = d->flash_id; break;
            case 0x14: *value = 0x28380000u | d->status_byte; break;
            case 0x20: *value = 0x1ffffff; break;
            default: return EMU_FAULT;
        }
        return EMU_OK;
    }
    // SDK writes a dummy XIP word to DATA_FLASH_SW after switching clocks.
    // Only reads consume the receive FIFO.
    if (offset == 8) return EMU_OK;
    if (offset == 4) {
        if (!d->physical || d->queued == 32) return EMU_FAULT;
        for (unsigned i = 0; i < 4; ++i) d->program[d->queued++] = *value >> (8 * i);
        return EMU_OK;
    }
    if (offset != 0) return EMU_FAULT;
    uint32_t cmd = (uint32_t)*value;
    if (cmd & (1u << 29)) {
        uint32_t addr = cmd & 0xffffff;
        switch ((cmd >> 24) & 31) {
            // Explicit WREN/WRDI affect the status latch. Controller-managed
            // program and erase sequences also issue their own write enable.
            case 1: d->flash_status |= 2u; break;
            case 2: d->flash_status &= ~2u; break;
            case 3: d->status_byte = d->flash_status & 255; break;
            case 6: d->status_byte = d->flash_status >> 8; break;
            case 5:
                if (!d->physical || addr > FLASH_SIZE - 32) return EMU_FAULT;
                d->cursor = addr;
                break;
            case 4: d->flash_status = (d->flash_status & 0xff00) | ((d->flash_config >> 10) & 0xfc); break;
            case 7: d->flash_status = (d->flash_config >> 10) & 0xfffc; break;
            case 12:
            case 13:
            case 15: {
                unsigned opcode = (cmd >> 24) & 31;
                bool erase = opcode != 12;
                unsigned size = opcode == 15 ? 65536 : erase ? 4096 : 32;
                if (!d->physical || addr >= FLASH_SIZE || (!erase && (d->queued != 32 || (addr & 31))))
                    return EMU_FAULT;
                // Block-protected NOR silently ignores program/erase without faulting the CPU.
                if (d->flash_status & 0x7c) {
                    d->queued = 0;
                    d->flash_status &= ~2u;
                    break;
                }
                addr &= ~(size - 1);
                for (unsigned i = 0; i < size; ++i) {
                    unsigned pos = addr + i;
                    d->physical[pos] = erase ? 255 : d->physical[pos] & d->program[i];
                    unsigned logical = pos / 34 * 32 + pos % 34;
                    if (pos % 34 < 32 && logical < CODE_SIZE) d->code[logical] = d->physical[pos];
                }
                d->queued = 0;
                d->flash_status &= ~2u;
                break;
            }
            case 22:
            case 23: break; // Continuous read mode is not cached.
            case 20: d->flash_id = 0xc84016; break;
            default: return EMU_FAULT;
        }
        d->remaining = ((cmd >> 24) & 31) == 5 ? 8 : 0;
    }
    d->flash_cmd = cmd & 0x5fffffffu;
    return EMU_OK;
}

static void gpio_sample(bl2028n *d, uint32_t levels) {
    for (unsigned i = 0; i < GPIO_COUNT; ++i) {
        uint32_t bit = 1u << i;
        if (!(d->gpio_irq & pads & bit)) continue;
        unsigned mode = (d->gpio_mode[i / 16] >> (2 * (i % 16))) & 3;
        bool high = levels & bit, changed = (d->inputs ^ levels) & bit;
        if (mode < 2 ? high == (mode == 1) : changed && high == (mode == 2)) d->gpio_pending |= bit;
    }
    d->inputs = levels;
}

static uint32_t mac_general_status(const bl2028n *d) {
    // Absolute timer events feed the general status summary.
    return d->mac_irq[0] | ((d->mac_irq[6] & d->mac_irq[8] & 0x3ff) ? 8u : 0u);
}

static uint32_t pending_sources(const bl2028n *d) {
    uint32_t pending = d->dma_status ? 1u << 15 : 0;
    if ((d->timers[0].control | d->timers[1].control) & 0x380) pending |= 1u << 8;
    if ((d->pwm[0][0] | d->pwm[1][0] | d->pwm[2][0]) & 0xc0000000u) pending |= 1u << 9;
    if ((d->ip[6] & d->ip[7]) || (d->ip[3] & d->ip[4])) pending |= 1u << 29;
    if ((d->ble[6] & d->ble[7]) || (d->ble[3] & d->ble[4]))
        pending |= 1u << 30;
    for (unsigned i = 0; i < 2; ++i)
        if (d->uart[i][4] & d->uart[i][5]) pending |= 1u << i;
    if (d->adc_irq) pending |= 1u << 11;
    if (d->i2c_config & I2C_SI) pending |= 1u << 2;
    if (d->gpio_pending & d->gpio_irq) pending |= 1u << 7;
    if (d->mac_irq[5] & 0x80000000u) {
        uint32_t events = d->mac_irq[3] & d->mac_irq[5];
        if (events & 0x7c0) pending |= 1u << 20;
        if (events & 0x90000) pending |= 1u << 19;
        if (events & 0x24000) pending |= 1u << 17;
    }
    if (mac_general_status(d) & d->mac_irq[2]) pending |= 1u << 22;
    return pending;
}

static void prepare(void *context, const emu_bus_t *bus, uint32_t core) {
    bl2028n *d = context;
    uint32_t enabled = pending_sources(d) & d->interrupt_enable[0];
    uint32_t global = d->interrupt_enable[1];
    bus->interrupt(bus->context, core, EMU_ARMV5_IRQ, (global & 1) && (enabled & 0xffff));
    bus->interrupt(bus->context, core, EMU_ARMV5_FIQ, (global & 2) && (enabled >> 16));
}

static emu_result_t ble_access(bl2028n *d, bool common, unsigned off, emu_access_t op, uint64_t *value) {
    uint32_t *r = common ? d->ip : d->ble;
    if (common && off >= 0xb0 && off <= 0xc4) {
        if (off != 0xb0) return config_register(&r[off / 4], op, value);
        if (op == EMU_READ) {
            *value = r[44];
            return EMU_OK;
        }
        if (*value & 2) return EMU_FAULT; // Only the single-block encrypt mode.
        if (*value & 1) {
            uint8_t *block = d->bus->direct(d->bus->context, 0x910000u + 4u * (r[49] & 0x3fff), 32, 1);
            if (!block) return EMU_FAULT;
            uint8_t key[16], in[16], out[16];
            for (unsigned i = 0; i < 16; ++i) {
                key[15 - i] = r[45 + i / 4] >> (8 * (i % 4));
                in[15 - i] = block[i];
            }
            emu_aes128_encrypt_block(key, in, out);
            for (unsigned i = 0; i < 16; ++i) block[16 + i] = out[15 - i];
            r[7] |= 4;
        }
        return EMU_OK;
    }
    if (common && (off == 8 || off == 0x28 || (off > 0x74 && off < 0xe0) || off > 0x100)) return EMU_FAULT;
    if (off == 4 || off == 8) {
        if (op != EMU_READ) return EMU_FAULT;
        *value = common ? 0x0a000800 : off == 4 ? 0x0a000f00 : 0x8522da90;
        return EMU_OK;
    }
    if (!off && op == EMU_WRITE) {
        if (*value & 0xa0000000u) {
            memset(r, 0, sizeof d->ble);
            if (!common) r[0x188 / 4] = 12;
        }
        if (*value & 0x10000000u) memset(r + 28, 0, 16 * sizeof(*r));
        if (*value & 0x08000000) r[7] |= 8;
        r[0] = *value & 0xffffff;
        return EMU_OK;
    }
    if (!common && off == 0x180) {
        if (op == EMU_READ) *value = r[off / 4];
        else r[off / 4] = *value & 0x3fff;
        return EMU_OK;
    }
    if (off == 0x14 || off == 0x20) {
        if (op == EMU_WRITE) r[off / 4 - 1] &= ~(uint32_t)*value;
        else *value = 0;
        return EMU_OK;
    }
    if (off == 0xf8 && op == EMU_WRITE) {
        // Sample 312.5 us half-slots and the remaining half-microseconds together.
        if (*value & 0x80000000u) {
            uint64_t half_us = d->mac_ticks / 20;
            r[62] = (half_us / 625) & 0xfffffff;
            r[63] = 624 - half_us % 625;
        }
        return EMU_OK;
    }
    if (off == 0x1c && op == EMU_READ) {
        *value = r[7] & r[6];
        return EMU_OK;
    }
    if ((off == 0x10 || off == 0x1c || off == 0x24 || off == 0x38 || off == 0xfc) && op == EMU_WRITE)
        return EMU_FAULT;
    if (off <= 0x44 || (off >= 0x50 && off <= 0x64) || (off >= 0x70 && off <= 0xac) ||
        (off >= 0xe0 && off <= 0x100) || off == 0x120 || off == 0x124 || off == 0x130 ||
        off == 0x134 || off == 0x138 || (off >= 0x140 && off <= 0x154) || (off >= 0x160 && off <= 0x17c) ||
        off == 0x184 || off == 0x188 || (!common && off == 0x190))
        return config_register(&r[off / 4], op, value);
    return EMU_FAULT;
}

// Open-network station lookup (slots 0..23 are default keys; station table starts at 24).
static int station_find(const bl2028n *d, uint32_t lo, unsigned hi) {
    if (lo || hi)
        for (int i = 24; i < 1024; i++)
            if (d->station[i][0] == lo && d->station[i][1] == hi) return i;
    return -1;
}

// Synchronous legacy DSSS/CCK calculator. Rates are in half-Mbit/s units.
// Bit 24 selects long (192 us) vs short (96 us) preamble as observed on silicon.
static emu_result_t compute_airtime(bl2028n *d) {
    static const unsigned rates[] = {2, 4, 11, 22};
    uint32_t params = d->airtime[0], rate = d->airtime[1];
    d->airtime[2] = 0;
    if (rate >= 4 || (params & ~0x010fffffu)) return EMU_UNSUPPORTED;
    unsigned preamble = (params & 0x01000000) ? 192 : 96;
    unsigned us = preamble + ((params & 0xfffff) * 16 + rates[rate] - 1) / rates[rate];
    if (us > 65535) return EMU_UNSUPPORTED;
    d->airtime[2] = 0x40000000u | us;
    return EMU_OK;
}

static emu_result_t access(void *context, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    bl2028n *d = context;
    if (core || width != 4 || (address & 3) || op == EMU_FETCH) return EMU_FAULT;
    if (address >= 0x1000000 && address < 0x1000000 + sizeof d->modem_stat) {
        if (d->system[70] & 0x08u) return EMU_FAULT; // Modem power domain is off (AHB stall on silicon).
        if (op != EMU_READ) return EMU_FAULT;
        *value = d->modem_stat[(address - 0x1000000) / 4];
        return EMU_OK;
    }
    if (address >= 0x1000800 && address < 0x10008a0) {
        if (d->system[70] & 0x08u) return EMU_FAULT;
        return config_register(&d->modem[(address - 0x1000800) / 4], op, value);
    }
    if (address >= 0x1002000 && address < 0x10020b0) {
        if (d->system[70] & 0x08u) return EMU_FAULT;
        return config_register(&d->agc[(address - 0x1002000) / 4], op, value);
    }
    if (address >= AGC_UCODE_BASE && address < AGC_UCODE_BASE + sizeof d->agc_ucode) {
        if (d->system[70] & 0x08u) return EMU_FAULT;
        // AGC microcode RAM is CPU-accessible only when MDM_MEMCLKCTRL0 bit 3 is clear.
        unsigned idx = (unsigned)(address - AGC_UCODE_BASE) / 4;
        if (d->modem[0x48 / 4] & 8u) {
            if (op == EMU_READ) *value = 0x06918eebu;
            return EMU_OK;
        }
        return config_register(&d->agc_ucode[idx], op, value);
    }
    if (address >= 0x1003030 && address < 0x1003048) {
        if (d->system[70] & 0x08u) return EMU_FAULT;
        if (address == 0x1003030) return config_register(&d->phy_control, op, value);
        if (op == EMU_READ) *value = 0;
        return EMU_OK;
    }
    if (address >= MPB_BASE && address < MPB_BASE + sizeof d->mpb_ctrl) {
        if (d->system[70] & 0x08u) return EMU_FAULT;
        unsigned idx = (unsigned)(address - MPB_BASE) / 4;
        // r5..r7 are reserved unmapped holes and r8..r11 (RXSTAT0..3) are read-only on silicon.
        if ((idx >= 5 && idx <= 7) || (idx >= 8 && op == EMU_WRITE)) return EMU_FAULT;
        return config_register(&d->mpb_ctrl[idx], op, value);
    }
    if (address >= MPB_BASE + 0x200 && address < MPB_BASE + 0x200 + sizeof d->mpb_txvec) {
        if (d->system[70] & 0x08u) return EMU_FAULT;
        return config_register(&d->mpb_txvec[(address - MPB_BASE - 0x200) / 4], op, value);
    }
    if (address >= 0x80b400 && address < 0x80b540) {
        // BLE XVR stalls the AHB bus if BLE power domain is down or BLE clock is gated.
        if ((d->system[70] & 0x10u) || (d->clocks[4] & 0x2u)) return EMU_FAULT;
        unsigned off = address - 0x80b400;
        if (off < 0x40) {
            // Analog SPI bank (REG00..REG0F) is write-only on silicon; CPU reads return zero.
            if (op == EMU_READ) *value = 0;
            else d->ble_xvr[off / 4] = (uint32_t)*value;
            return EMU_OK;
        }
        if (op == EMU_READ && (d->system[2] & (1u << 15)) && (d->ble_xvr[0x94 / 4] & 0x2800u) == 0x2800u &&
            (off == 0x48 || off == 0x4c || off == 0x50 || off == 0x5c)) {
            uint32_t t = (uint32_t)d->mac_ticks;
            if (off == 0x48) *value = 0x150u | (t & 7u);
            else if (off == 0x4c) *value = 0x57000000u | ((t & 7u) << 16) | ((t * 37u) & 0xffu);
            else if (off == 0x50) *value = ((t & 7u) << 24) | 0x00080000u;
            else *value = 0x01020000u | ((t * 0x45d9f3bu) & 0xffffu);
            return EMU_OK;
        }
        return config_register(&d->ble_xvr[off / 4], op, value);
    }
    if (address >= 0x900000 && address < 0x900104) {
        if ((d->system[70] & 0x10u) || (d->clocks[4] & 0x2u)) return EMU_FAULT;
        return ble_access(d, true, address - 0x900000, op, value);
    }
    if (address >= 0x900800 && address < 0x900994) {
        if ((d->system[70] & 0x10u) || (d->clocks[4] & 0x2u)) return EMU_FAULT;
        return ble_access(d, false, address - 0x900800, op, value);
    }
    if (address >= 0xc0000000u && address < 0xc0008600u && (d->system[70] & 0x04u)) {
        // Wi-Fi MAC power domain is off (AHB stall on silicon).
        return EMU_FAULT;
    }
    if (address >= 0xc0000800u && address < 0xc0000c00u) {
        // MAC MIB counter bank is read-only on silicon; direct writes fault.
        if (op != EMU_READ) return EMU_FAULT;
        *value = d->mac_mib[(address - 0xc0000800u) / 4];
        return EMU_OK;
    }
    if (address >= 0xc000011cu && address <= 0xc0000124u && op == EMU_READ) {
        uint64_t us = d->mac_ticks / 40;
        *value = address == 0xc000011cu ? (uint32_t)d->mac_ticks :
                 address == 0xc0000120u ? (uint32_t)us : (uint32_t)(us >> 32);
        return EMU_OK;
    }
    if ((address == 0xc0008548u || address == 0xc000854cu) && op == EMU_READ) {
        *value = d->mac_dma[address == 0xc0008548u ? 14 : 15];
        return EMU_OK;
    }
    if (address >= 0xc0008524u && address <= 0xc0008534u && op == EMU_READ) {
        // A newly submitted head stays current until TX consumes it.
        unsigned queue = (address - 0xc0008524u) / 4;
        *value = d->mac_dma[0] & (0x100u << queue) ? d->mac_dma[6 + queue] : 0;
        return EMU_OK;
    }
    if (address >= 0xc0008180u && address <= 0xc00081c0u) {
        // Host packet calls consume posted heads. Register writes alone do not complete transfers.
        unsigned index = (address - 0xc0008180u) / 4;
        if (index <= 1) {
            if (op == EMU_READ) *value = d->mac_dma[0];
            else if (index) d->mac_dma[0] &= ~(uint32_t)*value;
            else d->mac_dma[0] |= (uint32_t)*value;
            return EMU_OK;
        }
        if (index == 12 || index == 13 || (index <= 5 && op == EMU_WRITE)) return EMU_FAULT;
        return config_register(&d->mac_dma[index], op, value);
    }
    if (address == 0xc0000700u) return config_register(&d->mac_aux, op, value);
    if (address == 0xc00080a4u || address == 0xc00080a8u) {
        uint64_t now = d->mac_ticks / 40, tsf = now + d->tsf_offset;
        unsigned shift = address == 0xc00080a4u ? 0 : 32;
        if (op == EMU_READ) *value = (uint32_t)(tsf >> shift);
        else d->tsf_offset = ((tsf & ~(0xffffffffull << shift)) | (*value << shift)) - now;
        return EMU_OK;
    }
    if (address == 0xc0008040u && op == EMU_READ) {
        uint32_t interval = (d->mac[0x64 / 4] & 0xffff) << 10;
        uint64_t tsf = d->mac_ticks / 40 + d->tsf_offset;
        *value = interval ? ((interval - tsf % interval) >> 5) & 0xffff : 0;
        return EMU_OK;
    }
    if (address == 0xc0008048u) return config_register(&d->doze, op, value);
    if (address >= 0xc0008160u && address <= 0xc0008168u) {
        if (address == 0xc0008168u && op == EMU_WRITE)
            return *value & 0x80000000u ? compute_airtime(d) : EMU_OK;
        return config_register(&d->airtime[(address - 0xc0008160u) / 4], op, value);
    }
    if (address == 0xc0008050u) {
        if (op == EMU_READ) *value = 0;
        else if (*value == 1) mac_reset(d);
        else if (*value) return EMU_FAULT;
        return EMU_OK;
    }
    if (address >= 0xc000806cu && address <= 0xc000808cu) {
        unsigned i = (address - 0xc000806cu) / 4;
        if (i % 3 == 2) return config_register(&d->mac_irq[i], op, value);
        if (op == EMU_READ) *value = i < 3 ? mac_general_status(d) : d->mac_irq[i - i % 3];
        else if (i % 3 == 1) d->mac_irq[i - 1] &= ~(uint32_t)*value;
        else if (i == 6) d->mac_irq[i] |= (uint32_t)*value;
        // Restoring a read-only status word has no effect.
        return EMU_OK;
    }
    if (address == 0xc00000c4u && op == EMU_WRITE) {
        uint32_t ctrl = *value, slot = (ctrl >> 16) & 1023;
        uint32_t *lo = &d->mac[0xbc / 4], *hi = &d->mac[0xc0 / 4];
        switch (ctrl >> 29) {
            case 0: break;
            case 1: {
                int found = station_find(d, *lo, *hi & 0xffff);
                ctrl = found < 0 ? 0x10000000u : (uint32_t)found << 16;
                break;
            }
            case 2:
                if (ctrl & 0x700) return EMU_UNSUPPORTED;
                d->station[slot][0] = *lo;
                d->station[slot][1] = *hi & 0xffff;
                break;
            case 4:
                *lo = d->station[slot][0];
                *hi = d->station[slot][1];
                break;
            default: return EMU_UNSUPPORTED;
        }
        d->mac[0xc4 / 4] = ctrl & 0x1fffffff;
        return EMU_OK;
    }
    if (address >= 0xc0000000u && address < 0xc0000560u) {
        unsigned index = (address - 0xc0000000u) / 4;
        // Save/restore window. Reserved slots and counters read as reset values.
        if (index <= 3 || index == 0x50c / 4 || index == 0x154 / 4 || index == 0x158 / 4 ||
            (index >= 0x11c / 4 && index <= 0x124 / 4)) {
            if (op == EMU_READ) *value = d->mac[index];
            return EMU_OK;
        }
        if ((index < 0x154 / 4 && index != 14) || (index >= 128 && index <= 131) || index == 0x220 / 4 || index == 0x224 / 4 ||
            (index >= 0x290 / 4 && index <= 0x298 / 4) ||
            index == 0x310 / 4 || index == 0x510 / 4 || index == 0x55c / 4)
            return config_register(&d->mac[index], op, value);
        if (index == 14) {
            // Synchronous IDLE/ACTIVE control only, independent of packet delivery.
            if (op == EMU_READ) *value = d->mac[index];
            else {
                unsigned request = (*value >> 4) & 15;
                if (request != 0 && request != 3) return EMU_FAULT;
                if (!request && d->mac[index]) d->mac_irq[0] |= 4;
                d->mac[index] = request * 0x11;
            }
            return EMU_OK;
        }
        return EMU_FAULT;
    }
    if (address == 0x802480) {
        if (op == EMU_READ) *value = d->random_enabled;
        else d->random_enabled = *value & 0xffu;
        return EMU_OK;
    }
    if (address == 0x802484 && op == EMU_READ) {
        if (!(d->random_enabled & 1u)) {
            *value = d->random_word;
            return EMU_OK;
        }
        if (d->random_ready) {
            *value = d->random_word;
            d->random_word = 0;
            d->random_ready = false;
            return EMU_OK;
        }
    }
    if (address == 0x802900) {
        if (op == EMU_READ) *value = d->watchdog;
        else {
            // Register latches every 24-bit write for readback; only a valid
            // 0x5A0000|period -> 0xA50000|period pair reloads the countdown.
            uint32_t word = (uint32_t)*value & 0xffffffu;
            unsigned key = (word >> 16) & 255u;
            d->watchdog = word;
            if (key == 0xa5u && d->watchdog_key == (0x5a0000u | (word & 0xffffu))) {
                d->watchdog_remaining = word & 0xffffu;
                d->watchdog_phase = 0;
            }
            d->watchdog_key = key == 0x5au ? word : 0;
        }
        return EMU_OK;
    }
    if (address >= 0x802c00 && address <= 0x802c10) {
        unsigned index = (address - 0x802c00) / 4;
        if (!index && op == EMU_WRITE) {
            if (*value & ADC_CLEAR) d->adc_irq = false;
            if ((d->adc[0] ^ *value) & 0x7c) d->adc_phase = 0;
            d->adc[0] = (*value & 0x1ffffeff) | (d->adc[0] & ADC_EMPTY);
            return EMU_OK;
        }
        if (index == 2 && op == EMU_WRITE) {
            // Calibration trigger bit 8 clears when SARADC is enabled and clocked;
            // when disabled/gated it remains latched as observed on silicon.
            bool active = (d->adc[0] & ADC_ENABLE) && !(d->clocks[2] & (1u << 7));
            d->adc[2] = active ? ((uint32_t)*value & ~0x100u) : (uint32_t)*value;
            return EMU_OK;
        }
        if (index == 1 || index == 4) {
            if (op == EMU_WRITE) return EMU_FAULT;
            *value = d->adc[index];
            d->adc[0] |= ADC_EMPTY;
            return EMU_OK;
        }
        return config_register(&d->adc[index], op, value);
    }
    if (address >= 0x802a80 && address < 0x802ad0) {
        // Legacy PWM window reads zero on BL2028N silicon; active PWM groups live at 0x802b00.
        if (op == EMU_READ) *value = 0;
        return EMU_OK;
    }
    if (address >= 0x802b00 && address < 0x802bc0) {
        unsigned group = (address - 0x802b00) / 64, index = (address & 63) / 4;
        uint32_t *pwm = d->pwm[group];
        if (index >= 12 || (index >= 10 && op == EMU_WRITE)) return EMU_FAULT;
        if (index == 0 && op == EMU_WRITE) {
            uint32_t next = (uint32_t)*value;
            if ((next ^ pwm[0]) & 0x00ff0000u) d->pwm_phase[group] = 0;
            if (!(next & 0x08u)) d->pwm_counter[group][0] = 0;
            if (!(next & 0x0800u)) d->pwm_counter[group][1] = 0;
            pwm[0] = (next & 0x03ffffffu) | (pwm[0] & ~next & 0xc0000000u);
            return EMU_OK;
        }
        if (index == 9 && op == EMU_WRITE) {
            if (d->clocks[2] & (1u << (9u + 2u * group))) {
                pwm[9] = (uint32_t)*value & 3u;
                return EMU_OK;
            }
            if (*value & 1u) pwm[10] = d->pwm_counter[group][0];
            if (*value & 2u) pwm[11] = d->pwm_counter[group][1];
            pwm[9] = 0;
            return EMU_OK;
        }
        if (index == 9 && op == EMU_WRITE) return EMU_FAULT;
        return config_register(&pwm[index], op, value);
    }
    if (address >= 0x809000 && address < 0x8090e4) return dma_access(d, address - 0x809000, op, value);
    if (address >= FLASH_BASE && address < FLASH_BASE + 0x28)
        return flash_access(d, address - FLASH_BASE, op, value);
    if (address == CHIP_ID && op == EMU_READ) {
        *value = 0x7231c;
        return EMU_OK;
    }
    if (address == CHIP_ID + 4 && op == EMU_READ) {
        *value = 0x20521029;
        return EMU_OK;
    }
    if (address > 0x01050000 && address <= 0x01050400) {
        unsigned off = address - 0x01050000;
        if (off == 0x400) return config_register(&d->radio_tail, op, value);
        uint32_t *reg = &d->radio[off / 4];
        if (off == 4 && op == EMU_WRITE) {
            // RF SPI configuration writes complete synchronously.
            *reg = (uint32_t)*value & 0xf0000000;
            return EMU_OK;
        }
        if (off == 0xf0) {
            if (op == EMU_READ) *value = rc_rxavg_word(d);
            else *reg = (uint32_t)*value & 0xf8000000u; // Bits [26:24] are hardwired zero; bit 27 is writable.
            return EMU_OK;
        }
        if (off == 0x15c) {
            if (op != EMU_READ) return EMU_FAULT;
            *value = rc_adc_rssi_word(d);
            return EMU_OK;
        }
        if (off == 4 || off == 0x14 || off == 0x20 || off == 0x2c || off == 0x38 || off == 0x44 ||
            off == 0x64 || off == 0x68 || off == 0x70 || off == 0x78 || (off >= 0x80 && off < 0xf0) ||
            (off >= 0xf8 && off <= 0x10c) || (off >= 0x130 && off <= 0x138) ||
            (off >= 0x13c && off <= 0x148) || off == 0x150 || off == 0x154 || (off >= 0x168 && off <= 0x170) ||
            (off >= 0x190 && off <= 0x1a8) || off == 0x200)
            return config_register(reg, op, value);
        if (off > 0x200 && off < 0x400) {
            if (op == EMU_READ) *value = 0xe0ab1b8fu;
            return EMU_OK;
        }
        return EMU_FAULT;
    }
    if (address == 0x01050000) {
        // RC_CNTL_STAT. Bit 8 reflects PLL unlock in manual integer mode.
        if (op == EMU_WRITE) d->radio_control = (uint32_t)*value & 0xc0000109u;
        else {
            *value = d->radio_control;
            if ((d->radio_control & 0x40000009u) == 9) *value |= 4u << 16;
            if (rf_pll_unlocked(d)) *value |= 0x100u;
        }
        return EMU_OK;
    }
    if (address >= LA_BASE && address < LA_BASE + 20) {
        // Hardware Logic Analyzer (0x00808000..0x00808013); +0x04 also stores startup wake snapshot.
        unsigned idx = (unsigned)(address - LA_BASE) / 4;
        if (op == EMU_READ) {
            *value = d->la[idx];
            return EMU_OK;
        }
        if (idx != 3) d->la[idx] = (uint32_t)*value;
        return EMU_OK;
    }
    if (address >= CHIP_ID + 8 && address < CHIP_ID + sizeof d->system) {
        unsigned index = (address - CHIP_ID) / 4;
        if (index == 29) {
            if (op == EMU_READ) *value = d->system[29];
            else {
                if ((*value & 3) == 3) return EMU_FAULT;
                d->system[29] = *value & 0x00ff1f02u;
                // Blank fuse read completes with DATA_VALID (bit 8) set, matching silicon.
                if (*value & 1) d->system[30] = 0x100u;
            }
            return EMU_OK;
        }
        if (index == 30 && op == EMU_READ) {
            *value = d->system[30];
            return EMU_OK;
        }
        if (index == 74 || index == 83) {
            if (op == EMU_WRITE) d->system[index] &= ~(uint32_t)*value;
            else *value = d->system[index];
            return EMU_OK;
        }
        if (index == 75 && op == EMU_WRITE) {
            if ((*value >> 20) == 0xa5c) d->system[index] = *value & 0xfffff;
            return EMU_OK;
        }
        if (index == 67 || index == 69) {
            if (op == EMU_READ) *value = 0;
            else {
                // Power requests are strobes. Status reflects the requested domain immediately.
                unsigned hi = (*value >> 16) & 0xffff, lo = *value & 0xffff;
                unsigned bit = index == 67 ? 8 : 16;
                if (hi == 1) d->system[70] &= ~bit;
                if (hi == (index == 67 ? 0xd802 : 0xdb1e)) d->system[70] |= bit;
                if (index == 67 && lo == 1) d->system[70] &= ~4u;
                if (index == 67 && lo == 0xd802) d->system[70] |= 4;
            }
            return EMU_OK;
        }
        if (index == 14 && op == EMU_READ) {
            *value = modem_debug_word(d, d->mac_ticks);
            return EMU_OK;
        }
        if (index >= 18 && index <= 21) {
            // SCTRL_LA_SAMPLE registers read zero and ignore writes on BL2028N/BK7231N.
            if (op == EMU_READ) *value = 0;
            return EMU_OK;
        }
        if (index == 76 && op == EMU_WRITE) {
            // Bias register mirrors the 5-bit bias code [12:8] into status [20:16].
            uint32_t w = (uint32_t)*value & 0x0000ffffu;
            d->system[76] = w | ((w & 0x1f00u) << 8);
            return EMU_OK;
        }
        if (index == 84 && op == EMU_WRITE) {
            d->system[84] = (uint32_t)*value & 0xffffu;
            return EMU_OK;
        }
        if (index == 85) return config_register(&d->cal_config, op, value);
        if (index == 86) {
            if (op == EMU_READ) *value = d->cal_enable;
            else {
                uint32_t next = (uint32_t)*value & 1u;
                if ((next & 1u) && !(d->cal_enable & 1u)) {
                    if (d->cal_disabled_ticks >= 2u) {
                        d->cal_seconds = d->cal_config;
                        d->cal_subticks = 0;
                    }
                    d->cal_disabled_ticks = 0;
                } else if (!(next & 1u) && (d->cal_enable & 1u)) {
                    d->cal_disabled_ticks = 0;
                }
                d->cal_enable = next;
            }
            return EMU_OK;
        }
        if (index == 87 && op == EMU_READ) {
            *value = d->cal_seconds;
            return EMU_OK;
        }
        if (index == 88 && op == EMU_READ) {
            *value = d->cal_subticks & 0xffffu;
            return EMU_OK;
        }
        if (index == 70 && op == EMU_WRITE) return EMU_FAULT;
        if (index <= 4 || (index >= 7 && index <= 16) || (index >= 22 && index <= 28) ||
            (index >= 30 && index <= 37) ||
            (index >= 64 && index <= 66) || (index >= 70 && index <= 82) || index == 84)
            return config_register(&d->system[index], op, value);
    }
    if (address >= ICU && address < ICU + 0x1c) return config_register(&d->clocks[(address - ICU) / 4], op, value);
    if (address >= ICU + 0x40 && address <= ICU + 0x50) {
        if (address == ICU + 0x48 || address == ICU + 0x4c) {
            uint32_t pending = pending_sources(d);
            if (op == EMU_READ) *value = address == ICU + 0x48 ? pending : pending & d->interrupt_enable[0];
            return EMU_OK;
        }
        return config_register(&d->interrupt_enable[(address - ICU - 0x40) / 4], op, value);
    }
    if (address == GPIO_BASE + 0x80) {
        if (op == EMU_READ) *value = d->gpio_mux[0];
        else d->gpio_mux[0] = (uint32_t)*value & 0xf0fff00fu;
        return EMU_OK;
    }
    if (address >= GPIO_BASE + 0x84 && address <= GPIO_BASE + 0x90) {
        unsigned index = (address - GPIO_BASE - 0x84) / 4;
        if (index == 3) {
            if (op == EMU_READ) *value = d->gpio_pending;
            else d->gpio_pending &= ~(uint32_t)*value;
        } else {
            config_register(index ? &d->gpio_mode[index - 1] : &d->gpio_irq, op, value);
        }
        if (op == EMU_WRITE) gpio_sample(d, d->inputs);
        return EMU_OK;
    }
    if (address == GPIO_BASE + 0x98) {
        if (op == EMU_READ) *value = d->gpio_extra;
        else d->gpio_extra = *value & 3; // No injected PLL unlock events.
        return EMU_OK;
    }
    if (address == GPIO_BASE + 0xb8 || address == GPIO_BASE + 0xbc) {
        return config_register(&d->gpio_mux[1 + (address - GPIO_BASE - 0xb8) / 4], op, value);
    }
    if (address >= TIMERS && address < TIMERS + 2 * TIMER_BANK_SIZE) {
        unsigned off = (unsigned)(address - TIMERS);
        unsigned bank = off / TIMER_BANK_SIZE;
        d->timer_accesses |= 1u << bank;
        return timer_access(&d->timers[bank], (off % TIMER_BANK_SIZE) / 4, op, value,
                            d->timer_profile == EMU_BL2028N_TIMERS_CUCO_Z6_N);
    }
    if (address >= GPIO_BASE && address < GPIO_BASE + GPIO_COUNT * 4) {
        unsigned i = (unsigned)(address - GPIO_BASE) / 4;
        if (op == EMU_WRITE) {
            // The application writes P12/P13 while configuring UART2. Both holes read zero.
            if (i == 12 || i == 13) return EMU_OK;
            if (!(pads & (1u << i)) || (*value & ~0x7fu)) return EMU_FAULT;
            d->pins[i] = (uint32_t)*value & ~1u;
        } else {
            *value = d->pins[i] | ((d->inputs >> i) & 1);
        }
        return EMU_OK;
    }
    // SDIO / SD-Host controller (0x00802d00..0x00802d37): CMD_CTRL (bit 0 auto-clears & sets CMD_END), W1C status.
    if (address >= SDIO_BASE && address < SDIO_BASE + 56) {
        unsigned idx = (unsigned)(address - SDIO_BASE) / 4;
        if (op == EMU_READ) {
            *value = d->sdio[idx];
            return EMU_OK;
        }
        if (idx == 0) {
            if (*value & 1u) d->sdio[9] |= 1u;
            d->sdio[0] = (uint32_t)*value & ~1u;
        } else if (idx == 9) d->sdio[9] &= ~(uint32_t)*value;
        else d->sdio[idx] = (uint32_t)*value;
        return EMU_OK;
    }
    // Hardware IRDA receiver (0x00802400..0x0080240f): CTRL, INT_MASK, INT_STAT (W1C), RX_FIFO.
    if (address >= IRDA_BASE && address < IRDA_BASE + 16) {
        unsigned idx = (unsigned)(address - IRDA_BASE) / 4;
        if (op == EMU_READ) {
            *value = d->irda[idx];
            return EMU_OK;
        }
        if (idx == 0) d->irda[0] = (uint32_t)*value & 0x02ffffffu;
        else if (idx == 1) d->irda[1] = (uint32_t)*value & 0x3fu;
        else if (idx == 2) d->irda[2] &= ~((uint32_t)*value & 0x3fu);
        return EMU_OK;
    }
    // I2C2 / SMBus (0x00802600..0x0080260b): CN, STAT, DAT observed on silicon.
    if (address >= I2C2 && address < I2C2 + 12) {
        unsigned idx = (unsigned)(address - I2C2) / 4;
        if (op == EMU_READ) *value = d->i2c2[idx];
        else d->i2c2[idx] = (uint32_t)*value;
        return EMU_OK;
    }
    // Enhanced SPI (0x00802700..0x0080270f): CTRL, CONFIG, STAT (0x3 idle), DAT.
    if (address >= SPI_BASE && address < SPI_BASE + 16) {
        unsigned idx = (unsigned)(address - SPI_BASE) / 4;
        if (op == EMU_READ) {
            *value = d->spi[idx];
            return EMU_OK;
        }
        if (idx == 0 || idx == 1) d->spi[idx] = (uint32_t)*value;
        else if (idx == 3) d->spi[3] = (d->spi[1] & 2u) ? 0u : d->spi[3];
        return EMU_OK;
    }
    if (address == I2C1 + 4) {
        if (op == EMU_READ) *value = d->i2c_data;
        else d->i2c_data = *value & 0xff;
        return EMU_OK;
    }
    if (address == I2C1) {
        if (op == EMU_READ) {
            *value = d->i2c_config;
            return EMU_OK;
        }
        uint32_t control = *value & 0xffdf;
        uint32_t status = d->i2c_config & (I2C_BUSY | (*value & I2C_SI));
        // Empty bus. Address completes immediately without ACK. Software clears SI.
        if (!(control & I2C_EN)) status = 0;
        else if (control & I2C_STOP) status &= ~I2C_BUSY;
        else if ((control & I2C_START) && !(d->clocks[2] & 4) && !(status & I2C_BUSY))
            status |= I2C_BUSY | I2C_SI;
        d->i2c_config = (control & ~I2C_STOP) | status;
        return EMU_OK;
    }
    if (address == UART1_BASE + 0x14 || address == UART2_BASE + 0x14) {
        uint32_t *pending = &d->uart[address == UART2_BASE + 0x14][5];
        if (op == EMU_READ) *value = *pending;
        else *pending &= ~(uint32_t)*value;
        return EMU_OK;
    }
    if (address == UART1_BASE + 8 || address == UART2_BASE + 8) {
        if (op != EMU_READ) return EMU_FAULT;
        unsigned count = d->meter[address == UART2_BASE + 8].count;
        *value = TX_READY | (1u << 17) | (count ? (1u << 21) | (count << 8) : 1u << 19);
        if (count == 64) *value |= 1u << 18;
        return EMU_OK;
    }
    if (address == UART1_BASE + 12 || address == UART2_BASE + 12) {
        unsigned uart = address == UART2_BASE + 12;
        meter_link *link = &d->meter[uart];
        if (op == EMU_WRITE) uart_tx(d, uart, (uint8_t)*value);
        else if (op == EMU_READ && link->count) {
            *value = link->fifo[link->head] << 8;
            link->head = (link->head + 1) % sizeof link->fifo;
            --link->count;
        } else return EMU_FAULT;
        return EMU_OK;
    }
    if ((address >= UART1_BASE && address < UART1_BASE + 0x20) ||
        (address >= UART2_BASE && address < UART2_BASE + 0x20)) {
        return config_register(&d->uart[address >= UART2_BASE][(address & 0x1f) / 4], op, value);
    }
    return EMU_FAULT;
}

static const emu_device_ops_t ops = {.access = access, .reset = reset, .advance = advance, .prepare_core = prepare};
static void destroy(void *context) {
    free(((bl2028n *)context)->physical);
    free(context);
}

emu_result_t emu_bl2028n_load_flash(emu_machine_t *m, const uint8_t *image, size_t size) {
    if (!m || m->owned_device_free != destroy || !image || size != FLASH_SIZE) return EMU_INVALID;
    bl2028n *d = m->owned_device;
    if (!d->physical) d->physical = malloc(FLASH_SIZE);
    if (!d->physical) return EMU_NOMEM;
    if (image != d->physical) memcpy(d->physical, image, size);
    d->remaining = d->queued = 0;
    region_t *code = &m->region[0];
    for (size_t i = 0; i < CODE_SIZE / 32; ++i)
        memcpy(code->ram + 32 * i, d->physical + 34 * i, 32);
    d->code = code->ram;
    code->writable = 0;
    // Direct CPU stores to the XIP flash window do not alter NOR backing storage.
    code->ignored_cpu_store_widths = 1 | 2 | 4;
    return EMU_OK;
}

emu_result_t emu_bl2028n_copy_flash(const emu_machine_t *m, uint8_t *image, size_t size) {
    if (!m || m->owned_device_free != destroy || !image || size != FLASH_SIZE) return EMU_INVALID;
    const bl2028n *d = m->owned_device;
    if (!d->physical) return EMU_INVALID;
    memcpy(image, d->physical, size);
    return EMU_OK;
}

emu_machine_t *emu_bl2028n_create(uint32_t hz, uint32_t entry) {
    emu_machine_t *m = emu_machine_create(hz);
    if (!m) return NULL;
    bl2028n *d = calloc(1, sizeof(*d));
    if (!d) {
        emu_machine_destroy(m);
        return NULL;
    }
    m->owned_device = d;
    m->owned_device_free = destroy;
    d->machine = m;
    d->hz = hz;
    d->bus = &m->bus;
    reset(d);
    if (emu_machine_map_ram(m, 0, CODE_SIZE, 1) != EMU_OK || emu_machine_map_ram(m, 0x3f0000, 0x10000, 1) != EMU_OK ||
        emu_machine_map_ram(m, 0x400000, 0x30000, 1) != EMU_OK ||
        emu_machine_map_ram(m, 0x910000, 0x4000, 1) != EMU_OK ||
        emu_machine_map_device(m, 0x1000000, sizeof d->modem_stat, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x1000800, sizeof d->modem, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x1002000, sizeof d->agc, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x1003030, 0x18, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, AGC_UCODE_BASE, sizeof d->agc_ucode, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, MPB_BASE, sizeof d->mpb_ctrl, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, MPB_BASE + 0x200, sizeof d->mpb_txvec, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x80b400, sizeof d->ble_xvr, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x900000, 0x104, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x900800, 0x194, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0xc0000000u, 0x560, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0xc0000800u, sizeof d->mac_mib, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0xc0008524u, 0x2c, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0xc0008180u, 0x44, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0xc0000700u, 4, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0xc0008040u, 0x12c, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x802480, 8, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x802900, 4, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x802c00, 0x14, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x802a80, 0x50, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x802b00, 0xc0, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x809000, 0xe4, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, FLASH_BASE, 0x28, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, CHIP_ID, sizeof d->system, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x01050000, sizeof d->radio + 4, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, LA_BASE, 20, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, ICU, 0x54, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, SDIO_BASE, 56, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, IRDA_BASE, 16, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, I2C2, 12, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, SPI_BASE, 16, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, I2C1, 8, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, UART1_BASE, 0x120, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, TIMERS, 2 * TIMER_BANK_SIZE, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, GPIO_BASE, 0xc0, &ops, d) != EMU_OK || emu_machine_add_armv5(m, hz, entry) < 0) {
        emu_machine_destroy(m);
        return NULL;
    }
    return m;
}

// Costs are marginal cycles in the measured ITCM loop. The sequential profiles
// distribute the observed average across the window, without modeling a cache.
static uint32_t bl2028n_load_cycles(emu_armv5_read_state *s, unsigned scenario, uint32_t address, bool sequential) {
    if (address >= 0x400000 && address < 0x430000) return 1;
    if ((address >= 0x800000 && address < 0x910000) || (address >= 0x01000000 && address < 0x01070000) ||
        (address >= 0xc0000000u && address < 0xc0008600u))
        return 6;
    if ((address >= 0x3f0000 && address < 0x400000) || (address >= 0x910000 && address < 0x914000)) return 2;
    if (address < CODE_SIZE) {
        unsigned index = s->flash_loads++;
        if (scenario == EMU_BL2028N_FIRST_PASS) {
            if (sequential) return 17;
            if (!index) return 268;
        }
        return 2 + (sequential && index % 8 == 7);
    }
    return 3;
}

static bool paired_gpio_read(uint32_t a, uint32_t b) {
    return a == 0x802800 && (b == 0x401900 || b == 0x10000 || b == 0x3fe000);
}

static uint32_t bl2028n_read_cost(emu_armv5_read_state *s, unsigned scenario, uint32_t pc, uint32_t address, bool sequential) {
    if (pc < 0x3f0000 || pc >= 0x400000) return 3;
    uint32_t cycles = bl2028n_load_cycles(s, scenario, address, sequential);
    if (s->last_load_cycles && pc == s->last_load_pc + 4 &&
        (paired_gpio_read(s->last_load_address, address) || paired_gpio_read(address, s->last_load_address))) {
        // The measured pair costs eight cycles plus the first fixed flash penalty,
        // independent of order. Do not count a load in two overlapping pairs.
        uint32_t previous = s->last_load_cycles;
        s->last_load_cycles = 0;
        return 8 + (cycles == 268 ? 266 : 0) - (previous == 268 ? 2 : previous);
    }
    s->last_load_cycles = cycles;
    s->last_load_pc = pc;
    s->last_load_address = address;
    return cycles;
}

emu_result_t emu_bl2028n_timing(emu_machine_t *m, unsigned scenario) {
    if (!m || m->owned_device_free != destroy || scenario > EMU_BL2028N_WARM ||
        (scenario && m->hz != 80000000)) return EMU_INVALID;
    emu_armv5_set_read_cost(m->cpu[0].state, scenario ? bl2028n_read_cost : NULL, scenario);
    return EMU_OK;
}

emu_result_t emu_bl2028n_timer_profile(emu_machine_t *m, unsigned profile) {
    if (!m || m->owned_device_free != destroy || profile > EMU_BL2028N_TIMERS_CUCO_Z6_N)
        return EMU_INVALID;
    bl2028n *d = m->owned_device;
    if (m->time || d->timer_accesses) return EMU_BUSY;
    d->timer_profile = profile;
    return EMU_OK;
}

uint32_t emu_bl2028n_timer_accesses(const emu_machine_t *m) {
    if (!m || m->owned_device_free != destroy) return 0;
    const bl2028n *d = m->owned_device;
    return d->timer_accesses;
}

emu_result_t emu_bl2028n_adc_input(emu_machine_t *m, unsigned channel, int sample) {
    if (!m || m->owned_device_free != destroy || channel >= 16 || sample < -1 || sample > 65535)
        return EMU_INVALID;
    bl2028n *d = m->owned_device;
    if (sample < 0) d->adc_sources &= ~(1u << channel);
    else {
        d->adc_sources |= 1u << channel;
        d->adc_input[channel] = (uint16_t)sample;
    }
    return EMU_OK;
}

emu_result_t emu_bl2028n_supply_random(emu_machine_t *m, uint32_t word) {
    if (!m || m->owned_device_free != destroy) return EMU_INVALID;
    bl2028n *d = m->owned_device;
    if (d->random_ready) return EMU_BUSY;
    d->random_word = word;
    d->random_ready = true;
    return EMU_OK;
}

emu_result_t emu_bl2028n_inputs(emu_machine_t *m, uint32_t levels) {
    if (!m || m->owned_device_free != destroy || (levels & ~pads)) return EMU_INVALID;
    gpio_sample(m->owned_device, levels);
    return EMU_OK;
}

uint32_t emu_bl2028n_outputs(const emu_machine_t *m) {
    if (!m || m->owned_device_free != destroy) return 0;
    const bl2028n *d = m->owned_device;
    uint32_t out = 0;
    for (unsigned i = 0; i < GPIO_COUNT; ++i) {
        if ((pads & (1u << i)) && !(d->pins[i] & 0x48u) && (d->pins[i] & 0x02u))
            out |= 1u << i;
    }
    return out;
}

uint32_t emu_bl2028n_watchdog_resets(const emu_machine_t *m) {
    if (!m || m->owned_device_free != destroy) return 0;
    return ((const bl2028n *)m->owned_device)->watchdog_resets;
}

uint32_t emu_bl2028n_tx(const emu_machine_t *m, unsigned uart) {
    if (!m || m->owned_device_free != destroy || uart > 1) return 0;
    const bl2028n *d = m->owned_device;
    return (d->tx_count[uart] << 8) | d->last_tx[uart];
}

emu_result_t emu_bl2028n_bl0942(emu_machine_t *m, unsigned uart, unsigned address, const uint8_t *sample) {
    if (!m || m->owned_device_free != destroy || uart > 1 || address > 3) return EMU_INVALID;
    bl2028n *d = m->owned_device;
    meter_link *link = &d->meter[uart];
    if (!sample || address != link->address) {
        memset(link, 0, sizeof *link);
        d->uart[uart][5] &= ~0x46u;
    }
    if (sample) {
        link->attached = true;
        link->address = address;
        memcpy(link->sample, sample, sizeof link->sample);
    }
    return EMU_OK;
}

static int ble_read_tx(emu_machine_t *m, unsigned tx, uint8_t *packet, unsigned capacity, bool consume) {
    if (!m || m->owned_device_free != destroy || !packet || (tx & 1) || tx > 0x4000 - 16) return EMU_INVALID;
    uint8_t *ram = m->bus.direct(m->bus.context, 0x910000, 0x4000, 1);
    if (!ram) return EMU_FAULT;
    uint8_t *t = ram + tx;
    if (t[1] & 0x80) return EMU_BUSY;
    unsigned n = t[3], from = t[4] | (t[5] << 8);
    if (n + 2 > capacity || from + n > 0x4000 || (n && from < tx + 16 && tx < from + n)) return EMU_FAULT;
    packet[0] = t[2];
    packet[1] = n;
    memcpy(packet + 2, ram + from, n);
    if (consume) t[1] |= 0x80;
    return (int)n + 2;
}

int emu_bl2028n_ble_tx(emu_machine_t *m, unsigned tx, uint8_t *packet, unsigned capacity) {
    return ble_read_tx(m, tx, packet, capacity, true);
}

emu_result_t emu_bl2028n_ble_rx(emu_machine_t *m, unsigned rx, unsigned capacity, const uint8_t *packet, unsigned size) {
    if (!m || m->owned_device_free != destroy || !packet || (rx & 1) || rx > 0x4000 - 28 ||
        capacity > 255 || size < 2 || size != packet[1] + 2u) return EMU_INVALID;
    uint8_t *ram = m->bus.direct(m->bus.context, 0x910000, 0x4000, 1);
    if (!ram) return EMU_FAULT;
    uint8_t *r = ram + rx;
    if (r[1] & 0x80) return EMU_BUSY;
    unsigned n = packet[1], to = r[20] | (r[21] << 8);
    if (n > capacity || to + capacity > 0x4000 || (n && to < rx + 28 && rx < to + n)) return EMU_FAULT;
    memcpy(ram + to, packet + 2, n);
    r[2] = r[3] = 0;
    r[4] = packet[0];
    r[5] = n;
    r[1] |= 0x80;
    return EMU_OK;
}

emu_result_t emu_bl2028n_ble_cte(emu_machine_t *m, const uint8_t *iq, unsigned pairs) {
    if (!m || m->owned_device_free != destroy || !iq || !pairs || pairs > 82) return EMU_INVALID;
    // Assume 4-byte aligned exchange-RAM byte offsets. No CTE scheduler,
    // RF sampling, antenna switching or implicit link-layer events.
    bl2028n *d = m->owned_device;
    unsigned offset = d->ble[0x180 / 4];
    if (!offset) return EMU_BUSY;
    if ((offset & 3) || offset > 0x4000 - 168) return EMU_FAULT;
    uint8_t *p = m->bus.direct(m->bus.context, 0x910000 + offset, 168, 1);
    if (!p) return EMU_FAULT;
    if (p[1] & 0x80) return EMU_BUSY;
    memcpy(p + 4, iq, 2 * pairs);
    p[1] |= 0x80;
    d->ble[0x180 / 4] = p[0] | ((p[1] & 0x3f) << 8);
    return EMU_OK;
}

emu_result_t emu_bl2028n_ble_exchange(emu_machine_t *sender, unsigned tx, emu_machine_t *receiver,
                                     unsigned rx, unsigned capacity) {
    if (sender == receiver) return EMU_INVALID;
    uint8_t packet[257];
    int n = ble_read_tx(sender, tx, packet, sizeof packet, false);
    if (n < 0) return (emu_result_t)n;
    emu_result_t result = emu_bl2028n_ble_rx(receiver, rx, capacity, packet, n);
    if (result == EMU_OK) {
        uint8_t *ram = sender->bus.direct(sender->bus.context, 0x910000, 0x4000, 1);
        ram[tx + 1] |= 0x80;
    }
    return result;
}

// OpenBK7231N hal_desc.h tx_hd and rx_hd. Only permit DMA inside SRAM.
static uint32_t mac_word(const uint8_t *p) {
    return p[0] | (p[1] << 8) | (p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint8_t *mac_descriptor(bl2028n *d, uint32_t addr, uint32_t pattern) {
    if ((addr & 3) || addr < 0x400000 || addr > 0x430000 - 68) return NULL;
    uint8_t *p = d->bus->direct(d->bus->context, addr, 68, 1);
    return p && mac_word(p) == pattern ? p : NULL;
}

static uint8_t *mac_buffer(bl2028n *d, const uint8_t *h, uint32_t addr, unsigned size) {
    uint32_t start = mac_word(h + 16), end = mac_word(h + 20);
    if (start < 0x400000 || end >= 0x430000 || end < start || size > end - start + 1 ||
        (start < addr + 68 && addr <= end)) return NULL;
    return d->bus->direct(d->bus->context, start, size, 1);
}

static void mac_put(uint8_t *p, uint32_t word) {
    for (unsigned i = 0; i < 4; ++i) p[i] = word >> (8 * i);
}

static uint8_t *payload_desc(bl2028n *d, uint32_t addr, uint32_t pattern) {
    if ((addr & 3) || addr < 0x400000 || addr > 0x430000 - 20) return NULL;
    uint8_t *p = d->bus->direct(d->bus->context, addr, 20, 1);
    return p && mac_word(p) == pattern ? p : NULL;
}

static uint8_t *payload_data(bl2028n *d, uint8_t *p, unsigned size, bool write) {
    uint32_t start = mac_word(p + 8), end = mac_word(p + 12);
    if (start < 0x400000 || end >= 0x430000 || end < start || size > end - start + 1) return NULL;
    return d->bus->direct(d->bus->context, start, size, write);
}

int emu_bl2028n_wifi_tx(emu_machine_t *m, unsigned queue, uint8_t *packet, unsigned capacity) {
    if (!m || m->owned_device_free != destroy || queue > 4 || !packet) return EMU_INVALID;
    bl2028n *d = m->owned_device;
    unsigned bit = 0x100u << queue;
    if (!(d->mac_dma[0] & bit)) return EMU_BUSY;
    uint32_t addr = d->mac_dma[6 + queue];
    uint8_t *h = mac_descriptor(d, addr, 0xcafebabe);
    if (!h) return EMU_FAULT;
    if (h[63] & 0x80) return EMU_BUSY;
    if (mac_word(h + 8)) return EMU_UNSUPPORTED; // aggregate
    unsigned n = mac_word(h + 24) - 4, used = 0;
    if (n < 10 || n > 2352 || n > capacity) return EMU_FAULT;
    if (mac_word(h + 16)) {
        used = mac_word(h + 20) - mac_word(h + 16) + 1;
        uint8_t *data = mac_buffer(d, h, addr, used);
        if (!data || used > n) return EMU_FAULT;
        memcpy(packet, data, used);
    }
    uint32_t ptr = mac_word(h + 12);
    for (unsigned count = 0; ptr; ++count) {
        if (count == 16) return EMU_UNSUPPORTED;
        uint8_t *p = payload_desc(d, ptr, 0xcafefade);
        if (!p) return EMU_UNSUPPORTED;
        unsigned length = mac_word(p + 12) - mac_word(p + 8) + 1;
        uint8_t *data = payload_data(d, p, length, false);
        if (!data || length > n - used) return EMU_FAULT;
        memcpy(packet + used, data, length);
        used += length;
        ptr = mac_word(p + 4);
    }
    if (used != n) return EMU_FAULT;
    // Successful handoff to virtual medium. No physical ACK measurement.
    d->modem_stat[0x48 / 4] = n + 4; // TXVECTOR2 includes FCS
    h[60] = h[61] = 0;
    h[62] = h[63] = 0x80;
    if (mac_word(h + 4)) d->mac_dma[6 + queue] = mac_word(h + 4);
    else d->mac_dma[0] &= ~bit;
    d->mac_irq[3] |= queue ? (0x20u << queue) : 0x400;
    return (int)n;
}

// Reserve an entire RX frame before modifying guest memory. A short queue
// or a malformed descriptor must leave every buffer available for retry.
static emu_result_t rx_payloads(bl2028n *d, uint32_t header, const uint8_t *packet, unsigned size) {
    struct segment {
        uint8_t *desc, *data;
        uint32_t base, length;
    } segments[16];
    struct range { uint32_t start, end; } ranges[33] = {{header, header + 68}};
    unsigned count = 0, nranges = 1, remaining = size;
    uint32_t ptr = d->mac_dma[15];
    while (remaining) {
        if (count == 16) return EMU_UNSUPPORTED;
        uint8_t *p = payload_desc(d, ptr, 0xc0dedbad);
        if (!p) return EMU_FAULT;
        // The SDK reposts a linked group with RX_PAYLOAD_NEW_TAIL.
        // Only the last buffer has DONE cleared by rxl_pd_append.
        if ((p[16] & 2) && ((p[16] & 1) || !(d->mac_dma[0] & 0x02000000))) return EMU_BUSY;
        uint32_t base = mac_word(p + 8), available = mac_word(p + 12) - base + 1;
        uint32_t length = remaining < available ? remaining : available;
        uint8_t *data = payload_data(d, p, length, true);
        if (!data || !length) return EMU_FAULT;
        ranges[nranges++] = (struct range){ptr, ptr + 20};
        ranges[nranges++] = (struct range){base, base + length};
        for (unsigned i = nranges - 2; i < nranges; ++i)
            for (unsigned j = 0; j < i; ++j)
                if (ranges[i].start < ranges[j].end && ranges[j].start < ranges[i].end) return EMU_FAULT;
        segments[count++] = (struct segment){p, data, base, length};
        remaining -= length;
        ptr = mac_word(p + 4);
    }
    for (unsigned i = 0; i < count; ++i) {
        struct segment *s = &segments[i];
        memcpy(s->data, packet, s->length);
        packet += s->length;
        mac_put(s->desc + 12, s->base + s->length - 1);
        mac_put(s->desc + 16, 2u | (i + 1 == count)); // done, last
    }
    d->mac_dma[15] = ptr;
    if (!ptr) d->mac_dma[0] &= ~0x08000000u;
    return EMU_OK;
}

emu_result_t emu_bl2028n_wifi_rx(emu_machine_t *m, const uint8_t *packet, unsigned size) {
    if (!m || m->owned_device_free != destroy || !packet || size < 10 || size > 2352) return EMU_INVALID;
    bl2028n *d = m->owned_device;
    if (!(d->mac_dma[0] & 0x04000000)) return EMU_BUSY;
    uint32_t addr = d->mac_dma[14];
    uint8_t *h = mac_descriptor(d, addr, 0xbaadf00d);
    if (!h) return EMU_FAULT;
    if (h[65] & 0x40) return EMU_BUSY;
    uint32_t payload = d->mac_dma[15];
    if (!mac_word(h + 16)) {
        if (!(d->mac_dma[0] & 0x08000000)) return EMU_BUSY;
        emu_result_t result = rx_payloads(d, addr, packet, size);
        if (result != EMU_OK) return result;
        mac_put(h + 8, payload);
    } else {
        if (mac_word(h + 8)) return EMU_UNSUPPORTED;
        uint8_t *data = mac_buffer(d, h, addr, size);
        if (!data) return EMU_FAULT;
        memcpy(data, packet, size);
    }
    memset(h + 28, 0, 40);
    mac_put(h + 28, size);
    uint64_t tsf = d->mac_ticks / 40 + d->tsf_offset;
    mac_put(h + 32, tsf);
    mac_put(h + 36, tsf >> 32);
    // One synthetic legacy 1 Mbit/s path. Signal fields are fixed test
    // inputs, independent of host Wi-Fi, channel conditions or peer distance.
    d->modem_stat[0x28 / 4] = size + 4;
    d->modem_stat[0x34 / 4] = (uint8_t)-36;
    d->modem_stat[0x60 / 4] = 0x3b;
    d->modem_stat[0x64 / 4] = 0x6b;
    mac_put(h + 40, d->modem_stat[0x28 / 4]);
    mac_put(h + 48, d->modem_stat[0x34 / 4]);
    uint32_t status = 0x6000;
    if (size >= 24) {
        uint32_t lo = mac_word(packet + 10);
        unsigned hi = packet[14] | (packet[15] << 8);
        if (packet[4] & 1) status |= 0x400;
        int slot = station_find(d, lo, hi);
        if (slot >= 0 && slot < 512) status |= 0x02000000u | ((uint32_t)slot << 15);
    }
    mac_put(h + 64, status);
    if (mac_word(h + 4)) d->mac_dma[14] = mac_word(h + 4);
    else d->mac_dma[0] &= ~0x04000000u;
    d->mac_irq[3] |= 0x30000;
    return EMU_OK;
}

emu_result_t emu_bl2028n_set_iq_source(emu_machine_t *m, const int16_t *interleaved, uint32_t pairs) {
    if (!m || m->owned_device_free != destroy || pairs > IQ_MAX_PAIRS || (pairs && !interleaved))
        return EMU_INVALID;
    for (uint32_t i = 0; i < 2u * pairs; ++i)
        if (interleaved[i] < -2048 || interleaved[i] > 2047) return EMU_INVALID;
    bl2028n *d = m->owned_device;
    if (pairs) memcpy(d->iq_source, interleaved, 2u * pairs * sizeof(int16_t));
    d->iq_pairs = pairs;
    d->iq_origin = d->mac_ticks;
    d->iq_frozen_smpsrc5 = 0;
    return EMU_OK;
}
