/* SPDX-License-Identifier: MIT */
#include "ch32v003_device.h"
#include "emu_machine_internal.h"
#include <string.h>

#define CH32V003_SNAP_MAGIC 0x43483033u
#define CH32V003_SNAP_VERSION 1u

static inline void ch32_raise_irq(ch32v003_device_t *hw, uint32_t irq, int asserted) {
    if (hw->cpu) riscv_cpu_interrupt(hw->cpu, irq, asserted);
}

static inline uint32_t ch32_pack_read(uint32_t v, uint32_t addr, unsigned width) {
    uint32_t shift = (addr & 3u) * 8u;
    uint32_t mask = (width == 1u) ? 0xFFu : (width == 2u) ? 0xFFFFu : 0xFFFFFFFFu;
    return (v >> shift) & mask;
}

static inline uint32_t ch32_merge_write(uint32_t cur, uint32_t addr, unsigned width, uint64_t val) {
    if (width == 4u) return (uint32_t)val;
    uint32_t shift = (addr & 3u) * 8u;
    uint32_t mask = (width == 1u) ? 0xFFu : 0xFFFFu;
    return (cur & ~(mask << shift)) | (((uint32_t)val & mask) << shift);
}

static void ch32_update_clocks(ch32v003_device_t *hw) {
    uint32_t sw = hw->rcc_cfgr0 & 3u;
    uint32_t src_hz = CH32V003_HSI_HZ;
    if (sw == 1u && (hw->rcc_ctlr & (1u << 17))) {
        src_hz = CH32V003_HSI_HZ; /* HSE nominal 24 MHz */
    } else if (sw == 2u && (hw->rcc_ctlr & (1u << 25))) {
        src_hz = CH32V003_HSI_HZ * 2u; /* PLL = 2x source -> 48 MHz */
    }
    hw->rcc_cfgr0 = (hw->rcc_cfgr0 & ~(3u << 2)) | (sw << 2);
    hw->sysclk_hz = src_hz;

    uint32_t hpre = (hw->rcc_cfgr0 >> 4) & 0xFu;
    uint32_t div = 1u;
    switch (hpre) {
        case 0x0u: div = 1u; break;
        case 0x1u: div = 2u; break;
        case 0x2u: div = 3u; break;
        case 0x3u: div = 4u; break;
        case 0x4u: div = 5u; break;
        case 0x5u: div = 6u; break;
        case 0x6u: div = 7u; break;
        case 0x7u: div = 8u; break;
        case 0x8u: div = 2u; break;
        case 0x9u: div = 4u; break;
        case 0xAu: div = 8u; break;
        case 0xBu: div = 16u; break;
        case 0xCu: div = 32u; break;
        case 0xDu: div = 64u; break;
        case 0xEu: div = 128u; break;
        case 0xFu: div = 256u; break;
    }
    hw->hclk_hz = src_hz / div;
    if (hw->hclk_hz == 0u) hw->hclk_hz = 1u;
}

static void ch32_sync_flash_ws(ch32v003_device_t *hw) {
    if (hw->cpu) hw->cpu->qk_flash_ws = hw->flash_actlr & 3u;
}

static void ch32_init_option_bytes(ch32v003_device_t *hw) {
    memset(hw->opt_bytes, 0xFF, sizeof(hw->opt_bytes));
    /* Default factory option bytes: RDPR=0xA5/0x5A (read protection off), USER=0xFF/0x00, DATA0/1=0xFF/0x00, WRPR0/1=0xFF/0x00 */
    hw->opt_bytes[0] = 0xA5u;
    hw->opt_bytes[1] = 0x5Au;
    hw->opt_bytes[2] = 0xC0u;
    hw->opt_bytes[3] = 0x3Fu;
    hw->opt_bytes[4] = 0xFFu;
    hw->opt_bytes[5] = 0x00u;
    hw->opt_bytes[6] = 0xFFu;
    hw->opt_bytes[7] = 0x00u;
    hw->opt_bytes[8] = 0xFFu;
    hw->opt_bytes[9] = 0x00u;
    hw->opt_bytes[10] = 0xFFu;
    hw->opt_bytes[11] = 0x00u;
}

static void ch32_apply_package_pins(ch32v003_device_t *hw) {
    switch (hw->package_variant) {
        case EMU_CH32V003_PKG_F4U6: /* QFN20 */
            hw->chip_id = 0x00310500u;
            hw->gpio[0].pin_mask = 0x06u; /* PA1, PA2 */
            hw->gpio[1].pin_mask = 0xFFu; /* PC0..PC7 */
            hw->gpio[2].pin_mask = 0xFFu; /* PD0..PD7 */
            break;
        case EMU_CH32V003_PKG_A4M6: /* SOP16 */
            hw->chip_id = 0x00320500u;
            hw->gpio[0].pin_mask = 0x06u; /* PA1, PA2 */
            hw->gpio[1].pin_mask = 0xFFu; /* PC0..PC7 */
            hw->gpio[2].pin_mask = 0x71u; /* PD0, PD4, PD5, PD6 */
            break;
        case EMU_CH32V003_PKG_J4M6: /* SOP8 */
            hw->chip_id = 0x00330500u;
            hw->gpio[0].pin_mask = 0x06u; /* PA1, PA2 */
            hw->gpio[1].pin_mask = 0x16u; /* PC1, PC2, PC4 */
            hw->gpio[2].pin_mask = 0x72u; /* PD1, PD4, PD5, PD6 (shared pins) */
            break;
        case EMU_CH32V003_PKG_F4P6: /* TSSOP20 (default) */
        default:
            hw->chip_id = 0x00300500u;
            hw->gpio[0].pin_mask = 0x06u; /* PA1, PA2 */
            hw->gpio[1].pin_mask = 0xFFu; /* PC0..PC7 */
            hw->gpio[2].pin_mask = 0xFFu; /* PD0..PD7 */
            break;
    }
}

void ch32v003_device_init(ch32v003_device_t *hw, uint32_t package_variant, uint32_t boot_mode) {
    memset(hw, 0, sizeof(*hw));
    hw->package_variant = package_variant;
    hw->boot_mode = (boot_mode == EMU_CH32V003_BOOT_SYSTEM) ? EMU_CH32V003_BOOT_SYSTEM : EMU_CH32V003_BOOT_FLASH;
    hw->uid[0] = 0x57434800u | (package_variant & 0xFFu);
    hw->uid[1] = 0x00300001u;
    hw->uid[2] = 0x20260003u;
    memset(hw->flash, 0xFF, sizeof(hw->flash));
    memset(hw->boot_rom, 0xFF, sizeof(hw->boot_rom));
    ch32_init_option_bytes(hw);
    ch32_apply_package_pins(hw);
    ch32v003_device_reset(hw, (1u << 27) | (1u << 26)); /* PORRSTF | PINRSTF */
}

void ch32v003_device_reset(ch32v003_device_t *hw, uint32_t reset_flags) {
    /* Preserve flash, boot_rom, opt_bytes, package_variant, boot_mode, external pin/ADC stimuli */
    hw->rcc_ctlr = 0x00000083u;  /* HSION=1, HSIRDY=1, HSITRIM=0x10 */
    hw->rcc_cfgr0 = 0x00000020u; /* HPRE=2: 24 MHz HSI divided by 3. */
    hw->rcc_intr = 0u;
    hw->rcc_apb2prstr = 0u;
    hw->rcc_apb1prstr = 0u;
    hw->rcc_ahbpcenr = 0x00000014u; /* SRAMEN | FLITFEN */
    hw->rcc_apb2pcenr = 0u;
    hw->rcc_apb1pcenr = 0u;
    hw->rcc_rstsckr = (hw->rcc_rstsckr & 0x00000003u) | 0x00000003u | (reset_flags & 0xFE000000u);
    ch32_update_clocks(hw);

    hw->flash_actlr = 0u;
    hw->flash_statr = (hw->boot_mode == EMU_CH32V003_BOOT_SYSTEM) ? (1u << 14) : 0u;
    hw->flash_ctlr = (1u << 7) | (1u << 15); /* LOCK | FLOCK */
    hw->flash_addr = 0u;
    hw->flash_key_state = 0u;
    hw->flash_obkey_state = 0u;
    hw->flash_modekey_state = 0u;
    hw->flash_bootkey_state = 0u;
    hw->flash_fast_idx = 0u;
    ch32_sync_flash_ws(hw);

    for (unsigned p = 0u; p < 3u; ++p) {
        hw->gpio[p].cfglr = 0x44444444u; /* Floating input reset state */
        hw->gpio[p].outdr = 0u;
        hw->gpio[p].lckr = 0u;
        hw->gpio[p].prev_indr = ch32v003_gpio_read_indr(hw, p);
    }
    hw->afio_pcfr1 = 0u;
    hw->afio_exticr = 0u;
    hw->exti_intenr = 0u;
    hw->exti_evenr = 0u;
    hw->exti_rtenr = 0u;
    hw->exti_ftenr = 0u;
    hw->exti_intfr = 0u;

    hw->stk_ctlr = 0u;
    hw->stk_sr = 0u;
    hw->stk_cnt = 0u;
    hw->stk_cmp = 0u;
    hw->stk_div_acc = 0u;

    memset(hw->tim, 0, sizeof(hw->tim));
    hw->tim[0].atrlr = 0xFFFFu;
    hw->tim[1].atrlr = 0xFFFFu;

    hw->dma_intfr = 0u;
    memset(hw->dma_ch, 0, sizeof(hw->dma_ch));

    hw->usart_statr = 0x00C0u; /* TXE | TC */
    hw->usart_brr = 0u;
    hw->usart_ctlr1 = 0u;
    hw->usart_ctlr2 = 0u;
    hw->usart_ctlr3 = 0u;
    hw->usart_gpr = 0u;
    hw->usart_tx_head = hw->usart_tx_tail = hw->usart_tx_count = 0u;
    hw->usart_rx_head = hw->usart_rx_tail = hw->usart_rx_count = 0u;
    hw->usart_rx_dr = 0u;

    hw->spi_ctlr1 = 0u;
    hw->spi_ctlr2 = 0u;
    hw->spi_statr = 0x0002u; /* TXE */
    hw->spi_crcr = 0x0007u;
    hw->spi_rcrcr = 0u;
    hw->spi_tcrcr = 0u;
    hw->spi_hscr = 0u;
    hw->spi_rx_dr = 0u;

    hw->i2c_ctlr1 = 0u;
    hw->i2c_ctlr2 = 0u;
    hw->i2c_oaddr1 = 0u;
    hw->i2c_oaddr2 = 0u;
    hw->i2c_star1 = 0u;
    hw->i2c_star2 = 0u;
    hw->i2c_ckcfgr = 0u;
    hw->i2c_state = 0u;
    hw->i2c_slave_resp_idx = 0u;

    hw->adc_statr = 0u;
    hw->adc_ctlr1 = 0u;
    hw->adc_ctlr2 = 0u;
    hw->adc_samptr1 = 0u;
    hw->adc_samptr2 = 0u;
    memset(hw->adc_iofr, 0, sizeof(hw->adc_iofr));
    hw->adc_wdhtr = 0x03FFu;
    hw->adc_wdltr = 0u;
    memset(hw->adc_rsqr, 0, sizeof(hw->adc_rsqr));
    hw->adc_isqr = 0u;
    memset(hw->adc_idatar, 0, sizeof(hw->adc_idatar));
    hw->adc_rdatar = 0u;
    hw->adc_dlyr = 0u;
    hw->adc_channel_mv[8] = 1200u; /* Internal VREFINT = 1.2 V */
    hw->adc_channel_mv[9] = 1650u; /* VCAL nominal */
    hw->adc_seq_idx = 0u;
    hw->adc_conv_ticks = 0u;

    hw->exten_ctr = 0u;

    hw->pwr_ctlr = 0u;
    hw->pwr_csr = 0u;
    hw->awu_csr = 0u;
    hw->awu_wr = 0x3Fu;
    hw->awu_psc = 0u;
    hw->awu_acc = 0u;
    hw->awu_cnt = 0x3Fu;

    hw->iwdg_pscr = 0u;
    hw->iwdg_rldr = 0x0FFFu;
    hw->iwdg_statr = 0u;
    hw->iwdg_cnt = 0x0FFFu;
    hw->iwdg_acc = 0u;
    hw->iwdg_unlocked = 0u;
    hw->iwdg_running = 0u;

    hw->wwdg_ctlr = 0x7Fu;
    hw->wwdg_cfgr = 0x7Fu;
    hw->wwdg_statr = 0u;
    hw->wwdg_acc = 0u;
    hw->lsi_acc = 0u;
}

