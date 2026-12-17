/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include "esp32c3_device.h"
#include <stdlib.h>
#include <string.h>

static void esp32c3_free_hw(void *ptr) {
    esp32c3_device_t *hw = ptr;
    if (!hw) return;
    free(hw->flash);
    free(hw->rom);
    free(hw->sram);
    free(hw);
}

static esp32c3_device_t *esp32c3_hw(emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != esp32c3_free_hw) return NULL;
    return (esp32c3_device_t *)m->owned_device;
}

static const esp32c3_device_t *esp32c3_hw_const(const emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != esp32c3_free_hw) return NULL;
    return (const esp32c3_device_t *)m->owned_device;
}

emu_machine_t *emu_esp32c3_create(uint32_t flash_size) {
    if (flash_size == 0u) flash_size = ESP32C3_DEFAULT_FLASH;
    if (flash_size > ESP32C3_MAX_FLASH || (flash_size & 0xFFFFu)) return NULL;

    emu_machine_t *m = emu_machine_create(ESP32C3_CPU_HZ);
    if (!m) return NULL;

    esp32c3_device_t *hw = calloc(1, sizeof(*hw));
    uint8_t *flash = malloc(flash_size);
    uint8_t *rom = malloc(ESP32C3_ROM_SIZE);
    uint8_t *sram = calloc(1, ESP32C3_SRAM_SIZE);
    if (!hw || !flash || !rom || !sram) {
        free(flash);
        free(rom);
        free(sram);
        free(hw);
        emu_machine_destroy(m);
        return NULL;
    }
    memset(flash, 0xFF, flash_size);
    esp32c3_device_init(hw, flash, flash_size, rom, sram);
    hw->machine = m;
    m->owned_device = hw;
    m->owned_device_free = esp32c3_free_hw;

    /* Map ESP32-C3 memory map:
       - 0x3C000000: DCache Flash XIP window (MMU-translated)
       - 0x3FC80000: DRAM (aliases hw->sram + 0x4000)
       - 0x40000000: Internal ROM (explicit rom_missing fault until loaded)
       - 0x4037C000: IRAM (hw->sram; shares backing storage with DRAM!)
       - 0x42000000: ICache Flash XIP window (MMU-translated; ELF/ESP loader can target this)
       - 0x50000000: RTC Fast Memory
       - 0x60000000: Peripheral Bus */
    uint32_t win = flash_size < ESP32C3_CACHE_WINDOW ? flash_size : ESP32C3_CACHE_WINDOW;
    if (emu_machine_map_device(m, ESP32C3_DCACHE_BASE, win, &esp32c3_flash_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, ESP32C3_DRAM_BASE, hw->sram + 0x4000u, ESP32C3_DRAM_SIZE, 1) != EMU_OK ||
        emu_machine_map_device(m, ESP32C3_ROM_BASE, ESP32C3_ROM_SIZE, &esp32c3_device_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, ESP32C3_IRAM_BASE, hw->sram, ESP32C3_SRAM_SIZE, 1) != EMU_OK ||
        emu_machine_map_device(m, ESP32C3_ICACHE_BASE, win, &esp32c3_flash_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, ESP32C3_RTC_MEM_BASE, hw->rtc_mem, ESP32C3_RTC_MEM_SIZE, 1) != EMU_OK ||
        emu_machine_map_device(m, 0x60000000u, 0x000D0000u, &esp32c3_device_ops, hw) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    /* Expose hw->flash to ELF/ESP loaders on ICache (region 4) while keeping MMU interception active */
    m->region[4].ram = hw->flash;

    emu_cpu_config_t cfg = {
        .architecture = EMU_ARCH_RISCV,
        .model = EMU_RISCV_MODEL_ESP32C3,
        .features = EMU_RISCV_ESP32C3_FEATURES,
        .clock_hz = ESP32C3_CPU_HZ,
        .code_base = ESP32C3_ICACHE_BASE,
        .data_base = ESP32C3_DRAM_BASE,
        .code_size = flash_size,
        .data_size = ESP32C3_DRAM_SIZE,
    };
    uint32_t core_id = 0u;
    if (emu_machine_add_cpu(m, emu_riscv_backend(), &cfg, ESP32C3_ROM_BASE, &core_id) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    hw->cpu = (emu_riscv_cpu_t *)emu_machine_cpu_state(m, 0u);
    riscv_esp_intc_set_thresh(hw->cpu, hw->cpu_irq_thresh);
    return m;
}

emu_result_t emu_esp32c3_load_rom(emu_machine_t *m, const void *data, size_t size) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw || !hw->rom || !data || !size || size > ESP32C3_ROM_SIZE) return EMU_INVALID;
    memset(hw->rom, 0xFF, ESP32C3_ROM_SIZE);
    memcpy(hw->rom, data, size);
    hw->rom_loaded = 1u;
    hw->rom_missing = 0u;
    return EMU_OK;
}

emu_result_t emu_esp32c3_load_flash(emu_machine_t *m, uint32_t offset, const void *data, size_t size) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw || !hw->flash || !data || !size || offset >= hw->flash_size || size > hw->flash_size - offset) return EMU_INVALID;
    memcpy(hw->flash + offset, data, size);
    return EMU_OK;
}

