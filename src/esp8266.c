/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include "esp8266_device.h"
#include <stdlib.h>
#include <string.h>

static void esp8266_free_hw(void *ptr) {
    esp8266_device_t *hw = ptr;
    if (!hw) return;
    free(hw->flash);
    free(hw->rom);
    free(hw->iram);
    free(hw->dram);
    free(hw);
}

static esp8266_device_t *esp8266_hw(emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != esp8266_free_hw) return NULL;
    return (esp8266_device_t *)m->owned_device;
}

static const esp8266_device_t *esp8266_hw_const(const emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != esp8266_free_hw) return NULL;
    return (const esp8266_device_t *)m->owned_device;
}

emu_machine_t *emu_esp8266_create(uint32_t flash_size, uint32_t cpu_hz) {
    if (flash_size == 0u) flash_size = ESP8266_DEFAULT_FLASH;
    if (flash_size > ESP8266_MAX_FLASH || (flash_size & 0xFFFFu)) return NULL;
    if (cpu_hz == 0u) cpu_hz = ESP8266_DEFAULT_HZ;
    if (cpu_hz != ESP8266_DEFAULT_HZ && cpu_hz != ESP8266_MAX_HZ) return NULL;

    emu_machine_t *m = emu_machine_create(cpu_hz);
    if (!m) return NULL;

    esp8266_device_t *hw = calloc(1, sizeof(*hw));
    uint8_t *flash = malloc(flash_size);
    uint8_t *rom = malloc(ESP8266_ROM_SIZE);
    uint8_t *iram = calloc(1, ESP8266_IRAM_SIZE);
    uint8_t *dram = calloc(1, ESP8266_DRAM_SIZE);
    if (!hw || !flash || !rom || !iram || !dram) {
        free(flash);
        free(rom);
        free(iram);
        free(dram);
        free(hw);
        emu_machine_destroy(m);
        return NULL;
    }
    memset(flash, 0xFF, flash_size);
    esp8266_device_init(hw, flash, flash_size, rom, iram, dram, cpu_hz);
    hw->machine = m;
    m->owned_device = hw;
    m->owned_device_free = esp8266_free_hw;

    if (emu_machine_map_device(m, 0x3FF00000u, 0x00030000u, &esp8266_device_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, ESP8266_DRAM_BASE, hw->dram, ESP8266_DRAM_SIZE, 1) != EMU_OK ||
        emu_machine_map_device(m, ESP8266_ROM_BASE, ESP8266_ROM_SIZE, &esp8266_device_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, ESP8266_IRAM_BASE, hw->iram, ESP8266_IRAM_SIZE, 1) != EMU_OK ||
        emu_machine_map_device(m, ESP8266_FLASH_XIP_BASE, flash_size, &esp8266_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, 0x60000000u, 0x00002000u, &esp8266_device_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, ESP8266_RADIO_BASE, ESP8266_RADIO_SIZE, &esp8266_device_ops, hw) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    m->region[4].ram = hw->flash;

    emu_cpu_config_t cfg = {
        .architecture = EMU_ARCH_XTENSA,
        .model = EMU_XTENSA_MODEL_LX106,
        .features = EMU_XTENSA_LX106_FEATURES,
        .clock_hz = cpu_hz,
        .code_base = ESP8266_IRAM_BASE,
        .data_base = ESP8266_DRAM_BASE,
        .code_size = ESP8266_IRAM_SIZE,
        .data_size = ESP8266_DRAM_SIZE,
    };
    uint32_t core_id = 0u;
    if (emu_machine_add_cpu(m, emu_xtensa_backend(), &cfg, ESP8266_RESET_VECTOR, &core_id) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    hw->cpu = (emu_xtensa_cpu_t *)emu_machine_cpu_state(m, 0u);
    return m;
}

emu_result_t emu_esp8266_load_rom(emu_machine_t *m, const void *data, size_t size) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw || !hw->rom || !data || !size || size > ESP8266_ROM_SIZE) return EMU_INVALID;
    memset(hw->rom, 0xFF, ESP8266_ROM_SIZE);
    memcpy(hw->rom, data, size);
    hw->rom_loaded = 1u;
    hw->rom_missing = 0u;
    return EMU_OK;
}

emu_result_t emu_esp8266_load_flash(emu_machine_t *m, uint32_t offset, const void *data, size_t size) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw || !hw->flash || !data || !size || offset >= hw->flash_size || size > hw->flash_size - offset) return EMU_INVALID;
    memcpy(hw->flash + offset, data, size);
    return EMU_OK;
}

