/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include "rp2350_device.h"
#include <stdlib.h>
#include <string.h>

#define RP2350_RV_SYSCLK_HZ 150000000u
#define RP2350_RV_FLASH_BASE 0x10000000u
#define RP2350_RV_DEFAULT_FLASH (4u * 1024u * 1024u)
#define RP2350_RV_MAX_FLASH (16u * 1024u * 1024u)
#define RP2350_RV_SRAM_BASE 0x20000000u
#define RP2350_RV_SRAM_SIZE (520u * 1024u)

static rp2350_device_t *rp2350_rv_hw(emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != free) return NULL;
    return (rp2350_device_t *)m->owned_device;
}

emu_machine_t *emu_rp2350_rv_create(uint32_t flash_size, uint32_t entry0, uint32_t entry1) {
    if (flash_size == 0u) flash_size = RP2350_RV_DEFAULT_FLASH;
    if (flash_size > RP2350_RV_MAX_FLASH || (flash_size & 0xFFFu)) return NULL;

    emu_machine_t *m = emu_machine_create(RP2350_RV_SYSCLK_HZ);
    if (!m) return NULL;

    rp2350_device_t *hw = calloc(1, sizeof(*hw));
    if (!hw) {
        emu_machine_destroy(m);
        return NULL;
    }
    hw->is_riscv_mode = 1u;
    hw->rp2350_archsel = 3u;
    rp2350_device_reset(hw);
    m->owned_device = hw;
    m->owned_device_free = free;

    if (emu_machine_map_memory(m, 0x00000000u, hw->rp2350_rom, sizeof(hw->rp2350_rom), 0) != EMU_OK ||
        emu_machine_map_ram(m, RP2350_RV_FLASH_BASE, flash_size, 0) != EMU_OK ||
        emu_machine_map_ram(m, RP2350_RV_SRAM_BASE, RP2350_RV_SRAM_SIZE, 1) != EMU_OK ||
        emu_machine_map_device(m, 0x40000000u, 0x20000000u, &rp2350_device_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, 0xD0000000u, 0x00000200u, &rp2350_device_ops, hw) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }

    uint32_t e0 = entry0 ? entry0 : RP2350_RV_FLASH_BASE;
    uint32_t e1 = entry1 ? entry1 : RP2350_RV_FLASH_BASE;
    emu_cpu_config_t cfg = {
        .architecture = EMU_ARCH_RISCV,
        .model = EMU_RISCV_MODEL_HAZARD3,
        .features = EMU_RISCV_HAZARD3_FEATURES,
        .clock_hz = RP2350_RV_SYSCLK_HZ,
        .code_base = RP2350_RV_FLASH_BASE,
        .data_base = RP2350_RV_SRAM_BASE,
        .code_size = flash_size,
        .data_size = RP2350_RV_SRAM_SIZE,
    };
    uint32_t id0 = 0, id1 = 0;
    if (emu_machine_add_cpu(m, emu_riscv_backend(), &cfg, e0, &id0) != EMU_OK ||
        emu_machine_add_cpu(m, emu_riscv_backend(), &cfg, e1, &id1) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }

    if (entry1 == 0u) {
        hw->core1_off = 0x01000000u;
        emu_machine_core_enable(m, 1u, 0);
    }
    return m;
}

emu_result_t emu_rp2350_rv_load_rom(emu_machine_t *m, const void *data, size_t size) {
    rp2350_device_t *hw = rp2350_rv_hw(m);
    if (!hw || !data || !size || size > sizeof(hw->rp2350_rom)) return EMU_INVALID;
    memset(hw->rp2350_rom, 0, sizeof(hw->rp2350_rom));
    memcpy(hw->rp2350_rom, data, size);
    hw->rp2350_rom_loaded = 1u;
    return EMU_OK;
}

emu_result_t emu_rp2350_rv_start_core1(emu_machine_t *m, uint32_t entry) {
    rp2350_device_t *hw = rp2350_rv_hw(m);
    if (!hw || (entry & 1u)) return EMU_INVALID;
    emu_result_t r = emu_machine_reset_cpu(m, 1u, entry);
    if (r != EMU_OK) return r;
    hw->core1_off = 0u;
    hw->core1_power_pending = 0u;
    return emu_machine_core_enable(m, 1u, 1);
}

emu_result_t emu_rp2350_rv_set_gpio_external(emu_machine_t *m, uint32_t mask, uint32_t levels) {
    rp2350_device_t *hw = rp2350_rv_hw(m);
    if (!hw) return EMU_INVALID;
    hw->rp2350_gpio_external_mask = mask & 0x3FFFFFFFu;
    hw->rp2350_gpio_external_levels = levels & 0x3FFFFFFFu;
    return EMU_OK;
}