static void ch32_trigger_system_reset(ch32v003_device_t *hw, uint32_t reset_flag) {
    hw->reset_count++;
    ch32v003_device_reset(hw, reset_flag);
    if (hw->machine) emu_machine_reset_cpu(hw->machine, 0u, 0x00000000u);
    ch32_sync_flash_ws(hw);
}

/* ── GPIO + EXTI ──────────────────────────────────────────────────────── */

/* Timer output routes, indexed by AFIO remap and output bit. Port order is A, C, D. */
#define PA(n) (n)
#define PC(n) (8u + (n))
#define PD(n) (16u + (n))
static const uint8_t tim1_output_pads[4][7] = {
    {PD(2), PA(1), PC(3), PC(4), PD(0), PA(2), PD(1)},
    {PC(6), PC(7), PC(0), PD(3), PC(3), PC(4), PD(1)},
    {PD(2), PA(1), PC(3), PC(4), PD(0), PA(2), PD(1)},
    {PC(4), PC(7), PC(5), PD(4), PC(3), PD(2), PC(6)},
};
static const uint8_t tim2_output_pads[4][4] = {
    {PD(4), PD(3), PC(0), PD(7)},
    {PC(5), PC(2), PD(2), PC(1)},
    {PC(1), PD(3), PC(0), PD(7)},
    {PC(1), PC(7), PD(6), PD(5)},
};
#undef PA
#undef PC
#undef PD

static int ch32_timer_pad_level(const ch32v003_device_t *hw, unsigned pad) {
    for (unsigned index = 0u; index < 2u; ++index) {
        const ch32v003_tim_t *timer = &hw->tim[index];
        const int advanced = index == 0u;
        const uint32_t clock_enable = advanced ? hw->rcc_apb2pcenr & (1u << 11) : hw->rcc_apb1pcenr & 1u;
        if (!clock_enable || (advanced && !(timer->bdtr & (1u << 15)))) continue;
        const unsigned remap = (hw->afio_pcfr1 >> (advanced ? 6u : 8u)) & 3u;
        const uint8_t *pads = advanced ? tim1_output_pads[remap] : tim2_output_pads[remap];
        for (unsigned output = 0u; output < (advanced ? 7u : 4u); ++output) {
            if (pads[output] != pad) continue;
            const unsigned channel = output & 3u;
            if (advanced && output == 0u && (hw->afio_pcfr1 & (1u << 23))) continue; /* CH1 mapped to LSI */
            const unsigned enable_bit = channel * 4u + (output < 4u ? 0u : 2u);
            const uint32_t control = channel < 2u ? timer->chctlr1 : timer->chctlr2;
            if ((control >> ((channel & 1u) * 8u)) & 3u) continue; /* input capture */
            if (timer->ccer & (1u << enable_bit)) return (timer->out_levels >> output) & 1u;
        }
    }
    return -1;
}

uint32_t ch32v003_gpio_read_indr(const ch32v003_device_t *hw, unsigned port_idx) {
    const ch32v003_gpio_t *g = &hw->gpio[port_idx];
    uint32_t indr = 0u;
    for (unsigned pin = 0u; pin < 8u; ++pin) {
        uint32_t bit = 1u << pin;
        if (!(g->pin_mask & bit)) continue;
        uint32_t cfg = (g->cfglr >> (pin * 4u)) & 0xFu;
        uint32_t mode = cfg & 3u;
        uint32_t cnf = (cfg >> 2) & 3u;
        int lvl = 0;
        if (mode != 0u) {
            lvl = (cnf & 2u) ? ch32_timer_pad_level(hw, port_idx * 8u + pin) : -1;
            if (lvl < 0) lvl = (g->outdr & bit) != 0u;
            if ((cnf & 1u) && lvl && (g->ext_mask & bit)) lvl = (g->ext_levels & bit) != 0u;
        } else if (g->ext_mask & bit) {
            lvl = (g->ext_levels & bit) != 0u;
        } else if (cnf == 2u) {
            /* Input pull-up / pull-down selected by OUTDR */
            lvl = (g->outdr & bit) != 0u;
        }
        if (lvl) indr |= bit;
    }
    return indr;
}

static unsigned ch32_exti_port_for_line(const ch32v003_device_t *hw, unsigned line) {
    uint32_t sel = (hw->afio_exticr >> (line * 2u)) & 3u;
    if (sel == 0u) return 0u; /* PA */
    if (sel == 2u) return 1u; /* PC */
    if (sel == 3u) return 2u; /* PD */
    return 0u;
}

static void ch32_exti_fire_line(ch32v003_device_t *hw, unsigned line) {
    uint32_t bit = 1u << line;
    if (hw->exti_evenr & bit) riscv_qingke_signal_event(hw->cpu);
    if (hw->exti_intenr & bit) {
        hw->exti_intfr |= bit;
        if (line < 8u)
            ch32_raise_irq(hw, CH32V003_IRQ_EXTI7_0, 1);
        else if (line == 8u)
            ch32_raise_irq(hw, CH32V003_IRQ_PVD, 1);
        else if (line == 9u)
            ch32_raise_irq(hw, CH32V003_IRQ_AWU, 1);
    }
}

void ch32v003_gpio_update_exti(ch32v003_device_t *hw, unsigned port_idx) {
    uint32_t cur = ch32v003_gpio_read_indr(hw, port_idx);
    uint32_t prev = hw->gpio[port_idx].prev_indr;
    uint32_t diff = cur ^ prev;
    hw->gpio[port_idx].prev_indr = cur;
    if (!diff) return;
    for (unsigned line = 0u; line < 8u; ++line) {
        uint32_t bit = 1u << line;
        if (!(diff & bit)) continue;
        if (ch32_exti_port_for_line(hw, line) != port_idx) continue;
        int rising = (cur & bit) != 0u;
        if ((rising && (hw->exti_rtenr & bit)) || (!rising && (hw->exti_ftenr & bit))) ch32_exti_fire_line(hw, line);
    }
}

/* ── DMA1 (7 channels) ────────────────────────────────────────────────── */

static void ch32_dma_update_irqs(ch32v003_device_t *hw) {
    for (unsigned ch = 0u; ch < 7u; ++ch) {
        uint32_t flags = (hw->dma_intfr >> (ch * 4u)) & 0xFu;
        uint32_t cfgr = hw->dma_ch[ch].cfgr;
        int active = ((flags & 2u) && (cfgr & 2u)) || ((flags & 4u) && (cfgr & 4u)) || ((flags & 8u) && (cfgr & 8u));
        ch32_raise_irq(hw, CH32V003_IRQ_DMA1_CH1 + ch, active);
    }
}

static void ch32_dma_step_channel(ch32v003_device_t *hw, const emu_bus_t *bus, unsigned ch, int max_transfers) {
    ch32v003_dma_ch_t *c = &hw->dma_ch[ch];
    if (!(c->cfgr & 1u) || c->cntr == 0u || !bus) return;
    unsigned psize = 1u << ((c->cfgr >> 8) & 3u);
    unsigned msize = 1u << ((c->cfgr >> 10) & 3u);
    if (psize > 4u) psize = 4u;
    if (msize > 4u) msize = 4u;
    int dir_m2p = (c->cfgr & (1u << 4)) != 0u;
    int circ = (c->cfgr & (1u << 5)) != 0u;
    int pinc = (c->cfgr & (1u << 6)) != 0u;
    int minc = (c->cfgr & (1u << 7)) != 0u;

    for (int t = 0; t < max_transfers && c->cntr > 0u; ++t) {
        uint64_t val = 0u;
        emu_result_t r1, r2;
        if (dir_m2p) {
            r1 = bus->access(bus->context, 0u, EMU_READ, c->maddr, msize, &val);
            r2 = (r1 == EMU_OK) ? bus->access(bus->context, 0u, EMU_WRITE, c->paddr, psize, &val) : r1;
        } else {
            r1 = bus->access(bus->context, 0u, EMU_READ, c->paddr, psize, &val);
            r2 = (r1 == EMU_OK) ? bus->access(bus->context, 0u, EMU_WRITE, c->maddr, msize, &val) : r1;
        }
        if (r1 != EMU_OK || r2 != EMU_OK) {
            hw->dma_intfr |= (9u << (ch * 4u)); /* GIF | TEIF */
            c->cfgr &= ~1u;
            break;
        }
        if (pinc) c->paddr += psize;
        if (minc) c->maddr += msize;
        c->cntr--;
        if (c->reload_cntr > 1u && c->cntr == (c->reload_cntr >> 1)) hw->dma_intfr |= (5u << (ch * 4u)); /* GIF | HTIF */
        if (c->cntr == 0u) {
            hw->dma_intfr |= (3u << (ch * 4u)); /* GIF | TCIF */
            if (circ && c->reload_cntr > 0u) {
                c->cntr = c->reload_cntr;
            } else {
                break;
            }
        }
    }
    ch32_dma_update_irqs(hw);
}

static void ch32_dma_trigger_req(ch32v003_device_t *hw, unsigned ch) {
    if (ch >= 7u || !hw->machine) return;
    if (!(hw->dma_ch[ch].cfgr & 1u) || (hw->dma_ch[ch].cfgr & (1u << 14))) return;
    ch32_dma_step_channel(hw, &hw->machine->bus, ch, 1);
}

/* ── USART1 / SPI1 / I2C1 helpers ─────────────────────────────────────── */

static void ch32_usart_update_irq(ch32v003_device_t *hw) {
    int irq = 0;
    if ((hw->usart_ctlr1 & (1u << 7)) && (hw->usart_statr & (1u << 7))) irq = 1; /* TXEIE & TXE */
    if ((hw->usart_ctlr1 & (1u << 6)) && (hw->usart_statr & (1u << 6))) irq = 1; /* TCIE & TC */
    if ((hw->usart_ctlr1 & (1u << 5)) && (hw->usart_statr & (1u << 5))) irq = 1; /* RXNEIE & RXNE */
    ch32_raise_irq(hw, CH32V003_IRQ_USART1, irq);
}

static void ch32_usart_load_next_rx(ch32v003_device_t *hw) {
    if (!(hw->usart_statr & (1u << 5)) && hw->usart_rx_count > 0u) {
        hw->usart_rx_dr = hw->usart_rx_fifo[hw->usart_rx_tail];
        hw->usart_rx_tail = (hw->usart_rx_tail + 1u) % CH32V003_FIFO_SIZE;
        hw->usart_rx_count--;
        hw->usart_statr |= (1u << 5); /* RXNE */
        if (hw->usart_ctlr3 & (1u << 6)) ch32_dma_trigger_req(hw, CH32V003_DMA_REQ_USART1_RX);
    }
    ch32_usart_update_irq(hw);
}

