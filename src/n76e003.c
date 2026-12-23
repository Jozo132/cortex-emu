/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include <stdlib.h>
#include <string.h>

enum {
    APROM_MAX = 18 * 1024,
    XRAM_SIZE = 768,
    TCON = 0,
    TMOD = 1,
    TL0 = 2,
    TH0 = 4,
    CKCON = 6,
    TIMER_IRQ_DELAY = 6,
};

typedef struct {
    uint8_t latch[4], mode1[4], mode2[4], external[4], external_mask[4];
    uint8_t timer[7], prescale[2], deferred, pending_index, pending_value, pending_mask;
    uint8_t irq_delay[2];
    uint8_t t0_sample;
    uint8_t t2con, t2mod, t2prescale, t2start, capcon[3], capmux, cap_pin, cap_stable[2], cap_delay[2];
    uint16_t timer2, capture[2];
    struct {
        uint8_t run, mode, invert, route, prescale;
        uint16_t period, duty, active_period, active_duty;
        unsigned phase;
    } pwm;
} n76e003_io_t;

typedef struct {
    uint8_t aprom[APROM_MAX];
    n76e003_io_t io;
} n76e003_device_t;

static void reset_io(void *ptr) {
    n76e003_io_t *g = ptr;
    memset(g->latch, 0xff, sizeof(g->latch));
    g->mode1[0] = g->mode1[1] = 0xff;
    g->mode1[2] = g->mode1[3] = 1;
    memset(g->mode2, 0, sizeof(g->mode2));
    memset(g->timer, 0, sizeof(g->timer));
    memset(g->prescale, 0, sizeof(g->prescale));
    memset(g->irq_delay, 0, sizeof(g->irq_delay));
    g->deferred = g->pending_index = g->pending_value = 0;
    g->pending_mask = 0;
    g->t0_sample = 0x20;
    g->t2con = g->t2mod = g->t2prescale = g->t2start = g->capmux = 0;
    g->timer2 = 0;
    g->cap_pin = 1;
    for (unsigned i = 0; i < 2; ++i) {
        g->capture[i] = 0;
        g->cap_stable[i] = 1;
        g->cap_delay[i] = 0;
    }
    memset(g->capcon, 0, sizeof(g->capcon));
    memset(&g->pwm, 0, sizeof(g->pwm));
}

static uint8_t port_mask(unsigned port) { return port >= 2 ? 1 : 0xff; }

static unsigned pwm_period_ticks(const n76e003_io_t *g) {
    return (g->pwm.mode & 0x10) && g->pwm.active_period ? 2u * g->pwm.active_period : g->pwm.active_period + 1u;
}

static uint8_t output_latch(const n76e003_io_t *g, unsigned port) {
    uint8_t latch = g->latch[port];
    if (port == 0 && g->pwm.route) {
        unsigned period = pwm_period_ticks(g);
        unsigned duty = g->pwm.active_duty < period ? g->pwm.active_duty : period;
        int high = g->pwm.phase < duty || ((g->pwm.mode & 0x10) && g->pwm.phase >= period - duty);
        latch = (latch & ~0x20u) | (((high && g->pwm.run) != (g->pwm.invert != 0)) ? 0x20u : 0);
    }
    return latch;
}

static uint8_t driven(const n76e003_io_t *g, unsigned port) {
    uint8_t m1 = g->mode1[port], m2 = g->mode2[port];
    uint8_t push_pull = (uint8_t)(~m1 & m2);
    uint8_t quasi_or_open = (uint8_t)~(m1 ^ m2);
    return (uint8_t)((push_pull | (quasi_or_open & ~output_latch(g, port))) & port_mask(port));
}

static uint8_t levels(const n76e003_io_t *g, unsigned port) {
    uint8_t outputs = driven(g, port);
    uint8_t inputs = (uint8_t)((g->external[port] & g->external_mask[port]) | ~g->external_mask[port]);
    return (uint8_t)(((output_latch(g, port) & outputs) | (inputs & ~outputs)) & port_mask(port));
}

