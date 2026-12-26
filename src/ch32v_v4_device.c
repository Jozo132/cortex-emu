/* SPDX-License-Identifier: MIT */
#include "ch32v_v4_device.h"
#include "emu_machine_internal.h"
#include <string.h>

static inline uint32_t ch307_rd32(const uint8_t *p) {
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static inline void ch307_wr32(uint8_t *p, uint32_t v) {
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

#define CH32V307_SNAP_MAGIC 0x43483337u
#define CH32V307_SNAP_VERSION 1u

static inline void ch307_irq(ch32v307_device_t *hw, uint32_t irq, int asserted) {
    if (hw->cpu) riscv_cpu_interrupt(hw->cpu, irq, asserted);
}

/* Standard BLE 5.3 Link Layer CRC-24 (poly 0x00065B, LSB-first, 24-bit init) */
uint32_t ch32v208_ble_crc24(const uint8_t *data, size_t len, uint32_t init) {
    uint32_t crc = init & 0xFFFFFFu;
    for (size_t i = 0; i < len; ++i) {
        uint8_t byte = data[i];
        for (int b = 0; b < 8; ++b) {
            uint32_t bit = ((crc >> 23) ^ ((byte >> b) & 1u)) & 1u;
            crc = (crc << 1) & 0xFFFFFFu;
            if (bit) crc ^= 0x00065Bu;
        }
    }
    return crc;
}

static inline uint32_t ch307_pack(uint32_t v, uint32_t addr, unsigned width) {
    uint32_t sh = (addr & 3u) * 8u;
    uint32_t mask = (width == 1u) ? 0xFFu : (width == 2u) ? 0xFFFFu : 0xFFFFFFFFu;
    return (v >> sh) & mask;
}

static uint32_t ch307_crc32_word(uint32_t crc, uint32_t data) {
    crc ^= data;
    for (unsigned i = 0u; i < 32u; ++i) crc = (crc & 0x80000000u) ? ((crc << 1) ^ 0x04C11DB7u) : (crc << 1);
    return crc;
}

static uint32_t ch307_xorshift32(uint32_t *s) {
    uint32_t x = *s ? *s : 0x3070A55Au;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

void ch32v307_device_init(ch32v307_device_t *hw, uint8_t *flash, uint32_t flash_size, uint8_t *sram, uint32_t sram_size, uint8_t *boot_rom,
                          uint32_t sram_cfg, uint32_t boot_mode) {
    memset(hw, 0, sizeof(*hw));
    hw->flash = flash;
    hw->flash_size = flash_size;
    hw->sram = sram;
    hw->sram_size = sram_size;
    hw->boot_rom = boot_rom;
    hw->sram_cfg = sram_cfg & 3u;
    hw->boot_mode = (boot_mode == EMU_CH32V003_BOOT_SYSTEM) ? EMU_CH32V003_BOOT_SYSTEM : EMU_CH32V003_BOOT_FLASH;
    hw->uid[0] = 0x57434837u;
    hw->uid[1] = 0x30700001u;
    hw->uid[2] = 0x20260307u;
    memset(hw->opt_bytes, 0xFF, sizeof(hw->opt_bytes));
    hw->opt_bytes[0] = 0xA5u;
    hw->opt_bytes[1] = 0x5Au;
    hw->opt_bytes[2] = (uint8_t)(0x3Fu | ((hw->sram_cfg & 3u) << 6));
    hw->opt_bytes[3] = (uint8_t)(~hw->opt_bytes[2]);
    hw->rng_state = 0x307055AAu;
    ch32v307_device_reset(hw, (1u << 27) | (1u << 26));
}

void ch32v307_device_reset(ch32v307_device_t *hw, uint32_t reset_flags) {
    hw->rcc_ctlr = 0x00000083u; /* HSION | HSIRDY */
    hw->rcc_cfgr0 = 0u;
    hw->rcc_ahbpcenr = 0x14u;
    hw->rcc_apb2pcenr = 0u;
    hw->rcc_apb1pcenr = 0u;
    hw->rcc_rstsckr = 0x03u | (reset_flags & 0xFE000000u);
    hw->flash_actlr = 0u;
    hw->flash_statr = 0u;
    hw->flash_ctlr = (1u << 7) | (1u << 15);
    for (unsigned p = 0u; p < 5u; ++p) {
        hw->gpio[p].cfglr = 0x44444444u;
        hw->gpio[p].cfghr = 0x44444444u;
        hw->gpio[p].outdr = 0u;
        hw->gpio[p].lckr = 0u;
        hw->gpio[p].prev_indr = ch32v307_gpio_read_indr(hw, p);
    }
    hw->adc[0].ch_mv[16] = 1400u; /* Internal TempSensor (~1737 raw at 3.3 V) */
    hw->adc[0].ch_mv[17] = 1200u; /* Internal Vrefint (~1489 raw at 3.3 V) */
    hw->rtc_prl = 0x7FFFu;
    hw->rtc_acc = 0u;
    hw->stk_ctlr = 0u;
    hw->stk_sr = 0u;
    hw->stk_cnt = 0u;
    hw->stk_cmp = 0u;
    memset(hw->tim, 0, sizeof(hw->tim));
    for (unsigned i = 0u; i < 10u; ++i) hw->tim[i].atrlr = 0xFFFFu;
    memset(hw->uart, 0, sizeof(hw->uart));
    for (unsigned i = 0u; i < 8u; ++i) hw->uart[i].statr = 0x00C0u; /* TXE | TC */
    for (unsigned i = 0u; i < 3u; ++i) hw->spi_statr[i] = 2u;
    hw->crc_dr = 0xFFFFFFFFu;
    hw->rng_sr = 1u; /* DRDY */
    hw->iwdg_rldr = 0x0FFFu;
    hw->iwdg_cnt = 0x0FFFu;
    hw->iwdg_running = 0u;
    hw->iwdg_unlocked = 0u;
    hw->iwdg_acc = 0u;
    hw->wwdg_ctlr = 0x7Fu;
    hw->wwdg_cfgr = 0x7Fu;
    hw->wwdg_statr = 0u;
    hw->wwdg_acc = 0u;
    hw->reset_count++;
    hw->usbd_cntr = 0x0003u; /* FRES | PDWN */
    hw->usbd_istr = 0u;
    hw->usbd_daddr = 0u;
    hw->usbd_btable = 0u;
    hw->eth208_estat = 0x01u; /* CLKRDY */
    hw->eth208_mamxfl = 1536u;
    hw->ble_ctrl = 0u;
    hw->ble_stat = 0u;
    hw->ble_inten = 0u;
    hw->ble_intfr = 0u;
    hw->ble_chan = 37u; /* Primary advertising channel 37 (2402 MHz) */
    hw->ble_txpwr = 0u; /* 0 dBm */
    hw->ble_access_addr = 0x8E89BED6u; /* BLE Advertising Access Address */
    hw->ble_crc_init = 0x555555u; /* BLE Advertising CRC24 init */
    hw->ble_tx_addr = 0u;
    hw->ble_tx_len = 0u;
    hw->ble_rx_addr = 0u;
    hw->ble_rx_len = 0u;
    hw->ble_rssi = -66;
    hw->ble_tx_count = 0u;
    hw->ble_rx_count = 0u;
    hw->ble_crc24 = 0u;
    hw->ble_tx_pending = 0u;
    hw->ble_mac_lo = hw->uid[0];
    hw->ble_mac_hi = hw->uid[1] & 0xFFFFu;
}

uint32_t ch32v307_gpio_read_indr(const ch32v307_device_t *hw, unsigned p) {
    const ch32v307_gpio_t *g = &hw->gpio[p];
    uint32_t indr = 0u;
    for (unsigned pin = 0u; pin < 16u; ++pin) {
        uint32_t bit = 1u << pin;
        uint32_t reg = (pin < 8u) ? g->cfglr : g->cfghr;
        uint32_t cfg = (reg >> ((pin & 7u) * 4u)) & 0xFu;
        int lvl = 0;
        if ((cfg & 3u) != 0u)
            lvl = (g->outdr & bit) != 0u;
        else if (g->ext_mask & bit)
            lvl = (g->ext_levels & bit) != 0u;
        else if (((cfg >> 2) & 3u) == 2u)
            lvl = (g->outdr & bit) != 0u;
        if (lvl) indr |= bit;
    }
    return indr;
}

void ch32v307_gpio_update_exti(ch32v307_device_t *hw, unsigned p) {
    uint32_t cur = ch32v307_gpio_read_indr(hw, p);
    uint32_t diff = cur ^ hw->gpio[p].prev_indr;
    hw->gpio[p].prev_indr = cur;
    for (unsigned line = 0u; line < 16u; ++line) {
        uint32_t bit = 1u << line;
        if (!(diff & bit)) continue;
        unsigned sel = (hw->afio_exticr[line >> 2] >> ((line & 3u) * 4u)) & 0xFu;
        if (sel != p) continue;
        int rise = (cur & bit) != 0u;
        if ((rise && (hw->exti_rtenr & bit)) || (!rise && (hw->exti_ftenr & bit))) {
            if (hw->exti_evenr & bit) riscv_qingke_signal_event(hw->cpu);
            if (hw->exti_intenr & bit) {
                hw->exti_intfr |= bit;
                uint32_t irq = (line < 5u) ? (CH32V307_IRQ_EXTI0 + line) : (line < 10u) ? 39u : 56u;
                ch307_irq(hw, irq, 1);
            }
        }
    }
}

static void ch307_dma_step_one(ch32v307_device_t *hw, ch32v307_dma_ch_t *c, uint32_t *intfr, unsigned ch, uint32_t base_irq) {
    if (!hw->machine || !(c->cfgr & 1u) || !c->cntr) return;
    const emu_bus_t *bus = &hw->machine->bus;
    unsigned ps = 1u << ((c->cfgr >> 8) & 3u), ms = 1u << ((c->cfgr >> 10) & 3u);
    if (ps > 4u) ps = 4u;
    if (ms > 4u) ms = 4u;
    int m2p = (c->cfgr & (1u << 4)) != 0u, pinc = (c->cfgr & (1u << 6)) != 0u, minc = (c->cfgr & (1u << 7)) != 0u;
    uint64_t val = 0u;
    emu_result_t r1 = bus->access(bus->context, 0u, EMU_READ, m2p ? c->maddr : c->paddr, m2p ? ms : ps, &val);
    emu_result_t r2 = (r1 == EMU_OK) ? bus->access(bus->context, 0u, EMU_WRITE, m2p ? c->paddr : c->maddr, m2p ? ps : ms, &val) : r1;
    if (r1 != EMU_OK || r2 != EMU_OK) return;
    if (pinc) c->paddr += ps;
    if (minc) c->maddr += ms;
    c->cntr--;
    if (c->cntr == 0u) {
        *intfr |= (3u << ((ch & 7u) * 4u));
        if (c->cfgr & 2u) ch307_irq(hw, base_irq + ch, 1);
        if (c->cfgr & (1u << 5)) c->cntr = c->reload_cntr;
    }
}

static void ch307_dma_exec(ch32v307_device_t *hw, ch32v307_dma_ch_t *c, uint32_t *intfr, unsigned ch, uint32_t base_irq) {
    if (!hw->machine || !(c->cfgr & 1u) || !c->cntr) return;
    const emu_bus_t *bus = &hw->machine->bus;
    unsigned ps = 1u << ((c->cfgr >> 8) & 3u), ms = 1u << ((c->cfgr >> 10) & 3u);
    if (ps > 4u) ps = 4u;
    if (ms > 4u) ms = 4u;
    int m2p = (c->cfgr & (1u << 4)) != 0u, pinc = (c->cfgr & (1u << 6)) != 0u, minc = (c->cfgr & (1u << 7)) != 0u;
    while (c->cntr > 0u) {
        uint64_t val = 0u;
        emu_result_t r1 = bus->access(bus->context, 0u, EMU_READ, m2p ? c->maddr : c->paddr, m2p ? ms : ps, &val);
        emu_result_t r2 = (r1 == EMU_OK) ? bus->access(bus->context, 0u, EMU_WRITE, m2p ? c->paddr : c->maddr, m2p ? ps : ms, &val) : r1;
        if (r1 != EMU_OK || r2 != EMU_OK) break;
        if (pinc) c->paddr += ps;
        if (minc) c->maddr += ms;
        c->cntr--;
    }
    *intfr |= (3u << ((ch & 7u) * 4u));
    if (c->cfgr & 2u) ch307_irq(hw, base_irq + ch, 1);
}

static emu_result_t ch307_access_flash(ch32v307_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    uint32_t off = (addr >= CH32V307_FLASH_BASE) ? (addr - CH32V307_FLASH_BASE) : addr;
    if (addr < hw->flash_size && hw->boot_mode == EMU_CH32V003_BOOT_SYSTEM) {
        if (!hw->boot_rom_loaded) {
            hw->boot_rom_missing = 1u;
            return EMU_FAULT;
        }
        if (op == EMU_WRITE || off + width > CH32V307_BOOT_ROM_SIZE) return EMU_FAULT;
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->boot_rom[off + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }
    if (off + width > hw->flash_size) return EMU_FAULT;
    if (op != EMU_WRITE) {
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->flash[off + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }
    if (hw->flash_ctlr & (1u << 7)) return EMU_FAULT;
    if (hw->flash_ctlr & 1u) {
        for (unsigned i = 0u; i < width; ++i) hw->flash[off + i] &= (uint8_t)(*value >> (8u * i));
        hw->flash_statr |= (1u << 5);
        return EMU_OK;
    }
    return EMU_FAULT;
}

static emu_result_t ch307_access_sysinfo(ch32v307_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    if (addr >= CH32V307_BOOT_ROM_BASE && addr < CH32V307_BOOT_ROM_BASE + CH32V307_BOOT_ROM_SIZE) {
        if (!hw->boot_rom_loaded) {
            hw->boot_rom_missing = 1u;
            return EMU_FAULT;
        }
        if (op == EMU_WRITE) return EMU_FAULT;
        uint32_t off = addr - CH32V307_BOOT_ROM_BASE;
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->boot_rom[off + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }
    if (addr >= CH32V307_OPT_BASE && addr < CH32V307_OPT_BASE + CH32V307_OPT_SIZE) {
        uint32_t off = addr - CH32V307_OPT_BASE;
        if (op != EMU_WRITE) {
            uint64_t v = 0u;
            for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->opt_bytes[off + i] << (8u * i);
            *value = v;
            return EMU_OK;
        }
        return EMU_FAULT;
    }
    if (op == EMU_WRITE) return EMU_FAULT;
    uint32_t v = 0u;
    switch (addr & ~3u) {
        case 0x1FFFF704u: v = hw->variant ? 0x2080053cu : 0x30700518u; break; /* CHIPID */
        case 0x1FFFF7E0u: v = hw->flash_size >> 10; break;
        case 0x1FFFF7E8u: v = hw->uid[0]; break;
        case 0x1FFFF7ECu: v = hw->uid[1]; break;
        case 0x1FFFF7F0u: v = hw->uid[2]; break;
        default: return EMU_FAULT;
    }
    *value = ch307_pack(v, addr, width);
    return EMU_OK;
}

static int ch307_tim_index(uint32_t base) {
    switch (base) {
        case 0x40012C00u: return 0; /* TIM1 */
        case 0x40000000u: return 1; /* TIM2 */
        case 0x40000400u: return 2; /* TIM3 */
        case 0x40000800u: return 3; /* TIM4 */
        case 0x40000C00u: return 4; /* TIM5 */
        case 0x40001000u: return 5; /* TIM6 */
        case 0x40001400u: return 6; /* TIM7 */
        case 0x40013400u: return 7; /* TIM8 */
        case 0x40014C00u: return 8; /* TIM9 */
        case 0x40015000u: return 9; /* TIM10 */
        default: return -1;
    }
}

static int ch307_uart_index(uint32_t base) {
    switch (base) {
        case 0x40013800u: return 0; /* USART1 */
        case 0x40004400u: return 1; /* USART2 */
        case 0x40004800u: return 2; /* USART3 */
        case 0x40004C00u: return 3; /* UART4 */
        case 0x40005000u: return 4; /* UART5 */
        case 0x40015400u: return 5; /* UART6 */
        case 0x40015800u: return 6; /* UART7 */
        case 0x40015C00u: return 7; /* UART8 */
        default: return -1;
    }
}

static emu_result_t ch307_access_periph(ch32v307_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    uint32_t base = addr & 0xFFFFFC00u;
    uint32_t off = addr & 0x000003FFu;
    uint32_t reg = off & ~3u;

    /* TIM1..TIM10 */
    int tidx = ch307_tim_index(base);
    if (tidx >= 0) {
        ch32v307_tim_t *t = &hw->tim[tidx];
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = t->ctlr1; break;
                case 0x04u: v = t->ctlr2; break;
                case 0x08u: v = t->smcfgr; break;
                case 0x0Cu: v = t->dmaintenr; break;
                case 0x10u: v = t->intfr; break;
                case 0x18u: v = t->chctlr1; break;
                case 0x1Cu: v = t->chctlr2; break;
                case 0x20u: v = t->ccer; break;
                case 0x24u: v = t->cnt & 0xFFFFu; break;
                case 0x28u: v = t->psc & 0xFFFFu; break;
                case 0x2Cu: v = t->atrlr & 0xFFFFu; break;
                case 0x30u: v = t->rptcr & 0xFFu; break;
                case 0x34u:
                case 0x38u:
                case 0x3Cu:
                case 0x40u: v = t->ccr[(reg - 0x34u) >> 2] & 0xFFFFu; break;
                case 0x44u: v = t->bdtr; break;
                default: v = 0u; break;
            }
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u: t->ctlr1 = wv & 0x03FFu; break;
            case 0x04u: t->ctlr2 = wv & 0xFFFFu; break;
            case 0x08u: t->smcfgr = wv & 0xFFFFu; break;
            case 0x0Cu: t->dmaintenr = wv & 0x7FFFu; break;
            case 0x10u: t->intfr &= wv; break;
            case 0x14u:
                if (wv & 1u) {
                    t->cnt = 0u;
                    t->psc_acc = 0u;
                }
                break;
            case 0x18u: t->chctlr1 = wv & 0xFFFFu; break;
            case 0x1Cu: t->chctlr2 = wv & 0xFFFFu; break;
            case 0x20u: t->ccer = wv & 0xFFFFu; break;
            case 0x24u: t->cnt = wv & 0xFFFFu; break;
            case 0x28u: t->psc = wv & 0xFFFFu; break;
            case 0x2Cu: t->atrlr = wv & 0xFFFFu; break;
            case 0x30u: t->rptcr = wv & 0xFFu; break;
            case 0x34u:
            case 0x38u:
            case 0x3Cu:
            case 0x40u: t->ccr[(reg - 0x34u) >> 2] = wv & 0xFFFFu; break;
            case 0x44u: t->bdtr = wv & 0xFFFFu; break;
            default: break;
        }
        return EMU_OK;
    }

    /* USART1..3 + UART4..8 */
    int uidx = ch307_uart_index(base);
    if (uidx >= 0) {
        ch32v307_uart_t *u = &hw->uart[uidx];
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u)
                v = u->statr;
            else if (reg == 0x04u) {
                v = u->rx_dr;
                u->statr &= ~(1u << 5);
                if (u->rx_count > 0u) {
                    u->rx_dr = u->rx_fifo[u->rx_tail];
                    u->rx_tail = (u->rx_tail + 1u) % CH32V307_FIFO_SIZE;
                    u->rx_count--;
                    u->statr |= (1u << 5);
                }
            } else if (reg == 0x08u)
                v = u->brr;
            else if (reg == 0x0Cu)
                v = u->ctlr1;
            else if (reg == 0x10u)
                v = u->ctlr2;
            else if (reg == 0x14u)
                v = u->ctlr3;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            u->statr &= (wv | 0xFF9Fu);
        else if (reg == 0x04u) {
            if (u->tx_count < CH32V307_FIFO_SIZE) {
                u->tx_fifo[u->tx_head] = (uint8_t)(wv & 0xFFu);
                u->tx_head = (u->tx_head + 1u) % CH32V307_FIFO_SIZE;
                u->tx_count++;
            }
            u->statr |= 0xC0u;
        } else if (reg == 0x08u)
            u->brr = wv & 0xFFFFu;
        else if (reg == 0x0Cu)
            u->ctlr1 = wv & 0x3FFFu;
        else if (reg == 0x10u)
            u->ctlr2 = wv & 0x7FFFu;
        else if (reg == 0x14u)
            u->ctlr3 = wv & 0x07FFu;
        return EMU_OK;
    }

    /* GPIOA..E (0x40010800..0x40011800) */
    if (base >= 0x40010800u && base <= 0x40011800u) {
        unsigned p = (base - 0x40010800u) >> 10;
        ch32v307_gpio_t *g = &hw->gpio[p];
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? g->cfglr
                         : (reg == 0x04u) ? g->cfghr
                         : (reg == 0x08u) ? ch32v307_gpio_read_indr(hw, p)
                         : (reg == 0x0Cu) ? (g->outdr & 0xFFFFu)
                                          : g->lckr;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            if (g->lckr & 0x10000u) {
                uint32_t lmask = 0u;
                for (unsigned k = 0u; k < 8u; ++k) if (g->lckr & (1u << k)) lmask |= (0xFu << (k * 4u));
                g->cfglr = (g->cfglr & lmask) | (wv & ~lmask);
            } else {
                g->cfglr = wv;
            }
        } else if (reg == 0x04u) {
            if (g->lckr & 0x10000u) {
                uint32_t lmask = 0u;
                for (unsigned k = 0u; k < 8u; ++k) if (g->lckr & (1u << (k + 8u))) lmask |= (0xFu << (k * 4u));
                g->cfghr = (g->cfghr & lmask) | (wv & ~lmask);
            } else {
                g->cfghr = wv;
            }
        } else if (reg == 0x0Cu)
            g->outdr = wv & 0xFFFFu;
        else if (reg == 0x10u)
            g->outdr = (g->outdr & ~((wv >> 16) & 0xFFFFu)) | (wv & 0xFFFFu);
        else if (reg == 0x14u)
            g->outdr &= ~(wv & 0xFFFFu);
        else if (reg == 0x18u) {
            if (!(g->lckr & 0x10000u)) g->lckr = wv & 0x1FFFFu;
        }
        ch32v307_gpio_update_exti(hw, p);
        return EMU_OK;
    }

    /* AFIO (0x40010000) & EXTI (0x40010400) */
    if (base == 0x40010000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x04u)                  ? hw->afio_pcfr1
                         : (reg >= 0x08u && reg < 0x18u) ? hw->afio_exticr[(reg - 0x08u) >> 2]
                         : (reg == 0x1Cu)                ? hw->afio_pcfr2
                                                         : 0u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x04u)
            hw->afio_pcfr1 = wv;
        else if (reg >= 0x08u && reg < 0x18u)
            hw->afio_exticr[(reg - 0x08u) >> 2] = wv;
        else if (reg == 0x1Cu)
            hw->afio_pcfr2 = wv;
        return EMU_OK;
    }
    if (base == 0x40010400u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? hw->exti_intenr
                         : (reg == 0x04u) ? hw->exti_evenr
                         : (reg == 0x08u) ? hw->exti_rtenr
                         : (reg == 0x0Cu) ? hw->exti_ftenr
                         : (reg == 0x14u) ? hw->exti_intfr
                                          : 0u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->exti_intenr = wv;
        else if (reg == 0x04u)
            hw->exti_evenr = wv;
        else if (reg == 0x08u)
            hw->exti_rtenr = wv;
        else if (reg == 0x0Cu)
            hw->exti_ftenr = wv;
        else if (reg == 0x10u) {
            hw->exti_intfr |= wv;
            uint32_t active = wv & hw->exti_intenr;
            for (unsigned line = 0u; line < 16u; ++line) {
                if (active & (1u << line)) {
                    uint32_t irq = (line < 5u) ? (CH32V307_IRQ_EXTI0 + line) : (line < 10u) ? 39u : 56u;
                    ch307_irq(hw, irq, 1);
                }
            }
        } else if (reg == 0x14u)
            hw->exti_intfr &= ~wv;
        return EMU_OK;
    }

    /* ADC1 (0x40012400) & ADC2 (0x40012800) */
    if (base == 0x40012400u || base == 0x40012800u) {
        ch32v307_adc_t *a = &hw->adc[base == 0x40012800u ? 1u : 0u];
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)                   ? a->statr
                         : (reg == 0x04u)                 ? a->ctlr1
                         : (reg == 0x08u)                 ? a->ctlr2
                         : (reg >= 0x2Cu && reg <= 0x34u) ? a->rsqr[(reg - 0x2Cu) >> 2]
                         : (reg == 0x4Cu)                 ? a->rdatar
                                                          : 0u;
            if (reg == 0x4Cu) a->statr &= ~2u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            a->statr &= wv;
        else if (reg == 0x04u)
            a->ctlr1 = wv;
        else if (reg == 0x08u) {
            a->ctlr2 = wv & ~((1u << 2) | (1u << 3) | (1u << 22));
            if (wv & (1u << 22)) {
                unsigned ch = a->rsqr[2] & 0x1Fu;
                uint32_t mv = ch < 18u ? a->ch_mv[ch] : 0u;
                if (ch < 8u && mv == 0u) {
                    uint32_t cfg = (hw->gpio[0].cfglr >> (ch * 4u)) & 0xFu;
                    if ((cfg & 3u) != 0u || (hw->gpio[0].ext_mask & (1u << ch))) {
                        mv = (ch32v307_gpio_read_indr(hw, 0u) & (1u << ch)) ? 3300u : 0u;
                    }
                }
                if (mv > 3300u) mv = 3300u;
                uint32_t raw12 = (mv * 4095u + 1650u) / 3300u;
                a->rdatar = (a->ctlr2 & (1u << 11)) ? (raw12 << 4) : raw12;
                a->statr |= 2u;
                if (a->ctlr1 & (1u << 5)) ch307_irq(hw, CH32V307_IRQ_ADC1_2, 1);
                if (base == 0x40012400u && (a->ctlr2 & (1u << 8)) && (hw->dma1[0].cfgr & 1u)) {
                    ch307_dma_step_one(hw, &hw->dma1[0], &hw->dma1_intfr, 0u, CH32V307_IRQ_DMA1_CH1);
                }
            }
        } else if (reg >= 0x2Cu && reg <= 0x34u)
            a->rsqr[(reg - 0x2Cu) >> 2] = wv;
        return EMU_OK;
    }

    /* DAC (0x40007400) */
    if (base == 0x40007400u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u) ? hw->dac_ctlr : (reg == 0x2Cu) ? hw->dac_dor[0] : (reg == 0x30u) ? hw->dac_dor[1] : 0u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->dac_ctlr = wv;
        else if (reg == 0x08u) {
            hw->dac_dhr[0] = wv & 0xFFFu;
            hw->dac_dor[0] = hw->dac_dhr[0];
        } else if (reg == 0x14u) {
            hw->dac_dhr[1] = wv & 0xFFFu;
            hw->dac_dor[1] = hw->dac_dhr[1];
        } else if (reg == 0x20u) {
            hw->dac_dor[0] = wv & 0xFFFu;
            hw->dac_dor[1] = (wv >> 16) & 0xFFFu;
        }
        return EMU_OK;
    }

    /* DMA1 (0x40020000) & DMA2 (0x40020400) */
    if (base == 0x40020000u || base == 0x40020400u) {
        int is2 = (base == 0x40020400u);
        uint32_t *intfr = is2 ? &hw->dma2_intfr : &hw->dma1_intfr;
        ch32v307_dma_ch_t *chs = is2 ? hw->dma2 : hw->dma1;
        unsigned nch = is2 ? 11u : 7u;
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u)
                v = *intfr;
            else if (reg >= 0x08u && reg < 0x08u + nch * 0x14u) {
                unsigned c = (reg - 0x08u) / 0x14u, co = (reg - 0x08u) % 0x14u;
                v = (co == 0u) ? chs[c].cfgr : (co == 4u) ? chs[c].cntr : (co == 8u) ? chs[c].paddr : chs[c].maddr;
            }
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x04u)
            *intfr &= ~wv;
        else if (reg >= 0x08u && reg < 0x08u + nch * 0x14u) {
            unsigned c = (reg - 0x08u) / 0x14u, co = (reg - 0x08u) % 0x14u;
            if (co == 0u) {
                chs[c].cfgr = wv;
                if ((wv & 1u) && (wv & (1u << 14)))
                    ch307_dma_exec(hw, &chs[c], intfr, c, is2 ? CH32V307_IRQ_DMA2_CH1 : CH32V307_IRQ_DMA1_CH1);
            } else if (co == 4u) {
                chs[c].cntr = wv & 0xFFFFu;
                chs[c].reload_cntr = wv & 0xFFFFu;
            } else if (co == 8u)
                chs[c].paddr = wv;
            else if (co == 12u)
                chs[c].maddr = wv;
        }
        return EMU_OK;
    }

    /* RCC (0x40021000) */
    if (base == 0x40021000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? hw->rcc_ctlr
                         : (reg == 0x04u) ? hw->rcc_cfgr0
                         : (reg == 0x08u) ? hw->rcc_intr
                         : (reg == 0x14u) ? hw->rcc_ahbpcenr
                         : (reg == 0x18u) ? hw->rcc_apb2pcenr
                         : (reg == 0x1Cu) ? hw->rcc_apb1pcenr
                         : (reg == 0x20u) ? hw->rcc_bdctlr
                         : (reg == 0x24u) ? hw->rcc_rstsckr
                         : (reg == 0x2Cu) ? hw->rcc_cfgr2
                                          : 0u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            hw->rcc_ctlr = wv;
            if (wv & 1u) hw->rcc_ctlr |= 2u;
            if (wv & (1u << 16)) hw->rcc_ctlr |= (1u << 17);
            if (wv & (1u << 24)) hw->rcc_ctlr |= (1u << 25);
        } else if (reg == 0x04u)
            hw->rcc_cfgr0 = (wv & ~(3u << 2)) | ((wv & 3u) << 2);
        else if (reg == 0x0Cu) { /* APB2PRSTR */
            if (wv & (1u << 0)) { hw->afio_pcfr1 = 0u; hw->afio_pcfr2 = 0u; memset(hw->afio_exticr, 0, sizeof(hw->afio_exticr)); }
            if (wv & (1u << 11)) { memset(&hw->tim[0], 0, sizeof(hw->tim[0])); hw->tim[0].atrlr = 0xFFFFu; }
            if (wv & (1u << 12)) { hw->spi_ctlr1[0] = 0u; hw->spi_statr[0] = 2u; hw->spi_tcrcr[0] = 0u; hw->spi_rcrcr[0] = 0u; }
            if (wv & (1u << 14)) { memset(&hw->uart[0], 0, sizeof(hw->uart[0])); hw->uart[0].statr = 0x00C0u; }
        } else if (reg == 0x10u) { /* APB1PRSTR */
            for (unsigned k = 0u; k < 4u; ++k) {
                if (wv & (1u << k)) { memset(&hw->tim[k + 1u], 0, sizeof(hw->tim[k + 1u])); hw->tim[k + 1u].atrlr = 0xFFFFu; }
            }
            if (wv & (1u << 14)) { hw->spi_ctlr1[1] = 0u; hw->spi_statr[1] = 2u; hw->spi_tcrcr[1] = 0u; hw->spi_rcrcr[1] = 0u; }
            for (unsigned k = 0u; k < 3u; ++k) {
                if (wv & (1u << (17u + k))) { memset(&hw->uart[k + 1u], 0, sizeof(hw->uart[k + 1u])); hw->uart[k + 1u].statr = 0x00C0u; }
            }
            if (wv & (1u << 23)) { hw->usbd_cntr = 0x0003u; hw->usbd_istr = 0u; }
            if (wv & (1u << 25)) { hw->can_ctlr[0] = 0u; hw->can_statr[0] = 0u; hw->can_rfifo0[0] = 0u; hw->can_intenr[0] = 0u; }
        } else if (reg == 0x14u)
            hw->rcc_ahbpcenr = wv;
        else if (reg == 0x18u)
            hw->rcc_apb2pcenr = wv;
        else if (reg == 0x1Cu)
            hw->rcc_apb1pcenr = wv;
        else if (reg == 0x20u)
            hw->rcc_bdctlr = wv;
        else if (reg == 0x24u) {
            if (wv & 1u) hw->rcc_rstsckr |= 3u;
            else hw->rcc_rstsckr &= ~3u;
            if (wv & (1u << 24)) hw->rcc_rstsckr &= ~0xFE000000u;
        } else if (reg == 0x2Cu)
            hw->rcc_cfgr2 = wv;
        return EMU_OK;
    }

    /* FLASH controller (0x40022000) */
    if (base == 0x40022000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? hw->flash_actlr
                         : (reg == 0x0Cu) ? hw->flash_statr
                         : (reg == 0x10u) ? hw->flash_ctlr
                         : (reg == 0x14u) ? hw->flash_addr
                         : (reg == 0x1Cu) ? ((uint32_t)hw->opt_bytes[2] << 2)
                         : (reg == 0x20u) ? 0xFFFFFFFFu
                                          : 0u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            hw->flash_actlr = wv & 7u;
            if (hw->cpu) hw->cpu->qk_flash_ws = wv & 3u;
        } else if (reg == 0x04u) {
            if (wv == 0x45670123u)
                hw->flash_key_state = 1u;
            else if (hw->flash_key_state == 1u && wv == 0xCDEF89ABu) {
                hw->flash_ctlr &= ~(1u << 7);
                hw->flash_key_state = 0u;
            } else
                hw->flash_key_state = 0u;
        } else if (reg == 0x0Cu)
            hw->flash_statr &= ~wv;
        else if (reg == 0x10u) {
            if (wv & (1u << 7)) hw->flash_ctlr |= (1u << 7);
            hw->flash_ctlr = (hw->flash_ctlr & (1u << 7)) | (wv & ~(1u << 7));
            if ((wv & (1u << 6)) && (hw->flash_ctlr & 2u) && !(hw->flash_ctlr & (1u << 7))) {
                uint32_t poff = (hw->flash_addr >= CH32V307_FLASH_BASE ? hw->flash_addr - CH32V307_FLASH_BASE : hw->flash_addr) & ~0xFFFu;
                if (poff + 4096u <= hw->flash_size) memset(hw->flash + poff, 0xFF, 4096u);
                hw->flash_statr |= (1u << 5);
            }
        } else if (reg == 0x14u)
            hw->flash_addr = wv;
        return EMU_OK;
    }

    /* CRC (0x40023000) */
    if (base == 0x40023000u) {
        if (op == EMU_READ) {
            *value = ch307_pack(reg == 0x00u ? hw->crc_dr : reg == 0x04u ? hw->crc_idr : 0u, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->crc_dr = ch307_crc32_word(hw->crc_dr, wv);
        else if (reg == 0x04u)
            hw->crc_idr = wv & 0xFFu;
        else if (reg == 0x08u && (wv & 1u))
            hw->crc_dr = 0xFFFFFFFFu;
        return EMU_OK;
    }

    /* CAN1 (0x40006400) & CAN2 (0x40006800) */
    if (base == 0x40006400u || base == 0x40006800u) {
        unsigned c = (base == 0x40006800u) ? 1u : 0u;
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)    ? hw->can_ctlr[c]
                         : (reg == 0x04u)  ? hw->can_statr[c]
                         : (reg == 0x08u)  ? (hw->can_tstatr[c] | (7u << 26))
                         : (reg == 0x0Cu)  ? hw->can_rfifo0[c]
                         : (reg == 0x14u)  ? hw->can_intenr[c]
                         : (reg == 0x1Cu)  ? hw->can_btimr[c]
                         : (reg == 0x1B0u) ? hw->can_rxmir[c]
                         : (reg == 0x1B4u) ? hw->can_rxmdtr[c]
                         : (reg == 0x1B8u) ? hw->can_rxmdlr[c]
                         : (reg == 0x1BCu) ? hw->can_rxmdhr[c]
                                           : 0u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            hw->can_ctlr[c] = wv;
            hw->can_statr[c] = (wv & 1u) ? 1u : 0u;
        } else if (reg == 0x0Cu && (wv & (1u << 5))) {
            hw->can_rfifo0[c] &= ~3u;
            if (c == 0u) ch307_irq(hw, 36u, 0);
        } else if (reg == 0x14u) {
            hw->can_intenr[c] = wv;
        } else if (reg == 0x1Cu) {
            hw->can_btimr[c] = wv;
        } else if (reg == 0x180u) {
            hw->can_txmir[c] = wv;
            if (wv & 1u) { /* TXRQ -> loopback copy to RX FIFO 0 */
                hw->can_rxmir[c] = wv & ~1u;
                hw->can_rxmdtr[c] = hw->can_txmdtr[c];
                hw->can_rxmdlr[c] = hw->can_txmdlr[c];
                hw->can_rxmdhr[c] = hw->can_txmdhr[c];
                hw->can_rfifo0[c] = 1u;
                hw->can_tstatr[c] |= 3u;
                if (c == 0u && (hw->can_intenr[0] & (1u << 1))) ch307_irq(hw, 36u, 1);
            }
        } else if (reg == 0x184u)
            hw->can_txmdtr[c] = wv;
        else if (reg == 0x188u)
            hw->can_txmdlr[c] = wv;
        else if (reg == 0x18Cu)
            hw->can_txmdhr[c] = wv;
        return EMU_OK;
    }

    /* SPI1 (0x40013000), SPI2 (0x40003800), SPI3 (0x40003C00) */
    if (base == 0x40013000u || base == 0x40003800u || base == 0x40003C00u) {
        unsigned s = (base == 0x40013000u) ? 0u : (base == 0x40003800u) ? 1u : 2u;
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? hw->spi_ctlr1[s]
                         : (reg == 0x04u) ? hw->spi_ctlr2[s]
                         : (reg == 0x08u) ? (hw->spi_statr[s] | 2u) /* TXE=1 when idle */
                         : (reg == 0x0Cu) ? hw->spi_dr[s]
                         : (reg == 0x10u) ? hw->spi_crcpr[s]
                         : (reg == 0x14u) ? hw->spi_rcrcr[s]
                         : (reg == 0x18u) ? hw->spi_tcrcr[s]
                         : (reg == 0x1Cu) ? hw->spi_i2scfgr[s]
                                          : 0u;
            if (reg == 0x0Cu) hw->spi_statr[s] &= ~1u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            if (!(wv & (1u << 13)) || !(wv & (1u << 6))) {
                hw->spi_tcrcr[s] = 0u;
                hw->spi_rcrcr[s] = 0u;
            }
            hw->spi_ctlr1[s] = wv;
        } else if (reg == 0x04u)
            hw->spi_ctlr2[s] = wv;
        else if (reg == 0x0Cu) {
            unsigned bits = (hw->spi_ctlr1[s] & (1u << 11)) ? 16u : 8u;
            uint32_t mask = (bits == 16u) ? 0xFFFFu : 0xFFu;
            hw->spi_dr[s] = wv & mask;
            hw->spi_statr[s] |= 3u; /* TXE | RXNE */
            if (hw->spi_ctlr1[s] & (1u << 13)) {
                uint32_t poly = hw->spi_crcpr[s] ? hw->spi_crcpr[s] : 0x0007u;
                uint32_t crc = hw->spi_tcrcr[s] & mask;
                uint32_t data = wv & mask;
                for (unsigned b = 0u; b < bits; ++b) {
                    uint32_t msb = ((crc ^ data) >> (bits - 1u)) & 1u;
                    crc = (crc << 1) & mask;
                    data = (data << 1) & mask;
                    if (msb) crc ^= (poly & mask);
                }
                hw->spi_tcrcr[s] = crc;
                hw->spi_rcrcr[s] = crc;
            }
        } else if (reg == 0x10u)
            hw->spi_crcpr[s] = wv & 0xFFFFu;
        else if (reg == 0x1Cu)
            hw->spi_i2scfgr[s] = wv;
        return EMU_OK;
    }

    /* I2C1 (0x40005400) & I2C2 (0x40005800) */
    if (base == 0x40005400u || base == 0x40005800u) {
        unsigned i = (base == 0x40005800u) ? 1u : 0u;
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? hw->i2c_ctlr1[i]
                         : (reg == 0x04u) ? hw->i2c_ctlr2[i]
                         : (reg == 0x08u) ? hw->i2c_oaddr1[i]
                         : (reg == 0x0Cu) ? hw->i2c_oaddr2[i]
                         : (reg == 0x10u) ? hw->i2c_dr[i]
                         : (reg == 0x14u) ? hw->i2c_star1[i]
                         : (reg == 0x18u) ? hw->i2c_star2[i]
                         : (reg == 0x1Cu) ? hw->i2c_ckcfgr[i]
                         : (reg == 0x20u) ? hw->i2c_rtr[i]
                                          : 0u;
            if (reg == 0x14u) hw->i2c_sr1_read[i] = 1u;
            else if (reg == 0x18u && hw->i2c_sr1_read[i]) {
                hw->i2c_star1[i] &= ~(1u << 1); /* Reading STAR1 then STAR2 clears ADDR */
                hw->i2c_sr1_read[i] = 0u;
            } else if (reg == 0x10u) {
                hw->i2c_star1[i] &= ~(1u << 6); /* Reading DATAR clears RXNE */
            }
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            if (wv & (1u << 15)) {
                hw->i2c_ctlr1[i] = 0u;
                hw->i2c_star1[i] = 0u;
                hw->i2c_star2[i] = 0u;
                hw->i2c_sr1_read[i] = 0u;
                return EMU_OK;
            }
            hw->i2c_ctlr1[i] = wv & ~(3u << 8);
            if ((wv & (1u << 8)) && (wv & 1u)) { /* START */
                hw->i2c_star1[i] |= 1u;         /* SB */
                hw->i2c_star2[i] |= 3u;         /* MSL | BUSY */
            }
            if (wv & (1u << 9)) { /* STOP */
                hw->i2c_star1[i] &= ~0xFFu;
                hw->i2c_star2[i] &= ~7u;
            }
        } else if (reg == 0x04u)
            hw->i2c_ctlr2[i] = wv;
        else if (reg == 0x08u)
            hw->i2c_oaddr1[i] = wv;
        else if (reg == 0x0Cu)
            hw->i2c_oaddr2[i] = wv;
        else if (reg == 0x10u) {
            hw->i2c_dr[i] = wv & 0xFFu;
            if (hw->i2c_star1[i] & 1u) {
                /* Address phase: clear SB, set ADDR, set TRA for write */
                hw->i2c_star1[i] = (hw->i2c_star1[i] & ~1u) | (1u << 1) | 0x80u;
                if (!(wv & 1u)) hw->i2c_star2[i] |= (1u << 2);
                else hw->i2c_star2[i] &= ~(1u << 2);
            } else {
                hw->i2c_star1[i] |= 0x84u; /* TXE | BTF */
            }
        } else if (reg == 0x14u) {
            hw->i2c_star1[i] &= (wv | 0xFFu); /* clear error flags written as 0 */
        } else if (reg == 0x1Cu)
            hw->i2c_ckcfgr[i] = wv;
        else if (reg == 0x20u)
            hw->i2c_rtr[i] = wv;
        return EMU_OK;
    }

    /* RTC (0x40002800), WWDG (0x40002C00), IWDG (0x40003000), BKP (0x40006C00), PWR (0x40007000) */
    if (base == 0x40002800u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x04u)   ? (hw->rtc_ctlrl | (1u << 3) | (1u << 5))
                         : (reg == 0x08u) ? (hw->rtc_prl >> 16)
                         : (reg == 0x0Cu) ? (hw->rtc_prl & 0xFFFFu)
                         : (reg == 0x18u) ? (hw->rtc_cnt >> 16)
                         : (reg == 0x1Cu) ? (hw->rtc_cnt & 0xFFFFu)
                                          : 0u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x04u)
            hw->rtc_ctlrl = wv;
        else if (reg == 0x08u)
            hw->rtc_prl = (hw->rtc_prl & 0xFFFFu) | ((wv & 0xFu) << 16);
        else if (reg == 0x0Cu)
            hw->rtc_prl = (hw->rtc_prl & 0xF0000u) | (wv & 0xFFFFu);
        else if (reg == 0x18u)
            hw->rtc_cnt = (hw->rtc_cnt & 0xFFFFu) | ((wv & 0xFFFFu) << 16);
        else if (reg == 0x1Cu)
            hw->rtc_cnt = (hw->rtc_cnt & 0xFFFF0000u) | (wv & 0xFFFFu);
        return EMU_OK;
    }
    if (base == 0x40002C00u) { /* WWDG */
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u) ? hw->wwdg_ctlr
                         : (reg == 0x04u) ? hw->wwdg_cfgr
                         : (reg == 0x08u) ? hw->wwdg_statr
                                          : 0u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            uint32_t was_active = hw->wwdg_ctlr & 0x80u;
            uint32_t cur_t = hw->wwdg_ctlr & 0x7Fu;
            uint32_t win = hw->wwdg_cfgr & 0x7Fu;
            hw->wwdg_ctlr = (hw->wwdg_ctlr & 0x80u) | (wv & 0xFFu);
            if ((was_active && cur_t > win) || !(wv & 0x40u)) {
                ch32v307_device_reset(hw, 1u << 30); /* WWDGRSTF */
                if (hw->cpu) { hw->cpu->pc = 0u; hw->cpu->mstatus = 0u; }
            }
        } else if (reg == 0x04u) {
            hw->wwdg_cfgr = wv & 0x3FFu;
        } else if (reg == 0x08u) {
            if (!(wv & 1u)) hw->wwdg_statr &= ~1u;
        }
        return EMU_OK;
    }
    if (base == 0x40003000u) { /* IWDG */
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x04u) ? hw->iwdg_pscr
                         : (reg == 0x08u) ? hw->iwdg_rldr
                                          : 0u;
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value & 0xFFFFu;
        if (reg == 0x00u) {
            if (wv == 0x5555u) hw->iwdg_unlocked = 1u;
            else if (wv == 0xAAAAu) hw->iwdg_cnt = hw->iwdg_rldr;
            else if (wv == 0xCCCCu) {
                hw->iwdg_running = 1u;
                hw->iwdg_cnt = hw->iwdg_rldr;
            } else {
                hw->iwdg_unlocked = 0u;
            }
        } else if (reg == 0x04u && hw->iwdg_unlocked) {
            hw->iwdg_pscr = wv & 7u;
        } else if (reg == 0x08u && hw->iwdg_unlocked) {
            hw->iwdg_rldr = wv & 0xFFFu;
        }
        return EMU_OK;
    }
    if (base == 0x40006C00u || base == 0x40007000u) {
        if (base == 0x40006C00u) {
            unsigned idx = (reg >= 0x04u && reg < 0xACu) ? ((reg - 0x04u) >> 2) : 42u;
            if (op == EMU_READ)
                *value = ch307_pack(idx < 42u ? hw->bkp_data[idx] : 0u, off, width);
            else if (idx < 42u)
                hw->bkp_data[idx] = (uint32_t)*value & 0xFFFFu;
            return EMU_OK;
        }
        if (op == EMU_READ)
            *value = ch307_pack(base == 0x40007000u ? hw->pwr_ctlr : 0u, off, width);
        else if (base == 0x40007000u && reg == 0x00u)
            hw->pwr_ctlr = (uint32_t)*value;
        return EMU_OK;
    }

    /* SDIO (0x40018000), USBHS (0x40023400), ETH (0x40028000..0x400293FF) */
    if (base == 0x40018000u) {
        if (op == EMU_READ)
            *value = ch307_pack(reg == 0x00u   ? hw->sdio_power
                                : reg == 0x04u ? hw->sdio_clkcr
                                : reg == 0x34u ? hw->sdio_sta
                                               : 0u,
                                off, width);
        else if (reg == 0x00u)
            hw->sdio_power = (uint32_t)*value;
        else if (reg == 0x04u)
            hw->sdio_clkcr = (uint32_t)*value;
        else if (reg == 0x0Cu) {
            hw->sdio_cmd = (uint32_t)*value;
            hw->sdio_sta |= (1u << 7);
        }
        return EMU_OK;
    }
    if (base == 0x40023400u || (addr >= 0x50000000u && addr < 0x50040000u)) {
        if (op == EMU_READ)
            *value = ch307_pack(reg == 0x00u ? hw->usb_ctrl : reg == 0x04u ? hw->usb_int_fg : hw->usb_dev_addr, off, width);
        else if (reg == 0x00u)
            hw->usb_ctrl = (uint32_t)*value;
        else if (reg == 0x04u)
            hw->usb_int_fg &= ~(uint32_t)*value;
        else if (reg == 0x08u)
            hw->usb_dev_addr = (uint32_t)*value & 0x7Fu;
        return EMU_OK;
    }
    /* CH32V208 BLE 5.3 Baseband & RF controller (0x4000C000..0x4000CFFF) */
    if (hw->variant == 1u && addr >= 0x4000C000u && addr < 0x4000D000u) {
        uint32_t bo = (addr - 0x4000C000u) & ~3u;
        if (op == EMU_READ) {
            uint32_t v = (bo == 0x00u)   ? hw->ble_ctrl
                         : (bo == 0x04u) ? (hw->ble_stat | ((hw->ble_ctrl & 1u) ? 1u : 0u))
                         : (bo == 0x08u) ? hw->ble_inten
                         : (bo == 0x0Cu) ? hw->ble_intfr
                         : (bo == 0x10u) ? hw->ble_chan
                         : (bo == 0x14u) ? hw->ble_txpwr
                         : (bo == 0x18u) ? hw->ble_access_addr
                         : (bo == 0x1Cu) ? hw->ble_crc_init
                         : (bo == 0x20u) ? hw->ble_tx_addr
                         : (bo == 0x24u) ? hw->ble_tx_len
                         : (bo == 0x28u) ? hw->ble_rx_addr
                         : (bo == 0x2Cu) ? hw->ble_rx_len
                         : (bo == 0x30u) ? (uint32_t)hw->ble_rssi
                         : (bo == 0x34u) ? hw->ble_tx_count
                         : (bo == 0x38u) ? hw->ble_rx_count
                         : (bo == 0x3Cu) ? hw->ble_crc24
                         : (bo == 0x40u) ? hw->ble_mac_lo
                         : (bo == 0x44u) ? hw->ble_mac_hi
                                         : 0u;
            *value = ch307_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (bo == 0x00u) {
            hw->ble_ctrl = wv;
            if ((wv & 0x03u) == 0x03u) { /* EN | TX_START */
                hw->ble_ctrl &= ~(1u << 1);
                uint32_t len = hw->ble_tx_len;
                if (len >= 2u && len <= 257u && hw->ble_tx_addr >= CH32V307_SRAM_BASE &&
                    (hw->ble_tx_addr - CH32V307_SRAM_BASE) + len <= hw->sram_size) {
                    const uint8_t *src = hw->sram + (hw->ble_tx_addr - CH32V307_SRAM_BASE);
                    uint32_t crc = ch32v208_ble_crc24(src, len, hw->ble_crc_init);
                    memcpy(hw->ble_tx_pdu, src, len);
                    hw->ble_tx_pdu_len = len;
                    hw->ble_tx_pdu_chan = hw->ble_chan & 0x3Fu;
                    hw->ble_tx_pdu_crc24 = crc;
                    hw->ble_tx_pending = 1u;
                    hw->ble_crc24 = crc;
                    hw->ble_tx_count++;
                    hw->ble_stat |= (1u << 1); /* TX_DONE */
                    hw->ble_intfr |= (1u << 1); /* TX_IF */
                    if (hw->ble_inten & (1u << 1)) ch307_irq(hw, CH32V208_IRQ_BB, 1);
                    /* Internal RF loopback (CTRL bit 3) when RX_EN (bit 2) is also set */
                    if ((hw->ble_ctrl & 0x0Cu) == 0x0Cu && hw->ble_rx_addr >= CH32V307_SRAM_BASE &&
                        (hw->ble_rx_addr - CH32V307_SRAM_BASE) + len <= hw->sram_size) {
                        memcpy(hw->sram + (hw->ble_rx_addr - CH32V307_SRAM_BASE), src, len);
                        hw->ble_rx_len = len;
                        hw->ble_rssi = (int32_t)(int8_t)(hw->ble_txpwr & 0xFFu) - 40;
                        hw->ble_rx_count++;
                        hw->ble_stat |= (1u << 2) | (1u << 3) | (1u << 4); /* RX_READY | CRC_OK | RSSI_VALID */
                        hw->ble_intfr |= (1u << 2); /* RX_IF */
                        if (hw->ble_inten & (1u << 2)) ch307_irq(hw, CH32V208_IRQ_LLE, 1);
                    }
                }
            }
        } else if (bo == 0x08u) {
            hw->ble_inten = wv;
        } else if (bo == 0x0Cu) {
            hw->ble_intfr &= ~wv;
            if (!(hw->ble_intfr & (1u << 1))) ch307_irq(hw, CH32V208_IRQ_BB, 0);
            if (!(hw->ble_intfr & (1u << 2))) ch307_irq(hw, CH32V208_IRQ_LLE, 0);
        } else if (bo == 0x10u) hw->ble_chan = wv % 40u;
        else if (bo == 0x14u) hw->ble_txpwr = wv;
        else if (bo == 0x18u) hw->ble_access_addr = wv;
        else if (bo == 0x1Cu) hw->ble_crc_init = wv & 0xFFFFFFu;
        else if (bo == 0x20u) hw->ble_tx_addr = wv;
        else if (bo == 0x24u) hw->ble_tx_len = wv & 0x1FFu;
        else if (bo == 0x28u) hw->ble_rx_addr = wv;
        else if (bo == 0x40u) hw->ble_mac_lo = wv;
        else if (bo == 0x44u) hw->ble_mac_hi = wv & 0xFFFFu;
        return EMU_OK;
    }
    /* EXTEN (0x40023800) & USBD_FS (0x40005C00) */
    if (base == 0x40023800u) {
        if (op == EMU_READ)
            *value = ch307_pack(reg == 0x00u ? hw->exten_ctr : 0u, off, width);
        else if (reg == 0x00u)
            hw->exten_ctr = (uint32_t)*value;
        return EMU_OK;
    }
    if (base == 0x40005C00u) {
        if (op == EMU_READ) {
            uint32_t v = (reg < 0x20u)     ? hw->usbd_ep[reg >> 2]
                         : (reg == 0x40u)  ? hw->usbd_cntr
                         : (reg == 0x44u)  ? hw->usbd_istr
                         : (reg == 0x48u)  ? hw->usbd_fnr
                         : (reg == 0x4Cu)  ? hw->usbd_daddr
                         : (reg == 0x50u)  ? hw->usbd_btable
                                           : 0u;
            *value = ch307_pack(v, off, width);
        } else if (reg < 0x20u) {
            hw->usbd_ep[reg >> 2] = (uint32_t)*value & 0xFFFFu;
        } else if (reg == 0x40u) {
            hw->usbd_cntr = (uint32_t)*value & 0xFFFFu;
        } else if (reg == 0x44u) {
            hw->usbd_istr &= (uint32_t)*value & 0xFFFFu;
        } else if (reg == 0x4Cu) {
            hw->usbd_daddr = (uint32_t)*value & 0x00FFu;
        } else if (reg == 0x50u) {
            hw->usbd_btable = (uint32_t)*value & 0xFFF8u;
        }
        return EMU_OK;
    }
    if (hw->variant == 1u && addr >= 0x40028000u && addr < 0x40029400u) {
        /* CH32V208 CH579-style 10M ETH MAC/PHY register block */
        uint32_t eo = (addr - 0x40028000u) & ~3u;
        if (op == EMU_READ) {
            uint32_t v = (eo == 0x00u)   ? hw->eth208_eie
                         : (eo == 0x04u) ? hw->eth208_eir
                         : (eo == 0x08u) ? (hw->eth208_estat | 0x01u)
                         : (eo == 0x0Cu) ? hw->eth208_econ1
                         : (eo == 0x10u) ? hw->eth208_econ2
                         : (eo == 0x14u) ? hw->eth208_etxst
                         : (eo == 0x18u) ? hw->eth208_etxln
                         : (eo == 0x1Cu) ? hw->eth208_erxst
                         : (eo == 0x20u) ? hw->eth208_erxln
                         : (eo == 0x24u) ? hw->eth208_macon1
                         : (eo == 0x28u) ? hw->eth208_macon2
                         : (eo == 0x2Cu) ? hw->eth208_mamxfl
                                         : 0u;
            *value = ch307_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (eo == 0x00u) hw->eth208_eie = wv;
        else if (eo == 0x04u) hw->eth208_eir &= ~wv;
        else if (eo == 0x0Cu) {
            hw->eth208_econ1 = wv;
            /* TXRTS (bit 3): complete TX immediately and loop back into RX buffer if RXEN (bit 2) */
            if (wv & (1u << 3)) {
                hw->eth208_econ1 &= ~(1u << 3);
                hw->eth208_eir |= (1u << 3); /* TXIF */
                hw->eth_tx_frames++;
                uint32_t len = hw->eth208_etxln & 0xFFFFu;
                if ((hw->eth208_econ1 & (1u << 2)) && len > 0u && len <= 1536u &&
                    hw->eth208_etxst >= CH32V307_SRAM_BASE && hw->eth208_erxst >= CH32V307_SRAM_BASE &&
                    (hw->eth208_etxst - CH32V307_SRAM_BASE) + len <= hw->sram_size &&
                    (hw->eth208_erxst - CH32V307_SRAM_BASE) + len <= hw->sram_size) {
                    memcpy(hw->sram + (hw->eth208_erxst - CH32V307_SRAM_BASE),
                           hw->sram + (hw->eth208_etxst - CH32V307_SRAM_BASE), len);
                    hw->eth208_erxln = len;
                    hw->eth208_eir |= (1u << 0); /* RXIF */
                    hw->eth_rx_frames++;
                }
                if (hw->eth208_eie & hw->eth208_eir) ch307_irq(hw, CH32V307_IRQ_ETH, 1);
            }
        } else if (eo == 0x10u) hw->eth208_econ2 = wv;
        else if (eo == 0x14u) hw->eth208_etxst = wv;
        else if (eo == 0x18u) hw->eth208_etxln = wv & 0xFFFFu;
        else if (eo == 0x1Cu) hw->eth208_erxst = wv;
        else if (eo == 0x20u) hw->eth208_erxln = wv & 0xFFFFu;
        else if (eo == 0x24u) hw->eth208_macon1 = wv;
        else if (eo == 0x28u) hw->eth208_macon2 = wv;
        else if (eo == 0x2Cu) hw->eth208_mamxfl = wv & 0xFFFFu;
        return EMU_OK;
    }
    if (addr >= 0x40028000u && addr < 0x40029400u) {
        uint32_t eo = (addr - 0x40028000u) & ~3u;
        if (op == EMU_READ) {
            uint32_t v = (eo == 0x0000u)   ? hw->eth_maccr
                         : (eo == 0x0004u) ? hw->eth_macffr
                         : (eo == 0x0010u) ? (hw->eth_macmiiar & ~1u)
                         : (eo == 0x0014u) ? hw->eth_macmiidr
                         : (eo == 0x0040u) ? hw->eth_maca0hr
                         : (eo == 0x0044u) ? hw->eth_maca0lr
                         : (eo == 0x1000u) ? (hw->eth_dmabmr & ~1u)
                         : (eo == 0x100Cu) ? hw->eth_dmardlar
                         : (eo == 0x1010u) ? hw->eth_dmatdlar
                         : (eo == 0x1014u) ? hw->eth_dmasr
                         : (eo == 0x1018u) ? hw->eth_dmaomr
                         : (eo == 0x101Cu) ? hw->eth_dmaier
                         : (eo == 0x1048u) ? hw->eth_tx_cur
                         : (eo == 0x104Cu) ? hw->eth_rx_cur
                         : (eo == 0x1050u) ? hw->eth_tx_bar
                         : (eo == 0x1054u) ? hw->eth_rx_bar
                                           : 0u;
            *value = ch307_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (eo == 0x0000u)
            hw->eth_maccr = wv;
        else if (eo == 0x0004u)
            hw->eth_macffr = wv;
        else if (eo == 0x0010u) {
            hw->eth_macmiiar = wv & ~1u;
            unsigned preg = (wv >> 6) & 0x1Fu;
            if (wv & 1u) {
                if (wv & 2u) {
                    hw->eth_phy_regs[preg] = (uint16_t)(hw->eth_macmiidr & 0xFFFFu);
                } else {
                    hw->eth_macmiidr = (preg == 1u || (preg == 0u && hw->eth_phy_regs[0] == 0u)) ? 0x782Du : hw->eth_phy_regs[preg];
                }
            }
        } else if (eo == 0x0014u)
            hw->eth_macmiidr = wv & 0xFFFFu;
        else if (eo == 0x0040u)
            hw->eth_maca0hr = wv;
        else if (eo == 0x0044u)
            hw->eth_maca0lr = wv;
        else if (eo == 0x1000u) {
            hw->eth_dmabmr = wv & ~1u;
            if (wv & 1u) {
                hw->eth_dmasr = 0u;
                hw->eth_dmaomr = 0u;
                hw->eth_tx_cur = hw->eth_dmatdlar;
                hw->eth_rx_cur = hw->eth_dmardlar;
            }
        } else if (eo == 0x100Cu) {
            hw->eth_dmardlar = wv;
            hw->eth_rx_cur = wv;
        } else if (eo == 0x1010u) {
            hw->eth_dmatdlar = wv;
            hw->eth_tx_cur = wv;
        } else if (eo == 0x1014u) {
            hw->eth_dmasr &= ~wv;
            if (!(hw->eth_dmasr & hw->eth_dmaier & 0x0000FFFFu)) {
                hw->eth_dmasr &= ~(1u << 16);
                ch307_irq(hw, CH32V307_IRQ_ETH, 0);
            }
        } else if (eo == 0x1018u) {
            hw->eth_dmaomr = wv;
        } else if (eo == 0x101Cu) {
            hw->eth_dmaier = wv;
        } else if (eo == 0x1008u) {
            /* DMARPDR: clear RBUS */
            hw->eth_dmasr &= ~(1u << 7);
        } else if (eo == 0x1004u && (hw->eth_dmaomr & (1u << 13))) {
            /* DMATPDR: process owned TX descriptors in SRAM */
            unsigned sent = 0u;
            for (unsigned guard = 0u; guard < 16u; ++guard) {
                uint32_t td = hw->eth_tx_cur;
                if (td < CH32V307_SRAM_BASE || td + 16u > CH32V307_SRAM_BASE + hw->sram_size) break;
                uint32_t toff = td - CH32V307_SRAM_BASE;
                uint32_t tdes0 = ch307_rd32(hw->sram + toff);
                if (!(tdes0 & 0x80000000u)) {
                    if (!sent) hw->eth_dmasr |= (1u << 2); /* TBUS */
                    break;
                }
                uint32_t tdes1 = ch307_rd32(hw->sram + toff + 4u);
                uint32_t tdes2 = ch307_rd32(hw->sram + toff + 8u);
                uint32_t tdes3 = ch307_rd32(hw->sram + toff + 12u);
                uint32_t len = tdes1 & 0x1FFFu;
                hw->eth_tx_bar = tdes2;
                ch307_wr32(hw->sram + toff, tdes0 & ~0x80000000u);
                hw->eth_tx_frames++;
                sent++;
                hw->eth_dmasr = (hw->eth_dmasr & ~(1u << 2)) | 1u; /* TS */
                /* MAC loopback (MACCR.LM bit 12) -> filter & deliver into RX descriptor ring */
                if ((hw->eth_maccr & (1u << 12)) && (hw->eth_dmaomr & (1u << 1))) {
                    int accept = (hw->eth_macffr & 0x80000001u) != 0u; /* RA or PM */
                    if (!accept && len >= 6u && tdes2 >= CH32V307_SRAM_BASE &&
                        tdes2 + 6u <= CH32V307_SRAM_BASE + hw->sram_size) {
                        const uint8_t *dst = hw->sram + (tdes2 - CH32V307_SRAM_BASE);
                        int bcast = (dst[0] & dst[1] & dst[2] & dst[3] & dst[4] & dst[5]) == 0xFFu;
                        uint32_t dlo = ch307_rd32(dst);
                        uint32_t dhi = (uint32_t)dst[4] | ((uint32_t)dst[5] << 8);
                        if ((bcast && !(hw->eth_macffr & (1u << 5))) ||
                            (dlo == hw->eth_maca0lr && dhi == (hw->eth_maca0hr & 0xFFFFu)))
                            accept = 1;
                    }
                    uint32_t rd = hw->eth_rx_cur;
                    if (accept && rd >= CH32V307_SRAM_BASE && rd + 16u <= CH32V307_SRAM_BASE + hw->sram_size) {
                        uint32_t roff = rd - CH32V307_SRAM_BASE;
                        uint32_t rdes0 = ch307_rd32(hw->sram + roff);
                        if (rdes0 & 0x80000000u) {
                            uint32_t rdes1 = ch307_rd32(hw->sram + roff + 4u);
                            uint32_t rdes2 = ch307_rd32(hw->sram + roff + 8u);
                            uint32_t rdes3 = ch307_rd32(hw->sram + roff + 12u);
                            uint32_t rmax = rdes1 & 0x1FFFu;
                            uint32_t copy_len = len < rmax ? len : rmax;
                            hw->eth_rx_bar = rdes2;
                            if (tdes2 >= CH32V307_SRAM_BASE && tdes2 + copy_len <= CH32V307_SRAM_BASE + hw->sram_size &&
                                rdes2 >= CH32V307_SRAM_BASE && rdes2 + copy_len <= CH32V307_SRAM_BASE + hw->sram_size) {
                                memcpy(hw->sram + (rdes2 - CH32V307_SRAM_BASE), hw->sram + (tdes2 - CH32V307_SRAM_BASE), copy_len);
                            }
                            /* Clear OWN, set FS (bit 9) | LS (bit 8) | FL (bits 29:16) */
                            ch307_wr32(hw->sram + roff, ((copy_len & 0x3FFFu) << 16) | (1u << 9) | (1u << 8));
                            hw->eth_rx_frames++;
                            hw->eth_dmasr = (hw->eth_dmasr & ~(1u << 7)) | (1u << 6); /* RS */
                            hw->eth_rx_cur = (rdes1 & (1u << 14)) ? rdes3 : (rdes1 & (1u << 15)) ? hw->eth_dmardlar : rd + 16u;
                        } else {
                            hw->eth_dmasr |= (1u << 7); /* RBUS */
                        }
                    }
                }
                hw->eth_tx_cur = (tdes0 & (1u << 20)) ? tdes3 : (tdes0 & (1u << 21)) ? hw->eth_dmatdlar : td + 16u;
            }
            if ((hw->eth_dmasr & hw->eth_dmaier & 0x41u) && (hw->eth_dmaier & (1u << 16))) {
                hw->eth_dmasr |= (1u << 16); /* NIS */
                ch307_irq(hw, CH32V307_IRQ_ETH, 1);
            }
        }
        return EMU_OK;
    }

    /* DVP (0x50050000), RNG (0x50060800), FSMC (0xA0000000) */
    if (base == 0x50050000u) {
        if (op == EMU_READ)
            *value = ch307_pack(reg == 0x00u ? hw->dvp_cr0 : reg == 0x04u ? hw->dvp_cr1 : hw->dvp_status, off, width);
        else if (reg == 0x00u)
            hw->dvp_cr0 = (uint32_t)*value;
        else if (reg == 0x04u)
            hw->dvp_cr1 = (uint32_t)*value;
        return EMU_OK;
    }
    if (base == 0x50060800u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u) ? hw->rng_cr : (reg == 0x04u) ? hw->rng_sr : ch307_xorshift32(&hw->rng_state);
            *value = ch307_pack(v, off, width);
            return EMU_OK;
        }
        if (reg == 0x00u) hw->rng_cr = (uint32_t)*value;
        return EMU_OK;
    }
    if (addr >= 0xA0000000u && addr < 0xA0001000u) {
        if (op == EMU_READ)
            *value = ch307_pack(reg < 0x20u ? hw->fsmc_bcr[reg >> 3] : 0u, off, width);
        else if (reg < 0x20u)
            hw->fsmc_bcr[reg >> 3] = (uint32_t)*value;
        return EMU_OK;
    }

    /* Unmapped CH32V307 peripheral address: fault explicitly (no silent stubs). */
    return EMU_FAULT;
}

