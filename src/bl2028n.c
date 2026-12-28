/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include <stdlib.h>
#include <string.h>

enum { GPIO_BASE = 0x802800, UART1_BASE = 0x802100, UART2_BASE = 0x802200, CHIP_ID = 0x800000 };
enum { FLASH_BASE = 0x803000, FLASH_SIZE = 0x400000, CODE_SIZE = 0x210000 };
enum { GPIO_COUNT = 29, TX_READY = 1u << 20 };
enum { TIMERS = 0x802a00, TIMER_BANK_SIZE = 0x40 };
enum { ICU = 0x802000 };
static const uint32_t pads = 0x15f3cfc3u;

typedef struct {
    uint32_t period[3], counter[3], control, selected, latch;
    uint64_t phase;
} timer_bank;

typedef struct {
    uint8_t *physical;
    uint32_t flash_cmd, flash_id, flash_config, flash_status, status_byte, cursor, remaining;
    uint32_t hz;
    timer_bank timers[2];
    uint32_t pins[GPIO_COUNT];
    uint32_t clocks[7], interrupt_enable[5], uart[2][8], gpio_mux[3], gpio_irq;
    uint32_t system[87];
    uint32_t inputs, wake_snapshot, radio_control;
    uint8_t last_tx[2];
    uint32_t tx_count[2];
} bl2028n;

static void reset(void *context) {
    bl2028n *d = context;
    uint32_t hz = d->hz;
    uint8_t *physical = d->physical;
    memset(d, 0, sizeof(*d));
    d->physical = physical;
    d->flash_config = 0x0400000f;
    d->flash_status = 0x38;
    d->hz = hz;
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
    d->system[77] = 0x30;
    d->clocks[0] = 0x41;
    d->clocks[2] = 0xfffebe;
    d->clocks[3] = 0x1ffff;
    d->clocks[4] = 2;
    d->interrupt_enable[0] = d->interrupt_enable[1] = 1;
    d->gpio_mux[1] = 0x5500;
    d->uart[0][0] = 0xe01b;
    d->uart[0][1] = 0x5540;
}

static void advance(void *context, uint64_t elapsed) {
    bl2028n *d = context;
    for (unsigned bank = 0; bank < 2; ++bank) {
        timer_bank *t = &d->timers[bank];
        if (!(t->control & 7)) continue;
        uint32_t source = bank ? 32000 : 26000000;
        uint64_t divider = (uint64_t)d->hz * (((t->control >> 3) & 7) + 1);
        uint64_t clocks = (elapsed % divider) * source + t->phase;
        uint64_t ticks = (elapsed / divider) * source + clocks / divider;
        t->phase = clocks % divider;
        for (unsigned i = 0; i < 3; ++i) {
            if (!(t->control & (1u << i)) || !t->period[i]) continue;
            uint64_t count = t->counter[i] + ticks;
            if (count >= t->period[i]) t->control |= 1u << (7 + i);
            t->counter[i] = count % t->period[i];
        }
    }
}