static void write_timer(n76e003_io_t *io, unsigned index, uint8_t value) {
    if (index == TCON) {
        uint8_t old = io->timer[TCON];
        for (unsigned timer = 0; timer < 2; ++timer) {
            unsigned run = 0x10u << (timer * 2);
            unsigned flag = run << 1;
            if ((value & run) && !(old & run)) io->prescale[timer] = 0;
            if (!(value & flag))
                io->irq_delay[timer] = 0;
            else if (!(old & flag))
                io->irq_delay[timer] = TIMER_IRQ_DELAY;
        }
    }
    if (index == CKCON) {
        uint8_t changed = io->timer[CKCON] ^ value;
        if (changed & 0x08) io->prescale[0] = 0;
        if (changed & 0x10) io->prescale[1] = 0;
    }
    io->timer[index] = value;
}

static emu_result_t timer_access(n76e003_io_t *g, unsigned index, emu_access_t access, uint64_t *value, uint8_t mask) {
    if (access != EMU_WRITE) {
        *value = g->timer[index];
        return EMU_OK;
    }
    const uint8_t data = (uint8_t)*value & mask;
    // Modes 0–2 with internal clocks, and external T0 with optional INT0 gate.
    if ((index == TMOD && ((data & 0xc0u) || ((data & 0x0cu) == 0x08u) || (data & 3u) == 3 || (data & 0x30u) == 0x30u)) ||
        (index == TCON && (data & 0x0fu)) || (index == CKCON && (data & ~0x18u)))
        return EMU_UNSUPPORTED;
    if (g->deferred) {
        g->pending_index = (uint8_t)(index + 1);
        g->pending_value = data;
        g->pending_mask = mask;
    } else
        write_timer(g, index, (g->timer[index] & ~mask) | data);
    return EMU_OK;
}

static void count_timer(n76e003_io_t *g, unsigned timer, uint64_t increments, uint64_t elapsed, unsigned divider, unsigned phase) {
    unsigned run = 0x10u << (timer * 2);
    unsigned mode = (g->timer[TMOD] >> (timer * 4)) & 3u;
    uint8_t *low = &g->timer[TL0 + timer], *high = &g->timer[TH0 + timer];
    unsigned initial = mode == 0 ? ((unsigned)*high << 5) | (*low & 31u) : mode == 1 ? ((unsigned)*high << 8) | *low : *low;
    unsigned modulus = mode == 0 ? 8192u : mode == 1 ? 65536u : 256u;
    unsigned value = (initial + (unsigned)(increments % modulus)) % modulus;
    if (increments >= modulus - initial) {
        if (!(g->timer[TCON] & (run << 1))) {
            uint64_t first_wrap = (modulus - initial) * divider - phase;
            uint64_t since_wrap = elapsed - first_wrap;
            if (since_wrap < TIMER_IRQ_DELAY) g->irq_delay[timer] = (uint8_t)(TIMER_IRQ_DELAY - since_wrap);
        }
        g->timer[TCON] |= (uint8_t)(run << 1);
        if (mode == 2) value = *high + (unsigned)((increments - (modulus - initial)) % (modulus - *high));
    }
    if (mode == 0) {
        // The entire TL register increments on this part. Only its low five
        // bits carry into TH or participate in the 13-bit overflow condition.
        *low = (uint8_t)(*low + increments);
        *high = (uint8_t)(value >> 5);
    } else {
        *low = (uint8_t)value;
        if (mode == 1) *high = (uint8_t)(value >> 8);
    }
}

static void advance_timer(n76e003_io_t *g, unsigned timer, uint64_t elapsed) {
    uint8_t delay = g->irq_delay[timer];
    g->irq_delay[timer] = elapsed < delay ? (uint8_t)(delay - elapsed) : 0;
    unsigned run = 0x10u << (timer * 2);
    if (!(g->timer[TCON] & run) || (!timer && (g->timer[TMOD] & 4u))) return;
    unsigned divider = g->timer[CKCON] & (0x08u << timer) ? 1 : 12;
    unsigned phase = g->prescale[timer];
    unsigned fraction = (unsigned)(elapsed % divider) + phase;
    g->prescale[timer] = (uint8_t)(fraction % divider);
    count_timer(g, timer, elapsed / divider + fraction / divider, elapsed, divider, phase);
}

