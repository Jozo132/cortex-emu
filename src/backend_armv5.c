/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include <stdbool.h>
#include <stdlib.h>
#include <string.h>

enum { T = 0x20, C = 0x20000000, Z = 0x40000000, V = 0x10000000 };
#define N UINT32_C(0x80000000)

typedef struct {
    uint32_t r[16], cpsr, cp15_control;
    emu_armv5_read_state timing;
    uint32_t bank[6][2], fiq[5], spsr[6];
    bool fault, irq, fiq_line, waiting;
} arm_state;

static int bank_index(unsigned mode) {
    switch (mode & 31) {
        case 0x10:
        case 0x1f: return 0;
        case 0x11: return 1;
        case 0x12: return 2;
        case 0x13: return 3;
        case 0x17: return 4;
        case 0x1b: return 5;
        default: return -1;
    }
}

static bool switch_mode(arm_state *s, uint32_t next) {
    int from = bank_index(s->cpsr), to = bank_index(next);
    if (to < 0 || from < 0) return false;
    if (from != to) {
        memcpy(s->bank[from], s->r + 13, sizeof s->bank[from]);
        memcpy(s->r + 13, s->bank[to], sizeof s->bank[to]);
        if (from == 1 || to == 1) {
            for (unsigned i = 0; i < 5; ++i) {
                uint32_t old = s->r[8 + i];
                s->r[8 + i] = s->fiq[i];
                s->fiq[i] = old;
            }
        }
    }
    s->cpsr = (s->cpsr & ~0xffu) | (next & 0xffu);
    return true;
}

typedef struct {
    const emu_bus_t *bus;
    uint32_t core;
    emu_armv5_read_cost read_cost;
    unsigned scenario;
    arm_state s;
} arm_cpu;

static const char *names[] = {"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7", "r8", "r9", "r10", "r11", "r12", "sp", "lr", "pc", "cpsr"};

static bool condition(uint32_t psr, unsigned cond) {
    bool n = psr & N, z = psr & Z, c = psr & C, v = psr & V;
    bool pass;
    switch (cond >> 1) {
        case 0: pass = z; break;
        case 1: pass = c; break;
        case 2: pass = n; break;
        case 3: pass = v; break;
        case 4: pass = c && !z; break;
        case 5: pass = n == v; break;
        case 6: pass = !z && n == v; break;
        default: pass = true;
    }
    return pass != (bool)(cond & 1);
}

static uint32_t operand(const arm_state *s, unsigned index) { return index == 15 ? s->r[15] + ((s->cpsr & T) ? 4 : 8) : s->r[index]; }

static uint32_t shift(uint32_t value, unsigned kind, unsigned amount, bool *carry) {
    if (!amount && kind == 0) return value;
    if (!amount && kind == 3) {
        uint32_t result = (value >> 1) | (*carry ? N : 0);
        *carry = value & 1;
        return result;
    }
    if (!amount) amount = 32;
    if (kind == 0) {
        *carry = (value >> (32 - amount)) & 1;
        return value << amount;
    }
    if (kind == 1) {
        *carry = (value >> (amount - 1)) & 1;
        return amount == 32 ? 0 : value >> amount;
    }
    if (kind == 2) {
        *carry = (value >> (amount - 1)) & 1;
        return (uint32_t)((int32_t)value >> (amount == 32 ? 31 : amount));
    }
    *carry = (value >> (amount - 1)) & 1;
    return (value >> amount) | (value << (32 - amount));
}

static uint32_t register_shift(uint32_t value, unsigned kind, uint32_t reg, bool *carry) {
    unsigned count = reg & 255;
    if (!count) return value;
    if (kind == 3) {
        count %= 32;
        if (!count) {
            *carry = value & N;
            return value;
        }
    } else if (count >= 32) {
        if (kind == 2) return shift(value, kind, 0, carry);
        *carry = count == 32 && (value & (kind == 0 ? 1u : N));
        return 0;
    }
    return shift(value, kind, count, carry);
}

static bool alu(arm_state *s, unsigned op, unsigned rd, uint32_t a, uint32_t b, bool set, bool carry) {
    uint32_t value;
    bool overflow = s->cpsr & V;
    switch (op) {
        case 0:
        case 8: value = a & b; break;
        case 1:
        case 9: value = a ^ b; break;
        case 3:
        case 7: {
            uint32_t tmp = a;
            a = b;
            b = tmp;
            op = op == 3 ? 2 : 6;
        }
        // fall through
        case 2:
        case 6:
        case 10:
            value = a - b - (op == 6 && !(s->cpsr & C));
            carry = a > b || (a == b && (op != 6 || (s->cpsr & C)));
            overflow = ((a ^ b) & (a ^ value) & N) != 0;
            break;
        case 4:
        case 5:
        case 11:
            value = a + b + (op == 5 && (s->cpsr & C));
            carry = value < a || (value == a && (b || (op == 5 && (s->cpsr & C))));
            overflow = (~(a ^ b) & (a ^ value) & N) != 0;
            break;
        case 12: value = a | b; break;
        case 13: value = b; break;
        case 14: value = a & ~b; break;
        case 15: value = ~b; break;
        default: return false;
    }
    if (op < 8 || op > 11) {
        if (rd == 15) return false;
        s->r[rd] = value;
    } else if (!set)
        return false;
    if (set) {
        s->cpsr = (s->cpsr & 0x0fffffffu) | (value & N) | (value ? 0u : Z) | (carry ? C : 0u) | (overflow ? V : 0u);
    }
    return true;
}

