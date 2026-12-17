/* SPDX-License-Identifier: MIT */
#ifndef CH32V003_DEVICE_H
#define CH32V003_DEVICE_H
#include "emu_machine.h"
#include "riscv_internal.h"
#include <stddef.h>
#include <stdint.h>

#define CH32V003_FLASH_BASE 0x08000000u
#define CH32V003_FLASH_SIZE 16384u
#define CH32V003_BOOT_ROM_BASE 0x1FFFF000u
#define CH32V003_BOOT_ROM_SIZE 1920u
#define CH32V003_OPT_BASE 0x1FFFF800u
#define CH32V003_OPT_SIZE 64u
#define CH32V003_SRAM_BASE 0x20000000u
#define CH32V003_SRAM_SIZE 2048u
#define CH32V003_HSI_HZ 24000000u
#define CH32V003_LSI_HZ 128000u
#define CH32V003_MAX_HZ 48000000u

/* CH32V003 PFIC IRQ numbers */
#define CH32V003_IRQ_NMI 2u
#define CH32V003_IRQ_HARDFAULT 3u
#define CH32V003_IRQ_SYSTICK 12u
#define CH32V003_IRQ_SW 14u
#define CH32V003_IRQ_WWDG 16u
#define CH32V003_IRQ_PVD 17u
#define CH32V003_IRQ_FLASH 18u
#define CH32V003_IRQ_RCC 19u
#define CH32V003_IRQ_EXTI7_0 20u
#define CH32V003_IRQ_AWU 21u
#define CH32V003_IRQ_DMA1_CH1 22u
#define CH32V003_IRQ_DMA1_CH2 23u
#define CH32V003_IRQ_DMA1_CH3 24u
#define CH32V003_IRQ_DMA1_CH4 25u
#define CH32V003_IRQ_DMA1_CH5 26u
#define CH32V003_IRQ_DMA1_CH6 27u
#define CH32V003_IRQ_DMA1_CH7 28u
#define CH32V003_IRQ_ADC 29u
#define CH32V003_IRQ_TIM1_BRK 30u
#define CH32V003_IRQ_TIM1_UP 31u
#define CH32V003_IRQ_TIM1_TRG_COM 32u
#define CH32V003_IRQ_TIM1_CC 33u
#define CH32V003_IRQ_TIM2 34u
#define CH32V003_IRQ_USART1 35u
#define CH32V003_IRQ_I2C1_EV 36u
#define CH32V003_IRQ_I2C1_ER 37u
#define CH32V003_IRQ_SPI1 38u

/* DMA1 peripheral request channels (0-based channel index 0..6) */
#define CH32V003_DMA_REQ_ADC1 0u
#define CH32V003_DMA_REQ_TIM1_CH1 1u
#define CH32V003_DMA_REQ_TIM2_UP 1u
#define CH32V003_DMA_REQ_SPI1_RX 1u
#define CH32V003_DMA_REQ_TIM1_CH2 2u
#define CH32V003_DMA_REQ_SPI1_TX 2u
#define CH32V003_DMA_REQ_USART1_TX 3u
#define CH32V003_DMA_REQ_TIM1_CH4 3u
#define CH32V003_DMA_REQ_USART1_RX 4u
#define CH32V003_DMA_REQ_TIM1_UP 4u
#define CH32V003_DMA_REQ_TIM2_CH1 4u
#define CH32V003_DMA_REQ_I2C1_TX 5u
#define CH32V003_DMA_REQ_TIM1_CH3 5u
#define CH32V003_DMA_REQ_I2C1_RX 6u
#define CH32V003_DMA_REQ_TIM2_CH2 6u

#define CH32V003_FIFO_SIZE 64u

typedef struct {
    uint32_t cfglr;
    uint32_t outdr;
    uint32_t lckr;
    uint32_t ext_mask;
    uint32_t ext_levels;
    uint32_t prev_indr;
    uint32_t pin_mask; /* package-specific bonded pins */
} ch32v003_gpio_t;