emu_result_t emu_esp8266_set_identity(emu_machine_t *m, uint32_t otp0, uint32_t otp1, uint32_t otp2, uint32_t otp3,
                                      uint32_t flash_jedec_id) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw || !flash_jedec_id || flash_jedec_id > 0xffffffu) return EMU_INVALID;
    hw->otp[0] = otp0;
    hw->otp[1] = otp1;
    hw->otp[2] = otp2;
    hw->otp[3] = otp3;
    hw->flash_jedec_id = flash_jedec_id;
    return EMU_OK;
}

emu_result_t emu_esp8266_set_gpio_input(emu_machine_t *m, uint32_t mask, uint32_t levels) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw) return EMU_INVALID;
    hw->gpio_ext_mask = mask & 0xFFFFu;
    hw->gpio_ext_levels = levels & 0xFFFFu;
    esp8266_gpio_update(hw);
    return EMU_OK;
}

uint32_t emu_esp8266_get_gpio_output(const emu_machine_t *m) {
    const esp8266_device_t *hw = esp8266_hw_const(m);
    return hw ? (hw->gpio_out & hw->gpio_enable) : 0u;
}

emu_result_t emu_esp8266_uart_push_rx(emu_machine_t *m, uint32_t uart_idx, uint8_t byte) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw || uart_idx >= 2u) return EMU_INVALID;
    if (!esp_fifo_push(&hw->uart_rx[uart_idx], byte)) return EMU_BUSY;
    hw->uart_rx_ticks[uart_idx] = 0u;
    esp8266_uart_update(hw, uart_idx);
    return EMU_OK;
}

int32_t emu_esp8266_uart_pop_tx(emu_machine_t *m, uint32_t uart_idx) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw || uart_idx >= 2u) return -1;
    int32_t byte = esp_fifo_pop(&hw->uart_tx[uart_idx]);
    if (byte >= 0) esp8266_uart_update(hw, uart_idx);
    return byte;
}

emu_result_t emu_esp8266_set_adc_mv(emu_machine_t *m, uint32_t mv) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw) return EMU_INVALID;
    hw->adc_mv = mv > 1000u ? 1000u : mv;
    return EMU_OK;
}

emu_result_t emu_esp8266_set_iq_source(emu_machine_t *m, const int16_t *interleaved, uint32_t pairs) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw || pairs > EMU_ESP8266_IQ_MAX_SAMPLES || (pairs && !interleaved)) return EMU_INVALID;
    if (hw->iq_ticks_left) return EMU_BUSY;

    int32_t sum[2] = {0, 0};
    int64_t products[3] = {0, 0, 0};
    for (uint32_t i = 0; i < pairs; ++i) {
        const int16_t in_phase = interleaved[2u * i], quadrature = interleaved[2u * i + 1u];
        if (in_phase < -512 || in_phase > 511 || quadrature < -512 || quadrature > 511) return EMU_INVALID;
        sum[0] += in_phase;
        sum[1] += quadrature;
        products[0] += in_phase * in_phase;
        products[1] += in_phase * quadrature;
        products[2] += quadrature * quadrature;
    }
    if (pairs) memcpy(hw->iq_source, interleaved, pairs * sizeof(hw->iq_source[0]));
    hw->iq_source_count = pairs;
    hw->iq_period_sum[0] = sum[0];
    hw->iq_period_sum[1] = sum[1];
    memcpy(hw->iq_period_products, products, sizeof(products));
    hw->iq_source_epoch = m->time;
    return EMU_OK;
}

emu_result_t emu_esp8266_wifi_attach(emu_machine_t *m, int attached) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw) return EMU_INVALID;
    hw->wifi.attached = attached ? 1u : 0u;
    hw->wifi.status = hw->wifi.attached ? 1u : 0x80000000u;
    return EMU_OK;
}

uint32_t emu_esp8266_get_rom_missing(const emu_machine_t *m) {
    const esp8266_device_t *hw = esp8266_hw_const(m);
    return hw ? hw->rom_missing : 0u;
}

emu_result_t emu_esp8266_wifi_push_rx(emu_machine_t *m, const void *data, uint32_t len) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw || !hw->wifi.attached) return EMU_INVALID;
    return esp_wifi_push_pkt(hw->wifi.rx_pkt, hw->wifi.rx_len, &hw->wifi.rx_head, &hw->wifi.rx_count, data, len) ? EMU_OK : EMU_BUSY;
}

int32_t emu_esp8266_wifi_pop_tx(emu_machine_t *m, void *out, uint32_t max_len) {
    esp8266_device_t *hw = esp8266_hw(m);
    if (!hw || !hw->wifi.attached) return -1;
    return esp_wifi_pop_pkt(hw->wifi.tx_pkt, hw->wifi.tx_len, &hw->wifi.tx_tail, &hw->wifi.tx_count, out, max_len);
}
