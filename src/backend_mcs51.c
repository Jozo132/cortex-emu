/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

enum { PSW_P = 1, PSW_OV = 4, PSW_AC = 0x40, PSW_CY = 0x80 };

typedef struct {
    uint16_t pc, dptr[2];
    uint8_t acc, b, sp, psw, auxr1, sfr_page;
    uint8_t ie, ip, iph, irq_depth, irq_levels[4], irq_sources[4];
    uint8_t ta_key_window, ta_write_window;
    uint8_t eie[2], eip[2], eiph[2];
    bool defer_irq, faulted;
} mcs51_state_t;

typedef struct {
    const emu_bus_t *bus;
    uint64_t code, data;
    uint32_t core;
    uint32_t irq_inputs, contenders;
    bool ta_key_ready, ta_write_ready;
    emu_result_t fault;
    uint16_t mem_ops;
    uint32_t stall;
    mcs51_state_t state;
} mcs51_t;

static const emu_register_info_t registers[] = {
    {"pc", 16}, {"psw", 8}, {"sp", 8}, {"b", 8},  {"acc", 8}, {"dpl", 8}, {"dph", 8}, {"r0", 8},
    {"r1", 8},  {"r2", 8},  {"r3", 8}, {"r4", 8}, {"r5", 8},  {"r6", 8},  {"r7", 8},
};

// Clock cycles from N76E003 datasheet rev 1.09, table 30-1. These are nominal core timings.
static const uint8_t clock_cycles[256] = {
    1, 3, 4, 1, 1, 4, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 5, 4, 4, 1, 1, 4, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 5, 3, 5, 1, 2, 3, 4, 4, 2, 2, 2,
    2, 2, 2, 2, 2, 5, 4, 5, 1, 2, 3, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 4, 4, 2, 3, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 3, 4, 4, 4, 2, 3,
    4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 4, 4, 2, 3, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 3, 4, 3, 3, 2, 3, 3, 3, 2, 2, 2, 2, 2, 2, 2, 2, 3,
    3, 3, 4, 4, 4, 5, 5, 3, 3, 3, 3, 3, 3, 3, 3, 3, 4, 4, 4, 2, 3, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 3, 3, 3, 1, 4, 0, 4, 4, 4, 4, 4, 4,
    4, 4, 4, 4, 3, 4, 4, 1, 4, 5, 6, 6, 4, 4, 4, 4, 4, 4, 4, 4, 4, 3, 4, 1, 1, 3, 4, 4, 2, 2, 2, 2, 2, 2, 2, 2, 3, 4, 4, 1, 1, 5, 5,
    5, 4, 4, 4, 4, 4, 4, 4, 4, 4, 3, 5, 5, 1, 3, 4, 4, 1, 1, 1, 1, 1, 1, 1, 1, 5, 4, 6, 6, 1, 2, 3, 3, 1, 1, 1, 1, 1, 1, 1, 1,
};

static const uint8_t lengths[256] = {
    1, 2, 3, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 2, 3, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 3, 2, 1, 1, 2, 2, 1, 1, 1, 1, 1,
    1, 1, 1, 1, 1, 3, 2, 1, 1, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 2, 2,
    1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 3, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 2, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2,
    2, 2, 1, 1, 3, 2, 2, 2, 2, 2, 2, 2, 2, 2, 2, 3, 2, 2, 1, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 0, 2, 2, 2, 2, 2, 2,
    2, 2, 2, 2, 2, 2, 2, 1, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 3, 2, 2, 2, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 2, 2, 1, 1, 3, 1,
    1, 2, 2, 2, 2, 2, 2, 2, 2, 1, 2, 1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2, 1, 1, 1, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1,
};

static uint8_t read_byte(mcs51_t *cpu, emu_access_t kind, uint64_t address) {
    uint64_t value = 0;
    if (kind != EMU_FETCH) ++cpu->mem_ops;
    if (cpu->fault == EMU_OK) cpu->fault = cpu->bus->access(cpu->bus->context, cpu->core, kind, address, 1, &value);
    return (uint8_t)value;
}

static void write_byte(mcs51_t *cpu, uint64_t address, uint8_t value) {
    uint64_t data = value;
    ++cpu->mem_ops;
    if (cpu->fault == EMU_OK) cpu->fault = cpu->bus->access(cpu->bus->context, cpu->core, EMU_WRITE, address, 1, &data);
}

static uint16_t *dptr(mcs51_t *cpu) { return &cpu->state.dptr[cpu->state.auxr1 & 1u]; }

static bool is_port(uint8_t address) { return address >= 0x80 && address <= 0xb0 && (address & 0x0f) == 0; }

static uint64_t sfr_address(mcs51_t *cpu, uint8_t address, bool latch) {
    return cpu->data + (latch ? EMU_MCS51_PORT_LATCH_OFFSET : EMU_MCS51_SFR_OFFSET + 128u * (cpu->state.sfr_page & 1u)) + (address & 0x7fu);
}

static uint8_t read_direct(mcs51_t *cpu, uint8_t address, bool rmw) {
    switch (address) {
        case 0x81: return cpu->state.sp;
        case 0x82: return (uint8_t)*dptr(cpu);
        case 0x83: return (uint8_t)(*dptr(cpu) >> 8);
        case 0x91: return cpu->state.sfr_page;
        case 0xa2: return cpu->state.auxr1;
        case 0x9b:
        case 0x9c: return cpu->state.eie[address - 0x9b];
        case 0xef: return cpu->state.eip[0];
        case 0xf7: return cpu->state.eiph[0];
        case 0xfe: return cpu->state.eip[1];
        case 0xff: return cpu->state.eiph[1];
        case 0xa8: return cpu->state.ie;
        case 0xb7: return cpu->state.sfr_page ? read_byte(cpu, EMU_READ, sfr_address(cpu, address, false)) : cpu->state.iph;
        case 0xb8: return cpu->state.ip;
        case 0xd0: return cpu->state.psw;
        case 0xe0: return cpu->state.acc;
        case 0xf0: return cpu->state.b;
        default: return read_byte(cpu, EMU_READ, address < 128 ? cpu->data + address : sfr_address(cpu, address, rmw && is_port(address)));
    }
}