static void ch32_spi_update_irq(ch32v003_device_t *hw) {
    int irq = 0;
    if ((hw->spi_ctlr2 & (1u << 7)) && (hw->spi_statr & 2u)) irq = 1; /* TXEIE & TXE */
    if ((hw->spi_ctlr2 & (1u << 6)) && (hw->spi_statr & 1u)) irq = 1; /* RXNEIE & RXNE */
    ch32_raise_irq(hw, CH32V003_IRQ_SPI1, irq);
}

static void ch32_i2c_update_irqs(ch32v003_device_t *hw) {
    uint32_t ev_flags = hw->i2c_star1 & ((1u << 0) | (1u << 1) | (1u << 2) | (1u << 4));
    uint32_t buf_flags = hw->i2c_star1 & ((1u << 6) | (1u << 7));
    uint32_t err_flags = hw->i2c_star1 & ((1u << 8) | (1u << 9) | (1u << 10) | (1u << 11));
    int ev = ((hw->i2c_ctlr2 & (1u << 9)) && (ev_flags || ((hw->i2c_ctlr2 & (1u << 10)) && buf_flags)));
    int er = ((hw->i2c_ctlr2 & (1u << 8)) && err_flags);
    ch32_raise_irq(hw, CH32V003_IRQ_I2C1_EV, ev);
    ch32_raise_irq(hw, CH32V003_IRQ_I2C1_ER, er);
}

/* ── ADC1 ─────────────────────────────────────────────────────────────── */

static uint32_t ch32_adc_sample_channel(const ch32v003_device_t *hw, unsigned ch) {
    if (ch >= 10u) return 0u;
    uint32_t mv = hw->adc_channel_mv[ch];
    if (mv > 3300u) mv = 3300u;
    uint32_t raw10 = (mv * 1023u + 1650u) / 3300u;
    if (hw->adc_ctlr2 & (1u << 11)) return (raw10 << 6) & 0xFFFFu; /* Left-aligned */
    return raw10 & 0x03FFu;
}

static unsigned ch32_adc_regular_ch(const ch32v003_device_t *hw, unsigned seq_pos) {
    if (seq_pos < 6u) return (hw->adc_rsqr[2] >> (seq_pos * 5u)) & 0x1Fu;
    if (seq_pos < 12u) return (hw->adc_rsqr[1] >> ((seq_pos - 6u) * 5u)) & 0x1Fu;
    return (hw->adc_rsqr[0] >> ((seq_pos - 12u) * 5u)) & 0x1Fu;
}

static uint32_t ch32_adc_regular_ticks(const ch32v003_device_t *hw) {
    static const uint16_t sample_cycles[8] = {3, 9, 15, 30, 43, 57, 73, 241};
    const unsigned prescaler = (hw->rcc_cfgr0 >> 11) & 31u;
    const unsigned base_divisor = 2u * ((prescaler >> 3u) + 1u);
    const unsigned selector = prescaler & 7u;
    const unsigned divisor = selector < 4u ? base_divisor : base_divisor << (selector - 3u);
    const unsigned channel = ch32_adc_regular_ch(hw, hw->adc_seq_idx);
    const unsigned sample = channel < 10u ? (hw->adc_samptr2 >> (3u * channel)) & 7u : 0u;
    return (sample_cycles[sample] + 11u) * divisor;
}

static void ch32_adc_complete_conversion(ch32v003_device_t *hw) {
    unsigned seq_len = ((hw->adc_rsqr[0] >> 20) & 0xFu) + 1u;
    int scan = (hw->adc_ctlr1 & (1u << 8)) != 0u;
    unsigned ch = ch32_adc_regular_ch(hw, scan ? hw->adc_seq_idx : 0u);
    uint32_t val = ch32_adc_sample_channel(hw, ch);
    hw->adc_rdatar = val;
    hw->adc_statr |= (1u << 1); /* EOC */
    /* Analog watchdog check */
    if (hw->adc_ctlr1 & (1u << 23)) {
        uint32_t raw = (hw->adc_ctlr2 & (1u << 11)) ? (val >> 6) : val;
        if (raw > (hw->adc_wdhtr & 0x3FFu) || raw < (hw->adc_wdltr & 0x3FFu)) hw->adc_statr |= (1u << 0); /* AWD */
    }
    if (hw->adc_ctlr2 & (1u << 8)) ch32_dma_trigger_req(hw, CH32V003_DMA_REQ_ADC1);
    if (scan) {
        hw->adc_seq_idx++;
        if (hw->adc_seq_idx >= seq_len) {
            hw->adc_seq_idx = 0u;
            if (hw->adc_ctlr2 & (1u << 1))
                hw->adc_conv_ticks = ch32_adc_regular_ticks(hw);
            else
                hw->adc_statr &= ~(1u << 4); /* STRT */
        } else {
            hw->adc_conv_ticks = ch32_adc_regular_ticks(hw);
        }
    } else if (hw->adc_ctlr2 & (1u << 1)) {
        hw->adc_conv_ticks = ch32_adc_regular_ticks(hw);
    } else {
        hw->adc_statr &= ~(1u << 4);
    }
    int irq = ((hw->adc_ctlr1 & (1u << 5)) && (hw->adc_statr & (1u << 1))) ||
              ((hw->adc_ctlr1 & (1u << 6)) && (hw->adc_statr & (1u << 0))) || ((hw->adc_ctlr1 & (1u << 7)) && (hw->adc_statr & (1u << 2)));
    ch32_raise_irq(hw, CH32V003_IRQ_ADC, irq);
}

/* ── TIM1 / TIM2 ──────────────────────────────────────────────────────── */

/* Exact STM32/CH32V003 TIM1_BDTR.DTG[7:0] dead-time duration in timer input clock ticks:
   T_dts = T_ck_int * {1, 2, 4} from CTLR1.CKD[9:8].
   0xxxxxxx: DTG[6:0] * T_dts                 (0..127)
   10xxxxxx: (64 + DTG[5:0]) * 2 * T_dts      (128..254, step 2)
   110xxxxx: (32 + DTG[4:0]) * 8 * T_dts      (256..504, step 8)
   111xxxxx: (32 + DTG[4:0]) * 16 * T_dts     (512..1008, step 16) */
static uint32_t ch32_tim1_deadtime_ticks(const ch32v003_tim_t *t) {
    uint32_t ckd = (t->ctlr1 >> 8) & 3u;
    uint32_t t_dts = (ckd == 1u) ? 2u : (ckd == 2u) ? 4u : 1u;
    uint32_t dtg = t->bdtr & 0xFFu;
    if ((dtg & 0x80u) == 0u) return dtg * t_dts;
    if ((dtg & 0xC0u) == 0x80u) return (64u + (dtg & 0x3Fu)) * 2u * t_dts;
    if ((dtg & 0xE0u) == 0xC0u) return (32u + (dtg & 0x1Fu)) * 8u * t_dts;
    return (32u + (dtg & 0x1Fu)) * 16u * t_dts;
}

static void ch32_tim_update_outputs(ch32v003_tim_t *t, int is_tim1, uint32_t dt_advance) {
    uint32_t out = 0u;
    int moe = !is_tim1 || ((t->bdtr & (1u << 15)) != 0u);
    uint32_t dt_ticks = is_tim1 ? ch32_tim1_deadtime_ticks(t) : 0u;

    for (unsigned ch = 0u; ch < 4u; ++ch) {
        uint32_t ccmr = (ch < 2u) ? t->chctlr1 : t->chctlr2;
        uint32_t shift = (ch & 1u) * 8u;
        uint32_t ccs = (ccmr >> shift) & 3u;
        if (ccs != 0u) continue; /* Input capture mode */
        uint32_t ocm = (ccmr >> (shift + 4u)) & 7u;
        int ocref = 0;
        if (ocm == 6u) /* PWM1 */
            ocref = (t->cnt < t->ccr[ch]);
        else if (ocm == 7u) /* PWM2 */
            ocref = (t->cnt >= t->ccr[ch]);
        else if (ocm == 5u)
            ocref = 1;

        uint32_t cce = (t->ccer >> (ch * 4u)) & 1u;
        uint32_t ccp = (t->ccer >> (ch * 4u + 1u)) & 1u;
        uint32_t ccne = (is_tim1 && ch < 3u) ? ((t->ccer >> (ch * 4u + 2u)) & 1u) : 0u;
        uint32_t ccnp = (is_tim1 && ch < 3u) ? ((t->ccer >> (ch * 4u + 3u)) & 1u) : 0u;

        int ch_active = ocref;
        int chn_active = !ocref;

        if (is_tim1 && ch < 3u) {
            if (!t->ocref_init[ch]) {
                t->prev_ocref[ch] = (uint8_t)ocref;
                t->ocref_init[ch] = 1u;
                t->dt_rem[ch] = 0u;
            } else if ((uint8_t)ocref != t->prev_ocref[ch]) {
                /* Transition on OCxREF: turn off previous output immediately and hold off turn-on for DT ticks */
                t->prev_ocref[ch] = (uint8_t)ocref;
                t->dt_rem[ch] = (cce && ccne) ? dt_ticks : 0u;
            } else if (t->dt_rem[ch] > 0u && dt_advance > 0u) {
                t->dt_rem[ch] = (dt_advance >= t->dt_rem[ch]) ? 0u : (t->dt_rem[ch] - dt_advance);
            }
            if (t->dt_rem[ch] > 0u) {
                /* Dead-time guard active on BOTH rising (0->1) and falling (1->0) transitions: zero shoot-through */
                ch_active = 0;
                chn_active = 0;
            }
        }

        if (moe && cce && (ch_active ^ (int)ccp)) out |= (1u << ch);
        if (is_tim1 && ch < 3u && moe && ccne && (chn_active ^ (int)ccnp)) out |= (1u << (4u + ch));
    }
    t->out_levels = out;
}

static void ch32_tim_update_irqs(ch32v003_device_t *hw, unsigned idx) {
    ch32v003_tim_t *t = &hw->tim[idx];
    if (idx == 0u) {
        ch32_raise_irq(hw, CH32V003_IRQ_TIM1_BRK, (t->intfr & (1u << 7)) && (t->dmaintenr & (1u << 7)));
        ch32_raise_irq(hw, CH32V003_IRQ_TIM1_UP, (t->intfr & (1u << 0)) && (t->dmaintenr & (1u << 0)));
        ch32_raise_irq(hw, CH32V003_IRQ_TIM1_TRG_COM,
                       ((t->intfr & (1u << 5)) && (t->dmaintenr & (1u << 5))) || ((t->intfr & (1u << 6)) && (t->dmaintenr & (1u << 6))));
        ch32_raise_irq(hw, CH32V003_IRQ_TIM1_CC, (t->intfr & 0x1Eu) && (t->dmaintenr & 0x1Eu));
    } else {
        uint32_t mask = t->dmaintenr & 0x5Fu;
        ch32_raise_irq(hw, CH32V003_IRQ_TIM2, (t->intfr & mask) != 0u);
    }
}

