#include "cortex_emu_internal.h"

/* bxCAN internal loopback. No external bus or implicit acknowledgment in normal mode. */
void emu_can_reset(cortex_emu_t *emu) {
    emu->can = (bxcan_t){.mcr = 0x10002, .msr = 0x40a, .tsr = 0x1c000000, .btr = 0x01230000, .fmr = 0x2a1c0e01};
}

static int enabled(const cortex_emu_t *emu) {
    return emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (emu->rcc_apb1enr & (1u << 25)) && !(emu->rcc_apb1rstr & (1u << 25));
}

static void interrupts(cortex_emu_t *emu) {
    bxcan_t *c = &emu->can;
    if ((c->ier & 1u) && (c->tsr & 0x10101u)) emu_set_pending_exception(emu, 16 + 19);
    for (unsigned f = 0; f < 2; f++) {
        unsigned mask = c->ier >> (1 + 3 * f);
        unsigned flags = (c->status[f] & 3u ? 1u : 0u) | ((c->status[f] >> 2) & 6u);
        if (mask & flags) emu_set_pending_exception(emu, 16 + 20 + f);
    }
}

static void receive(bxcan_t *c, const uint32_t *frame) {
    if (c->fmr & 1u) return;
    unsigned index[2] = {0};
    for (unsigned bank = 0; bank < 14; bank++) {
        unsigned bit = 1u << bank, fifo = (c->fifo >> bank) & 1u;
        if (!(c->active & c->scale & bit)) continue;
        const uint32_t *filter = c->filter[bank];
        uint32_t id = frame[0] & ~1u;
        unsigned match = index[fifo];
        if (c->list & bit) {
            index[fifo] += 2;
            if (id != filter[0]) {
                if (id != filter[1]) continue;
                ++match;
            }
        } else {
            index[fifo]++;
            if ((id ^ filter[0]) & filter[1]) continue;
        }
        unsigned slot = c->status[fifo] & 3u;
        if (slot == 3) {
            c->status[fifo] |= 0x10u;
            if (c->mcr & 8u) return;
            slot = 2;
        } else {
            ++c->status[fifo];
            if (slot == 2) c->status[fifo] |= 8u;
        }
        uint32_t *rx = c->rx[fifo][slot];
        rx[0] = id;
        rx[1] = (match << 8) | (frame[1] & 15u);
        rx[2] = frame[2];
        rx[3] = frame[3];
        return;
    }
}

static unsigned bit_cycles(const cortex_emu_t *emu) {
    uint32_t btr = emu->can.btr;
    unsigned ppre = (emu->rcc_cfgr >> 8) & 7u;
    unsigned divider = ppre < 4u ? 1u : 1u << (ppre - 3u);
    unsigned quanta = 3u + ((btr >> 16) & 15u) + ((btr >> 20) & 7u);
    return quanta * (1u + (btr & 1023u)) * divider;
}

/* Count stuffed bits through the CRC sequence. CRC-15/CAN excludes stuff bits. */
typedef struct {
    unsigned last, run, crc, bits;
} can_stream_t;

static void append_bits(can_stream_t *stream, uint32_t data, unsigned width) {
    while (width) {
        unsigned bit = (data >> --width) & 1u;
        unsigned feedback = bit ^ (stream->crc >> 14);
        stream->crc = ((stream->crc << 1) & 0x7fffu) ^ (feedback ? 0x4599u : 0u);
        stream->bits++;
        stream->run = stream->last == bit ? stream->run + 1u : 1u;
        stream->last = bit;
        if (stream->run == 5u) {
            stream->bits++;
            stream->run = 1u;
            stream->last ^= 1u;
        }
    }
}

static unsigned frame_bits(const uint32_t *tx) {
    can_stream_t stream = {0};
    unsigned id = tx[0], dlc = tx[1] & 15u;
    append_bits(&stream, 0, 1);
    append_bits(&stream, id >> 21, 11);
    if (id & 4u) {
        append_bits(&stream, 3, 2); /* SRR, IDE */
        append_bits(&stream, id >> 3, 18);
    }
    append_bits(&stream, id >> 1, 1); /* RTR */
    append_bits(&stream, 0, 2);
    append_bits(&stream, dlc, 4);
    if (!(id & 2u))
        for (unsigned i = 0; i < dlc && i < 8; ++i) append_bits(&stream, tx[2 + i / 4] >> (8 * (i % 4)), 8);
    append_bits(&stream, stream.crc, 15);
    return stream.bits + 13u; /* CRC delimiter, ACK, EOF and intermission */
}

static void start(cortex_emu_t *emu) {
    bxcan_t *c = &emu->can;
    if (c->remaining || (c->mcr & 3u) || !(c->btr & (1u << 30))) return;
    for (unsigned i = 0; i < 3; i++) {
        uint32_t *tx = c->tx[i];
        if (!(tx[0] & 1u)) continue;
        c->mailbox = i;
        c->remaining = frame_bits(tx) * bit_cycles(emu);
        return;
    }
}

