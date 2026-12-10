#include "cortex_emu_internal.h"

/* ── NVIC ─────────────────────────────────────────────────────────────── */

static uint32_t nvic_low_bits(uint32_t bits) { return bits >= 32 ? UINT32_MAX : (1u << bits) - 1; }

uint32_t emu_nvic_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr & 0xFFF;
        if (reg == 0x100) return emu->nvic_enabled;
        if (reg == 0x180) return emu->nvic_enabled;
        if (reg == 0x200) return emu->nvic_pending;
        if (reg == 0x280) return emu->nvic_pending;
        if (reg >= 0x300 && reg < 0x320) return emu->nvic_iabr;
        if (reg >= 0x400 && reg < 0x420) {
            uint32_t idx = (reg - 0x400) >> 2;
            if (idx < 8) {
                uint32_t shift = (reg & 0x03u) * 8u;
                return shift == 0u ? emu->nvic_ipr[idx] : emu->nvic_ipr[idx] >> shift;
            }
        }
        return 0;
    }
    emu_reg_offset_t reg = addr & 0xFFF;
    uint32_t count = (uint32_t)emu_irq_count(emu);
    if ((reg >= 0x100 && reg < 0x120) || (reg >= 0x180 && reg < 0x1A0)) {
        uint32_t bank = (reg & 0x1Fu) >> 2;
        if (bank * 32u >= count) return 0;
        uint32_t mask = nvic_low_bits(count - bank * 32u);
        uint64_t word = bank < 2u ? emu->nvic_enabled : emu->nvic_enabled_ext[(bank - 2u) >> 1];
        return (uint32_t)(word >> ((bank & 1u) * 32u)) & mask;
    }
    if ((reg >= 0x200 && reg < 0x220) || (reg >= 0x280 && reg < 0x2A0)) {
        uint32_t bank = (reg & 0x1Fu) >> 2;
        if (bank * 32u >= count) return 0;
        uint32_t mask = nvic_low_bits(count - bank * 32u);
        uint64_t word = bank < 2u ? emu->nvic_pending : emu->nvic_pending_ext[(bank - 2u) >> 1];
        return (uint32_t)(word >> ((bank & 1u) * 32u)) & mask;
    }
    if (reg >= 0x300 && reg < 0x320) return emu->nvic_iabr;
    if (reg >= 0x400 && reg < 0x400 + ((count + 0x03u) & ~0x03u)) {
        uint32_t idx = (reg - 0x400) >> 2;
        return emu->nvic_ipr[idx] & nvic_low_bits((count - idx * 4) * 8);
    }
    return 0;
}

void emu_nvic_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr & 0xFFF;
        if (reg == 0x100) {
            emu->nvic_enabled |= val;
            return;
        }
        if (reg == 0x180) {
            emu->nvic_enabled &= ~val;
            return;
        }
        if (reg == 0x200) {
            emu->nvic_pending |= val;
            return;
        }
        if (reg == 0x280) {
            emu->nvic_pending &= ~val;
            return;
        }
        if (reg >= 0x400 && reg < 0x420) {
            uint32_t idx = (reg - 0x400) >> 2;
            if (idx < 8) {
                uint32_t shift = (reg & 0x03u) * 8u;
                if (shift == 0u)
                    emu->nvic_ipr[idx] = val;
                else
                    emu->nvic_ipr[idx] = (emu->nvic_ipr[idx] & ~(0xffu << shift)) | ((val & 0xffu) << shift);
            }
        }
        return;
    }
    emu_reg_offset_t reg = addr & 0xFFF;
    uint32_t count = (uint32_t)emu_irq_count(emu);
    if ((reg >= 0x100 && reg < 0x120) || (reg >= 0x180 && reg < 0x1A0) || (reg >= 0x200 && reg < 0x220) || (reg >= 0x280 && reg < 0x2A0)) {
        uint32_t bank = (reg & 0x1Fu) >> 2;
        if (bank * 32u >= count) return;
        uint64_t mask = (uint64_t)(val & nvic_low_bits(count - bank * 32u)) << ((bank & 1u) * 32u);
        uint64_t *target = (reg < 0x200) ? (bank < 2u ? &emu->nvic_enabled : &emu->nvic_enabled_ext[(bank - 2u) >> 1])
                                         : (bank < 2u ? &emu->nvic_pending : &emu->nvic_pending_ext[(bank - 2u) >> 1]);
        if ((reg & 0x80u) == 0x00u)
            *target |= mask;
        else
            *target &= ~mask;
        return;
    }
    if (reg >= 0x400 && reg < 0x400 + ((count + 0x03u) & ~0x03u)) {
        uint32_t idx = (reg - 0x400) >> 2;
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) val &= 0xC0C0C0C0u;
        emu->nvic_ipr[idx] = val & nvic_low_bits((count - idx * 4) * 8);
    }
}

/* ── SysTick ──────────────────────────────────────────────────────────── */

