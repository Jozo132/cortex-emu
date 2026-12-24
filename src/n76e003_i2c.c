/* SPDX-License-Identifier: MIT */
#include "n76e003_i2c.h"

enum {
    ENABLE = 0x40,
    START = 0x20,
    STOP = 0x10,
    SI = 8,
    AA = 4,
};
enum {
    IDLE,
    START_RELEASE,
    START_HOLD,
    BYTE,
    BYTE_END,
    STOP_LOW,
    STOP_HIGH,
};

static unsigned half_bit(const n76e003_i2c_t *i2c) { return 2u * (i2c->clock + 1u); }

static void signal_status(n76e003_i2c_t *i2c, uint8_t code) {
    i2c->control |= SI;
    i2c->status = code;
    i2c->state = IDLE;
}

static void drive_data(n76e003_i2c_t *i2c) {
    if (i2c->bit == 8)
        i2c->sda_low = i2c->read && (i2c->control & AA);
    else
        i2c->sda_low = !i2c->read && !(i2c->data & (0x80u >> i2c->bit));
}

static int waiting_for_clock(const n76e003_i2c_t *i2c) {
    return i2c->state == START_RELEASE || i2c->state == STOP_HIGH || (i2c->state == BYTE && i2c->high);
}

void n76e003_i2c_advance(n76e003_i2c_t *i2c, uint64_t clocks, int scl, int sda) {
    while (i2c->state != IDLE) {
        if (waiting_for_clock(i2c) && !scl) return;
        if (i2c->state == START_RELEASE && !sda) return;
        if (clocks < i2c->remaining) {
            i2c->remaining -= (uint16_t)clocks;
            return;
        }
        clocks -= i2c->remaining;
        i2c->remaining = (uint16_t)half_bit(i2c);
        switch (i2c->state) {
            case START_RELEASE:
                i2c->sda_low = 1;
                i2c->state = START_HOLD;
                break;
            case START_HOLD:
                i2c->scl_low = 1;
                signal_status(i2c, i2c->master ? 0x10 : 0x08);
                i2c->master = 1;
                break;
            case BYTE:
                if (!i2c->high) {
                    i2c->high = 1;
                    i2c->scl_low = 0;
                    break;
                }
                i2c->high = 0;
                i2c->scl_low = 1;
                if (i2c->bit == 8) {
                    i2c->last = (uint8_t)sda;
                    i2c->sda_low = 0;
                    i2c->state = BYTE_END;
                    i2c->remaining = 9; // ACK sampling to SI, calibrated with divider sweeps.
                } else {
                    if (i2c->read) {
                        i2c->data = (uint8_t)((i2c->data << 1) | (sda != 0));
                    } else if (!i2c->sda_low && !sda) {
                        i2c->scl_low = i2c->master = 0;
                        signal_status(i2c, 0x38);
                        return;
                    }
                    ++i2c->bit;
                    drive_data(i2c);
                }
                break;
            case BYTE_END:
                if (i2c->status == 0x08 || i2c->status == 0x10)
                    signal_status(i2c, (i2c->data & 1 ? 0x40 : 0x18) + 8 * i2c->last);
                else if (i2c->read)
                    signal_status(i2c, i2c->control & AA ? 0x50 : 0x58);
                else
                    signal_status(i2c, 0x28 + 8 * i2c->last);
                break;
            case STOP_LOW:
                i2c->scl_low = 0;
                i2c->state = STOP_HIGH;
                break;
            case STOP_HIGH:
                i2c->sda_low = i2c->master = 0;
                i2c->control &= (uint8_t)~STOP;
                i2c->status = 0xf8;
                i2c->state = IDLE;
                break;
            default: return;
        }
    }
}

emu_result_t n76e003_i2c_access(n76e003_i2c_t *i2c, unsigned sfr, emu_access_t access, uint64_t *value) {
    if (sfr == 0xc0) {
        if (access != EMU_WRITE) {
            *value = i2c->control;
            return EMU_OK;
        }
        uint8_t old = i2c->control;
        i2c->control = (uint8_t)*value & (0x75 | (old & SI));
        if (!(i2c->control & ENABLE)) {
            i2c->state = IDLE;
            i2c->scl_low = i2c->sda_low = i2c->master = 0;
            i2c->status = 0xf8;
        } else if (i2c->state == IDLE && !(i2c->control & SI)) {
            i2c->remaining = (uint16_t)half_bit(i2c);
            if (i2c->control & STOP) {
                i2c->scl_low = i2c->sda_low = 1;
                i2c->state = STOP_LOW;
            } else if (i2c->control & START) {
                i2c->scl_low = i2c->sda_low = 0;
                if (i2c->master) i2c->remaining += 3; // Repeated START releases the previous transfer.
                i2c->state = START_RELEASE;
            } else if (i2c->master && (old & SI)) {
                i2c->read = i2c->status == 0x40 || i2c->status == 0x50;
                i2c->bit = i2c->high = 0;
                i2c->state = BYTE;
                drive_data(i2c);
            }
        }
        return EMU_OK;
    }

    uint8_t *reg = sfr == 0xc1 ? &i2c->address : sfr == 0xbc ? &i2c->data : sfr == 0xbe ? &i2c->clock : &i2c->status;
    if (access != EMU_WRITE)
        *value = *reg;
    else if (sfr != 0xbd)
        *reg = (uint8_t)*value;
    return EMU_OK;
}