static void ch32_tim_tick(ch32v003_device_t *hw, unsigned idx, uint64_t ticks) {
    ch32v003_tim_t *t = &hw->tim[idx];
    if (!(t->ctlr1 & 1u)) return; /* CEN == 0 */
    uint32_t sms = t->smcfgr & 7u;
    if (sms >= 1u && sms <= 3u) {
        /* Quadrature encoder mode: count transitions on PD4/PD3 (TIM2 CH1/CH2) or PD2/PA1 (TIM1 CH1/CH2) */
        uint32_t indr = ch32v003_gpio_read_indr(hw, 2u); /* Port D */
        uint32_t ab = (idx == 1u) ? (((indr >> 4) & 1u) | (((indr >> 3) & 1u) << 1)) : (((indr >> 2) & 1u) | (((indr >> 1) & 1u) << 1));
        if (ab != t->prev_enc_ab) {
            static const int8_t quad_lut[16] = {0, -1, 1, 0, 1, 0, 0, -1, -1, 0, 0, 1, 0, 1, -1, 0};
            int8_t delta = quad_lut[(t->prev_enc_ab << 2) | ab];
            t->prev_enc_ab = ab;
            if (delta > 0) {
                t->ctlr1 &= ~(1u << 4);
                t->cnt = (t->cnt >= t->atrlr) ? 0u : (t->cnt + 1u);
            } else if (delta < 0) {
                t->ctlr1 |= (1u << 4);
                t->cnt = (t->cnt == 0u) ? t->atrlr : (t->cnt - 1u);
            }
        }
        return;
    }

    uint32_t psc_div = (t->psc & 0xFFFFu) + 1u;
    uint32_t old_psc_acc = t->psc_acc;
    uint64_t total = (uint64_t)old_psc_acc + ticks;
    uint64_t steps = total / psc_div;
    uint32_t rem_ticks = (uint32_t)(total % psc_div);
    t->psc_acc = rem_ticks;
    if (steps == 0u) {
        if (idx == 0u) ch32_tim_update_outputs(t, 1, (uint32_t)ticks);
        return;
    }

    uint32_t arr = t->atrlr & 0xFFFFu;
    uint32_t cms = (t->ctlr1 >> 5) & 3u;
    int down = (cms == 0u) ? ((t->ctlr1 & (1u << 4)) != 0u) : (t->dir_down != 0u);
    /* Bound loop work for very long step intervals while preserving exact update counts */
    if (steps > 65536u && arr > 0u) steps = (steps % ((uint64_t)arr + 1u)) + ((uint64_t)arr + 1u);

    for (uint64_t s = 0u; s < steps; ++s) {
        /* Advance dead-time counter over the exact input ticks elapsed before this counter step */
        if (idx == 0u) {
            uint32_t dt_step = (s == 0u) ? (psc_div - old_psc_acc) : psc_div;
            ch32_tim_update_outputs(t, 1, dt_step);
        }
        int update = 0;
        if (arr == 0u) {
            t->cnt = 0u;
            update = 1;
        } else if (cms != 0u) {
            if (!t->dir_down) {
                if (t->cnt >= arr) {
                    t->dir_down = 1u;
                    t->cnt = arr - 1u;
                    update = 1;
                } else {
                    t->cnt++;
                }
            } else {
                if (t->cnt == 0u) {
                    t->dir_down = 0u;
                    t->cnt = 1u;
                    update = 1;
                } else {
                    t->cnt--;
                }
            }
        } else if (down) {
            if (t->cnt == 0u) {
                t->cnt = arr;
                update = 1;
            } else {
                t->cnt--;
            }
        } else {
            if (t->cnt >= arr) {
                t->cnt = 0u;
                update = 1;
            } else {
                t->cnt++;
            }
        }
        /* Compare match events */
        for (unsigned ch = 0u; ch < 4u; ++ch) {
            uint32_t ccmr = (ch < 2u) ? t->chctlr1 : t->chctlr2;
            uint32_t ccs = (ccmr >> ((ch & 1u) * 8u)) & 3u;
            if (ccs == 0u && t->cnt == (t->ccr[ch] & 0xFFFFu)) {
                t->intfr |= (1u << (1u + ch));
                if (t->dmaintenr & (1u << (9u + ch))) {
                    if (idx == 0u) {
                        static const unsigned t1_dma[4] = {CH32V003_DMA_REQ_TIM1_CH1, CH32V003_DMA_REQ_TIM1_CH2, CH32V003_DMA_REQ_TIM1_CH3,
                                                           CH32V003_DMA_REQ_TIM1_CH4};
                        ch32_dma_trigger_req(hw, t1_dma[ch]);
                    } else if (ch == 0u) {
                        ch32_dma_trigger_req(hw, CH32V003_DMA_REQ_TIM2_CH1);
                    } else if (ch == 1u) {
                        ch32_dma_trigger_req(hw, CH32V003_DMA_REQ_TIM2_CH2);
                    }
                }
            }
        }
        if (update) {
            if (idx == 0u && t->rpt_acc > 0u) {
                t->rpt_acc--;
            } else {
                if (idx == 0u) t->rpt_acc = t->rptcr & 0xFFu;
                if (!(t->ctlr1 & (1u << 1))) { /* UDIS == 0 */
                    t->intfr |= 1u;            /* UIF */
                    if (t->dmaintenr & (1u << 8)) ch32_dma_trigger_req(hw, idx == 0u ? CH32V003_DMA_REQ_TIM1_UP : CH32V003_DMA_REQ_TIM2_UP);
                }
                if (t->ctlr1 & (1u << 3)) { /* OPM */
                    t->ctlr1 &= ~1u;
                    break;
                }
            }
        }
        if (idx == 0u) ch32_tim_update_outputs(t, 1, 0u);
    }
    if (idx == 0u && rem_ticks > 0u)
        ch32_tim_update_outputs(t, 1, rem_ticks);
    else if (idx != 0u)
        ch32_tim_update_outputs(t, 0, 0u);
    ch32_tim_update_irqs(hw, idx);
}

/* ── Flash controller operations ──────────────────────────────────────── */

static int ch32_flash_sector_protected(const ch32v003_device_t *hw, uint32_t offset) {
    unsigned sector = offset >> 10; /* 1 KiB per write-protect bit (16 sectors) */
    uint32_t wrpr = (uint32_t)hw->opt_bytes[8] | ((uint32_t)hw->opt_bytes[10] << 8);
    return ((wrpr >> sector) & 1u) == 0u; /* 0 = write protected */
}

static void ch32_flash_exec_op(ch32v003_device_t *hw) {
    uint32_t ctlr = hw->flash_ctlr;
    if (ctlr & (1u << 7)) return; /* LOCK */

    if (ctlr & (1u << 1)) { /* PER: 1 KiB page erase */
        uint32_t addr = hw->flash_addr;
        uint32_t off = (addr >= CH32V003_FLASH_BASE) ? (addr - CH32V003_FLASH_BASE) : addr;
        off &= ~0x3FFu;
        if (off < CH32V003_FLASH_SIZE) {
            if (ch32_flash_sector_protected(hw, off)) {
                hw->flash_statr |= (1u << 4); /* WRPRTERR */
            } else {
                memset(&hw->flash[off], 0xFF, 1024u);
                hw->flash_statr |= (1u << 5); /* EOP */
            }
        }
    } else if (ctlr & (1u << 2)) { /* MER: Mass erase */
        memset(hw->flash, 0xFF, CH32V003_FLASH_SIZE);
        hw->flash_statr |= (1u << 5);
    } else if (ctlr & (1u << 5)) { /* OBER: Option bytes erase */
        if (ctlr & (1u << 9)) {    /* OBWRE */
            memset(hw->opt_bytes, 0xFF, sizeof(hw->opt_bytes));
            hw->flash_statr |= (1u << 5);
        }
    } else if ((ctlr & (1u << 17)) && !(ctlr & (1u << 15))) { /* FTER: Fast 64-byte page erase */
        uint32_t addr = hw->flash_addr;
        uint32_t off = (addr >= CH32V003_FLASH_BASE) ? (addr - CH32V003_FLASH_BASE) : addr;
        off &= ~63u;
        if (off < CH32V003_FLASH_SIZE) {
            if (ch32_flash_sector_protected(hw, off)) {
                hw->flash_statr |= (1u << 4);
            } else {
                memset(&hw->flash[off], 0xFF, 64u);
                hw->flash_statr |= (1u << 5);
            }
        }
    } else if ((ctlr & (1u << 16)) && !(ctlr & (1u << 15))) { /* FTPG: Fast 64-byte page program */
        uint32_t addr = hw->flash_addr;
        uint32_t off = (addr >= CH32V003_FLASH_BASE) ? (addr - CH32V003_FLASH_BASE) : addr;
        off &= ~63u;
        if (off < CH32V003_FLASH_SIZE) {
            if (ch32_flash_sector_protected(hw, off)) {
                hw->flash_statr |= (1u << 4);
            } else {
                for (unsigned i = 0u; i < 64u; ++i) hw->flash[off + i] &= hw->flash_fast_buf[i];
                hw->flash_statr |= (1u << 5);
            }
        }
    }
    hw->flash_ctlr &= ~(1u << 6); /* Clear STRT */
    if (((hw->flash_ctlr & (1u << 12)) && (hw->flash_statr & (1u << 5))) ||
        ((hw->flash_ctlr & (1u << 10)) && (hw->flash_statr & (1u << 4))))
        ch32_raise_irq(hw, CH32V003_IRQ_FLASH, 1);
}

/* ── Peripheral MMIO Dispatch ─────────────────────────────────────────── */

