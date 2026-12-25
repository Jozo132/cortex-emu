#include "cortex_emu_internal.h"

#include <string.h>

#define FLASH_LOCK (1u << 31)
#define FLASH_OPTLOCK (1u << 30)
#define FLASH_OBL_LAUNCH (1u << 27)
#define FLASH_EOPIE (1u << 24)
#define FLASH_OPTSTRT (1u << 17)
#define FLASH_BSY1 (1u << 16)
#define FLASH_CFGBSY (1u << 18)
#define FLASH_OPTVERR (1u << 15)
#define FLASH_WRPERR (1u << 4)
#define FLASH_PGAERR (1u << 5)
#define FLASH_PROGERR (1u << 3)
#define MM32_FLASH_LOCK (1u << 7)
#define MM32_FLASH_EOP (1u << 5)
#define MM32_FLASH_PROTECT_ERROR (1u << 4)
#define MM32_FLASH_PROGRAM_ERROR (1u << 2)
#define MM32_FLASH_PAGE_BYTES 1024u

void emu_flash_reset(cortex_emu_t *emu) {
    emu->flash_acr = emu->device_type == CORTEX_EMU_DEVICE_STM32C0     ? 0x00040600u
                     : emu->device_type == CORTEX_EMU_DEVICE_MM32F0010 ? 0x38u
                                                                       : 0u;
    emu->flash_cr = emu->device_type == CORTEX_EMU_DEVICE_MM32F0010 ? MM32_FLASH_LOCK : FLASH_LOCK | FLASH_OPTLOCK;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) emu->flash_cr = 0x80u;
    emu->flash_sr = 0u;
    emu->flash_key_stage = 0u;
    emu->flash_optkey_stage = 0u;
    emu->flash_pending = 0u;
    emu->flash_pending_address = 0u;
    emu->flash_fetch_last_pc = 0xFFFFFFFFu;
    emu->flash_fetch_last_word = 0xFFFFFFFFu;
    emu->flash_data_last_line = 0xFFFFFFFFu;
    emu->f103_flash_next_line_ready = 0;
    emu->f103_flash_busy_lines = 0;
    emu->flash_icache_valid = 0u;
    emu->flash_icache_next = 0u;
    emu->flash_busy_cycles = 0u;
}

static void mm32_finish_erase(cortex_emu_t *emu) {
    uint32_t offset = emu->flash_pending_address - emu->flash_base;
    uint32_t page = offset & ~(MM32_FLASH_PAGE_BYTES - 1u);
    memset(emu->mem + CORTEX_EMU_FLASH_OFFSET + page, 0xff, MM32_FLASH_PAGE_BYTES);
    emu->flash_sr = (emu->flash_sr & ~1u) | MM32_FLASH_EOP;
}

enum { F1_PROGRAM = 1, F1_PAGE = 2, F1_MASS = 4, F1_PAGE_SIZE = 1024 };

static void f103_status(cortex_emu_t *emu, uint32_t flag) {
    emu->flash_sr |= flag;
    if (emu->flash_cr & (flag == 0x20u ? 0x1000u : 0x400u)) emu_set_pending_exception(emu, 20u);
}

static void f103_start(cortex_emu_t *emu, unsigned operation) {
    /* DS5319 maximum durations in us, not measured latencies. */
    unsigned us = operation == F1_PROGRAM ? 70u : 40000u;
    uint32_t hz = emu->clock_hclk_hz ? emu->clock_hclk_hz : 8000000u;
    emu->flash_busy_cycles = (uint32_t)(((uint64_t)hz * us + 999999u) / 1000000u);
    emu->flash_pending = operation;
    emu->flash_sr |= 1u;
}

void emu_f103_program16(cortex_emu_t *emu, uint32_t offset, uint16_t value) {
    if (emu->flash_busy_cycles || (emu->flash_cr & 0x87u) != F1_PROGRAM) return;
    if ((offset & 1u) || offset + 2u > emu->flash_size ||
        (value && mem_load16(emu->mem, CORTEX_EMU_FLASH_OFFSET + offset) != 0xffffu)) {
        f103_status(emu, 4u);
        return;
    }
    emu->flash_pending_address = emu->flash_base + offset;
    emu->flash_pending_value = value;
    f103_start(emu, F1_PROGRAM);
}

