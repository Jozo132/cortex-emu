/* SPDX-License-Identifier: MIT */
#include "rp2350_device.h"
#include <string.h>
#include <stddef.h>

static void sio_reset(void *context) {
    rp2350_device_t *d = context;
    memset(d->rp2350_fifo_head, 0, sizeof(d->rp2350_fifo_head));
    memset(d->rp2350_fifo_count, 0, sizeof(d->rp2350_fifo_count));
    memset(d->rp2350_fifo_errors, 0, sizeof(d->rp2350_fifo_errors));
    d->rp2350_spinlocks = 0;
}
/* Machine snapshots are bound to the creating instance and build. */
static emu_result_t sio_save(const void *context, void *buffer, size_t *size) {
    if (!context || !size) return EMU_INVALID;
    if (!buffer) {
        *size = sizeof(rp2350_device_t);
        return EMU_OK;
    }
    if (*size != sizeof(rp2350_device_t)) return EMU_INVALID;
    memcpy(buffer, context, *size);
    return EMU_OK;
}
static emu_result_t sio_restore(void *context, const void *buffer, size_t size) {
    if (!context || !buffer || size != sizeof(rp2350_device_t)) return EMU_INVALID;
    memcpy(context, buffer, size);
    return EMU_OK;
}
const emu_device_ops_t rp2350_sio_ops = {.access = rp2350_sio_access, .reset = sio_reset, .save = sio_save, .restore = sio_restore};

emu_result_t rp2350_sio_access(void *context, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    rp2350_device_t *d = context;
    if (!d || !value || core > 1 || width != 4 || op == EMU_FETCH) return EMU_INVALID;
    d->irq_valid = 0;
    if (op == EMU_READ) {
        if (address == 0xd0000000u)
            *value = core;
        else if (address == 0xd0000010u)
            *value = d->rp2350_gpio_out;
        else if (address == 0xd0000030u)
            *value = d->rp2350_gpio_oe;
        else if (address == 0xd0000050u)
            *value = d->rp2350_fifo_errors[core] | (d->rp2350_fifo_count[core] ? 1u : 0u) | (d->rp2350_fifo_count[core ^ 1u] < 8 ? 2u : 0u);
        else if (address == 0xd0000058u) {
            if (!d->rp2350_fifo_count[core]) {
                d->rp2350_fifo_errors[core] |= 8u;
                *value = 0;
            } else {
                uint32_t head = d->rp2350_fifo_head[core];
                d->rp2350_fifo_head[core] = (head + 1u) & 7u;
                --d->rp2350_fifo_count[core];
                *value = d->rp2350_fifo[core][head];
            }
        } else if (address == 0xd000005cu)
            *value = d->rp2350_spinlocks;
        else if (address >= 0xd0000080u && address < 0xd0000100u && !(address & 3u)) {
            uint32_t idx = (address >= 0xd00000c0u) ? 1u : 0u;
            uint32_t off = (address - 0xd0000080u) & 0x3fu;
            uint32_t *acc = d->rp2350_interp_accum[core][idx];
            uint32_t *base = d->rp2350_interp_base[core][idx];
            uint32_t *ctrl = d->rp2350_interp_ctrl[core][idx];
            /* Compute lane0 & lane1 results */
            uint32_t lane[2], full;
            for (unsigned l = 0; l < 2u; ++l) {
                uint32_t c = ctrl[l];
                uint32_t in = (c & (1u << 16)) ? acc[l ^ 1u] : acc[l];
                uint32_t shift = c & 31u;
                uint32_t lsb = (c >> 5) & 31u;
                uint32_t msb = (c >> 10) & 31u;
                uint32_t raw = in >> shift;
                uint32_t width_bits = (msb >= lsb) ? (msb - lsb + 1u) : 1u;
                uint32_t mask = width_bits >= 32u ? 0xFFFFFFFFu : (((1u << width_bits) - 1u) << lsb);
                uint32_t masked = raw & mask;
                if ((c & (1u << 15)) && (masked & (1u << msb))) {
                    masked |= ~((1u << (msb + 1u)) - 1u);
                }
                lane[l] = (c & (1u << 18)) ? masked : (masked + base[l]);
            }
            full = (lane[0] - base[0]) + (lane[1] - base[1]) + base[2];
            switch (off) {
                case 0x00u: *value = acc[0]; break;
                case 0x04u: *value = acc[1]; break;
                case 0x08u: *value = base[0]; break;
                case 0x0cu: *value = base[1]; break;
                case 0x10u: *value = base[2]; break;
                case 0x14u: /* POP_LANE0 */
                case 0x18u: /* POP_LANE1 */
                case 0x1cu: /* POP_FULL */
                    *value = (off == 0x14u) ? lane[0] : (off == 0x18u ? lane[1] : full);
                    acc[0] = (ctrl[0] & (1u << 17)) ? lane[1] : lane[0];
                    acc[1] = (ctrl[1] & (1u << 17)) ? lane[0] : lane[1];
                    break;
                case 0x20u: *value = lane[0]; break;
                case 0x24u: *value = lane[1]; break;
                case 0x28u: *value = full; break;
                case 0x2cu: *value = ctrl[0]; break;
                case 0x30u: *value = ctrl[1]; break;
                case 0x34u: *value = lane[0] - base[0]; break;
                case 0x38u: *value = lane[1] - base[1]; break;
                default: *value = 0; break;
            }
        } else if (address >= 0xd0000100u && address < 0xd0000180u && !(address & 3u)) {
            uint32_t lock = 1u << ((address - 0xd0000100u) >> 2);
            *value = d->rp2350_spinlocks & lock ? 0 : lock;
            d->rp2350_spinlocks |= lock;
        } else if (address == 0xd0000180u || address == 0xd0000184u)
            *value = d->rp2350_doorbell[core ^ 1u];
        else if (address == 0xd0000188u || address == 0xd000018cu)
            *value = d->rp2350_doorbell[core];
        else if (address == 0xd00001a0u)
            *value = d->rp2350_riscv_softirq & 3u;
        else if (address == 0xd00001a4u)
            *value = d->rp2350_mtime_ctrl & 0xFu;
        else if (address == 0xd00001b0u)
            *value = (uint32_t)d->rp2350_mtime;
        else if (address == 0xd00001b4u)
            *value = (uint32_t)(d->rp2350_mtime >> 32);
        else if (address == 0xd00001b8u)
            *value = (uint32_t)d->rp2350_mtimecmp[core];
        else if (address == 0xd00001bcu)
            *value = (uint32_t)(d->rp2350_mtimecmp[core] >> 32);
        else
            return EMU_UNSUPPORTED;
        return EMU_OK;
    }
    if (op != EMU_WRITE) return EMU_INVALID;
    if (address == 0xd0000010u)
        d->rp2350_gpio_out = (uint32_t)*value & 0x3FFFFFFFu;
    else if (address == 0xd0000018u)
        d->rp2350_gpio_out |= (uint32_t)*value & 0x3FFFFFFFu;
    else if (address == 0xd0000020u)
        d->rp2350_gpio_out &= ~((uint32_t)*value & 0x3FFFFFFFu);
    else if (address == 0xd0000028u)
        d->rp2350_gpio_out ^= (uint32_t)*value & 0x3FFFFFFFu;
    else if (address == 0xd0000030u)
        d->rp2350_gpio_oe = (uint32_t)*value & 0x3FFFFFFFu;
    else if (address == 0xd0000038u)
        d->rp2350_gpio_oe |= (uint32_t)*value & 0x3FFFFFFFu;
    else if (address == 0xd0000040u)
        d->rp2350_gpio_oe &= ~((uint32_t)*value & 0x3FFFFFFFu);
    else if (address == 0xd0000048u)
        d->rp2350_gpio_oe ^= (uint32_t)*value & 0x3FFFFFFFu;
    else if (address == 0xd0000050u)
        d->rp2350_fifo_errors[core] &= ~((uint32_t)*value & 12u);
    else if (address == 0xd0000054u) {
        uint32_t peer = core ^ 1u, count = d->rp2350_fifo_count[peer];
        if (count == 8u)
            d->rp2350_fifo_errors[core] |= 4u;
        else {
            d->rp2350_fifo[peer][(d->rp2350_fifo_head[peer] + count) & 7u] = (uint32_t)*value;
            ++d->rp2350_fifo_count[peer];
        }
    } else if (address >= 0xd0000080u && address < 0xd0000100u && !(address & 3u)) {
        uint32_t idx = (address >= 0xd00000c0u) ? 1u : 0u;
        uint32_t off = (address - 0xd0000080u) & 0x3fu;
        uint32_t v = (uint32_t)*value;
        uint32_t *acc = d->rp2350_interp_accum[core][idx];
        uint32_t *base = d->rp2350_interp_base[core][idx];
        uint32_t *ctrl = d->rp2350_interp_ctrl[core][idx];
        switch (off) {
            case 0x00u: acc[0] = v; break;
            case 0x04u: acc[1] = v; break;
            case 0x08u: base[0] = v; break;
            case 0x0cu: base[1] = v; break;
            case 0x10u: base[2] = v; break;
            case 0x2cu: ctrl[0] = v; break;
            case 0x30u: ctrl[1] = v; break;
            case 0x34u: acc[0] += v; break;
            case 0x38u: acc[1] += v; break;
            case 0x3cu:
                base[0] = (uint32_t)(int32_t)(int16_t)(v & 0xFFFFu);
                base[1] = (uint32_t)(int32_t)(int16_t)(v >> 16);
                break;
            default: break;
        }
    } else if (address >= 0xd0000100u && address < 0xd0000180u && !(address & 3u))
        d->rp2350_spinlocks &= ~(1u << ((address - 0xd0000100u) >> 2));
    else if (address == 0xd0000180u)
        d->rp2350_doorbell[core ^ 1u] |= (uint32_t)*value & 0xFFu;
    else if (address == 0xd0000184u)
        d->rp2350_doorbell[core ^ 1u] &= ~((uint32_t)*value & 0xFFu);
    else if (address == 0xd0000188u)
        d->rp2350_doorbell[core] |= (uint32_t)*value & 0xFFu;
    else if (address == 0xd000018cu)
        d->rp2350_doorbell[core] &= ~((uint32_t)*value & 0xFFu);
    else if (address == 0xd00001a0u) {
        uint32_t v = (uint32_t)*value;
        d->rp2350_riscv_softirq = (d->rp2350_riscv_softirq | (v & 3u)) & ~((v >> 8) & 3u);
    } else if (address == 0xd00001a4u)
        d->rp2350_mtime_ctrl = (uint32_t)*value & 0xFu;
    else if (address == 0xd00001b0u)
        d->rp2350_mtime = (d->rp2350_mtime & UINT64_C(0xFFFFFFFF00000000)) | (uint32_t)*value;
    else if (address == 0xd00001b4u)
        d->rp2350_mtime = (d->rp2350_mtime & UINT64_C(0x00000000FFFFFFFF)) | ((uint64_t)(uint32_t)*value << 32);
    else if (address == 0xd00001b8u)
        d->rp2350_mtimecmp[core] = (d->rp2350_mtimecmp[core] & UINT64_C(0xFFFFFFFF00000000)) | (uint32_t)*value;
    else if (address == 0xd00001bcu)
        d->rp2350_mtimecmp[core] = (d->rp2350_mtimecmp[core] & UINT64_C(0x00000000FFFFFFFF)) | ((uint64_t)(uint32_t)*value << 32);
    else
        return EMU_UNSUPPORTED;
    return EMU_OK;
}