static void write_direct(mcs51_t *cpu, uint8_t address, uint8_t value) {
    switch (address) {
        case 0x81: cpu->state.sp = value; break;
        case 0x82: *dptr(cpu) = (uint16_t)((*dptr(cpu) & 0xff00u) | value); break;
        case 0x83: *dptr(cpu) = (uint16_t)((*dptr(cpu) & 0xffu) | ((uint16_t)value << 8)); break;
        case 0x91:
            if (cpu->ta_write_ready) cpu->state.sfr_page = value & 1;
            break;
        case 0xa4:
            if (cpu->ta_write_ready) {
                write_byte(cpu, sfr_address(cpu, address, false), value);
                uint64_t cycles = 0;
                if (cpu->fault == EMU_OK && (value & 1))
                    cpu->fault =
                        cpu->bus->access(cpu->bus->context, cpu->core, EMU_READ, cpu->data + EMU_N76E003_IAP_CYCLES_OFFSET, 4, &cycles);
                cpu->stall = (uint32_t)cycles;
            }
            break;
        case 0x9f:
        case 0xa5:
        case 0xf9:
        case 0xfa:
        case 0x96:
        case 0x97:
        case 0xa3:
        case 0xaa:
        case 0xab:
            if (cpu->ta_write_ready) write_byte(cpu, sfr_address(cpu, address, false), value);
            break;
        case 0xc7:
            // Timing is measured between writes to TA and the protected register.
            if (value == 0xaa)
                cpu->state.ta_key_window = 3;
            else {
                cpu->state.ta_write_window = value == 0x55 && cpu->ta_key_ready ? 4 : 0;
                cpu->state.ta_key_window = 0;
            }
            break;
        case 0xa2:
            if (value & ~5u)
                cpu->fault = EMU_UNSUPPORTED;
            else {
                if ((cpu->state.auxr1 ^ value) & 4u) write_byte(cpu, sfr_address(cpu, address, false), value & 4);
                cpu->state.auxr1 = value;
            }
            break;
        case 0xa8:
        case 0xb7:
        case 0xb8:
            if (address == 0xb7 && cpu->state.sfr_page) {
                write_byte(cpu, sfr_address(cpu, address, false), value);
                break;
            }
            if (address == 0xa8)
                cpu->state.ie = value;
            else if (address == 0xb7)
                cpu->state.iph = value & 0x7f;
            else
                cpu->state.ip = value & 0x7f;
            cpu->state.defer_irq = true;
            break;
        case 0x9b:
        case 0x9c:
            cpu->state.eie[address - 0x9b] = address == 0x9c ? value & 7 : value;
            cpu->state.defer_irq = true;
            break;
        case 0xef:
        case 0xfe:
            cpu->state.eip[address == 0xfe] = address == 0xfe ? value & 7 : value;
            cpu->state.defer_irq = true;
            break;
        case 0xf7:
        case 0xff:
            cpu->state.eiph[address == 0xff] = address == 0xff ? value & 7 : value;
            cpu->state.defer_irq = true;
            break;
        case 0xd0: cpu->state.psw = value; break;
        case 0xe0: cpu->state.acc = value; break;
        case 0xf0: cpu->state.b = value; break;
        default: write_byte(cpu, address < 128 ? cpu->data + address : sfr_address(cpu, address, false), value); break;
    }
}

static uint8_t reg_address(const mcs51_t *cpu, unsigned index) { return (uint8_t)((cpu->state.psw & 0x18u) | index); }

static uint8_t read_reg(mcs51_t *cpu, unsigned index) { return read_byte(cpu, EMU_READ, cpu->data + reg_address(cpu, index)); }

static uint8_t bit_address(uint8_t bit) { return bit < 128 ? (uint8_t)(0x20 + (bit >> 3)) : bit & 0xf8u; }

static bool read_bit(mcs51_t *cpu, uint8_t bit, bool rmw) { return (read_direct(cpu, bit_address(bit), rmw) & (1u << (bit & 7u))) != 0; }

static void write_masked_direct(mcs51_t *cpu, uint8_t address, uint8_t value, uint8_t mask) {
    if (address != 0x88 || cpu->state.sfr_page) {
        write_direct(cpu, address, value);
        return;
    }
    // TCON run and flag bits can change independently while the instruction executes.
    uint64_t data = ((uint16_t)mask << 8) | (value & mask);
    ++cpu->mem_ops;
    if (cpu->fault == EMU_OK)
        cpu->fault = cpu->bus->access(cpu->bus->context, cpu->core, EMU_WRITE, cpu->data + EMU_MCS51_TCON_MASKED_WRITE_OFFSET, 2, &data);
}

static void write_bit(mcs51_t *cpu, uint8_t bit, bool value) {
    uint8_t address = bit_address(bit);
    uint8_t mask = (uint8_t)(1u << (bit & 7u));
    uint8_t prior = read_direct(cpu, address, true);
    write_masked_direct(cpu, address, value ? prior | mask : prior & (uint8_t)~mask, mask);
}

static void push(mcs51_t *cpu, uint8_t value) { write_byte(cpu, cpu->data + ++cpu->state.sp, value); }

static uint8_t pop(mcs51_t *cpu) { return read_byte(cpu, EMU_READ, cpu->data + cpu->state.sp--); }

static void flag(mcs51_state_t *s, uint8_t mask, bool value) { s->psw = value ? s->psw | mask : s->psw & (uint8_t)~mask; }