static void f103_control(cortex_emu_t *emu, emu_reg_offset_t reg, uint32_t value) {
    if (emu->flash_busy_cycles) return;
    if (reg == 0x0c) {
        emu->flash_sr &= ~(value & 0x34u);
        return;
    }
    if (emu->flash_cr & 0x80u) {
        if (reg != 0x04 || emu->flash_key_stage == 2u) return;
        if (!emu->flash_key_stage && value == 0x45670123u)
            emu->flash_key_stage = 1;
        else if (emu->flash_key_stage && value == 0xcdef89abu) {
            emu->flash_key_stage = 0;
            emu->flash_cr &= ~0x80u;
        } else {
            emu->flash_key_stage = 2;
            if (emu->in_cpu_exec) {
                emu->pending_bus_fault = 1;
                emu->pending_bus_fault_addr = 0x40022004u;
            }
        }
        return;
    }
    if (reg == 0x14) emu->flash_pending_address = value;
    if (reg != 0x10) return;
    emu->flash_cr = value & 0x1487u;
    if ((value & 0xc0u) != 0x40u) return;
    unsigned op = value & 7u;
    uint32_t page = (emu->flash_pending_address - emu->flash_base) & ~(F1_PAGE_SIZE - 1u);
    if (op == F1_MASS || (op == F1_PAGE && emu->flash_size >= F1_PAGE_SIZE && page <= emu->flash_size - F1_PAGE_SIZE))
        f103_start(emu, op);
    else
        f103_status(emu, 4u);
}

void emu_flash_tick(cortex_emu_t *emu, uint32_t cycles) {
    if (!emu->flash_busy_cycles) return;
    if (cycles >= emu->flash_busy_cycles) {
        emu->flash_busy_cycles = 0u;
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
            uint32_t offset = emu->flash_pending_address - emu->flash_base;
            uint8_t *flash = emu->mem + CORTEX_EMU_FLASH_OFFSET;
            if (emu->flash_pending == F1_PROGRAM)
                mem_store16(flash, offset, emu->flash_pending_value);
            else if (emu->flash_pending == F1_PAGE)
                memset(flash + (offset & ~(F1_PAGE_SIZE - 1u)), 0xff, F1_PAGE_SIZE);
            else if (emu->flash_pending == F1_MASS)
                memset(flash, 0xff, emu->flash_size);
            emu->flash_pending = 0;
            emu->flash_sr &= ~1u;
            emu->flash_fetch_last_word = UINT32_MAX;
            f103_status(emu, 0x20u);
            return;
        }
        if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
            mm32_finish_erase(emu);
            return;
        }
        emu->flash_sr &= ~(FLASH_BSY1 | FLASH_CFGBSY);
        emu->flash_cr &= ~((1u << 16) | FLASH_OPTSTRT);
        if (emu->flash_cr & FLASH_EOPIE) emu->flash_sr |= 1u;
    } else {
        emu->flash_busy_cycles -= cycles;
    }
}

static int protected_page(cortex_emu_t *emu, uint32_t page) {
    uint32_t zones[2] = {emu->flash_wrp1ar, emu->flash_wrp1br};
    for (uint32_t zone = 0u; zone < 2u; zone++) {
        uint32_t start = zones[zone] & 0xFFu;
        uint32_t end = (zones[zone] >> 16) & 0xFFu;
        if (start <= end && page >= start && page <= end) return 1;
    }
    return 0;
}

