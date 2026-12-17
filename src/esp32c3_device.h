/* SPDX-License-Identifier: MIT */
#ifndef ESP32C3_DEVICE_H
#define ESP32C3_DEVICE_H
#include "emu_machine.h"
#include "esp_common.h"
#include "riscv_internal.h"
#include <stddef.h>
#include <stdint.h>

#define ESP32C3_CPU_HZ 160000000u
#define ESP32C3_ROM_BASE 0x40000000u
#define ESP32C3_ROM_SIZE (384u * 1024u)
#define ESP32C3_IRAM_BASE 0x4037C000u
#define ESP32C3_SRAM_SIZE (400u * 1024u)
#define ESP32C3_DRAM_BASE 0x3FC80000u
#define ESP32C3_DRAM_SIZE (384u * 1024u) /* Aliases sram + 0x4000 */
#define ESP32C3_RTC_MEM_BASE 0x50000000u
#define ESP32C3_RTC_MEM_SIZE (8u * 1024u)
#define ESP32C3_DCACHE_BASE 0x3C000000u
#define ESP32C3_ICACHE_BASE 0x42000000u
#define ESP32C3_CACHE_WINDOW (8u * 1024u * 1024u)
#define ESP32C3_DEFAULT_FLASH (4u * 1024u * 1024u)
#define ESP32C3_MAX_FLASH (16u * 1024u * 1024u)
#define ESP32C3_MMU_ENTRIES 128u
#define ESP32C3_NUM_PERIPH_IRQS 62u

/* Key ESP32-C3 peripheral interrupt source IDs (ESP32-C3 TRM Table 8-1) */
#define ESP32C3_SRC_WIFI_MAC 0u
#define ESP32C3_SRC_BT_BB 4u
#define ESP32C3_SRC_GPIO 16u
#define ESP32C3_SRC_UART0 21u
#define ESP32C3_SRC_UART1 22u
#define ESP32C3_SRC_I2C0 25u
#define ESP32C3_SRC_USB_JTAG 26u
#define ESP32C3_SRC_LEDC 30u
#define ESP32C3_SRC_TG0_T0 32u
#define ESP32C3_SRC_TG0_WDT 33u
#define ESP32C3_SRC_TG1_T0 34u
#define ESP32C3_SRC_TG1_WDT 35u
#define ESP32C3_SRC_SYSTIMER_T0 37u
#define ESP32C3_SRC_SYSTIMER_T1 38u
#define ESP32C3_SRC_SYSTIMER_T2 39u
#define ESP32C3_SRC_TWAI 43u
#define ESP32C3_SRC_GDMA_CH0 44u
#define ESP32C3_SRC_GDMA_CH1 45u
#define ESP32C3_SRC_GDMA_CH2 46u

typedef struct {
    esp_fifo_t tx, rx;
    uint32_t int_raw, int_ena, clkdiv, conf0, conf1;
} esp32c3_uart_t;

typedef struct {
    uint32_t t0_config;
    uint64_t t0_cnt;
    uint64_t t0_alarm;
    uint64_t t0_load;
    uint32_t t0_div_acc;
    uint32_t wdt_config0, wdt_config1, wdt_config2, wdt_wprotect;
    uint32_t int_raw, int_ena;
} esp32c3_timg_t;

typedef struct {
    uint32_t in_conf0, in_link, out_conf0, out_link;
    uint32_t int_raw, int_ena;
} esp32c3_gdma_ch_t;