static void sample_t0(n76e003_io_t *g) {
    uint8_t level = levels(g, 0) & 0x20;
    int falling = g->t0_sample && !level;
    g->t0_sample = level;
    if (falling && (g->timer[TMOD] & 4) && (g->timer[TCON] & 0x10) && (!(g->timer[TMOD] & 8) || (levels(g, 3) & 1)))
        count_timer(g, 0, 1, 1, 1, 0);
}

static void capture_ic6(n76e003_io_t *g, unsigned channel, uint8_t level, uint16_t timer) {
    g->cap_stable[channel] = level;
    unsigned polarity = (g->capcon[1] >> (channel * 2)) & 3u;
    if (polarity == 2 || polarity == level) {
        g->capture[channel] = timer;
        g->capcon[0] |= 1u << channel;
    }
}

static void advance_ic6(n76e003_io_t *g, uint64_t elapsed) {
    static const unsigned dividers[] = {1, 4, 16, 32, 64, 128, 256, 512};
    unsigned divider = dividers[g->t2mod >> 4];
    uint8_t current = (levels(g, 0) >> 5) & 1;
    int running = (g->t2con & 4) != 0;
    // Software sets TR2 at the end of the instruction. Only the final
    // clock contributes to Timer 2 on the start instruction itself.
    uint64_t start = g->t2start && elapsed ? elapsed - 1 : 0;
    uint64_t clocks = elapsed - start;
    unsigned fraction = (unsigned)(clocks % divider) + g->t2prescale;
    uint64_t increments = running ? clocks / divider + fraction / divider : 0;
    uint16_t end = (uint16_t)(g->timer2 + increments);
    for (unsigned channel = 0; channel < 2; ++channel) {
        if (!(g->capcon[0] & (0x10u << channel))) {
            g->cap_delay[channel] = 0;
            g->cap_stable[channel] = current;
            continue;
        }
        unsigned delay = g->cap_delay[channel];
        if (delay && delay <= elapsed) {
            unsigned ticks = running && delay > start ? (unsigned)(delay - start + g->t2prescale) / divider : 0;
            capture_ic6(g, channel, g->cap_pin, (uint16_t)(g->timer2 + ticks));
        }
        g->cap_delay[channel] = delay > elapsed ? (uint8_t)(delay - elapsed) : 0;
        if (current == g->cap_pin) continue;
        if (g->capcon[2] & (0x10u << channel))
            g->cap_delay[channel] = current != g->cap_stable[channel] ? 4 : 0;
        else
            capture_ic6(g, channel, current, end);
    }
    g->cap_pin = current;
    if (increments >= 65536u - g->timer2) g->t2con |= 0x80;
    g->timer2 = end;
    if (running) g->t2prescale = (uint8_t)(fraction % divider);
    g->t2start = 0;
}

static void pwm_load(n76e003_io_t *g) {
    g->pwm.active_period = g->pwm.period;
    g->pwm.active_duty = g->pwm.duty;
}

static void advance_pwm(n76e003_io_t *g, uint64_t elapsed) {
    if (!g->pwm.run) return;
    unsigned divider = 1u << (g->pwm.mode & 7);
    unsigned fraction = (unsigned)(elapsed % divider) + g->pwm.prescale;
    uint64_t ticks = elapsed / divider + fraction / divider;
    g->pwm.prescale = (uint8_t)(fraction % divider);
    unsigned period = pwm_period_ticks(g);
    g->pwm.phase = (g->pwm.phase + (unsigned)(ticks % period)) % period;
}