static emu_result_t ch307_access_core_priv(ch32v307_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    if (addr >= 0xE000E000u && addr < 0xE000F000u)
        return hw->cpu ? riscv_qingke_pfic_access(hw->cpu, op, addr - 0xE000E000u, width, value) : EMU_FAULT;
    if (addr >= 0xE000F000u && addr < 0xE000F100u) {
        uint32_t reg = (addr - 0xE000F000u) & ~3u;
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? hw->stk_ctlr
                         : (reg == 0x04u) ? hw->stk_sr
                         : (reg == 0x08u) ? (uint32_t)hw->stk_cnt
                         : (reg == 0x0Cu) ? (uint32_t)(hw->stk_cnt >> 32)
                         : (reg == 0x10u) ? (uint32_t)hw->stk_cmp
                         : (reg == 0x14u) ? (uint32_t)(hw->stk_cmp >> 32)
                                          : 0u;
            *value = ch307_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            hw->stk_ctlr = wv;
            ch307_irq(hw, CH32V307_IRQ_SW, (wv & (1u << 31)) != 0u);
        } else if (reg == 0x04u) {
            hw->stk_sr = wv & 1u;
            if (!hw->stk_sr) ch307_irq(hw, CH32V307_IRQ_SYSTICK, 0);
        } else if (reg == 0x08u)
            hw->stk_cnt = (hw->stk_cnt & UINT64_C(0xFFFFFFFF00000000)) | wv;
        else if (reg == 0x0Cu)
            hw->stk_cnt = (hw->stk_cnt & 0xFFFFFFFFu) | ((uint64_t)wv << 32);
        else if (reg == 0x10u)
            hw->stk_cmp = (hw->stk_cmp & UINT64_C(0xFFFFFFFF00000000)) | wv;
        else if (reg == 0x14u)
            hw->stk_cmp = (hw->stk_cmp & 0xFFFFFFFFu) | ((uint64_t)wv << 32);
        return EMU_OK;
    }
    if (addr >= 0xE0000000u && addr < 0xE0000100u) {
        uint32_t reg = (addr - 0xE0000000u) & ~3u;
        if (op == EMU_READ) {
            *value = ch307_pack(reg == 0xF4u ? hw->dm_data0 : reg == 0xF8u ? hw->dm_data1 : 0u, addr, width);
            return EMU_OK;
        }
        if (reg == 0xF4u)
            hw->dm_data0 = (uint32_t)*value;
        else if (reg == 0xF8u)
            hw->dm_data1 = (uint32_t)*value;
        return EMU_OK;
    }
    return EMU_FAULT;
}