static void parity(mcs51_state_t *s) {
    unsigned v = s->acc;
    v ^= v >> 4;
    v ^= v >> 2;
    v ^= v >> 1;
    flag(s, PSW_P, (v & 1u) != 0);
}

static uint16_t relative(uint16_t next, uint8_t rel) { return (uint16_t)(next + (int8_t)rel); }

static uint16_t address11(uint16_t next, uint8_t op, uint8_t low) {
    return (uint16_t)((next & 0xf800u) | ((uint16_t)(op & 0xe0u) << 3) | low);
}

static uint16_t address16(uint8_t high, uint8_t low) { return (uint16_t)(((uint16_t)high << 8) | low); }

static bool supported_direct(uint8_t address) {
    if (address == 0x9f || (address >= 0xa4 && address <= 0xa7) || address == 0xae || address == 0xaf) return true;
    if (address == 0xf9 || address == 0xfa || (address >= 0xd1 && address <= 0xdf)) return true;
    if (address < 0x80 || is_port(address) || (address >= 0x88 && address <= 0x8e) || (address >= 0xb1 && address <= 0xb5) ||
        (address >= 0x92 && address <= 0x97) || (address >= 0xe1 && address <= 0xee))
        return true;
    switch (address) {
        case 0x81:
        case 0x82:
        case 0x83:
        case 0x86:
        case 0x87:
        case 0x8f:
        case 0x91:
        case 0xa2:
        case 0x9b:
        case 0x9c:
        case 0x98:
        case 0x99:
        case 0x9a:
        case 0xa9:
        case 0xa3:
        case 0xaa:
        case 0xab:
        case 0xb9:
        case 0xba:
        case 0xbb:
        case 0xbc:
        case 0xbd:
        case 0xbe:
        case 0xbf:
        case 0xc0:
        case 0xc1:
        case 0xf8:
        case 0xef:
        case 0xf7:
        case 0xfe:
        case 0xff:
        case 0xa8:
        case 0xac:
        case 0xad:
        case 0xb7:
        case 0xb8:
        case 0xc2:
        case 0xc3:
        case 0xc4:
        case 0xc5:
        case 0xc6:
        case 0xc7:
        case 0xc8:
        case 0xc9:
        case 0xca:
        case 0xcb:
        case 0xcc:
        case 0xcd:
        case 0xce:
        case 0xcf:
        case 0xed:
        case 0xee:
        case 0xf1:
        case 0xf2:
        case 0xf3:
        case 0xf4:
        case 0xf5:
        case 0xf6:
        case 0xd0:
        case 0xe0:
        case 0xf0: return true;
        default: return false;
    }
}

static bool supported_operands(uint8_t op, uint8_t first, uint8_t second) {
    if ((op >= 0x86 && op <= 0x8f) || (op >= 0xa6 && op <= 0xaf)) return supported_direct(first);
    switch (op) {
        case 0x05:
        case 0x15:
        case 0x25:
        case 0x35:
        case 0x42:
        case 0x43:
        case 0x45:
        case 0x52:
        case 0x53:
        case 0x55:
        case 0x62:
        case 0x63:
        case 0x65:
        case 0x75:
        case 0x95:
        case 0xb5:
        case 0xc0:
        case 0xc5:
        case 0xd0:
        case 0xd5:
        case 0xe5:
        case 0xf5: return supported_direct(first);
        case 0x85: return supported_direct(first) && supported_direct(second);
        case 0x10:
        case 0x20:
        case 0x30:
        case 0x72:
        case 0x82:
        case 0x92:
        case 0xa0:
        case 0xa2:
        case 0xb0:
        case 0xb2:
        case 0xc2:
        case 0xd2: return supported_direct(bit_address(first));
        default: return true;
    }
}

static uint8_t alu_operand(mcs51_t *cpu, unsigned low, uint8_t arg) {
    if (low >= 8) return read_reg(cpu, low - 8);
    if (low >= 6) return read_byte(cpu, EMU_READ, cpu->data + read_reg(cpu, low - 6));
    if (low == 5) return read_direct(cpu, arg, false);
    return arg;
}

static void add_sub(mcs51_state_t *s, uint8_t operand, bool carry, bool subtract) {
    unsigned lhs = s->acc, rhs = operand, c = carry && (s->psw & PSW_CY);
    unsigned total = subtract ? lhs - rhs - c : lhs + rhs + c;
    bool ac = subtract ? (lhs & 15u) < (rhs & 15u) + c : (lhs & 15u) + (rhs & 15u) + c > 15u;
    bool cy = subtract ? lhs < rhs + c : total > 255u;
    bool into_sign = subtract ? (lhs & 127u) < (rhs & 127u) + c : (lhs & 127u) + (rhs & 127u) + c > 127u;
    flag(s, PSW_AC, ac);
    flag(s, PSW_CY, cy);
    flag(s, PSW_OV, into_sign != cy);
    s->acc = (uint8_t)total;
}

static uint8_t logic_value(unsigned row, uint8_t left, uint8_t right) {
    if (row == 4) return left | right;
    return row == 5 ? left & right : left ^ right;
}

static uint8_t xchd(uint8_t a, uint8_t b) { return (uint8_t)((a & 0xf0u) | (b & 0x0fu)); }

