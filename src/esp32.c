/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include "esp32_device.h"
#include <stdlib.h>
#include <string.h>

static void esp32_free_hw(void *ptr) {
    esp32_device_t *hw = ptr;
    if (!hw) return;
    free(hw->flash);
    free(hw->psram);
    free(hw->rom);
    free(hw->dram);
    free(hw->iram);
    free(hw->rtc_fast);
    free(hw->rtc_slow);
    free(hw);
}

static esp32_device_t *esp32_hw(emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != esp32_free_hw) return NULL;
    return (esp32_device_t *)m->owned_device;
}

static const esp32_device_t *esp32_hw_const(const emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != esp32_free_hw) return NULL;
    return (const esp32_device_t *)m->owned_device;
}

emu_machine_t *emu_esp32_create(uint32_t core_count, uint32_t flash_size, uint32_t psram_size, uint32_t cpu_hz) {
    if (core_count == 0u) core_count = 2u;
    if (core_count > 2u) return NULL;
    if (flash_size == 0u) flash_size = ESP32_DEFAULT_FLASH;
    if (flash_size > ESP32_MAX_FLASH || (flash_size & 0xFFFFu)) return NULL;
    if (psram_size > ESP32_PSRAM_SIZE || (psram_size & 0xFFFFu)) return NULL;
    if (cpu_hz == 0u) cpu_hz = ESP32_DEFAULT_HZ;
    if (cpu_hz != 80000000u && cpu_hz != 160000000u && cpu_hz != 240000000u) return NULL;

    emu_machine_t *m = emu_machine_create(cpu_hz);
    if (!m) return NULL;

    esp32_device_t *hw = calloc(1, sizeof(*hw));
    uint8_t *flash = malloc(flash_size);
    uint8_t *psram = psram_size ? calloc(1, psram_size) : NULL;
    uint8_t *rom = malloc(ESP32_ROM_SIZE);
    uint8_t *dram = calloc(1, ESP32_DRAM_SIZE);
    uint8_t *iram = calloc(1, ESP32_IRAM_SIZE);
    uint8_t *rtc_fast = calloc(1, ESP32_RTC_FAST_SIZE);
    uint8_t *rtc_slow = calloc(1, ESP32_RTC_SLOW_SIZE);
    if (!hw || !flash || (psram_size && !psram) || !rom || !dram || !iram || !rtc_fast || !rtc_slow) {
        free(flash);
        free(psram);
        free(rom);
        free(dram);
        free(iram);
        free(rtc_fast);
        free(rtc_slow);
        free(hw);
        emu_machine_destroy(m);
        return NULL;
    }
    memset(flash, 0xFF, flash_size);
    esp32_device_init(hw, core_count, flash, flash_size, psram, psram_size, rom, dram, iram, rtc_fast, rtc_slow, cpu_hz);
    hw->machine = m;
    m->owned_device = hw;
    m->owned_device_free = esp32_free_hw;

    if (emu_machine_map_device(m, ESP32_DCACHE_XIP_BASE, ESP32_DCACHE_XIP_SIZE, &esp32_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, ESP32_PSRAM_BASE, ESP32_PSRAM_SIZE, &esp32_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, ESP32_PERIPH_BASE, ESP32_PERIPH_SIZE, &esp32_device_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, ESP32_RTC_FAST_D_BASE, hw->rtc_fast, ESP32_RTC_FAST_SIZE, 1) != EMU_OK ||
        emu_machine_map_memory(m, ESP32_DRAM_BASE, hw->dram, ESP32_DRAM_SIZE, 1) != EMU_OK ||
        emu_machine_map_device(m, ESP32_ROM_BASE, ESP32_ROM_SIZE, &esp32_flash_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, ESP32_IRAM_BASE, hw->iram, ESP32_IRAM_SIZE, 1) != EMU_OK ||
        emu_machine_map_device(m, ESP32_RTC_FAST_I_BASE, ESP32_RTC_FAST_SIZE, &esp32_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, ESP32_ICACHE_XIP_BASE, ESP32_ICACHE_XIP_SIZE, &esp32_flash_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, ESP32_RTC_SLOW_BASE, hw->rtc_slow, ESP32_RTC_SLOW_SIZE, 1) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }

    emu_cpu_config_t cfg = {
        .architecture = EMU_ARCH_XTENSA,
        .model = EMU_XTENSA_MODEL_LX6,
        .features = EMU_XTENSA_LX6_FEATURES,
        .clock_hz = cpu_hz,
        .code_base = ESP32_IRAM_BASE,
        .data_base = ESP32_DRAM_BASE,
        .code_size = ESP32_IRAM_SIZE,
        .data_size = ESP32_DRAM_SIZE,
    };
    for (uint32_t c = 0u; c < core_count; ++c) {
        uint32_t cid = 0u;
        if (emu_machine_add_cpu(m, emu_xtensa_backend(), &cfg, ESP32_ROM_BASE, &cid) != EMU_OK) {
            emu_machine_destroy(m);
            return NULL;
        }
        hw->cpu[c] = (emu_xtensa_cpu_t *)emu_machine_cpu_state(m, c);
    }
    if (core_count > 1u && hw->cpu[1]) hw->cpu[1]->run_state = EMU_SLEEPING; /* Held in reset until PRO_CPU enables APP_CPU */
    return m;
}

