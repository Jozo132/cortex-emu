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
}

static uint8_t port_mask(unsigned port) { return port >= 2 ? 1 : 0xff; }

static uint8_t driven(const n76e003_io_t *g, unsigned port) {
    uint8_t m1 = g->mode1[port], m2 = g->mode2[port];
    uint8_t push_pull = (uint8_t)(~m1 & m2);
    uint8_t quasi_or_open = (uint8_t)~(m1 ^ m2);
    return (uint8_t)((push_pull | (quasi_or_open & ~g->latch[port])) & port_mask(port));
}

static uint8_t levels(const n76e003_io_t *g, unsigned port) {
    uint8_t outputs = driven(g, port);
    uint8_t inputs = (uint8_t)((g->external[port] & g->external_mask[port]) | ~g->external_mask[port]);
    return (uint8_t)(((g->latch[port] & outputs) | (inputs & ~outputs)) & port_mask(port));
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
    // Internal-clock modes 0, 1 and 2. External gating, counter input, split mode and CLO need separate models.
    if ((index == TMOD && ((data & 0xccu) || (data & 3u) == 3 || (data & 0x30u) == 0x30u)) || (index == TCON && (data & 0x0fu)) ||
        (index == CKCON && (data & ~0x18u)))
        return EMU_UNSUPPORTED;
    if (g->deferred) {
        g->pending_index = (uint8_t)(index + 1);
        g->pending_value = data;
        g->pending_mask = mask;
    } else
        write_timer(g, index, (g->timer[index] & ~mask) | data);
    return EMU_OK;
}

static void advance_timer(n76e003_io_t *g, unsigned timer, uint64_t elapsed) {
    uint8_t delay = g->irq_delay[timer];
    g->irq_delay[timer] = elapsed < delay ? (uint8_t)(delay - elapsed) : 0;
    unsigned run = 0x10u << (timer * 2);
    if (!(g->timer[TCON] & run)) return;
    unsigned mode = (g->timer[TMOD] >> (timer * 4)) & 3u;
    unsigned divider = g->timer[CKCON] & (0x08u << timer) ? 1 : 12;
    uint64_t increments = elapsed / divider;
    unsigned phase = g->prescale[timer];
    unsigned fraction = (unsigned)(elapsed % divider) + phase;
    increments += fraction / divider;
    g->prescale[timer] = (uint8_t)(fraction % divider);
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
    g->pending_index = g->deferred = 0;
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