emu_result_t emu_esp32c3_set_gpio_input(emu_machine_t *m, uint32_t mask, uint32_t levels) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw) return EMU_INVALID;
    hw->gpio_ext_mask = mask & 0x003FFFFFu;
    hw->gpio_ext_levels = levels & 0x003FFFFFu;
    esp32c3_gpio_update(hw);
    return EMU_OK;
}

uint32_t emu_esp32c3_get_gpio_output(const emu_machine_t *m) {
    const esp32c3_device_t *hw = esp32c3_hw_const(m);
    return hw ? (hw->gpio_out & hw->gpio_enable) : 0u;
}

emu_result_t emu_esp32c3_uart_push_rx(emu_machine_t *m, uint32_t uart_idx, uint8_t byte) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw || uart_idx >= 2u) return EMU_INVALID;
    if (!esp_fifo_push(&hw->uart[uart_idx].rx, byte)) return EMU_BUSY;
    hw->uart[uart_idx].int_raw |= 1u; /* RXFIFO_FULL */
    if ((hw->uart[uart_idx].int_raw & hw->uart[uart_idx].int_ena) != 0u) {
        hw->periph_irq_pending |= (UINT64_C(1) << (ESP32C3_SRC_UART0 + uart_idx));
        esp32c3_update_irqs(hw);
    }
    return EMU_OK;
}

int32_t emu_esp32c3_uart_pop_tx(emu_machine_t *m, uint32_t uart_idx) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw || uart_idx >= 2u) return -1;
    return esp_fifo_pop(&hw->uart[uart_idx].tx);
}

emu_result_t emu_esp32c3_usb_jtag_push_rx(emu_machine_t *m, uint8_t byte) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw) return EMU_INVALID;
    if (!esp_fifo_push(&hw->usb_rx, byte)) return EMU_BUSY;
    hw->usb_int_raw |= (1u << 2);
    if (hw->usb_int_raw & hw->usb_int_ena) {
        hw->periph_irq_pending |= (UINT64_C(1) << ESP32C3_SRC_USB_JTAG);
        esp32c3_update_irqs(hw);
    }
    return EMU_OK;
}

int32_t emu_esp32c3_usb_jtag_pop_tx(emu_machine_t *m) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    return hw ? esp_fifo_pop(&hw->usb_tx) : -1;
}

emu_result_t emu_esp32c3_set_adc_channel(emu_machine_t *m, uint32_t channel, uint32_t mv) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw || channel >= 6u) return EMU_INVALID;
    hw->adc_ch_mv[channel] = mv;
    return EMU_OK;
}

emu_result_t emu_esp32c3_wifi_attach(emu_machine_t *m, int attached) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw) return EMU_INVALID;
    hw->wifi.attached = attached ? 1u : 0u;
    hw->wifi.status = hw->wifi.attached ? 1u : 0x80000000u;
    return EMU_OK;
}

emu_result_t emu_esp32c3_wifi_push_rx(emu_machine_t *m, const void *data, size_t len) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw || !hw->wifi.attached || !data || !len || len > ESP_WIFI_MAX_PKT) return EMU_INVALID;
    if (hw->wifi.rx_count >= ESP_WIFI_QUEUE_DEPTH) return EMU_BUSY;
    memcpy(hw->wifi.rx_pkt[hw->wifi.rx_head], data, len);
    hw->wifi.rx_len[hw->wifi.rx_head] = (uint16_t)len;
    hw->wifi.rx_head = (hw->wifi.rx_head + 1u) % ESP_WIFI_QUEUE_DEPTH;
    hw->wifi.rx_count++;
    hw->wifi.int_raw |= 4u;
    if (hw->wifi.int_raw & hw->wifi.int_ena) {
        hw->periph_irq_pending |= (UINT64_C(1) << ESP32C3_SRC_WIFI_MAC);
        esp32c3_update_irqs(hw);
    }
    return EMU_OK;
}

int32_t emu_esp32c3_wifi_pop_tx(emu_machine_t *m, void *buf, size_t cap) {
    esp32c3_device_t *hw = esp32c3_hw(m);
    if (!hw || !hw->wifi.attached || !buf || hw->wifi.tx_count == 0u) return -1;
    uint16_t len = hw->wifi.tx_len[hw->wifi.tx_tail];
    if (len > cap) len = (uint16_t)cap;
    memcpy(buf, hw->wifi.tx_pkt[hw->wifi.tx_tail], len);
    hw->wifi.tx_tail = (hw->wifi.tx_tail + 1u) % ESP_WIFI_QUEUE_DEPTH;
    hw->wifi.tx_count--;
    return (int32_t)len;
}

uint32_t emu_esp32c3_get_rom_missing(const emu_machine_t *m) {
    const esp32c3_device_t *hw = esp32c3_hw_const(m);
    return hw ? hw->rom_missing : 0u;
}

uint32_t emu_esp32c3_get_reset_cause(const emu_machine_t *m) {
    const esp32c3_device_t *hw = esp32c3_hw_const(m);
    return hw ? hw->reset_cause : 0u;
}