typedef struct {
    /* Non-owning pointers (not serialized) */
    emu_machine_t *machine;
    emu_riscv_cpu_t *cpu;

    /* Backing storage (heap-allocated so snapshots stay compact) */
    uint8_t *flash;
    uint32_t flash_size;
    uint8_t *rom;
    uint8_t *sram;
    uint8_t rtc_mem[ESP32C3_RTC_MEM_SIZE];
    uint32_t rom_loaded;
    uint32_t rom_missing;
    uint32_t reset_cause;

    /* Flash MMU & Cache */
    uint32_t icache_ctrl;
    uint32_t mmu_table[ESP32C3_MMU_ENTRIES];

    /* SYSTEM & Clock */
    uint32_t sys_cpu_per_conf;
    uint32_t sys_perip_clk_en0;
    uint32_t sys_perip_rst_en0;

    /* Interrupt Matrix (62 sources -> 31 CPU IRQs) */
    uint8_t irq_map[ESP32C3_NUM_PERIPH_IRQS];
    uint64_t periph_irq_pending;
    uint32_t cpu_irq_enable;
    uint32_t cpu_irq_type;
    uint8_t cpu_irq_prio[32];
    uint32_t cpu_irq_thresh;

    /* GPIO (22 pins) + GPIO Matrix + IO MUX */
    uint32_t gpio_out;
    uint32_t gpio_enable;
    uint32_t gpio_ext_mask;
    uint32_t gpio_ext_levels;
    uint32_t gpio_prev_in;
    uint32_t gpio_status;
    uint32_t gpio_pin[22];
    uint32_t gpio_func_in[128];
    uint32_t gpio_func_out[22];
    uint32_t io_mux[22];

    /* RTC_CNTL & eFuse */
    uint32_t rtc_options0;
    uint32_t rtc_store[8];
    uint32_t rtc_wdt_config0, rtc_wdt_wprotect;
    uint32_t efuse_rd_mac[4];
    uint32_t efuse_rd_sys[8];

    /* UART0 & UART1 */
    esp32c3_uart_t uart[2];

    /* SPI2 (GP-SPI) */
    uint32_t spi2_cmd, spi2_addr, spi2_ctrl, spi2_user, spi2_ms_dlen;
    uint32_t spi2_w[16];

    /* I2C0 */
    uint32_t i2c_ctr, i2c_sr, i2c_int_raw, i2c_int_ena;
    esp_fifo_t i2c_fifo;

    /* SYSTIMER (52-bit @ 16 MHz -> 1 tick per 10 CPU cycles at 160 MHz) */
    uint32_t st_conf;
    uint64_t st_unit_val[2];
    uint64_t st_target[3];
    uint32_t st_target_conf[3];
    uint32_t st_int_raw, st_int_ena;
    uint32_t st_div_acc;

    /* TIMG0 & TIMG1 */
    esp32c3_timg_t timg[2];

    /* LEDC (6 channels, 4 timers) */
    uint32_t ledc_ch_conf0[6], ledc_ch_hpoint[6], ledc_ch_duty[6];
    uint32_t ledc_timer_conf[4];

    /* RMT (4 channels + 192x32 RAM) */
    uint32_t rmt_ch_conf[4];
    uint32_t rmt_ram[192];

    /* TWAI (SJA1000 CAN) */
    uint32_t twai_mode, twai_sr, twai_ir, twai_ier;
    uint8_t twai_tx_buf[13], twai_rx_buf[13];

    /* GDMA (3 channels) */
    esp32c3_gdma_ch_t gdma[3];

    /* APB_SARADC + Temp Sensor */
    uint32_t adc_ctrl, adc_onetime;
    uint32_t adc_ch_mv[6];
    uint32_t adc_data;
    uint32_t temp_raw;

    /* USB Serial/JTAG */
    esp_fifo_t usb_tx, usb_rx;
    uint32_t usb_ep1_conf, usb_int_raw, usb_int_ena;

    /* Crypto: AES-128, SHA-256, HMAC-SHA256, RSA (up to 3072-bit / 96 words), RNG */
    uint32_t aes_key[8], aes_text_in[4], aes_text_out[4], aes_mode, aes_state;
    uint32_t sha_mode, sha_h[8], sha_m[16];
    uint32_t hmac_purpose, hmac_key_id, hmac_inner_h[8], hmac_msg[16], hmac_res[8];
    uint32_t rsa_m[96], rsa_z[96], rsa_y[96], rsa_x[96];
    uint32_t rsa_m_prime, rsa_mode, rsa_int_ena;
    uint32_t rng_state;

    /* Reusable Wi-Fi / BLE virtual interface */
    esp_wifi_bt_t wifi;
    esp_wifi_bt_t bt;
} esp32c3_device_t;

extern const emu_device_ops_t esp32c3_device_ops;
extern const emu_device_ops_t esp32c3_flash_ops;
void esp32c3_device_init(esp32c3_device_t *hw, uint8_t *flash, uint32_t flash_size, uint8_t *rom, uint8_t *sram);
void esp32c3_device_reset(esp32c3_device_t *hw, uint32_t reset_cause);
void esp32c3_update_irqs(esp32c3_device_t *hw);
void esp32c3_gpio_update(esp32c3_device_t *hw);

#endif