unsigned rp2350_pio_fifo_capacity(const rp2350_pio_sm_t *sm, int tx) {
    unsigned join = sm->shiftctrl >> 30;
    if (!join) return 4;
    return join == (tx ? 1u : 2u) ? 8u : 0u;
}

static unsigned rp2350_gpio_override(unsigned value, unsigned selector) { return selector < 2u ? value ^ selector : selector & 1u; }

void rp2350_pio_set_pins(uint32_t *pins, const rp2350_pio_sm_t *sm, unsigned value) {
    unsigned base = (sm->pinctrl >> 5) & 31u, count = (sm->pinctrl >> 26) & 7u;
    for (unsigned bit = 0; bit < count && bit < 5u; ++bit) {
        uint32_t mask = 1u << ((base + bit) & 31u);
        *pins = (*pins & ~mask) | ((value & (1u << bit)) ? mask : 0);
    }
}

uint32_t rp2350_gpio_status(const rp2350_device_t *d, unsigned pin) {
    uint32_t pad = d->rp2350_gpio_pad[pin], ctrl = d->rp2350_gpio_ctrl[pin];
    unsigned function = ctrl & 31u, sio = function == 5u;
    unsigned direction = sio && ((d->rp2350_gpio_oe >> pin) & 1u);
    unsigned value = sio && ((d->rp2350_gpio_out >> pin) & 1u);
    if (function >= 6u && function <= 8u) {
        const rp2350_pio_t *pio = &d->rp2350_pio[function - 6u];
        if (pin >= pio->gpio_base) {
            direction = (pio->pin_dirs >> (pin - pio->gpio_base)) & 1u;
            value = (pio->pin_values >> (pin - pio->gpio_base)) & 1u;
        }
    } else if (!sio) {
        rp2350_periph_gpio_drive(&d->periph, pin, function, &direction, &value);
    }
    unsigned oe = rp2350_gpio_override(direction, (ctrl >> 14) & 3u);
    unsigned out = rp2350_gpio_override(value, (ctrl >> 12) & 3u);
    unsigned level = 0;
    if ((pad & 0x140u) == 0x40u) {
        if (!(pad & 0x80u) && oe)
            level = out;
        else if (d->rp2350_gpio_external_mask & (1u << pin))
            level = (d->rp2350_gpio_external_levels >> pin) & 1u;
        else
            level = (pad & 0xcu) == 8u;
    }
    return (out << 9) | (oe << 13) | (level << 17);
}

unsigned rp2350_gpio_input(const rp2350_device_t *d, unsigned pin) {
    if (pin >= 30u) return 0;
    return rp2350_gpio_override((rp2350_gpio_status(d, pin) >> 17) & 1u, (d->rp2350_gpio_ctrl[pin] >> 16) & 3u);
}

int rp2350_pio_step(rp2350_device_t *d, rp2350_pio_t *pio, unsigned index) {
    rp2350_pio_sm_t *sm = &pio->sm[index];
    if (sm->delay) {
        --sm->delay;
        return 0;
    }
    unsigned instruction = pio->program[sm->pc];
    unsigned next = sm->pc == ((sm->execctrl >> 12) & 31u) ? (sm->execctrl >> 7) & 31u : (sm->pc + 1u) & 31u;
    if ((sm->pinctrl >> 29) && (instruction & 0x1f00u)) return -1;
    unsigned operand = instruction & 31u;
    unsigned source = (instruction >> 5) & 7u;
    switch (instruction >> 13) {
        case 0:
            switch (source) {
                case 0: next = operand; break;
                case 1:
                    if (!sm->x) next = operand;
                    break;
                case 2:
                    if (sm->x-- != 0) next = operand;
                    break;
                case 3:
                    if (!sm->y) next = operand;
                    break;
                case 4:
                    if (sm->y-- != 0) next = operand;
                    break;
                case 5:
                    if (sm->x != sm->y) next = operand;
                    break;
                case 6:
                    if (rp2350_gpio_input(d, pio->gpio_base + ((sm->execctrl >> 24) & 31u))) next = operand;
                    break;
                default: return -1;
            }
            break;
        case 1:
            if (source & 3u) return -1;
            if (rp2350_gpio_input(d, operand) != (source >> 2)) return 0;
            break;
        case 2: {
            if (source > 2) return -1;
            unsigned bits = operand ? operand : 32u;
            unsigned threshold = (sm->shiftctrl >> 20) & 31u;
            int push = (sm->shiftctrl & 0x10000u) && sm->shift_count + bits >= (threshold ? threshold : 32u);
            if (push && sm->rx_count >= rp2350_pio_fifo_capacity(sm, 0)) {
                pio->debug |= 1u << index;
                return 0;
            }
            uint32_t value = source == 1 ? sm->x : source == 2 ? sm->y : 0;
            if (!source) {
                unsigned base = (sm->pinctrl >> 15) & 31u;
                unsigned count = sm->shiftctrl & 31u;
                for (unsigned bit = 0; bit < bits && (!count || bit < count); ++bit)
                    value |= rp2350_gpio_input(d, pio->gpio_base + ((base + bit) & 31u)) << bit;
            }
            value &= UINT32_MAX >> (32u - bits);
            if (bits == 32u)
                sm->isr = value;
            else if (sm->shiftctrl & 0x40000u)
                sm->isr = (sm->isr >> bits) | (value << (32u - bits));
            else
                sm->isr = (sm->isr << bits) | value;
            if (push) {
                sm->rx[(sm->rx_head + sm->rx_count++) & 7u] = sm->isr;
                sm->shift_count = sm->isr = 0;
            } else if (sm->shift_count < 32u) {
                sm->shift_count += bits;
                if (sm->shift_count > 32u) sm->shift_count = 32u;
            }
            break;
        }
        case 3: {
            if ((source != 0 && source != 1 && source != 4) || (sm->shiftctrl & 0x20000u)) return -1;
            unsigned bits = operand ? operand : 32u;
            unsigned base = sm->pinctrl & 31u, count = (sm->pinctrl >> 20) & 63u;
            int right = (sm->shiftctrl & 0x80000u) != 0;
            uint32_t value = right ? sm->osr : sm->osr >> (32u - bits);
            value &= UINT32_MAX >> (32u - bits);
            sm->osr = bits == 32u ? 0 : right ? sm->osr >> bits : sm->osr << bits;
            if (source == 1) {
                sm->x = value;
                break;
            }
            uint32_t *pins = source == 4 ? &pio->pin_dirs : &pio->pin_values;
            for (unsigned bit = 0; bit < count && bit < 32u; ++bit) {
                uint32_t mask = 1u << ((base + bit) & 31u);
                *pins = (*pins & ~mask) | ((value & (1u << bit)) ? mask : 0);
            }
            break;
        }
        case 4:
            if ((instruction & 0xffu) == 0 || (instruction & 0xffu) == 0x20u) {
                if (sm->rx_count < rp2350_pio_fifo_capacity(sm, 0))
                    sm->rx[(sm->rx_head + sm->rx_count++) & 7u] = sm->isr;
                else {
                    pio->debug |= 1u << index;
                    if (instruction & 0x20u) return 0;
                }
                sm->isr = sm->shift_count = 0;
                break;
            }
            if ((instruction & 0xffu) != 0xa0u) return -1;
            if (!sm->tx_count) {
                pio->debug |= 1u << (24u + index);
                return 0;
            }
            sm->osr = sm->tx[sm->tx_head];
            sm->tx_head = (sm->tx_head + 1u) & 7u;
            --sm->tx_count;
            break;
        case 5: {
            uint32_t value;
            switch (operand & 7u) {
                case 1: value = sm->x; break;
                case 2: value = sm->y; break;
                case 3: value = 0; break;
                case 5: {
                    unsigned fifo = (sm->execctrl >> 5) & 3u;
                    if (fifo > 1) return -1;
                    value = (fifo ? sm->rx_count : sm->tx_count) < (sm->execctrl & 31u) ? UINT32_MAX : 0;
                    break;
                }
                case 6: value = sm->isr; break;
                case 7: value = sm->osr; break;
                default: return -1;
            }
            if ((operand >> 3) == 1)
                value = ~value;
            else if (operand >> 3)
                return -1;
            if (source == 1)
                sm->x = value;
            else if (source == 2)
                sm->y = value;
            else if (source == 6) {
                sm->isr = value;
                sm->shift_count = 0;
            } else if (source == 7)
                sm->osr = value;
            else
                return -1;
            break;
        }
        case 7:
            if (source == 0)
                rp2350_pio_set_pins(&pio->pin_values, sm, operand);
            else if (source == 1)
                sm->x = operand;
            else if (source == 2)
                sm->y = operand;
            else if (source == 4)
                rp2350_pio_set_pins(&pio->pin_dirs, sm, operand);
            else
                return -1;
            break;
        default: return -1;
    }
    sm->delay = (instruction >> 8) & 31u;
    sm->pc = next;
    return 0;
}

