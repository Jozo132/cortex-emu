/* SPDX-License-Identifier: MIT */
#include "ch32v003_device.h"
#include "emu_machine_internal.h"
#include <stdlib.h>
#include <string.h>

static void ch32v003_free_hw(void *ptr) { free(ptr); }

static ch32v003_device_t *ch32v003_hw(emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != ch32v003_free_hw) return NULL;
    return (ch32v003_device_t *)m->owned_device;
}

static const ch32v003_device_t *ch32v003_hw_const(const emu_machine_t *m) {
    if (!m || !m->owned_device || m->owned_device_free != ch32v003_free_hw) return NULL;
    return (const ch32v003_device_t *)m->owned_device;
}

emu_machine_t *emu_ch32v003_create(uint32_t package_variant, uint32_t boot_mode) {
    if (package_variant > EMU_CH32V003_PKG_J4M6) return NULL;
    if (boot_mode > EMU_CH32V003_BOOT_SYSTEM) return NULL;

    emu_machine_t *m = emu_machine_create(CH32V003_MAX_HZ);
    if (!m) return NULL;

    ch32v003_device_t *hw = calloc(1, sizeof(*hw));
    if (!hw) {
        emu_machine_destroy(m);
        return NULL;
    }
    ch32v003_device_init(hw, package_variant, boot_mode);
    hw->machine = m;
    m->owned_device = hw;
    m->owned_device_free = ch32v003_free_hw;

    /* Map memory regions:
       - 0x00000000 (16 KiB): Boot-dependent alias (shares hw->flash or hw->boot_rom)
       - 0x08000000 (16 KiB): Main Flash (shares hw->flash; ELF segments can load here or at 0x00000000)
       - 0x1FFFF000 (4 KiB):  Bootloader ROM (1920 B) + Vendor ESIG + Option Bytes (64 B)
       - 0x20000000 (2 KiB):  SRAM (hw->sram)
       - 0x40000000 (256 KiB): APB1/APB2/AHB peripherals
       - 0xE0000000 (64 KiB):  Debug/SDI + PFIC + QingKe SysTick */
    if (emu_machine_map_device(m, 0x00000000u, CH32V003_FLASH_SIZE, &ch32v003_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, CH32V003_FLASH_BASE, CH32V003_FLASH_SIZE, &ch32v003_flash_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, CH32V003_BOOT_ROM_BASE, 0x1000u, &ch32v003_device_ops, hw) != EMU_OK ||
        emu_machine_map_memory(m, CH32V003_SRAM_BASE, hw->sram, CH32V003_SRAM_SIZE, 1) != EMU_OK ||
        emu_machine_map_device(m, 0x40000000u, 0x40000u, &ch32v003_device_ops, hw) != EMU_OK ||
        emu_machine_map_device(m, 0xE0000000u, 0x10000u, &ch32v003_device_ops, hw) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }

    /* Expose hw->flash to emu_machine_load_elf at both 0x00000000 and 0x08000000 while keeping MMIO interception active. */
    m->region[0].ram = hw->flash;
    m->region[1].ram = hw->flash;

    emu_cpu_config_t cfg = {
        .architecture = EMU_ARCH_RISCV,
        .model = EMU_RISCV_MODEL_QINGKE_V2A,
        .features = EMU_RISCV_QINGKE_V2A_FEATURES,
        .clock_hz = CH32V003_MAX_HZ,
        .code_base = CH32V003_FLASH_BASE,
        .data_base = CH32V003_SRAM_BASE,
        .code_size = CH32V003_FLASH_SIZE,
        .data_size = CH32V003_SRAM_SIZE,
    };
    uint32_t core_id = 0u;
    if (emu_machine_add_cpu(m, emu_riscv_backend(), &cfg, 0x00000000u, &core_id) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    hw->cpu = (emu_riscv_cpu_t *)emu_machine_cpu_state(m, 0u);
    return m;
}

emu_result_t emu_ch32v003_load_flash(emu_machine_t *m, uint32_t offset, const void *data, size_t size) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw || !data || !size || offset >= CH32V003_FLASH_SIZE || size > CH32V003_FLASH_SIZE - offset) return EMU_INVALID;
    memcpy(hw->flash + offset, data, size);
    return EMU_OK;
}

emu_result_t emu_ch32v003_load_boot_rom(emu_machine_t *m, const void *data, size_t size) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw || !data || !size || size > CH32V003_BOOT_ROM_SIZE) return EMU_INVALID;
    memset(hw->boot_rom, 0xFF, sizeof(hw->boot_rom));
    memcpy(hw->boot_rom, data, size);
    hw->boot_rom_loaded = 1u;
    hw->boot_rom_missing = 0u;
    return EMU_OK;
}

emu_result_t emu_ch32v003_set_boot_mode(emu_machine_t *m, uint32_t boot_mode) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw || boot_mode > EMU_CH32V003_BOOT_SYSTEM) return EMU_INVALID;
    hw->boot_mode = boot_mode;
    if (boot_mode == EMU_CH32V003_BOOT_SYSTEM)
        hw->flash_statr |= (1u << 14);
    else
        hw->flash_statr &= ~(1u << 14);
    return EMU_OK;
}