static emu_result_t pwm_access(n76e003_io_t *g, unsigned sfr, emu_access_t access, uint64_t *value) {
    uint8_t data = (uint8_t)*value;
    if (sfr == 0xd9 || sfr == 0xd1 || sfr == 0xdc || sfr == 0xd4) {
        uint16_t *reg = sfr == 0xd9 || sfr == 0xd1 ? &g->pwm.period : &g->pwm.duty;
        unsigned shift = sfr == 0xd1 || sfr == 0xd4 ? 8 : 0;
        if (access == EMU_WRITE)
            *reg = (uint16_t)((*reg & ~(255u << shift)) | ((unsigned)data << shift));
        else
            *value = (uint8_t)(*reg >> shift);
    } else if (access != EMU_WRITE) {
        *value = sfr == 0xd8 ? g->pwm.run : sfr == 0xdf ? g->pwm.mode : sfr == 0xd6 ? g->pwm.invert : 0;
    } else {
        switch (sfr) {
            case 0xd8:
                if ((data & ~0xd0u) || ((data & 0x40) && g->pwm.run)) return EMU_UNSUPPORTED;
                if (data & 0x10) g->pwm.phase = g->pwm.prescale = 0;
                if (data & 0x40) pwm_load(g);
                g->pwm.run = data & 0x80;
                break;
            case 0xdf:
                if ((data & ~0x17u) || (g->pwm.run && g->pwm.mode != data)) return EMU_UNSUPPORTED;
                g->pwm.mode = data;
                break;
            case 0xd6:
                if (data & ~4u) return EMU_UNSUPPORTED;
                g->pwm.invert = data;
                break;
            case 0xde:
                if (data) return EMU_UNSUPPORTED;
                break;
        }
    }
    return EMU_OK;
}

static void prepare_sfr(void *ptr, const emu_bus_t *bus, uint32_t core) {
    n76e003_io_t *g = ptr;
    for (unsigned timer = 0; timer < 2; ++timer) {
        int ready = (g->timer[TCON] & (0x20u << (timer * 2))) && !g->irq_delay[timer];
        bus->interrupt(bus->context, core, 2 + timer * 2, ready);
    }
    g->deferred = 1;
}

static void advance_sfr(void *ptr, uint64_t elapsed) {
    n76e003_io_t *g = ptr;
    if (elapsed && g->pending_index && g->pending_index != CKCON + 1) {
        unsigned index = g->pending_index - 1;
        // Timer control and counter writes take effect one clock before the
        // instruction boundary. Starts and clock selection apply at the boundary.
        advance_timer(g, 0, elapsed - 1);
        advance_timer(g, 1, elapsed - 1);
        uint8_t value = (g->timer[index] & ~g->pending_mask) | g->pending_value;
        uint8_t start = index == TCON ? (value & ~g->timer[TCON]) & 0x50 : 0;
        write_timer(g, index, value & ~start);
        advance_timer(g, 0, 1);
        advance_timer(g, 1, 1);
        if (start) write_timer(g, TCON, g->timer[TCON] | start);
    } else {
        advance_timer(g, 0, elapsed);
        advance_timer(g, 1, elapsed);
        if (g->pending_index) write_timer(g, g->pending_index - 1, g->pending_value);
    }
    // The GPIO-level model samples once per instruction boundary. Stable
    // external transitions and GPIO-generated edges are counted on P0.5.
    if (elapsed) {
        advance_pwm(g, elapsed);
        sample_t0(g);
        advance_ic6(g, elapsed);
    }
    g->pending_index = g->deferred = 0;
}

static emu_result_t timer2_access(n76e003_io_t *g, unsigned sfr, emu_access_t access, uint64_t *value) {
    uint8_t data = (uint8_t)*value;
    if (sfr >= 0xe4 && sfr <= 0xe7) {
        unsigned channel = (sfr - 0xe4) / 2;
        unsigned shift = (sfr & 1) * 8;
        if (access == EMU_WRITE)
            g->capture[channel] = (uint16_t)((g->capture[channel] & ~(255u << shift)) | ((unsigned)data << shift));
        else
            *value = (uint8_t)(g->capture[channel] >> shift);
    } else if (sfr == 0xcc || sfr == 0xcd) {
        unsigned shift = (sfr & 1) * 8;
        if (access == EMU_WRITE)
            g->timer2 = (uint16_t)((g->timer2 & ~(255u << shift)) | ((unsigned)data << shift));
        else
            *value = (uint8_t)(g->timer2 >> shift);
    } else {
        uint8_t *reg = sfr == 0xc8 ? &g->t2con : sfr == 0xc9 ? &g->t2mod : sfr == 0xf1 ? &g->capmux : &g->capcon[sfr - 0x92];
        if (access != EMU_WRITE) {
            *value = *reg;
            return EMU_OK;
        }
        // Free-running Timer 2 and CAP0/CAP1 routed to IC6 only.
        if ((sfr == 0xc8 && (data & ~0x84u)) || (sfr == 0xc9 && (data & ~0x70u)) || (sfr == 0xf1 && data != 0x77) ||
            (sfr == 0x92 && ((data & ~0x33u) || ((data & 0x30) && g->capmux != 0x77))) ||
            (sfr == 0x93 && ((data & ~0x0fu) || (data & 3) == 3 || (data & 12) == 12)) || (sfr == 0x94 && (data & ~0x30u)))
            return EMU_UNSUPPORTED;
        if (sfr == 0xc8 && (data & 4) && !(*reg & 4)) {
            g->t2prescale = 0;
            g->t2start = g->deferred;
        } else if (sfr == 0xc9 && data != *reg) {
            g->t2prescale = 0;
        }
        *reg = data;
    }
    return EMU_OK;
}