static emu_result_t ch32_access_flash_mem(ch32v003_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    uint32_t off = (addr >= CH32V003_FLASH_BASE) ? (addr - CH32V003_FLASH_BASE) : addr;
    /* Boot alias at 0x00000000..0x00003FFF routes to boot_rom when BOOT_SYSTEM is active */
    if (addr < CH32V003_FLASH_SIZE && hw->boot_mode == EMU_CH32V003_BOOT_SYSTEM) {
        if (!hw->boot_rom_loaded) {
            hw->boot_rom_missing = 1u;
            return EMU_FAULT;
        }
        if (off + width > CH32V003_BOOT_ROM_SIZE || op == EMU_WRITE) return EMU_FAULT;
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->boot_rom[off + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }

    if (off + width > CH32V003_FLASH_SIZE) return EMU_FAULT;
    if (op != EMU_WRITE) {
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->flash[off + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }
    /* Flash programming write */
    if (hw->flash_ctlr & (1u << 7)) return EMU_FAULT; /* Locked */
    if ((hw->flash_ctlr & (1u << 16)) && !(hw->flash_ctlr & (1u << 15))) {
        /* Fast 64-byte page buffer load */
        uint32_t boff = off & 63u;
        for (unsigned i = 0u; i < width && boff + i < 64u; ++i) hw->flash_fast_buf[boff + i] = (uint8_t)(*value >> (8u * i));
        return EMU_OK;
    }
    if (hw->flash_ctlr & 1u) { /* PG: standard halfword program */
        if (ch32_flash_sector_protected(hw, off)) {
            hw->flash_statr |= (1u << 4);
            return EMU_OK;
        }
        for (unsigned i = 0u; i < width; ++i) hw->flash[off + i] &= (uint8_t)(*value >> (8u * i));
        hw->flash_statr |= (1u << 5); /* EOP */
        if (hw->flash_ctlr & (1u << 12)) ch32_raise_irq(hw, CH32V003_IRQ_FLASH, 1);
        return EMU_OK;
    }
    return EMU_FAULT;
}

static emu_result_t ch32_access_system_info(ch32v003_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    /* 0x1FFFF000..0x1FFFF77F: System Bootloader ROM */
    if (addr < CH32V003_BOOT_ROM_BASE + CH32V003_BOOT_ROM_SIZE) {
        if (!hw->boot_rom_loaded) {
            hw->boot_rom_missing = 1u;
            return EMU_FAULT;
        }
        if (op == EMU_WRITE) return EMU_FAULT;
        uint32_t off = addr - CH32V003_BOOT_ROM_BASE;
        if (off + width > CH32V003_BOOT_ROM_SIZE) return EMU_FAULT;
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->boot_rom[off + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }
    /* 0x1FFFF800..0x1FFFF83F: Option Bytes */
    if (addr >= CH32V003_OPT_BASE && addr < CH32V003_OPT_BASE + CH32V003_OPT_SIZE) {
        uint32_t off = addr - CH32V003_OPT_BASE;
        if (off + width > CH32V003_OPT_SIZE) return EMU_FAULT;
        if (op != EMU_WRITE) {
            uint64_t v = 0u;
            for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->opt_bytes[off + i] << (8u * i);
            *value = v;
            return EMU_OK;
        }
        if ((hw->flash_ctlr & (1u << 4)) && (hw->flash_ctlr & (1u << 9))) { /* OBPG & OBWRE */
            if (width == 2u && (off & 1u) == 0u) {
                uint8_t b = (uint8_t)(*value & 0xFFu);
                hw->opt_bytes[off] = b;
                hw->opt_bytes[off + 1u] = (uint8_t)(~b);
            } else {
                for (unsigned i = 0u; i < width; ++i) hw->opt_bytes[off + i] = (uint8_t)(*value >> (8u * i));
            }
            hw->flash_statr |= (1u << 5);
            return EMU_OK;
        }
        return EMU_FAULT;
    }
    /* Electronic Signature / Vendor ID */
    if (op == EMU_WRITE) return EMU_FAULT;
    uint32_t v = 0u;
    switch (addr & ~3u) {
        case 0x1FFFF7C4u: v = hw->chip_id; break;
        case 0x1FFFF7E0u: v = 16u; break; /* 16 KiB flash size */
        case 0x1FFFF7E8u: v = hw->uid[0]; break;
        case 0x1FFFF7ECu: v = hw->uid[1]; break;
        case 0x1FFFF7F0u: v = hw->uid[2]; break;
        default: return EMU_FAULT;
    }
    *value = ch32_pack_read(v, addr, width);
    return EMU_OK;
}

static emu_result_t ch32_access_tim(ch32v003_device_t *hw, unsigned idx, emu_access_t op, uint32_t off, unsigned width, uint64_t *value) {
    ch32v003_tim_t *t = &hw->tim[idx];
    uint32_t reg = off & ~3u;
    if (op == EMU_READ) {
        uint32_t v = 0u;
        switch (reg) {
            case 0x00u: v = t->ctlr1; break;
            case 0x04u: v = t->ctlr2; break;
            case 0x08u: v = t->smcfgr; break;
            case 0x0Cu: v = t->dmaintenr; break;
            case 0x10u: v = t->intfr; break;
            case 0x14u: v = 0u; break;
            case 0x18u: v = t->chctlr1; break;
            case 0x1Cu: v = t->chctlr2; break;
            case 0x20u: v = t->ccer; break;
            case 0x24u: v = t->cnt & 0xFFFFu; break;
            case 0x28u: v = t->psc & 0xFFFFu; break;
            case 0x2Cu: v = t->atrlr & 0xFFFFu; break;
            case 0x30u: v = idx == 0u ? (t->rptcr & 0xFFu) : 0u; break;
            case 0x34u: v = t->ccr[0] & 0xFFFFu; break;
            case 0x38u: v = t->ccr[1] & 0xFFFFu; break;
            case 0x3Cu: v = t->ccr[2] & 0xFFFFu; break;
            case 0x40u: v = t->ccr[3] & 0xFFFFu; break;
            case 0x44u: v = idx == 0u ? t->bdtr : 0u; break;
            case 0x48u: v = t->dmacfgr; break;
            case 0x4Cu: v = t->dmaadr; break;
            default: v = 0u; break;
        }
        *value = ch32_pack_read(v, off, width);
        return EMU_OK;
    }
    uint32_t wv = (uint32_t)*value;
    switch (reg) {
        case 0x00u: t->ctlr1 = wv & 0x03FFu; break;
        case 0x04u: t->ctlr2 = wv & 0xFFFFu; break;
        case 0x08u: t->smcfgr = wv & 0xFFFFu; break;
        case 0x0Cu: t->dmaintenr = wv & 0x7FFFu; break;
        case 0x10u: t->intfr &= wv; break; /* rc_w0 */
        case 0x14u:                        /* SWEVGR */
            if (wv & 1u) {
                t->cnt = (t->ctlr1 & (1u << 4)) ? t->atrlr : 0u;
                t->psc_acc = 0u;
                t->rpt_acc = t->rptcr & 0xFFu;
                if (!(t->ctlr1 & (1u << 2))) t->intfr |= 1u;
            }
            for (unsigned ch = 0u; ch < 4u; ++ch) {
                if (wv & (1u << (1u + ch))) {
                    uint32_t ccmr = (ch < 2u) ? t->chctlr1 : t->chctlr2;
                    uint32_t ccs = (ccmr >> ((ch & 1u) * 8u)) & 3u;
                    if (ccs != 0u) t->ccr[ch] = t->cnt & 0xFFFFu; /* Capture current CNT */
                    t->intfr |= (1u << (1u + ch));
                }
            }
            if (idx == 0u && (wv & (1u << 7))) { /* BG: Break generation */
                t->bdtr &= ~(1u << 15);          /* Clear MOE */
                t->intfr |= (1u << 7);
            }
            break;
        case 0x18u: t->chctlr1 = wv & 0xFFFFu; break;
        case 0x1Cu: t->chctlr2 = wv & 0xFFFFu; break;
        case 0x20u: t->ccer = wv & 0xFFFFu; break;
        case 0x24u: t->cnt = wv & 0xFFFFu; break;
        case 0x28u: t->psc = wv & 0xFFFFu; break;
        case 0x2Cu: t->atrlr = wv & 0xFFFFu; break;
        case 0x30u:
            if (idx == 0u) t->rptcr = wv & 0xFFu;
            break;
        case 0x34u: t->ccr[0] = wv & 0xFFFFu; break;
        case 0x38u: t->ccr[1] = wv & 0xFFFFu; break;
        case 0x3Cu: t->ccr[2] = wv & 0xFFFFu; break;
        case 0x40u: t->ccr[3] = wv & 0xFFFFu; break;
        case 0x44u:
            if (idx == 0u) t->bdtr = wv & 0xFFFFu;
            break;
        case 0x48u: t->dmacfgr = wv & 0xFFFFu; break;
        case 0x4Cu: t->dmaadr = wv & 0xFFFFu; break;
        default: break;
    }
    ch32_tim_update_outputs(t, idx == 0u, 0u);
    ch32_tim_update_irqs(hw, idx);
    return EMU_OK;
}

static emu_result_t ch32_access_periph(ch32v003_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    uint32_t base = addr & 0xFFFFFC00u;
    uint32_t off = addr & 0x000003FFu;
    uint32_t reg = off & ~3u;

    /* TIM2: 0x40000000 */
    if (base == 0x40000000u) return ch32_access_tim(hw, 1u, op, off, width, value);
    /* TIM1: 0x40012C00 */
    if (base == 0x40012C00u) return ch32_access_tim(hw, 0u, op, off, width, value);

    /* WWDG: 0x40002C00 */
    if (base == 0x40002C00u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u) ? hw->wwdg_ctlr : (reg == 0x04u) ? hw->wwdg_cfgr : (reg == 0x08u) ? hw->wwdg_statr : 0u;
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            uint32_t old_t = hw->wwdg_ctlr & 0x7Fu;
            int was_on = (hw->wwdg_ctlr & (1u << 7)) != 0u;
            hw->wwdg_ctlr = (hw->wwdg_ctlr & (1u << 7)) | (wv & 0xFFu);
            if (was_on && old_t > (hw->wwdg_cfgr & 0x7Fu)) {
                ch32_trigger_system_reset(hw, 1u << 30); /* WWDGRSTF */
            } else if ((hw->wwdg_ctlr & (1u << 7)) && ((wv & 0x7Fu) < 0x40u)) {
                ch32_trigger_system_reset(hw, 1u << 30);
            }
        } else if (reg == 0x04u) {
            hw->wwdg_cfgr = wv & 0x3FFu;
        } else if (reg == 0x08u) {
            hw->wwdg_statr &= wv & 1u;
            if (!(hw->wwdg_statr & 1u)) ch32_raise_irq(hw, CH32V003_IRQ_WWDG, 0);
        }
        return EMU_OK;
    }

    /* IWDG: 0x40003000 */
    if (base == 0x40003000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x04u) ? hw->iwdg_pscr : (reg == 0x08u) ? hw->iwdg_rldr : (reg == 0x0Cu) ? hw->iwdg_statr : 0u;
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value & 0xFFFFu;
        if (reg == 0x00u) {
            if (wv == 0x5555u) {
                hw->iwdg_unlocked = 1u;
            } else if (wv == 0xAAAAu) {
                hw->iwdg_cnt = hw->iwdg_rldr & 0x0FFFu;
                hw->iwdg_acc = 0u;
            } else if (wv == 0xCCCCu) {
                hw->iwdg_running = 1u;
                hw->iwdg_cnt = hw->iwdg_rldr & 0x0FFFu;
                hw->iwdg_acc = 0u;
            } else {
                hw->iwdg_unlocked = 0u;
            }
        } else if (reg == 0x04u && hw->iwdg_unlocked) {
            hw->iwdg_pscr = wv & 7u;
        } else if (reg == 0x08u && hw->iwdg_unlocked) {
            hw->iwdg_rldr = wv & 0x0FFFu;
        }
        return EMU_OK;
    }

    /* I2C1: 0x40005400 */
    if (base == 0x40005400u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->i2c_ctlr1; break;
                case 0x04u: v = hw->i2c_ctlr2; break;
                case 0x08u: v = hw->i2c_oaddr1; break;
                case 0x0Cu: v = hw->i2c_oaddr2; break;
                case 0x10u:
                    v = hw->i2c_rx_dr;
                    hw->i2c_star1 &= ~(1u << 6); /* Clear RXNE */
                    if (hw->i2c_state == 3u && hw->i2c_slave_resp_idx < hw->i2c_slave_resp_len) {
                        hw->i2c_rx_dr = hw->i2c_slave_resp[hw->i2c_slave_resp_idx++];
                        hw->i2c_star1 |= (1u << 6);
                    }
                    ch32_i2c_update_irqs(hw);
                    break;
                case 0x14u: v = hw->i2c_star1; break;
                case 0x18u:
                    v = hw->i2c_star2;
                    if (hw->i2c_star1 & (1u << 1)) { /* Reading STAR2 after STAR1 clears ADDR */
                        hw->i2c_star1 &= ~(1u << 1);
                        if (hw->i2c_state == 2u) {
                            hw->i2c_star1 |= (1u << 7); /* TXE */
                        } else if (hw->i2c_state == 3u) {
                            if (hw->i2c_slave_resp_idx < hw->i2c_slave_resp_len)
                                hw->i2c_rx_dr = hw->i2c_slave_resp[hw->i2c_slave_resp_idx++];
                            else
                                hw->i2c_rx_dr = 0xFFu;
                            hw->i2c_star1 |= (1u << 6); /* RXNE */
                        }
                        ch32_i2c_update_irqs(hw);
                    }
                    break;
                case 0x1Cu: v = hw->i2c_ckcfgr; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u:
                if (wv & (1u << 15)) { /* SWRST */
                    hw->i2c_star1 = 0u;
                    hw->i2c_star2 = 0u;
                    hw->i2c_state = 0u;
                }
                hw->i2c_ctlr1 = wv & 0x7FFFu;
                if ((hw->i2c_ctlr1 & 1u) && (wv & (1u << 8))) { /* START */
                    hw->i2c_ctlr1 &= ~(1u << 8);
                    hw->i2c_state = 1u;
                    hw->i2c_star1 |= (1u << 0);             /* SB */
                    hw->i2c_star2 |= (1u << 0) | (1u << 1); /* MSL | BUSY */
                }
                if (wv & (1u << 9)) { /* STOP */
                    hw->i2c_ctlr1 &= ~(1u << 9);
                    hw->i2c_state = 0u;
                    hw->i2c_star1 &= ~((1u << 0) | (1u << 1) | (1u << 2) | (1u << 7));
                    hw->i2c_star2 &= ~((1u << 0) | (1u << 1) | (1u << 2));
                }
                break;
            case 0x04u: hw->i2c_ctlr2 = wv & 0x1FFFu; break;
            case 0x08u: hw->i2c_oaddr1 = wv & 0xFFFFu; break;
            case 0x0Cu: hw->i2c_oaddr2 = wv & 0xFFu; break;
            case 0x10u: {
                uint8_t b = (uint8_t)(wv & 0xFFu);
                if (hw->i2c_state == 1u) {
                    /* Address byte */
                    hw->i2c_star1 &= ~(1u << 0); /* Clear SB */
                    hw->i2c_star1 |= (1u << 1);  /* ADDR */
                    if (b & 1u) {
                        hw->i2c_state = 3u;
                        hw->i2c_star2 &= ~(1u << 2); /* Receiver */
                        hw->i2c_slave_resp_idx = 0u;
                    } else {
                        hw->i2c_state = 2u;
                        hw->i2c_star2 |= (1u << 2); /* TRA */
                    }
                } else {
                    if (hw->i2c_tx_count < CH32V003_FIFO_SIZE) {
                        hw->i2c_tx_fifo[hw->i2c_tx_head] = b;
                        hw->i2c_tx_head = (hw->i2c_tx_head + 1u) % CH32V003_FIFO_SIZE;
                        hw->i2c_tx_count++;
                    }
                    hw->i2c_star1 |= (1u << 7) | (1u << 2); /* TXE | BTF */
                }
                break;
            }
            case 0x14u: hw->i2c_star1 &= (wv | 0x00FFu); break;
            case 0x1Cu: hw->i2c_ckcfgr = wv & 0xFFFFu; break;
            default: break;
        }
        ch32_i2c_update_irqs(hw);
        return EMU_OK;
    }

    /* PWR + AWU: 0x40007000 */
    if (base == 0x40007000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->pwr_ctlr; break;
                case 0x04u: v = hw->pwr_csr; break;
                case 0x08u: v = hw->awu_csr; break;
                case 0x0Cu: v = hw->awu_wr; break;
                case 0x10u: v = hw->awu_psc; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u: hw->pwr_ctlr = wv & 0x00FEu; break;
            case 0x08u:
                hw->awu_csr = wv & 3u;
                if (hw->awu_csr & 2u) { /* AWUEN */
                    hw->awu_cnt = hw->awu_wr & 0x3Fu;
                    hw->awu_acc = 0u;
                }
                break;
            case 0x0Cu:
                hw->awu_wr = wv & 0x3Fu;
                hw->awu_cnt = hw->awu_wr;
                break;
            case 0x10u: hw->awu_psc = wv & 0xFu; break;
            default: break;
        }
        return EMU_OK;
    }

    /* AFIO: 0x40010000 */
    if (base == 0x40010000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x04u) ? hw->afio_pcfr1 : (reg == 0x08u) ? hw->afio_exticr : 0u;
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        if (reg == 0x04u)
            hw->afio_pcfr1 = ch32_merge_write(hw->afio_pcfr1, off, width, *value);
        else if (reg == 0x08u)
            hw->afio_exticr = ch32_merge_write(hw->afio_exticr, off, width, *value) & 0xFFFFu;
        return EMU_OK;
    }

    /* EXTI: 0x40010400 */
    if (base == 0x40010400u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->exti_intenr; break;
                case 0x04u: v = hw->exti_evenr; break;
                case 0x08u: v = hw->exti_rtenr; break;
                case 0x0Cu: v = hw->exti_ftenr; break;
                case 0x14u: v = hw->exti_intfr; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value & 0x3FFu;
        switch (reg) {
            case 0x00u: hw->exti_intenr = wv; break;
            case 0x04u: hw->exti_evenr = wv; break;
            case 0x08u: hw->exti_rtenr = wv; break;
            case 0x0Cu: hw->exti_ftenr = wv; break;
            case 0x10u: /* SWIEVR */
                for (unsigned line = 0u; line < 10u; ++line)
                    if (wv & (1u << line)) ch32_exti_fire_line(hw, line);
                break;
            case 0x14u: /* INTFR W1C */
                hw->exti_intfr &= ~wv;
                if (!(hw->exti_intfr & 0xFFu)) ch32_raise_irq(hw, CH32V003_IRQ_EXTI7_0, 0);
                if (!(hw->exti_intfr & (1u << 8))) ch32_raise_irq(hw, CH32V003_IRQ_PVD, 0);
                if (!(hw->exti_intfr & (1u << 9))) ch32_raise_irq(hw, CH32V003_IRQ_AWU, 0);
                break;
            default: break;
        }
        return EMU_OK;
    }

    /* GPIOA (0x40010800), GPIOC (0x40011000), GPIOD (0x40011400) */
    if (base == 0x40010800u || base == 0x40011000u || base == 0x40011400u) {
        unsigned p = (base == 0x40010800u) ? 0u : (base == 0x40011000u) ? 1u : 2u;
        ch32v003_gpio_t *g = &hw->gpio[p];
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = g->cfglr; break;
                case 0x08u: v = ch32v003_gpio_read_indr(hw, p); break;
                case 0x0Cu: v = g->outdr & g->pin_mask; break;
                case 0x18u: v = g->lckr; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u: g->cfglr = ch32_merge_write(g->cfglr, off, width, *value); break;
            case 0x0Cu: g->outdr = (wv & 0xFFu) & g->pin_mask; break;
            case 0x10u: /* BSHR: [7:0] set, [23:16] reset */
                g->outdr = ((g->outdr & ~((wv >> 16) & 0xFFu)) | (wv & 0xFFu)) & g->pin_mask;
                break;
            case 0x14u: /* BCR: [7:0] reset */ g->outdr &= ~(wv & 0xFFu); break;
            case 0x18u: g->lckr = wv & 0x1FFu; break;
            default: break;
        }
        ch32v003_gpio_update_exti(hw, p);
        return EMU_OK;
    }

    /* ADC1: 0x40012400 */
    if (base == 0x40012400u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->adc_statr; break;
                case 0x04u: v = hw->adc_ctlr1; break;
                case 0x08u: v = hw->adc_ctlr2; break;
                case 0x0Cu: v = hw->adc_samptr1; break;
                case 0x10u: v = hw->adc_samptr2; break;
                case 0x14u:
                case 0x18u:
                case 0x1Cu:
                case 0x20u: v = hw->adc_iofr[(reg - 0x14u) >> 2]; break;
                case 0x24u: v = hw->adc_wdhtr; break;
                case 0x28u: v = hw->adc_wdltr; break;
                case 0x2Cu:
                case 0x30u:
                case 0x34u: v = hw->adc_rsqr[(reg - 0x2Cu) >> 2]; break;
                case 0x38u: v = hw->adc_isqr; break;
                case 0x3Cu:
                case 0x40u:
                case 0x44u:
                case 0x48u: v = hw->adc_idatar[(reg - 0x3Cu) >> 2]; break;
                case 0x4Cu:
                    v = hw->adc_rdatar;
                    hw->adc_statr &= ~(1u << 1); /* Reading RDATAR clears EOC */
                    if (!(hw->adc_statr & 0x07u)) ch32_raise_irq(hw, CH32V003_IRQ_ADC, 0);
                    break;
                case 0x50u: v = hw->adc_dlyr; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u:
                hw->adc_statr &= wv;
                if (!(hw->adc_statr & 0x07u)) ch32_raise_irq(hw, CH32V003_IRQ_ADC, 0);
                break;
            case 0x04u: hw->adc_ctlr1 = wv; break;
            case 0x08u: {
                int was_on = (hw->adc_ctlr2 & 1u) != 0u;
                /* RSTCAL (bit 3) and CAL (bit 2) self-clear immediately */
                hw->adc_ctlr2 = wv & ~((1u << 2) | (1u << 3) | (1u << 21) | (1u << 22));
                if (!(wv & 1u)) {
                    hw->adc_conv_ticks = 0u;
                    hw->adc_statr &= ~(1u << 4);
                } else if (!(wv & ((1u << 2) | (1u << 3))) && ((wv & (1u << 22)) || (was_on && !(wv & (1u << 20))))) {
                    /* SWSTART or second ADON write starts conversion */
                    hw->adc_statr |= (1u << 4);
                    hw->adc_seq_idx = 0u;
                    hw->adc_conv_ticks = ch32_adc_regular_ticks(hw);
                }
                if (wv & (1u << 21)) { /* JSWSTART: injected conversion */
                    unsigned jlen = ((hw->adc_isqr >> 20) & 3u) + 1u;
                    for (unsigned k = 0u; k < jlen; ++k) {
                        unsigned ch = (hw->adc_isqr >> ((3u - jlen + 1u + k) * 5u)) & 0x1Fu;
                        uint32_t raw = ch32_adc_sample_channel(hw, ch);
                        hw->adc_idatar[k] = (raw - (hw->adc_iofr[k] & 0x3FFu)) & 0xFFFFu;
                    }
                    hw->adc_statr |= (1u << 2); /* JEOC */
                    if (hw->adc_ctlr1 & (1u << 7)) ch32_raise_irq(hw, CH32V003_IRQ_ADC, 1);
                }
                break;
            }
            case 0x0Cu: hw->adc_samptr1 = wv; break;
            case 0x10u: hw->adc_samptr2 = wv; break;
            case 0x14u:
            case 0x18u:
            case 0x1Cu:
            case 0x20u: hw->adc_iofr[(reg - 0x14u) >> 2] = wv & 0x3FFu; break;
            case 0x24u: hw->adc_wdhtr = wv & 0x3FFu; break;
            case 0x28u: hw->adc_wdltr = wv & 0x3FFu; break;
            case 0x2Cu:
            case 0x30u:
            case 0x34u: hw->adc_rsqr[(reg - 0x2Cu) >> 2] = wv; break;
            case 0x38u: hw->adc_isqr = wv; break;
            case 0x50u: hw->adc_dlyr = wv; break;
            default: break;
        }
        return EMU_OK;
    }

    /* SPI1: 0x40013000 */
    if (base == 0x40013000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->spi_ctlr1; break;
                case 0x04u: v = hw->spi_ctlr2; break;
                case 0x08u: v = hw->spi_statr; break;
                case 0x0Cu:
                    v = hw->spi_rx_dr;
                    hw->spi_statr &= ~1u; /* Clear RXNE */
                    ch32_spi_update_irq(hw);
                    break;
                case 0x10u: v = hw->spi_crcr; break;
                case 0x14u: v = hw->spi_rcrcr; break;
                case 0x18u: v = hw->spi_tcrcr; break;
                case 0x24u: v = hw->spi_hscr; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u: hw->spi_ctlr1 = wv & 0xFFFFu; break;
            case 0x04u: hw->spi_ctlr2 = wv & 0xFFu; break;
            case 0x0Cu: {
                uint8_t tx = (uint8_t)(wv & 0xFFu);
                if (hw->spi_tx_count < CH32V003_FIFO_SIZE) {
                    hw->spi_tx_fifo[hw->spi_tx_head] = tx;
                    hw->spi_tx_head = (hw->spi_tx_head + 1u) % CH32V003_FIFO_SIZE;
                    hw->spi_tx_count++;
                }
                if (hw->spi_rx_count > 0u) {
                    hw->spi_rx_dr = hw->spi_rx_fifo[hw->spi_rx_tail];
                    hw->spi_rx_tail = (hw->spi_rx_tail + 1u) % CH32V003_FIFO_SIZE;
                    hw->spi_rx_count--;
                } else {
                    hw->spi_rx_dr = 0xFFu;
                }
                hw->spi_statr |= 3u; /* TXE | RXNE */
                if (hw->spi_ctlr2 & 1u) ch32_dma_trigger_req(hw, CH32V003_DMA_REQ_SPI1_RX);
                if (hw->spi_ctlr2 & 2u) ch32_dma_trigger_req(hw, CH32V003_DMA_REQ_SPI1_TX);
                break;
            }
            case 0x10u: hw->spi_crcr = wv & 0xFFFFu; break;
            case 0x24u: hw->spi_hscr = wv & 1u; break;
            default: break;
        }
        ch32_spi_update_irq(hw);
        return EMU_OK;
    }

    /* USART1: 0x40013800 */
    if (base == 0x40013800u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->usart_statr; break;
                case 0x04u:
                    v = hw->usart_rx_dr;
                    hw->usart_statr &= ~(1u << 5); /* Clear RXNE */
                    ch32_usart_load_next_rx(hw);
                    break;
                case 0x08u: v = hw->usart_brr; break;
                case 0x0Cu: v = hw->usart_ctlr1; break;
                case 0x10u: v = hw->usart_ctlr2; break;
                case 0x14u: v = hw->usart_ctlr3; break;
                case 0x18u: v = hw->usart_gpr; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u: hw->usart_statr &= (wv | 0xFF9Fu); break;
            case 0x04u:
                if (hw->usart_tx_count < CH32V003_FIFO_SIZE) {
                    hw->usart_tx_fifo[hw->usart_tx_head] = (uint8_t)(wv & 0xFFu);
                    hw->usart_tx_head = (hw->usart_tx_head + 1u) % CH32V003_FIFO_SIZE;
                    hw->usart_tx_count++;
                }
                hw->usart_statr |= (1u << 7) | (1u << 6); /* TXE | TC */
                if (hw->usart_ctlr3 & (1u << 7)) ch32_dma_trigger_req(hw, CH32V003_DMA_REQ_USART1_TX);
                break;
            case 0x08u: hw->usart_brr = wv & 0xFFFFu; break;
            case 0x0Cu: hw->usart_ctlr1 = wv & 0x3FFFu; break;
            case 0x10u: hw->usart_ctlr2 = wv & 0x7FFFu; break;
            case 0x14u:
                hw->usart_ctlr3 = wv & 0x07FFu;
                if (hw->usart_ctlr3 & (1u << 7)) ch32_dma_trigger_req(hw, CH32V003_DMA_REQ_USART1_TX);
                break;
            case 0x18u: hw->usart_gpr = wv & 0xFFFFu; break;
            default: break;
        }
        ch32_usart_update_irq(hw);
        return EMU_OK;
    }

    /* DMA1: 0x40020000 */
    if (base == 0x40020000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u) {
                v = hw->dma_intfr;
            } else if (reg >= 0x08u && reg < 0x08u + 7u * 0x14u) {
                unsigned ch = (reg - 0x08u) / 0x14u;
                unsigned coff = (reg - 0x08u) % 0x14u;
                if (coff == 0x00u)
                    v = hw->dma_ch[ch].cfgr;
                else if (coff == 0x04u)
                    v = hw->dma_ch[ch].cntr;
                else if (coff == 0x08u)
                    v = hw->dma_ch[ch].paddr;
                else if (coff == 0x0Cu)
                    v = hw->dma_ch[ch].maddr;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x04u) { /* INTFCR */
            for (unsigned ch = 0u; ch < 7u; ++ch) {
                uint32_t bits = (wv >> (ch * 4u)) & 0xFu;
                if (bits & 1u)
                    hw->dma_intfr &= ~(0xFu << (ch * 4u));
                else
                    hw->dma_intfr &= ~(bits << (ch * 4u));
            }
            ch32_dma_update_irqs(hw);
        } else if (reg >= 0x08u && reg < 0x08u + 7u * 0x14u) {
            unsigned ch = (reg - 0x08u) / 0x14u;
            unsigned coff = (reg - 0x08u) % 0x14u;
            if (coff == 0x00u) {
                hw->dma_ch[ch].cfgr = wv & 0x7FFFu;
                if ((wv & 1u) && (wv & (1u << 14)) && hw->machine) { /* M2M enabled: execute transfer */
                    ch32_dma_step_channel(hw, &hw->machine->bus, ch, 4096);
                }
            } else if (coff == 0x04u) {
                hw->dma_ch[ch].cntr = wv & 0xFFFFu;
                hw->dma_ch[ch].reload_cntr = wv & 0xFFFFu;
            } else if (coff == 0x08u) {
                hw->dma_ch[ch].paddr = wv;
            } else if (coff == 0x0Cu) {
                hw->dma_ch[ch].maddr = wv;
            }
        }
        return EMU_OK;
    }

    /* RCC: 0x40021000 */
    if (base == 0x40021000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->rcc_ctlr; break;
                case 0x04u: v = hw->rcc_cfgr0; break;
                case 0x08u: v = hw->rcc_intr; break;
                case 0x0Cu: v = hw->rcc_apb2prstr; break;
                case 0x10u: v = hw->rcc_apb1prstr; break;
                case 0x14u: v = hw->rcc_ahbpcenr; break;
                case 0x18u: v = hw->rcc_apb2pcenr; break;
                case 0x1Cu: v = hw->rcc_apb1pcenr; break;
                case 0x24u: v = hw->rcc_rstsckr; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u:
                hw->rcc_ctlr = (hw->rcc_ctlr & 0x02020002u) | (wv & ~0x02020002u);
                if (hw->rcc_ctlr & (1u << 0)) hw->rcc_ctlr |= (1u << 1);   /* HSIRDY */
                if (hw->rcc_ctlr & (1u << 16)) hw->rcc_ctlr |= (1u << 17); /* HSERDY */
                if (hw->rcc_ctlr & (1u << 24))
                    hw->rcc_ctlr |= (1u << 25); /* PLLRDY */
                else
                    hw->rcc_ctlr &= ~(1u << 25);
                ch32_update_clocks(hw);
                break;
            case 0x04u:
                hw->rcc_cfgr0 = (hw->rcc_cfgr0 & (3u << 2)) | (wv & ~(3u << 2));
                ch32_update_clocks(hw);
                break;
            case 0x08u: hw->rcc_intr = (hw->rcc_intr & ~((wv >> 16) & 0xFFu)) | (wv & 0xFF00u); break;
            case 0x0Cu: hw->rcc_apb2prstr = wv; break;
            case 0x10u: hw->rcc_apb1prstr = wv; break;
            case 0x14u: hw->rcc_ahbpcenr = wv; break;
            case 0x18u: hw->rcc_apb2pcenr = wv; break;
            case 0x1Cu: hw->rcc_apb1pcenr = wv; break;
            case 0x24u:
                if (wv & (1u << 24)) hw->rcc_rstsckr &= ~0xFE000000u; /* RMVF */
                hw->rcc_rstsckr = (hw->rcc_rstsckr & ~1u) | (wv & 1u);
                if (hw->rcc_rstsckr & 1u) hw->rcc_rstsckr |= 2u; /* LSIRDY */
                break;
            default: break;
        }
        return EMU_OK;
    }

    /* FLASH controller: 0x40022000 */
    if (base == 0x40022000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->flash_actlr; break;
                case 0x0Cu: v = hw->flash_statr; break;
                case 0x10u: v = hw->flash_ctlr; break;
                case 0x14u: v = hw->flash_addr; break;
                case 0x1Cu: /* OBR: RDPRT[1], USER[9:2], DATA0[17:10], DATA1[25:18] */
                    v = ((hw->opt_bytes[0] != 0xA5u) ? 2u : 0u) | ((uint32_t)hw->opt_bytes[2] << 2) | ((uint32_t)hw->opt_bytes[4] << 10) |
                        ((uint32_t)hw->opt_bytes[6] << 18);
                    break;
                case 0x20u: /* WPR */ v = (uint32_t)hw->opt_bytes[8] | ((uint32_t)hw->opt_bytes[10] << 8) | 0xFFFF0000u; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u:
                hw->flash_actlr = wv & 3u;
                ch32_sync_flash_ws(hw);
                break;
            case 0x04u: /* KEYR */
                if (wv == 0x45670123u)
                    hw->flash_key_state = 1u;
                else if (hw->flash_key_state == 1u && wv == 0xCDEF89ABu) {
                    hw->flash_ctlr &= ~(1u << 7); /* Unlock LOCK */
                    hw->flash_key_state = 0u;
                } else
                    hw->flash_key_state = 0u;
                break;
            case 0x08u: /* OBKEYR */
                if (wv == 0x45670123u)
                    hw->flash_obkey_state = 1u;
                else if (hw->flash_obkey_state == 1u && wv == 0xCDEF89ABu) {
                    hw->flash_ctlr |= (1u << 9); /* Set OBWRE */
                    hw->flash_obkey_state = 0u;
                } else
                    hw->flash_obkey_state = 0u;
                break;
            case 0x0Cu: /* STATR: EOP/WRPRTERR W1C */
                hw->flash_statr &= ~(wv & ((1u << 4) | (1u << 5)));
                if (wv & (1u << 14)) hw->boot_mode = EMU_CH32V003_BOOT_SYSTEM;
                if (!(hw->flash_statr & ((1u << 4) | (1u << 5)))) ch32_raise_irq(hw, CH32V003_IRQ_FLASH, 0);
                break;
            case 0x10u:                                            /* CTLR */
                if (wv & (1u << 7)) hw->flash_ctlr |= (1u << 7);   /* Re-lock */
                if (wv & (1u << 15)) hw->flash_ctlr |= (1u << 15); /* Re-lock fast */
                if (wv & (1u << 19)) {                             /* BUFRST */
                    memset(hw->flash_fast_buf, 0xFF, sizeof(hw->flash_fast_buf));
                    hw->flash_fast_idx = 0u;
                }
                hw->flash_ctlr = (hw->flash_ctlr & ((1u << 7) | (1u << 9) | (1u << 15))) |
                                 (wv & ~((1u << 7) | (1u << 9) | (1u << 15) | (1u << 18) | (1u << 19)));
                if (wv & (1u << 6)) ch32_flash_exec_op(hw);
                break;
            case 0x14u: hw->flash_addr = wv; break;
            case 0x24u: /* MODEKEYR: unlock fast programming FLOCK */
                if (wv == 0x45670123u)
                    hw->flash_modekey_state = 1u;
                else if (hw->flash_modekey_state == 1u && wv == 0xCDEF89ABu) {
                    hw->flash_ctlr &= ~(1u << 15);
                    hw->flash_modekey_state = 0u;
                } else
                    hw->flash_modekey_state = 0u;
                break;
            case 0x28u: /* BOOT_MODEKEYR */
                if (wv == 0x45670123u)
                    hw->flash_bootkey_state = 1u;
                else if (hw->flash_bootkey_state == 1u && wv == 0xCDEF89ABu) {
                    hw->flash_statr &= ~(1u << 15); /* Unlock BOOT_LOCK */
                    hw->flash_bootkey_state = 0u;
                } else
                    hw->flash_bootkey_state = 0u;
                break;
            default: break;
        }
        return EMU_OK;
    }

    /* EXTEN / OPA: 0x40023800 */
    if (base == 0x40023800u) {
        if (op == EMU_READ) {
            *value = ch32_pack_read(reg == 0x00u ? hw->exten_ctr : 0u, off, width);
            return EMU_OK;
        }
        if (reg == 0x00u) hw->exten_ctr = ch32_merge_write(hw->exten_ctr, off, width, *value);
        return EMU_OK;
    }

    /* Unmapped peripheral address in 0x40000000..0x4003FFFF: fault explicitly (no silent stubs). */
    return EMU_FAULT;
}