uint32_t emu_systick_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0xE000E010u;
        if (reg == 0x00) {
            uint32_t value = emu->systick_ctrl;
            emu->systick_ctrl &= ~(1u << 16);
            return value;
        }
        if (reg == 0x04) return emu->systick_load;
        if (reg == 0x08) {
            uint32_t v = emu->systick_val;
            emu->systick_ctrl &= ~(1u << 16);
            return v;
        }
        if (reg == 0x0C) return emu->systick_calib;
        return 0;
    }
    emu_reg_offset_t reg = addr - 0xE000E010u;
    if (reg == 0x00) {
        uint32_t value = emu->systick_ctrl;
        emu->systick_ctrl &= ~(1u << 16);
        return value;
    }
    if (reg == 0x04) return emu->systick_load;
    if (reg == 0x08) {
        return emu->systick_val;
    }
    if (reg == 0x0C) return emu->systick_calib;
    return 0;
}

void emu_systick_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0xE000E010u;
        if (reg == 0x00) {
            emu->systick_ctrl = val & 0x00010007u;
            return;
        }
        if (reg == 0x04) {
            emu->systick_load = val & 0x00FFFFFFu;
            return;
        }
        if (reg == 0x08) {
            emu->systick_val = 0;
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0xE000E010u;
    if (reg == 0x00) {
        emu->systick_ctrl = (emu->systick_ctrl & 0x10000u) | (val & 7u);
        return;
    }
    if (reg == 0x04) {
        emu->systick_load = val & 0x00FFFFFFu;
        return;
    }
    if (reg == 0x08) {
        emu->systick_val = 0;
        emu->systick_ctrl &= ~0x10000u;
        return;
    }
}

void emu_systick_tick(cortex_emu_t *emu, uint32_t n) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (!(emu->systick_ctrl & 1)) return;
        while (n > 0) {
            if (emu->systick_val == 0) {
                emu->systick_val = emu->systick_load;
                emu->systick_ctrl |= (1u << 16);
                if (emu->systick_ctrl & 2) {
                    emu_set_pending_exception(emu, 15);
                    emu->systick_fire_count++;
                }
                n--;
            } else if (emu->systick_val >= n) {
                emu->systick_val -= n;
                return;
            } else {
                n -= emu->systick_val;
                emu->systick_val = 0;
            }
        }
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && !(emu->systick_ctrl & 4u)) {
        uint32_t elapsed = n + emu->systick_clock_phase;
        emu->systick_clock_phase = elapsed & 7u;
        n = elapsed >> 3;
    }
    if (!(emu->systick_ctrl & 1)) return;
    while (n > 0) {
        if (emu->systick_val == 0) {
            emu->systick_val = emu->systick_load;
            n--;
        } else {
            uint32_t elapsed = n < emu->systick_val ? n : emu->systick_val;
            emu->systick_val -= elapsed;
            n -= elapsed;
            if (emu->systick_val == 0) {
                emu->systick_ctrl |= (1u << 16);
                if (emu->systick_ctrl & 2) {
                    emu_set_pending_exception(emu, 15);
                    emu->systick_fire_count++;
                }
            }
        }
    }
}

/* ── SCB ──────────────────────────────────────────────────────────────── */

uint32_t emu_scb_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0xE000ED00u;
        if (reg == 0x00) {
            if (emu->core_type == CORTEX_EMU_CORE_M0) return 0x410CC200u;
            if (emu->core_type == CORTEX_EMU_CORE_M0PLUS) return 0x410CC601u;
            if (emu->core_type == CORTEX_EMU_CORE_M3) return 0x412FC230u;
            if (emu->core_type == CORTEX_EMU_CORE_M4) return 0x410FC241u;
        }
        if (reg == 0x1C) return emu->scb_shpr2;
        if (reg == 0x20) return emu->scb_shpr3;
        return 0;
    }
    emu_reg_offset_t reg = addr - 0xE000ED00u;
    if (reg == 0x00) {
        if (emu->core_type == CORTEX_EMU_CORE_M0) return 0x410CC200u;
        if (emu->core_type == CORTEX_EMU_CORE_M0PLUS) return 0x410CC601u;
        if (emu->core_type == CORTEX_EMU_CORE_M3) return 0x412FC230u;
        if (emu->core_type == CORTEX_EMU_CORE_M4) return 0x410FC241u;
        if (emu->core_type == CORTEX_EMU_CORE_M33) return 0x410FD214u;
        if (emu->core_type == CORTEX_EMU_CORE_M7) return 0x410FC270u;
        if (emu->core_type == CORTEX_EMU_CORE_M55) return 0x410FD221u;
        if (emu->core_type == CORTEX_EMU_CORE_M85) return 0x410FD231u;
    }
    if (reg == 0x04) return (uint32_t)emu->active_exception | (emu->pendsv_pending << 28) | (emu->systick_pending << 26);
    if (reg == 0x14) return emu->scb_ccr;
    if (reg == 0x18 && emu->core_type >= CORTEX_EMU_CORE_M3) return emu->scb_shpr1;
    if (reg == 0x1C) return emu->scb_shpr2;
    if (reg == 0x08 && emu->core_type != CORTEX_EMU_CORE_M0) return emu->scb_vtor;
    if (reg == 0x20) return emu->scb_shpr3;
    if (reg == 0x24 && emu->core_type >= CORTEX_EMU_CORE_M3) {
        uint32_t active = 0;
        if (emu->active_exception == 4) active |= 1u << 0;
        if (emu->active_exception == 5) active |= 1u << 1;
        if (emu->active_exception == 6) active |= 1u << 3;
        if (emu->active_exception == 11) active |= 1u << 7;
        if (emu->active_exception == 14) active |= 1u << 10;
        if (emu->active_exception == 15) active |= 1u << 11;
        return (emu->scb_shcsr & 0x00070000u) | active;
    }
    if (reg == 0x28 && emu->core_type >= CORTEX_EMU_CORE_M3) return emu->scb_cfsr;
    if (reg == 0x2C && emu->core_type >= CORTEX_EMU_CORE_M3) return emu->scb_hfsr;
    if (reg == 0x34 && emu->core_type >= CORTEX_EMU_CORE_M3) return emu->scb_mmfar;
    if (reg == 0x38 && emu->core_type >= CORTEX_EMU_CORE_M3) return emu->scb_bfar;
    if (reg == 0x88) return emu->fpu_cpacr;
    if (emu->core_type >= CORTEX_EMU_CORE_M3) {
        if (reg == 0x90) return 8u << 8;
        if (reg == 0x94) return emu->mpu_ctrl;
        if (reg == 0x98) return emu->mpu_rnr;
        if (reg == 0x9C) return emu->mpu_rbar[emu->mpu_rnr & 7u];
        if (reg == 0xA0) return emu->mpu_rasr[emu->mpu_rnr & 7u];
    }
    return 0;
}