emu_result_t emu_ch32v003_set_gpio_input(emu_machine_t *m, uint32_t port, uint32_t mask, uint32_t levels) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    /* Port mapping: 0=PA, 1=PC (or 2=PC), 2=PD (or 3=PD) — support both 0/1/2 and STM32/WCH A=0/C=2/D=3 */
    unsigned idx = 0u;
    if (port == 0u)
        idx = 0u;
    else if (port == 1u || port == 2u)
        idx = (port == 1u) ? 1u : 1u;
    else if (port == 3u)
        idx = 2u;
    else
        return EMU_INVALID;
    if (!hw) return EMU_INVALID;
    /* Wait: to be unambiguous, port 0=PA, 2=PC, 3=PD (and 1 also maps to PC for 0..2 indexing? Better: 0=PA, 2=PC, 3=PD!) */
    if (port == 1u) idx = 1u; /* Port C when indexed 0,1,2 */
    hw->gpio[idx].ext_mask = mask & 0xFFu;
    hw->gpio[idx].ext_levels = levels & 0xFFu;
    ch32v003_gpio_update_exti(hw, idx);
    return EMU_OK;
}

uint32_t emu_ch32v003_get_gpio_output(const emu_machine_t *m, uint32_t port) {
    const ch32v003_device_t *hw = ch32v003_hw_const(m);
    if (!hw) return 0u;
    unsigned idx = (port == 0u) ? 0u : (port == 1u || port == 2u) ? 1u : (port == 3u) ? 2u : 3u;
    if (idx >= 3u) return 0u;
    return ch32v003_gpio_read_indr(hw, idx);
}

emu_result_t emu_ch32v003_set_adc_channel(emu_machine_t *m, uint32_t channel, uint32_t mv) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw || channel >= 10u) return EMU_INVALID;
    hw->adc_channel_mv[channel] = mv;
    return EMU_OK;
}

emu_result_t emu_ch32v003_uart_push_rx(emu_machine_t *m, uint8_t byte) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw) return EMU_INVALID;
    if (hw->usart_rx_count >= CH32V003_FIFO_SIZE) return EMU_BUSY;
    hw->usart_rx_fifo[hw->usart_rx_head] = byte;
    hw->usart_rx_head = (hw->usart_rx_head + 1u) % CH32V003_FIFO_SIZE;
    hw->usart_rx_count++;
    if (!(hw->usart_statr & (1u << 5))) {
        hw->usart_rx_dr = hw->usart_rx_fifo[hw->usart_rx_tail];
        hw->usart_rx_tail = (hw->usart_rx_tail + 1u) % CH32V003_FIFO_SIZE;
        hw->usart_rx_count--;
        hw->usart_statr |= (1u << 5);
        if ((hw->usart_ctlr1 & (1u << 5)) && hw->cpu) riscv_cpu_interrupt(hw->cpu, CH32V003_IRQ_USART1, 1);
    }
    return EMU_OK;
}

int32_t emu_ch32v003_uart_pop_tx(emu_machine_t *m) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw || hw->usart_tx_count == 0u) return -1;
    uint8_t b = hw->usart_tx_fifo[hw->usart_tx_tail];
    hw->usart_tx_tail = (hw->usart_tx_tail + 1u) % CH32V003_FIFO_SIZE;
    hw->usart_tx_count--;
    return (int32_t)b;
}

emu_result_t emu_ch32v003_spi_push_rx(emu_machine_t *m, uint8_t byte) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw) return EMU_INVALID;
    if (hw->spi_rx_count >= CH32V003_FIFO_SIZE) return EMU_BUSY;
    hw->spi_rx_fifo[hw->spi_rx_head] = byte;
    hw->spi_rx_head = (hw->spi_rx_head + 1u) % CH32V003_FIFO_SIZE;
    hw->spi_rx_count++;
    return EMU_OK;
}

int32_t emu_ch32v003_spi_pop_tx(emu_machine_t *m) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw || hw->spi_tx_count == 0u) return -1;
    uint8_t b = hw->spi_tx_fifo[hw->spi_tx_tail];
    hw->spi_tx_tail = (hw->spi_tx_tail + 1u) % CH32V003_FIFO_SIZE;
    hw->spi_tx_count--;
    return (int32_t)b;
}

emu_result_t emu_ch32v003_i2c_set_slave_response(emu_machine_t *m, uint8_t addr7, const uint8_t *data, size_t len) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw || (!data && len > 0u) || len > CH32V003_FIFO_SIZE) return EMU_INVALID;
    hw->i2c_slave_addr = addr7 & 0x7Fu;
    if (len > 0u) memcpy(hw->i2c_slave_resp, data, len);
    hw->i2c_slave_resp_len = (uint32_t)len;
    hw->i2c_slave_resp_idx = 0u;
    return EMU_OK;
}

int32_t emu_ch32v003_i2c_pop_tx(emu_machine_t *m) {
    ch32v003_device_t *hw = ch32v003_hw(m);
    if (!hw || hw->i2c_tx_count == 0u) return -1;
    uint8_t b = hw->i2c_tx_fifo[hw->i2c_tx_tail];
    hw->i2c_tx_tail = (hw->i2c_tx_tail + 1u) % CH32V003_FIFO_SIZE;
    hw->i2c_tx_count--;
    return (int32_t)b;
}

uint32_t emu_ch32v003_get_reset_count(const emu_machine_t *m) {
    const ch32v003_device_t *hw = ch32v003_hw_const(m);
    return hw ? hw->reset_count : 0u;
}

uint32_t emu_ch32v003_get_boot_rom_missing(const emu_machine_t *m) {
    const ch32v003_device_t *hw = ch32v003_hw_const(m);
    return hw ? hw->boot_rom_missing : 0u;
}

uint32_t emu_ch32v003_get_tim1_outputs(const emu_machine_t *m) {
    const ch32v003_device_t *hw = ch32v003_hw_const(m);
    return hw ? hw->tim[0].out_levels : 0u;
}