static void execute(mcs51_t *cpu, uint8_t op, uint8_t x, uint8_t y) {
    mcs51_state_t *s = &cpu->state;
    unsigned row = op >> 4, low = op & 15u;
    bool carry = (s->psw & PSW_CY) != 0;
    uint8_t value, address;

    if ((op & 15u) == 1) {
        if (row & 1u) {
            push(cpu, (uint8_t)s->pc);
            push(cpu, (uint8_t)(s->pc >> 8));
        }
        s->pc = address11(s->pc, op, x);
        return;
    }
    if (low >= 4 && (row == 2 || row == 3 || row == 9)) {
        add_sub(s, alu_operand(cpu, low, x), row != 2, row == 9);
        return;
    }
    if (row >= 4 && row <= 6 && low >= 2) {
        if (low < 4) {
            uint8_t operand = low == 2 ? s->acc : y;
            write_masked_direct(cpu, x, logic_value(row, read_direct(cpu, x, true), operand), row == 5 ? (uint8_t)~operand : operand);
        } else
            s->acc = logic_value(row, s->acc, alu_operand(cpu, low, x));
        return;
    }
    if (row <= 1 && low >= 4) {
        int delta = row == 0 ? 1 : -1;
        if (low == 4)
            s->acc = (uint8_t)(s->acc + delta);
        else if (low == 5)
            write_direct(cpu, x, (uint8_t)(read_direct(cpu, x, true) + delta));
        else {
            address = low >= 8 ? reg_address(cpu, low - 8) : read_reg(cpu, low - 6);
            value = read_byte(cpu, EMU_READ, cpu->data + address);
            write_byte(cpu, cpu->data + address, (uint8_t)(value + delta));
        }
        return;
    }
    if (row == 7 && low >= 4) {
        if (low == 4)
            s->acc = x;
        else if (low == 5)
            write_direct(cpu, x, y);
        else {
            address = low >= 8 ? reg_address(cpu, low - 8) : read_reg(cpu, low - 6);
            write_byte(cpu, cpu->data + address, x);
        }
        return;
    }
    if (row == 8 && low >= 5) {
        if (low == 5)
            value = read_direct(cpu, x, false);
        else if (low < 8)
            value = read_byte(cpu, EMU_READ, cpu->data + read_reg(cpu, low - 6));
        else
            value = read_reg(cpu, low - 8);
        write_direct(cpu, low == 5 ? y : x, value);
        return;
    }
    if (row == 10 && low >= 6) {
        value = read_direct(cpu, x, false);
        address = low >= 8 ? reg_address(cpu, low - 8) : read_reg(cpu, low - 6);
        write_byte(cpu, cpu->data + address, value);
        return;
    }
    if (row == 11 && low >= 4) {
        uint8_t rhs = low == 5 ? read_direct(cpu, x, false) : x;
        uint8_t lhs = low <= 5 ? s->acc : alu_operand(cpu, low, x);
        flag(s, PSW_CY, lhs < rhs);
        if (lhs != rhs) s->pc = relative(s->pc, y);
        return;
    }
    if (row == 12 && low >= 5) {
        if (low == 5) {
            value = read_direct(cpu, x, false);
            write_direct(cpu, x, s->acc);
        } else {
            address = low >= 8 ? reg_address(cpu, low - 8) : read_reg(cpu, low - 6);
            value = read_byte(cpu, EMU_READ, cpu->data + address);
            write_byte(cpu, cpu->data + address, s->acc);
        }
        s->acc = value;
        return;
    }
    if (row == 13 && low >= 5) {
        if (low == 5) {
            value = (uint8_t)(read_direct(cpu, x, true) - 1);
            write_direct(cpu, x, value);
            if (value) s->pc = relative(s->pc, y);
        } else if (low < 8) {
            address = read_reg(cpu, low - 6);
            value = read_byte(cpu, EMU_READ, cpu->data + address);
            write_byte(cpu, cpu->data + address, xchd(value, s->acc));
            s->acc = xchd(s->acc, value);
        } else {
            address = reg_address(cpu, low - 8);
            value = (uint8_t)(read_byte(cpu, EMU_READ, cpu->data + address) - 1);
            write_byte(cpu, cpu->data + address, value);
            if (value) s->pc = relative(s->pc, x);
        }
        return;
    }
    if (row >= 14 && low >= 5) {
        if (low == 5) {
            if (row == 14)
                s->acc = read_direct(cpu, x, false);
            else
                write_direct(cpu, x, s->acc);
        } else {
            address = low >= 8 ? reg_address(cpu, low - 8) : read_reg(cpu, low - 6);
            if (row == 14)
                s->acc = read_byte(cpu, EMU_READ, cpu->data + address);
            else
                write_byte(cpu, cpu->data + address, s->acc);
        }
        return;
    }

    switch (op) {
        case 0x00: break;
        case 0x02: s->pc = address16(x, y); break;
        case 0x03: s->acc = (uint8_t)((s->acc >> 1) | (s->acc << 7)); break;
        case 0x10:
            if (read_bit(cpu, x, true)) {
                write_bit(cpu, x, false);
                s->pc = relative(s->pc, y);
            }
            break;
        case 0x12:
            push(cpu, (uint8_t)s->pc);
            push(cpu, (uint8_t)(s->pc >> 8));
            s->pc = address16(x, y);
            break;
        case 0x13:
            flag(s, PSW_CY, s->acc & 1u);
            s->acc = (uint8_t)((s->acc >> 1) | ((unsigned)carry << 7));
            break;
        case 0x20:
            if (read_bit(cpu, x, false)) s->pc = relative(s->pc, y);
            break;
        case 0x22:
        case 0x32:
            value = pop(cpu);
            s->pc = address16(value, pop(cpu));
            if (op == 0x32) {
                if (s->irq_depth) --s->irq_depth;
                s->defer_irq = true;
            }
            break;
        case 0x23: s->acc = (uint8_t)((s->acc << 1) | (s->acc >> 7)); break;
        case 0x30:
            if (!read_bit(cpu, x, false)) s->pc = relative(s->pc, y);
            break;
        case 0x33:
            flag(s, PSW_CY, s->acc & 128u);
            s->acc = (uint8_t)((s->acc << 1) | carry);
            break;
        case 0x40:
            if (carry) s->pc = relative(s->pc, x);
            break;
        case 0x50:
            if (!carry) s->pc = relative(s->pc, x);
            break;
        case 0x60:
            if (!s->acc) s->pc = relative(s->pc, x);
            break;
        case 0x70:
            if (s->acc) s->pc = relative(s->pc, x);
            break;
        case 0x72:
            value = read_bit(cpu, x, false);
            flag(s, PSW_CY, carry || value);
            break;
        case 0x73: s->pc = (uint16_t)(*dptr(cpu) + s->acc); break;
        case 0x80: s->pc = relative(s->pc, x); break;
        case 0x82:
            value = read_bit(cpu, x, false);
            flag(s, PSW_CY, carry && value);
            break;
        case 0x83: s->acc = read_byte(cpu, EMU_READ, cpu->code + (uint16_t)(s->pc + s->acc)); break;
        case 0x84:
            if (!s->b) {
                cpu->fault = EMU_UNSUPPORTED;
                break;
            }
            flag(s, PSW_CY, false);
            flag(s, PSW_OV, false);
            value = s->acc % s->b;
            s->acc /= s->b;
            s->b = value;
            break;
        case 0x90: *dptr(cpu) = address16(x, y); break;
        case 0x92: write_bit(cpu, x, carry); break;
        case 0x93: s->acc = read_byte(cpu, EMU_READ, cpu->code + (uint16_t)(*dptr(cpu) + s->acc)); break;
        case 0xa0:
            value = read_bit(cpu, x, false);
            flag(s, PSW_CY, carry || !value);
            break;
        case 0xa2: flag(s, PSW_CY, read_bit(cpu, x, false)); break;
        case 0xa3: ++*dptr(cpu); break;
        case 0xa4: {
            unsigned product = s->acc * s->b;
            s->acc = (uint8_t)product;
            s->b = (uint8_t)(product >> 8);
            flag(s, PSW_CY, false);
            flag(s, PSW_OV, s->b != 0);
            break;
        }
        case 0xb0:
            value = read_bit(cpu, x, false);
            flag(s, PSW_CY, carry && !value);
            break;
        case 0xb2: write_bit(cpu, x, !read_bit(cpu, x, true)); break;
        case 0xb3: flag(s, PSW_CY, !carry); break;
        case 0xc0: push(cpu, read_direct(cpu, x, false)); break;
        case 0xc2: write_bit(cpu, x, false); break;
        case 0xc3: flag(s, PSW_CY, false); break;
        case 0xc4: s->acc = (uint8_t)((s->acc >> 4) | (s->acc << 4)); break;
        case 0xd0:
            value = pop(cpu);
            write_direct(cpu, x, value);
            break;
        case 0xd2: write_bit(cpu, x, true); break;
        case 0xd3: flag(s, PSW_CY, true); break;
        case 0xd4: {
            unsigned adjusted = s->acc;
            if ((adjusted & 15u) > 9u || (s->psw & PSW_AC)) adjusted += 6;
            if (adjusted > 0x9fu || carry) adjusted += 0x60;
            flag(s, PSW_CY, carry || adjusted > 255u);
            s->acc = (uint8_t)adjusted;
            break;
        }
        case 0xe0: s->acc = read_byte(cpu, EMU_READ, cpu->data + EMU_MCS51_XDATA_OFFSET + *dptr(cpu)); break;
        case 0xe2:
        case 0xe3: s->acc = read_byte(cpu, EMU_READ, cpu->data + EMU_MCS51_XDATA_OFFSET + read_reg(cpu, op & 1u)); break;
        case 0xe4: s->acc = 0; break;
        case 0xf0: write_byte(cpu, cpu->data + EMU_MCS51_XDATA_OFFSET + *dptr(cpu), s->acc); break;
        case 0xf2:
        case 0xf3: write_byte(cpu, cpu->data + EMU_MCS51_XDATA_OFFSET + read_reg(cpu, op & 1u), s->acc); break;
        case 0xf4: s->acc = (uint8_t)~s->acc; break;
        default: cpu->fault = EMU_UNSUPPORTED; break;
    }
}