static emu_result_t timer_access(timer_bank *t, unsigned index, emu_access_t op, uint64_t *value) {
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
            *value = t->selected << 2;
        else {
            unsigned channel = (*value >> 2) & 3;
            if (channel == 3) return EMU_FAULT;
            t->selected = channel;
            if (*value & 1) t->latch = t->counter[channel];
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
    if (offset != 0) return EMU_FAULT;
    uint32_t cmd = (uint32_t)*value;
    if (cmd & (1u << 29)) {
        uint32_t addr = cmd & 0xffffff;
        switch ((cmd >> 24) & 31) {
            case 3: d->status_byte = d->flash_status & 255; break;
            case 6: d->status_byte = d->flash_status >> 8; break;
            case 5:
                if (!d->physical || addr > FLASH_SIZE - 32) return EMU_FAULT;
                d->cursor = addr;
                break;
            case 4: d->flash_status = (d->flash_status & 0xff00) | ((d->flash_config >> 10) & 0xfc); break;
            case 7: d->flash_status = (d->flash_config >> 10) & 0xfffc; break;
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

static emu_result_t access(void *context, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    bl2028n *d = context;
    if (core || width != 4 || (address & 3) || op == EMU_FETCH) return EMU_FAULT;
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
    if (address == 0x01050000) {
        // RC_CNTL_STAT. Only the enabled idle state has bench evidence.
        if (op == EMU_WRITE) d->radio_control = (uint32_t)*value & 0xc0000109u;
        else {
            *value = d->radio_control;
            if ((d->radio_control & 0x40000009u) == 9) *value |= 4u << 16;
        }
        return EMU_OK;
    }
    if (address == 0x808004) {
        // Observed startup status on the downloader fixture.
        return config_register(&d->wake_snapshot, op, value);
    }
    if (address >= CHIP_ID + 8 && address < CHIP_ID + sizeof d->system) {
        unsigned index = (address - CHIP_ID) / 4;
        if (index == 29) {
            if (op == EMU_READ) *value = d->system[29];
            else {
                if ((*value & 3) == 3) return EMU_FAULT;
                d->system[29] = *value & 0x00ff1f02u;
                // No physical fuse contents supplied. Complete reads without DATA_VALID.
                if (*value & 1) d->system[30] = 0;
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
        if (index == 70 && op == EMU_WRITE) return EMU_FAULT;
        if (index <= 4 || (index >= 7 && index <= 16) || (index >= 22 && index <= 28) ||
            (index >= 31 && index <= 37) ||
            (index >= 64 && index <= 67) || (index >= 70 && index <= 82) || (index >= 84 && index <= 86))
            return config_register(&d->system[index], op, value);
    }
    if (address >= ICU && address < ICU + 0x1c) return config_register(&d->clocks[(address - ICU) / 4], op, value);
    if (address >= ICU + 0x40 && address <= ICU + 0x50) {
        if (address == ICU + 0x48 || address == ICU + 0x4c) {
            // No pending interrupt sources are connected yet.
            if (op == EMU_READ) *value = 0;
            return EMU_OK;
        }
        return config_register(&d->interrupt_enable[(address - ICU - 0x40) / 4], op, value);
    }
    if (address == GPIO_BASE + 0x80) return config_register(&d->gpio_mux[0], op, value);
    if (address == GPIO_BASE + 0x84) return config_register(&d->gpio_irq, op, value);
    if (address == GPIO_BASE + 0xb8 || address == GPIO_BASE + 0xbc) {
        return config_register(&d->gpio_mux[1 + (address - GPIO_BASE - 0xb8) / 4], op, value);
    }
    if (address >= TIMERS && address < TIMERS + 2 * TIMER_BANK_SIZE) {
        unsigned off = (unsigned)(address - TIMERS);
        return timer_access(&d->timers[off / TIMER_BANK_SIZE], (off % TIMER_BANK_SIZE) / 4, op, value);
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
    if (address == UART1_BASE + 0x14 || address == UART2_BASE + 0x14) {
        uint32_t *pending = &d->uart[address == UART2_BASE + 0x14][5];
        if (op == EMU_READ) *value = *pending;
        else *pending &= ~(uint32_t)*value;
        return EMU_OK;
    }
    if (address == UART1_BASE + 8 || address == UART2_BASE + 8) {
        if (op != EMU_READ) return EMU_FAULT;
        // Functional sink only. There is no modeled FIFO backpressure or baud clock yet.
        *value = TX_READY | 0xa0000;
        return EMU_OK;
    }
    if (address == UART1_BASE + 12 || address == UART2_BASE + 12) {
        if (op != EMU_WRITE) return EMU_FAULT;
        unsigned uart = address == UART2_BASE + 12;
        d->last_tx[uart] = (uint8_t)*value;
        ++d->tx_count[uart];
        return EMU_OK;
    }
    if ((address >= UART1_BASE && address < UART1_BASE + 0x20) ||
        (address >= UART2_BASE && address < UART2_BASE + 0x20)) {
        return config_register(&d->uart[address >= UART2_BASE][(address & 0x1f) / 4], op, value);
    }
    return EMU_FAULT;
}

static const emu_device_ops_t ops = {.access = access, .reset = reset, .advance = advance};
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
    d->remaining = 0;
    region_t *code = &m->region[0];
    for (size_t i = 0; i < CODE_SIZE / 32; ++i)
        memcpy(code->ram + 32 * i, d->physical + 34 * i, 32);
    code->writable = 0;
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
    d->hz = hz;
    reset(d);
    if (emu_machine_map_ram(m, 0, CODE_SIZE, 1) != EMU_OK || emu_machine_map_ram(m, 0x3f0000, 0x10000, 1) != EMU_OK ||
        emu_machine_map_ram(m, 0x400000, 0x30000, 1) != EMU_OK ||
        emu_machine_map_device(m, FLASH_BASE, 0x28, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, CHIP_ID, sizeof d->system, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x01050000, 4, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, 0x808004, 4, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, ICU, 0x54, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, UART1_BASE, 0x120, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, TIMERS, 2 * TIMER_BANK_SIZE, &ops, d) != EMU_OK ||
        emu_machine_map_device(m, GPIO_BASE, 0xc0, &ops, d) != EMU_OK || emu_machine_add_armv5(m, hz, entry) < 0) {
        emu_machine_destroy(m);
        return NULL;
    }
    return m;
}

// Costs are marginal cycles in the measured ARM loop. The sequential profiles
// distribute the observed average across the window, without modeling a cache.
static uint32_t bl2028n_load_cycles(emu_armv5_read_state *s, unsigned scenario, uint32_t address, bool sequential) {
    if (address >= 0x400000 && address < 0x405900) return 1;
    if (address == 0x802800) return 6;
    if (address >= 0x3fe000 && address < 0x400000) return 2;
    if (address >= 0x10000 && address < 0x14000) {
        unsigned index = s->flash_loads++;
        if (scenario == EMU_BL2028N_FIRST_PASS) {
            if (sequential) return 17;
            if (address == 0x10000 && !index) return 268;
        }
        return 2 + (sequential && index % 8 == 7);
    }
    return 3;
}

static bool paired_gpio_read(uint32_t a, uint32_t b) {
    return a == 0x802800 && (b == 0x401900 || b == 0x10000 || b == 0x3fe000);
}

static uint32_t bl2028n_read_cost(emu_armv5_read_state *s, unsigned scenario, uint32_t pc, uint32_t address, bool sequential) {
    if (pc < 0x3fe000 || pc >= 0x3ff000) return 3;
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

emu_result_t emu_bl2028n_inputs(emu_machine_t *m, uint32_t levels) {
    if (!m || m->owned_device_free != destroy || (levels & ~pads)) return EMU_INVALID;
    ((bl2028n *)m->owned_device)->inputs = levels;
    return EMU_OK;
}

uint32_t emu_bl2028n_tx(const emu_machine_t *m, unsigned uart) {
    if (!m || m->owned_device_free != destroy || uart > 1) return 0;
    const bl2028n *d = m->owned_device;
    return (d->tx_count[uart] << 8) | d->last_tx[uart];
}