void emu_armv5_set_read_cost(void *state, emu_armv5_read_cost cost, unsigned scenario) {
    arm_cpu *cpu = state;
    cpu->read_cost = cost;
    cpu->scenario = scenario;
    cpu->s.timing = (emu_armv5_read_state){0};
}

static bool transfer(arm_cpu *cpu, emu_execution_event_t *e, uint32_t addr, unsigned rd, unsigned width, bool load) {
    if (rd == 15 && (!load || width != 4)) return false;
    uint64_t value = cpu->s.r[rd];
    e->insn_class = load ? EMU_INSN_LOAD : EMU_INSN_STORE;
    e->mem_ops = 1;
    e->cycles = load ? 3 : 2;
    e->flags |= EMU_INSN_FLAG_MEMORY;
    if (rd == 15) {
        e->insn_class = EMU_INSN_INDIRECT_BRANCH;
        e->flags |= EMU_INSN_FLAG_INDIRECT;
        e->cycles += 2;
    }
    if (!cpu->bus) return true;
    if (addr & (width - 1)) return false;
    if (cpu->bus->access(cpu->bus->context, cpu->core, load ? EMU_READ : EMU_WRITE, addr, width, &value) != EMU_OK) return false;
    if (cpu->bus->direct && !cpu->bus->direct(cpu->bus->context, addr, width, !load)) e->flags |= EMU_INSN_FLAG_MMIO;
    if (rd == 15) {
        cpu->s.cpsr = (cpu->s.cpsr & ~T) | (value & 1 ? T : 0);
        e->next_address = value & (value & 1 ? ~1u : ~3u);
    } else if (load) cpu->s.r[rd] = (uint32_t)value;
    return true;
}

static bool exchange(arm_state *s, emu_execution_event_t *e, unsigned rm) {
    uint32_t target = operand(s, rm);
    s->cpsr = (s->cpsr & ~T) | (target & 1 ? T : 0);
    e->next_address = target & (target & 1 ? ~1u : ~3u);
    e->insn_class = rm == 14 ? EMU_INSN_RETURN : EMU_INSN_INDIRECT_BRANCH;
    e->flags |= EMU_INSN_FLAG_INDIRECT;
    e->cycles = 3;
    return true;
}

static bool call_register(arm_cpu *cpu, emu_execution_event_t *e, unsigned rm) {
    if (rm == 15) return false;
    arm_state *s = &cpu->s;
    uint32_t link = (uint32_t)e->next_address | !!(s->cpsr & T);
    exchange(s, e, rm);
    s->r[14] = link;
    e->insn_class = EMU_INSN_INDIRECT_CALL;
    return true;
}

static bool multiple(arm_cpu *cpu, emu_execution_event_t *e, unsigned base, unsigned list, bool load, bool up, bool before,
                     bool writeback, bool user) {
    if (user && (writeback || (list & 0x8000) || bank_index(cpu->s.cpsr) <= 0)) return false;
    if (!list || base == 15 || (!load && (list & 0x8000))) return false;
    if (writeback && (list & (1u << base)) && (load || (list & ((1u << base) - 1)))) return false;
    arm_state *s = &cpu->s;
    unsigned n = 0;
    for (unsigned i = 0; i < 16; ++i) n += (list >> i) & 1;
    uint32_t address = s->r[base];
    if (address & 3) return false;
    uint32_t end = up ? address + 4 * n : address - 4 * n;
    if (!up) address = end;
    if (before == up) address += 4;
    e->flags |= EMU_INSN_FLAG_MEMORY;
    e->mem_ops = n;
    e->cycles = n + (load ? 2 : 1);
    e->insn_class = load ? EMU_INSN_LOAD_MULTI : EMU_INSN_STORE_MULTI;
    if (list & 0x8000) {
        e->insn_class = base == 13 ? EMU_INSN_RETURN : EMU_INSN_INDIRECT_BRANCH;
        e->flags |= EMU_INSN_FLAG_INDIRECT;
        e->cycles += 2;
    }
    if (!cpu->bus) return true;
    for (unsigned i = 0; i < 16; ++i) {
        if (!(list & (1u << i))) continue;
        uint32_t *reg = &s->r[i];
        if (user && i >= 13) reg = &s->bank[0][i - 13];
        else if (user && i >= 8 && bank_index(s->cpsr) == 1) reg = &s->fiq[i - 8];
        uint64_t value = *reg;
        if (cpu->bus->access(cpu->bus->context, cpu->core, load ? EMU_READ : EMU_WRITE, address, 4, &value) != EMU_OK) return false;
        if (cpu->bus->direct && !cpu->bus->direct(cpu->bus->context, address, 4, !load)) e->flags |= EMU_INSN_FLAG_MMIO;
        if (i == 15) {
            s->cpsr = (s->cpsr & ~T) | (value & 1 ? T : 0);
            e->next_address = value & (value & 1 ? ~1u : ~3u);
        } else if (load)
            *reg = (uint32_t)value;
        address += 4;
    }
    if (writeback) s->r[base] = end;
    return true;
}

static bool enter_exception(arm_cpu *cpu, emu_execution_event_t *e, unsigned mode, uint32_t vector, uint32_t link) {
    if (!cpu->bus) return false;
    arm_state *s = &cpu->s;
    uint32_t old = s->cpsr;
    uint32_t next = (old & ~0x3fu) | mode | 0x80 | (mode == 0x11 ? 0x40 : 0);
    // Exception entry is permitted from User mode and always enters ARM state.
    if (!switch_mode(s, next)) return false;
    s->spsr[bank_index(mode)] = old;
    s->r[14] = link;
    e->next_address = vector;
    e->cycles = 3;
    e->outcome = mode == 0x13 ? EMU_EXCEPTION : EMU_INTERRUPT;
    e->insn_class = EMU_INSN_SYSTEM;
    e->exception = vector / 4;
    return true;
}