static emu_result_t describe(uint16_t pc, const uint8_t bytes[3], emu_insn_meta_t *meta) {
    uint8_t op = bytes[0], x = bytes[1], y = bytes[2], n = lengths[op];
    if (!n || !supported_operands(op, x, y)) return EMU_UNSUPPORTED;
    uint16_t next = (uint16_t)(pc + n), target = 0;
    unsigned kind = EMU_INSN_ALU, flags = EMU_INSN_FLAG_FALLS_THROUGH, memory = 0;
    if ((op & 0x0fu) == 1 || op == 0x02 || op == 0x12 || op == 0x80) {
        bool call = (op & 0x10u) != 0;
        kind = call ? EMU_INSN_CALL : EMU_INSN_BRANCH;
        flags = EMU_INSN_FLAG_HAS_TARGET | (call ? EMU_INSN_FLAG_FALLS_THROUGH : 0);
        target = (op & 0x0fu) == 1 ? address11(next, op, x) : op == 0x80 ? relative(next, x) : address16(x, y);
        memory = call ? 2 : 0;
    } else if (op == 0x10 || op == 0x20 || op == 0x30 || op == 0x40 || op == 0x50 || op == 0x60 || op == 0x70 ||
               (op >= 0xb4 && op <= 0xbf) || (op >= 0xd5 && op != 0xd6 && op <= 0xdf && op != 0xd7)) {
        kind = EMU_INSN_COND_BRANCH;
        flags |= EMU_INSN_FLAG_CONDITIONAL | EMU_INSN_FLAG_HAS_TARGET;
        target = relative(next, n == 3 ? y : x);
        memory = (op == 0x10 || op == 0xd5) ? 2 : op == 0x20 || op == 0x30 || op == 0xb5 || op >= 0xb6 ? 1 : 0;
    } else if (op == 0x22 || op == 0x32) {
        kind = op == 0x22 ? EMU_INSN_RETURN : EMU_INSN_EXCEPTION_RETURN;
        flags = EMU_INSN_FLAG_INDIRECT;
        memory = 2;
    } else if (op == 0x73) {
        kind = EMU_INSN_INDIRECT_BRANCH;
        flags = EMU_INSN_FLAG_INDIRECT;
    } else if (op == 0x84 || op == 0xa4) {
        kind = EMU_INSN_MUL_DIV;
    } else if ((op >= 0xe0 && op <= 0xe3) || op == 0x83 || op == 0x93) {
        kind = EMU_INSN_LOAD;
        memory = 1;
    } else if (op >= 0xf0 && op <= 0xf3) {
        kind = EMU_INSN_STORE;
        memory = 1;
    }
    if (memory) flags |= EMU_INSN_FLAG_MEMORY;
    *meta = (emu_insn_meta_t){pc, target, next, n, kind, flags, (uint16_t)memory, clock_cycles[op]};
    return EMU_OK;
}