void emu_flash_program32(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    uint32_t offset = addr >= emu->flash_base ? addr - emu->flash_base : addr;
    if ((emu->flash_cr & FLASH_LOCK) || !(emu->flash_cr & 1u)) {
        emu->flash_sr |= FLASH_PROGERR;
        return;
    }
    if (emu->flash_size < 8u || offset > emu->flash_size - 4u || (offset & 3u)) {
        emu->flash_sr |= FLASH_PGAERR;
        return;
    }
    if (protected_page(emu, offset / 2048u)) {
        emu->flash_sr |= FLASH_WRPERR;
        emu->flash_pending = 0u;
        return;
    }
    if (!emu->flash_pending) {
        if ((offset & 7u) || offset > emu->flash_size - 8u) {
            emu->flash_sr |= FLASH_PGAERR;
            return;
        }
        emu->flash_pending_address = offset;
        emu->flash_pending_value = val;
        emu->flash_pending = 1u;
        return;
    }
    emu->flash_pending = 0u;
    if (offset != emu->flash_pending_address + 4u) {
        emu->flash_sr |= FLASH_PGAERR;
        return;
    }
    uint32_t target = CORTEX_EMU_FLASH_OFFSET + emu->flash_pending_address;
    if (mem_load32(emu->mem, target) != 0xFFFFFFFFu || mem_load32(emu->mem, target + 4u) != 0xFFFFFFFFu) {
        emu->flash_sr |= FLASH_PROGERR;
        return;
    }
    mem_store32(emu->mem, target, emu->flash_pending_value);
    mem_store32(emu->mem, target + 4u, val);
    emu->flash_icache_valid = 0u;
    emu->flash_fetch_last_word = 0xFFFFFFFFu;
    if (emu->in_cpu_exec && emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        uint32_t prog_cycles = (uint32_t)(((uint64_t)emu->clock_hclk_hz * 8617ull) / 100000000ull);
        emu->flash_busy_cycles = prog_cycles ? prog_cycles : 1u;
        emu->flash_sr |= FLASH_BSY1 | FLASH_CFGBSY;
    } else if (emu->flash_cr & FLASH_EOPIE) {
        emu->flash_sr |= 1u;
    }
}

void emu_mm32_flash_program16(cortex_emu_t *emu, uint32_t offset, uint16_t value) {
    if (emu->flash_cr & MM32_FLASH_LOCK) {
        emu->flash_sr |= MM32_FLASH_PROTECT_ERROR;
        return;
    }
    if (!(emu->flash_cr & 1u) || (offset & 1u) || offset + 2u > emu->flash_size) {
        emu->flash_sr |= MM32_FLASH_PROGRAM_ERROR;
        return;
    }
    uint32_t target = CORTEX_EMU_FLASH_OFFSET + offset;
    if (mem_load16(emu->mem, target) != 0xffffu) {
        emu->flash_sr |= MM32_FLASH_PROGRAM_ERROR;
        return;
    }
    mem_store16(emu->mem, target, value);
    emu->flash_sr |= MM32_FLASH_EOP;
    if (emu->in_cpu_exec) {
        // HSI/6 and full HSI use distinct measured program timings.
        uint32_t hclk = emu->clock_hclk_hz;
        uint32_t stall = emu->clock_sysclk_hz == 8000000u ? (uint32_t)(((uint64_t)hclk * 451u) / 8000000u) : 12u + hclk / 20000u;
        emu->instruction_bus_cycles += (int32_t)stall;
    }
}

static void mm32_flash_write(cortex_emu_t *emu, uint32_t reg, uint32_t value) {
    if (emu->flash_busy_cycles && reg != 0x0cu) return;
    switch (reg) {
        case 0x00: emu->flash_acr = value; return;
        case 0x04:
            if (!(emu->flash_cr & MM32_FLASH_LOCK)) return;
            if (emu->flash_key_stage == 1u) {
                if (value == 0xcdef89abu) {
                    emu->flash_cr &= ~MM32_FLASH_LOCK;
                    emu->flash_key_stage = 0u;
                } else {
                    // A wrong second key faults with the controller still locked.
                    emu->flash_key_stage = 2u;
                    if (emu->in_cpu_exec) emu->pending_bus_fault = 1u;
                }
            } else if (!emu->flash_key_stage && value == 0x45670123u) {
                emu->flash_key_stage = 1u;
            }
            return;
        case 0x0c: emu->flash_sr &= ~(value & MM32_FLASH_EOP); return;
        case 0x10:
            if (emu->flash_cr & MM32_FLASH_LOCK) return;
            emu->flash_cr = value & ~(1u << 6);
            if ((value & 0x42u) == 0x42u && !(value & MM32_FLASH_LOCK)) {
                uint32_t offset = emu->flash_pending_address - emu->flash_base;
                if (offset >= emu->flash_size) {
                    emu->flash_sr |= MM32_FLASH_PROGRAM_ERROR;
                } else {
                    uint32_t erase_cycles = (uint32_t)(((uint64_t)emu->clock_hclk_hz * 9141u) / 1000000u);
                    emu->flash_busy_cycles = erase_cycles ? erase_cycles : 1u;
                    emu->flash_sr |= 1u;
                }
            }
            return;
        case 0x14:
            if (!(emu->flash_cr & MM32_FLASH_LOCK)) emu->flash_pending_address = value;
            return;
        default: return;
    }
}