void rp2350_dma_trigger(rp2350_device_t *d, unsigned channel) {
    uint32_t *regs = d->rp2350_dma_channel[channel];
    if (!(d->rp2350_dma_busy & (1u << channel)) && (regs[3] & 1u) && regs[4]) {
        regs[2] = regs[4];
        d->rp2350_dma_busy |= 1u << channel;
    }
}

int rp2350_advance_io(rp2350_device_t *d, uint64_t cycles, const emu_bus_t *bus, rp2350_io_fault_t *fault) {
    for (unsigned block = 0; block < 3; ++block) {
        rp2350_pio_t *pio = &d->rp2350_pio[block];
        for (unsigned index = 0; index < 4; ++index) {
            if (!(pio->control & (1u << index))) continue;
            rp2350_pio_sm_t *sm = &pio->sm[index];
            uint32_t divisor = sm->clkdiv >> 8;
            if (!(divisor >> 8)) divisor = 65536u * 256u;
            uint64_t phase = sm->phase + cycles * 256u;
            while (phase >= divisor) {
                if (rp2350_pio_step(d, pio, index)) {
                    *fault = (rp2350_io_fault_t){2, 0x50200048u + (block << 20) + sm->pc * 4u, 4, pio->program[sm->pc]};
                    return -1;
                }
                phase -= divisor;
            }
            sm->phase = (uint32_t)phase;
        }
    }
    if (!d->rp2350_dma_busy) return 0;
    uint32_t ready = d->rp2350_dma_busy;
    for (unsigned channel = 0; channel < 16; ++channel) {
        uint32_t *regs = d->rp2350_dma_channel[channel];
        if (!(ready & (1u << channel)) || !(regs[3] & 1u)) continue;
        unsigned dreq = (regs[3] >> 17) & 63u;
        if (dreq == 0x3fu) {
            unsigned size_code = (regs[3] >> 2) & 3u;
            unsigned width = size_code == 0 ? 1u : size_code == 1 ? 2u : 4u;
            uint64_t burst = cycles ? cycles : 1u;
            if (burst > regs[2]) burst = regs[2];
            for (uint64_t step = 0; step < burst; ++step) {
                uint64_t transfer = 0;
                if (bus->access(bus->context, 0, EMU_READ, regs[0], width, &transfer) != EMU_OK) {
                    *fault = (rp2350_io_fault_t){0, regs[0], width, 0};
                    return -1;
                }
                if (bus->access(bus->context, 0, EMU_WRITE, regs[1], width, &transfer) != EMU_OK) {
                    *fault = (rp2350_io_fault_t){1, regs[1], width, (uint32_t)transfer};
                    return -1;
                }
                if (regs[3] & 0x10u) regs[0] += width;
                if (regs[3] & 0x40u) regs[1] += width;
                if (--regs[2] == 0) {
                    d->rp2350_dma_busy &= ~(1u << channel);
                    if (!(regs[3] & 0x800000u)) d->rp2350_dma_intr |= 1u << channel;
                    unsigned peer = (regs[3] >> 13) & 15u;
                    if (peer != channel) rp2350_dma_trigger(d, peer);
                    break;
                }
            }
            continue;
        }
        unsigned block = dreq >> 3, index = dreq & 3u;
        int receive = (dreq & 4u) != 0;
        uint32_t fifo = 0x50200010u + (block << 20) + index * 4u + (receive ? 0x10u : 0);
        if (block >= 3 || regs[receive ? 0 : 1] != fifo || (regs[3] & ~(receive ? 0x00ffff4bu : 0x00ffe01bu)) || (regs[3] & 0xcu) != 8u ||
            regs[2] >> 28) {
            *fault = (rp2350_io_fault_t){2, 0x5000000cu + channel * 64u, 4, regs[3]};
            return -1;
        }
        rp2350_pio_sm_t *sm = &d->rp2350_pio[block].sm[index];
        if (receive) {
            if (!sm->rx_count) continue;
            uint32_t value = sm->rx[sm->rx_head];
            uint64_t transfer = value;
            if (bus->access(bus->context, 0, EMU_WRITE, regs[1], 4, &transfer) != EMU_OK) {
                *fault = (rp2350_io_fault_t){1, regs[1], 4, value};
                return -1;
            }
            sm->rx_head = (sm->rx_head + 1u) & 7u;
            --sm->rx_count;
            if (regs[3] & 0x40u) {
                unsigned ring_bits = (regs[3] & 0x1000u) ? (regs[3] >> 8) & 15u : 0;
                uint32_t mask = ring_bits ? (1u << ring_bits) - 1u : UINT32_MAX;
                regs[1] = (regs[1] & ~mask) | ((regs[1] + 4u) & mask);
            }
        } else {
            if (sm->tx_count >= rp2350_pio_fifo_capacity(sm, 1)) continue;
            uint64_t transfer = 0;
            if (bus->access(bus->context, 0, EMU_READ, regs[0], 4, &transfer) != EMU_OK) {
                *fault = (rp2350_io_fault_t){0, regs[0], 4, 0};
                return -1;
            }
            sm->tx[(sm->tx_head + sm->tx_count++) & 7u] = (uint32_t)transfer;
            if (regs[3] & 0x10u) regs[0] += 4u;
        }
        if (--regs[2] == 0) {
            d->rp2350_dma_busy &= ~(1u << channel);
            if (!(regs[3] & 0x800000u)) d->rp2350_dma_intr |= 1u << channel;
            unsigned peer = (regs[3] >> 13) & 15u;
            if (peer != channel) rp2350_dma_trigger(d, peer);
        }
    }
    return 0;
}

void rp2350_usb_reset(rp2350_device_t *d) {
    memset(d->rp2350_usb_regs, 0, sizeof(d->rp2350_usb_regs));
    d->rp2350_usb_regs[0x40 / 4] = 4;
    d->rp2350_usb_regs[0x74 / 4] = 1;
    d->rp2350_sie_ctrl = 0x8000u;
    d->rp2350_usb_frame_phase = 0;
    d->rp2350_usb_sof_pending = 0;
}

uint32_t rp2350_usb_interrupts(const rp2350_device_t *d) {
    uint32_t status = d->rp2350_usb_regs[0x50 / 4];
    return (status & 0x80000u ? 0x1000u : 0) | (status & 0x20000u ? 0x10000u : 0) | (d->rp2350_usb_regs[0x58 / 4] ? 0x10u : 0) |
           (d->rp2350_usb_sof_pending ? 0x20000u : 0);
}