static emu_result_t mcs51_reset(void *ptr, uint64_t entry) {
    mcs51_t *cpu = ptr;
    if (entry > UINT16_MAX) return EMU_INVALID;
    cpu->state = (mcs51_state_t){.pc = (uint16_t)entry, .sp = 7};
    cpu->irq_inputs = cpu->contenders = 0;
    return EMU_OK;
}

static emu_result_t mcs51_create(const emu_cpu_config_t *cfg, const emu_bus_t *bus, uint32_t core, void **out) {
    if (!cfg || !bus || !out || !bus->access || cfg->model != EMU_MCS51_MODEL_N76E003 || cfg->features) return EMU_INVALID;
    if (cfg->code_base > UINT64_MAX - UINT16_MAX || cfg->data_base > UINT64_MAX - (EMU_MCS51_XDATA_OFFSET + UINT16_MAX)) return EMU_INVALID;
    mcs51_t *cpu = calloc(1, sizeof(*cpu));
    if (!cpu) return EMU_NOMEM;
    cpu->bus = bus;
    cpu->core = core;
    cpu->code = cfg->code_base;
    cpu->data = cfg->data_base;
    *out = cpu;
    return mcs51_reset(cpu, 0);
}

enum { MCS51_IRQ_COUNT = 18 };

static emu_result_t mcs51_interrupt(void *ptr, uint32_t source, int asserted) {
    mcs51_t *cpu = ptr;
    bool contender = (source & MCS51_IRQ_CONTENDER) != 0;
    source &= ~MCS51_IRQ_CONTENDER;
    if (!source || source > MCS51_IRQ_COUNT) return EMU_UNSUPPORTED;
    uint32_t bit = 1u << (source - 1);
    cpu->contenders &= ~bit;
    cpu->irq_inputs &= ~bit;
    if (asserted) {
        if (contender)
            cpu->contenders |= bit;
        else
            cpu->irq_inputs |= bit;
    }
    return EMU_OK;
}

static void advance_timed_access(mcs51_t *cpu, unsigned cycles) {
    uint8_t key = cpu->state.ta_key_window;
    uint8_t write = cpu->state.ta_write_window;
    cpu->ta_key_ready = cycles <= key;
    cpu->ta_write_ready = cycles <= write;
    cpu->state.ta_key_window = key > cycles ? (uint8_t)(key - cycles) : 0;
    cpu->state.ta_write_window = write > cycles ? (uint8_t)(write - cycles) : 0;
}

static bool service_interrupt(mcs51_t *cpu, emu_execution_event_t *event) {
    // By natural priority, with enable/priority register bank and bit.
    static const struct {
        uint8_t source, bank, bit;
    } order[] = {
        {1, 0, 0}, {9, 0, 5},  {11, 1, 4}, {2, 0, 1}, {7, 1, 0},  {12, 0, 6}, {3, 0, 2},  {8, 1, 1},  {4, 0, 3},
        {5, 0, 4}, {15, 1, 5}, {10, 1, 6}, {6, 1, 7}, {13, 1, 2}, {14, 1, 3}, {16, 2, 0}, {17, 2, 1}, {18, 2, 2},
    };
    mcs51_state_t *s = &cpu->state;
    if (s->defer_irq || !(s->ie & 0x80) || !cpu->irq_inputs) return false;
    const uint8_t enable[] = {s->ie, s->eie[0], s->eie[1]};
    const uint8_t low[] = {s->ip, s->eip[0], s->eip[1]};
    const uint8_t high[] = {s->iph, s->eiph[0], s->eiph[1]};
    int priority = s->irq_depth ? s->irq_levels[s->irq_depth - 1] : -1;
    int active = priority;
    bool dispatch = false;
    unsigned source = 0;
    for (unsigned i = 0; i < MCS51_IRQ_COUNT; ++i) {
        unsigned bank = order[i].bank, bit = order[i].bit;
        int level = (low[bank] >> bit & 1u) + 2 * (high[bank] >> bit & 1u);
        if (!(enable[bank] & (1u << bit)) || level <= active) continue;
        unsigned request = 1u << (order[i].source - 1);
        if (cpu->irq_inputs & request) dispatch = true;
        if (((cpu->irq_inputs | cpu->contenders) & request) && level > priority) {
            source = order[i].source;
            priority = level;
        }
    }
    if (!dispatch) return false;
    // The vector instruction executes before nested dispatch. This matters
    // when the vector is a jump and a higher priority arrives during entry.
    s->defer_irq = true;
    uint16_t previous = s->pc;
    push(cpu, (uint8_t)previous);
    push(cpu, (uint8_t)(previous >> 8));
    write_byte(cpu, cpu->data + EMU_MCS51_TIMER_IRQ_ACK_OFFSET, (uint8_t)source);
    s->pc = (uint16_t)(source * 8 - 5);
    s->irq_levels[s->irq_depth] = (uint8_t)priority;
    s->irq_sources[s->irq_depth++] = (uint8_t)source;
    *event = (emu_execution_event_t){.core = cpu->core,
                                     .address = cpu->code + previous,
                                     .next_address = cpu->code + s->pc,
                                     .cycles = 4,
                                     .outcome = EMU_INTERRUPT,
                                     .exception = source,
                                     .mem_ops = 2};
    return true;
}

