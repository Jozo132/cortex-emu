/* SPDX-License-Identifier: MIT */
#include "n76e003_spi.h"

enum {
    ENABLE = 0x40,
    MASTER = 0x10,
    MSB_REVERSED = 0x20,
    CPOL = 8,
    CPHA = 4,
    SELECT_OUTPUT = 0x80,
    COMPLETE = 0x80,
    COLLISION = 0x40,
    OVERRUN = 0x20,
    MODE_FAULT = 0x10,
    NO_MODE_FAULT = 8,
    CONTROL = 0xf3,
    STATUS = 0xf4,
    DATA = 0xf5,
    INTERVAL = 0x1f3,
};

static unsigned half_bit(const n76e003_spi_t *s) { return 1u << (s->control & 3); }
static unsigned bit_index(const n76e003_spi_t *s, unsigned index) { return s->control & MSB_REVERSED ? index : 7 - index; }
static void begin(n76e003_spi_t *s, uint8_t data) {
    s->tx = data;
    s->rx_shift = s->edges = s->finish_clocks = 0;
    s->active = 1;
    s->phase_clocks = (uint8_t)half_bit(s);
}
static void complete(n76e003_spi_t *s) {
    if (s->receive_full)
        s->status |= OVERRUN;
    else {
        s->rx = s->rx_shift;
        s->receive_full = 1;
    }
    s->status |= COMPLETE;
    s->active = 0;
}
static void sample_bit(n76e003_spi_t *s, unsigned data) {
    unsigned trailing = s->edges & 1u;
    if (trailing == ((s->control & CPHA) != 0)) s->rx_shift |= (uint8_t)(data << bit_index(s, s->edges / 2));
    ++s->edges;
}

void n76e003_spi_advance(n76e003_spi_t *s, uint64_t clocks, uint8_t p0, uint8_t p1) {
    unsigned clock = p1 & 1u, selected = !(p1 & 0x20u);
    if (s->control & ENABLE) {
        if (s->control & MASTER) {
            if (selected && !(s->status & NO_MODE_FAULT)) {
                s->status |= MODE_FAULT;
                s->control &= (uint8_t)~MASTER;
                s->active = 0;
            } else {
                while (clocks && s->active) {
                    if (s->finish_clocks) {
                        if (clocks < s->finish_clocks) {
                            s->finish_clocks -= (uint8_t)clocks;
                            break;
                        }
                        clocks -= s->finish_clocks;
                        s->finish_clocks = 0;
                        complete(s);
                        if (s->filled) {
                            begin(s, s->tx_buffer);
                            s->filled = 0;
                        }
                        continue;
                    }
                    if (clocks < s->phase_clocks) {
                        s->phase_clocks -= (uint8_t)clocks;
                        break;
                    }
                    clocks -= s->phase_clocks;
                    sample_bit(s, (p0 >> 1) & 1u);
                    s->phase_clocks = (uint8_t)half_bit(s);
                    if (s->edges == 16) {
                        unsigned phase = (s->control & CPHA) != 0;
                        unsigned half = half_bit(s);
                        // CPHA needs a trailing half-period even at zero inter-byte interval.
                        unsigned gap = s->interval ? s->interval : phase;
                        s->finish_clocks = (uint8_t)(2 + half * (1 + gap + phase));
                    }
                }
            }
        } else if (selected) {
            if (!s->prev_select || !s->active) {
                begin(s, s->filled ? s->tx_buffer : 0xff);
                s->filled = 0;
            }
            if (s->prev_select && clock != s->prev_clock) {
                sample_bit(s, p0 & 1u);
                if (s->edges == 16) complete(s);
            }
        } else {
            s->active = 0;
        }
    }
    s->prev_clock = (uint8_t)clock;
    s->prev_select = (uint8_t)selected;
}

uint8_t n76e003_spi_output(const n76e003_spi_t *s, unsigned port, uint8_t gpio) {
    if (!(s->control & ENABLE)) return gpio;
    unsigned index = s->edges ? (s->edges - !!(s->control & CPHA)) / 2 : 0;
    unsigned data = index < 8 ? (s->tx >> bit_index(s, index)) & 1u : 0;
    if (s->control & MASTER) {
        if (port == 0) return (uint8_t)((gpio & ~1u) | data);
        if (port == 1) {
            gpio = (gpio & ~1u) | (((s->control >> 3) ^ s->edges) & 1u);
            if ((s->control & SELECT_OUTPUT) && (s->status & NO_MODE_FAULT)) gpio = (uint8_t)((gpio & ~0x20u) | (s->active ? 0 : 0x20));
        }
    } else if (port == 0 && s->prev_select) {
        return (uint8_t)((gpio & ~2u) | (data << 1));
    }
    return gpio;
}

emu_result_t n76e003_spi_access(n76e003_spi_t *s, unsigned address, emu_access_t access, uint64_t *value) {
    if (access != EMU_WRITE) {
        switch (address) {
            case CONTROL: *value = s->control; break;
            case STATUS: *value = s->status | (s->filled ? 4u : 0); break;
            case DATA:
                *value = s->rx;
                s->receive_full = 0;
                break;
            case INTERVAL: *value = s->interval; break;
            default: return EMU_UNSUPPORTED;
        }
        return EMU_OK;
    }
    uint8_t data = (uint8_t)*value;
    switch (address) {
        case CONTROL:
            if (!(data & ENABLE)) {
                s->active = s->filled = s->receive_full = s->edges = 0;
            } else if (data != s->control && s->active) {
                return EMU_UNSUPPORTED;
            }
            s->control = data;
            break;
        case STATUS: s->status = data & 0xf8; break;
        case INTERVAL: s->interval = data & 3; break;
        case DATA:
            if (!(s->control & ENABLE)) break;
            if ((s->status & COMPLETE) || s->filled) {
                s->status |= COLLISION;
            } else if ((s->control & MASTER) && !s->active) {
                begin(s, data);
            } else {
                s->tx_buffer = data;
                s->filled = 1;
            }
            break;
        default: return EMU_UNSUPPORTED;
    }
    return EMU_OK;
}