void emu_can_tick(cortex_emu_t *emu, uint32_t cycles) {
    bxcan_t *c = &emu->can;
    if (!enabled(emu)) return;
    while (c->remaining && cycles >= c->remaining) {
        cycles -= c->remaining;
        c->remaining = 0;
        if (c->msr & 1u) {
            c->msr &= ~0x401u;
            start(emu);
            continue;
        }
        unsigned i = c->mailbox;
        c->tx[i][0] &= ~1u;
        c->tsr |= (1u << (26 + i)) | (3u << (8 * i));
        receive(c, c->tx[i]);
        interrupts(emu);
        start(emu);
    }
    if (c->remaining) c->remaining -= cycles;
}

uint32_t emu_can_read(cortex_emu_t *emu, emu_reg_offset_t reg) {
    if (!enabled(emu) || (reg & 0x03u)) return 0;
    bxcan_t *c = &emu->can;
    if (reg >= 0x180 && reg < 0x1b0) return c->tx[(reg - 0x180) / 16][reg / 4 % 4];
    if (reg >= 0x1b0 && reg < 0x1d0) return c->rx[(reg - 0x1b0) / 16][0][reg / 4 % 4];
    if (reg >= 0x240 && reg < 0x2b0) return c->filter[(reg - 0x240) / 8][reg / 4 % 2];
    switch (reg) {
        case 0x00: return c->mcr;
        case 0x04: return c->msr;
        case 0x08: return c->tsr;
        case 0x0c: return c->status[0];
        case 0x10: return c->status[1];
        case 0x14: return c->ier;
        case 0x1c: return c->btr;
        case 0x200: return c->fmr;
        case 0x204: return c->list;
        case 0x20c: return c->scale;
        case 0x214: return c->fifo;
        case 0x21c: return c->active;
        default: return 0;
    }
}

void emu_can_write(cortex_emu_t *emu, emu_reg_offset_t reg, uint32_t value) {
    if (!enabled(emu) || (reg & 0x03u)) return;
    bxcan_t *c = &emu->can;
    if (reg >= 0x180 && reg < 0x1b0) {
        unsigned i = (reg - 0x180) / 16;
        if (c->tx[i][0] & 1u) return;
        c->tx[i][reg / 4 % 4] = value;
        if (c->tx[i][0] & 1u) {
            c->tsr &= ~(1u << (26 + i));
            start(emu);
        }
        return;
    }
    if (reg >= 0x204 && !(c->fmr & 1u)) return;
    if (reg >= 0x240 && reg < 0x2b0) c->filter[(reg - 0x240) / 8][reg / 4 % 2] = value;
    switch (reg) {
        case 0x00:
            if (value & 0x8000u) {
                emu_can_reset(emu);
                return;
            }
            c->mcr = value & 0x100ffu;
            if (value & 3u) {
                c->remaining = 0;
                c->msr = (c->msr & ~3u) | (value & 3u);
            } else if ((c->msr & 1u) && (c->btr & (1u << 30))) {
                /* Synchronize on eleven recessive bits before dispatching queued frames. */
                c->remaining = 11u * bit_cycles(emu);
            } else {
                c->msr &= ~3u;
            }
            start(emu);
            break;
        case 0x04: c->msr &= ~(value & 0x1cu); break;
        case 0x08:
            for (unsigned i = 0; i < 3; ++i) {
                if (value & (1u << (8 * i))) c->tsr &= ~(15u << (8 * i));
                if ((value & (0x80u << (8 * i))) && (c->tx[i][0] & 1u)) {
                    c->tx[i][0] &= ~1u;
                    c->tsr |= (1u << (26 + i)) | (1u << (8 * i));
                    if (!(c->msr & 1u) && c->mailbox == i) c->remaining = 0;
                }
            }
            start(emu);
            break;
        case 0x0c:
        case 0x10: {
            unsigned f = reg == 0x10;
            c->status[f] &= ~(value & 0x18u);
            unsigned count = c->status[f] & 3u;
            if (count && (value & 0x20u)) {
                for (unsigned i = 1; i < count; ++i)
                    for (unsigned word = 0; word < 4; ++word) c->rx[f][i - 1][word] = c->rx[f][i][word];
                c->status[f] = (c->status[f] - 1u) & ~8u;
            }
            break;
        }
        case 0x14: c->ier = value; interrupts(emu); break;
        case 0x1c: if (c->msr & 1u) c->btr = value; break;
        case 0x200: c->fmr = value; break;
        case 0x204: c->list = value & 0x3fffu; break;
        case 0x20c: c->scale = value & 0x3fffu; break;
        case 0x214: c->fifo = value & 0x3fffu; break;
        case 0x21c: c->active = value & 0x3fffu; break;
    }
}