static int32_t saturate(arm_state *s, int64_t value) {
    if (value >= INT32_MIN && value <= INT32_MAX) return (int32_t)value;
    s->cpsr |= 1u << 27;
    return value < 0 ? INT32_MIN : INT32_MAX;
}

static bool arm(arm_cpu *cpu, uint32_t insn, emu_execution_event_t *e) {
    arm_state *s = &cpu->s;
    unsigned cond = insn >> 28, rd = (insn >> 12) & 15, rn = (insn >> 16) & 15, rm = insn & 15;
    if ((insn & 0xfe000000u) == 0xfa000000u) {
        s->r[14] = (uint32_t)e->next_address;
        s->cpsr |= T;
        uint32_t offset = ((insn & 0xffffff) << 2) | ((insn >> 23) & 2);
        if (insn & 0x800000) offset |= 0xfc000000u;
        e->next_address = s->r[15] + 8 + offset;
        e->insn_class = EMU_INSN_CALL;
        e->cycles = 3;
        return true;
    }
    if (cond == 15) return false;
    if (cond != 14) e->flags |= EMU_INSN_FLAG_CONDITIONAL;
    if (cpu->bus && !condition(s->cpsr, cond)) return true;
    if ((insn & 0x0fb00ff0u) == 0x01000090u) {
        if (rn == 15 || rd == 15 || rm == 15 || rn == rd || rn == rm) return false;
        unsigned width = insn & (1u << 22) ? 1 : 4;
        uint32_t addr = s->r[rn], source = s->r[rm];
        // Both accesses retire in one scheduler step. Preserve the source for Rd == Rm.
        uint32_t saved = s->r[rd];
        if (!transfer(cpu, e, addr, rd, width, true)) return false;
        uint32_t old = s->r[rd];
        s->r[rd] = source;
        bool ok = transfer(cpu, e, addr, rd, width, false);
        s->r[rd] = ok ? old : saved;
        e->mem_ops = 2;
        e->cycles = 5;
        return ok;
    }
    if ((insn & 0x0fff0fff) == 0x0e070f90) {
        // CP15 wait for interrupt. Masking prevents vector entry, not wakeup.
        if (!cpu->bus || rd == 15 || (s->cpsr & 31) == 16) return false;
        s->waiting = !s->irq && !s->fiq_line;
        return true;
    }
    if ((insn & 0x0f000000u) == 0x0f000000u)
        return enter_exception(cpu, e, 0x13, 8, (uint32_t)e->next_address);
    if ((insn & 0x0fff0ff0u) == 0x016f0f10u) {
        if (rm == 15 || rd == 15) return false;
        uint32_t value = s->r[rm];
        unsigned count = 0;
        while (count < 32 && !(value & N)) {
            ++count;
            value <<= 1;
        }
        s->r[rd] = count;
        return true;
    }
    if ((insn & 0x0f9000f0u) == 0x01000050u) {
        if (rn == 15 || rm == 15 || rd == 15) return false;
        int64_t rhs = (int32_t)s->r[rn];
        if (insn & (1u << 22)) rhs = saturate(s, 2 * rhs);
        int64_t lhs = (int32_t)s->r[rm];
        s->r[rd] = (uint32_t)saturate(s, (insn & (1u << 21)) ? lhs - rhs : lhs + rhs);
        return true;
    }
    if ((insn & 0x0f900090u) == 0x01000080u) {
        unsigned rs = (insn >> 8) & 15, kind = (insn >> 21) & 3;
        if (rn == 15 || rm == 15 || rs == 15 || rd == 15) return false;
        int32_t x = (int16_t)(s->r[rm] >> ((insn & 32) ? 16 : 0));
        int32_t y = (int16_t)(s->r[rs] >> ((insn & 64) ? 16 : 0));
        int64_t product = kind == 1 ? ((int64_t)(int32_t)s->r[rm] * y) >> 16 : x * y;
        if (kind == 2) {
            if (rn == rd || rd == rm || rn == rm) return false;
            uint64_t sum = ((uint64_t)s->r[rn] << 32 | s->r[rd]) + (uint64_t)product;
            s->r[rd] = (uint32_t)sum;
            s->r[rn] = sum >> 32;
        } else {
            if (kind == 3 || (kind == 1 && (insn & 32))) {
                if (rd) return false;
            } else {
                product += (int32_t)s->r[rd];
                if (product > INT32_MAX || product < INT32_MIN) s->cpsr |= 1u << 27;
            }
            s->r[rn] = (uint32_t)product;
        }
        e->insn_class = EMU_INSN_MUL_DIV;
        e->cycles = kind == 2 ? 3 : 2;
        return true;
    }
    bool wide = (insn & 0x0f8000f0u) == 0x00800090u;
    if (wide || (insn & 0x0fc000f0u) == 0x00000090u) {
        // Multiply encodings use Rn as the destination (high word for long forms).
        unsigned rs = (insn >> 8) & 15;
        bool accumulate = insn & (1u << 21);
        if (rn == 15 || rm == 15 || rs == 15 || rd == 15 || rn == rm ||
            (wide ? (rd == rn || rd == rm) : (!accumulate && rd != 0))) return false;
        uint64_t product = (uint64_t)s->r[rm] * s->r[rs];
        if (wide && (insn & (1u << 22)))
            product = (uint64_t)((int64_t)(int32_t)s->r[rm] * (int32_t)s->r[rs]);
        if (accumulate) {
            product += s->r[rd];
            if (wide) product += (uint64_t)s->r[rn] << 32;
        }
        if (wide) s->r[rd] = (uint32_t)product;
        s->r[rn] = wide ? (uint32_t)(product >> 32) : (uint32_t)product;
        if (insn & (1u << 20)) {
            bool zero = wide ? product == 0 : s->r[rn] == 0;
            s->cpsr = (s->cpsr & ~(N | Z)) | (s->r[rn] & N) | (zero ? Z : 0);
        }
        e->insn_class = EMU_INSN_MUL_DIV;
        e->cycles = 5 + wide + accumulate; // Functional estimate only.
        return true;
    }
    if ((insn & 0x0ffffff0u) == 0x012fff30u) return call_register(cpu, e, rm);
    if ((insn & 0x0ffffff0u) == 0x012fff10u) return exchange(s, e, rm);
    if ((insn & 0x0f000000u) == 0x0a000000u || (insn & 0x0f000000u) == 0x0b000000u) {
        bool link = insn & (1u << 24);
        if (link) s->r[14] = (uint32_t)e->next_address;
        e->next_address = s->r[15] + 8 + ((insn << 2) & 0x03ffffffu) - ((insn & 0x800000u) ? 0x04000000u : 0);
        e->insn_class = link ? EMU_INSN_CALL : cond == 14 ? EMU_INSN_BRANCH : EMU_INSN_COND_BRANCH;
        e->cycles = 3;
        return true;
    }
    if ((insn & 0x0fff0fffu) == 0x014f0000u && rd != 15) {
        int bank = bank_index(s->cpsr);
        if (bank <= 0) return false;
        s->r[rd] = s->spsr[bank];
        e->insn_class = EMU_INSN_SYSTEM;
        e->flags |= EMU_INSN_FLAG_PRIVILEGED;
        return true;
    }
    if ((insn & 0x0ff0fff0u) == 0x0160f000u && rm != 15) {
        int bank = bank_index(s->cpsr);
        if (bank <= 0) return false;
        uint32_t mask = (insn & (1u << 16) ? 0xffu : 0) | (insn & (1u << 19) ? 0xf8000000u : 0);
        s->spsr[bank] = (s->spsr[bank] & ~mask) | (s->r[rm] & mask);
        e->insn_class = EMU_INSN_SYSTEM;
        e->flags |= EMU_INSN_FLAG_PRIVILEGED;
        return true;
    }
    if ((insn & 0x0fff0fffu) == 0x010f0000u && rd != 15) {
        s->r[rd] = s->cpsr;
        e->insn_class = EMU_INSN_SYSTEM;
        return true;
    }
    if ((insn & 0x0ffffff0u) == 0x0121f000u && rm != 15) {
        uint32_t next = s->r[rm];
        if ((s->cpsr & 31) == 0x10 || ((s->cpsr ^ next) & T) || !switch_mode(s, next)) return false;
        e->insn_class = EMU_INSN_SYSTEM;
        e->flags |= EMU_INSN_FLAG_PRIVILEGED;
        return true;
    }
    if ((insn & 0x0fb0f000u) == 0x0320f000u) {
        // Immediate MSR to CPSR (R=0) or SPSR (R=1): rotated 8-bit immediate.
        unsigned rot = ((insn >> 8) & 15u) * 2u;
        uint32_t imm = insn & 0xffu;
        uint32_t val = rot ? (imm >> rot) | (imm << (32u - rot)) : imm;
        uint32_t mask = (insn & (1u << 16) ? 0xffu : 0u) | (insn & (1u << 19) ? 0xf8000000u : 0u);
        if (insn & (1u << 22)) {
            int bank = bank_index(s->cpsr);
            if (bank <= 0) return false;
            s->spsr[bank] = (s->spsr[bank] & ~mask) | (val & mask);
            e->flags |= EMU_INSN_FLAG_PRIVILEGED;
        } else {
            if ((mask & 0xffu) && (s->cpsr & 31u) == 0x10u) return false;
            uint32_t next = (s->cpsr & ~mask) | (val & mask);
            if (mask & 0xffu) {
                if (((s->cpsr ^ next) & T) || !switch_mode(s, next)) return false;
                e->flags |= EMU_INSN_FLAG_PRIVILEGED;
            }
            s->cpsr = (s->cpsr & ~0xf8000000u) | (next & 0xf8000000u);
        }
        e->insn_class = EMU_INSN_SYSTEM;
        return true;
    }
    if ((insn & 0x0fef0fffu) == 0x0e010f10u && rd != 15 && (s->cpsr & 31) != 0x10) {
        // Only the alignment-check flag has a modeled effect. Other control bits need a device model.
        if (insn & (1u << 20)) s->r[rd] = s->cp15_control;
        else if (s->r[rd] & ~2u) return false;
        else s->cp15_control = s->r[rd];
        e->insn_class = EMU_INSN_SYSTEM;
        e->flags |= EMU_INSN_FLAG_PRIVILEGED;
        return true;
    }
    if ((insn & 0x0fff0fffu) == 0x0e100f10u && rd != 15 && (s->cpsr & 31) != 0x10) {
        // ARM968E-S Main ID Register (MIDR: MRC p15, 0, Rd, c0, c0, 0).
        s->r[rd] = 0x41059681u;
        e->insn_class = EMU_INSN_SYSTEM;
        e->flags |= EMU_INSN_FLAG_PRIVILEGED;
        return true;
    }
    if ((insn & 0x0fff0fffu) == 0x0e100f50u && rd != 15 && (s->cpsr & 31) != 0x10) {
        // ARM968E-S TCM Status Register (MRC p15, 0, Rd, c0, c0, 2), silicon-calibrated value.
        s->r[rd] = 0x00280340u;
        e->insn_class = EMU_INSN_SYSTEM;
        e->flags |= EMU_INSN_FLAG_PRIVILEGED;
        return true;
    }
    if ((insn & 0x0e000000u) == 0x08000000u) {
        return multiple(cpu, e, rn, insn & 0xffff, insn & (1u << 20), insn & (1u << 23), insn & (1u << 24), insn & (1u << 21),
                        insn & (1u << 22));
    }
    bool carry = s->cpsr & C;
    uint32_t a = operand(s, rn);
    if ((insn & 0x0e000090u) == 0x00000090u) {
        unsigned kind = (insn >> 5) & 3;
        bool load = insn & (1u << 20), before = insn & (1u << 24);
        bool immediate = insn & (1u << 22), writeback = insn & (1u << 21);
        if (!kind || (!before && writeback)) return false;
        if ((!before || writeback) && (rn == rd || rn == 15)) return false;
        if (!immediate && ((insn & 0xf00) || rm == 15)) return false;
        uint32_t offset = immediate ? ((insn >> 4) & 0xf0) | rm : s->r[rm];
        uint32_t adjusted = insn & (1u << 23) ? a + offset : a - offset;
        if (!load && kind >= 2) {
            uint32_t addr = before ? adjusted : a;
            bool pair_load = kind == 2;
            if ((rd & 1) || rd >= 14 || ((!before || writeback) && rn == rd + 1) ||
                (!immediate && pair_load && (rm == rd || rm == rd + 1))) return false;
            // ARM968E-S permits word-aligned LDRD/STRD (two 32-bit transfers) when strict alignment is off.
            if (cpu->bus && (addr & 3)) return false;
            if (!transfer(cpu, e, addr, rd, 4, pair_load) || !transfer(cpu, e, addr + 4, rd + 1, 4, pair_load)) return false;
            e->mem_ops = 2;
            e->insn_class = pair_load ? EMU_INSN_LOAD_MULTI : EMU_INSN_STORE_MULTI;
            ++e->cycles;
            if (!before || writeback) s->r[rn] = adjusted;
            return true;
        }
        if (!transfer(cpu, e, before ? adjusted : a, rd, kind == 2 ? 1 : 2, load)) return false;
        if (kind == 2) s->r[rd] = (uint32_t)(int8_t)s->r[rd];
        if (kind == 3) s->r[rd] = (uint32_t)(int16_t)s->r[rd];
        if (!before || writeback) s->r[rn] = adjusted;
        return true;
    }
    if ((insn & 0x0c000000u) == 0x04000000u) {
        bool before = insn & (1u << 24), writeback = insn & (1u << 21), load = insn & (1u << 20);
        if ((!before && writeback) || ((!before || writeback) && (rn == rd || rn == 15))) return false;
        if ((insn & 0x02000010u) == 0x02000010u) return false;
        uint32_t offset = insn & 0xfff;
        if (insn & (1u << 25)) offset = shift(operand(s, rm), (insn >> 5) & 3, (insn >> 7) & 31, &carry);
        uint32_t adjusted = insn & (1u << 23) ? a + offset : a - offset;
        if (!transfer(cpu, e, before ? adjusted : a, rd, insn & (1u << 22) ? 1 : 4, load)) return false;
        if (cpu->bus && cpu->read_cost && rd != 15 && load && !(insn & (1u << 22))) {
            e->cycles = cpu->read_cost(&s->timing, cpu->scenario, (uint32_t)e->address, before ? adjusted : a, !before && adjusted == a + 4);
        }
        if (!before || writeback) s->r[rn] = adjusted;
        return true;
    }
    if (insn & 0x0c000000u) return false;
    uint32_t b;
    if (insn & (1u << 25)) {
        unsigned rotation = ((insn >> 8) & 15) * 2;
        b = insn & 255;
        if (rotation) b = shift(b, 3, rotation, &carry);
    } else {
        unsigned kind = (insn >> 5) & 3;
        if (insn & 16) {
            unsigned rs = (insn >> 8) & 15;
            if ((insn & 128) || rs == 15 || rm == 15 || rn == 15 || rd == 15) return false;
            b = register_shift(s->r[rm], kind, s->r[rs], &carry);
            e->cycles = 2;
        } else {
            b = shift(operand(s, rm), kind, (insn >> 7) & 31, &carry);
        }
    }
    unsigned op = (insn >> 21) & 15;
    if (rd == 15 && (op == 2 || op == 13)) {
        uint32_t target = op == 2 ? a - b : b;
        bool restore = insn & (1u << 20);
        e->insn_class = restore || rm == 14 ? EMU_INSN_RETURN : EMU_INSN_INDIRECT_BRANCH;
        e->flags |= EMU_INSN_FLAG_INDIRECT;
        e->cycles = 3;
        if (restore) {
            e->flags |= EMU_INSN_FLAG_PRIVILEGED;
            if (!cpu->bus) return false;
            int bank = bank_index(s->cpsr);
            if (bank <= 0) return false;
            uint32_t saved = s->spsr[bank];
            e->insn_class = EMU_INSN_EXCEPTION_RETURN;
            if (!switch_mode(s, saved)) return false;
            s->cpsr = saved;
        }
        e->next_address = target & (s->cpsr & T ? ~1u : ~3u);
        return true;
    }
    return alu(s, op, rd, a, b, insn & (1u << 20), carry);
}