static emu_result_t io_access(void *ptr, uint32_t core, emu_access_t access, uint64_t address, unsigned width, uint64_t *value) {
    (void)core;
    n76e003_io_t *g = ptr;
    unsigned offset = (unsigned)(address - EMU_N76E003_DATA_BASE);
    if (offset == EMU_MCS51_TCON_MASKED_WRITE_OFFSET) {
        if (width != 2 || access != EMU_WRITE) return EMU_UNSUPPORTED;
        return timer_access(g, TCON, access, value, (uint8_t)(*value >> 8));
    }
    if (width != 1 || access == EMU_FETCH) return EMU_UNSUPPORTED;
    if (offset == EMU_MCS51_TIMER_IRQ_ACK_OFFSET) {
        if (access != EMU_WRITE || (*value != 0x20 && *value != 0x80)) return EMU_UNSUPPORTED;
        // Acknowledge only the accepted source. A timer may wrap during entry.
        write_timer(g, TCON, g->timer[TCON] & ~(uint8_t)*value);
        return EMU_OK;
    }
    unsigned sfr = 0x80 | (offset & 0x7f);
    if (offset >= EMU_MCS51_SFR_OFFSET + 128 && offset < EMU_MCS51_PORT_LATCH_OFFSET) {
        if (sfr != 0xc6 || (access == EMU_WRITE && (*value & ~4u))) return EMU_UNSUPPORTED;
        if (access == EMU_WRITE)
            g->pwm.route = (uint8_t)*value;
        else
            *value = g->pwm.route;
        return EMU_OK;
    }
    if ((sfr & 15u) == 0 && sfr <= 0xb0) {
        unsigned port = (sfr - 0x80) >> 4;
        if (access == EMU_WRITE) {
            if (offset >= EMU_MCS51_PORT_LATCH_OFFSET) return EMU_UNSUPPORTED;
            g->latch[port] = (uint8_t)*value;
        } else {
            *value = offset >= EMU_MCS51_PORT_LATCH_OFFSET ? g->latch[port] : levels(g, port);
        }
        return EMU_OK;
    }
    if (sfr >= 0x88 && sfr <= 0x8e && offset < EMU_MCS51_SFR_OFFSET + 128) return timer_access(g, sfr - 0x88, access, value, 0xff);
    if (offset < EMU_MCS51_SFR_OFFSET + 128 && ((sfr >= 0x92 && sfr <= 0x94) || (sfr >= 0xe4 && sfr <= 0xe7) || sfr == 0xc8 ||
                                                sfr == 0xc9 || sfr == 0xcc || sfr == 0xcd || sfr == 0xf1))
        return timer2_access(g, sfr, access, value);
    if (sfr == 0xd1 || sfr == 0xd4 || sfr == 0xd6 || sfr == 0xd8 || sfr == 0xd9 || sfr == 0xdc || sfr == 0xde || sfr == 0xdf)
        return pwm_access(g, sfr, access, value);
    uint8_t *reg;
    switch (sfr) {
        case 0xb1: reg = &g->mode1[0]; break;
        case 0xb2: reg = &g->mode2[0]; break;
        case 0xb3: reg = &g->mode1[1]; break;
        case 0xb4: reg = &g->mode2[1]; break;
        case 0xac: reg = &g->mode1[3]; break;
        case 0xad: reg = &g->mode2[3]; break;
        default: return EMU_UNSUPPORTED;
    }
    if (access == EMU_WRITE)
        *reg = (uint8_t)*value;
    else
        *value = *reg;
    return EMU_OK;
}

