/* SPDX-License-Identifier: MIT */
#ifndef ESP8266_DEVICE_H
#define ESP8266_DEVICE_H
#include "emu_machine.h"
#include "esp_common.h"
#include "xtensa_internal.h"
#include <stddef.h>
#include <stdint.h>

#define ESP8266_DEFAULT_HZ 80000000u
#define ESP8266_MAX_HZ 160000000u
#define ESP8266_DRAM_BASE 0x3FFE8000u
#define ESP8266_DRAM_SIZE (96u * 1024u)
#define ESP8266_ROM_BASE 0x40000000u
#define ESP8266_ROM_SIZE (64u * 1024u)
#define ESP8266_RESET_VECTOR (ESP8266_ROM_BASE + 0x80u)
#define ESP8266_IRAM_BASE 0x40100000u
#define ESP8266_IRAM_SIZE (64u * 1024u)
#define ESP8266_FLASH_XIP_BASE 0x40200000u
#define ESP8266_RADIO_BASE 0x60009800u
#define ESP8266_RADIO_SIZE 0x800u
#define ESP8266_DEFAULT_FLASH (1024u * 1024u)
#define ESP8266_MAX_FLASH (4u * 1024u * 1024u)

/* ESP8266 LX106 IRQ lines */
#define ESP8266_IRQ_SLC 1u
#define ESP8266_IRQ_SPI 2u
#define ESP8266_IRQ_GPIO 4u
#define ESP8266_IRQ_UART 5u
#define ESP8266_IRQ_TIMER 6u
#define ESP8266_IRQ_WDT 8u
#define ESP8266_IRQ_FRC1 9u
#define ESP8266_IRQ_FRC2 10u

typedef struct {
    emu_machine_t *machine;
    emu_xtensa_cpu_t *cpu;

    uint8_t *flash;
    uint32_t flash_size;
    uint8_t *rom;
    uint8_t *iram;
    uint8_t *dram;
    uint8_t rtc_mem[1024];
    uint32_t rom_loaded;
    uint32_t rom_missing;
    uint32_t cpu_hz;

    /* DPORT */
    uint32_t dport_edge_int_en;
    uint32_t dport_cpu_clock;
    uint32_t otp[4], flash_jedec_id;
    uint32_t cache_control, cache_config, radio_clock;

    /* UART0 & UART1 */
    esp_fifo_t uart_tx[2], uart_rx[2];
    uint32_t uart_int_raw[2], uart_int_ena[2], uart_clkdiv[2], uart_conf0[2], uart_conf1[2], uart_rx_ticks[2];

    /* SPI0 & SPI1 (HSPI) */
    uint32_t spi[2][64];
    uint32_t spi0_ticks_left, flash_status;
    uint32_t analog_control[9], analog_command[16];
    uint8_t analog_register[32][256];

    /* GPIO (16 pins) & IOMUX */
    uint32_t gpio_out, gpio_enable, gpio_ext_mask, gpio_ext_levels, gpio_prev_in, gpio_status;
    uint32_t gpio_pin[16], iomux[16];

    /* FRC1 (23-bit down) & FRC2 (32-bit up + alarm) */
    uint32_t frc1_load, frc1_count, frc1_ctrl, frc1_div_acc;
    uint32_t frc2_count, frc2_alarm, frc2_ctrl, frc2_div_acc;

    /* WDT, RTC, ADC, I2S/SLC, Wi-Fi (Wi-Fi only, no BT on ESP8266) */
    uint32_t wdt_ctl, wdt_op, wdt_op_nd, wdt_cnt, wdt_expired;
    uint32_t rtc[64], gpio_boot_state;
    uint32_t adc_mv;
    uint32_t phy_control[64], radio[ESP8266_RADIO_SIZE / 4u], radio_gain_config[16], pll_ticks_left;

    /* Wi-Fi receive DC/IQ estimator. External input survives device reset. */
    int16_t iq_source[EMU_ESP8266_IQ_MAX_SAMPLES][2];
    uint32_t iq_source_count;
    int32_t iq_period_sum[2];
    uint64_t iq_source_epoch;
    uint32_t iq_control, iq_ticks_left;
    int32_t iq_result[2], iq_pending[2];
    int64_t iq_period_products[3];
    int32_t iq_products[3], iq_pending_products[3];
    uint32_t iq_power, iq_pending_power;

    uint32_t slc_conf0, slc_int_raw, slc_int_ena;
    uint32_t i2s_conf;
    uint32_t wifi_register[0x10000u / 4u];
    esp_wifi_bt_t wifi;
    uint8_t wifi_buf[ESP_WIFI_MAX_PKT];
} esp8266_device_t;

extern const emu_device_ops_t esp8266_device_ops;
extern const emu_device_ops_t esp8266_flash_ops;
void esp8266_device_init(esp8266_device_t *hw, uint8_t *flash, uint32_t flash_size, uint8_t *rom, uint8_t *iram, uint8_t *dram,
                         uint32_t hz);
void esp8266_device_reset(esp8266_device_t *hw);
void esp8266_gpio_update(esp8266_device_t *hw);
void esp8266_uart_update(esp8266_device_t *hw, unsigned uart);

#endif
