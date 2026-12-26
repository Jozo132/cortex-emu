/* SPDX-License-Identifier: MIT */
#include "ch32v_v4_device.h"
#include "emu_machine_internal.h"
#include <stdlib.h>
#include <string.h>

static void ch32v307_free_hw(void *ptr) {
    ch32v307_device_t *hw = ptr;
    if (!hw) return;
    free(hw->flash);
    free(hw->sram);
    free(hw->boot_rom);
    free(hw);
}

static ch32v307_device_t *ch32v307_hw(emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != ch32v307_free_hw) return NULL;
    return (ch32v307_device_t *)m->owned_device;
}

static const ch32v307_device_t *ch32v307_hw_const(const emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != ch32v307_free_hw) return NULL;
    return (const ch32v307_device_t *)m->owned_device;
}

emu_machine_t *emu_ch32v307_create(uint32_t sram_cfg, uint32_t boot_mode) {
    if (sram_cfg > 3u || boot_mode > EMU_CH32V003_BOOT_SYSTEM) return NULL;
    /* CH32V307 Option Byte SRAM_CODE_MODE: 0=256K/64K, 1=192K/128K, 2=224K/96K, 3=288K/32K */
    static const uint32_t flash_kb[4] = {256u, 192u, 224u, 288u};
    static const uint32_t sram_kb[4] = {64u, 128u, 96u, 32u};
    uint32_t flash_size = flash_kb[sram_cfg] * 1024u;
    uint32_t sram_size = sram_kb[sram_cfg] * 1024u;

    emu_machine_t *m = emu_machine_create(CH32V307_MAX_HZ);
    if (!m) return NULL;

    ch32v307_device_t *hw = calloc(1, sizeof(*hw));
    uint8_t *flash = malloc(flash_size);
    uint8_t *sram = calloc(1, sram_size);
    uint8_t *boot_rom = malloc(CH32V307_BOOT_ROM_SIZE);
    if (!hw || !flash || !sram || !boot_rom) {
        free(flash);
        free(sram);
        free(boot_rom);
        free(hw);
        emu_machine_destroy(m);
        return NULL;
    }
    memset(flash, 0xFF, flash_size);
    memset(boot_rom, 0xFF, CH32V307_BOOT_ROM_SIZE);
    ch32v307_device_init(hw, flash, flash_size, sram, sram_size, boot_rom, sram_cfg, boot_mode);
    hw->machine = m;
    m->owned_device = hw;
    m->owned_device_free = ch32v307_free_hw;

    if (emu_machine_map_device(m, 0x00000000u, flash_size, &ch32v307_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, CH32V307_FLASH_BASE, flash_size, &ch32v307_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, CH32V307_BOOT_ROM_BASE, 0x8000u, &ch32v307_device_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, CH32V307_SRAM_BASE, hw->sram, sram_size, 1) != EMU_OK ||
        emu_machine_map_device(m, 0x40000000u, 0x40000u, &ch32v307_device_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, 0x50000000u, 0x70000u, &ch32v307_device_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, 0xA0000000u, 0x01000u, &ch32v307_device_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, 0xE0000000u, 0x10000u, &ch32v307_device_ops, hw) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    m->region[0].ram = hw->flash;
    m->region[1].ram = hw->flash;

    emu_cpu_config_t cfg = {
        .architecture = EMU_ARCH_RISCV,
        .model = EMU_RISCV_MODEL_QINGKE_V4F,
        .features = EMU_RISCV_QINGKE_V4F_FEATURES,
        .clock_hz = CH32V307_MAX_HZ,
        .code_base = CH32V307_FLASH_BASE,
        .data_base = CH32V307_SRAM_BASE,
        .code_size = flash_size,
        .data_size = sram_size,
    };
    uint32_t core_id = 0u;
    if (emu_machine_add_cpu(m, emu_riscv_backend(), &cfg, 0x00000000u, &core_id) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    hw->cpu = (emu_riscv_cpu_t *)emu_machine_cpu_state(m, 0u);
    return m;
}

emu_machine_t *emu_ch32v208_create(uint32_t boot_mode) {
    if (boot_mode > EMU_CH32V003_BOOT_SYSTEM) return NULL;
    /* CH32V208WBU6: 128 KiB zero-wait flash + 64 KiB SRAM, QingKe V4C (RV32IMAC, no FPU) */
    const uint32_t flash_size = 128u * 1024u;
    const uint32_t sram_size = 64u * 1024u;

    emu_machine_t *m = emu_machine_create(CH32V307_MAX_HZ);
    if (!m) return NULL;

    ch32v307_device_t *hw = calloc(1, sizeof(*hw));
    uint8_t *flash = malloc(flash_size);
    uint8_t *sram = calloc(1, sram_size);
    uint8_t *boot_rom = malloc(CH32V307_BOOT_ROM_SIZE);
    if (!hw || !flash || !sram || !boot_rom) {
        free(flash);
        free(sram);
        free(boot_rom);
        free(hw);
        emu_machine_destroy(m);
        return NULL;
    }
    memset(flash, 0xFF, flash_size);
    memset(boot_rom, 0xFF, CH32V307_BOOT_ROM_SIZE);
    ch32v307_device_init(hw, flash, flash_size, sram, sram_size, boot_rom, 0u, boot_mode);
    hw->variant = 1u;
    hw->machine = m;
    m->owned_device = hw;
    m->owned_device_free = ch32v307_free_hw;

    if (emu_machine_map_device(m, 0x00000000u, flash_size, &ch32v307_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, CH32V307_FLASH_BASE, flash_size, &ch32v307_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, CH32V307_BOOT_ROM_BASE, 0x8000u, &ch32v307_device_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, CH32V307_SRAM_BASE, hw->sram, sram_size, 1) != EMU_OK ||
        emu_machine_map_device(m, 0x40000000u, 0x40000u, &ch32v307_device_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, 0x50000000u, 0x70000u, &ch32v307_device_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, 0xA0000000u, 0x01000u, &ch32v307_device_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, 0xE0000000u, 0x10000u, &ch32v307_device_ops, hw) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    m->region[0].ram = hw->flash;
    m->region[1].ram = hw->flash;

    emu_cpu_config_t cfg = {
        .architecture = EMU_ARCH_RISCV,
        .model = EMU_RISCV_MODEL_QINGKE_V4,
        .features = EMU_RISCV_QINGKE_V4C_FEATURES,
        .clock_hz = CH32V307_MAX_HZ,
        .code_base = CH32V307_FLASH_BASE,
        .data_base = CH32V307_SRAM_BASE,
        .code_size = flash_size,
        .data_size = sram_size,
    };
    uint32_t core_id = 0u;
    if (emu_machine_add_cpu(m, emu_riscv_backend(), &cfg, 0x00000000u, &core_id) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    hw->cpu = (emu_riscv_cpu_t *)emu_machine_cpu_state(m, 0u);
    return m;
}

emu_result_t emu_ch32v307_load_flash(emu_machine_t *m, uint32_t offset, const void *data, size_t size) {
    ch32v307_device_t *hw = ch32v307_hw(m);
    if (!hw || !hw->flash || !data || !size || offset >= hw->flash_size || size > hw->flash_size - offset) return EMU_INVALID;
    memcpy(hw->flash + offset, data, size);
    return EMU_OK;
}

emu_result_t emu_ch32v307_load_boot_rom(emu_machine_t *m, const void *data, size_t size) {
    ch32v307_device_t *hw = ch32v307_hw(m);
    if (!hw || !hw->boot_rom || !data || !size || size > CH32V307_BOOT_ROM_SIZE) return EMU_INVALID;
    memset(hw->boot_rom, 0xFF, CH32V307_BOOT_ROM_SIZE);
    memcpy(hw->boot_rom, data, size);
    hw->boot_rom_loaded = 1u;
    hw->boot_rom_missing = 0u;
    return EMU_OK;
}

emu_result_t emu_ch32v307_set_gpio_input(emu_machine_t *m, uint32_t port, uint32_t mask, uint32_t levels) {
    ch32v307_device_t *hw = ch32v307_hw(m);
    if (!hw || port >= 5u) return EMU_INVALID;
    hw->gpio[port].ext_mask = mask & 0xFFFFu;
    hw->gpio[port].ext_levels = levels & 0xFFFFu;
    ch32v307_gpio_update_exti(hw, port);
    return EMU_OK;
}

uint32_t emu_ch32v307_get_gpio_output(const emu_machine_t *m, uint32_t port) {
    const ch32v307_device_t *hw = ch32v307_hw_const(m);
    return (hw && port < 5u) ? ch32v307_gpio_read_indr(hw, port) : 0u;
}

emu_result_t emu_ch32v307_set_adc_channel(emu_machine_t *m, uint32_t adc_idx, uint32_t channel, uint32_t mv) {
    ch32v307_device_t *hw = ch32v307_hw(m);
    if (!hw || adc_idx >= 2u || channel >= 18u) return EMU_INVALID;
    hw->adc[adc_idx].ch_mv[channel] = mv;
    return EMU_OK;
}

emu_result_t emu_ch32v307_uart_push_rx(emu_machine_t *m, uint32_t uart_idx, uint8_t byte) {
    ch32v307_device_t *hw = ch32v307_hw(m);
    if (!hw || uart_idx >= 8u) return EMU_INVALID;
    ch32v307_uart_t *u = &hw->uart[uart_idx];
    if (u->rx_count >= CH32V307_FIFO_SIZE) return EMU_BUSY;
    u->rx_fifo[u->rx_head] = byte;
    u->rx_head = (u->rx_head + 1u) % CH32V307_FIFO_SIZE;
    u->rx_count++;
    if (!(u->statr & (1u << 5))) {
        u->rx_dr = u->rx_fifo[u->rx_tail];
        u->rx_tail = (u->rx_tail + 1u) % CH32V307_FIFO_SIZE;
        u->rx_count--;
        u->statr |= (1u << 5);
    }
    return EMU_OK;
}

int32_t emu_ch32v307_uart_pop_tx(emu_machine_t *m, uint32_t uart_idx) {
    ch32v307_device_t *hw = ch32v307_hw(m);
    if (!hw || uart_idx >= 8u || hw->uart[uart_idx].tx_count == 0u) return -1;
    ch32v307_uart_t *u = &hw->uart[uart_idx];
    uint8_t b = u->tx_fifo[u->tx_tail];
    u->tx_tail = (u->tx_tail + 1u) % CH32V307_FIFO_SIZE;
    u->tx_count--;
    return (int32_t)b;
}

uint32_t emu_ch32v307_get_dac_output(const emu_machine_t *m, uint32_t channel) {
    const ch32v307_device_t *hw = ch32v307_hw_const(m);
    return (hw && channel < 2u) ? hw->dac_dor[channel] : 0u;
}

uint32_t emu_ch32v307_get_boot_rom_missing(const emu_machine_t *m) {
    const ch32v307_device_t *hw = ch32v307_hw_const(m);
    return hw ? hw->boot_rom_missing : 0u;
}

extern uint32_t ch32v208_ble_crc24(const uint8_t *data, size_t len, uint32_t init);

int32_t emu_ch32v208_ble_pop_tx(emu_machine_t *m, uint8_t *out, size_t max_len, uint32_t *out_chan, uint32_t *out_crc24) {
    ch32v307_device_t *hw = ch32v307_hw(m);
    if (!hw || hw->variant != 1u || !hw->ble_tx_pending) return -1;
    uint32_t n = hw->ble_tx_pdu_len;
    if (out && max_len > 0u) {
        size_t copy = n < max_len ? n : max_len;
        memcpy(out, hw->ble_tx_pdu, copy);
    }
    if (out_chan) *out_chan = hw->ble_tx_pdu_chan;
    if (out_crc24) *out_crc24 = hw->ble_tx_pdu_crc24;
    hw->ble_tx_pending = 0u;
    return (int32_t)n;
}

emu_result_t emu_ch32v208_ble_push_rx(emu_machine_t *m, const uint8_t *pdu, size_t len, uint32_t chan, int32_t rssi_dbm) {
    ch32v307_device_t *hw = ch32v307_hw(m);
    if (!hw || hw->variant != 1u || !pdu || len < 2u || len > 257u) return EMU_INVALID;
    if (!(hw->ble_ctrl & 0x05u) || hw->ble_rx_addr < CH32V307_SRAM_BASE ||
        (hw->ble_rx_addr - CH32V307_SRAM_BASE) + len > hw->sram_size) {
        return EMU_BUSY;
    }
    memcpy(hw->sram + (hw->ble_rx_addr - CH32V307_SRAM_BASE), pdu, len);
    hw->ble_rx_len = (uint32_t)len;
    hw->ble_chan = chan % 40u;
    hw->ble_rssi = rssi_dbm;
    hw->ble_crc24 = ch32v208_ble_crc24(pdu, len, hw->ble_crc_init);
    hw->ble_rx_count++;
    hw->ble_stat |= (1u << 2) | (1u << 3) | (1u << 4);
    hw->ble_intfr |= (1u << 2);
    if (hw->cpu && (hw->ble_inten & (1u << 2))) riscv_cpu_interrupt(hw->cpu, CH32V208_IRQ_LLE, 1);
    return EMU_OK;
}