uint32_t rp2350_usb_masked_interrupts(const rp2350_device_t *d) {
    return (rp2350_usb_interrupts(d) & d->rp2350_usb_regs[0x90 / 4]) | d->rp2350_usb_regs[0x94 / 4];
}

int rp2350_usb_addressed(const rp2350_device_t *d, uint32_t address) {
    return d && !(d->rp2350_reset & (1u << 28)) && (d->rp2350_usb_regs[0x40 / 4] & 1u) && (d->rp2350_sie_ctrl & 0x10000u) &&
           (d->rp2350_usb_regs[0x50 / 4] & 0x10000u) && d->rp2350_usb_regs[0] == address;
}

uint32_t rp2350_xosc_status(const rp2350_device_t *d, uint64_t now) {
    if ((d->rp2350_xosc_ctrl >> 12) != 0xfabu) return 0;
    uint64_t delay = (uint64_t)(d->rp2350_xosc_startup & 0x3fffu) * 256u;
    if (d->rp2350_xosc_startup & 0x100000u) delay *= 4u;
    return 0x1000u | (now - d->rp2350_xosc_enabled_at >= delay ? 0x80000000u : 0);
}

int rp2350_pll_lock(const rp2350_device_t *d, uint64_t now, uint32_t pll) {
    const uint32_t *regs = d->rp2350_pll[pll];
    uint32_t reference = regs[0] & 0x3fu;
    if (!reference || !(rp2350_xosc_status(d, now) & 0x80000000u) || (regs[1] & 0x21u) || (d->rp2350_reset & (1u << (14 + pll)))) return 0;
    uint64_t vco = 12000000ull * regs[2] / reference;
    return vco >= 750000000u && vco <= 1600000000u && now - d->rp2350_pll_changed_at[pll] >= 32u;
}

static uint32_t rp2350_watchdog_divider(const rp2350_device_t *d) {
    uint32_t divisor = d->rp2350_ticks[4][1];
    return divisor ? divisor : 512u;
}

static void rp2350_timer_clock_ratio(const rp2350_device_t *d, uint32_t *sys_num, uint32_t *sys_den) {
    *sys_num = *sys_den = 1;
    if ((d->rp2350_clocks[1][0] & 1u) && !(d->rp2350_clocks[1][0] & 0xe0u)) {
        const uint32_t *pll = d->rp2350_pll[0];
        *sys_num = pll[2];
        *sys_den = (pll[0] & 63u) * ((pll[3] >> 16) & 7u) * ((pll[3] >> 12) & 7u);
    }
}

uint32_t rp2350_watchdog_tick_count(const rp2350_device_t *d) {
    uint32_t sys_num, sys_den;
    rp2350_timer_clock_ratio(d, &sys_num, &sys_den);
    if (!d->rp2350_ticks[4][0] || !sys_num || !sys_den) return 0;
    uint32_t divider = rp2350_watchdog_divider(d);
    return (divider - (uint32_t)(d->rp2350_watchdog_phase / sys_num % divider)) & 0x1ffu;
}
int rp2350_timed_active(const rp2350_device_t *d) {
    return ((d->rp2350_ticks[2][0] | d->rp2350_ticks[3][0] | d->rp2350_ticks[4][0]) & 1u) || (d->rp2350_mtime_ctrl & 1u) ||
           (!(d->rp2350_reset & (1u << 28)) && (d->rp2350_usb_regs[0x40 / 4] & 1u) && (d->rp2350_sie_ctrl & 0x10000u) &&
            (d->rp2350_usb_regs[0x50 / 4] & 0x10000u)) ||
           rp2350_periph_active(&d->periph);
}

void rp2350_advance_timers(rp2350_device_t *d, uint64_t cycles) {
    if (!cycles) return;
    rp2350_periph_advance(d, cycles);
    uint32_t sys_num, sys_den;
    rp2350_timer_clock_ratio(d, &sys_num, &sys_den);
    if (!sys_num || !sys_den) return;
    if (d->rp2350_ticks[4][0] & 1u) {
        uint64_t period = (uint64_t)sys_num * rp2350_watchdog_divider(d);
        d->rp2350_watchdog_phase += cycles * sys_den;
        uint64_t ticks = d->rp2350_watchdog_phase / period;
        d->rp2350_watchdog_phase %= period;
        uint32_t pause = ((d->rp2350_run_control & 12u) << 23) | ((d->rp2350_run_control & 16u) << 20);
        if (ticks && (d->rp2350_watchdog_ctrl & 0x40000000u) && !(d->rp2350_watchdog_ctrl & pause)) {
            if (ticks >= d->rp2350_watchdog_time) {
                d->rp2350_watchdog_time = 0;
                if (!d->rp2350_watchdog_pending) d->rp2350_watchdog_pending = 1;
            } else
                d->rp2350_watchdog_time -= (uint32_t)ticks;
        }
    }
    for (unsigned timer = 0; timer < 2; ++timer) {
        if (!(d->rp2350_ticks[2 + timer][0] & 1u) || (d->rp2350_reset & (1u << (23 + timer)))) continue;
        uint32_t divisor = d->rp2350_ticks[2 + timer][1];
        uint64_t period = (uint64_t)sys_num * (divisor ? divisor : 512u);
        d->rp2350_timer_phase[timer] += cycles * sys_den;
        uint32_t before = (uint32_t)d->rp2350_timer_count[timer];
        uint64_t elapsed = d->rp2350_timer_phase[timer] / period;
        d->rp2350_timer_count[timer] += elapsed;
        for (unsigned alarm = 0; elapsed && alarm < 4; ++alarm) {
            uint32_t bit = 1u << alarm;
            uint64_t distance = (uint64_t)(uint32_t)(d->rp2350_timer_alarm[timer][alarm] - before - 1u) + 1u;
            if ((d->rp2350_timer_armed[timer] & bit) && distance <= elapsed) {
                d->rp2350_timer_armed[timer] &= ~bit;
                d->rp2350_timer_intr[timer] |= bit;
            }
        }
        d->rp2350_timer_phase[timer] %= period;
    }
    if (d->rp2350_mtime_ctrl & 1u) {
        if (d->rp2350_mtime_ctrl & 2u) {
            d->rp2350_mtime += cycles;
        } else {
            uint32_t divisor = (d->rp2350_ticks[5][0] & 1u) ? (d->rp2350_ticks[5][1] ? d->rp2350_ticks[5][1] : 512u) : 1u;
            uint64_t period = (uint64_t)sys_num * divisor;
            d->rp2350_mtime_phase += cycles * sys_den;
            d->rp2350_mtime += d->rp2350_mtime_phase / period;
            d->rp2350_mtime_phase %= period;
        }
    }
    if (rp2350_usb_addressed(d, d->rp2350_usb_regs[0])) {
        uint64_t period = (uint64_t)sys_num * 12000u;
        d->rp2350_usb_frame_phase += cycles * sys_den;
        uint64_t frames = d->rp2350_usb_frame_phase / period;
        if (frames) {
            d->rp2350_usb_frame_phase %= period;
            d->rp2350_usb_regs[0x48 / 4] = (d->rp2350_usb_regs[0x48 / 4] + frames) & 0x7ffu;
            d->rp2350_usb_sof_pending = 1;
        }
    }
}