static bool thumb(arm_cpu *cpu, uint16_t insn, emu_execution_event_t *e) {
    arm_state *s = &cpu->s;
    unsigned rd = insn & 7, rn = (insn >> 3) & 7, imm = insn & 255;
    bool carry = s->cpsr & C;
    if ((insn & 0xff00) == 0xdf00) return enter_exception(cpu, e, 0x13, 8, (uint32_t)e->next_address);
    if ((insn & 0xff87) == 0x4780) return call_register(cpu, e, (insn >> 3) & 15);
    if ((insn & 0xff87) == 0x4700) return exchange(s, e, (insn >> 3) & 15);
    if ((insn & 0xf800) == 0x1800) {
        unsigned rhs = (insn >> 6) & 7;
        return alu(s, insn & 0x200 ? 2 : 4, rd, s->r[rn], insn & 0x400 ? rhs : s->r[rhs], true, carry);
    }
    if ((insn & 0xe000) == 0) {
        uint32_t value = shift(s->r[rn], insn >> 11, (insn >> 6) & 31, &carry);
        return alu(s, 13, rd, 0, value, true, carry);
    }
    if ((insn & 0xfc00) == 0x4000) {
        unsigned op = (insn >> 6) & 15;
        if (op == 2 || op == 3 || op == 4 || op == 7) {
            uint32_t value = register_shift(s->r[rd], op == 7 ? 3 : op - 2, s->r[rn], &carry);
            return alu(s, 13, rd, 0, value, true, carry);
        }
        if (op == 9) return alu(s, 2, rd, 0, s->r[rn], true, carry);
        if (op == 13) {
            e->insn_class = EMU_INSN_MUL_DIV;
            e->cycles = 5;
            return alu(s, 13, rd, 0, s->r[rd] * s->r[rn], true, carry);
        }
        return alu(s, op, rd, s->r[rd], s->r[rn], true, carry);
    }
    if ((insn & 0xf000) == 0x5000) {
        unsigned op = (insn >> 9) & 7;
        if (op == 3 || op == 7) {
            unsigned width = op == 3 ? 1 : 2;
            if (!transfer(cpu, e, s->r[rn] + s->r[(insn >> 6) & 7], rd, width, true)) return false;
            s->r[rd] = width == 1 ? (uint32_t)(int8_t)s->r[rd] : (uint32_t)(int16_t)s->r[rd];
            return true;
        }
        unsigned width = (op & 3) == 0 ? 4 : (op & 3) == 1 ? 2 : 1;
        uint32_t addr = s->r[rn] + s->r[(insn >> 6) & 7];
        if (!transfer(cpu, e, addr, rd, width, op >= 4)) return false;
        if (cpu->bus && cpu->read_cost && width == 4 && op >= 4) {
            e->cycles = cpu->read_cost(&s->timing, cpu->scenario, (uint32_t)e->address, addr, false);
        }
        return true;
    }
    if ((insn & 0xf000) == 0x8000) {
        return transfer(cpu, e, s->r[rn] + 2 * ((insn >> 6) & 31), rd, 2, insn & 0x800);
    }
    if ((insn & 0xf000) == 0x9000) {
        uint32_t addr = s->r[13] + 4 * imm;
        if (!transfer(cpu, e, addr, (insn >> 8) & 7, 4, insn & 0x800)) return false;
        if (cpu->bus && cpu->read_cost && (insn & 0x800)) {
            e->cycles = cpu->read_cost(&s->timing, cpu->scenario, (uint32_t)e->address, addr, false);
        }
        return true;
    }
    if ((insn & 0xf000) == 0xa000) {
        uint32_t base = insn & 0x800 ? s->r[13] : (s->r[15] + 4) & ~3u;
        s->r[(insn >> 8) & 7] = base + 4 * imm;
        return true;
    }
    if ((insn & 0xf000) == 0xc000) {
        unsigned base = (insn >> 8) & 7;
        bool load = insn & 0x800;
        bool writeback = !load || !(imm & (1u << base));
        return multiple(cpu, e, base, imm, load, true, false, writeback, false);
    }
    if ((insn & 0xf800) == 0xf000) {
        s->r[14] = s->r[15] + 4 + ((insn & 0x7ff) << 12) - (insn & 0x400 ? 0x800000 : 0);
        return true;
    }
    if ((insn & 0xf800) == 0xf800 || (insn & 0xf801) == 0xe800) {
        if (!cpu->bus) return false;
        e->next_address = s->r[14] + 2 * (insn & 0x7ff);
        if (!(insn & 0x1000)) {
            s->cpsr &= ~T;
            e->next_address &= ~3u;
        }
        s->r[14] = (uint32_t)e->address + 3;
        e->insn_class = EMU_INSN_CALL;
        e->cycles = 3;
        return true;
    }
    if ((insn & 0xf600) == 0xb400) {
        bool pop = insn & 0x800;
        unsigned list = imm | (insn & 0x100 ? 1u << (pop ? 15 : 14) : 0);
        return multiple(cpu, e, 13, list, pop, pop, !pop, true, false);
    }
    if ((insn & 0xff00) == 0xb000) {
        uint32_t delta = (imm & 127) * 4;
        s->r[13] += imm & 128 ? -delta : delta;
        return true;
    }
    if ((insn & 0xfc00) == 0x4400 && (insn & 0x300) != 0x300) {
        rd |= (insn >> 4) & 8;
        unsigned op = (insn >> 8) & 3;
        unsigned source = (insn >> 3) & 15;
        if (rd == 15 && op != 1) {
            uint32_t target = operand(s, source);
            if (!op) target += operand(s, 15);
            e->next_address = target & ~1u;
            e->insn_class = op == 2 && source == 14 ? EMU_INSN_RETURN : EMU_INSN_INDIRECT_BRANCH;
            e->flags |= EMU_INSN_FLAG_INDIRECT;
            e->cycles = 3;
            return true;
        }
        return alu(s, op == 0 ? 4 : op == 1 ? 10 : 13, rd, operand(s, rd), operand(s, source), op == 1, carry);
    }
    if ((insn & 0xe000) == 0x2000) {
        static const uint8_t ops[] = {13, 10, 4, 2};
        rd = (insn >> 8) & 7;
        return alu(s, ops[(insn >> 11) & 3], rd, s->r[rd], imm, true, carry);
    }
    if ((insn & 0xf800) == 0x4800) {
        uint32_t addr = ((s->r[15] + 4) & ~3u) + 4 * imm;
        if (!transfer(cpu, e, addr, (insn >> 8) & 7, 4, true)) return false;
        if (cpu->bus && cpu->read_cost) {
            e->cycles = cpu->read_cost(&s->timing, cpu->scenario, (uint32_t)e->address, addr, false);
        }
        return true;
    }
    if ((insn & 0xe000) == 0x6000) {
        unsigned width = insn & 0x1000 ? 1 : 4;
        uint32_t addr = s->r[rn] + width * ((insn >> 6) & 31);
        if (!transfer(cpu, e, addr, rd, width, insn & 0x800)) return false;
        if (cpu->bus && cpu->read_cost && width == 4 && (insn & 0x800)) {
            e->cycles = cpu->read_cost(&s->timing, cpu->scenario, (uint32_t)e->address, addr, false);
        }
        return true;
    }
    if ((insn & 0xf800) == 0xe000 || ((insn & 0xf000) == 0xd000 && (insn & 0xf00) < 0xe00)) {
        bool conditional = (insn & 0xf000) == 0xd000;
        if (conditional) {
            e->flags |= EMU_INSN_FLAG_CONDITIONAL;
            if (cpu->bus && !condition(s->cpsr, (insn >> 8) & 15)) return true;
        }
        int32_t offset = conditional ? (int8_t)imm : (int32_t)(insn & 0x7ff) - (insn & 0x400 ? 2048 : 0);
        e->next_address = s->r[15] + 4 + 2 * offset;
        e->insn_class = conditional ? EMU_INSN_COND_BRANCH : EMU_INSN_BRANCH;
        e->cycles = 3;
        return true;
    }
    return false;
}