uint32_t emu_flash_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr >= 0x1FFF7800u && addr < 0x1FFF7830u) {
        switch (addr - 0x1FFF7800u) {
            case 0x00: return emu->flash_optr_nvm;
            case 0x04: return ~emu->flash_optr_nvm;
            case 0x18: return emu->flash_wrp1ar_nvm;
            case 0x1C: return ~emu->flash_wrp1ar_nvm;
            case 0x20: return emu->flash_wrp1br_nvm;
            case 0x24: return ~emu->flash_wrp1br_nvm;
            default: return 0xFFFFFFFFu;
        }
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010 || emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        switch (addr & 0x3ffu) {
            case 0x00: return emu->flash_acr;
            case 0x0c: return emu->flash_sr;
            case 0x10: return emu->flash_cr;
            case 0x14: return emu->flash_pending_address;
            default: return 0;
        }
    }
    if ((addr & 0x3FFu) == 0u) return emu->flash_acr;
    if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0)) {
        switch (addr & 0x3FFu) {
            case 0x10: return emu->flash_sr;
            case 0x14: return emu->flash_cr;
            case 0x20: return emu->flash_optr;
            case 0x2C: return emu->flash_wrp1ar;
            case 0x30: return emu->flash_wrp1br;
            default: break;
        }
    }
    if ((addr & 0x3FF) == 0x00) return emu->flash_acr;
    return 0;
}