/* Physical register operations. Processor-local system registers and power transitions are handled by the CPU adapter. */
static uint32_t rp2350_load32(const uint8_t *p, uint32_t off) {
    return (uint32_t)p[off] | (uint32_t)p[off + 1] << 8 | (uint32_t)p[off + 2] << 16 | (uint32_t)p[off + 3] << 24;
}
static void rp2350_store32(uint8_t *p, uint32_t off, uint32_t v) {
    for (unsigned i = 0; i < 4; i++) p[off + i] = (uint8_t)(v >> (8 * i));
}
enum {
    RP2350_WATCHDOG_CTRL = 0x400d8000u,
    RP2350_WATCHDOG_LOAD = 0x400d8004u,
    RP2350_WATCHDOG_REASON = 0x400d8008u,
    RP2350_WATCHDOG_SCRATCH = 0x400d800cu,
    RP2350_PSM_WDSEL = 0x40018008u,
    RP2350_WATCHDOG_TICK = 0x40108030u
};
static uint32_t rp2350_atomic_write(uint32_t address, uint32_t state, uint32_t value) {
    switch ((address >> 12) & 3u) {
        case 1: return state ^ value;
        case 2: return state | value;
        case 3: return state & ~value;
        default: return value;
    }
}
static int rp2350_pio_instance(const rp2350_device_t *d, uint32_t addr) {
    uint32_t offset = addr - 0x50200000u;
    unsigned instance = offset >> 20;
    if (instance >= 3 || (offset & 0xfc003u) || (d->rp2350_reset & (1u << (11 + instance)))) return -1;
    return (int)instance;
}
static uint32_t *rp2350_pio_sm_config(rp2350_pio_sm_t *sm, uint32_t offset, uint32_t *mask) {
    *mask = UINT32_MAX;
    switch (offset) {
        case 0: *mask = 0xffffff00u; return &sm->clkdiv;
        case 4: *mask = 0x7fffffffu; return &sm->execctrl;
        case 8: *mask = 0xffffc01fu; return &sm->shiftctrl;
        case 20: return &sm->pinctrl;
        default: return NULL;
    }
}
static int rp2350_dma_offset(const rp2350_device_t *d, uint32_t addr) {
    uint32_t offset = addr - 0x50000000u;
    return offset < 0x4000u && !(offset & 3u) && !(d->rp2350_reset & 4u) ? (int)(offset & 0xfffu) : -1;
}
static unsigned rp2350_dma_field(unsigned offset) {
    static const uint8_t fields[] = {0, 1, 2, 3, 3, 0, 1, 2, 3, 2, 0, 1, 3, 1, 2, 0};
    return fields[(offset >> 2) & 15u];
}
static uint32_t rp2350_usb_mask(uint32_t address) {
    switch (address) {
        case 0x50110000u: return 0x7fu;
        case 0x50110040u: return 7u;
        case 0x50110068u: return 3u;
        case 0x50110074u: return 0x8000001fu;
        case 0x50110078u: return 0x3fu;
        case 0x50110090u:
        case 0x50110094u: return 0x00ffffffu;
        default: return 0;
    }
}
static int rp2350_pll_offset(uint32_t addr, uint32_t *pll, uint32_t *reg) {
    if ((addr & 3u) || (addr & 0xfffu) > 0x0cu || (addr & 0xffffc000u) < 0x40050000u || (addr & 0xffffc000u) > 0x40058000u ||
        (addr & 0x4000u))
        return 0;
    *pll = (addr >> 15) & 1u;
    *reg = (addr & 0xfu) >> 2;
    return 1;
}
static void rp2350_pio_reset(rp2350_pio_t *pio) {
    memset(pio, 0, sizeof(*pio));
    for (unsigned index = 0; index < 4; ++index) {
        pio->sm[index].clkdiv = 0x10000u;
        pio->sm[index].execctrl = 0x1f000u;
        pio->sm[index].shiftctrl = 0xc0000u;
        pio->sm[index].pinctrl = 0x14000000u;
    }
}
static void rp2350_dma_reset(rp2350_device_t *d) {
    memset(d->rp2350_dma_channel, 0, sizeof(d->rp2350_dma_channel));
    memset(d->rp2350_dma_inte, 0, sizeof(d->rp2350_dma_inte));
    d->rp2350_dma_busy = d->rp2350_dma_intr = 0;
}
int rp2350_register_read(rp2350_device_t *d, uint32_t core, uint64_t now, uint32_t addr, uint32_t *out) {
    uint32_t pll, reg;
    if (addr == RP2350_WATCHDOG_CTRL) {
        *out = d->rp2350_watchdog_ctrl | d->rp2350_watchdog_time;
        return 1;
    }
    if (addr == RP2350_WATCHDOG_REASON) {
        *out = d->rp2350_watchdog_reason;
        return 1;
    }
    if (addr == 0x40018004u) {
        *out = d->core1_off;
        return 1;
    }
    if (addr == RP2350_PSM_WDSEL) {
        *out = d->rp2350_watchdog_select;
        return 1;
    }
    if (addr >= RP2350_WATCHDOG_SCRATCH && addr < RP2350_WATCHDOG_SCRATCH + 32u && !(addr & 3u)) {
        *out = d->rp2350_watchdog_scratch[(addr - RP2350_WATCHDOG_SCRATCH) / 4u];
        return 1;
    }
    if (addr == RP2350_WATCHDOG_TICK) {
        *out = d->rp2350_ticks[4][0] ? 3u : 0;
        return 1;
    }
    if (addr == RP2350_WATCHDOG_TICK + 4u) {
        *out = d->rp2350_ticks[4][1];
        return 1;
    }
    if (addr == RP2350_WATCHDOG_TICK + 8u) {
        *out = rp2350_watchdog_tick_count(d);
        return 1;
    }
    if (addr == 0x40000004u) {
        *out = 0;
        return 1;
    }
    if (addr == 0x40000008u) {
        *out = 2;
        return 1;
    }
    if (addr >= 0x40028000u && addr <= 0x400280e8u && !(addr & 7u)) {
        *out = rp2350_gpio_status(d, (addr - 0x40028000u) / 8u);
        return 1;
    }
    if (addr >= 0x40028004u && addr <= 0x400280ecu && (addr & 7u) == 4u) {
        *out = d->rp2350_gpio_ctrl[(addr - 0x40028004u) / 8];
        return 1;
    }
    if (addr >= 0x40038004u && addr <= 0x40038078u && (addr & 3u) == 0) {
        *out = d->rp2350_gpio_pad[(addr - 0x40038004u) / 4];
        return 1;
    }
    if (addr == 0x400b0020u || addr == 0x400b8020u) {
        *out = d->rp2350_timer_armed[(addr >> 15) & 1u];
        return 1;
    }
    if (addr == 0x400b0008u || addr == 0x400b8008u || addr == 0x400b0024u || addr == 0x400b8024u) {
        *out = (uint32_t)(d->rp2350_timer_count[(addr >> 15) & 1u] >> 32);
        return 1;
    }
    if (addr == 0x400b000cu || addr == 0x400b800cu || addr == 0x400b0028u || addr == 0x400b8028u) {
        *out = (uint32_t)d->rp2350_timer_count[(addr >> 15) & 1u];
        return 1;
    }
    if ((addr & 0xffff7000u) == 0x400b0000u) {
        unsigned timer = (addr >> 15) & 1u, offset = addr & 0xfffu;
        if (offset >= 0x10u && offset <= 0x1cu) {
            *out = d->rp2350_timer_alarm[timer][(offset - 0x10u) / 4u];
            return 1;
        }
        if (offset == 0x3cu) {
            *out = d->rp2350_timer_intr[timer];
            return 1;
        }
        if (offset == 0x40u) {
            *out = d->rp2350_timer_inte[timer];
            return 1;
        }
        if (offset == 0x44u) {
            *out = d->rp2350_timer_intf[timer];
            return 1;
        }
        if (offset == 0x48u) {
            *out = (d->rp2350_timer_intr[timer] & d->rp2350_timer_inte[timer]) | d->rp2350_timer_intf[timer];
            return 1;
        }
    }
    if (!(addr & 0x3000u) && rp2350_pll_offset(addr, &pll, &reg)) {
        *out = d->rp2350_pll[pll][reg] | (!reg && rp2350_pll_lock(d, now, pll) ? 0x80000000u : 0);
        return 1;
    }
    if (addr >= 0x40010030u && addr < 0x40010078u && !(addr & 3u)) {
        uint32_t word = (addr - 0x40010030u) >> 2;
        uint32_t clock = word / 3u, field = word % 3u;
        uint32_t control = d->rp2350_clocks[clock][0];
        if (field < 2) {
            *out = d->rp2350_clocks[clock][field];
            return 1;
        }
        if (clock == 0) {
            uint32_t source = control & 3u;
            if (source == 0 || (source == 2 && (rp2350_xosc_status(d, now) & 0x80000000u))) {
                *out = 1u << source;
                return 1;
            }
            {
                *out = 0;
                return 1;
            }
        }
        if (clock == 1 && (control & 1u)) {
            *out = !(control & 0xe0u) && rp2350_pll_lock(d, now, 0) && !(d->rp2350_pll[0][1] & 8u) ? 2 : 0;
            return 1;
        }
        {
            *out = 1;
            return 1;
        }
    }
    if (addr == 0xd0000004u) {
        uint32_t pins = 0;
        for (unsigned pin = 0; pin < 30; ++pin) pins |= rp2350_gpio_input(d, pin) << pin;
        {
            *out = pins;
            return 1;
        }
    }
    if (addr >= 0xd0000000u && addr < 0xd0000200u) {
        uint64_t value = 0;
        if (rp2350_sio_access(d, core, EMU_READ, addr, 4, &value) == EMU_OK) {
            *out = (uint32_t)value;
            return 1;
        }
    }
    if (addr == 0x40060158u || addr == 0x40120158u) {
        *out = d->rp2350_archsel & 3u;
        return 1;
    }
    if (addr == 0x4006015cu || addr == 0x4012015cu) {
        *out = d->is_riscv_mode ? 3u : 0u;
        return 1;
    }
    if (addr == 0x40020000u) {
        *out = d->rp2350_reset;
        return 1;
    }
    if (addr == 0x40020004u) {
        *out = d->rp2350_wdsel;
        return 1;
    }
    if (addr == 0x40020008u) {
        *out = ~d->rp2350_reset & 0x1fffffffu;
        return 1;
    }
    int dma = rp2350_dma_offset(d, addr);
    if (dma >= 0 && dma < 0x400) {
        unsigned channel = (unsigned)dma >> 6, field = rp2350_dma_field((unsigned)dma);
        uint32_t busy = field == 3 && (d->rp2350_dma_busy & (1u << channel)) ? 0x4000000u : 0;
        {
            *out = d->rp2350_dma_channel[channel][field] | busy;
            return 1;
        }
    }
    if (dma == 0x400) {
        *out = d->rp2350_dma_intr;
        return 1;
    }
    if (dma == 0x450) {
        *out = 0;
        return 1;
    }
    int pio = rp2350_pio_instance(d, addr);
    if (pio >= 0) {
        rp2350_pio_t *block = &d->rp2350_pio[pio];
        uint32_t offset = addr & 0x3fffu;
        if (offset == 0x168u) {
            *out = block->gpio_base;
            return 1;
        }
        if (offset == 0) {
            *out = block->control;
            return 1;
        }
        if (offset == 4) {
            uint32_t status = 0;
            for (unsigned index = 0; index < 4; ++index) {
                rp2350_pio_sm_t *sm = &block->sm[index];
                if (!sm->rx_count) status |= 1u << (8u + index);
                if (!sm->tx_count) status |= 1u << (24u + index);
                if (sm->rx_count >= rp2350_pio_fifo_capacity(sm, 0)) status |= 1u << index;
                if (sm->tx_count >= rp2350_pio_fifo_capacity(sm, 1)) status |= 1u << (16u + index);
            }
            {
                *out = status;
                return 1;
            }
        }
        if (offset == 8) {
            *out = block->debug;
            return 1;
        }
        if (offset == 0x3cu) {
            *out = block->pin_values;
            return 1;
        }
        if (offset == 0x40u) {
            *out = block->pin_dirs;
            return 1;
        }
        if (offset >= 0x20u && offset < 0x30u && !(offset & 3u)) {
            unsigned index = (offset - 0x20u) / 4u;
            rp2350_pio_sm_t *sm = &block->sm[index];
            if (!sm->rx_count) {
                block->debug |= 1u << (8u + index);
                {
                    *out = 0;
                    return 1;
                }
            }
            uint32_t word = sm->rx[sm->rx_head];
            sm->rx_head = (sm->rx_head + 1u) & 7u;
            --sm->rx_count;
            {
                *out = word;
                return 1;
            }
        }
        if (offset == 0xcu) {
            uint32_t levels = 0;
            for (unsigned index = 0; index < 4; ++index)
                levels |= ((uint32_t)block->sm[index].tx_count | ((uint32_t)block->sm[index].rx_count << 4)) << (8 * index);
            {
                *out = levels;
                return 1;
            }
        }
        if (offset >= 0xc8u && offset < 0x128u) {
            rp2350_pio_sm_t *sm = &block->sm[(offset - 0xc8u) / 24u];
            uint32_t sm_offset = (offset - 0xc8u) % 24u, mask;
            uint32_t *config = rp2350_pio_sm_config(sm, sm_offset, &mask);
            if (config) {
                *out = *config;
                return 1;
            }
            if (sm_offset == 12) {
                *out = sm->pc;
                return 1;
            }
            if (sm_offset == 16) {
                *out = block->program[sm->pc];
                return 1;
            }
        }
    }
    if (addr == 0x5011004cu) {
        *out = d->rp2350_sie_ctrl;
        return 1;
    }
    if (!(d->rp2350_reset & (1u << 28))) {
        if (addr == 0x50110048u) {
            d->rp2350_usb_sof_pending = 0;
            {
                *out = d->rp2350_usb_regs[0x48 / 4];
                return 1;
            }
        }
        if (rp2350_usb_mask(addr) || addr == 0x50110050u || addr == 0x50110058u || addr == 0x50110060u || addr == 0x50110064u) {
            *out = d->rp2350_usb_regs[(addr - 0x50110000u) >> 2];
            return 1;
        }
        if (addr == 0x5011008cu) {
            *out = rp2350_usb_interrupts(d);
            return 1;
        }
        if (addr == 0x50110098u) {
            *out = rp2350_usb_masked_interrupts(d);
            return 1;
        }
    }
    if (addr == 0x40010084u) {
        *out = d->rp2350_resus_ctrl;
        return 1;
    }
    if (addr == 0x40048000u) {
        *out = d->rp2350_xosc_ctrl;
        return 1;
    }
    if (addr == 0x40048004u) {
        *out = rp2350_xosc_status(d, now);
        return 1;
    }
    if (addr == 0x4004800cu) {
        *out = d->rp2350_xosc_startup;
        return 1;
    }
    if (addr >= 0x400e0000u && addr < 0x400e0400u && !(addr & 3u)) {
        *out = rp2350_load32(d->rp2350_bootram, addr - 0x400e0000u);
        return 1;
    }
    if (addr == 0x400e0808u) {
        *out = d->rp2350_bootlocks;
        return 1;
    }
    if (addr >= 0x400e080cu && addr <= 0x400e0828u && !(addr & 3u)) {
        uint32_t lock = 1u << ((addr - 0x400e080cu) >> 2);
        uint32_t claimed = d->rp2350_bootlocks & lock;
        d->rp2350_bootlocks &= ~lock;
        {
            *out = claimed;
            return 1;
        }
    }

    if (rp2350_periph_read(d, addr, out)) return 1;

    return 0;
}
int rp2350_register_write(rp2350_device_t *d, uint32_t core, uint64_t now, uint32_t addr, uint32_t val) {
    uint32_t normal = addr & ~0x3000u;
    uint32_t pll, reg;
    if (normal == RP2350_WATCHDOG_CTRL) {
        uint32_t control = rp2350_atomic_write(addr, d->rp2350_watchdog_ctrl, val);
        d->rp2350_watchdog_ctrl = control & 0x47000000u;
        if (control & 0x80000000u) d->rp2350_watchdog_pending = 2;
        return 1;
    }
    if (normal == RP2350_WATCHDOG_LOAD) {
        d->rp2350_watchdog_time = val & 0xffffffu;
        return 1;
    }
    if (normal == 0x40018004u && core == 0 && !(val & ~0x01000000u)) {
        uint32_t previous = d->core1_off;
        d->core1_off = rp2350_atomic_write(addr, previous, val);
        if (d->core1_off != previous) d->core1_power_pending = 1;
        return 1;
    }
    if (normal == RP2350_PSM_WDSEL) {
        d->rp2350_watchdog_select = rp2350_atomic_write(addr, d->rp2350_watchdog_select, val) & 0x01ffffffu;
        return 1;
    }
    if (normal >= RP2350_WATCHDOG_SCRATCH && normal < RP2350_WATCHDOG_SCRATCH + 32u && !(addr & 3u)) {
        uint32_t *scratch = &d->rp2350_watchdog_scratch[(normal - RP2350_WATCHDOG_SCRATCH) / 4u];
        *scratch = rp2350_atomic_write(addr, *scratch, val);
        return 1;
    }
    if (addr >= 0xd0000000u && addr < 0xd0000200u) {
        uint64_t value = val;
        if (rp2350_sio_access(d, core, EMU_WRITE, addr, 4, &value) == EMU_OK) return 1;
    }
    if (normal == 0x40060158u || normal == 0x40120158u) {
        d->rp2350_archsel = rp2350_atomic_write(addr, d->rp2350_archsel, val) & 3u;
        return 1;
    }
    if (normal >= 0x40028004u && normal <= 0x400280ecu && (normal & 7u) == 4u) {
        uint32_t *ctrl = &d->rp2350_gpio_ctrl[(normal - 0x40028004u) / 8];
        *ctrl = rp2350_atomic_write(addr, *ctrl, val) & 0x3003f01fu;
        return 1;
    }
    if (normal >= 0x40038004u && normal <= 0x40038078u && (normal & 3u) == 0) {
        uint32_t *pad = &d->rp2350_gpio_pad[(normal - 0x40038004u) / 4];
        *pad = rp2350_atomic_write(addr, *pad, val) & 0x1ffu;
        return 1;
    }
    if (addr == 0x400b0020u || addr == 0x400b8020u) {
        d->rp2350_timer_armed[(addr >> 15) & 1u] &= ~(val & 0xfu);
        return 1;
    }
    if ((normal & 0xfffff000u) == 0x400b0000u || (normal & 0xfffff000u) == 0x400b8000u) {
        unsigned timer = (normal >> 15) & 1u, offset = normal & 0xfffu;
        if (offset >= 0x10u && offset <= 0x1cu) {
            unsigned alarm = (offset - 0x10u) / 4u;
            uint32_t *target = &d->rp2350_timer_alarm[timer][alarm];
            *target = rp2350_atomic_write(addr, *target, val);
            d->rp2350_timer_armed[timer] |= 1u << alarm;
            return 1;
        }
        if (offset == 0x3cu && addr == normal) {
            d->rp2350_timer_intr[timer] &= ~(val & 0xfu);
            return 1;
        }
        if (offset == 0x44u) {
            uint32_t *force = &d->rp2350_timer_intf[timer];
            *force = rp2350_atomic_write(addr, *force, val) & 0xfu;
            return 1;
        }
    }
    if (normal == 0x400b0040u || normal == 0x400b8040u) {
        uint32_t *value = &d->rp2350_timer_inte[(addr >> 15) & 1u];
        *value = rp2350_atomic_write(addr, *value, val) & 0xfu;
        return 1;
    }
    if (rp2350_pll_offset(addr, &pll, &reg)) {
        static const uint32_t masks[] = {0x13fu, 0x2du, 0xfffu, 0x77000u};
        uint32_t *value = &d->rp2350_pll[pll][reg];
        if (!(d->rp2350_reset & (1u << (14 + pll)))) {
            uint32_t next = rp2350_atomic_write(addr, *value, val) & masks[reg];
            if (reg < 3 && next != *value && (reg != 1 || ((next ^ *value) & 0x21u))) d->rp2350_pll_changed_at[pll] = now;
            *value = next;
        }
        return 1;
    }
    if (normal >= 0x40010030u && normal < 0x40010078u && !(addr & 3u)) {
        uint32_t word = (normal - 0x40010030u) >> 2;
        if (word % 3u < 2) {
            uint32_t *value = &d->rp2350_clocks[word / 3u][word % 3u];
            *value = rp2350_atomic_write(addr, *value, val);
            return 1;
        }
    }
    if (normal >= 0x40108000u && normal < 0x40108048u && !(addr & 3u)) {
        uint32_t word = (normal - 0x40108000u) >> 2;
        if (word % 3u < 2) {
            uint32_t *value = &d->rp2350_ticks[word / 3u][word % 3u];
            *value = rp2350_atomic_write(addr, *value, val) & (word % 3u == 0 ? 1u : 0x1ffu);
            if (word / 3u == 4u) d->rp2350_watchdog_phase = 0;
            return 1;
        }
    }
    if (normal == 0x40010084u && val == 0) {
        d->rp2350_resus_ctrl = rp2350_atomic_write(addr, d->rp2350_resus_ctrl, val);
        return 1;
    }
    if (normal == 0x40048000u) {
        uint32_t next = rp2350_atomic_write(addr, d->rp2350_xosc_ctrl, val) & 0xffffffu;
        if ((next & 0xfffu) == 0xaa0u && (!(next >> 12) || (next >> 12) == 0xfabu || (next >> 12) == 0xd1eu)) {
            if ((next >> 12) == 0xfabu && (d->rp2350_xosc_ctrl >> 12) != 0xfabu) d->rp2350_xosc_enabled_at = now;
            d->rp2350_xosc_ctrl = next;
            return 1;
        }
    }
    if (normal == 0x4004800cu) {
        d->rp2350_xosc_startup = rp2350_atomic_write(addr, d->rp2350_xosc_startup, val) & 0x103fffu;
        return 1;
    }
    if (normal == 0x40020000u) {
        uint32_t previous = d->rp2350_reset;
        d->rp2350_reset = rp2350_atomic_write(addr, previous, val) & 0x1fffffffu;
        rp2350_periph_handle_resets(&d->periph, d->rp2350_reset & ~previous);
        if ((d->rp2350_reset & ~previous) & (1u << 28)) rp2350_usb_reset(d);
        if ((d->rp2350_reset & ~previous) & 4u) rp2350_dma_reset(d);
        for (unsigned pio = 0; pio < 3; ++pio) {
            if ((d->rp2350_reset & ~previous) & (1u << (11 + pio))) rp2350_pio_reset(&d->rp2350_pio[pio]);
        }
        for (pll = 0; pll < 2; pll++) {
            if ((d->rp2350_reset & ~previous) & (1u << (14 + pll))) {
                d->rp2350_pll[pll][0] = 1;
                d->rp2350_pll[pll][1] = 0x2du;
                d->rp2350_pll[pll][2] = 0;
                d->rp2350_pll[pll][3] = 0x77000u;
            }
        }
        return 1;
    }
    if (normal == 0x40020004u) {
        d->rp2350_wdsel = rp2350_atomic_write(addr, d->rp2350_wdsel, val) & 0x1fffffffu;
        return 1;
    }
    int pio = rp2350_pio_instance(d, addr);
    uint32_t pio_register = addr & 0xfffu;
    if (pio >= 0) {
        rp2350_pio_t *block = &d->rp2350_pio[pio];
        if (pio_register == 0x168u) {
            block->gpio_base = rp2350_atomic_write(addr, block->gpio_base, val) & 0x10u;
            return 1;
        }
        if (pio_register == 0 && !(val & ~0x07ff0fffu)) {
            uint32_t next = rp2350_atomic_write(addr, block->control, val);
            block->control = next & 15u;
            for (unsigned index = 0; index < 4; ++index) {
                rp2350_pio_sm_t *sm = &block->sm[index];
                if (next & (0x10u << index)) sm->isr = sm->shift_count = sm->delay = 0;
                if (next & (0x100u << index)) sm->phase = 0;
            }
            for (unsigned direction = 0; direction < 2; ++direction) {
                rp2350_pio_t *neighbor = &d->rp2350_pio[(pio + 2u - direction) % 3u];
                unsigned mask = (next >> (16u + 4u * direction)) & 15u;
                if (next & (1u << 25))
                    neighbor->control &= ~mask;
                else if (next & (1u << 24))
                    neighbor->control |= mask;
                if (next & (1u << 26)) {
                    for (unsigned index = 0; index < 4; ++index)
                        if (mask & (1u << index)) neighbor->sm[index].phase = 0;
                }
            }
            return 1;
        }
        if (pio_register == 8 && (addr & 0x3000u) == 0) {
            block->debug &= ~val;
            return 1;
        }
        if (pio_register >= 0x10u && pio_register < 0x20u && (addr & 0x3000u) == 0) {
            unsigned index = (pio_register - 0x10u) / 4u;
            rp2350_pio_sm_t *sm = &block->sm[index];
            if (sm->tx_count < rp2350_pio_fifo_capacity(sm, 1))
                sm->tx[(sm->tx_head + sm->tx_count++) & 7u] = val;
            else
                block->debug |= 1u << (16u + index);
            return 1;
        }
        if (pio_register >= 0x48u && pio_register < 0xc8u) {
            uint16_t *instruction = &block->program[(pio_register - 0x48u) / 4u];
            *instruction = (uint16_t)rp2350_atomic_write(addr, *instruction, val);
            return 1;
        }
        if (pio_register >= 0xc8u && pio_register < 0x128u) {
            rp2350_pio_sm_t *sm = &block->sm[(pio_register - 0xc8u) / 24u];
            uint32_t sm_offset = (pio_register - 0xc8u) % 24u, mask;
            uint32_t *config = rp2350_pio_sm_config(sm, sm_offset, &mask);
            if (config) {
                uint32_t next = rp2350_atomic_write(addr, *config, val) & mask;
                if (sm_offset == 8 && ((next ^ *config) >> 30)) sm->tx_head = sm->rx_head = sm->tx_count = sm->rx_count = 0;
                *config = next;
                return 1;
            }
            if (sm_offset == 16 && val <= 31u && (addr & 0x3000u) == 0) {
                sm->pc = val;
                return 1;
            }
            if (sm_offset == 16 && (val & ~0x9fu) == 0xe000u && (addr & 0x3000u) == 0) {
                rp2350_pio_set_pins(val & 0x80u ? &block->pin_dirs : &block->pin_values, sm, val & 31u);
                return 1;
            }
        }
    }
    int dma = rp2350_dma_offset(d, addr);
    if (dma >= 0 && dma < 0x400) {
        unsigned channel = (unsigned)dma >> 6, field = rp2350_dma_field((unsigned)dma);
        uint32_t *regs = d->rp2350_dma_channel[channel];
        uint32_t next = rp2350_atomic_write(addr, regs[field], val);
        if (field == 3) next &= 0x03ffffffu;
        if (field == 2) regs[4] = next;
        if (field != 2 || !(d->rp2350_dma_busy & (1u << channel))) regs[field] = next;
        if (((unsigned)dma & 15u) == 12u && (addr & 0x3000u) == 0 && val) rp2350_dma_trigger(d, channel);
        return 1;
    }
    if (dma == 0x400 && (addr & 0x3000u) == 0) {
        d->rp2350_dma_intr &= ~val;
        return 1;
    }
    if (dma >= 0x404 && dma <= 0x434 && ((dma - 0x404) & 15) == 0) {
        uint32_t *inte = &d->rp2350_dma_inte[(dma - 0x404) / 16];
        *inte = rp2350_atomic_write(addr, *inte, val) & 0xffffu;
        return 1;
    }
    if (dma == 0x450 && (addr & 0x3000u) == 0) {
        for (unsigned channel = 0; channel < 16; ++channel)
            if (val & (1u << channel)) rp2350_dma_trigger(d, channel);
        return 1;
    }
    if (dma == 0x464 && (addr & 0x3000u) == 0) {
        d->rp2350_dma_busy &= ~val;
        return 1;
    }
    if (normal == 0x5011004cu && addr == 0x5011204cu && val == 0x40000u) {
        d->rp2350_sie_ctrl = rp2350_atomic_write(addr, d->rp2350_sie_ctrl, val);
        return 1;
    }
    if (!(d->rp2350_reset & (1u << 28))) {
        uint32_t mask = rp2350_usb_mask(normal);
        if (mask) {
            uint32_t *value = &d->rp2350_usb_regs[(normal - 0x50110000u) >> 2];
            *value = rp2350_atomic_write(addr, *value, val) & mask;
            return 1;
        }
        if (normal == 0x5011004cu) {
            d->rp2350_sie_ctrl = rp2350_atomic_write(addr, d->rp2350_sie_ctrl, val) & 0x7f0fbf5fu;
            return 1;
        }
        if ((addr == 0x50113050u || addr == 0x50110050u) && !(val & ~0xff8f1f1du)) {
            d->rp2350_usb_regs[0x50 / 4] &= ~val;
            return 1;
        }
        if (addr == 0x50113058u || addr == 0x50110058u) {
            d->rp2350_usb_regs[0x58 / 4] &= ~val;
            return 1;
        }
        if (normal == 0x50110060u) {
            uint32_t *abort = &d->rp2350_usb_regs[0x60 / 4];
            uint32_t next = rp2350_atomic_write(addr, *abort, val);
            d->rp2350_usb_regs[0x64 / 4] |= next & ~*abort;
            *abort = next;
            return 1;
        }
        if (addr == 0x50113064u || addr == 0x50110064u) {
            d->rp2350_usb_regs[0x64 / 4] &= ~val;
            return 1;
        }
    }
    if (addr >= 0x400e0000u && addr < 0x400e0400u && !(addr & 3u)) {
        rp2350_store32(d->rp2350_bootram, addr - 0x400e0000u, val);
        return 1;
    }
    if (addr >= 0x400e080cu && addr <= 0x400e0828u && !(addr & 3u)) {
        d->rp2350_bootlocks |= 1u << ((addr - 0x400e080cu) >> 2);
        return 1;
    }

    if (rp2350_periph_write(d, addr, val)) return 1;

    return 0;
}