static emu_result_t interrupt(void *ptr, uint32_t source, int asserted) {
    arm_state *s = &((arm_cpu *)ptr)->s;
    if (source == EMU_ARMV5_IRQ) s->irq = asserted != 0;
    else if (source == EMU_ARMV5_FIQ) s->fiq_line = asserted != 0;
    else return EMU_INVALID;
    return EMU_OK;
}

static emu_result_t step(void *ptr, emu_execution_event_t *e) {
    arm_cpu *cpu = ptr;
    arm_state *s = &cpu->s;
    bool narrow = s->cpsr & T;
    unsigned length = narrow ? 2 : 4;
    uint32_t pc = s->r[15];
    if (s->waiting && !s->irq && !s->fiq_line) {
        *e = (emu_execution_event_t){.address = pc, .next_address = pc, .cycles = 1, .outcome = EMU_IDLE};
        return EMU_OK;
    }
    s->waiting = false;
    bool fiq = s->fiq_line && !(s->cpsr & 0x40);
    if (fiq || (s->irq && !(s->cpsr & 0x80))) {
        *e = (emu_execution_event_t){.address = pc};
        if (!enter_exception(cpu, e, fiq ? 0x11 : 0x12, fiq ? 0x1c : 0x18, pc + 4)) return EMU_FAULT;
        s->r[15] = (uint32_t)e->next_address;
        s->timing.last_load_cycles = 0;
        return EMU_OK;
    }
    uint64_t op = 0;
    *e = (emu_execution_event_t){.address = pc, .length = length, .next_address = pc + length, .cycles = 1};
    if (cpu->bus->access(cpu->bus->context, cpu->core, EMU_FETCH, pc, length, &op) != EMU_OK ||
        !(narrow ? thumb(cpu, (uint16_t)op, e) : arm(cpu, (uint32_t)op, e))) {
        s->fault = true;
        e->next_address = pc;
        e->outcome = EMU_TRAP;
        e->fault = 1;
        return EMU_OK;
    }
    if (e->insn_class != EMU_INSN_LOAD || s->timing.last_load_pc != pc) s->timing.last_load_cycles = 0;
    s->r[15] = (uint32_t)e->next_address;
    return EMU_OK;
}

