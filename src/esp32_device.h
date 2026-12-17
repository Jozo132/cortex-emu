/* SPDX-License-Identifier: MIT */
#ifndef ESP32_DEVICE_H
#define ESP32_DEVICE_H
#include "emu_machine.h"
#include "esp_common.h"
#include "xtensa_internal.h"
#include <stddef.h>
#include <stdint.h>

#define ESP32_DEFAULT_HZ 240000000u
#define ESP32_DCACHE_XIP_BASE 0x3F400000u
#define ESP32_DCACHE_XIP_SIZE (4u * 1024u * 1024u)
#define ESP32_PSRAM_BASE 0x3F800000u
#define ESP32_PSRAM_SIZE (4u * 1024u * 1024u)
#define ESP32_PERIPH_BASE 0x3FF00000u
#define ESP32_PERIPH_SIZE 0x00080000u
#define ESP32_RTC_FAST_D_BASE 0x3FF80000u
#define ESP32_RTC_FAST_I_BASE 0x400C0000u
#define ESP32_RTC_FAST_SIZE (8u * 1024u)
#define ESP32_DRAM_BASE 0x3FFAE000u
#define ESP32_DRAM_SIZE (328u * 1024u)
#define ESP32_ROM_BASE 0x40000000u
#define ESP32_ROM_SIZE (448u * 1024u)
#define ESP32_IRAM_BASE 0x40070000u
#define ESP32_IRAM_SIZE (192u * 1024u)
#define ESP32_ICACHE_XIP_BASE 0x400D0000u
#define ESP32_ICACHE_XIP_SIZE (4u * 1024u * 1024u)
#define ESP32_RTC_SLOW_BASE 0x50000000u
#define ESP32_RTC_SLOW_SIZE (8u * 1024u)
#define ESP32_DEFAULT_FLASH (4u * 1024u * 1024u)
#define ESP32_MAX_FLASH (16u * 1024u * 1024u)
#define ESP32_MMU_ENTRIES 256u
#define ESP32_NUM_INTR_SRC 72u

/* Selected ESP32 interrupt source numbers (TRM Table 7) */
#define ESP32_SRC_TIMG0_T0 14u
#define ESP32_SRC_TIMG1_T0 18u
#define ESP32_SRC_GPIO 22u
#define ESP32_SRC_CPU_FROM_CPU0 24u
#define ESP32_SRC_CPU_FROM_CPU1 25u
#define ESP32_SRC_CPU_FROM_CPU2 26u
#define ESP32_SRC_CPU_FROM_CPU3 27u
#define ESP32_SRC_UART0 34u
#define ESP32_SRC_UART1 35u
#define ESP32_SRC_UART2 36u

typedef struct {
    emu_machine_t *machine;
    emu_xtensa_cpu_t *cpu[2];
    uint32_t core_count;
    uint32_t cpu_hz;

    uint8_t *flash;
    uint32_t flash_size;
    uint8_t *psram;
    uint32_t psram_size;
    uint8_t *rom;
    uint8_t *dram;
    uint8_t *iram;
    uint8_t *rtc_fast;
    uint8_t *rtc_slow;
    uint32_t rom_loaded;
    uint32_t rom_missing;

    /* DPORT: APP_CPU control, clocks, IPIs, per-core interrupt matrix */
    uint32_t appcpu_ctrl_a, appcpu_ctrl_b, appcpu_ctrl_c, appcpu_ctrl_d;
    uint32_t perip_clk_en, perip_rst_en;
    uint32_t cpu_intr_from_cpu[4];
    uint8_t intr_map[2][ESP32_NUM_INTR_SRC];
    uint32_t mmu_pro[ESP32_MMU_ENTRIES];
    uint32_t mmu_app[ESP32_MMU_ENTRIES];

    /* Crypto (AES, SHA, RSA up to 4096-bit / 128 words via esp_common) */
    uint32_t aes_mode, aes_key[8], aes_text[4];
    uint32_t sha_text[32], sha_hash[16], sha_busy;
    uint32_t rsa_m[128], rsa_z[128], rsa_y[128], rsa_x[128];
    uint32_t rsa_m_prime, rsa_modexp_mode, rsa_mult_mode, rsa_int_raw;

    /* UART0..2 */
    esp_fifo_t uart_tx[3], uart_rx[3];
    uint32_t uart_int_raw[3], uart_int_ena[3], uart_clkdiv[3], uart_conf0[3];

    /* SPI0..3 */
    uint32_t spi_cmd[4], spi_ctrl[4], spi_user[4], spi_w[4][16];

    /* GPIO (40 pins: 0..31 in lo, 32..39 in hi) & IO_MUX */
    uint32_t gpio_out, gpio_out1, gpio_enable, gpio_enable1;
    uint32_t gpio_ext_mask, gpio_ext_levels, gpio_ext_mask1, gpio_ext_levels1;
    uint32_t gpio_prev_in, gpio_prev_in1, gpio_status, gpio_status1;
    uint32_t gpio_pin[40], iomux[40];

    /* TIMG0/1 (timer0 + MWDT each) */
    struct {
        uint32_t t0_config, t0_loadlo, t0_loadhi, t0_alarmlo, t0_alarmhi;
        uint64_t t0_cnt;
        uint32_t t0_div_acc, int_raw, int_ena;
        uint32_t wdt_config0, wdt_wprotect;
    } timg[2];

    /* LEDC, MCPWM0/1, RMT, PCNT, I2C0/1, I2S0/1, TWAI, SDMMC, EMAC, SENS(ADC/DAC), RTC_CNTL, EFUSE, RNG, Wi-Fi/BT */
    uint32_t ledc_ch_conf[16], ledc_ch_duty[16], ledc_timer_conf[4], ledc_timer_cnt[4], ledc_out_mask;
    uint32_t mcpwm_cfg[2][8], mcpwm_cnt[2], mcpwm_out_mask[2], mcpwm_fault[2];
    uint32_t rmt_ch_conf[8], rmt_int_raw, rmt_int_ena;
    uint32_t rmt_mem[8][64];
    uint32_t pcnt_conf[8], pcnt_limit[8], pcnt_status[8];
    int16_t pcnt_cnt[8];
    uint32_t i2c_ctr[2], i2c_sr[2], i2c_int_raw[2], i2c_int_ena[2];
    esp_fifo_t i2c_tx[2], i2c_rx[2];
    uint32_t i2s_conf[2];
    uint32_t twai_mode, twai_status;
    uint32_t sdmmc_ctrl, emac_ctrl;
    uint32_t adc_mv[18], dac_val[2], sens_ctrl;
    uint32_t rtc_cntl_state, rtc_cntl_options;
    uint32_t efuse_blk0[8];
    uint32_t rng_state;
    esp_wifi_bt_t wifi, bt;
    uint8_t wifi_buf[ESP_WIFI_MAX_PKT];
} esp32_device_t;

extern const emu_device_ops_t esp32_device_ops;
extern const emu_device_ops_t esp32_flash_ops;
void esp32_device_init(esp32_device_t *hw, uint32_t cores, uint8_t *flash, uint32_t flash_size, uint8_t *psram, uint32_t psram_size,
                       uint8_t *rom, uint8_t *dram, uint8_t *iram, uint8_t *rtc_fast, uint8_t *rtc_slow, uint32_t hz);
void esp32_device_reset(esp32_device_t *hw);
void esp32_gpio_update(esp32_device_t *hw);
void esp32_route_irq(esp32_device_t *hw, uint32_t src, int asserted);

#endif