static emu_result_t ch307_mmio_access(void *ctx, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    (void)core;
    ch32v307_device_t *hw = ctx;
    if (!hw || !value || address > UINT32_MAX) return EMU_FAULT;
    uint32_t addr = (uint32_t)address;
    if (addr < hw->flash_size || (addr >= CH32V307_FLASH_BASE && addr < CH32V307_FLASH_BASE + hw->flash_size))
        return ch307_access_flash(hw, op, addr, width, value);
    if (addr >= CH32V307_BOOT_ROM_BASE && addr < 0x20000000u) return ch307_access_sysinfo(hw, op, addr, width, value);
    if (addr >= 0xE0000000u && addr < 0xE0010000u) return ch307_access_core_priv(hw, op, addr, width, value);
    if ((addr >= 0x40000000u && addr < 0x40040000u) || (addr >= 0x50000000u && addr < 0x50070000u) ||
        (addr >= 0xA0000000u && addr < 0xA0001000u))
        return ch307_access_periph(hw, op, addr, width, value);
    return EMU_FAULT;
}

static void ch307_advance_bus(void *ctx, const emu_bus_t *bus, uint64_t elapsed_ticks) {
    (void)bus;
    ch32v307_device_t *hw = ctx;
    if (!hw || !elapsed_ticks) return;

    /* 64-bit QingKe V4F SysTick */
    if (hw->stk_ctlr & 1u) {
        uint32_t div = (hw->stk_ctlr & 4u) ? 1u : 8u;
        uint64_t tot = (uint64_t)hw->stk_div_acc + elapsed_ticks;
        uint64_t steps = tot / div;
        hw->stk_div_acc = (uint32_t)(tot % div);
        if (steps > 0u) {
            hw->stk_cnt += steps;
            if (hw->stk_cmp > 0u && hw->stk_cnt >= hw->stk_cmp) {
                hw->stk_sr |= 1u;
                if (hw->stk_ctlr & 2u) ch307_irq(hw, CH32V307_IRQ_SYSTICK, 1);
                if (hw->stk_ctlr & 8u) hw->stk_cnt %= hw->stk_cmp;
            }
        }
    }

    /* Advance enabled TIM1..TIM10 */
    static const uint32_t tim_irqs[10] = {CH32V307_IRQ_TIM1_UP, CH32V307_IRQ_TIM2, 45u, 46u, 66u,
                                          CH32V307_IRQ_TIM6,    CH32V307_IRQ_TIM7, 60u, 85u, 89u};
    for (unsigned i = 0u; i < 10u; ++i) {
        ch32v307_tim_t *t = &hw->tim[i];
        if (!(t->ctlr1 & 1u)) continue;
        if ((t->smcfgr & 7u) == 7u) continue; /* External clock mode 1: clocked by master trigger */
        uint32_t div = (t->psc & 0xFFFFu) + 1u;
        uint64_t tot = (uint64_t)t->psc_acc + elapsed_ticks;
        uint64_t steps = tot / div;
        t->psc_acc = (uint32_t)(tot % div);
        if (!steps) continue;
        uint32_t arr = t->atrlr & 0xFFFFu;
        if (t->cnt + steps > arr) {
            uint32_t updates = arr ? (uint32_t)((t->cnt + steps) / (arr + 1u)) : 1u;
            t->intfr |= 1u;
            if (t->dmaintenr & 1u) ch307_irq(hw, tim_irqs[i], 1);
            if (t->ctlr1 & (1u << 3)) { /* One-Pulse Mode (OPM) */
                t->ctlr1 &= ~1u;
                t->cnt = 0u;
            } else {
                t->cnt = arr ? (uint32_t)((t->cnt + steps) % (arr + 1u)) : 0u;
            }
            /* TIM2 master update -> TIM3 slave ITR1 (TS=1, SMS=7) & TIM2_UP -> DMA1_CH2 */
            if (i == 1u) {
                if ((t->dmaintenr & (1u << 8)) && (hw->dma1[1].cfgr & 1u)) {
                    for (uint32_t u = 0u; u < updates && hw->dma1[1].cntr > 0u; ++u) {
                        ch307_dma_step_one(hw, &hw->dma1[1], &hw->dma1_intfr, 1u, CH32V307_IRQ_DMA1_CH1);
                    }
                }
                if (((t->ctlr2 >> 4) & 7u) == 2u && (hw->tim[2].ctlr1 & 1u) && ((hw->tim[2].smcfgr & 0x77u) == 0x17u)) {
                    hw->tim[2].cnt = (hw->tim[2].cnt + updates) & 0xFFFFu;
                }
            }
        } else {
            t->cnt += (uint32_t)steps;
        }
    }

    /* Advance RTC when RTCEN=1 (40 kHz LSI -> 200 ticks/LSI at 8 MHz HSI) */
    if (hw->rcc_bdctlr & (1u << 15)) {
        uint64_t div = 200u * ((uint64_t)(hw->rtc_prl & 0xFFFFFu) + 1u);
        uint64_t tot = (uint64_t)hw->rtc_acc + elapsed_ticks;
        uint64_t steps = tot / div;
        hw->rtc_acc = (uint32_t)(tot % div);
        if (steps > 0u) {
            hw->rtc_cnt += (uint32_t)steps;
            hw->rtc_ctlrl |= 1u; /* SECF */
        }
    }

    /* Advance WWDG when WDGA=1 */
    if (hw->wwdg_ctlr & 0x80u) {
        uint32_t wdgtb = (hw->wwdg_cfgr >> 7) & 3u;
        uint32_t div = 4096u << wdgtb;
        uint64_t tot = (uint64_t)hw->wwdg_acc + elapsed_ticks;
        uint64_t steps = tot / div;
        hw->wwdg_acc = (uint32_t)(tot % div);
        while (steps-- > 0u) {
            uint32_t cnt = hw->wwdg_ctlr & 0x7Fu;
            if (cnt == 0x40u) {
                hw->wwdg_statr |= 1u;
                if (hw->wwdg_cfgr & (1u << 9)) ch307_irq(hw, CH32V307_IRQ_WWDG, 1);
            }
            if (cnt <= 0x40u) {
                ch32v307_device_reset(hw, 1u << 30); /* WWDGRSTF */
                if (hw->cpu) { hw->cpu->pc = 0u; hw->cpu->mstatus = 0u; }
                return;
            }
            hw->wwdg_ctlr = (hw->wwdg_ctlr & 0x80u) | ((cnt - 1u) & 0x7Fu);
        }
    }

    /* Advance IWDG when running (40 kHz LSI relative to 8 MHz default HSI -> 200 ticks/LSI) */
    if (hw->iwdg_running) {
        uint32_t div = 200u * (4u << (hw->iwdg_pscr & 7u));
        uint64_t tot = (uint64_t)hw->iwdg_acc + elapsed_ticks;
        uint64_t steps = tot / div;
        hw->iwdg_acc = (uint32_t)(tot % div);
        if (steps > 0u) {
            if (steps > hw->iwdg_cnt) {
                ch32v307_device_reset(hw, 1u << 29); /* IWDGRSTF */
                if (hw->cpu) { hw->cpu->pc = 0u; hw->cpu->mstatus = 0u; }
                return;
            }
            hw->iwdg_cnt -= (uint32_t)steps;
        }
    }
}