static emu_result_t ch32_access_core_private(ch32v003_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    /* PFIC: 0xE000E000..0xE000EFFF */
    if (addr >= 0xE000E000u && addr < 0xE000F000u) {
        if (!hw->cpu) return EMU_FAULT;
        emu_result_t r = riscv_qingke_pfic_access(hw->cpu, op, addr - 0xE000E000u, width, value);
        if (r == EMU_OK && hw->cpu->qk_sysreset_req) {
            hw->cpu->qk_sysreset_req = 0u;
            ch32_trigger_system_reset(hw, 1u << 28); /* SFTRSTF */
        }
        return r;
    }
    /* QingKe SysTick: 0xE000F000..0xE000F0FF */
    if (addr >= 0xE000F000u && addr < 0xE000F100u) {
        uint32_t off = addr - 0xE000F000u;
        uint32_t reg = off & ~3u;
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->stk_ctlr; break;
                case 0x04u: v = hw->stk_sr; break;
                case 0x08u: v = hw->stk_cnt; break;
                case 0x10u: v = hw->stk_cmp; break;
                default: v = 0u; break;
            }
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u:
                hw->stk_ctlr = wv & 0x8000003Fu;
                if (wv & (1u << 31)) { /* SWIE */
                    ch32_raise_irq(hw, CH32V003_IRQ_SW, 1);
                } else {
                    ch32_raise_irq(hw, CH32V003_IRQ_SW, 0);
                }
                if (wv & (1u << 5)) { /* INIT */
                    hw->stk_cnt = (hw->stk_ctlr & (1u << 4)) ? hw->stk_cmp : 0u;
                    hw->stk_ctlr &= ~(1u << 5);
                }
                break;
            case 0x04u:
                hw->stk_sr = wv & 1u;
                if (!(hw->stk_sr & 1u)) ch32_raise_irq(hw, CH32V003_IRQ_SYSTICK, 0);
                break;
            case 0x08u: hw->stk_cnt = wv; break;
            case 0x10u: hw->stk_cmp = wv; break;
            default: break;
        }
        return EMU_OK;
    }
    /* Debug Module / SDI: 0xE0000000..0xE00000FF */
    if (addr >= 0xE0000000u && addr < 0xE0000100u) {
        uint32_t off = addr - 0xE0000000u;
        uint32_t reg = off & ~3u;
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0xF4u)
                v = hw->dm_data0;
            else if (reg == 0xF8u)
                v = hw->dm_data1;
            else if (reg == 0x40u)
                v = hw->dm_control;
            else if (reg == 0x44u)
                v = hw->dm_status | 0x00000C82u; /* running/authenticated */
            *value = ch32_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0xF4u) {
            hw->dm_data0 = wv;
            if (hw->cpu) hw->cpu->qk_sdi_dmdata0 = wv;
        } else if (reg == 0xF8u) {
            hw->dm_data1 = wv;
            if (hw->cpu) hw->cpu->qk_sdi_dmdata1 = wv;
        } else if (reg == 0x40u) {
            hw->dm_control = wv;
        }
        return EMU_OK;
    }
    return EMU_FAULT;
}