static emu_result_t mcs51_step(void *ptr, emu_execution_event_t *event) {
    mcs51_t *cpu = ptr;
    mcs51_state_t previous = cpu->state;
    if (previous.faulted) return EMU_FAULT;
    cpu->fault = EMU_OK;
    cpu->mem_ops = 0;
    uint64_t pcon = 0;
    uint64_t pcon_addr = cpu->data + EMU_MCS51_SFR_OFFSET + 7;
    if (cpu->bus->access(cpu->bus->context, cpu->core, EMU_READ, pcon_addr, 1, &pcon) != EMU_OK) pcon = 0;
    if (service_interrupt(cpu, event)) {
        if (pcon & 3u) {
            uint64_t wake = pcon & ~3ull;
            cpu->bus->access(cpu->bus->context, cpu->core, EMU_WRITE, pcon_addr, 1, &wake);
            if (pcon & 1u) event->cycles += 5;
        }
        advance_timed_access(cpu, (unsigned)event->cycles);
        if (cpu->fault != EMU_OK) {
            cpu->state = previous;
            cpu->state.faulted = true;
        }
        return cpu->fault;
    }
    if (cpu->fault != EMU_OK) return cpu->fault;
    if (pcon & 3u) {
        uint32_t sleep_cycles = (pcon & 2u) ? 16u : 1u;
        cpu->state.defer_irq = false;
        advance_timed_access(cpu, sleep_cycles);
        *event = (emu_execution_event_t){.core = cpu->core,
                                         .address = cpu->code + previous.pc,
                                         .next_address = cpu->code + previous.pc,
                                         .cycles = sleep_cycles,
                                         .outcome = EMU_IDLE};
        return EMU_OK;
    }
    cpu->mem_ops = 0;
    cpu->state.defer_irq = false;
    uint16_t pc = previous.pc;
    uint8_t bytes[3] = {read_byte(cpu, EMU_FETCH, cpu->code + pc), 0, 0};
    for (unsigned i = 1; i < lengths[bytes[0]]; ++i) bytes[i] = read_byte(cpu, EMU_FETCH, cpu->code + (uint16_t)(pc + i));
    if (cpu->fault != EMU_OK) return cpu->fault;
    emu_insn_meta_t meta;
    emu_result_t status = describe(pc, bytes, &meta);
    if (status != EMU_OK) return status;
    cpu->state.pc = (uint16_t)meta.next_address;
    advance_timed_access(cpu, (unsigned)meta.base_cycles);
    cpu->stall = 0;
    execute(cpu, bytes[0], bytes[1], bytes[2]);
    if (cpu->stall) advance_timed_access(cpu, cpu->stall);
    if (cpu->fault != EMU_OK) {
        cpu->state = previous;
        cpu->state.faulted = true;
        return cpu->fault;
    }
    parity(&cpu->state);
    *event = (emu_execution_event_t){.core = cpu->core,
                                     .length = meta.length,
                                     .address = cpu->code + pc,
                                     .next_address = cpu->code + cpu->state.pc,
                                     .cycles = meta.base_cycles + cpu->stall,
                                     .outcome = EMU_INSN,
                                     .insn_class = meta.kind,
                                     .exception = previous.irq_depth ? previous.irq_sources[previous.irq_depth - 1] : 0,
                                     .mem_ops = cpu->mem_ops,
                                     .flags = (uint16_t)(meta.flags | (cpu->mem_ops ? EMU_INSN_FLAG_MEMORY : 0))};
    return EMU_OK;
}

static emu_result_t mcs51_meta(const void *ptr, const emu_bus_t *bus, uint64_t address, emu_insn_meta_t *meta) {
    const mcs51_t *cpu = ptr;
    if (address < cpu->code || address - cpu->code > UINT16_MAX) return EMU_INVALID;
    uint16_t pc = (uint16_t)(address - cpu->code);
    uint8_t bytes[3] = {0};
    for (unsigned i = 0; i == 0 || i < lengths[bytes[0]]; ++i) {
        uint64_t data = 0;
        emu_result_t result = bus->access(bus->context, cpu->core, EMU_FETCH, cpu->code + (uint16_t)(pc + i), 1, &data);
        if (result != EMU_OK) return result;
        bytes[i] = (uint8_t)data;
    }
    emu_result_t result = describe(pc, bytes, meta);
    if (result == EMU_OK) {
        meta->address += cpu->code;
        meta->next_address += cpu->code;
        if (meta->flags & EMU_INSN_FLAG_HAS_TARGET) meta->target += cpu->code;
    }
    return result;
}

static emu_state_t mcs51_run_state(const void *ptr) { return ((const mcs51_t *)ptr)->state.faulted ? EMU_FAULTED : EMU_RUNNING; }

static uint64_t mcs51_pc(const void *ptr) {
    const mcs51_t *cpu = ptr;
    return cpu->code + cpu->state.pc;
}

static uint32_t mcs51_register_count(const void *ptr) { return sizeof(registers) / sizeof(registers[0]); }

static emu_result_t mcs51_register_info(const void *ptr, uint32_t i, emu_register_info_t *info) {
    if (i >= mcs51_register_count(ptr) || !info) return EMU_INVALID;
    *info = registers[i];
    return EMU_OK;
}