static void ch307_reset_cb(void *ctx) {
    ch32v307_device_t *hw = ctx;
    if (hw) ch32v307_device_reset(hw, 1u << 26);
}

typedef struct {
    uint32_t magic, version;
    ch32v307_device_t dev;
} ch307_snap_t;

static emu_result_t ch307_save_cb(const void *ctx, void *buf, size_t *size) {
    const ch32v307_device_t *hw = ctx;
    if (!hw || !size) return EMU_INVALID;
    if (!buf) {
        *size = sizeof(ch307_snap_t);
        return EMU_OK;
    }
    if (*size != sizeof(ch307_snap_t)) return EMU_INVALID;
    ch307_snap_t s = {CH32V307_SNAP_MAGIC, CH32V307_SNAP_VERSION, *hw};
    s.dev.machine = NULL;
    s.dev.cpu = NULL;
    s.dev.flash = NULL;
    s.dev.sram = NULL;
    s.dev.boot_rom = NULL;
    memcpy(buf, &s, sizeof(s));
    return EMU_OK;
}

static emu_result_t ch307_restore_cb(void *ctx, const void *buf, size_t size) {
    ch32v307_device_t *hw = ctx;
    if (!hw || !buf || size != sizeof(ch307_snap_t)) return EMU_INVALID;
    ch307_snap_t s;
    memcpy(&s, buf, sizeof(s));
    if (s.magic != CH32V307_SNAP_MAGIC || s.version != CH32V307_SNAP_VERSION) return EMU_INVALID;
    emu_machine_t *m = hw->machine;
    emu_riscv_cpu_t *cpu = hw->cpu;
    uint8_t *fl = hw->flash, *sr = hw->sram, *br = hw->boot_rom;
    *hw = s.dev;
    hw->machine = m;
    hw->cpu = cpu;
    hw->flash = fl;
    hw->sram = sr;
    hw->boot_rom = br;
    return EMU_OK;
}

const emu_device_ops_t ch32v307_device_ops = {
    .access = ch307_mmio_access,
    .reset = ch307_reset_cb,
    .advance = NULL,
    .save = ch307_save_cb,
    .restore = ch307_restore_cb,
    .advance_bus = ch307_advance_bus,
    .prepare_core = NULL,
};

const emu_device_ops_t ch32v307_flash_ops = {
    .access = ch307_mmio_access,
    .reset = NULL,
    .advance = NULL,
    .save = NULL,
    .restore = NULL,
    .advance_bus = NULL,
    .prepare_core = NULL,
};