static emu_result_t ch32_mmio_access(void *ctx, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    (void)core;
    ch32v003_device_t *hw = ctx;
    if (!hw || !value || address > UINT32_MAX) return EMU_FAULT;
    uint32_t addr = (uint32_t)address;
    if (addr < CH32V003_FLASH_SIZE || (addr >= CH32V003_FLASH_BASE && addr < CH32V003_FLASH_BASE + CH32V003_FLASH_SIZE))
        return ch32_access_flash_mem(hw, op, addr, width, value);
    if (addr >= CH32V003_BOOT_ROM_BASE && addr < 0x20000000u) return ch32_access_system_info(hw, op, addr, width, value);
    if (addr >= 0x40000000u && addr < 0x40040000u) return ch32_access_periph(hw, op, addr, width, value);
    if (addr >= 0xE0000000u && addr < 0xE0010000u) return ch32_access_core_private(hw, op, addr, width, value);
    return EMU_FAULT;
}

/* ── Timed Advance (SysTick, TIM1/2, ADC, AWU, IWDG, WWDG) ────────────── */

static void ch32_advance_bus(void *ctx, const emu_bus_t *bus, uint64_t elapsed_ticks) {
    (void)bus;
    ch32v003_device_t *hw = ctx;
    if (!hw || elapsed_ticks == 0u) return;

    /* QingKe SysTick (32-bit, HCLK or HCLK/8) */
    if (hw->stk_ctlr & 1u) { /* STE */
        uint32_t div = (hw->stk_ctlr & (1u << 2)) ? 1u : 8u;
        uint64_t total = (uint64_t)hw->stk_div_acc + elapsed_ticks;
        uint64_t steps = total / div;
        hw->stk_div_acc = (uint32_t)(total % div);
        if (steps > 0u) {
            int down = (hw->stk_ctlr & (1u << 4)) != 0u;
            int autoreload = (hw->stk_ctlr & (1u << 3)) != 0u;
            if (!down) {
                uint64_t next = (uint64_t)hw->stk_cnt + steps;
                if (hw->stk_cmp > 0u && next >= hw->stk_cmp) {
                    hw->stk_sr |= 1u;
                    if (hw->stk_ctlr & (1u << 1)) ch32_raise_irq(hw, CH32V003_IRQ_SYSTICK, 1);
                    hw->stk_cnt = autoreload ? (uint32_t)(next % hw->stk_cmp) : (uint32_t)next;
                } else {
                    hw->stk_cnt = (uint32_t)next;
                }
            } else {
                if (steps >= hw->stk_cnt) {
                    hw->stk_sr |= 1u;
                    if (hw->stk_ctlr & (1u << 1)) ch32_raise_irq(hw, CH32V003_IRQ_SYSTICK, 1);
                    hw->stk_cnt = autoreload ? hw->stk_cmp : 0u;
                } else {
                    hw->stk_cnt -= (uint32_t)steps;
                }
            }
        }
    }

    /* TIM1 & TIM2 */
    ch32_tim_tick(hw, 0u, elapsed_ticks);
    ch32_tim_tick(hw, 1u, elapsed_ticks);

    /* ADC1 conversion timer */
    if (hw->adc_conv_ticks > 0u) {
        if (elapsed_ticks >= hw->adc_conv_ticks) {
            hw->adc_conv_ticks = 0u;
            ch32_adc_complete_conversion(hw);
        } else {
            hw->adc_conv_ticks -= (uint32_t)elapsed_ticks;
        }
    }

    /* WWDG (PCLK / 4096 / 2^WDGTB) */
    if (hw->wwdg_ctlr & (1u << 7)) {
        uint32_t wdiv = 4096u << ((hw->wwdg_cfgr >> 7) & 3u);
        uint64_t wtot = (uint64_t)hw->wwdg_acc + elapsed_ticks;
        uint64_t wsteps = wtot / wdiv;
        hw->wwdg_acc = (uint32_t)(wtot % wdiv);
        while (wsteps-- > 0u) {
            uint32_t t = hw->wwdg_ctlr & 0x7Fu;
            if (t == 0x40u) {
                hw->wwdg_statr |= 1u;
                if (hw->wwdg_cfgr & (1u << 9)) ch32_raise_irq(hw, CH32V003_IRQ_WWDG, 1);
            }
            if (t <= 0x3Fu) {
                ch32_trigger_system_reset(hw, 1u << 30); /* WWDGRSTF */
                return;
            }
            hw->wwdg_ctlr = (hw->wwdg_ctlr & ~0x7Fu) | ((t - 1u) & 0x7Fu);
        }
    }

    /* LSI-driven peripherals: IWDG & AWU (LSI = 128 kHz) */
    if (hw->iwdg_running || (hw->awu_csr & 2u)) {
        uint32_t ticks_per_lsi = hw->hclk_hz / CH32V003_LSI_HZ;
        if (ticks_per_lsi == 0u) ticks_per_lsi = 1u;
        uint64_t ltot = (uint64_t)hw->lsi_acc + elapsed_ticks;
        uint64_t lsi_steps = ltot / ticks_per_lsi;
        hw->lsi_acc = (uint32_t)(ltot % ticks_per_lsi);

        if (lsi_steps > 0u && hw->iwdg_running) {
            uint32_t pdiv = 4u << (hw->iwdg_pscr & 7u);
            if (pdiv > 256u) pdiv = 256u;
            uint64_t itot = (uint64_t)hw->iwdg_acc + lsi_steps;
            uint64_t isteps = itot / pdiv;
            hw->iwdg_acc = (uint32_t)(itot % pdiv);
            if (isteps > hw->iwdg_cnt) {
                ch32_trigger_system_reset(hw, 1u << 29); /* IWDGRSTF */
                return;
            }
            hw->iwdg_cnt -= (uint32_t)isteps;
        }

        if (lsi_steps > 0u && (hw->awu_csr & 2u)) {
            static const uint32_t awu_divs[16] = {1u,   2u,   4u,    8u,    16u,   32u,    64u,    128u,
                                                  256u, 512u, 1024u, 2048u, 4096u, 10240u, 61440u, 61440u};
            uint32_t adiv = awu_divs[hw->awu_psc & 0xFu];
            uint64_t atot = (uint64_t)hw->awu_acc + lsi_steps;
            uint64_t asteps = atot / adiv;
            hw->awu_acc = (uint32_t)(atot % adiv);
            if (asteps > 0u) {
                if (asteps >= hw->awu_cnt) {
                    hw->awu_cnt = (hw->awu_wr & 0x3Fu) ? (hw->awu_wr & 0x3Fu) : 1u;
                    ch32_exti_fire_line(hw, 9u);
                    ch32_raise_irq(hw, CH32V003_IRQ_AWU, 1);
                } else {
                    hw->awu_cnt -= (uint32_t)asteps;
                }
            }
        }
    }
}

