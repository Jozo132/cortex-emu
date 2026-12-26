#include "cortex_emu_internal.h"
#include "../third_party/softfloat/include/platform.h"
#include "../third_party/softfloat/include/softfloat.h"

#include <stdint.h>

static uint32_t fpu_flush32(cortex_emu_t *emu, uint32_t bits) {
    if ((emu->fpu_fpscr & (1u << 24)) && !(bits & 0x7f800000u) && (bits & 0x007fffffu)) {
        emu->fpu_fpscr |= 1u << 7;
        return bits & 0x80000000u;
    }
    return bits;
}

static void fpu_compare32(cortex_emu_t *emu, uint32_t left, uint32_t right, int signaling) {
    left = fpu_flush32(emu, left);
    right = fpu_flush32(emu, right);
    uint32_t left_magnitude = left & 0x7fffffffu, right_magnitude = right & 0x7fffffffu;
    uint32_t flags;
    if (left_magnitude > 0x7f800000u || right_magnitude > 0x7f800000u) {
        if (signaling || (left_magnitude > 0x7f800000u && !(left & 0x00400000u)) ||
            (right_magnitude > 0x7f800000u && !(right & 0x00400000u)))
            emu->fpu_fpscr |= 1u;
        flags = 0x30000000u;
    } else if (left == right || !(left_magnitude | right_magnitude)) {
        flags = 0x60000000u;
    } else {
        int less = (left ^ right) & 0x80000000u ? (left >> 31) != 0
                   : (left & 0x80000000u)       ? left_magnitude > right_magnitude
                                                : left_magnitude < right_magnitude;
        flags = less ? 0x80000000u : 0x20000000u;
    }
    emu->fpu_fpscr = (emu->fpu_fpscr & 0x0fffffffu) | flags;
}

static uint32_t fpu_arithmetic32(cortex_emu_t *emu, uint32_t operation, uint32_t left_bits, uint32_t right_bits,
                                 uint32_t accumulator_bits) {
    uint_fast8_t saved_rounding = softfloat_roundingMode;
    uint_fast8_t saved_tininess = softfloat_detectTininess;
    uint_fast8_t saved_flags = softfloat_exceptionFlags;
    static const uint_fast8_t rounding[] = {softfloat_round_near_even, softfloat_round_max, softfloat_round_min, softfloat_round_minMag};
    softfloat_roundingMode = rounding[(emu->fpu_fpscr >> 22) & 3u];
    softfloat_detectTininess = softfloat_tininess_beforeRounding;
    softfloat_exceptionFlags = 0;
    left_bits = fpu_flush32(emu, left_bits);
    right_bits = fpu_flush32(emu, right_bits);
    accumulator_bits = fpu_flush32(emu, accumulator_bits);
    float32_t left = {left_bits}, right = {right_bits}, accumulator = {accumulator_bits}, result;
    if (operation == 0u)
        result = f32_add(left, right);
    else if (operation == 1u)
        result = f32_sub(left, right);
    else if (operation == 2u)
        result = f32_mul(left, right);
    else if (operation == 3u)
        result = f32_div(left, right);
    else if (operation == 4u)
        result = f32_sqrt(left);
    else
        result = f32_mulAdd(left, right, accumulator);
    uint_fast8_t flags = softfloat_exceptionFlags;
    uint32_t bits = result.v;
    if (operation == 5u &&
        !((flags & softfloat_flag_invalid) && (((left_bits & 0x7fffffffu) == 0u && (right_bits & 0x7fffffffu) == 0x7f800000u) ||
                                               ((right_bits & 0x7fffffffu) == 0u && (left_bits & 0x7fffffffu) == 0x7f800000u)))) {
        uint32_t operands[] = {accumulator_bits, left_bits, right_bits};
        for (uint32_t signaling = 1u; signaling <= 2u; ++signaling) {
            int found = 0;
            for (uint32_t index = 0; index < 3u; ++index) {
                uint32_t value = operands[index];
                if ((value & 0x7fffffffu) > 0x7f800000u && ((value & 0x00400000u) != 0) == (signaling == 2u)) {
                    bits = value | 0x00400000u;
                    found = 1;
                    break;
                }
            }
            if (found) break;
        }
    }
    if ((emu->fpu_fpscr & (1u << 25)) && (bits & 0x7fffffffu) > 0x7f800000u) bits = 0x7fc00000u;
    if ((emu->fpu_fpscr & (1u << 24)) && ((flags & softfloat_flag_underflow) || (!(bits & 0x7f800000u) && (bits & 0x007fffffu)))) {
        bits &= 0x80000000u;
        flags = (flags & ~softfloat_flag_inexact) | softfloat_flag_underflow;
    }
    if (flags & softfloat_flag_invalid) emu->fpu_fpscr |= 1u;
    if (flags & softfloat_flag_infinite) emu->fpu_fpscr |= 1u << 1;
    if (flags & softfloat_flag_overflow) emu->fpu_fpscr |= 1u << 2;
    if (flags & softfloat_flag_underflow) emu->fpu_fpscr |= 1u << 3;
    if (flags & softfloat_flag_inexact) emu->fpu_fpscr |= 1u << 4;
    softfloat_roundingMode = saved_rounding;
    softfloat_detectTininess = saved_tininess;
    softfloat_exceptionFlags = saved_flags;
    return bits;
}

static uint32_t fpu_convert32(cortex_emu_t *emu, uint32_t bits, int to_float, int is_signed, int round_zero) {
    uint_fast8_t saved_rounding = softfloat_roundingMode;
    uint_fast8_t saved_flags = softfloat_exceptionFlags;
    static const uint_fast8_t rounding[] = {softfloat_round_near_even, softfloat_round_max, softfloat_round_min, softfloat_round_minMag};
    softfloat_roundingMode = rounding[(emu->fpu_fpscr >> 22) & 3u];
    softfloat_exceptionFlags = 0;
    uint32_t result;
    if (to_float) {
        int64_t signed_value = bits <= INT32_MAX ? (int64_t)bits : (int64_t)bits - INT64_C(0x100000000);
        float32_t converted = is_signed ? i32_to_f32((int32_t)signed_value) : ui32_to_f32(bits);
        result = converted.v;
    } else {
        float32_t value = {fpu_flush32(emu, bits)};
        uint_fast8_t mode = round_zero ? softfloat_round_minMag : softfloat_roundingMode;
        result = is_signed ? (uint32_t)f32_to_i32(value, mode, true) : (uint32_t)f32_to_ui32(value, mode, true);
    }
    if (softfloat_exceptionFlags & softfloat_flag_invalid) emu->fpu_fpscr |= 1u;
    if (softfloat_exceptionFlags & softfloat_flag_inexact) emu->fpu_fpscr |= 1u << 4;
    softfloat_roundingMode = saved_rounding;
    softfloat_exceptionFlags = saved_flags;
    return result;
}

static uint32_t fpu_fixed32(cortex_emu_t *emu, uint32_t bits, uint32_t width, uint32_t fraction, int to_float, int is_signed) {
    uint_fast8_t saved_rounding = softfloat_roundingMode;
    uint_fast8_t saved_flags = softfloat_exceptionFlags;
    softfloat_roundingMode = softfloat_round_near_even;
    softfloat_exceptionFlags = 0;
    uint32_t result;
    if (to_float) {
        if (width == 16u) {
            bits &= 0xffffu;
            if (is_signed && (bits & 0x8000u)) bits |= 0xffff0000u;
        }
        int64_t signed_value = bits <= INT32_MAX ? (int64_t)bits : (int64_t)bits - INT64_C(0x100000000);
        float32_t converted = is_signed ? i32_to_f32((int32_t)signed_value) : ui32_to_f32(bits);
        float32_t scale = {(127u - fraction) << 23};
        result = f32_mul(converted, scale).v;
    } else {
        float32_t value = {fpu_flush32(emu, bits)}, scale = {(127u + fraction) << 23};
        float32_t scaled = f32_mul(value, scale);
        softfloat_exceptionFlags = 0;
        if (is_signed) {
            int_fast32_t converted = f32_to_i32(scaled, softfloat_round_minMag, true);
            if (width == 16u && (converted > INT16_MAX || converted < INT16_MIN)) {
                converted = converted < 0 ? INT16_MIN : INT16_MAX;
                softfloat_exceptionFlags = (softfloat_exceptionFlags & ~softfloat_flag_inexact) | softfloat_flag_invalid;
            }
            result = (uint32_t)converted;
        } else {
            uint_fast32_t converted = f32_to_ui32(scaled, softfloat_round_minMag, true);
            if (width == 16u && converted > UINT16_MAX) {
                converted = UINT16_MAX;
                softfloat_exceptionFlags = (softfloat_exceptionFlags & ~softfloat_flag_inexact) | softfloat_flag_invalid;
            }
            result = (uint32_t)converted;
        }
    }
    if (softfloat_exceptionFlags & softfloat_flag_invalid) emu->fpu_fpscr |= 1u;
    if (softfloat_exceptionFlags & softfloat_flag_inexact) emu->fpu_fpscr |= 1u << 4;
    softfloat_roundingMode = saved_rounding;
    softfloat_exceptionFlags = saved_flags;
    return result;
}

static int u32_clz(uint32_t val) {
    if (val == 0) return 32;
    int n = 0;
    if ((val & 0xFFFF0000u) == 0) {
        n += 16;
        val <<= 16;
    }
    if ((val & 0xFF000000u) == 0) {
        n += 8;
        val <<= 8;
    }
    if ((val & 0xF0000000u) == 0) {
        n += 4;
        val <<= 4;
    }
    if ((val & 0xC0000000u) == 0) {
        n += 2;
        val <<= 2;
    }
    if ((val & 0x80000000u) == 0) {
        n += 1;
    }
    return n;
}

static uint32_t nrf52840_div_cycles(uint32_t unum, uint32_t udiv) {
    if (udiv == 0u || unum < udiv) return 2u;
    uint32_t clz_d = (uint32_t)u32_clz(udiv);
    uint32_t clz_n = (uint32_t)u32_clz(unum);
    uint32_t diff = clz_d > clz_n ? (clz_d - clz_n) : 0u;
    uint32_t cyc = 5u + (diff + 1u) / 4u;
    return cyc > 12u ? 12u : cyc;
}

/* Handle a load into PC: check for EXC_RETURN magic, strip thumb bit */
static uint32_t ldr_to_pc(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        uint32_t newpc = emu->regs[15];
        if ((newpc & 0xFFFFFFF0u) == 0xFFFFFFF0u) {
            emu_exit_exception(emu, emu->regs[14]);
            return 4;
        }
        emu->regs[15] = newpc & ~1u;
        return 2;
    }
    uint32_t newpc = emu->regs[15];
    if ((newpc & 0xFFFFFFE0u) == 0xFFFFFFE0u) {
        emu_exit_exception(emu, newpc);
        return 4;
    }
    emu->regs[15] = newpc & ~1u;
    return 2;
}

static uint32_t rp2350_exec_rcp(cortex_emu_t *emu, uint32_t hw1, uint32_t hw2) {
    uint32_t tag = ((hw1 & 0xfu) << 4) | (hw2 & 0xfu);
    uint32_t operation = (hw1 >> 5) & 7u;
    uint32_t read = (hw1 >> 4) & 1u;
    uint32_t opcode2 = (hw2 >> 5) & 7u;
    uint32_t reg = hw2 >> 12;
    if (emu->control & 1u || reg >= 13u) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
    if (operation == 0 && opcode2 == 1) {
        uint64_t salt = ((uint64_t)emu->rp2350_rcp_salt[1] << 32) | emu->rp2350_rcp_salt[0];
        uint32_t expanded = tag | (((~tag & 0xffu) << 8)) | (tag << 16);
        uint32_t canary = ((expanded & (0xff0000u | ((uint32_t)(salt >> 24) & 0xffffu))) ^ (uint32_t)salt) << 8;
        if (read)
            emu->regs[reg] = canary;
        else if (emu->regs[reg] != canary)
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_RCP);
    } else if (!read && operation == 4 && opcode2 == 0 && reg == 0) {
        emu->rp2350_rcp_sequence = tag;
    } else if (!read && operation == 5 && opcode2 == 1 && reg == 0) {
        if (emu->rp2350_rcp_sequence != tag) return emu_hard_fault(emu, CORTEX_EMU_FAULT_RCP);
        emu->rp2350_rcp_sequence = (tag + 1) & 0xffu;
    } else if (!read && operation == 0 && opcode2 == 0 && (tag == 0u || tag == 1u)) {
        /* RCP_BTRUE (tag=0) / RCP_BFALSE (tag=1) validity check */
        uint32_t v = emu->regs[reg];
        uint32_t expected = (tag == 0u) ? 0xa500a500u : 0x00c300c3u;
        if (v != expected) return emu_hard_fault(emu, CORTEX_EMU_FAULT_RCP);
    } else {
        return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
    }
    return 1;
}

