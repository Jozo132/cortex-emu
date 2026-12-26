/* SPDX-License-Identifier: MIT */
#ifndef CH32V307_DEVICE_H
#define CH32V307_DEVICE_H
#include "emu_machine.h"
#include "riscv_internal.h"
#include <stddef.h>
#include <stdint.h>

#define CH32V307_FLASH_BASE 0x08000000u
#define CH32V307_MAX_FLASH (288u * 1024u)
#define CH32V307_MAX_SRAM (128u * 1024u)
#define CH32V307_BOOT_ROM_BASE 0x1FFF8000u
#define CH32V307_BOOT_ROM_SIZE (28u * 1024u)
#define CH32V307_OPT_BASE 0x1FFFF800u
#define CH32V307_OPT_SIZE 64u
#define CH32V307_SRAM_BASE 0x20000000u
#define CH32V307_MAX_HZ 144000000u
#define CH32V307_FIFO_SIZE 64u

/* Key CH32V307 PFIC IRQ numbers */
#define CH32V307_IRQ_SYSTICK 12u
#define CH32V307_IRQ_SW 14u
#define CH32V307_IRQ_WWDG 16u
#define CH32V307_IRQ_RTC 19u
#define CH32V307_IRQ_FLASH 20u
#define CH32V307_IRQ_RCC 21u
#define CH32V307_IRQ_EXTI0 22u
#define CH32V307_IRQ_DMA1_CH1 27u
#define CH32V307_IRQ_ADC1_2 34u
#define CH32V307_IRQ_TIM1_UP 41u
#define CH32V307_IRQ_TIM2 44u
#define CH32V307_IRQ_USART1 53u
#define CH32V307_IRQ_USART2 54u
#define CH32V307_IRQ_USART3 55u
#define CH32V307_IRQ_TIM6 70u
#define CH32V307_IRQ_TIM7 71u
#define CH32V307_IRQ_DMA2_CH1 72u
#define CH32V307_IRQ_ETH 77u
#define CH32V208_IRQ_BB 63u
#define CH32V208_IRQ_LLE 64u
#define CH32V307_IRQ_OTG_FS 83u
#define CH32V307_IRQ_RNG 92u

typedef struct {
    uint32_t cfglr, cfghr, outdr, lckr;
    uint32_t ext_mask, ext_levels, prev_indr;
} ch32v307_gpio_t;

typedef struct {
    uint32_t ctlr1, ctlr2, smcfgr, dmaintenr, intfr;
    uint32_t chctlr1, chctlr2, ccer;
    uint32_t cnt, psc, atrlr, rptcr, ccr[4], bdtr;
    uint32_t psc_acc, rpt_acc, dir_down, out_levels;
} ch32v307_tim_t;

typedef struct {
    uint32_t cfgr, cntr, paddr, maddr, reload_cntr;
} ch32v307_dma_ch_t;

typedef struct {
    uint32_t statr, brr, ctlr1, ctlr2, ctlr3;
    uint8_t tx_fifo[CH32V307_FIFO_SIZE];
    uint32_t tx_head, tx_tail, tx_count;
    uint8_t rx_fifo[CH32V307_FIFO_SIZE];
    uint32_t rx_head, rx_tail, rx_count;
    uint8_t rx_dr;
} ch32v307_uart_t;

typedef struct {
    uint32_t statr, ctlr1, ctlr2, rsqr[3], rdatar;
    uint32_t ch_mv[18];
    uint32_t conv_ticks;
} ch32v307_adc_t;