emu_result_t emu_esp32_load_rom(emu_machine_t *m, const void *data, size_t size) {
    esp32_device_t *hw = esp32_hw(m);
    if (!hw || !hw->rom || !data || !size || size > ESP32_ROM_SIZE) return EMU_INVALID;
    memset(hw->rom, 0xFF, ESP32_ROM_SIZE);
    memcpy(hw->rom, data, size);
    hw->rom_loaded = 1u;
    hw->rom_missing = 0u;
    return EMU_OK;
}

emu_result_t emu_esp32_load_flash(emu_machine_t *m, uint32_t offset, const void *data, size_t size) {
    esp32_device_t *hw = esp32_hw(m);
    if (!hw || !hw->flash || !data || !size || offset >= hw->flash_size || size > hw->flash_size - offset) return EMU_INVALID;
    memcpy(hw->flash + offset, data, size);
    return EMU_OK;
}

emu_result_t emu_esp32_set_gpio_input(emu_machine_t *m, uint64_t mask, uint64_t levels) {
    esp32_device_t *hw = esp32_hw(m);
    if (!hw) return EMU_INVALID;
    hw->gpio_ext_mask = (uint32_t)mask;
    hw->gpio_ext_levels = (uint32_t)levels;
    hw->gpio_ext_mask1 = (uint32_t)(mask >> 32) & 0xFFu;
    hw->gpio_ext_levels1 = (uint32_t)(levels >> 32) & 0xFFu;
    esp32_gpio_update(hw);
    return EMU_OK;
}

uint64_t emu_esp32_get_gpio_output(const emu_machine_t *m) {
    const esp32_device_t *hw = esp32_hw_const(m);
    if (!hw) return 0u;
    return (uint64_t)(hw->gpio_out & hw->gpio_enable) | ((uint64_t)((hw->gpio_out1 & hw->gpio_enable1) & 0xFFu) << 32);
}

emu_result_t emu_esp32_uart_push_rx(emu_machine_t *m, uint32_t uart_idx, uint8_t byte) {
    esp32_device_t *hw = esp32_hw(m);
    if (!hw || uart_idx >= 3u) return EMU_INVALID;
    if (!esp_fifo_push(&hw->uart_rx[uart_idx], byte)) return EMU_BUSY;
    hw->uart_int_raw[uart_idx] |= 1u;
    esp32_route_irq(hw, ESP32_SRC_UART0 + uart_idx, (hw->uart_int_raw[uart_idx] & hw->uart_int_ena[uart_idx]) != 0u);
    return EMU_OK;
}

int32_t emu_esp32_uart_pop_tx(emu_machine_t *m, uint32_t uart_idx) {
    esp32_device_t *hw = esp32_hw(m);
    return (hw && uart_idx < 3u) ? esp_fifo_pop(&hw->uart_tx[uart_idx]) : -1;
}

emu_result_t emu_esp32_set_adc_mv(emu_machine_t *m, uint32_t channel, uint32_t mv) {
    esp32_device_t *hw = esp32_hw(m);
    if (!hw || channel >= 18u) return EMU_INVALID;
    hw->adc_mv[channel] = mv > 3300u ? 3300u : mv;
    return EMU_OK;
}

emu_result_t emu_esp32_wireless_attach(emu_machine_t *m, int wifi_attached, int bt_attached) {
    esp32_device_t *hw = esp32_hw(m);
    if (!hw) return EMU_INVALID;
    hw->wifi.attached = wifi_attached ? 1u : 0u;
    hw->wifi.status = hw->wifi.attached ? 1u : 0x80000000u;
    hw->bt.attached = bt_attached ? 1u : 0u;
    hw->bt.status = hw->bt.attached ? 1u : 0x80000000u;
    return EMU_OK;
}

uint32_t emu_esp32_get_rom_missing(const emu_machine_t *m) {
    const esp32_device_t *hw = esp32_hw_const(m);
    return hw ? hw->rom_missing : 0u;
}

emu_result_t emu_esp32_pcnt_pulse(emu_machine_t *m, uint32_t unit, int32_t delta) {
    esp32_device_t *hw = esp32_hw(m);
    if (!hw || unit >= 8u) return EMU_INVALID;
    int32_t next = (int32_t)hw->pcnt_cnt[unit] + delta;
    int16_t hi = (int16_t)(hw->pcnt_limit[unit] & 0xFFFFu);
    int16_t lo = (int16_t)((hw->pcnt_limit[unit] >> 16) & 0xFFFFu);
    if (hi > 0 && next >= hi) {
        hw->pcnt_status[unit] |= (1u << 5);
        next = 0;
    } else if (lo < 0 && next <= lo) {
        hw->pcnt_status[unit] |= (1u << 4);
        next = 0;
    } else if (next == 0) {
        hw->pcnt_status[unit] |= (1u << 6);
    }
    hw->pcnt_cnt[unit] = (int16_t)next;
    return EMU_OK;
}

emu_result_t emu_esp32_wifi_push_rx(emu_machine_t *m, const void *data, uint32_t len) {
    esp32_device_t *hw = esp32_hw(m);
    if (!hw || !hw->wifi.attached) return EMU_INVALID;
    return esp_wifi_push_pkt(hw->wifi.rx_pkt, hw->wifi.rx_len, &hw->wifi.rx_head, &hw->wifi.rx_count, data, len) ? EMU_OK : EMU_BUSY;
}

int32_t emu_esp32_wifi_pop_tx(emu_machine_t *m, void *out, uint32_t max_len) {
    esp32_device_t *hw = esp32_hw(m);
    if (!hw || !hw->wifi.attached) return -1;
    return esp_wifi_pop_pkt(hw->wifi.tx_pkt, hw->wifi.tx_len, &hw->wifi.tx_tail, &hw->wifi.tx_count, out, max_len);
}