static emu_result_t io_save(const void *ptr, void *data, size_t *size) {
    if (!size) return EMU_INVALID;
    if (data && *size < sizeof(n76e003_io_t)) return EMU_INVALID;
    *size = sizeof(n76e003_io_t);
    if (data) memcpy(data, ptr, *size);
    return EMU_OK;
}

static emu_result_t io_restore(void *ptr, const void *data, size_t size) {
    if (!data || size != sizeof(n76e003_io_t)) return EMU_INVALID;
    memcpy(ptr, data, size);
    return EMU_OK;
}

static void n76e003_destroy(void *ptr) { free(ptr); }

emu_machine_t *emu_n76e003_create(const void *image, size_t size, uint32_t clock_hz) {
    if ((!image && size) || size > APROM_MAX || !clock_hz) return NULL;
    emu_machine_t *m = emu_machine_create(clock_hz);
    if (!m) return NULL;
    n76e003_device_t *d = calloc(1, sizeof(*d));
    if (!d) {
        emu_machine_destroy(m);
        return NULL;
    }
    m->owned_device = d;
    m->owned_device_free = n76e003_destroy;
    memset(d->aprom, 0xff, sizeof(d->aprom));
    if (size) memcpy(d->aprom, image, size);
    reset_io(&d->io);
    static const emu_device_ops_t io_ops = {.access = io_access,
                                            .reset = reset_io,
                                            .advance = advance_sfr,
                                            .prepare_core = prepare_sfr,
                                            .save = io_save,
                                            .restore = io_restore};
    const emu_cpu_config_t cfg = {
        .architecture = EMU_ARCH_MCS51,
        .model = EMU_MCS51_MODEL_N76E003,
        .clock_hz = clock_hz,
        .code_size = APROM_MAX,
        .data_base = EMU_N76E003_DATA_BASE,
        .data_size = 256,
    };
    uint32_t core;
    if (emu_machine_map_memory(m, 0, d->aprom, sizeof(d->aprom), 0) != EMU_OK ||
        emu_machine_map_ram(m, EMU_N76E003_DATA_BASE, 256, 1) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET, 128, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 128, 128, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_PORT_LATCH_OFFSET, 128, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_TIMER_IRQ_ACK_OFFSET, 1, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_TCON_MASKED_WRITE_OFFSET, 2, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_ram(m, EMU_N76E003_DATA_BASE + EMU_MCS51_XDATA_OFFSET, XRAM_SIZE, 1) != EMU_OK ||
        emu_machine_add_cpu(m, emu_mcs51_backend(), &cfg, 0, &core) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    return m;
}

emu_result_t emu_n76e003_load_aprom(emu_machine_t *m, const void *image, size_t size) {
    if (!m || m->owned_device_free != n76e003_destroy || !image || !size || size > APROM_MAX) return EMU_INVALID;
    n76e003_device_t *d = m->owned_device;
    memcpy(d->aprom, image, size);
    memset(d->aprom + size, 0xff, APROM_MAX - size);
    return EMU_OK;
}

emu_result_t emu_n76e003_set_gpio_input(emu_machine_t *m, unsigned port, uint8_t mask, uint8_t bits) {
    if (!m || m->owned_device_free != n76e003_destroy || port > 3 || (mask & ~port_mask(port))) return EMU_INVALID;
    n76e003_io_t *g = &((n76e003_device_t *)m->owned_device)->io;
    g->external_mask[port] = mask;
    g->external[port] = bits & mask;
    return EMU_OK;
}

emu_result_t emu_n76e003_get_gpio(const emu_machine_t *m, unsigned port, uint8_t *pins, uint8_t *strong_output) {
    if (!m || m->owned_device_free != n76e003_destroy || port > 3 || !pins || !strong_output) return EMU_INVALID;
    const n76e003_io_t *g = &((const n76e003_device_t *)m->owned_device)->io;
    *pins = levels(g, port);
    *strong_output = driven(g, port);
    return EMU_OK;
}