typedef struct {
    emu_machine_t *machine;
    emu_riscv_cpu_t *cpu;

    uint32_t variant; /* 0 = CH32V307VCT6 (QingKe V4F), 1 = CH32V208WBU6 (QingKe V4C) */
    uint32_t sram_cfg;
    uint32_t flash_size;
    uint32_t sram_size;
    uint32_t boot_mode;
    uint32_t boot_rom_loaded;
    uint32_t boot_rom_missing;
    uint32_t reset_count;
    uint32_t uid[3];

    /* Heap-allocated backing storage (shared across aliases) */
    uint8_t *flash;
    uint8_t *sram;
    uint8_t *boot_rom;
    uint8_t opt_bytes[CH32V307_OPT_SIZE];

    /* RCC & FLASH */
    uint32_t rcc_ctlr, rcc_cfgr0, rcc_intr, rcc_ahbpcenr, rcc_apb2pcenr, rcc_apb1pcenr, rcc_bdctlr, rcc_rstsckr, rcc_cfgr2;
    uint32_t flash_actlr, flash_statr, flash_ctlr, flash_addr;
    uint32_t flash_key_state, flash_modekey_state;
    uint8_t flash_fast_buf[256];

    /* GPIOA..E (5 ports), AFIO, EXTI */
    ch32v307_gpio_t gpio[5];
    uint32_t afio_pcfr1, afio_exticr[4], afio_pcfr2;
    uint32_t exti_intenr, exti_evenr, exti_rtenr, exti_ftenr, exti_intfr;

    /* 64-bit QingKe V4F SysTick */
    uint32_t stk_ctlr, stk_sr;
    uint64_t stk_cnt, stk_cmp;
    uint32_t stk_div_acc;

    /* Timers TIM1..TIM10 (index 0..9) */
    ch32v307_tim_t tim[10];

    /* DMA1 (7 ch) & DMA2 (11 ch) */
    uint32_t dma1_intfr, dma2_intfr;
    ch32v307_dma_ch_t dma1[7];
    ch32v307_dma_ch_t dma2[11];

    /* USART1..3 + UART4..8 (index 0..7) */
    ch32v307_uart_t uart[8];

    /* SPI1..3 & I2C1..2 */
    uint32_t spi_ctlr1[3], spi_ctlr2[3], spi_statr[3], spi_dr[3], spi_crcpr[3], spi_rcrcr[3], spi_tcrcr[3], spi_i2scfgr[3];
    uint32_t i2c_ctlr1[2], i2c_ctlr2[2], i2c_oaddr1[2], i2c_oaddr2[2], i2c_star1[2], i2c_star2[2], i2c_dr[2], i2c_ckcfgr[2], i2c_rtr[2];
    uint8_t i2c_sr1_read[2];

    /* ADC1/2 (12-bit) & DAC (2x 12-bit) */
    ch32v307_adc_t adc[2];
    uint32_t dac_ctlr, dac_dor[2], dac_dhr[2];

    /* CAN1/2 (bxCAN loopback/mailboxes) */
    uint32_t can_ctlr[2], can_statr[2], can_tstatr[2], can_rfifo0[2], can_intenr[2], can_btimr[2];
    uint32_t can_txmir[2], can_txmdtr[2], can_txmdlr[2], can_txmdhr[2];
    uint32_t can_rxmir[2], can_rxmdtr[2], can_rxmdlr[2], can_rxmdhr[2];

    /* ETH, USBHD/OTG_FS, SDIO, DVP, FSMC */
    uint32_t eth_maccr, eth_macffr, eth_macmiiar, eth_macmiidr, eth_maca0hr, eth_maca0lr;
    uint32_t eth_dmabmr, eth_dmardlar, eth_dmatdlar, eth_dmasr, eth_dmaomr, eth_dmaier;
    uint32_t eth_tx_cur, eth_rx_cur, eth_tx_bar, eth_rx_bar, eth_tx_frames, eth_rx_frames;
    uint16_t eth_phy_regs[32];
    uint32_t usb_ctrl, usb_int_fg, usb_dev_addr;
    uint32_t sdio_power, sdio_clkcr, sdio_arg, sdio_cmd, sdio_sta, sdio_resp0;
    uint32_t dvp_cr0, dvp_cr1, dvp_status;
    uint32_t fsmc_bcr[4], fsmc_btr[4];

    /* RTC, BKP, CRC, RNG, PWR, IWDG, WWDG, SDI */
    uint32_t rtc_ctlrl, rtc_prl, rtc_acc, rtc_cnt, rtc_alrm, bkp_data[42];
    uint32_t crc_dr, crc_idr;
    uint32_t rng_cr, rng_sr, rng_state;
    uint32_t pwr_ctlr, pwr_csr;
    uint32_t iwdg_pscr, iwdg_rldr, iwdg_cnt, iwdg_unlocked, iwdg_running, iwdg_acc;
    uint32_t wwdg_ctlr, wwdg_cfgr, wwdg_statr, wwdg_acc;
    uint32_t exten_ctr;
    uint32_t usbd_ep[8], usbd_cntr, usbd_istr, usbd_fnr, usbd_daddr, usbd_btable;
    uint32_t eth208_eie, eth208_eir, eth208_estat, eth208_econ1, eth208_econ2;
    uint32_t eth208_etxst, eth208_etxln, eth208_erxst, eth208_erxln;
    uint32_t eth208_macon1, eth208_macon2, eth208_mamxfl, eth208_maadr[6];
    /* CH32V208 BLE 5.3 Baseband & RF controller (0x4000C000) */
    uint32_t ble_ctrl, ble_stat, ble_inten, ble_intfr, ble_chan, ble_txpwr;
    uint32_t ble_access_addr, ble_crc_init, ble_tx_addr, ble_tx_len, ble_rx_addr, ble_rx_len;
    int32_t ble_rssi;
    uint32_t ble_tx_count, ble_rx_count, ble_crc24, ble_mac_lo, ble_mac_hi;
    uint8_t ble_tx_pdu[260];
    uint32_t ble_tx_pdu_len, ble_tx_pdu_chan, ble_tx_pdu_crc24, ble_tx_pending;
    uint32_t dm_data0, dm_data1;
} ch32v307_device_t;

extern const emu_device_ops_t ch32v307_device_ops;
extern const emu_device_ops_t ch32v307_flash_ops;
void ch32v307_device_init(ch32v307_device_t *hw, uint8_t *flash, uint32_t flash_size, uint8_t *sram, uint32_t sram_size, uint8_t *boot_rom,
                          uint32_t sram_cfg, uint32_t boot_mode);
void ch32v307_device_reset(ch32v307_device_t *hw, uint32_t reset_flags);
uint32_t ch32v307_gpio_read_indr(const ch32v307_device_t *hw, unsigned p);
void ch32v307_gpio_update_exti(ch32v307_device_t *hw, unsigned p);

#endif