static emu_result_t reset(void *ptr, uint64_t entry) {
    if (entry > UINT32_MAX || (entry & 3) == 2) return EMU_INVALID;
    arm_cpu *cpu = ptr;
    cpu->s = (arm_state){.cpsr = 0xd3 | ((entry & 1) ? T : 0)};
    cpu->s.r[15] = (uint32_t)entry & ~1u;
    return EMU_OK;
}

static emu_result_t create(const emu_cpu_config_t *cfg, const emu_bus_t *bus, uint32_t core, void **out) {
    if (cfg->model || cfg->features) return EMU_UNSUPPORTED;
    arm_cpu *cpu = calloc(1, sizeof(*cpu));
    if (!cpu) return EMU_NOMEM;
    cpu->bus = bus;
    cpu->core = core;
    *out = cpu;
    return EMU_OK;
}

static emu_state_t state(const void *ptr) {
    const arm_state *s = &((const arm_cpu *)ptr)->s;
    return s->fault ? EMU_FAULTED : s->waiting ? EMU_SLEEPING : EMU_RUNNING;
}

static uint64_t pc(const void *ptr) { return ((const arm_cpu *)ptr)->s.r[15]; }
static uint32_t count(const void *ptr) {
    (void)ptr;
    return 17;
}

static emu_result_t info(const void *ptr, uint32_t reg, emu_register_info_t *out) {
    if (reg >= count(ptr)) return EMU_INVALID;
    *out = (emu_register_info_t){names[reg], 32};
    return EMU_OK;
}