void rp2350_device_reset(rp2350_device_t *d) {
    uint32_t mask = d->rp2350_gpio_external_mask, levels = d->rp2350_gpio_external_levels;
    uint8_t rv_mode = d->is_riscv_mode;
    uint32_t archsel = d->rp2350_archsel;
    /* ROM and its loaded flag survive a peripheral reset. */
    memset(d, 0, offsetof(rp2350_device_t, rp2350_rom));
    memset(d->rp2350_bootram, 0, sizeof(*d) - offsetof(rp2350_device_t, rp2350_bootram));
    d->rp2350_gpio_external_mask = mask;
    d->rp2350_gpio_external_levels = levels;
    d->is_riscv_mode = rv_mode;
    d->rp2350_archsel = archsel;
    d->rp2350_mtimecmp[0] = UINT64_MAX;
    d->rp2350_mtimecmp[1] = UINT64_MAX;
    rp2350_store32(d->rp2350_bootram, 0x3f8, 0x434f5254u);
    rp2350_store32(d->rp2350_bootram, 0x3fc, 0x45584d55u);
    d->rp2350_bootlocks = 0xffu;
    for (unsigned pin = 0; pin < 30; ++pin) {
        d->rp2350_gpio_ctrl[pin] = 0x1fu;
        d->rp2350_gpio_pad[pin] = 0x116u;
    }
    d->rp2350_reset = 0x1fffffffu & ~((1u << 7) | (1u << 10));
    rp2350_periph_reset_all(&d->periph);
    rp2350_usb_reset(d);
    for (unsigned pio = 0; pio < 3; ++pio) rp2350_pio_reset(&d->rp2350_pio[pio]);
    rp2350_dma_reset(d);
    d->rp2350_resus_ctrl = 0xffu;
    for (unsigned clock = 0; clock < 6; ++clock) d->rp2350_clocks[clock][1] = 0x10000u;
    d->rp2350_watchdog_ctrl = 0x07000000u;
    for (unsigned pll = 0; pll < 2; ++pll) {
        d->rp2350_pll[pll][0] = 1;
        d->rp2350_pll[pll][1] = 0x2du;
        d->rp2350_pll[pll][3] = 0x77000u;
    }
}
static emu_result_t device_access(void *context, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    rp2350_device_t *d = context;
    if (!d || !value || core > 1 || address > UINT32_MAX || op == EMU_FETCH) return EMU_INVALID;
    uint32_t addr = (uint32_t)address;
    if (addr >= 0x50100000u && addr - 0x50100000u < sizeof(d->rp2350_usb_dpram) && !(d->rp2350_reset & (1u << 28)) &&
        (width == 1 || width == 2 || width == 4) && width <= sizeof(d->rp2350_usb_dpram) - (addr - 0x50100000u)) {
        uint8_t *p = d->rp2350_usb_dpram + (addr - 0x50100000u);
        if (op == EMU_WRITE)
            for (unsigned i = 0; i < width; ++i) p[i] = (uint8_t)(*value >> (8 * i));
        else if (op == EMU_READ) {
            *value = 0;
            for (unsigned i = 0; i < width; ++i) *value |= (uint64_t)p[i] << (8 * i);
        } else
            return EMU_INVALID;
        return EMU_OK;
    }
    if (width != 4) return EMU_UNSUPPORTED;
    uint32_t result = 0;
    if (op == EMU_READ && rp2350_register_read(d, core, d->clock_now, addr, &result)) {
        *value = result;
        return EMU_OK;
    }
    if (op == EMU_WRITE) d->irq_valid = 0;
    if (op == EMU_WRITE && rp2350_register_write(d, core, d->clock_now, addr, (uint32_t)*value)) return EMU_OK;
    return EMU_UNSUPPORTED;
}
static emu_result_t dma_access(void *context, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    const emu_bus_t *bus = context;
    if (!bus->direct || !bus->direct(bus->context, address, width, op == EMU_WRITE)) return EMU_FAULT;
    (void)core;
    return bus->access(bus->context, UINT32_MAX, op, address, width, value);
}
static void device_advance(void *context, const emu_bus_t *bus, uint64_t ticks) {
    rp2350_device_t *d = context;
    d->clock_now += ticks;
    if (d->core1_power_pending && bus->core_power) {
        if (bus->core_power(bus->context, 1, !d->core1_off) == EMU_OK) d->core1_power_pending = 0;
    }
    if (rp2350_timed_active(d)) {
        d->irq_valid = 0;
        rp2350_advance_timers(d, ticks);
    }
    if (!d->rp2350_watchdog_pending &&
        (d->rp2350_dma_busy || ((d->rp2350_pio[0].control | d->rp2350_pio[1].control | d->rp2350_pio[2].control) & 15u))) {
        emu_bus_t memory_bus = {.context = (void *)bus, .access = dma_access};
        rp2350_io_fault_t fault = {0};
        if (rp2350_advance_io(d, ticks, &memory_bus, &fault)) {
            d->io_fault_pending = 1;
            d->io_fault_kind = fault.kind;
            d->io_fault_address = fault.address;
            d->io_fault_width = fault.width;
            d->io_fault_value = fault.value;
        }
    }
}
static void device_reset(void *context) { rp2350_device_reset(context); }
static void device_prepare_core(void *context, const emu_bus_t *bus, uint32_t core) {
    rp2350_device_t *d = context;
    if (!bus->interrupt || core > 1) return;
    uint64_t lines = rp2350_cached_interrupt_lines(d, core);
    if (!d->is_riscv_mode) {
        for (unsigned source = 0; lines; ++source, lines >>= 1)
            if (lines & 1u) bus->interrupt(bus->context, core, source, 1);
        return;
    }
    uint64_t changed = lines ^ d->prev_irq_lines[core];
    for (unsigned source = 0; changed; ++source, changed >>= 1) {
        if (changed & 1u) bus->interrupt(bus->context, core, source, (int)((lines >> source) & 1u));
    }
    d->prev_irq_lines[core] = lines;
    uint8_t mtip = (d->rp2350_mtime >= d->rp2350_mtimecmp[core]) ? 1u : 0u;
    if (mtip != d->prev_mtip[core]) {
        d->prev_mtip[core] = mtip;
        bus->interrupt(bus->context, core, EMU_RISCV_IRQ_MTIP, mtip);
    }
    uint8_t msip = (uint8_t)((d->rp2350_riscv_softirq >> core) & 1u);
    if (msip != d->prev_msip[core]) {
        d->prev_msip[core] = msip;
        bus->interrupt(bus->context, core, EMU_RISCV_IRQ_MSIP, msip);
    }
}
const emu_device_ops_t rp2350_device_ops = {.access = device_access,
                                            .reset = device_reset,
                                            .save = sio_save,
                                            .restore = sio_restore,
                                            .advance_bus = device_advance,
                                            .prepare_core = device_prepare_core};