static emu_result_t mcs51_register_read(const void *ptr, uint32_t i, uint64_t *value) {
    const mcs51_t *cpu = ptr;
    const mcs51_state_t *s = &cpu->state;
    if (i >= mcs51_register_count(ptr) || !value) return EMU_INVALID;
    const uint64_t internal[] = {s->pc, s->psw, s->sp, s->b, s->acc, s->dptr[s->auxr1 & 1u] & 255u, s->dptr[s->auxr1 & 1u] >> 8};
    if (i < sizeof(internal) / sizeof(internal[0])) {
        *value = internal[i];
        return EMU_OK;
    }
    return cpu->bus->access(cpu->bus->context, cpu->core, EMU_READ, cpu->data + reg_address(cpu, i - 7), 1, value);
}

static emu_result_t mcs51_register_write(void *ptr, uint32_t i, uint64_t value) {
    mcs51_t *cpu = ptr;
    static const uint8_t sfrs[] = {0, 0xd0, 0x81, 0xf0, 0xe0, 0x82, 0x83};
    if (i >= mcs51_register_count(ptr) || value > (i == 0 ? UINT16_MAX : UINT8_MAX)) return EMU_INVALID;
    if (i == 0)
        cpu->state.pc = (uint16_t)value;
    else if (i < sizeof(sfrs)) {
        write_direct(cpu, sfrs[i], (uint8_t)value);
        parity(&cpu->state);
    } else
        return cpu->bus->access(cpu->bus->context, cpu->core, EMU_WRITE, cpu->data + reg_address(cpu, i - 7), 1, &value);
    return EMU_OK;
}

static emu_result_t mcs51_save(const void *ptr, void *buffer, size_t *size) {
    if (!size) return EMU_INVALID;
    const mcs51_state_t *s = &((const mcs51_t *)ptr)->state;
    const uint8_t bytes[] = {4,
                             (uint8_t)s->pc,
                             (uint8_t)(s->pc >> 8),
                             (uint8_t)s->dptr[0],
                             (uint8_t)(s->dptr[0] >> 8),
                             (uint8_t)s->dptr[1],
                             (uint8_t)(s->dptr[1] >> 8),
                             s->acc,
                             s->b,
                             s->sp,
                             s->psw,
                             s->auxr1,
                             s->sfr_page,
                             s->faulted,
                             s->ie,
                             s->ip,
                             s->iph,
                             s->irq_depth,
                             s->defer_irq,
                             s->irq_levels[0],
                             s->irq_levels[1],
                             s->irq_levels[2],
                             s->irq_levels[3],
                             s->irq_sources[0],
                             s->irq_sources[1],
                             s->irq_sources[2],
                             s->irq_sources[3],
                             s->ta_key_window,
                             s->ta_write_window,
                             s->eie[0],
                             s->eie[1],
                             s->eip[0],
                             s->eip[1],
                             s->eiph[0],
                             s->eiph[1]};
    if (buffer && *size < sizeof(bytes)) return EMU_INVALID;
    *size = sizeof(bytes);
    if (buffer) memcpy(buffer, bytes, sizeof(bytes));
    return EMU_OK;
}

static emu_result_t mcs51_restore(void *ptr, const void *buffer, size_t size) {
    const uint8_t *b = buffer;
    if (!b || !((size == 27 && b[0] == 2) || (size == 29 && b[0] == 3) || (size == 35 && b[0] == 4)) || b[12] > 1 || b[13] > 1 ||
        b[17] > 4 || b[18] > 1 || (size >= 29 && (b[27] > 3 || b[28] > 4)))
        return EMU_INVALID;
    for (unsigned i = 0; i < b[17]; ++i) {
        if (b[19 + i] > 3 || (i && b[19 + i] <= b[18 + i]) || (!b[23 + i] || b[23 + i] > MCS51_IRQ_COUNT)) return EMU_INVALID;
    }
    mcs51_t *cpu = ptr;
    cpu->state = (mcs51_state_t){.pc = address16(b[2], b[1]),
                                 .dptr = {address16(b[4], b[3]), address16(b[6], b[5])},
                                 .acc = b[7],
                                 .b = b[8],
                                 .sp = b[9],
                                 .psw = b[10],
                                 .auxr1 = b[11],
                                 .sfr_page = b[12],
                                 .faulted = b[13],
                                 .ie = b[14],
                                 .ip = b[15],
                                 .iph = b[16],
                                 .irq_depth = b[17],
                                 .defer_irq = b[18],
                                 .irq_levels = {b[19], b[20], b[21], b[22]},
                                 .irq_sources = {b[23], b[24], b[25], b[26]},
                                 .ta_key_window = size >= 29 ? b[27] : 0,
                                 .ta_write_window = size >= 29 ? b[28] : 0,
                                 .eie = {size == 35 ? b[29] : 0, size == 35 ? b[30] : 0},
                                 .eip = {size == 35 ? b[31] : 0, size == 35 ? b[32] : 0},
                                 .eiph = {size == 35 ? b[33] : 0, size == 35 ? b[34] : 0}};
    return EMU_OK;
}

const emu_cpu_backend_t *emu_mcs51_backend(void) {
    static const emu_cpu_backend_t backend = {
        .abi = EMU_BACKEND_ABI,
        .architecture = EMU_ARCH_MCS51,
        .capabilities = EMU_CAP_REGISTERS | EMU_CAP_SNAPSHOT | EMU_CAP_TRACE | EMU_CAP_BUS_WATCH | EMU_CAP_INSN_META,
        .create = mcs51_create,
        .destroy = free,
        .reset = mcs51_reset,
        .step = mcs51_step,
        .state = mcs51_run_state,
        .pc = mcs51_pc,
        .interrupt = mcs51_interrupt,
        .register_count = mcs51_register_count,
        .register_info = mcs51_register_info,
        .register_read = mcs51_register_read,
        .register_write = mcs51_register_write,
        .save = mcs51_save,
        .restore = mcs51_restore,
        .decode_meta = mcs51_meta,
    };
    return &backend;
}