void emu_scb_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0xE000ED00u;
        if (reg == 0x0C && (val & 0xFFFF0000u) == 0x05FA0000u && (val & 4)) {
            /* AIRCR SYSRESETREQ — trigger software reset */
            extern void cortex_emu_reset(cortex_emu_t *);
            cortex_emu_reset(emu);
            return;
        }
        if (reg == 0x1C) {
            emu->scb_shpr2 = val;
            return;
        }
        if (reg == 0x20) {
            emu->scb_shpr3 = val;
            return;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0xE000ED00u;
    if (reg == 0x04) {
        if (val & (1u << 27)) emu->pendsv_pending = 0;
        if (val & (1u << 28)) emu->pendsv_pending = 1;
        if (val & (1u << 25)) emu->systick_pending = 0;
        if (val & (1u << 26)) emu->systick_pending = 1;
        return;
    }
    if (reg == 0x08 && emu->core_type != CORTEX_EMU_CORE_M0) {
        emu->scb_vtor = val & 0xFFFFFF80u;
        return;
    }
    if (reg == 0x0C && (val & 0xFFFF0000u) == 0x05FA0000u && (val & 4)) {
        /* AIRCR SYSRESETREQ — trigger software reset */
        extern void cortex_emu_reset(cortex_emu_t *);
        cortex_emu_reset(emu);
        return;
    }
    if (reg == 0x14) {
        emu->scb_ccr = val & (emu->core_type >= CORTEX_EMU_CORE_M3 ? 0x218u : 0x200u);
        return;
    }
    if (reg == 0x18 && emu->core_type >= CORTEX_EMU_CORE_M3) {
        emu->scb_shpr1 = val;
        return;
    }
    if (reg == 0x1C) {
        emu->scb_shpr2 = val;
        return;
    }
    if (reg == 0x20) {
        emu->scb_shpr3 = val;
        return;
    }
    if (reg == 0x24 && emu->core_type >= CORTEX_EMU_CORE_M3) {
        emu->scb_shcsr = val & 0x00070000u;
        return;
    }
    if (reg == 0x28 && emu->core_type >= CORTEX_EMU_CORE_M3) {
        emu->scb_cfsr &= ~val;
        return;
    }
    if (reg == 0x2C && emu->core_type >= CORTEX_EMU_CORE_M3) {
        emu->scb_hfsr &= ~val;
        return;
    }
    if (reg == 0x34 && emu->core_type >= CORTEX_EMU_CORE_M3) {
        emu->scb_mmfar = val;
        return;
    }
    if (reg == 0x38 && emu->core_type >= CORTEX_EMU_CORE_M3) {
        emu->scb_bfar = val;
        return;
    }
    if (reg == 0x88) {
        emu->fpu_cpacr = val & 0x00f00000u;
        return;
    }
    if (emu->core_type >= CORTEX_EMU_CORE_M3) {
        if (reg == 0x94) {
            emu->mpu_ctrl = val & 7u;
            return;
        }
        if (reg == 0x98) {
            emu->mpu_rnr = val & 7u;
            return;
        }
        if (reg == 0x9C) {
            if (!emu_is_v8m(emu) && (val & 0x10u)) emu->mpu_rnr = val & 7u;
            emu->mpu_rbar[emu->mpu_rnr & 7u] = emu_is_v8m(emu) ? val : (val & ~0x1Fu);
            return;
        }
        if (reg == 0xA0) {
            emu->mpu_rasr[emu->mpu_rnr & 7u] = val;
            return;
        }
    }
}