void emu_flash_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (addr & 0x3ffu)) {
        f103_control(emu, addr & 0x3ffu, val);
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        mm32_flash_write(emu, addr & 0x3ffu, val);
        return;
    }
    if ((addr & 0x3FFu) == 0u) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && ((emu->flash_acr ^ val) & 0x17u)) {
            emu->flash_fetch_last_word = UINT32_MAX;
            emu->f103_flash_next_line_ready = 0;
            emu->f103_flash_busy_lines = 0;
        }
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && (val & 0x0800u)) {
            emu->flash_icache_valid = 0u;
            emu->flash_icache_next = 0u;
            emu->flash_fetch_last_word = 0xFFFFFFFFu;
            val &= ~0x0800u;
        }
        emu->flash_acr = val;
        return;
    }
    if ((addr & 0x3FF) == 0x00) emu->flash_acr = val;
    if (!(emu->device_type == CORTEX_EMU_DEVICE_STM32C0)) return;
    switch (addr & 0x3FFu) {
        case 0x08:
            if (!emu->flash_key_stage && val == 0x45670123u)
                emu->flash_key_stage = 1u;
            else {
                if (emu->flash_key_stage && val == 0xCDEF89ABu) emu->flash_cr &= ~FLASH_LOCK;
                emu->flash_key_stage = 0u;
            }
            break;
        case 0x0C:
            if (emu->flash_cr & FLASH_LOCK) break;
            if (!emu->flash_optkey_stage && val == 0x08192A3Bu)
                emu->flash_optkey_stage = 1u;
            else {
                if (emu->flash_optkey_stage && val == 0x4C5D6E7Fu) emu->flash_cr &= ~FLASH_OPTLOCK;
                emu->flash_optkey_stage = 0u;
            }
            break;
        case 0x10: emu->flash_sr &= ~(val & 0xC3FBu); break;
        case 0x14:
            if (emu->flash_cr & FLASH_LOCK) break;
            {
                uint32_t was_optlock = emu->flash_cr & FLASH_OPTLOCK;
                emu->flash_cr = val | was_optlock;
                if (val & FLASH_LOCK) emu->flash_cr |= FLASH_LOCK | FLASH_OPTLOCK;
                if (!(val & 1u)) emu->flash_pending = 0u;
                if ((val & ((1u << 16) | 2u)) == ((1u << 16) | 2u)) {
                    uint32_t page = (val >> 3) & 15u;
                    uint32_t offset = page * 2048u;
                    if (protected_page(emu, page))
                        emu->flash_sr |= FLASH_WRPERR;
                    else if (emu->flash_size < 2048u || offset > emu->flash_size - 2048u)
                        emu->flash_sr |= FLASH_PGAERR;
                    else {
                        memset(emu->mem + CORTEX_EMU_FLASH_OFFSET + offset, 0xFF, 2048u);
                        emu->flash_icache_valid = 0u;
                        emu->flash_fetch_last_word = 0xFFFFFFFFu;
                        if (emu->in_cpu_exec) {
                            uint32_t erase_cycles = (uint32_t)(((uint64_t)emu->clock_hclk_hz * 22024ull) / 1000000ull);
                            emu->flash_busy_cycles = erase_cycles ? erase_cycles : 1u;
                            emu->flash_sr |= FLASH_BSY1 | FLASH_CFGBSY;
                        } else if (emu->flash_cr & FLASH_EOPIE) {
                            emu->flash_sr |= 1u;
                        }
                    }
                    if (!emu->flash_busy_cycles) emu->flash_cr &= ~(1u << 16);
                }
                if ((val & FLASH_OPTSTRT) && !was_optlock && !(val & FLASH_LOCK)) {
                    uint8_t prev_rdp = emu->flash_rdp_committed ? emu->flash_rdp_committed : 0xAAu;
                    uint8_t next_rdp = (uint8_t)(emu->flash_optr & 0xFFu);
                    if (prev_rdp == 0xCCu) {
                        emu->flash_sr |= FLASH_WRPERR;
                        emu->flash_cr &= ~FLASH_OPTSTRT;
                    } else {
                        if (prev_rdp != 0xAAu && next_rdp == 0xAAu) {
                            memset(emu->mem + CORTEX_EMU_FLASH_OFFSET, 0xFF, emu->flash_size);
                            emu->flash_icache_valid = 0u;
                            emu->flash_fetch_last_word = 0xFFFFFFFFu;
                        }
                        emu->flash_rdp_committed = next_rdp;
                        emu->flash_optr_nvm = emu->flash_optr;
                        emu->flash_wrp1ar_nvm = emu->flash_wrp1ar;
                        emu->flash_wrp1br_nvm = emu->flash_wrp1br;
                        if (emu->in_cpu_exec) {
                            uint32_t ob_cycles = (uint32_t)(((uint64_t)emu->clock_hclk_hz * 22024ull) / 1000000ull);
                            emu->flash_busy_cycles = ob_cycles ? ob_cycles : 1u;
                            emu->flash_sr |= FLASH_BSY1 | FLASH_CFGBSY;
                        } else {
                            emu->flash_cr &= ~FLASH_OPTSTRT;
                        }
                    }
                }
                if ((val & FLASH_OBL_LAUNCH) && !was_optlock && !(val & FLASH_LOCK)) {
                    extern void cortex_emu_reset(cortex_emu_t *);
                    emu->flash_optr = emu->flash_optr_nvm;
                    emu->flash_wrp1ar = emu->flash_wrp1ar_nvm;
                    emu->flash_wrp1br = emu->flash_wrp1br_nvm;
                    emu->flash_cr &= ~FLASH_OBL_LAUNCH;
                    cortex_emu_reset(emu);
                }
            }
            break;
        case 0x20:
            if (!(emu->flash_cr & (FLASH_LOCK | FLASH_OPTLOCK))) emu->flash_optr = val;
            break;
        case 0x2C:
            if (!(emu->flash_cr & (FLASH_LOCK | FLASH_OPTLOCK))) emu->flash_wrp1ar = val;
            break;
        case 0x30:
            if (!(emu->flash_cr & (FLASH_LOCK | FLASH_OPTLOCK))) emu->flash_wrp1br = val;
            break;
        default: break;
    }
}