static void ch32_reset_cb(void *ctx) {
    ch32v003_device_t *hw = ctx;
    if (hw) ch32v003_device_reset(hw, 1u << 26);
}

/* ── Portable snapshot save / restore ─────────────────────────────────── */

typedef struct {
    uint32_t magic;
    uint32_t version;
    ch32v003_device_t dev;
} ch32_snap_t;

static emu_result_t ch32_save_cb(const void *ctx, void *buf, size_t *size) {
    const ch32v003_device_t *hw = ctx;
    if (!hw || !size) return EMU_INVALID;
    if (!buf) {
        *size = sizeof(ch32_snap_t);
        return EMU_OK;
    }
    if (*size != sizeof(ch32_snap_t)) return EMU_INVALID;
    ch32_snap_t snap;
    snap.magic = CH32V003_SNAP_MAGIC;
    snap.version = CH32V003_SNAP_VERSION;
    snap.dev = *hw;
    snap.dev.machine = NULL;
    snap.dev.cpu = NULL;
    memcpy(buf, &snap, sizeof(snap));
    return EMU_OK;
}

static emu_result_t ch32_restore_cb(void *ctx, const void *buf, size_t size) {
    ch32v003_device_t *hw = ctx;
    if (!hw || !buf || size != sizeof(ch32_snap_t)) return EMU_INVALID;
    ch32_snap_t snap;
    memcpy(&snap, buf, sizeof(snap));
    if (snap.magic != CH32V003_SNAP_MAGIC || snap.version != CH32V003_SNAP_VERSION) return EMU_INVALID;
    emu_machine_t *m = hw->machine;
    emu_riscv_cpu_t *cpu = hw->cpu;
    *hw = snap.dev;
    hw->machine = m;
    hw->cpu = cpu;
    ch32_sync_flash_ws(hw);
    return EMU_OK;
}

const emu_device_ops_t ch32v003_device_ops = {
    .access = ch32_mmio_access,
    .reset = ch32_reset_cb,
    .advance = NULL,
    .save = ch32_save_cb,
    .restore = ch32_restore_cb,
    .advance_bus = ch32_advance_bus,
    .prepare_core = NULL,
};

const emu_device_ops_t ch32v003_flash_ops = {
    .access = ch32_mmio_access,
    .reset = NULL,
    .advance = NULL,
    .save = NULL,
    .restore = NULL,
    .advance_bus = NULL,
    .prepare_core = NULL,
};