static emu_result_t read_reg(const void *ptr, uint32_t reg, uint64_t *value) {
    if (reg >= count(ptr)) return EMU_INVALID;
    const arm_state *s = &((const arm_cpu *)ptr)->s;
    *value = reg == 16 ? s->cpsr : s->r[reg];
    return EMU_OK;
}

static emu_result_t write_reg(void *ptr, uint32_t reg, uint64_t value) {
    arm_state *s = &((arm_cpu *)ptr)->s;
    if (reg >= count(ptr) || value > UINT32_MAX) return EMU_INVALID;
    if (reg == 16) {
        if ((value & 0x0fffff3f) != (s->cpsr & 0x0fffff3f)) return EMU_UNSUPPORTED;
        s->cpsr = (uint32_t)value;
    } else {
        if (reg == 15 && (value & (s->cpsr & T ? 1 : 3))) return EMU_INVALID;
        s->r[reg] = (uint32_t)value;
    }
    return EMU_OK;
}

// Decode with an isolated state and no data bus. Conditional instructions are
// classified on their executed path regardless of current flag values.
static emu_result_t decode_meta(const void *ptr, const emu_bus_t *bus, uint64_t address, emu_insn_meta_t *out) {
    const arm_cpu *cpu = ptr;
    bool narrow = cpu->s.cpsr & T;
    unsigned length = narrow ? 2 : 4;
    if (address > UINT32_MAX || (address & (length - 1))) return EMU_INVALID;
    uint64_t op = 0;
    if (bus->access(bus->context, cpu->core, EMU_FETCH, address, length, &op) != EMU_OK) return EMU_FAULT;
    if (narrow && ((uint16_t)op & 0xf800u) == 0xf000u) {
        uint64_t lo = 0;
        if (address + 2 <= UINT32_MAX &&
            bus->access(bus->context, cpu->core, EMU_FETCH, address + 2, 2, &lo) == EMU_OK &&
            (((uint16_t)lo & 0xf800u) == 0xf800u || ((uint16_t)lo & 0xf801u) == 0xe800u)) {
            int32_t hi_off = (int32_t)((op & 0x7ffu) << 12) - ((op & 0x400u) ? 0x800000 : 0);
            uint32_t target = (uint32_t)address + 4u + (uint32_t)hi_off + 2u * (uint32_t)(lo & 0x7ffu);
            if (!(lo & 0x1000u)) target &= ~3u;
            *out = (emu_insn_meta_t){.address = address,
                                     .length = 4,
                                     .next_address = address + 4,
                                     .target = target,
                                     .kind = EMU_INSN_CALL,
                                     .flags = EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_FALLS_THROUGH,
                                     .mem_ops = 0,
                                     .base_cycles = 4};
            return EMU_OK;
        }
    }
    arm_cpu shadow = {.s = {.cpsr = cpu->s.cpsr}};
    shadow.s.r[15] = (uint32_t)address;
    emu_execution_event_t e = {.next_address = address + length, .cycles = 1};
    if (!(narrow ? thumb(&shadow, (uint16_t)op, &e) : arm(&shadow, (uint32_t)op, &e))) return EMU_UNSUPPORTED;
    bool direct = e.insn_class == EMU_INSN_BRANCH || e.insn_class == EMU_INSN_COND_BRANCH || e.insn_class == EMU_INSN_CALL;
    bool fallthrough = e.insn_class != EMU_INSN_BRANCH && e.insn_class != EMU_INSN_INDIRECT_BRANCH && e.insn_class != EMU_INSN_RETURN;
    if (direct) e.flags |= EMU_INSN_FLAG_HAS_TARGET;
    if (fallthrough || (e.flags & EMU_INSN_FLAG_CONDITIONAL)) e.flags |= EMU_INSN_FLAG_FALLS_THROUGH;
    *out = (emu_insn_meta_t){.address = address,
                             .length = length,
                             .next_address = address + length,
                             .target = direct ? e.next_address : 0,
                             .kind = e.insn_class,
                             .flags = e.flags,
                             .mem_ops = e.mem_ops,
                             .base_cycles = e.insn_class == EMU_INSN_COND_BRANCH ? 1 : e.cycles};
    return EMU_OK;
}

const emu_cpu_backend_t *emu_armv5_backend(void) {
    static const emu_cpu_backend_t backend = {
        .abi = EMU_BACKEND_ABI,
        .architecture = EMU_ARCH_ARMV5,
        .capabilities = EMU_CAP_INTERRUPT | EMU_CAP_REGISTERS | EMU_CAP_TRACE | EMU_CAP_BUS_WATCH | EMU_CAP_INSN_META,
        .decode_meta = decode_meta,
        .create = create,
        .destroy = free,
        .reset = reset,
        .step = step,
        .interrupt = interrupt,
        .state = state,
        .pc = pc,
        .register_count = count,
        .register_info = info,
        .register_read = read_reg,
        .register_write = write_reg,
    };
    return &backend;
}

int32_t emu_machine_add_armv5(emu_machine_t *m, uint32_t hz, uint32_t entry) {
    const emu_cpu_config_t cfg = {.architecture = EMU_ARCH_ARMV5, .clock_hz = hz};
    uint32_t id;
    emu_result_t result = emu_machine_add_cpu(m, emu_armv5_backend(), &cfg, entry, &id);
    return result == EMU_OK ? (int32_t)id : result;
}