uint32_t emu_exec_thumb32(cortex_emu_t *emu, uint32_t hw1, uint32_t hw2) {
    /* ARMv8-M TrustZone SG (Secure Gateway): 0xE97F 0xE97F */
    if (emu_is_v8m(emu) && hw1 == 0xe97fu && hw2 == 0xe97fu) {
        if (emu->tz_nonsecure) {
            uint32_t ns_sp = emu->regs[13];
            if (emu->control_ns & 2u) emu->psp_ns = ns_sp;
            else emu->msp_ns = ns_sp;
            emu->tz_nonsecure = 0;
            emu->regs[13] = (emu->control & 2u) ? emu->psp : emu->msp;
        }
        return 1;
    }
    uint32_t multiply_op = hw1 & 0xfff0u;
    if ((multiply_op == 0xfb30u || multiply_op == 0xfb50u || multiply_op == 0xfb60u) && !(hw2 & 0x00e0u)) {
        uint32_t rn = hw1 & 15u, rm = hw2 & 15u, rd = (hw2 >> 8) & 15u, ra = hw2 >> 12;
        if (!(emu->cpu_features & EMU_FEATURE_DSP) || rn == 13u || rn == 15u || rm == 13u || rm == 15u || rd == 13u || rd == 15u ||
            ra == 13u || (multiply_op == 0xfb60u && ra == 15u))
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        uint32_t left_bits = emu->regs[rn], right_bits = emu->regs[rm];
        int64_t left = left_bits <= INT32_MAX ? (int64_t)left_bits : (int64_t)left_bits - INT64_C(0x100000000);
        if (multiply_op == 0xfb30u) {
            uint32_t halfword = (right_bits >> ((hw2 & 0x10u) ? 16u : 0u)) & 0xffffu;
            int32_t right = (int32_t)(halfword ^ 0x8000u) - 0x8000;
            int64_t product = left * right;
            int64_t result = product < 0 ? -((-product + 65535) / 65536) : product / 65536;
            if (ra != 15u) {
                uint32_t accumulator = emu->regs[ra];
                result += accumulator <= INT32_MAX ? (int64_t)accumulator : (int64_t)accumulator - INT64_C(0x100000000);
                if (result > INT32_MAX || result < INT32_MIN) emu->xpsr |= 1u << 27;
            }
            emu->regs[rd] = (uint32_t)result;
        } else {
            int64_t right = right_bits <= INT32_MAX ? (int64_t)right_bits : (int64_t)right_bits - INT64_C(0x100000000);
            uint64_t product = (uint64_t)(left * right);
            uint64_t accumulator = ra == 15u ? 0u : (uint64_t)emu->regs[ra] << 32;
            uint64_t result = multiply_op == 0xfb60u ? accumulator - product : accumulator + product;
            if (hw2 & 0x10u) result += UINT64_C(0x80000000);
            emu->regs[rd] = (uint32_t)(result >> 32);
        }
        return 1;
    }
    if ((hw1 & 0xfff0u) == 0xfb70u && !(hw2 & 0x00f0u)) {
        uint32_t rn = hw1 & 15u, rm = hw2 & 15u, rd = (hw2 >> 8) & 15u, ra = hw2 >> 12;
        if (!(emu->cpu_features & EMU_FEATURE_DSP) || rn == 13u || rn == 15u || rm == 13u || rm == 15u || rd == 13u || rd == 15u ||
            ra == 13u)
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        uint32_t left = emu->regs[rn], right = emu->regs[rm], result = ra == 15u ? 0u : emu->regs[ra];
        for (uint32_t lane = 0; lane < 4u; ++lane) {
            uint32_t left_byte = (left >> (lane * 8u)) & 0xffu, right_byte = (right >> (lane * 8u)) & 0xffu;
            result += left_byte >= right_byte ? left_byte - right_byte : right_byte - left_byte;
        }
        emu->regs[rd] = result;
        return 1;
    }
    if (((hw1 & 0xffe0u) == 0xfbc0u && (hw2 & 0x00e0u) == 0x00c0u) || ((hw1 & 0xfff0u) == 0xfbc0u && (hw2 & 0x00c0u) == 0x0080u)) {
        uint32_t rn = hw1 & 15u, rm = hw2 & 15u, rd_low = hw2 >> 12, rd_high = (hw2 >> 8) & 15u;
        if (!(emu->cpu_features & EMU_FEATURE_DSP) || rn == 13u || rn == 15u || rm == 13u || rm == 15u || rd_low == 13u || rd_low == 15u ||
            rd_high == 13u || rd_high == 15u || rd_low == rd_high)
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        uint32_t left = emu->regs[rn], right = emu->regs[rm];
        int64_t product;
        if (!(hw2 & 0x40u)) {
            uint32_t left_half = (left >> ((hw2 & 0x20u) ? 16u : 0u)) & 0xffffu;
            uint32_t right_half = (right >> ((hw2 & 0x10u) ? 16u : 0u)) & 0xffffu;
            int32_t left_value = (int32_t)(left_half ^ 0x8000u) - 0x8000;
            int32_t right_value = (int32_t)(right_half ^ 0x8000u) - 0x8000;
            product = (int64_t)left_value * right_value;
        } else {
            if (hw2 & 0x10u) right = (right << 16) | (right >> 16);
            int32_t left_low = (int32_t)((left & 0xffffu) ^ 0x8000u) - 0x8000;
            int32_t left_high = (int32_t)((left >> 16) ^ 0x8000u) - 0x8000;
            int32_t right_low = (int32_t)((right & 0xffffu) ^ 0x8000u) - 0x8000;
            int32_t right_high = (int32_t)((right >> 16) ^ 0x8000u) - 0x8000;
            product = (int64_t)left_low * right_low;
            product += (hw1 & 0x10u ? -1 : 1) * (int64_t)left_high * right_high;
        }
        uint64_t result = ((uint64_t)emu->regs[rd_high] << 32) | emu->regs[rd_low];
        result += (uint64_t)product;
        emu->regs[rd_low] = (uint32_t)result;
        emu->regs[rd_high] = (uint32_t)(result >> 32);
        return 1;
    }
    if (((hw1 & 0xfff0u) == 0xfb20u || (hw1 & 0xfff0u) == 0xfb40u) && !(hw2 & 0x00e0u)) {
        uint32_t rn = hw1 & 15u, rm = hw2 & 15u, rd = (hw2 >> 8) & 15u, ra = hw2 >> 12;
        if (!(emu->cpu_features & EMU_FEATURE_DSP) || rn == 13u || rn == 15u || rm == 13u || rm == 15u || rd == 13u || rd == 15u ||
            ra == 13u)
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        uint32_t left = emu->regs[rn], right = emu->regs[rm];
        if (hw2 & 0x10u) right = (right << 16) | (right >> 16);
        int32_t left_low = (int32_t)((left & 0xffffu) ^ 0x8000u) - 0x8000;
        int32_t left_high = (int32_t)((left >> 16) ^ 0x8000u) - 0x8000;
        int32_t right_low = (int32_t)((right & 0xffffu) ^ 0x8000u) - 0x8000;
        int32_t right_high = (int32_t)((right >> 16) ^ 0x8000u) - 0x8000;
        int64_t result = (int64_t)left_low * right_low;
        result += ((hw1 & 0xfff0u) == 0xfb40u ? -1 : 1) * (int64_t)left_high * right_high;
        if (ra != 15u) {
            uint32_t accumulator = emu->regs[ra];
            result += accumulator <= INT32_MAX ? (int64_t)accumulator : (int64_t)accumulator - INT64_C(0x100000000);
        }
        if (result > INT32_MAX || result < INT32_MIN) emu->xpsr |= 1u << 27;
        emu->regs[rd] = (uint32_t)result;
        return 1;
    }
    uint32_t parallel_op = (hw1 >> 4) & 15u;
    uint32_t parallel_mode = (hw2 >> 4) & 7u;
    if ((hw1 & 0xff80u) == 0xfa80u && (hw2 & 0xf080u) == 0xf000u &&
        (parallel_op == 8u || parallel_op == 9u || parallel_op == 10u || parallel_op == 12u || parallel_op == 13u || parallel_op == 14u) &&
        (parallel_mode == 0u || parallel_mode == 1u || parallel_mode == 2u || parallel_mode == 4u || parallel_mode == 5u ||
         parallel_mode == 6u)) {
        uint32_t rn = hw1 & 15u, rm = hw2 & 15u, rd = (hw2 >> 8) & 15u;
        if (!(emu->cpu_features & EMU_FEATURE_DSP) || rn == 13u || rn == 15u || rm == 13u || rm == 15u || rd == 13u || rd == 15u)
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        uint32_t bits = parallel_op == 8u || parallel_op == 12u ? 8u : 16u;
        uint32_t lanes = 32u / bits, mask = (1u << bits) - 1u;
        uint32_t left = emu->regs[rn], right = emu->regs[rm], result = 0, ge = 0;
        uint32_t is_unsigned = (parallel_mode & 4u) != 0, kind = parallel_mode & 3u;
        for (uint32_t lane = 0; lane < lanes; ++lane) {
            uint32_t exchange = parallel_op == 10u || parallel_op == 14u;
            uint32_t right_lane = exchange ? 1u - lane : lane;
            uint32_t left_part = (left >> (lane * bits)) & mask;
            uint32_t right_part = (right >> (right_lane * bits)) & mask;
            int subtract =
                parallel_op == 12u || parallel_op == 13u || (parallel_op == 10u && lane == 0u) || (parallel_op == 14u && lane == 1u);
            int32_t sign = (int32_t)(1u << (bits - 1u));
            int32_t left_value = is_unsigned ? (int32_t)left_part : (int32_t)(left_part ^ (uint32_t)sign) - sign;
            int32_t right_value = is_unsigned ? (int32_t)right_part : (int32_t)(right_part ^ (uint32_t)sign) - sign;
            int32_t value = subtract ? left_value - right_value : left_value + right_value;
            if (kind == 0u) {
                int lane_ge = is_unsigned ? (subtract ? left_part >= right_part : (uint32_t)value > mask) : value >= 0;
                if (lane_ge) ge |= (bits == 8u ? 1u : 3u) << (lane * (bits / 8u));
            } else if (kind == 1u) {
                int32_t minimum = is_unsigned ? 0 : -sign;
                int32_t maximum = is_unsigned ? (int32_t)mask : sign - 1;
                if (value < minimum) value = minimum;
                if (value > maximum) value = maximum;
            } else if (is_unsigned) {
                value = (int32_t)(((uint32_t)value & ((1u << (bits + 1u)) - 1u)) >> 1u);
            } else {
                value = value < 0 ? -((-value + 1) / 2) : value / 2;
            }
            result |= ((uint32_t)value & mask) << (lane * bits);
        }
        if (kind == 0u) emu->xpsr = (emu->xpsr & ~(15u << 16)) | (ge << 16);
        emu->regs[rd] = result;
        return 1;
    }
    if (((hw1 & 0xfff0u) == 0xf320u || (hw1 & 0xfff0u) == 0xf3a0u) && !(hw2 & 0xf0f0u)) {
        uint32_t source = hw1 & 15u;
        uint32_t dest = (hw2 >> 8) & 15u;
        if (!(emu->cpu_features & EMU_FEATURE_DSP) || source == 13u || source == 15u || dest == 13u || dest == 15u)
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        uint32_t unsigned_saturation = (hw1 & 0x80u) != 0;
        uint32_t width = (hw2 & 15u) + (unsigned_saturation ? 0u : 1u);
        int32_t maximum = (int32_t)((1u << (width - (unsigned_saturation ? 0u : 1u))) - 1u);
        int32_t minimum = unsigned_saturation ? 0 : -maximum - 1;
        uint32_t value = emu->regs[source];
        uint32_t result = 0;
        for (uint32_t lane = 0; lane < 2; ++lane) {
            uint32_t halfword = (value >> (lane * 16u)) & 0xffffu;
            int32_t signed_halfword = (int32_t)(halfword ^ 0x8000u) - 0x8000;
            if (signed_halfword > maximum) {
                signed_halfword = maximum;
                emu->xpsr |= 1u << 27;
            } else if (signed_halfword < minimum) {
                signed_halfword = minimum;
                emu->xpsr |= 1u << 27;
            }
            result |= ((uint32_t)signed_halfword & 0xffffu) << (lane * 16u);
        }
        emu->regs[dest] = result;
        return 1;
    }
    uint32_t extend_base = hw1 & 15u;
    uint32_t extend_source = hw2 & 15u;
    uint32_t extend_dest = (hw2 >> 8) & 15u;
    if ((emu->core_type == CORTEX_EMU_CORE_M33 || (emu->core_type >= CORTEX_EMU_CORE_M3 && extend_base == 15u)) &&
        (hw1 & 0xfff0u) == 0xfa50u && extend_base != 13u && (hw2 & 0xf0c0u) == 0xf080u && extend_source != 13u && extend_source != 15u &&
        extend_dest != 13u && extend_dest != 15u) {
        uint32_t rotate = ((hw2 >> 4) & 3u) * 8u;
        uint32_t byte = (emu->regs[extend_source] >> rotate) & 0xffu;
        emu->regs[extend_dest] = (extend_base == 15u ? 0u : emu->regs[extend_base]) + byte;
        return 1;
    }
    if ((emu->cpu_features & EMU_FEATURE_DSP) && (hw1 & 0xfff0u) == 0xfb10u && !(hw2 & 0xc0u) && (hw1 & 15u) != 13u && (hw1 & 15u) != 15u &&
        (hw2 & 15u) != 13u && (hw2 & 15u) != 15u && ((hw2 >> 8) & 15u) != 13u && ((hw2 >> 8) & 15u) != 15u && (hw2 >> 12) != 13u) {
        uint32_t left_half = (emu->regs[hw1 & 15u] >> ((hw2 & 0x20u) ? 16u : 0u)) & 0xffffu;
        uint32_t right_half = (emu->regs[hw2 & 15u] >> ((hw2 & 0x10u) ? 16u : 0u)) & 0xffffu;
        int32_t left = (int32_t)(left_half ^ 0x8000u) - 0x8000;
        int32_t right = (int32_t)(right_half ^ 0x8000u) - 0x8000;
        uint32_t accumulator = (hw2 >> 12) == 15u ? 0 : emu->regs[hw2 >> 12];
        int64_t signed_accumulator = accumulator <= INT32_MAX ? (int64_t)accumulator : (int64_t)accumulator - INT64_C(0x100000000);
        int64_t result = (int64_t)left * right + signed_accumulator;
        if (result > INT32_MAX || result < INT32_MIN) emu->xpsr |= 1u << 27;
        emu->regs[(hw2 >> 8) & 15u] = (uint32_t)result;
        return 1;
    }
    if (emu->core_type == CORTEX_EMU_CORE_M33 && hw1 == 0xf85fu) {
        uint32_t target = hw2 >> 12;
        uint32_t address = (emu->regs[15] & ~3u) - (hw2 & 0xfffu);
        emu->regs[target] = cortex_emu_read32(emu, address);
        return target == 15u ? ldr_to_pc(emu) : 2;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && hw1 == 0xee30u && hw2 == 0xf710u) {
        emu->xpsr = (emu->xpsr & 0x0fffffffu) | 0xa0000000u;
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && hw1 == 0xee60u && (hw2 & 0x0fffu) == 0x0014u && (hw2 >> 12) < 13u &&
        (emu->fpu_cpacr & 3u) == 3u) {
        emu->rp2350_hw->rp2350_gpio_oe &= ~emu->regs[hw2 >> 12];
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && (hw1 & 0xfff0u) == 0xec40u && (hw2 & 0x0ffbu) == 0x0040u &&
        (emu->fpu_cpacr & 3u) == 3u && (hw1 & 15u) < 13u && (hw2 >> 12) < 13u) {
        uint32_t pin = emu->regs[hw2 >> 12];
        if (pin < 30u) {
            uint32_t bit = 1u << pin;
            uint32_t *latch = hw2 & 4u ? &emu->rp2350_hw->rp2350_gpio_oe : &emu->rp2350_hw->rp2350_gpio_out;
            *latch = (*latch & ~bit) | ((emu->regs[hw1 & 15u] & 1u) << pin);
            return 1;
        }
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && hw1 == 0xee10u && (hw2 & 0x0fffu) == 0x0430u && (hw2 >> 12) < 13u &&
        (emu->fpu_cpacr & 0x300u) == 0x300u) {
        emu->regs[hw2 >> 12] = 0;
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && (hw1 & 0xef00u) == 0xee00u && (hw2 & 0x0f10u) == 0x0710u)
        return rp2350_exec_rcp(emu, hw1, hw2);
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && (hw1 & 0xeff0u) == 0xec40u && (hw2 & 0x0fffu) == 0x0770u && (hw1 & 15u) < 13u &&
        (hw2 >> 12) < 13u)
        return emu->regs[hw1 & 15u] == emu->regs[hw2 >> 12] ? 1 : emu_hard_fault(emu, CORTEX_EMU_FAULT_RCP);
    if (emu->core_type == CORTEX_EMU_CORE_M33 && (hw1 & 0xffe0u) == 0xe8c0u && (hw2 & 0x0f00u) == 0x0f00u) {
        uint32_t encoding = hw2 & 0xffu;
        uint32_t reg = hw2 >> 12;
        uint32_t base = hw1 & 0xfu;
        uint32_t op = encoding >> 4;
        uint32_t result = encoding & 0xfu;
        int load = (hw1 & 0x10u) != 0;
        int exclusive = (op >= 4u && op <= 5u) || (op >= 12u && op <= 14u);
        if (reg == 13u || reg == 15u || (exclusive && reg == 14u) || base == 15u || ((!exclusive || load) && result != 15u) ||
            (!exclusive && (op < 8u || op > 10u)) || (exclusive && !load && (result >= 13u || result == reg || result == base)))
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
        uint32_t address = emu->regs[base];
        uint32_t width = 1u << (op & 3u);
        if (address & (width - 1u)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
        if (exclusive && (address < emu->sram_base || address - emu->sram_base >= emu->sram_size))
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
        if (load) {
            emu->regs[reg] = width == 1   ? cortex_emu_read8(emu, address)
                             : width == 2 ? cortex_emu_read16(emu, address)
                                          : cortex_emu_read32(emu, address);
            if (exclusive) {
                emu->rp2350_exclusive_address = address;
                emu->rp2350_exclusive_width = width;
            }
        } else {
            if (exclusive) {
                int matched = emu->rp2350_exclusive_address == address && emu->rp2350_exclusive_width == width;
                emu->rp2350_exclusive_width = 0;
                emu->regs[result] = matched ? 0u : 1u;
                if (!matched) return 2;
            }
            if (width == 1)
                cortex_emu_write8(emu, address, emu->regs[reg]);
            else if (width == 2)
                cortex_emu_write16(emu, address, emu->regs[reg]);
            else
                cortex_emu_write32(emu, address, emu->regs[reg]);
        }
        return 2;
    }
    if (emu->core_type == CORTEX_EMU_CORE_M33 && hw1 == 0xf3bfu && hw2 == 0x8f2fu) {
        emu->rp2350_exclusive_width = 0;
        return 1;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        uint32_t pc = emu->regs[15];

        if (hw1 == 0xFFFF && hw2 == 0xFFFF) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);

        /* BL / B.W — hw1[15:11] == 0b11110 */
        if ((hw1 >> 11) == 0x1Eu) {
            uint32_t hw2_14 = (hw2 >> 14) & 3;
            uint32_t hw2_12 = (hw2 >> 12) & 1;

            if (hw2_14 == 3 && hw2_12 == 1) {
                /* BL */
                uint32_t S = (hw1 >> 10) & 1;
                uint32_t imm10 = hw1 & 0x3FF;
                uint32_t J1 = (hw2 >> 13) & 1;
                uint32_t J2 = (hw2 >> 11) & 1;
                uint32_t imm11 = hw2 & 0x7FF;
                uint32_t I1 = (~(J1 ^ S)) & 1;
                uint32_t I2 = (~(J2 ^ S)) & 1;
                int32_t offset = (int32_t)((S << 24) | (I1 << 23) | (I2 << 22) | (imm10 << 12) | (imm11 << 1));
                if (S) offset |= (int32_t)0xFE000000;
                emu->regs[14] = pc | 1u;
                emu->regs[15] = (uint32_t)((int32_t)pc + offset);
                return 4;
            }
            if (hw2_14 == 2 && hw2_12 == 1) {
                /* B.W unconditional T4 */
                uint32_t S = (hw1 >> 10) & 1;
                uint32_t imm10 = hw1 & 0x3FF;
                uint32_t J1 = (hw2 >> 13) & 1;
                uint32_t J2 = (hw2 >> 11) & 1;
                uint32_t imm11 = hw2 & 0x7FF;
                uint32_t I1 = (~(J1 ^ S)) & 1;
                uint32_t I2 = (~(J2 ^ S)) & 1;
                int32_t offset = (int32_t)((S << 24) | (I1 << 23) | (I2 << 22) | (imm10 << 12) | (imm11 << 1));
                if (S) offset |= (int32_t)0xFE000000;
                emu->regs[15] = (uint32_t)((int32_t)pc + offset);
                return 3;
            }
            if (hw2_14 == 2 && hw2_12 == 0) {
                /* B<c>.W conditional T3 */
                uint32_t cond = (hw1 >> 6) & 0xF;
                if (cond < 14) {
                    if (emu_evaluate_condition(emu, cond)) {
                        uint32_t S = (hw1 >> 10) & 1;
                        uint32_t imm6 = hw1 & 0x3F;
                        uint32_t J1 = (hw2 >> 13) & 1;
                        uint32_t J2 = (hw2 >> 11) & 1;
                        uint32_t imm11 = hw2 & 0x7FF;
                        int32_t offset = (int32_t)((S << 20) | (J2 << 19) | (J1 << 18) | (imm6 << 12) | (imm11 << 1));
                        if (S) offset |= (int32_t)0xFFE00000;
                        emu->regs[15] = (uint32_t)((int32_t)pc + offset);
                    }
                    return 3;
                }
            }

            /* Data Processing (Modified Immediate) */
            if ((hw1 & 0x0200u) == 0 && (hw2 & 0x8000u) == 0) {
                uint32_t i_bit = (hw1 >> 10) & 1;
                uint32_t op = (hw1 >> 5) & 0xF;
                uint32_t S = (hw1 >> 4) & 1;
                uint32_t rn = hw1 & 0xF;
                uint32_t imm3 = (hw2 >> 12) & 7;
                uint32_t rd = (hw2 >> 8) & 0xF;
                uint32_t imm8 = hw2 & 0xFF;
                uint32_t imm12 = (i_bit << 11) | (imm3 << 8) | imm8;
                uint32_t imm;
                int carry = flagC(emu);
                uint32_t ctrl = imm12 >> 8;
                uint32_t bval = imm12 & 0xFF;
                if (ctrl < 4) {
                    if (ctrl == 0)
                        imm = bval;
                    else if (ctrl == 1)
                        imm = bval | (bval << 16);
                    else if (ctrl == 2)
                        imm = (bval << 8) | (bval << 24);
                    else
                        imm = bval | (bval << 8) | (bval << 16) | (bval << 24);
                } else {
                    uint32_t unrot = 0x80u | (imm12 & 0x7Fu);
                    uint32_t amount = (imm12 >> 7) & 0x1F;
                    imm = (unrot >> amount) | (unrot << (32 - amount));
                    carry = (imm >> 31) != 0;
                }
                uint32_t rn_val = (rn == 15) ? 0 : emu->regs[rn];
                uint32_t result = 0;
                if (op == 0) {
                    result = rn_val & imm;
                    if (rd != 15) emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 1) {
                    result = rn_val & ~imm;
                    if (rd != 15) emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 2) {
                    result = (rn == 15) ? imm : (rn_val | imm);
                    if (rd != 15) emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 3) {
                    result = (rn == 15) ? ~imm : (rn_val | ~imm);
                    if (rd != 15) emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 4) {
                    result = rn_val ^ imm;
                    if (rd != 15) emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 8) {
                    result = S ? addWithCarry(emu, rn_val, imm, 0) : addNoFlags(rn_val, imm, 0);
                    if (rd != 15) emu->regs[rd] = result;
                } else if (op == 10) {
                    uint32_t c = flagC(emu) ? 1u : 0u;
                    result = S ? addWithCarry(emu, rn_val, imm, c) : addNoFlags(rn_val, imm, c);
                    if (rd != 15) emu->regs[rd] = result;
                } else if (op == 11) {
                    uint32_t c = flagC(emu) ? 1u : 0u;
                    result = S ? addWithCarry(emu, rn_val, ~imm, c) : addNoFlags(rn_val, ~imm, c);
                    if (rd != 15) emu->regs[rd] = result;
                } else if (op == 13) {
                    result = S ? addWithCarry(emu, rn_val, ~imm, 1) : addNoFlags(rn_val, ~imm, 1);
                    if (rd != 15) emu->regs[rd] = result;
                } else if (op == 14) {
                    result = S ? addWithCarry(emu, ~rn_val, imm, 1) : addNoFlags(~rn_val, imm, 1);
                    if (rd != 15) emu->regs[rd] = result;
                }
                return 1;
            }

            /* Data Processing (Plain Binary Immediate) */
            if ((hw1 & 0x0200u) != 0 && (hw2 & 0x8000u) == 0) {
                uint32_t i_bit = (hw1 >> 10) & 1;
                uint32_t op = (hw1 >> 4) & 0x1F;
                uint32_t rn = hw1 & 0xF;
                uint32_t imm3 = (hw2 >> 12) & 7;
                uint32_t rd = (hw2 >> 8) & 0xF;
                uint32_t imm8 = hw2 & 0xFF;
                if (op == 0x00) { /* ADDW */
                    uint32_t imm12 = (i_bit << 11) | (imm3 << 8) | imm8;
                    emu->regs[rd] = emu->regs[rn] + imm12;
                    return 1;
                }
                if (op == 0x04) { /* MOVW */
                    uint32_t imm4 = hw1 & 0xF;
                    uint32_t imm16 = (imm4 << 12) | (i_bit << 11) | (imm3 << 8) | imm8;
                    emu->regs[rd] = imm16;
                    return 1;
                }
                if (op == 0x0A) { /* SUBW */
                    uint32_t imm12 = (i_bit << 11) | (imm3 << 8) | imm8;
                    emu->regs[rd] = emu->regs[rn] - imm12;
                    return 1;
                }
                if (op == 0x0C) { /* MOVT */
                    uint32_t imm4 = hw1 & 0xF;
                    uint32_t imm16 = (imm4 << 12) | (i_bit << 11) | (imm3 << 8) | imm8;
                    emu->regs[rd] = (emu->regs[rd] & 0xFFFFu) | (imm16 << 16);
                    return 1;
                }
                /* SSAT */
                if ((op & 0x1D) == 0x10) {
                    uint32_t sh = (op >> 1) & 1;
                    uint32_t shiftN = (imm3 << 2) | ((hw2 >> 6) & 3);
                    uint32_t sat_imm = hw2 & 0x1F;
                    int32_t val = (int32_t)emu->regs[rn];
                    if (sh) {
                        val = (shiftN == 0) ? (val >> 31) : (val >> shiftN);
                    } else {
                        val <<= shiftN;
                    }
                    int32_t mx = (int32_t)((1u << sat_imm) - 1);
                    int32_t mn = -(int32_t)(1u << sat_imm);
                    if (val > mx) {
                        emu->regs[rd] = (uint32_t)mx;
                        emu->xpsr |= (1u << 27);
                    } else if (val < mn) {
                        emu->regs[rd] = (uint32_t)mn;
                        emu->xpsr |= (1u << 27);
                    } else
                        emu->regs[rd] = (uint32_t)val;
                    return 1;
                }
                /* USAT */
                if ((op & 0x1D) == 0x18) {
                    uint32_t sh = (op >> 1) & 1;
                    uint32_t shiftN = (imm3 << 2) | ((hw2 >> 6) & 3);
                    uint32_t sat_imm = hw2 & 0x1F;
                    int32_t val = (int32_t)emu->regs[rn];
                    if (sh) {
                        val = (shiftN == 0) ? (val >> 31) : (val >> shiftN);
                    } else {
                        val <<= shiftN;
                    }
                    int32_t mx = (int32_t)((1u << sat_imm) - 1);
                    if (val > mx) {
                        emu->regs[rd] = (uint32_t)mx;
                        emu->xpsr |= (1u << 27);
                    } else if (val < 0) {
                        emu->regs[rd] = 0;
                        emu->xpsr |= (1u << 27);
                    } else
                        emu->regs[rd] = (uint32_t)val;
                    return 1;
                }
            }
        } /* end hw1[15:11] == 11110 */

        /* UBFX */
        if ((hw1 & 0xFFF0u) == 0xF3C0u && (hw2 & 0x8000u) == 0) {
            uint32_t rn = hw1 & 0xF;
            uint32_t imm3 = (hw2 >> 12) & 7;
            uint32_t rd = (hw2 >> 8) & 0xF;
            uint32_t imm2 = (hw2 >> 6) & 3;
            uint32_t widthm1 = hw2 & 0x1F;
            uint32_t lsb = (imm3 << 2) | imm2;
            uint32_t width = widthm1 + 1;
            uint32_t mask = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
            emu->regs[rd] = (emu->regs[rn] >> lsb) & mask;
            return 1;
        }
        /* SBFX */
        if ((hw1 & 0xFFF0u) == 0xF340u && (hw2 & 0x8000u) == 0) {
            uint32_t rn = hw1 & 0xF;
            uint32_t imm3 = (hw2 >> 12) & 7;
            uint32_t rd = (hw2 >> 8) & 0xF;
            uint32_t imm2 = (hw2 >> 6) & 3;
            uint32_t widthm1 = hw2 & 0x1F;
            uint32_t lsb = (imm3 << 2) | imm2;
            uint32_t width = widthm1 + 1;
            uint32_t mask = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
            uint32_t val = (emu->regs[rn] >> lsb) & mask;
            if (val & (1u << (width - 1))) val |= ~mask;
            emu->regs[rd] = val;
            return 1;
        }
        /* BFI / BFC */
        if ((hw1 & 0xFFF0u) == 0xF360u && (hw2 & 0x8000u) == 0) {
            uint32_t rn = hw1 & 0xF;
            uint32_t imm3 = (hw2 >> 12) & 7;
            uint32_t rd = (hw2 >> 8) & 0xF;
            uint32_t imm2 = (hw2 >> 6) & 3;
            uint32_t msb = hw2 & 0x1F;
            uint32_t lsb = (imm3 << 2) | imm2;
            uint32_t width = msb - lsb + 1;
            uint32_t mask = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
            uint32_t rd_val = emu->regs[rd];
            uint32_t src_val = (rn == 15) ? 0u : emu->regs[rn];
            emu->regs[rd] = (rd_val & ~(mask << lsb)) | ((src_val & mask) << lsb);
            return 1;
        }

        /* MRS */
        if ((hw1 & 0xFFF0u) == 0xF3E0u && (hw2 & 0xF000u) == 0x8000u) {
            uint32_t rd = (hw2 >> 8) & 0xF;
            uint32_t sysreg = hw2 & 0xFF;
            uint32_t val = 0;
            if (sysreg == 0)
                val = emu->xpsr & 0xF80F0000u;
            else if (sysreg <= 3 || sysreg == 6)
                val = emu->xpsr;
            else if (sysreg == 5)
                val = emu->xpsr & 0x1FF;
            else if (sysreg == 8)
                val = emu->regs[13];
            else if (sysreg == 9)
                val = emu->psp;
            else if (sysreg == 16)
                val = emu->primask;
            else if (sysreg == 17)
                val = emu->basepri;
            else if (sysreg == 19)
                val = emu->faultmask;
            else if (sysreg == 20)
                val = emu->control;
            emu->regs[rd] = val;
            return 2;
        }
        /* MSR */
        if ((hw1 & 0xFFF0u) == 0xF380u && (hw2 & 0xFF00u) == 0x8800u) {
            uint32_t rn = hw1 & 0xF;
            uint32_t sysreg = hw2 & 0xFF;
            uint32_t val = emu->regs[rn];
            if (sysreg == 0)
                emu->xpsr = (emu->xpsr & 0x07FFFFFFu) | (val & 0xF8000000u);
            else if (sysreg == 8) {
                emu->regs[13] = val;
                emu_record_stack_pointer(emu, val);
            } else if (sysreg == 9)
                emu->psp = val;
            else if (sysreg == 16)
                emu->primask = val & 1;
            else if (sysreg == 17)
                emu->basepri = val & 0xFF;
            else if (sysreg == 19)
                emu->faultmask = val & 1;
            else if (sysreg == 20)
                emu->control = val & 3;
            return 2;
        }
        /* ISB/DSB/DMB/NOP.W/CLREX */
        if ((hw1 & 0xFFE0u) == 0xF3A0u && (hw2 & 0x8000u) != 0) return 1;
        if (hw1 == 0xF3BFu && hw2 == 0x8F2Fu) return 1;

        /* Load/Store Multiple — hw1[15:11] == 0b11101 */
        {
            uint32_t top5 = hw1 >> 11;
            if (top5 == 0x1Du) {
                /* STMIA.W */
                if ((hw1 & 0xFFD0u) == 0xE880u) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t W = (hw1 >> 5) & 1;
                    uint32_t addr = emu->regs[rn];
                    for (uint32_t i = 0; i < 16; i++) {
                        if (hw2 & (1u << i)) {
                            cortex_emu_write32(emu, addr, emu->regs[i]);
                            addr += 4;
                        }
                    }
                    if (W) emu->regs[rn] = addr;
                    return 2;
                }
                /* LDMIA.W / POP.W */
                if ((hw1 & 0xFFD0u) == 0xE890u) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t W = (hw1 >> 5) & 1;
                    uint32_t addr = emu->regs[rn];
                    for (uint32_t i = 0; i < 16; i++) {
                        if (hw2 & (1u << i)) {
                            emu->regs[i] = cortex_emu_read32(emu, addr);
                            addr += 4;
                        }
                    }
                    if (W && !(hw2 & (1u << rn))) emu->regs[rn] = addr;
                    if (hw2 & 0x8000u) {
                        uint32_t new_pc = emu->regs[15];
                        if ((new_pc & 0xFFFFFFF0u) == 0xFFFFFFF0u) {
                            emu_exit_exception(emu, emu->regs[14]);
                            return 4;
                        }
                        emu->regs[15] = new_pc & ~1u;
                    }
                    return 2;
                }
                /* STMDB / PUSH.W */
                if ((hw1 & 0xFFD0u) == 0xE900u) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t W = (hw1 >> 5) & 1;
                    uint32_t count = 0;
                    for (uint32_t i = 0; i < 16; i++)
                        if (hw2 & (1u << i)) count++;
                    uint32_t addr = emu->regs[rn] - count * 4;
                    if (W) emu->regs[rn] = addr;
                    for (uint32_t i = 0; i < 16; i++) {
                        if (hw2 & (1u << i)) {
                            cortex_emu_write32(emu, addr, emu->regs[i]);
                            addr += 4;
                        }
                    }
                    return 2;
                }
                /* LDMDB */
                if ((hw1 & 0xFFD0u) == 0xE910u) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t W = (hw1 >> 5) & 1;
                    uint32_t count = 0;
                    for (uint32_t i = 0; i < 16; i++)
                        if (hw2 & (1u << i)) count++;
                    uint32_t addr = emu->regs[rn] - count * 4;
                    if (W) emu->regs[rn] = addr;
                    for (uint32_t i = 0; i < 16; i++) {
                        if (hw2 & (1u << i)) {
                            emu->regs[i] = cortex_emu_read32(emu, addr);
                            addr += 4;
                        }
                    }
                    if (hw2 & 0x8000u) {
                        uint32_t new_pc = emu->regs[15];
                        if ((new_pc & 0xFFFFFFF0u) == 0xFFFFFFF0u) {
                            emu_exit_exception(emu, emu->regs[14]);
                            return 4;
                        }
                        emu->regs[15] = new_pc & ~1u;
                    }
                    return 2;
                }
                /* STREX */
                if ((hw1 & 0xFFF0u) == 0xE840u) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t rt = (hw2 >> 12) & 0xF;
                    uint32_t rd = (hw2 >> 8) & 0xF;
                    uint32_t imm8 = hw2 & 0xFF;
                    cortex_emu_write32(emu, emu->regs[rn] + (imm8 << 2), emu->regs[rt]);
                    emu->regs[rd] = 0;
                    return 2;
                }
                /* LDREX */
                if ((hw1 & 0xFFF0u) == 0xE850u && (hw2 & 0x0F00u) == 0x0F00u) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t rt = (hw2 >> 12) & 0xF;
                    uint32_t imm8 = hw2 & 0xFF;
                    emu->regs[rt] = cortex_emu_read32(emu, emu->regs[rn] + (imm8 << 2));
                    return 2;
                }
                /* STREXB */
                if ((hw1 & 0xFFF0u) == 0xE8C0u && (hw2 & 0x0FF0u) == 0x0F40u) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t rt = (hw2 >> 12) & 0xF;
                    uint32_t rd = hw2 & 0xF;
                    cortex_emu_write8(emu, emu->regs[rn], emu->regs[rt]);
                    emu->regs[rd] = 0;
                    return 2;
                }
                /* STREXH */
                if ((hw1 & 0xFFF0u) == 0xE8C0u && (hw2 & 0x0FF0u) == 0x0F50u) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t rt = (hw2 >> 12) & 0xF;
                    uint32_t rd = hw2 & 0xF;
                    cortex_emu_write16(emu, emu->regs[rn], emu->regs[rt]);
                    emu->regs[rd] = 0;
                    return 2;
                }
                /* LDREXB */
                if ((hw1 & 0xFFF0u) == 0xE8D0u && (hw2 & 0x0FFFu) == 0x0F4Fu) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t rt = (hw2 >> 12) & 0xF;
                    emu->regs[rt] = cortex_emu_read8(emu, emu->regs[rn]);
                    return 2;
                }
                /* LDREXH */
                if ((hw1 & 0xFFF0u) == 0xE8D0u && (hw2 & 0x0FFFu) == 0x0F5Fu) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t rt = (hw2 >> 12) & 0xF;
                    emu->regs[rt] = cortex_emu_read16(emu, emu->regs[rn]);
                    return 2;
                }
                /* TBB / TBH */
                if ((hw1 & 0xFFF0u) == 0xE8D0u && (hw2 & 0xFFE0u) == 0xF000u) {
                    uint32_t rn = hw1 & 0xF;
                    uint32_t rm = hw2 & 0xF;
                    uint32_t H = (hw2 >> 4) & 1;
                    uint32_t base = (rn == 15) ? pc : emu->regs[rn];
                    uint32_t rm_val = emu->regs[rm];
                    if (H) {
                        uint32_t hv = cortex_emu_read16(emu, base + rm_val * 2);
                        emu->regs[15] = pc + hv * 2;
                    } else {
                        uint32_t bv = cortex_emu_read8(emu, base + rm_val);
                        emu->regs[15] = pc + bv * 2;
                    }
                    return 2;
                }
                /* STRD immediate */
                if ((hw1 & 0xFE50u) == 0xE840u) {
                    uint32_t P = (hw1 >> 8) & 1;
                    uint32_t U = (hw1 >> 7) & 1;
                    uint32_t W = (hw1 >> 5) & 1;
                    uint32_t rn = hw1 & 0xF;
                    uint32_t rt = (hw2 >> 12) & 0xF;
                    uint32_t rt2 = (hw2 >> 8) & 0xF;
                    uint32_t imm8 = hw2 & 0xFF;
                    uint32_t offset = imm8 << 2;
                    uint32_t addr = emu->regs[rn];
                    if (P) addr = U ? addr + offset : addr - offset;
                    cortex_emu_write32(emu, addr, emu->regs[rt]);
                    cortex_emu_write32(emu, addr + 4, emu->regs[rt2]);
                    if (!P) addr = U ? addr + offset : addr - offset;
                    if (W || !P) emu->regs[rn] = addr;
                    return 2;
                }
                /* LDRD immediate */
                if ((hw1 & 0xFE50u) == 0xE850u) {
                    uint32_t P = (hw1 >> 8) & 1;
                    uint32_t U = (hw1 >> 7) & 1;
                    uint32_t W = (hw1 >> 5) & 1;
                    uint32_t rn = hw1 & 0xF;
                    uint32_t rt = (hw2 >> 12) & 0xF;
                    uint32_t rt2 = (hw2 >> 8) & 0xF;
                    uint32_t imm8 = hw2 & 0xFF;
                    uint32_t offset = imm8 << 2;
                    uint32_t addr = (rn == 15) ? (pc & ~3u) : emu->regs[rn];
                    if (P) addr = U ? addr + offset : addr - offset;
                    emu->regs[rt] = cortex_emu_read32(emu, addr);
                    emu->regs[rt2] = cortex_emu_read32(emu, addr + 4);
                    if (!P) addr = U ? addr + offset : addr - offset;
                    if (W || !P) emu->regs[rn] = addr;
                    return 2;
                }
            } /* end top5 == 0b11101 */

            /* Load/Store Single — hw1[15:11] == 0b11111 */
            if (top5 == 0x1Fu) {
                uint32_t rn = hw1 & 0xF;
                uint32_t rt = (hw2 >> 12) & 0xF;

                /* PLD/PLI hints (Rt=15) — treat as NOP */
                if (rt == 0xF) {
                    uint32_t h1m = hw1 & 0xFFF0u;
                    if (h1m == 0xF890u || h1m == 0xF810u || h1m == 0xF990u || h1m == 0xF910u || h1m == 0xF8B0u || h1m == 0xF830u ||
                        h1m == 0xF9B0u || h1m == 0xF930u)
                        return 1;
                }
                /* STR.W Rt,[Rn,#imm12] */
                if ((hw1 & 0xFFF0u) == 0xF8C0u) {
                    uint32_t imm12 = hw2 & 0xFFF;
                    cortex_emu_write32(emu, emu->regs[rn] + imm12, emu->regs[rt]);
                    return 2;
                }
                /* LDR.W Rt,[Rn,#imm12] */
                if ((hw1 & 0xFFF0u) == 0xF8D0u) {
                    uint32_t imm12 = hw2 & 0xFFF;
                    uint32_t addr = ((rn == 15) ? (pc & ~3u) : emu->regs[rn]) + imm12;
                    emu->regs[rt] = cortex_emu_read32(emu, addr);
                    if (rt == 15) return ldr_to_pc(emu);
                    return 2;
                }
                /* STRH.W */
                if ((hw1 & 0xFFF0u) == 0xF8A0u) {
                    cortex_emu_write16(emu, emu->regs[rn] + (hw2 & 0xFFF), emu->regs[rt]);
                    return 2;
                }
                /* LDRH.W */
                if ((hw1 & 0xFFF0u) == 0xF8B0u) {
                    emu->regs[rt] = cortex_emu_read16(emu, emu->regs[rn] + (hw2 & 0xFFF));
                    return 2;
                }
                /* STRB.W */
                if ((hw1 & 0xFFF0u) == 0xF880u) {
                    cortex_emu_write8(emu, emu->regs[rn] + (hw2 & 0xFFF), emu->regs[rt]);
                    return 2;
                }
                /* LDRB.W */
                if ((hw1 & 0xFFF0u) == 0xF890u) {
                    emu->regs[rt] = cortex_emu_read8(emu, emu->regs[rn] + (hw2 & 0xFFF));
                    return 2;
                }
                /* LDRSB.W */
                if ((hw1 & 0xFFF0u) == 0xF990u) {
                    uint32_t v = cortex_emu_read8(emu, emu->regs[rn] + (hw2 & 0xFFF));
                    emu->regs[rt] = (v & 0x80) ? (v | 0xFFFFFF00u) : v;
                    return 2;
                }
                /* LDRSH.W */
                if ((hw1 & 0xFFF0u) == 0xF9B0u) {
                    uint32_t v = cortex_emu_read16(emu, emu->regs[rn] + (hw2 & 0xFFF));
                    emu->regs[rt] = (v & 0x8000) ? (v | 0xFFFF0000u) : v;
                    return 2;
                }
                /* Register offset variants */
                if ((hw1 & 0xFFF0u) == 0xF840u && (hw2 & 0x0FC0u) == 0) {
                    uint32_t rm = hw2 & 0xF;
                    uint32_t sh = (hw2 >> 4) & 3;
                    cortex_emu_write32(emu, emu->regs[rn] + (emu->regs[rm] << sh), emu->regs[rt]);
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF850u && (hw2 & 0x0FC0u) == 0) {
                    uint32_t rm = hw2 & 0xF;
                    uint32_t sh = (hw2 >> 4) & 3;
                    uint32_t addr = ((rn == 15) ? (pc & ~3u) : emu->regs[rn]) + (emu->regs[rm] << sh);
                    emu->regs[rt] = cortex_emu_read32(emu, addr);
                    if (rt == 15) {
                        if ((emu->regs[15] & 0xFFFFFFF0u) == 0xFFFFFFF0u) {
                            emu_exit_exception(emu, emu->regs[14]);
                            return 4;
                        }
                        emu->regs[15] &= ~1u;
                    }
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF820u && (hw2 & 0x0FC0u) == 0) {
                    uint32_t offset = emu->regs[hw2 & 15u] << ((hw2 >> 4) & 3u);
                    cortex_emu_write16(emu, emu->regs[rn] + offset, emu->regs[rt]);
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF830u && (hw2 & 0x0FC0u) == 0) {
                    uint32_t rm = hw2 & 0xF;
                    uint32_t sh = (hw2 >> 4) & 3;
                    emu->regs[rt] = cortex_emu_read16(emu, emu->regs[rn] + (emu->regs[rm] << sh));
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF800u && (hw2 & 0x0FC0u) == 0) {
                    uint32_t rm = hw2 & 0xF;
                    uint32_t sh = (hw2 >> 4) & 3;
                    cortex_emu_write8(emu, emu->regs[rn] + (emu->regs[rm] << sh), emu->regs[rt]);
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF810u && (hw2 & 0x0FC0u) == 0) {
                    uint32_t rm = hw2 & 0xF;
                    uint32_t sh = (hw2 >> 4) & 3;
                    emu->regs[rt] = cortex_emu_read8(emu, emu->regs[rn] + (emu->regs[rm] << sh));
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF910u && (hw2 & 0x0FC0u) == 0) {
                    uint32_t rm = hw2 & 0xF;
                    uint32_t sh = (hw2 >> 4) & 3;
                    uint32_t v = cortex_emu_read8(emu, emu->regs[rn] + (emu->regs[rm] << sh));
                    emu->regs[rt] = (v & 0x80) ? (v | 0xFFFFFF00u) : v;
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF930u && (hw2 & 0x0FC0u) == 0) {
                    uint32_t rm = hw2 & 0xF;
                    uint32_t sh = (hw2 >> 4) & 3;
                    uint32_t v = cortex_emu_read16(emu, emu->regs[rn] + (emu->regs[rm] << sh));
                    emu->regs[rt] = (v & 0x8000) ? (v | 0xFFFF0000u) : v;
                    return 2;
                }
                /* Unprivileged variants */
                if ((hw1 & 0xFFF0u) == 0xF840u && (hw2 & 0x0F00u) == 0x0E00u) {
                    cortex_emu_write32(emu, emu->regs[rn] + (hw2 & 0xFF), emu->regs[rt]);
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF850u && (hw2 & 0x0F00u) == 0x0E00u) {
                    emu->regs[rt] = cortex_emu_read32(emu, emu->regs[rn] + (hw2 & 0xFF));
                    if (rt == 15) return ldr_to_pc(emu);
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF800u && (hw2 & 0x0F00u) == 0x0E00u) {
                    cortex_emu_write8(emu, emu->regs[rn] + (hw2 & 0xFF), emu->regs[rt]);
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF810u && (hw2 & 0x0F00u) == 0x0E00u) {
                    emu->regs[rt] = cortex_emu_read8(emu, emu->regs[rn] + (hw2 & 0xFF));
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF820u && (hw2 & 0x0F00u) == 0x0E00u) {
                    cortex_emu_write16(emu, emu->regs[rn] + (hw2 & 0xFF), emu->regs[rt]);
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF830u && (hw2 & 0x0F00u) == 0x0E00u) {
                    emu->regs[rt] = cortex_emu_read16(emu, emu->regs[rn] + (hw2 & 0xFF));
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF910u && (hw2 & 0x0F00u) == 0x0E00u) {
                    uint32_t v = cortex_emu_read8(emu, emu->regs[rn] + (hw2 & 0xFF));
                    emu->regs[rt] = (v & 0x80) ? (v | 0xFFFFFF00u) : v;
                    return 2;
                }
                if ((hw1 & 0xFFF0u) == 0xF930u && (hw2 & 0x0F00u) == 0x0E00u) {
                    uint32_t v = cortex_emu_read16(emu, emu->regs[rn] + (hw2 & 0xFF));
                    emu->regs[rt] = (v & 0x8000) ? (v | 0xFFFF0000u) : v;
                    return 2;
                }
                /* Pre/post-indexed forms */
#define LS32_PP(mask1, read)                                                                                                               \
    if ((hw1 & 0xFFF0u) == (mask1) && (hw2 & 0x0800u) != 0) {                                                                              \
        uint32_t imm8 = hw2 & 0xFF;                                                                                                        \
        uint32_t U = (hw2 >> 9) & 1;                                                                                                       \
        uint32_t P = (hw2 >> 10) & 1;                                                                                                      \
        uint32_t W = (hw2 >> 8) & 1;                                                                                                       \
        uint32_t addr = emu->regs[rn];                                                                                                     \
        uint32_t offset = U ? imm8 : (uint32_t)(-(int32_t)imm8);                                                                           \
        if (P) addr += offset;                                                                                                             \
        read;                                                                                                                              \
        if (!P) addr += offset;                                                                                                            \
        if (W || !P) emu->regs[rn] = addr;                                                                                                 \
        return 2;                                                                                                                          \
    }
                LS32_PP(0xF840u, cortex_emu_write32(emu, addr, emu->regs[rt]))
                LS32_PP(0xF850u, {
                    emu->regs[rt] = cortex_emu_read32(emu, addr);
                    if (rt == 15) {
                        if (W || !P) emu->regs[rn] = P ? addr : addr + offset;
                        return ldr_to_pc(emu);
                    }
                })
                LS32_PP(0xF800u, cortex_emu_write8(emu, addr, emu->regs[rt]))
                LS32_PP(0xF810u, emu->regs[rt] = cortex_emu_read8(emu, addr))
                LS32_PP(0xF820u, cortex_emu_write16(emu, addr, emu->regs[rt]))
                LS32_PP(0xF830u, emu->regs[rt] = cortex_emu_read16(emu, addr))
                LS32_PP(0xF910u, {
                    uint32_t v = cortex_emu_read8(emu, addr);
                    emu->regs[rt] = (v & 0x80) ? (v | 0xFFFFFF00u) : v;
                })
                LS32_PP(0xF930u, {
                    uint32_t v = cortex_emu_read16(emu, addr);
                    emu->regs[rt] = (v & 0x8000) ? (v | 0xFFFF0000u) : v;
                })
#undef LS32_PP
            } /* end top5 == 0b11111 */

            /* Register-based shifts: LSL.W, LSR.W, ASR.W, ROR.W */
            if ((hw1 & 0xFF80u) == 0xFA00u && (hw2 & 0xF0F0u) == 0xF000u) {
                uint32_t shtype = (hw1 >> 5) & 3;
                uint32_t S = (hw1 >> 4) & 1;
                uint32_t rn = hw1 & 0xF;
                uint32_t rd = (hw2 >> 8) & 0xF;
                uint32_t rm = hw2 & 0xF;
                uint32_t rn_val = emu->regs[rn];
                uint32_t amount = emu->regs[rm] & 0xFF;
                uint32_t result = 0;
                int carry = flagC(emu);
                if (shtype == 0) {
                    if (amount == 0)
                        result = rn_val;
                    else if (amount < 32) {
                        result = rn_val << amount;
                        carry = ((rn_val >> (32 - amount)) & 1) != 0;
                    } else if (amount == 32) {
                        result = 0;
                        carry = (rn_val & 1) != 0;
                    } else {
                        result = 0;
                        carry = 0;
                    }
                } else if (shtype == 1) {
                    if (amount == 0)
                        result = rn_val;
                    else if (amount < 32) {
                        result = rn_val >> amount;
                        carry = ((rn_val >> (amount - 1)) & 1) != 0;
                    } else if (amount == 32) {
                        result = 0;
                        carry = (rn_val >> 31) != 0;
                    } else {
                        result = 0;
                        carry = 0;
                    }
                } else if (shtype == 2) {
                    if (amount == 0)
                        result = rn_val;
                    else if (amount < 32) {
                        result = (uint32_t)((int32_t)rn_val >> amount);
                        carry = ((rn_val >> (amount - 1)) & 1) != 0;
                    } else {
                        result = ((rn_val >> 31) != 0) ? 0xFFFFFFFFu : 0u;
                        carry = (rn_val >> 31) != 0;
                    }
                } else {
                    if (amount == 0)
                        result = rn_val;
                    else {
                        uint32_t a = amount & 31;
                        result = a == 0 ? rn_val : ((rn_val >> a) | (rn_val << (32 - a)));
                        carry = (result >> 31) != 0;
                    }
                }
                emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
                return 1;
            }

            /* Data Processing Shifted Register: hw1[15:9] == 0b1110101 */
            if ((hw1 >> 9) == 0x75u) {
                uint32_t op = (hw1 >> 5) & 0xF;
                uint32_t S = (hw1 >> 4) & 1;
                uint32_t rn = hw1 & 0xF;
                uint32_t imm3 = (hw2 >> 12) & 7;
                uint32_t rd = (hw2 >> 8) & 0xF;
                uint32_t imm2 = (hw2 >> 6) & 3;
                uint32_t shtype = (hw2 >> 4) & 3;
                uint32_t rm = hw2 & 0xF;
                uint32_t shiftN = (imm3 << 2) | imm2;
                uint32_t rm_val = emu->regs[rm];
                int carry = flagC(emu);
                if (shtype == 0) {
                    if (shiftN > 0) {
                        carry = ((rm_val >> (32 - shiftN)) & 1) != 0;
                        rm_val <<= shiftN;
                    }
                } else if (shtype == 1) {
                    uint32_t n = (shiftN == 0) ? 32 : shiftN;
                    carry = ((rm_val >> (n - 1)) & 1) != 0;
                    rm_val = (n >= 32) ? 0u : (rm_val >> n);
                } else if (shtype == 2) {
                    uint32_t n = (shiftN == 0) ? 32 : shiftN;
                    carry = (((int32_t)rm_val >> (int)(n - 1)) & 1) != 0;
                    rm_val = (n >= 32) ? (uint32_t)((int32_t)rm_val >> 31) : (uint32_t)((int32_t)rm_val >> (int)n);
                } else {
                    if (shiftN > 0) {
                        rm_val = (rm_val >> shiftN) | (rm_val << (32 - shiftN));
                        carry = (rm_val >> 31) != 0;
                    } else {
                        int prev_carry = carry;
                        carry = (rm_val & 1) != 0;
                        rm_val = (prev_carry ? 0x80000000u : 0u) | (rm_val >> 1);
                    }
                }
                uint32_t rn_val = (rn == 15) ? 0u : emu->regs[rn];
                uint32_t result = 0;
                if (op == 0) {
                    result = rn_val & rm_val;
                    if (rd != 15) emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 1) {
                    result = rn_val & ~rm_val;
                    if (rd != 15) emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 2) {
                    result = (rn == 15) ? rm_val : (rn_val | rm_val);
                    emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 3) {
                    result = (rn == 15) ? ~rm_val : (rn_val | ~rm_val);
                    emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 4) {
                    result = rn_val ^ rm_val;
                    if (rd != 15) emu->regs[rd] = result;
                    if (S) setNZC(emu, result, carry);
                } else if (op == 6 && (emu->cpu_features & EMU_FEATURE_DSP)) {
                    if (shtype < 2)
                        emu->regs[rd] = (rn_val & 0xFFFFu) | (rm_val & 0xFFFF0000u);
                    else
                        emu->regs[rd] = (rn_val & 0xFFFF0000u) | (rm_val & 0xFFFFu);
                } else if (op == 8) {
                    result = S ? addWithCarry(emu, rn_val, rm_val, 0) : addNoFlags(rn_val, rm_val, 0);
                    if (rd != 15) emu->regs[rd] = result;
                } else if (op == 10) {
                    uint32_t c = flagC(emu) ? 1u : 0u;
                    result = S ? addWithCarry(emu, rn_val, rm_val, c) : addNoFlags(rn_val, rm_val, c);
                    if (rd != 15) emu->regs[rd] = result;
                } else if (op == 11) {
                    uint32_t c = flagC(emu) ? 1u : 0u;
                    result = S ? addWithCarry(emu, rn_val, ~rm_val, c) : addNoFlags(rn_val, ~rm_val, c);
                    if (rd != 15) emu->regs[rd] = result;
                } else if (op == 13) {
                    result = S ? addWithCarry(emu, rn_val, ~rm_val, 1) : addNoFlags(rn_val, ~rm_val, 1);
                    if (rd != 15) emu->regs[rd] = result;
                } else if (op == 14) {
                    result = S ? addWithCarry(emu, ~rn_val, rm_val, 1) : addNoFlags(~rn_val, rm_val, 1);
                    if (rd != 15) emu->regs[rd] = result;
                } else
                    return emu_hard_fault(emu, op == 6 ? CORTEX_EMU_FAULT_UNDEFINED_INSN : CORTEX_EMU_FAULT_UNIMPL_32);
                return 1;
            }
        }

        /* Multiply/Accumulate */
        if ((hw1 & 0xFFF0u) == 0xFB00u && (hw2 & 0xF0F0u) == 0xF000u) {
            uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            emu->regs[rd] = (uint32_t)((uint64_t)emu->regs[rn] * emu->regs[rm] & 0xFFFFFFFFu);
            return (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 || emu->device_type == CORTEX_EMU_DEVICE_W600) ? 1u : 2u;
        }
        if ((hw1 & 0xFFF0u) == 0xFB00u && (hw2 & 0x00F0u) == 0x0000u && ((hw2 >> 12) & 0xF) != 0xF) {
            uint32_t rn = hw1 & 0xF, ra = (hw2 >> 12) & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            emu->regs[rd] = emu->regs[ra] + (uint32_t)((uint64_t)emu->regs[rn] * emu->regs[rm]);
            return 2;
        }
        if ((hw1 & 0xFFF0u) == 0xFB00u && (hw2 & 0x00F0u) == 0x0010u) {
            uint32_t rn = hw1 & 0xF, ra = (hw2 >> 12) & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            emu->regs[rd] = emu->regs[ra] - (uint32_t)((uint64_t)emu->regs[rn] * emu->regs[rm]);
            return 2;
        }
        if ((hw1 & 0xFFF0u) == 0xFB80u && (hw2 & 0x00F0u) == 0x0000u) {
            uint32_t rn = hw1 & 0xF, rdlo = (hw2 >> 12) & 0xF, rdhi = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            int64_t res = (int64_t)(int32_t)emu->regs[rn] * (int64_t)(int32_t)emu->regs[rm];
            emu->regs[rdlo] = (uint32_t)(res & 0xFFFFFFFF);
            emu->regs[rdhi] = (uint32_t)((res >> 32) & 0xFFFFFFFF);
            return 2;
        }
        if ((hw1 & 0xFFF0u) == 0xFBA0u && (hw2 & 0x00F0u) == 0x0000u) {
            uint32_t rn = hw1 & 0xF, rdlo = (hw2 >> 12) & 0xF, rdhi = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            uint64_t res = (uint64_t)emu->regs[rn] * emu->regs[rm];
            emu->regs[rdlo] = (uint32_t)(res & 0xFFFFFFFF);
            emu->regs[rdhi] = (uint32_t)((res >> 32) & 0xFFFFFFFF);
            return 2;
        }
        if ((hw1 & 0xFFF0u) == 0xFBC0u && (hw2 & 0x00F0u) == 0x0000u) {
            uint32_t rn = hw1 & 0xF, rdlo = (hw2 >> 12) & 0xF, rdhi = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            int64_t acc = ((int64_t)(uint64_t)emu->regs[rdhi] << 32) | (int64_t)(uint64_t)emu->regs[rdlo];
            int64_t res = acc + (int64_t)(int32_t)emu->regs[rn] * (int64_t)(int32_t)emu->regs[rm];
            emu->regs[rdlo] = (uint32_t)(res & 0xFFFFFFFF);
            emu->regs[rdhi] = (uint32_t)((res >> 32) & 0xFFFFFFFF);
            return 2;
        }
        if ((hw1 & 0xFFF0u) == 0xFBE0u && (hw2 & 0x00F0u) == 0x0000u) {
            uint32_t rn = hw1 & 0xF, rdlo = (hw2 >> 12) & 0xF, rdhi = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            uint64_t acc = ((uint64_t)emu->regs[rdhi] << 32) | (uint64_t)emu->regs[rdlo];
            uint64_t res = acc + (uint64_t)emu->regs[rn] * emu->regs[rm];
            emu->regs[rdlo] = (uint32_t)(res & 0xFFFFFFFF);
            emu->regs[rdhi] = (uint32_t)((res >> 32) & 0xFFFFFFFF);
            return 2;
        }
        if ((hw1 & 0xFFF0u) == 0xFBB0u && (hw2 & 0xF0F0u) == 0xF0F0u) {
            uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            uint32_t num = emu->regs[rn];
            uint32_t div = emu->regs[rm];
            if (div == 0) {
                if (emu->scb_ccr & (1u << 4)) {
                    emu->regs[15] = emu->last_pc;
                    return emu_raise_configurable_fault(emu, 6, 1u << 25, 0, 0, CORTEX_EMU_FAULT_UNDEFINED_INSN);
                }
                emu->regs[rd] = 0;
            } else {
                emu->regs[rd] = num / div;
            }
            if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 || emu->device_type == CORTEX_EMU_DEVICE_W600) return nrf52840_div_cycles(num, div);
            return emu->device_type == CORTEX_EMU_DEVICE_RP2350 ? (div ? (uint32_t)(2 + ((u32_clz(div) > u32_clz(num) ? (u32_clz(div) - u32_clz(num)) : 0) * 3) / 8) : 2u) : 2u;
        }
        if ((hw1 & 0xFFF0u) == 0xFB90u && (hw2 & 0xF0F0u) == 0xF0F0u) {
            uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            int32_t num = (int32_t)emu->regs[rn];
            int32_t div = (int32_t)emu->regs[rm];
            if (div == 0) {
                if (emu->scb_ccr & (1u << 4)) {
                    emu->regs[15] = emu->last_pc;
                    return emu_raise_configurable_fault(emu, 6, 1u << 25, 0, 0, CORTEX_EMU_FAULT_UNDEFINED_INSN);
                }
                emu->regs[rd] = 0;
            } else if (num == INT32_MIN && div == -1) {
                emu->regs[rd] = 0x80000000u;
            } else {
                emu->regs[rd] = (uint32_t)(num / div);
            }
            if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 || emu->device_type == CORTEX_EMU_DEVICE_W600) {
                uint32_t unum = num < 0 ? (uint32_t)(-(int64_t)num) : (uint32_t)num;
                uint32_t udiv = div < 0 ? (uint32_t)(-(int64_t)div) : (uint32_t)div;
                return nrf52840_div_cycles(unum, udiv);
            }
            return 2;
        }
        if ((hw1 & 0xFFF0u) == 0xFAB0u && (hw2 & 0xF0F0u) == 0xF080u) {
            uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            emu->regs[rd] = (uint32_t)u32_clz(emu->regs[rm]);
            return 1;
        }
        if ((hw1 & 0xFFF0u) == 0xFA90u && (hw2 & 0xF0F0u) == 0xF0A0u) {
            uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            uint32_t val = emu->regs[rm], res = 0;
            for (int b = 0; b < 32; b++) {
                res = (res << 1) | (val & 1);
                val >>= 1;
            }
            emu->regs[rd] = res;
            return 1;
        }
        if ((hw1 & 0xFFF0u) == 0xFA90u && (hw2 & 0xF0F0u) == 0xF080u) {
            uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, v = emu->regs[rm];
            emu->regs[rd] = ((v & 0xFF) << 24) | ((v & 0xFF00) << 8) | ((v >> 8) & 0xFF00) | ((v >> 24) & 0xFF);
            return 1;
        }
        if ((hw1 & 0xFFF0u) == 0xFA90u && (hw2 & 0xF0F0u) == 0xF090u) {
            uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, v = emu->regs[rm];
            emu->regs[rd] = ((v & 0x00FF) << 8) | ((v & 0xFF00) >> 8) | ((v & 0x00FF0000) << 8) | ((v & 0xFF000000) >> 8);
            return 1;
        }
        if ((hw1 & 0xFFF0u) == 0xFA90u && (hw2 & 0xF0F0u) == 0xF0B0u) {
            uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, v = emu->regs[rm];
            uint32_t half = ((v & 0xFF) << 8) | ((v >> 8) & 0xFF);
            emu->regs[rd] = (half & 0x8000) ? (half | 0xFFFF0000u) : half;
            return 1;
        }
        /* Saturating arith M4: QADD/QDADD/QSUB/QDSUB */
        if ((hw1 & 0xFFF0u) == 0xFA80u && (hw2 & 0xF0C0u) == 0xF080u && (emu->cpu_features & EMU_FEATURE_DSP)) {
            uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            uint32_t op = (hw2 >> 4) & 3;
            int64_t rn_v = (int64_t)(int32_t)emu->regs[rn], rm_v = (int64_t)(int32_t)emu->regs[rm];
            if (op == 0)
                emu->regs[rd] = signedSat32(emu, rn_v + rm_v);
            else if (op == 1) {
                uint32_t d = signedSat32(emu, rm_v * 2);
                emu->regs[rd] = signedSat32(emu, rn_v + (int64_t)(int32_t)d);
            } else if (op == 2)
                emu->regs[rd] = signedSat32(emu, rn_v - rm_v);
            else {
                uint32_t d = signedSat32(emu, rm_v * 2);
                emu->regs[rd] = signedSat32(emu, rn_v - (int64_t)(int32_t)d);
            }
            return 1;
        }
        /* SEL */
        if ((hw1 & 0xFFF0u) == 0xFAA0u && (hw2 & 0xF0F0u) == 0xF080u && (emu->cpu_features & EMU_FEATURE_DSP)) {
            uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
            uint32_t rn_v = emu->regs[rn], rm_v = emu->regs[rm];
            uint32_t ge = (emu->xpsr >> 16) & 0xF, res = 0;
            res |= (ge & 1) ? (rn_v & 0xFF) : (rm_v & 0xFF);
            res |= (ge & 2) ? (rn_v & 0xFF00) : (rm_v & 0xFF00);
            res |= (ge & 4) ? (rn_v & 0xFF0000) : (rm_v & 0xFF0000);
            res |= (ge & 8) ? (rn_v & 0xFF000000u) : (rm_v & 0xFF000000u);
            emu->regs[rd] = res;
            return 1;
        }
        /* SXTAH/UXTAH */
        if ((hw1 & 0xFFF0u) == 0xFA00u && (hw2 & 0xF0C0u) == 0xF080u && (hw1 & 0xF) != 0xF && (emu->cpu_features & EMU_FEATURE_DSP)) {
            uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, rot = ((hw2 >> 4) & 3) << 3;
            uint32_t v = emu->regs[rm], rotv = rot == 0 ? v : ((v >> rot) | (v << (32 - rot)));
            emu->regs[rd] = emu->regs[rn] + (uint32_t)(int32_t)(int16_t)(rotv & 0xFFFF);
            return 1;
        }
        if ((hw1 & 0xFFF0u) == 0xFA10u && (hw2 & 0xF0C0u) == 0xF080u && (hw1 & 0xF) != 0xF && (emu->cpu_features & EMU_FEATURE_DSP)) {
            uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, rot = ((hw2 >> 4) & 3) << 3;
            uint32_t v = emu->regs[rm], rotv = rot == 0 ? v : ((v >> rot) | (v << (32 - rot)));
            emu->regs[rd] = emu->regs[rn] + (rotv & 0xFFFFu);
            return 1;
        }

        return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
    }
    uint32_t pc = emu->regs[15];

    if (hw1 == 0xFFFF && hw2 == 0xFFFF) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);

    if ((hw1 & 0xff20u) == 0xed00u && (hw2 & 0x0e00u) == 0x0a00u) {
        if (!(emu->cpu_features & EMU_FEATURE_FPU)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_NO_COPROCESSOR);
        uint32_t access = (emu->fpu_cpacr >> 20) & 15u;
        uint32_t base = hw1 & 15u, load = hw1 & 0x10u;
        if (access != 15u && !(access == 5u && (emu->active_exception || !(emu->control & 1u))))
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_NO_COPROCESSOR);
        if (base == 15u && !load) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        uint32_t address = base == 15u ? emu->regs[15] & ~3u : emu->regs[base];
        uint32_t offset = (hw2 & 0xffu) * 4u;
        address = hw1 & 0x80u ? address + offset : address - offset;
        uint32_t is_double = hw2 & 0x0100u;
        if (is_double && (hw1 & 0x40u)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        uint32_t fp_register = (((hw2 >> 12) & 15u) << 1) | (is_double ? 0u : ((hw1 >> 6) & 1u));
        if (load) {
            emu->fpu_registers[fp_register] = cortex_emu_read32(emu, address);
            if (is_double) emu->fpu_registers[fp_register + 1u] = cortex_emu_read32(emu, address + 4u);
        } else {
            cortex_emu_write32(emu, address, emu->fpu_registers[fp_register]);
            if (is_double) cortex_emu_write32(emu, address + 4u, emu->fpu_registers[fp_register + 1u]);
        }
        if (emu->fpu_fpccr & 0x80000000u) emu->control |= 4u;
        return 2;
    }

    if (((hw1 & 0xffb0u) == 0xed20u || (hw1 & 0xffb0u) == 0xecb0u) && (hw2 & 0x0e00u) == 0x0a00u) {
        if (!(emu->cpu_features & EMU_FEATURE_FPU)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_NO_COPROCESSOR);
        uint32_t access = (emu->fpu_cpacr >> 20) & 15u;
        uint32_t is_double = hw2 & 0x0100u;
        uint32_t base = hw1 & 15u, first = (hw2 >> 12) * 2u + (is_double ? 0u : ((hw1 >> 6) & 1u)), count = hw2 & 0xffu;
        if (access != 15u && !(access == 5u && (emu->active_exception || !(emu->control & 1u))))
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_NO_COPROCESSOR);
        if (is_double && ((hw1 & 0x40u) || (count & 1u))) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        if (base == 15u || !count || first + count > 32u) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
        int load = (hw1 & 0x0090u) == 0x0090u;
        uint32_t address = load ? emu->regs[base] : emu->regs[base] - count * 4u;
        for (uint32_t index = 0; index < count; index++) {
            if (load)
                emu->fpu_registers[first + index] = cortex_emu_read32(emu, address + index * 4u);
            else
                cortex_emu_write32(emu, address + index * 4u, emu->fpu_registers[first + index]);
        }
        emu->regs[base] = load ? address + count * 4u : address;
        if (emu->fpu_fpccr & 0x80000000u) emu->control |= 4u;
        return 2;
    }

    if ((hw1 & 0xffe0u) == 0xec40u && (hw2 & 0x0fd0u) == 0x0b10u) {
        if (!(emu->cpu_features & EMU_FEATURE_FPU)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_NO_COPROCESSOR);
        uint32_t access = (emu->fpu_cpacr >> 20) & 15u;
        if (access != 15u && !(access == 5u && (emu->active_exception || !(emu->control & 1u))))
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_NO_COPROCESSOR);
        uint32_t first = (hw2 & 15u) * 2u, low = hw2 >> 12, high = hw1 & 15u;
        if ((hw2 & 0x20u) || low == 15u || high == 15u || ((hw1 & 0x10u) && low == high))
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
        if (hw1 & 0x10u) {
            emu->regs[low] = emu->fpu_registers[first];
            emu->regs[high] = emu->fpu_registers[first + 1u];
        } else {
            emu->fpu_registers[first] = emu->regs[low];
            emu->fpu_registers[first + 1u] = emu->regs[high];
        }
        if (emu->fpu_fpccr & 0x80000000u) emu->control |= 4u;
        return 1;
    }

    int fp_status = (hw1 == 0xeee1u || hw1 == 0xeef1u) && (hw2 & 0x0fffu) == 0x0a10u;
    int fp_sqrt = (hw1 & 0xffbfu) == 0xeeb1u && (hw2 & 0x0fd0u) == 0x0ac0u;
    int fp_compare = (hw1 & 0xffbeu) == 0xeeb4u && (hw2 & 0x0f50u) == 0x0a40u;
    int fp_fused = ((hw1 & 0xffb0u) == 0xee90u || (hw1 & 0xffb0u) == 0xeea0u) && (hw2 & 0x0f10u) == 0x0a00u;
    int fp_accumulate = ((hw1 & 0xffb0u) == 0xee00u || (hw1 & 0xffb0u) == 0xee10u) && (hw2 & 0x0f10u) == 0x0a00u;
    int fp_convert = ((hw1 & 0xffbfu) == 0xeeb8u || (hw1 & 0xffbeu) == 0xeebcu) && (hw2 & 0x0f50u) == 0x0a40u;
    int fp_fixed = (hw1 & 0xffbau) == 0xeebau && (hw2 & 0x0f50u) == 0x0a40u;
    int fp_unary = (hw1 & 0xffbeu) == 0xeeb0u && (hw2 & 0x0f50u) == 0x0a40u && !((hw1 & 1u) && (hw2 & 0x80u));
    if (fp_status || fp_sqrt || fp_compare || fp_fused || fp_accumulate || fp_convert || fp_fixed || fp_unary ||
        ((hw1 & 0xffb0u) == 0xeeb0u && (hw2 & 0x0ff0u) == 0x0a00u) || ((hw1 & 0xffe0u) == 0xee00u && (hw2 & 0x0f7fu) == 0x0a10u) ||
        (((hw1 & 0xffb0u) == 0xee30u || (hw1 & 0xffb0u) == 0xee20u || (hw1 & 0xffb0u) == 0xee80u) && (hw2 & 0x0f10u) == 0x0a00u)) {
        if (!(emu->cpu_features & EMU_FEATURE_FPU)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_NO_COPROCESSOR);
        uint32_t access = (emu->fpu_cpacr >> 20) & 15u;
        if (access != 15u && !(access == 5u && (emu->active_exception || !(emu->control & 1u))))
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_NO_COPROCESSOR);
        if (emu->fpu_fpccr & 0x80000000u) emu->control |= 4u;
        if (fp_fixed) {
            uint32_t destination = (((hw2 >> 12) & 15u) << 1) | ((hw1 >> 6) & 1u);
            uint32_t width = hw2 & 0x80u ? 32u : 16u;
            uint32_t immediate = ((hw2 & 15u) << 1) | ((hw2 >> 5) & 1u);
            if (immediate >= width) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
            emu->fpu_registers[destination] =
                fpu_fixed32(emu, emu->fpu_registers[destination], width, width - immediate, (hw1 & 4u) == 0, (hw1 & 1u) == 0);
            return 1;
        }
        if (fp_convert) {
            uint32_t destination = (((hw2 >> 12) & 15u) << 1) | ((hw1 >> 6) & 1u);
            uint32_t source = ((hw2 & 15u) << 1) | ((hw2 >> 5) & 1u);
            int to_float = (hw1 & 0xffbfu) == 0xeeb8u;
            emu->fpu_registers[destination] = fpu_convert32(emu, emu->fpu_registers[source], to_float,
                                                            to_float ? (hw2 & 0x80u) != 0 : (hw1 & 1u) != 0, (hw2 & 0x80u) != 0);
            return 1;
        }
        if (fp_sqrt || fp_compare) {
            uint32_t destination = (((hw2 >> 12) & 15u) << 1) | ((hw1 >> 6) & 1u);
            uint32_t source = ((hw2 & 15u) << 1) | ((hw2 >> 5) & 1u);
            if (fp_sqrt) {
                emu->fpu_registers[destination] = fpu_arithmetic32(emu, 4u, emu->fpu_registers[source], 0u, 0u);
                return (emu->device_type == CORTEX_EMU_DEVICE_RP2350 || emu->device_type == CORTEX_EMU_DEVICE_NRF52840) ? 14u : 1u;
            } else {
                if ((hw1 & 1u) && (hw2 & 0x2fu)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
                fpu_compare32(emu, emu->fpu_registers[destination], hw1 & 1u ? 0u : emu->fpu_registers[source], (hw2 & 0x80u) != 0);
            }
            return 1;
        }
        if (fp_accumulate) {
            uint32_t destination = (((hw2 >> 12) & 15u) << 1) | ((hw1 >> 6) & 1u);
            uint32_t left = ((hw1 & 15u) << 1) | ((hw2 >> 7) & 1u);
            uint32_t right = ((hw2 & 15u) << 1) | ((hw2 >> 5) & 1u);
            uint32_t product = fpu_arithmetic32(emu, 2u, emu->fpu_registers[left], emu->fpu_registers[right], 0u);
            uint32_t accumulator = emu->fpu_registers[destination];
            if (hw2 & 0x40u) product ^= 0x80000000u;
            if ((hw1 & 0xffb0u) == 0xee10u) accumulator ^= 0x80000000u;
            emu->fpu_registers[destination] = fpu_arithmetic32(emu, 0u, accumulator, product, 0u);
            return 1;
        }
        if (fp_fused) {
            uint32_t destination = (((hw2 >> 12) & 15u) << 1) | ((hw1 >> 6) & 1u);
            uint32_t left = ((hw1 & 15u) << 1) | ((hw2 >> 7) & 1u);
            uint32_t right = ((hw2 & 15u) << 1) | ((hw2 >> 5) & 1u);
            uint32_t left_bits = emu->fpu_registers[left], accumulator = emu->fpu_registers[destination];
            if (hw2 & 0x40u) left_bits ^= 0x80000000u;
            if ((hw1 & 0xffb0u) == 0xee90u) accumulator ^= 0x80000000u;
            emu->fpu_registers[destination] = fpu_arithmetic32(emu, 5u, left_bits, emu->fpu_registers[right], accumulator);
            return 1;
        }
        if (fp_status) {
            uint32_t core_register = hw2 >> 12;
            if (hw1 == 0xeee1u) {
                if (core_register == 15u) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNDEFINED_INSN);
                emu->fpu_fpscr = emu->regs[core_register] & 0xf7c0009fu;
            } else if (core_register == 15u) {
                emu->xpsr = (emu->xpsr & 0x0fffffffu) | (emu->fpu_fpscr & 0xf0000000u);
            } else {
                emu->regs[core_register] = emu->fpu_fpscr;
            }
            return 1;
        }
        if (fp_unary) {
            uint32_t destination = (((hw2 >> 12) & 15u) << 1) | ((hw1 >> 6) & 1u);
            uint32_t source = ((hw2 & 15u) << 1) | ((hw2 >> 5) & 1u);
            uint32_t value = emu->fpu_registers[source];
            if (hw2 & 0x80u) value &= 0x7fffffffu;
            if (hw1 & 1u) value ^= 0x80000000u;
            emu->fpu_registers[destination] = value;
            return 1;
        }
        if ((hw1 & 0xffb0u) == 0xeeb0u) {
            uint32_t immediate = ((hw1 & 15u) << 4) | (hw2 & 15u);
            uint32_t exponent = ((immediate & 0x40u) ? 0x7cu : 0x80u) | ((immediate >> 4) & 3u);
            uint32_t destination = (((hw2 >> 12) & 15u) << 1) | ((hw1 >> 6) & 1u);
            emu->fpu_registers[destination] = ((immediate & 0x80u) << 24) | (exponent << 23) | ((immediate & 15u) << 19);
            return 1;
        }
        if ((hw1 & 0xffe0u) == 0xee00u) {
            uint32_t core_register = (hw2 >> 12) & 15u;
            uint32_t fp_register = ((hw1 & 15u) << 1) | ((hw2 >> 7) & 1u);
            if (core_register == 15u) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
            if (hw1 & 0x10u)
                emu->regs[core_register] = emu->fpu_registers[fp_register];
            else
                emu->fpu_registers[fp_register] = emu->regs[core_register];
            return 1;
        }
        uint32_t destination = (((hw2 >> 12) & 15u) << 1) | ((hw1 >> 6) & 1u);
        uint32_t left = ((hw1 & 15u) << 1) | ((hw2 >> 7) & 1u);
        uint32_t right = ((hw2 & 15u) << 1) | ((hw2 >> 5) & 1u);
        uint32_t operation = hw1 & 0xffb0u;
        if (operation == 0xee80u && (hw2 & 0x40u)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
        uint32_t binary_op = operation == 0xee30u ? ((hw2 & 0x40u) ? 1u : 0u) : operation == 0xee20u ? 2u : 3u;
        emu->fpu_registers[destination] = fpu_arithmetic32(emu, binary_op, emu->fpu_registers[left], emu->fpu_registers[right], 0u);
        if (operation == 0xee20u && (hw2 & 0x40u)) emu->fpu_registers[destination] ^= 0x80000000u;
        return (binary_op == 3u && (emu->device_type == CORTEX_EMU_DEVICE_RP2350 || emu->device_type == CORTEX_EMU_DEVICE_NRF52840)) ? 14u : 1u;
    }

    /* BL / B.W — hw1[15:11] == 0b11110 */
    if ((hw1 >> 11) == 0x1Eu) {
        uint32_t hw2_14 = (hw2 >> 14) & 3;
        uint32_t hw2_12 = (hw2 >> 12) & 1;

        if (hw2_14 == 3 && hw2_12 == 1) {
            /* BL */
            uint32_t S = (hw1 >> 10) & 1;
            uint32_t imm10 = hw1 & 0x3FF;
            uint32_t J1 = (hw2 >> 13) & 1;
            uint32_t J2 = (hw2 >> 11) & 1;
            uint32_t imm11 = hw2 & 0x7FF;
            uint32_t I1 = (~(J1 ^ S)) & 1;
            uint32_t I2 = (~(J2 ^ S)) & 1;
            int32_t offset = (int32_t)((S << 24) | (I1 << 23) | (I2 << 22) | (imm10 << 12) | (imm11 << 1));
            if (S) offset |= (int32_t)0xFE000000;
            emu->regs[14] = pc | 1u;
            emu->regs[15] = (uint32_t)((int32_t)pc + offset);
            return 4;
        }
        if (hw2_14 == 2 && hw2_12 == 1) {
            /* B.W unconditional T4 */
            uint32_t S = (hw1 >> 10) & 1;
            uint32_t imm10 = hw1 & 0x3FF;
            uint32_t J1 = (hw2 >> 13) & 1;
            uint32_t J2 = (hw2 >> 11) & 1;
            uint32_t imm11 = hw2 & 0x7FF;
            uint32_t I1 = (~(J1 ^ S)) & 1;
            uint32_t I2 = (~(J2 ^ S)) & 1;
            int32_t offset = (int32_t)((S << 24) | (I1 << 23) | (I2 << 22) | (imm10 << 12) | (imm11 << 1));
            if (S) offset |= (int32_t)0xFE000000;
            emu->regs[15] = (uint32_t)((int32_t)pc + offset);
            return 3;
        }
        if (hw2_14 == 2 && hw2_12 == 0) {
            /* B<c>.W conditional T3 */
            uint32_t cond = (hw1 >> 6) & 0xF;
            if (cond < 14) {
                if (emu_evaluate_condition(emu, cond)) {
                    uint32_t S = (hw1 >> 10) & 1;
                    uint32_t imm6 = hw1 & 0x3F;
                    uint32_t J1 = (hw2 >> 13) & 1;
                    uint32_t J2 = (hw2 >> 11) & 1;
                    uint32_t imm11 = hw2 & 0x7FF;
                    int32_t offset = (int32_t)((S << 20) | (J2 << 19) | (J1 << 18) | (imm6 << 12) | (imm11 << 1));
                    if (S) offset |= (int32_t)0xFFE00000;
                    emu->regs[15] = (uint32_t)((int32_t)pc + offset);
                }
                return 3;
            }
        }

        /* Data Processing (Modified Immediate) */
        if ((hw1 & 0x0200u) == 0 && (hw2 & 0x8000u) == 0) {
            uint32_t i_bit = (hw1 >> 10) & 1;
            uint32_t op = (hw1 >> 5) & 0xF;
            uint32_t S = (hw1 >> 4) & 1;
            uint32_t rn = hw1 & 0xF;
            uint32_t imm3 = (hw2 >> 12) & 7;
            uint32_t rd = (hw2 >> 8) & 0xF;
            uint32_t imm8 = hw2 & 0xFF;
            uint32_t imm12 = (i_bit << 11) | (imm3 << 8) | imm8;
            uint32_t imm;
            int carry = flagC(emu);
            uint32_t ctrl = imm12 >> 8;
            uint32_t bval = imm12 & 0xFF;
            if (ctrl < 4) {
                if (ctrl == 0)
                    imm = bval;
                else if (ctrl == 1)
                    imm = bval | (bval << 16);
                else if (ctrl == 2)
                    imm = (bval << 8) | (bval << 24);
                else
                    imm = bval | (bval << 8) | (bval << 16) | (bval << 24);
            } else {
                uint32_t unrot = 0x80u | (imm12 & 0x7Fu);
                uint32_t amount = (imm12 >> 7) & 0x1F;
                imm = (unrot >> amount) | (unrot << (32 - amount));
                carry = (imm >> 31) != 0;
            }
            uint32_t rn_val = (rn == 15) ? 0 : emu->regs[rn];
            uint32_t result = 0;
            if (op == 0) {
                result = rn_val & imm;
                if (rd != 15) emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 1) {
                result = rn_val & ~imm;
                if (rd != 15) emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 2) {
                result = (rn == 15) ? imm : (rn_val | imm);
                if (rd != 15) emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 3) {
                result = (rn == 15) ? ~imm : (rn_val | ~imm);
                if (rd != 15) emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 4) {
                result = rn_val ^ imm;
                if (rd != 15) emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 8) {
                result = S ? addWithCarry(emu, rn_val, imm, 0) : addNoFlags(rn_val, imm, 0);
                if (rd != 15) emu->regs[rd] = result;
            } else if (op == 10) {
                uint32_t c = flagC(emu) ? 1u : 0u;
                result = S ? addWithCarry(emu, rn_val, imm, c) : addNoFlags(rn_val, imm, c);
                if (rd != 15) emu->regs[rd] = result;
            } else if (op == 11) {
                uint32_t c = flagC(emu) ? 1u : 0u;
                result = S ? addWithCarry(emu, rn_val, ~imm, c) : addNoFlags(rn_val, ~imm, c);
                if (rd != 15) emu->regs[rd] = result;
            } else if (op == 13) {
                result = S ? addWithCarry(emu, rn_val, ~imm, 1) : addNoFlags(rn_val, ~imm, 1);
                if (rd != 15) emu->regs[rd] = result;
            } else if (op == 14) {
                result = S ? addWithCarry(emu, ~rn_val, imm, 1) : addNoFlags(~rn_val, imm, 1);
                if (rd != 15) emu->regs[rd] = result;
            }
            return 1;
        }

        /* Data Processing (Plain Binary Immediate) */
        if ((hw1 & 0x0200u) != 0 && (hw2 & 0x8000u) == 0) {
            uint32_t i_bit = (hw1 >> 10) & 1;
            uint32_t op = (hw1 >> 4) & 0x1F;
            uint32_t rn = hw1 & 0xF;
            uint32_t imm3 = (hw2 >> 12) & 7;
            uint32_t rd = (hw2 >> 8) & 0xF;
            uint32_t imm8 = hw2 & 0xFF;
            if (op == 0x00) { /* ADDW */
                uint32_t imm12 = (i_bit << 11) | (imm3 << 8) | imm8;
                emu->regs[rd] = emu->regs[rn] + imm12;
                return 1;
            }
            if (op == 0x04) { /* MOVW */
                uint32_t imm4 = hw1 & 0xF;
                uint32_t imm16 = (imm4 << 12) | (i_bit << 11) | (imm3 << 8) | imm8;
                emu->regs[rd] = imm16;
                return 1;
            }
            if (op == 0x0A) { /* SUBW */
                uint32_t imm12 = (i_bit << 11) | (imm3 << 8) | imm8;
                emu->regs[rd] = emu->regs[rn] - imm12;
                return 1;
            }
            if (op == 0x0C) { /* MOVT */
                uint32_t imm4 = hw1 & 0xF;
                uint32_t imm16 = (imm4 << 12) | (i_bit << 11) | (imm3 << 8) | imm8;
                emu->regs[rd] = (emu->regs[rd] & 0xFFFFu) | (imm16 << 16);
                return 1;
            }
            /* SSAT */
            if ((op & 0x1D) == 0x10) {
                uint32_t sh = (op >> 1) & 1;
                uint32_t shiftN = (imm3 << 2) | ((hw2 >> 6) & 3);
                uint32_t sat_imm = hw2 & 0x1F;
                int32_t val = (int32_t)emu->regs[rn];
                if (sh) {
                    val = (shiftN == 0) ? (val >> 31) : (val >> shiftN);
                } else {
                    val <<= shiftN;
                }
                int32_t mx = (int32_t)((1u << sat_imm) - 1);
                int32_t mn = -(int32_t)(1u << sat_imm);
                if (val > mx) {
                    emu->regs[rd] = (uint32_t)mx;
                    emu->xpsr |= (1u << 27);
                } else if (val < mn) {
                    emu->regs[rd] = (uint32_t)mn;
                    emu->xpsr |= (1u << 27);
                } else
                    emu->regs[rd] = (uint32_t)val;
                return 1;
            }
            /* USAT */
            if ((op & 0x1D) == 0x18) {
                uint32_t sh = (op >> 1) & 1;
                uint32_t shiftN = (imm3 << 2) | ((hw2 >> 6) & 3);
                uint32_t sat_imm = hw2 & 0x1F;
                int32_t val = (int32_t)emu->regs[rn];
                if (sh) {
                    val = (shiftN == 0) ? (val >> 31) : (val >> shiftN);
                } else {
                    val <<= shiftN;
                }
                int32_t mx = (int32_t)((1u << sat_imm) - 1);
                if (val > mx) {
                    emu->regs[rd] = (uint32_t)mx;
                    emu->xpsr |= (1u << 27);
                } else if (val < 0) {
                    emu->regs[rd] = 0;
                    emu->xpsr |= (1u << 27);
                } else
                    emu->regs[rd] = (uint32_t)val;
                return 1;
            }
        }
    } /* end hw1[15:11] == 11110 */

    /* UBFX */
    if ((hw1 & 0xFFF0u) == 0xF3C0u && (hw2 & 0x8000u) == 0) {
        uint32_t rn = hw1 & 0xF;
        uint32_t imm3 = (hw2 >> 12) & 7;
        uint32_t rd = (hw2 >> 8) & 0xF;
        uint32_t imm2 = (hw2 >> 6) & 3;
        uint32_t widthm1 = hw2 & 0x1F;
        uint32_t lsb = (imm3 << 2) | imm2;
        uint32_t width = widthm1 + 1;
        uint32_t mask = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
        emu->regs[rd] = (emu->regs[rn] >> lsb) & mask;
        return 1;
    }
    /* SBFX */
    if ((hw1 & 0xFFF0u) == 0xF340u && (hw2 & 0x8000u) == 0) {
        uint32_t rn = hw1 & 0xF;
        uint32_t imm3 = (hw2 >> 12) & 7;
        uint32_t rd = (hw2 >> 8) & 0xF;
        uint32_t imm2 = (hw2 >> 6) & 3;
        uint32_t widthm1 = hw2 & 0x1F;
        uint32_t lsb = (imm3 << 2) | imm2;
        uint32_t width = widthm1 + 1;
        uint32_t mask = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
        uint32_t val = (emu->regs[rn] >> lsb) & mask;
        if (val & (1u << (width - 1))) val |= ~mask;
        emu->regs[rd] = val;
        return 1;
    }
    /* BFI / BFC */
    if ((hw1 & 0xFFF0u) == 0xF360u && (hw2 & 0x8000u) == 0) {
        uint32_t rn = hw1 & 0xF;
        uint32_t imm3 = (hw2 >> 12) & 7;
        uint32_t rd = (hw2 >> 8) & 0xF;
        uint32_t imm2 = (hw2 >> 6) & 3;
        uint32_t msb = hw2 & 0x1F;
        uint32_t lsb = (imm3 << 2) | imm2;
        uint32_t width = msb - lsb + 1;
        uint32_t mask = (width >= 32) ? 0xFFFFFFFFu : ((1u << width) - 1u);
        uint32_t rd_val = emu->regs[rd];
        uint32_t src_val = (rn == 15) ? 0u : emu->regs[rn];
        emu->regs[rd] = (rd_val & ~(mask << lsb)) | ((src_val & mask) << lsb);
        return 1;
    }

    /* MRS */
    if (hw1 == 0xF3EFu && (hw2 & 0xF000u) == 0x8000u) {
        uint32_t rd = (hw2 >> 8) & 0xF;
        uint32_t sysreg = hw2 & 0xFF;
        uint32_t val = 0;
        if (sysreg == 0)
            val = emu->xpsr & 0xF80F0000u;
        else if (sysreg <= 3 || sysreg == 6)
            val = emu->xpsr;
        else if (sysreg == 5)
            val = emu->xpsr & 0x1FF;
        else if (sysreg == 8)
            val = emu->active_exception || !(emu->control & 2u) ? emu->regs[13] : emu->msp;
        else if (sysreg == 9)
            val = !emu->active_exception && (emu->control & 2u) ? emu->regs[13] : emu->psp;
        else if (sysreg == 10 && emu_is_v8m(emu) && (emu->active_exception || !(emu->control & 1u)))
            val = emu->msplim;
        else if (sysreg == 11 && emu_is_v8m(emu) && (emu->active_exception || !(emu->control & 1u)))
            val = emu->psplim;
        else if (sysreg == 16)
            val = emu->primask;
        else if (sysreg == 17 || sysreg == 18)
            val = emu->basepri;
        else if (sysreg == 19)
            val = emu->faultmask;
        else if (sysreg == 20)
            val = emu->control;
        else if (emu_is_v8m(emu) && !emu->tz_nonsecure) {
            if (sysreg == 0x88u) val = emu->msp_ns;
            else if (sysreg == 0x89u) val = emu->psp_ns;
            else if (sysreg == 0x8au) val = emu->msplim_ns;
            else if (sysreg == 0x8bu) val = emu->psplim_ns;
            else if (sysreg == 0x90u) val = emu->primask_ns;
            else if (sysreg == 0x91u || sysreg == 0x92u) val = emu->basepri_ns;
            else if (sysreg == 0x93u) val = emu->faultmask_ns;
            else if (sysreg == 0x94u) val = emu->control_ns;
        }
        emu->regs[rd] = val;
        return 2;
    }
    /* ARMv8-M TT / TTT / TTA / TTAT (Test Target) */
    if (emu_is_v8m(emu) && (hw1 & 0xfff0u) == 0xe840u && (hw2 & 0xf03fu) == 0xf000u) {
        uint32_t address = emu->regs[hw1 & 0xfu];
        uint32_t destination = (hw2 >> 8) & 0xfu;
        if (destination >= 13u) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
        if (address == 0 && !(emu->sau_ctrl & 3u)) {
            emu->regs[destination] = 0x00430000u;
            return 1;
        }
        uint32_t tt = 0x00030000u; /* R | RW */
        int is_secure = 1;
        int sr_valid = 0;
        uint32_t sregion = 0;
        if (emu->sau_ctrl & 1u) {
            for (unsigned r = 0; r < 8u; ++r) {
                uint32_t rlar = emu->sau_rlar[r];
                if (!(rlar & 1u)) continue;
                uint32_t base = emu->sau_rbar[r] & ~31u;
                uint32_t limit = rlar | 31u;
                if (address >= base && address <= limit) {
                    sr_valid = 1;
                    sregion = r;
                    is_secure = (rlar & 2u) != 0; /* NSC bit: 1=Secure NSC, 0=Non-Secure */
                    break;
                }
            }
        } else if (emu->sau_ctrl & 2u) {
            /* ALLNS = 1 */
            is_secure = 0;
        }
        if (is_secure) tt |= (1u << 22); /* S bit */
        else tt |= (3u << 20);           /* NSR | NSRW */
        if (sr_valid) tt |= (1u << 17) | ((sregion & 0xffu) << 8); /* SRVALID | SREGION */
        emu->regs[destination] = tt;
        return 1;
    }
    /* MSR */
    if ((hw1 & 0xFFF0u) == 0xF380u && (hw2 & 0xFF00u) == 0x8800u) {
        uint32_t rn = hw1 & 0xF;
        uint32_t sysreg = hw2 & 0xFF;
        uint32_t val = emu->regs[rn];
        if (sysreg == 0)
            emu->xpsr = (emu->xpsr & 0x07FFFFFFu) | (val & 0xF8000000u);
        else if (sysreg == 8) {
            if (emu->active_exception || !(emu->control & 2u))
                emu->regs[13] = val;
            else
                emu->msp = val;
        } else if (sysreg == 9) {
            if (!emu->active_exception && (emu->control & 2u))
                emu->regs[13] = val;
            else
                emu->psp = val;
        } else if (sysreg == 10 && emu_is_v8m(emu)) {
            if (emu->active_exception || !(emu->control & 1u)) emu->msplim = val & ~7u;
        } else if (sysreg == 11 && emu_is_v8m(emu)) {
            if (emu->active_exception || !(emu->control & 1u)) emu->psplim = val & ~7u;
        } else if (sysreg == 16)
            emu->primask = val & 1;
        else if (sysreg == 17)
            emu->basepri = val & 0xFF;
        else if (sysreg == 18) {
            uint32_t masked = val & 0xFFu;
            if (masked && (!emu->basepri || masked < emu->basepri)) emu->basepri = masked;
        } else if (sysreg == 19)
            emu->faultmask = val & 1;
        else if (sysreg == 20) {
            if (!emu->active_exception && ((emu->control ^ val) & 2u)) {
                if (val & 2u) {
                    emu->msp = emu->regs[13];
                    emu->regs[13] = emu->psp;
                } else {
                    emu->psp = emu->regs[13];
                    emu->regs[13] = emu->msp;
                }
            }
            emu->control = val & ((emu->cpu_features & EMU_FEATURE_FPU) ? 7u : 3u);
        } else if (emu_is_v8m(emu) && !emu->tz_nonsecure) {
            if (sysreg == 0x88u) emu->msp_ns = val;
            else if (sysreg == 0x89u) emu->psp_ns = val;
            else if (sysreg == 0x8au) emu->msplim_ns = val & ~7u;
            else if (sysreg == 0x8bu) emu->psplim_ns = val & ~7u;
            else if (sysreg == 0x90u) emu->primask_ns = val & 1u;
            else if (sysreg == 0x91u) emu->basepri_ns = val & 0xffu;
            else if (sysreg == 0x93u) emu->faultmask_ns = val & 1u;
            else if (sysreg == 0x94u) emu->control_ns = val & 7u;
        }
        return 2;
    }
    /* ISB/DSB/DMB/NOP.W/CLREX */
    if ((hw1 & 0xFFE0u) == 0xF3A0u && (hw2 & 0x8000u) != 0) return 1;
    if (hw1 == 0xF3BFu && hw2 == 0x8F2Fu) return 1;

    /* Load/Store Multiple — hw1[15:11] == 0b11101 */
    {
        uint32_t top5 = hw1 >> 11;
        if (top5 == 0x1Du) {
            /* STMIA.W */
            if ((hw1 & 0xFFD0u) == 0xE880u) {
                uint32_t rn = hw1 & 0xF;
                uint32_t W = (hw1 >> 5) & 1;
                uint32_t addr = emu->regs[rn];
                for (uint32_t i = 0; i < 16; i++) {
                    if (hw2 & (1u << i)) {
                        cortex_emu_write32(emu, addr, emu->regs[i]);
                        addr += 4;
                    }
                }
                if (W) emu->regs[rn] = addr;
                return 2;
            }
            /* LDMIA.W / POP.W */
            if ((hw1 & 0xFFD0u) == 0xE890u) {
                uint32_t rn = hw1 & 0xF;
                uint32_t W = (hw1 >> 5) & 1;
                uint32_t addr = emu->regs[rn];
                for (uint32_t i = 0; i < 16; i++) {
                    if (hw2 & (1u << i)) {
                        emu->regs[i] = cortex_emu_read32(emu, addr);
                        addr += 4;
                    }
                }
                if (W && !(hw2 & (1u << rn))) emu->regs[rn] = addr;
                if (hw2 & 0x8000u) {
                    uint32_t new_pc = emu->regs[15];
                    if ((new_pc & 0xFFFFFFE0u) == 0xFFFFFFE0u) {
                        emu_exit_exception(emu, new_pc);
                        return 4;
                    }
                    emu->regs[15] = new_pc & ~1u;
                }
                return 2;
            }
            /* STMDB / PUSH.W */
            if ((hw1 & 0xFFD0u) == 0xE900u) {
                uint32_t rn = hw1 & 0xF;
                uint32_t W = (hw1 >> 5) & 1;
                uint32_t count = 0;
                for (uint32_t i = 0; i < 16; i++)
                    if (hw2 & (1u << i)) count++;
                uint32_t addr = emu->regs[rn] - count * 4;
                if (rn == 13u && W && emu_check_stack_overflow(emu, addr)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_STACK_OVERFLOW);
                if (W) emu->regs[rn] = addr;
                for (uint32_t i = 0; i < 16; i++) {
                    if (hw2 & (1u << i)) {
                        cortex_emu_write32(emu, addr, emu->regs[i]);
                        addr += 4;
                    }
                }
                return 2;
            }
            /* LDMDB */
            if ((hw1 & 0xFFD0u) == 0xE910u) {
                uint32_t rn = hw1 & 0xF;
                uint32_t W = (hw1 >> 5) & 1;
                uint32_t count = 0;
                for (uint32_t i = 0; i < 16; i++)
                    if (hw2 & (1u << i)) count++;
                uint32_t addr = emu->regs[rn] - count * 4;
                if (W) emu->regs[rn] = addr;
                for (uint32_t i = 0; i < 16; i++) {
                    if (hw2 & (1u << i)) {
                        emu->regs[i] = cortex_emu_read32(emu, addr);
                        addr += 4;
                    }
                }
                if (hw2 & 0x8000u) {
                    uint32_t new_pc = emu->regs[15];
                    if ((new_pc & 0xFFFFFFE0u) == 0xFFFFFFE0u) {
                        emu_exit_exception(emu, new_pc);
                        return 4;
                    }
                    emu->regs[15] = new_pc & ~1u;
                }
                return 2;
            }
            /* STREX */
            if ((hw1 & 0xFFF0u) == 0xE840u) {
                if (emu->core_type == CORTEX_EMU_CORE_M33) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
                uint32_t rn = hw1 & 0xF;
                uint32_t rt = (hw2 >> 12) & 0xF;
                uint32_t rd = (hw2 >> 8) & 0xF;
                uint32_t imm8 = hw2 & 0xFF;
                cortex_emu_write32(emu, emu->regs[rn] + (imm8 << 2), emu->regs[rt]);
                emu->regs[rd] = 0;
                return 2;
            }
            /* LDREX */
            if ((hw1 & 0xFFF0u) == 0xE850u && (hw2 & 0x0F00u) == 0x0F00u) {
                if (emu->core_type == CORTEX_EMU_CORE_M33) return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
                uint32_t rn = hw1 & 0xF;
                uint32_t rt = (hw2 >> 12) & 0xF;
                uint32_t imm8 = hw2 & 0xFF;
                emu->regs[rt] = cortex_emu_read32(emu, emu->regs[rn] + (imm8 << 2));
                return 2;
            }
            /* STREXB */
            if ((hw1 & 0xFFF0u) == 0xE8C0u && (hw2 & 0x0FF0u) == 0x0F40u) {
                uint32_t rn = hw1 & 0xF;
                uint32_t rt = (hw2 >> 12) & 0xF;
                uint32_t rd = hw2 & 0xF;
                cortex_emu_write8(emu, emu->regs[rn], emu->regs[rt]);
                emu->regs[rd] = 0;
                return 2;
            }
            /* STREXH */
            if ((hw1 & 0xFFF0u) == 0xE8C0u && (hw2 & 0x0FF0u) == 0x0F50u) {
                uint32_t rn = hw1 & 0xF;
                uint32_t rt = (hw2 >> 12) & 0xF;
                uint32_t rd = hw2 & 0xF;
                cortex_emu_write16(emu, emu->regs[rn], emu->regs[rt]);
                emu->regs[rd] = 0;
                return 2;
            }
            /* LDREXB */
            if ((hw1 & 0xFFF0u) == 0xE8D0u && (hw2 & 0x0FFFu) == 0x0F4Fu) {
                uint32_t rn = hw1 & 0xF;
                uint32_t rt = (hw2 >> 12) & 0xF;
                emu->regs[rt] = cortex_emu_read8(emu, emu->regs[rn]);
                return 2;
            }
            /* LDREXH */
            if ((hw1 & 0xFFF0u) == 0xE8D0u && (hw2 & 0x0FFFu) == 0x0F5Fu) {
                uint32_t rn = hw1 & 0xF;
                uint32_t rt = (hw2 >> 12) & 0xF;
                emu->regs[rt] = cortex_emu_read16(emu, emu->regs[rn]);
                return 2;
            }
            /* TBB / TBH */
            if ((hw1 & 0xFFF0u) == 0xE8D0u && (hw2 & 0xFFE0u) == 0xF000u) {
                uint32_t rn = hw1 & 0xF;
                uint32_t rm = hw2 & 0xF;
                uint32_t H = (hw2 >> 4) & 1;
                uint32_t base = (rn == 15) ? pc : emu->regs[rn];
                uint32_t rm_val = emu->regs[rm];
                if (H) {
                    uint32_t hv = cortex_emu_read16(emu, base + rm_val * 2);
                    emu->regs[15] = pc + hv * 2;
                } else {
                    uint32_t bv = cortex_emu_read8(emu, base + rm_val);
                    emu->regs[15] = pc + bv * 2;
                }
                return 2;
            }
            /* STRD immediate */
            if ((hw1 & 0xFE50u) == 0xE840u) {
                uint32_t P = (hw1 >> 8) & 1;
                uint32_t U = (hw1 >> 7) & 1;
                uint32_t W = (hw1 >> 5) & 1;
                uint32_t rn = hw1 & 0xF;
                uint32_t rt = (hw2 >> 12) & 0xF;
                uint32_t rt2 = (hw2 >> 8) & 0xF;
                uint32_t imm8 = hw2 & 0xFF;
                uint32_t offset = imm8 << 2;
                uint32_t addr = emu->regs[rn];
                if (P) addr = U ? addr + offset : addr - offset;
                cortex_emu_write32(emu, addr, emu->regs[rt]);
                cortex_emu_write32(emu, addr + 4, emu->regs[rt2]);
                if (!P) addr = U ? addr + offset : addr - offset;
                if (W || !P) emu->regs[rn] = addr;
                return 2;
            }
            /* LDRD immediate */
            if ((hw1 & 0xFE50u) == 0xE850u) {
                uint32_t P = (hw1 >> 8) & 1;
                uint32_t U = (hw1 >> 7) & 1;
                uint32_t W = (hw1 >> 5) & 1;
                uint32_t rn = hw1 & 0xF;
                uint32_t rt = (hw2 >> 12) & 0xF;
                uint32_t rt2 = (hw2 >> 8) & 0xF;
                uint32_t imm8 = hw2 & 0xFF;
                uint32_t offset = imm8 << 2;
                uint32_t addr = (rn == 15) ? (pc & ~3u) : emu->regs[rn];
                if (P) addr = U ? addr + offset : addr - offset;
                emu->regs[rt] = cortex_emu_read32(emu, addr);
                emu->regs[rt2] = cortex_emu_read32(emu, addr + 4);
                if (!P) addr = U ? addr + offset : addr - offset;
                if (W || !P) emu->regs[rn] = addr;
                return 2;
            }
        } /* end top5 == 0b11101 */

        /* Load/Store Single — hw1[15:11] == 0b11111 */
        if (top5 == 0x1Fu) {
            uint32_t rn = hw1 & 0xF;
            uint32_t rt = (hw2 >> 12) & 0xF;

            /* PLD/PLI hints (Rt=15) — treat as NOP */
            if (rt == 0xF) {
                uint32_t h1m = hw1 & 0xFFF0u;
                if (h1m == 0xF890u || h1m == 0xF810u || h1m == 0xF990u || h1m == 0xF910u || h1m == 0xF8B0u || h1m == 0xF830u ||
                    h1m == 0xF9B0u || h1m == 0xF930u)
                    return 1;
            }
            /* STR.W Rt,[Rn,#imm12] */
            if ((hw1 & 0xFFF0u) == 0xF8C0u) {
                uint32_t imm12 = hw2 & 0xFFF;
                cortex_emu_write32(emu, emu->regs[rn] + imm12, emu->regs[rt]);
                return 2;
            }
            /* LDR.W Rt,[Rn,#imm12] */
            if ((hw1 & 0xFFF0u) == 0xF8D0u) {
                uint32_t imm12 = hw2 & 0xFFF;
                uint32_t addr = ((rn == 15) ? (pc & ~3u) : emu->regs[rn]) + imm12;
                emu->regs[rt] = cortex_emu_read32(emu, addr);
                if (rt == 15) return ldr_to_pc(emu);
                return 2;
            }
            /* STRH.W */
            if ((hw1 & 0xFFF0u) == 0xF8A0u) {
                cortex_emu_write16(emu, emu->regs[rn] + (hw2 & 0xFFF), emu->regs[rt]);
                return 2;
            }
            /* LDRH.W */
            if ((hw1 & 0xFFF0u) == 0xF8B0u) {
                emu->regs[rt] = cortex_emu_read16(emu, emu->regs[rn] + (hw2 & 0xFFF));
                return 2;
            }
            /* STRB.W */
            if ((hw1 & 0xFFF0u) == 0xF880u) {
                cortex_emu_write8(emu, emu->regs[rn] + (hw2 & 0xFFF), emu->regs[rt]);
                return 2;
            }
            /* LDRB.W */
            if ((hw1 & 0xFFF0u) == 0xF890u) {
                emu->regs[rt] = cortex_emu_read8(emu, emu->regs[rn] + (hw2 & 0xFFF));
                return 2;
            }
            /* LDRSB.W */
            if ((hw1 & 0xFFF0u) == 0xF990u) {
                uint32_t v = cortex_emu_read8(emu, emu->regs[rn] + (hw2 & 0xFFF));
                emu->regs[rt] = (v & 0x80) ? (v | 0xFFFFFF00u) : v;
                return 2;
            }
            /* LDRSH.W */
            if ((hw1 & 0xFFF0u) == 0xF9B0u) {
                uint32_t v = cortex_emu_read16(emu, emu->regs[rn] + (hw2 & 0xFFF));
                emu->regs[rt] = (v & 0x8000) ? (v | 0xFFFF0000u) : v;
                return 2;
            }
            /* Register offset variants */
            if ((hw1 & 0xFFF0u) == 0xF840u && (hw2 & 0x0FC0u) == 0) {
                uint32_t rm = hw2 & 0xF;
                uint32_t sh = (hw2 >> 4) & 3;
                cortex_emu_write32(emu, emu->regs[rn] + (emu->regs[rm] << sh), emu->regs[rt]);
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF850u && (hw2 & 0x0FC0u) == 0) {
                uint32_t rm = hw2 & 0xF;
                uint32_t sh = (hw2 >> 4) & 3;
                uint32_t addr = ((rn == 15) ? (pc & ~3u) : emu->regs[rn]) + (emu->regs[rm] << sh);
                emu->regs[rt] = cortex_emu_read32(emu, addr);
                if (rt == 15) {
                    if ((emu->regs[15] & 0xFFFFFFE0u) == 0xFFFFFFE0u) {
                        emu_exit_exception(emu, emu->regs[15]);
                        return 4;
                    }
                    emu->regs[15] &= ~1u;
                }
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF820u && (hw2 & 0x0FC0u) == 0) {
                uint32_t offset = emu->regs[hw2 & 15u] << ((hw2 >> 4) & 3u);
                cortex_emu_write16(emu, emu->regs[rn] + offset, emu->regs[rt]);
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF830u && (hw2 & 0x0FC0u) == 0) {
                uint32_t rm = hw2 & 0xF;
                uint32_t sh = (hw2 >> 4) & 3;
                emu->regs[rt] = cortex_emu_read16(emu, emu->regs[rn] + (emu->regs[rm] << sh));
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF800u && (hw2 & 0x0FC0u) == 0) {
                uint32_t rm = hw2 & 0xF;
                uint32_t sh = (hw2 >> 4) & 3;
                cortex_emu_write8(emu, emu->regs[rn] + (emu->regs[rm] << sh), emu->regs[rt]);
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF810u && (hw2 & 0x0FC0u) == 0) {
                uint32_t rm = hw2 & 0xF;
                uint32_t sh = (hw2 >> 4) & 3;
                emu->regs[rt] = cortex_emu_read8(emu, emu->regs[rn] + (emu->regs[rm] << sh));
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF910u && (hw2 & 0x0FC0u) == 0) {
                uint32_t rm = hw2 & 0xF;
                uint32_t sh = (hw2 >> 4) & 3;
                uint32_t v = cortex_emu_read8(emu, emu->regs[rn] + (emu->regs[rm] << sh));
                emu->regs[rt] = (v & 0x80) ? (v | 0xFFFFFF00u) : v;
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF930u && (hw2 & 0x0FC0u) == 0) {
                uint32_t rm = hw2 & 0xF;
                uint32_t sh = (hw2 >> 4) & 3;
                uint32_t v = cortex_emu_read16(emu, emu->regs[rn] + (emu->regs[rm] << sh));
                emu->regs[rt] = (v & 0x8000) ? (v | 0xFFFF0000u) : v;
                return 2;
            }
            /* Unprivileged variants */
            if ((hw1 & 0xFFF0u) == 0xF840u && (hw2 & 0x0F00u) == 0x0E00u) {
                cortex_emu_write32(emu, emu->regs[rn] + (hw2 & 0xFF), emu->regs[rt]);
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF850u && (hw2 & 0x0F00u) == 0x0E00u) {
                emu->regs[rt] = cortex_emu_read32(emu, emu->regs[rn] + (hw2 & 0xFF));
                if (rt == 15) return ldr_to_pc(emu);
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF800u && (hw2 & 0x0F00u) == 0x0E00u) {
                cortex_emu_write8(emu, emu->regs[rn] + (hw2 & 0xFF), emu->regs[rt]);
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF810u && (hw2 & 0x0F00u) == 0x0E00u) {
                emu->regs[rt] = cortex_emu_read8(emu, emu->regs[rn] + (hw2 & 0xFF));
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF820u && (hw2 & 0x0F00u) == 0x0E00u) {
                cortex_emu_write16(emu, emu->regs[rn] + (hw2 & 0xFF), emu->regs[rt]);
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF830u && (hw2 & 0x0F00u) == 0x0E00u) {
                emu->regs[rt] = cortex_emu_read16(emu, emu->regs[rn] + (hw2 & 0xFF));
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF910u && (hw2 & 0x0F00u) == 0x0E00u) {
                uint32_t v = cortex_emu_read8(emu, emu->regs[rn] + (hw2 & 0xFF));
                emu->regs[rt] = (v & 0x80) ? (v | 0xFFFFFF00u) : v;
                return 2;
            }
            if ((hw1 & 0xFFF0u) == 0xF930u && (hw2 & 0x0F00u) == 0x0E00u) {
                uint32_t v = cortex_emu_read16(emu, emu->regs[rn] + (hw2 & 0xFF));
                emu->regs[rt] = (v & 0x8000) ? (v | 0xFFFF0000u) : v;
                return 2;
            }
            /* Pre/post-indexed forms */
#define LS32_PP(mask1, read)                                                                                                               \
    if ((hw1 & 0xFFF0u) == (mask1) && (hw2 & 0x0800u) != 0) {                                                                              \
        uint32_t imm8 = hw2 & 0xFF;                                                                                                        \
        uint32_t U = (hw2 >> 9) & 1;                                                                                                       \
        uint32_t P = (hw2 >> 10) & 1;                                                                                                      \
        uint32_t W = (hw2 >> 8) & 1;                                                                                                       \
        uint32_t addr = emu->regs[rn];                                                                                                     \
        uint32_t offset = U ? imm8 : (uint32_t)(-(int32_t)imm8);                                                                           \
        if (P) addr += offset;                                                                                                             \
        read;                                                                                                                              \
        if (!P) addr += offset;                                                                                                            \
        if (W || !P) emu->regs[rn] = addr;                                                                                                 \
        return 2;                                                                                                                          \
    }
            LS32_PP(0xF840u, cortex_emu_write32(emu, addr, emu->regs[rt]))
            LS32_PP(0xF850u, {
                emu->regs[rt] = cortex_emu_read32(emu, addr);
                if (rt == 15) {
                    if (W || !P) emu->regs[rn] = P ? addr : addr + offset;
                    return ldr_to_pc(emu);
                }
            })
            LS32_PP(0xF800u, cortex_emu_write8(emu, addr, emu->regs[rt]))
            LS32_PP(0xF810u, emu->regs[rt] = cortex_emu_read8(emu, addr))
            LS32_PP(0xF820u, cortex_emu_write16(emu, addr, emu->regs[rt]))
            LS32_PP(0xF830u, emu->regs[rt] = cortex_emu_read16(emu, addr))
            LS32_PP(0xF910u, {
                uint32_t v = cortex_emu_read8(emu, addr);
                emu->regs[rt] = (v & 0x80) ? (v | 0xFFFFFF00u) : v;
            })
            LS32_PP(0xF930u, {
                uint32_t v = cortex_emu_read16(emu, addr);
                emu->regs[rt] = (v & 0x8000) ? (v | 0xFFFF0000u) : v;
            })
#undef LS32_PP
        } /* end top5 == 0b11111 */

        /* Register-based shifts: LSL.W, LSR.W, ASR.W, ROR.W */
        if ((hw1 & 0xFF80u) == 0xFA00u && (hw2 & 0xF0F0u) == 0xF000u) {
            uint32_t shtype = (hw1 >> 5) & 3;
            uint32_t S = (hw1 >> 4) & 1;
            uint32_t rn = hw1 & 0xF;
            uint32_t rd = (hw2 >> 8) & 0xF;
            uint32_t rm = hw2 & 0xF;
            uint32_t rn_val = emu->regs[rn];
            uint32_t amount = emu->regs[rm] & 0xFF;
            uint32_t result = 0;
            int carry = flagC(emu);
            if (shtype == 0) {
                if (amount == 0)
                    result = rn_val;
                else if (amount < 32) {
                    result = rn_val << amount;
                    carry = ((rn_val >> (32 - amount)) & 1) != 0;
                } else if (amount == 32) {
                    result = 0;
                    carry = (rn_val & 1) != 0;
                } else {
                    result = 0;
                    carry = 0;
                }
            } else if (shtype == 1) {
                if (amount == 0)
                    result = rn_val;
                else if (amount < 32) {
                    result = rn_val >> amount;
                    carry = ((rn_val >> (amount - 1)) & 1) != 0;
                } else if (amount == 32) {
                    result = 0;
                    carry = (rn_val >> 31) != 0;
                } else {
                    result = 0;
                    carry = 0;
                }
            } else if (shtype == 2) {
                if (amount == 0)
                    result = rn_val;
                else if (amount < 32) {
                    result = (uint32_t)((int32_t)rn_val >> amount);
                    carry = ((rn_val >> (amount - 1)) & 1) != 0;
                } else {
                    result = ((rn_val >> 31) != 0) ? 0xFFFFFFFFu : 0u;
                    carry = (rn_val >> 31) != 0;
                }
            } else {
                if (amount == 0)
                    result = rn_val;
                else {
                    uint32_t a = amount & 31;
                    result = a == 0 ? rn_val : ((rn_val >> a) | (rn_val << (32 - a)));
                    carry = (result >> 31) != 0;
                }
            }
            emu->regs[rd] = result;
            if (S) setNZC(emu, result, carry);
            return 1;
        }

        /* Data Processing Shifted Register: hw1[15:9] == 0b1110101 */
        if ((hw1 >> 9) == 0x75u) {
            uint32_t op = (hw1 >> 5) & 0xF;
            uint32_t S = (hw1 >> 4) & 1;
            uint32_t rn = hw1 & 0xF;
            uint32_t imm3 = (hw2 >> 12) & 7;
            uint32_t rd = (hw2 >> 8) & 0xF;
            uint32_t imm2 = (hw2 >> 6) & 3;
            uint32_t shtype = (hw2 >> 4) & 3;
            uint32_t rm = hw2 & 0xF;
            uint32_t shiftN = (imm3 << 2) | imm2;
            uint32_t rm_val = emu->regs[rm];
            int carry = flagC(emu);
            if (shtype == 0) {
                if (shiftN > 0) {
                    carry = ((rm_val >> (32 - shiftN)) & 1) != 0;
                    rm_val <<= shiftN;
                }
            } else if (shtype == 1) {
                uint32_t n = (shiftN == 0) ? 32 : shiftN;
                carry = ((rm_val >> (n - 1)) & 1) != 0;
                rm_val = (n >= 32) ? 0u : (rm_val >> n);
            } else if (shtype == 2) {
                uint32_t n = (shiftN == 0) ? 32 : shiftN;
                carry = (((int32_t)rm_val >> (int)(n - 1)) & 1) != 0;
                rm_val = (n >= 32) ? (uint32_t)((int32_t)rm_val >> 31) : (uint32_t)((int32_t)rm_val >> (int)n);
            } else {
                if (shiftN > 0) {
                    rm_val = (rm_val >> shiftN) | (rm_val << (32 - shiftN));
                    carry = (rm_val >> 31) != 0;
                } else {
                    int prev_carry = carry;
                    carry = (rm_val & 1) != 0;
                    rm_val = (prev_carry ? 0x80000000u : 0u) | (rm_val >> 1);
                }
            }
            uint32_t rn_val = (rn == 15) ? 0u : emu->regs[rn];
            uint32_t result = 0;
            if (op == 0) {
                result = rn_val & rm_val;
                if (rd != 15) emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 1) {
                result = rn_val & ~rm_val;
                if (rd != 15) emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 2) {
                result = (rn == 15) ? rm_val : (rn_val | rm_val);
                emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 3) {
                result = (rn == 15) ? ~rm_val : (rn_val | ~rm_val);
                emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 4) {
                result = rn_val ^ rm_val;
                if (rd != 15) emu->regs[rd] = result;
                if (S) setNZC(emu, result, carry);
            } else if (op == 6 && (emu->cpu_features & EMU_FEATURE_DSP)) {
                if (shtype < 2)
                    emu->regs[rd] = (rn_val & 0xFFFFu) | (rm_val & 0xFFFF0000u);
                else
                    emu->regs[rd] = (rn_val & 0xFFFF0000u) | (rm_val & 0xFFFFu);
            } else if (op == 8) {
                result = S ? addWithCarry(emu, rn_val, rm_val, 0) : addNoFlags(rn_val, rm_val, 0);
                if (rd != 15) emu->regs[rd] = result;
            } else if (op == 10) {
                uint32_t c = flagC(emu) ? 1u : 0u;
                result = S ? addWithCarry(emu, rn_val, rm_val, c) : addNoFlags(rn_val, rm_val, c);
                if (rd != 15) emu->regs[rd] = result;
            } else if (op == 11) {
                uint32_t c = flagC(emu) ? 1u : 0u;
                result = S ? addWithCarry(emu, rn_val, ~rm_val, c) : addNoFlags(rn_val, ~rm_val, c);
                if (rd != 15) emu->regs[rd] = result;
            } else if (op == 13) {
                result = S ? addWithCarry(emu, rn_val, ~rm_val, 1) : addNoFlags(rn_val, ~rm_val, 1);
                if (rd != 15) emu->regs[rd] = result;
            } else if (op == 14) {
                result = S ? addWithCarry(emu, ~rn_val, rm_val, 1) : addNoFlags(~rn_val, rm_val, 1);
                if (rd != 15) emu->regs[rd] = result;
            } else
                return emu_hard_fault(emu, op == 6 ? CORTEX_EMU_FAULT_UNDEFINED_INSN : CORTEX_EMU_FAULT_UNIMPL_32);
            return 1;
        }
    }

    /* Multiply/Accumulate */
    if ((hw1 & 0xFFF0u) == 0xFB00u && (hw2 & 0xF0F0u) == 0xF000u) {
        uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        emu->regs[rd] = (uint32_t)((uint64_t)emu->regs[rn] * emu->regs[rm] & 0xFFFFFFFFu);
        return (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 || emu->device_type == CORTEX_EMU_DEVICE_W600) ? 1u : 2u;
    }
    if ((hw1 & 0xFFF0u) == 0xFB00u && (hw2 & 0x00F0u) == 0x0000u && ((hw2 >> 12) & 0xF) != 0xF) {
        uint32_t rn = hw1 & 0xF, ra = (hw2 >> 12) & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        emu->regs[rd] = emu->regs[ra] + (uint32_t)((uint64_t)emu->regs[rn] * emu->regs[rm]);
        return 2;
    }
    if ((hw1 & 0xFFF0u) == 0xFB00u && (hw2 & 0x00F0u) == 0x0010u) {
        uint32_t rn = hw1 & 0xF, ra = (hw2 >> 12) & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        emu->regs[rd] = emu->regs[ra] - (uint32_t)((uint64_t)emu->regs[rn] * emu->regs[rm]);
        return 2;
    }
    if ((hw1 & 0xFFF0u) == 0xFB80u && (hw2 & 0x00F0u) == 0x0000u) {
        uint32_t rn = hw1 & 0xF, rdlo = (hw2 >> 12) & 0xF, rdhi = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        int64_t res = (int64_t)(int32_t)emu->regs[rn] * (int64_t)(int32_t)emu->regs[rm];
        emu->regs[rdlo] = (uint32_t)(res & 0xFFFFFFFF);
        emu->regs[rdhi] = (uint32_t)((res >> 32) & 0xFFFFFFFF);
        return 2;
    }
    if ((hw1 & 0xFFF0u) == 0xFBA0u && (hw2 & 0x00F0u) == 0x0000u) {
        uint32_t rn = hw1 & 0xF, rdlo = (hw2 >> 12) & 0xF, rdhi = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        uint64_t res = (uint64_t)emu->regs[rn] * emu->regs[rm];
        emu->regs[rdlo] = (uint32_t)(res & 0xFFFFFFFF);
        emu->regs[rdhi] = (uint32_t)((res >> 32) & 0xFFFFFFFF);
        return 2;
    }
    if ((hw1 & 0xFFF0u) == 0xFBC0u && (hw2 & 0x00F0u) == 0x0000u) {
        uint32_t rn = hw1 & 0xF, rdlo = (hw2 >> 12) & 0xF, rdhi = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        int64_t acc = ((int64_t)(uint64_t)emu->regs[rdhi] << 32) | (int64_t)(uint64_t)emu->regs[rdlo];
        int64_t res = acc + (int64_t)(int32_t)emu->regs[rn] * (int64_t)(int32_t)emu->regs[rm];
        emu->regs[rdlo] = (uint32_t)(res & 0xFFFFFFFF);
        emu->regs[rdhi] = (uint32_t)((res >> 32) & 0xFFFFFFFF);
        return 2;
    }
    if ((hw1 & 0xFFF0u) == 0xFBE0u && (hw2 & 0x00F0u) == 0x0000u) {
        uint32_t rn = hw1 & 0xF, rdlo = (hw2 >> 12) & 0xF, rdhi = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        uint64_t acc = ((uint64_t)emu->regs[rdhi] << 32) | (uint64_t)emu->regs[rdlo];
        uint64_t res = acc + (uint64_t)emu->regs[rn] * emu->regs[rm];
        emu->regs[rdlo] = (uint32_t)(res & 0xFFFFFFFF);
        emu->regs[rdhi] = (uint32_t)((res >> 32) & 0xFFFFFFFF);
        return 2;
    }
    if ((hw1 & 0xFFF0u) == 0xFBB0u && (hw2 & 0xF0F0u) == 0xF0F0u) {
        uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        uint32_t num = emu->regs[rn];
        uint32_t div = emu->regs[rm];
        if (div == 0) {
            if (emu->scb_ccr & (1u << 4)) {
                emu->regs[15] = emu->last_pc;
                return emu_raise_configurable_fault(emu, 6, 1u << 25, 0, 0, CORTEX_EMU_FAULT_UNDEFINED_INSN);
            }
            emu->regs[rd] = 0;
        } else {
            emu->regs[rd] = num / div;
        }
        if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 || emu->device_type == CORTEX_EMU_DEVICE_W600) return nrf52840_div_cycles(num, div);
        return emu->device_type == CORTEX_EMU_DEVICE_RP2350
                   ? (div ? (uint32_t)(2 + ((u32_clz(div) > u32_clz(num) ? (u32_clz(div) - u32_clz(num)) : 0) * 3) / 8)
                          : 2u)
                   : 2u;
    }
    if ((hw1 & 0xFFF0u) == 0xFB90u && (hw2 & 0xF0F0u) == 0xF0F0u) {
        uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        int32_t num = (int32_t)emu->regs[rn];
        int32_t div = (int32_t)emu->regs[rm];
        if (div == 0) {
            if (emu->scb_ccr & (1u << 4)) {
                emu->regs[15] = emu->last_pc;
                return emu_raise_configurable_fault(emu, 6, 1u << 25, 0, 0, CORTEX_EMU_FAULT_UNDEFINED_INSN);
            }
            emu->regs[rd] = 0;
        } else if (num == INT32_MIN && div == -1) {
            emu->regs[rd] = 0x80000000u;
        } else {
            emu->regs[rd] = (uint32_t)(num / div);
        }
        if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 || emu->device_type == CORTEX_EMU_DEVICE_W600) {
            uint32_t unum = num < 0 ? (uint32_t)(-(int64_t)num) : (uint32_t)num;
            uint32_t udiv = div < 0 ? (uint32_t)(-(int64_t)div) : (uint32_t)div;
            return nrf52840_div_cycles(unum, udiv);
        }
        return emu->device_type == CORTEX_EMU_DEVICE_RP2350 ? (div ? 10u : 2u) : 2u;
    }
    if ((hw1 & 0xFFF0u) == 0xFAB0u && (hw2 & 0xF0F0u) == 0xF080u) {
        uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        emu->regs[rd] = (uint32_t)u32_clz(emu->regs[rm]);
        return 1;
    }
    if ((hw1 & 0xFFF0u) == 0xFA90u && (hw2 & 0xF0F0u) == 0xF0A0u) {
        uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        uint32_t val = emu->regs[rm], res = 0;
        for (int b = 0; b < 32; b++) {
            res = (res << 1) | (val & 1);
            val >>= 1;
        }
        emu->regs[rd] = res;
        return 1;
    }
    if ((hw1 & 0xFFF0u) == 0xFA90u && (hw2 & 0xF0F0u) == 0xF080u) {
        uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, v = emu->regs[rm];
        emu->regs[rd] = ((v & 0xFF) << 24) | ((v & 0xFF00) << 8) | ((v >> 8) & 0xFF00) | ((v >> 24) & 0xFF);
        return 1;
    }
    if ((hw1 & 0xFFF0u) == 0xFA90u && (hw2 & 0xF0F0u) == 0xF090u) {
        uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, v = emu->regs[rm];
        emu->regs[rd] = ((v & 0x00FF) << 8) | ((v & 0xFF00) >> 8) | ((v & 0x00FF0000) << 8) | ((v & 0xFF000000) >> 8);
        return 1;
    }
    if ((hw1 & 0xFFF0u) == 0xFA90u && (hw2 & 0xF0F0u) == 0xF0B0u) {
        uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, v = emu->regs[rm];
        uint32_t half = ((v & 0xFF) << 8) | ((v >> 8) & 0xFF);
        emu->regs[rd] = (half & 0x8000) ? (half | 0xFFFF0000u) : half;
        return 1;
    }
    /* Saturating arith M4: QADD/QDADD/QSUB/QDSUB */
    if ((hw1 & 0xFFF0u) == 0xFA80u && (hw2 & 0xF0C0u) == 0xF080u && (emu->cpu_features & EMU_FEATURE_DSP)) {
        uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        uint32_t op = (hw2 >> 4) & 3;
        int64_t rn_v = (int64_t)(int32_t)emu->regs[rn], rm_v = (int64_t)(int32_t)emu->regs[rm];
        if (op == 0)
            emu->regs[rd] = signedSat32(emu, rn_v + rm_v);
        else if (op == 1) {
            uint32_t d = signedSat32(emu, rm_v * 2);
            emu->regs[rd] = signedSat32(emu, rn_v + (int64_t)(int32_t)d);
        } else if (op == 2)
            emu->regs[rd] = signedSat32(emu, rn_v - rm_v);
        else {
            uint32_t d = signedSat32(emu, rm_v * 2);
            emu->regs[rd] = signedSat32(emu, rn_v - (int64_t)(int32_t)d);
        }
        return 1;
    }
    /* SEL */
    if ((hw1 & 0xFFF0u) == 0xFAA0u && (hw2 & 0xF0F0u) == 0xF080u && (emu->cpu_features & EMU_FEATURE_DSP)) {
        uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF;
        uint32_t rn_v = emu->regs[rn], rm_v = emu->regs[rm];
        uint32_t ge = (emu->xpsr >> 16) & 0xF, res = 0;
        res |= (ge & 1) ? (rn_v & 0xFF) : (rm_v & 0xFF);
        res |= (ge & 2) ? (rn_v & 0xFF00) : (rm_v & 0xFF00);
        res |= (ge & 4) ? (rn_v & 0xFF0000) : (rm_v & 0xFF0000);
        res |= (ge & 8) ? (rn_v & 0xFF000000u) : (rm_v & 0xFF000000u);
        emu->regs[rd] = res;
        return 1;
    }
    if (hw1 == 0xFA1Fu && (hw2 & 0xF0C0u) == 0xF080u && emu->core_type >= CORTEX_EMU_CORE_M3) {
        uint32_t rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, rot = ((hw2 >> 4) & 3) << 3;
        uint32_t val = emu->regs[rm], rotated = rot == 0 ? val : ((val >> rot) | (val << (32 - rot)));
        emu->regs[rd] = rotated & 0xFFFFu;
        return 1;
    }
    /* SXTAH/UXTAH */
    if ((hw1 & 0xFFF0u) == 0xFA00u && (hw2 & 0xF0C0u) == 0xF080u && (hw1 & 0xF) != 0xF && (emu->cpu_features & EMU_FEATURE_DSP)) {
        uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, rot = ((hw2 >> 4) & 3) << 3;
        uint32_t v = emu->regs[rm], rotv = rot == 0 ? v : ((v >> rot) | (v << (32 - rot)));
        emu->regs[rd] = emu->regs[rn] + (uint32_t)(int32_t)(int16_t)(rotv & 0xFFFF);
        return 1;
    }
    if ((hw1 & 0xFFF0u) == 0xFA10u && (hw2 & 0xF0C0u) == 0xF080u && (hw1 & 0xF) != 0xF && (emu->cpu_features & EMU_FEATURE_DSP)) {
        uint32_t rn = hw1 & 0xF, rd = (hw2 >> 8) & 0xF, rm = hw2 & 0xF, rot = ((hw2 >> 4) & 3) << 3;
        uint32_t v = emu->regs[rm], rotv = rot == 0 ? v : ((v >> rot) | (v << (32 - rot)));
        emu->regs[rd] = emu->regs[rn] + (rotv & 0xFFFFu);
        return 1;
    }

    return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNIMPL_32);
}