typedef struct {
    uint32_t ctlr1, ctlr2, smcfgr, dmaintenr, intfr, swevgr;
    uint32_t chctlr1, chctlr2, ccer;
    uint32_t cnt, psc, atrlr, rptcr;
    uint32_t ccr[4];
    uint32_t bdtr, dmacfgr, dmaadr;
    uint32_t psc_acc;
    uint32_t rpt_acc;
    uint32_t dir_down;
    uint32_t out_levels;  /* bit 0..3 = CH1..4, bit 4..6 = CH1N..3N */
    uint32_t prev_enc_ab; /* previous quadrature encoder A/B state */
    uint8_t prev_ocref[4];
    uint8_t ocref_init[4];
    uint32_t dt_rem[3]; /* remaining TIM1 complementary dead-time ticks per channel */
} ch32v003_tim_t;

typedef struct {
    uint32_t cfgr;
    uint32_t cntr;
    uint32_t paddr;
    uint32_t maddr;
    uint32_t reload_cntr;
} ch32v003_dma_ch_t;

typedef struct {
    /* Non-owning pointers restored on attach (not serialized) */
    emu_machine_t *machine;
    emu_riscv_cpu_t *cpu;

    /* Package & boot configuration */
    uint32_t package_variant;
    uint32_t chip_id;
    uint32_t uid[3];
    uint32_t boot_mode; /* 0 = Flash, 1 = System Bootloader */
    uint32_t boot_rom_loaded;
    uint32_t boot_rom_missing;
    uint32_t reset_count;

    /* Backing memory storage (aliases share these exact arrays) */
    uint8_t flash[CH32V003_FLASH_SIZE];
    uint8_t boot_rom[CH32V003_BOOT_ROM_SIZE];
    uint8_t opt_bytes[CH32V003_OPT_SIZE];
    uint8_t sram[CH32V003_SRAM_SIZE];

    /* RCC */
    uint32_t rcc_ctlr;
    uint32_t rcc_cfgr0;
    uint32_t rcc_intr;
    uint32_t rcc_apb2prstr;
    uint32_t rcc_apb1prstr;
    uint32_t rcc_ahbpcenr;
    uint32_t rcc_apb2pcenr;
    uint32_t rcc_apb1pcenr;
    uint32_t rcc_rstsckr;
    uint32_t sysclk_hz;
    uint32_t hclk_hz;

    /* FLASH controller */
    uint32_t flash_actlr;
    uint32_t flash_statr;
    uint32_t flash_ctlr;
    uint32_t flash_addr;
    uint32_t flash_key_state;
    uint32_t flash_obkey_state;
    uint32_t flash_modekey_state;
    uint32_t flash_bootkey_state;
    uint8_t flash_fast_buf[64];
    uint32_t flash_fast_idx;

    /* GPIO (0=A, 1=C, 2=D) + AFIO + EXTI */
    ch32v003_gpio_t gpio[3];
    uint32_t afio_pcfr1;
    uint32_t afio_exticr;
    uint32_t exti_intenr;
    uint32_t exti_evenr;
    uint32_t exti_rtenr;
    uint32_t exti_ftenr;
    uint32_t exti_intfr;

    /* SysTick (QingKe 32-bit) */
    uint32_t stk_ctlr;
    uint32_t stk_sr;
    uint32_t stk_cnt;
    uint32_t stk_cmp;
    uint32_t stk_div_acc;

    /* Timers: 0 = TIM1 (advanced), 1 = TIM2 (general) */
    ch32v003_tim_t tim[2];

    /* DMA1 (7 channels) */
    uint32_t dma_intfr;
    ch32v003_dma_ch_t dma_ch[7];

    /* USART1 */
    uint32_t usart_statr;
    uint32_t usart_brr;
    uint32_t usart_ctlr1;
    uint32_t usart_ctlr2;
    uint32_t usart_ctlr3;
    uint32_t usart_gpr;
    uint8_t usart_tx_fifo[CH32V003_FIFO_SIZE];
    uint32_t usart_tx_head, usart_tx_tail, usart_tx_count;
    uint8_t usart_rx_fifo[CH32V003_FIFO_SIZE];
    uint32_t usart_rx_head, usart_rx_tail, usart_rx_count;
    uint8_t usart_rx_dr;

    /* SPI1 */
    uint32_t spi_ctlr1;
    uint32_t spi_ctlr2;
    uint32_t spi_statr;
    uint32_t spi_crcr;
    uint32_t spi_rcrcr;
    uint32_t spi_tcrcr;
    uint32_t spi_hscr;
    uint16_t spi_rx_dr;
    uint8_t spi_tx_fifo[CH32V003_FIFO_SIZE];
    uint32_t spi_tx_head, spi_tx_tail, spi_tx_count;
    uint8_t spi_rx_fifo[CH32V003_FIFO_SIZE];
    uint32_t spi_rx_head, spi_rx_tail, spi_rx_count;

    /* I2C1 */
    uint32_t i2c_ctlr1;
    uint32_t i2c_ctlr2;
    uint32_t i2c_oaddr1;
    uint32_t i2c_oaddr2;
    uint32_t i2c_star1;
    uint32_t i2c_star2;
    uint32_t i2c_ckcfgr;
    uint8_t i2c_rx_dr;
    uint32_t i2c_state; /* 0=idle, 1=sb, 2=addr_tx, 3=addr_rx */
    uint8_t i2c_slave_addr;
    uint8_t i2c_slave_resp[CH32V003_FIFO_SIZE];
    uint32_t i2c_slave_resp_len;
    uint32_t i2c_slave_resp_idx;
    uint8_t i2c_tx_fifo[CH32V003_FIFO_SIZE];
    uint32_t i2c_tx_head, i2c_tx_tail, i2c_tx_count;

    /* ADC1 (10-bit SAR) */
    uint32_t adc_statr;
    uint32_t adc_ctlr1;
    uint32_t adc_ctlr2;
    uint32_t adc_samptr1;
    uint32_t adc_samptr2;
    uint32_t adc_iofr[4];
    uint32_t adc_wdhtr;
    uint32_t adc_wdltr;
    uint32_t adc_rsqr[3];
    uint32_t adc_isqr;
    uint32_t adc_idatar[4];
    uint32_t adc_rdatar;
    uint32_t adc_dlyr;
    uint32_t adc_channel_mv[10]; /* ch0..7 external, ch8=Vref(1200mV), ch9=Vcal */
    uint32_t adc_seq_idx;
    uint32_t adc_conv_ticks;

    /* EXTEN / OPA */
    uint32_t exten_ctr;

    /* PWR / AWU */
    uint32_t pwr_ctlr;
    uint32_t pwr_csr;
    uint32_t awu_csr;
    uint32_t awu_wr;
    uint32_t awu_psc;
    uint32_t awu_acc;
    uint32_t awu_cnt;

    /* IWDG */
    uint32_t iwdg_pscr;
    uint32_t iwdg_rldr;
    uint32_t iwdg_statr;
    uint32_t iwdg_cnt;
    uint32_t iwdg_acc;
    uint32_t iwdg_unlocked;
    uint32_t iwdg_running;

    /* WWDG */
    uint32_t wwdg_ctlr;
    uint32_t wwdg_cfgr;
    uint32_t wwdg_statr;
    uint32_t wwdg_acc;

    /* LSI tick accumulator */
    uint32_t lsi_acc;

    /* Debug / SDI */
    uint32_t dm_control;
    uint32_t dm_status;
    uint32_t dm_data0;
    uint32_t dm_data1;
} ch32v003_device_t;

extern const emu_device_ops_t ch32v003_device_ops;
extern const emu_device_ops_t ch32v003_flash_ops;
void ch32v003_device_init(ch32v003_device_t *hw, uint32_t package_variant, uint32_t boot_mode);
void ch32v003_device_reset(ch32v003_device_t *hw, uint32_t reset_flags);
uint32_t ch32v003_gpio_read_indr(const ch32v003_device_t *hw, unsigned port_idx);
void ch32v003_gpio_update_exti(ch32v003_device_t *hw, unsigned port_idx);

#endif
