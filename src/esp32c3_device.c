/* SPDX-License-Identifier: MIT */
#include "emu_aes128.h"
#include "esp32c3_device.h"
#include "emu_machine_internal.h"
#include <string.h>

#define ESP32C3_SNAP_MAGIC 0x45535033u
#define ESP32C3_SNAP_VERSION 1u

static inline uint32_t esp_pack_read(uint32_t v, uint32_t addr, unsigned width) {
    uint32_t shift = (addr & 3u) * 8u;
    uint32_t mask = (width == 1u) ? 0xFFu : (width == 2u) ? 0xFFFFu : 0xFFFFFFFFu;
    return (v >> shift) & mask;
}

static uint32_t esp_xorshift32(uint32_t *s) {
    uint32_t x = *s ? *s : 0xE532C301u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

void esp32c3_update_irqs(esp32c3_device_t *hw) {
    if (!hw->cpu) return;
    uint32_t cpu_lines = 0u;
    for (unsigned src = 0u; src < ESP32C3_NUM_PERIPH_IRQS; ++src) {
        if (hw->periph_irq_pending & (UINT64_C(1) << src)) {
            uint32_t line = hw->irq_map[src] & 0x1Fu;
            if (line >= 1u && line < 32u) cpu_lines |= (1u << line);
        }
    }
    for (uint32_t line = 1u; line < 32u; ++line) riscv_cpu_interrupt(hw->cpu, line, (cpu_lines & (1u << line)) != 0u);
}

static void esp_set_periph_irq(esp32c3_device_t *hw, unsigned src, int asserted) {
    if (src >= ESP32C3_NUM_PERIPH_IRQS) return;
    if (asserted)
        hw->periph_irq_pending |= (UINT64_C(1) << src);
    else
        hw->periph_irq_pending &= ~(UINT64_C(1) << src);
    esp32c3_update_irqs(hw);
}

void esp32c3_device_init(esp32c3_device_t *hw, uint8_t *flash, uint32_t flash_size, uint8_t *rom, uint8_t *sram) {
    memset(hw, 0, sizeof(*hw));
    hw->flash = flash;
    hw->flash_size = flash_size;
    hw->rom = rom;
    hw->sram = sram;
    memset(hw->rom, 0xFF, ESP32C3_ROM_SIZE);
    /* Default factory eFuse MAC & chip identification (ESP32-C3 Rev 3) */
    hw->efuse_rd_mac[0] = 0x12345678u;
    hw->efuse_rd_mac[1] = 0x0000A0B0u;
    hw->efuse_rd_mac[2] = 0x00000003u; /* Wafer rev 3 */
    hw->efuse_rd_mac[3] = 0x00000000u; /* QFN32 pkg */
    hw->rng_state = 0xC3A51234u;
    hw->temp_raw = 0x80u;         /* ~25 C nominal */
    esp32c3_device_reset(hw, 1u); /* Power-on reset */
}

void esp32c3_device_reset(esp32c3_device_t *hw, uint32_t reset_cause) {
    hw->reset_cause = reset_cause;
    hw->icache_ctrl = 1u; /* ICache enabled */
    /* Identity-map first flash_size / 64 KiB pages into Flash MMU; remaining pages invalid (0x100) */
    uint32_t pages = hw->flash_size >> 16;
    if (pages > ESP32C3_MMU_ENTRIES) pages = ESP32C3_MMU_ENTRIES;
    for (uint32_t i = 0u; i < ESP32C3_MMU_ENTRIES; ++i) hw->mmu_table[i] = (i < pages) ? i : 0x100u;

    hw->sys_cpu_per_conf = 0x01u; /* 160 MHz PLL */
    hw->sys_perip_clk_en0 = 0xFFFFFFFFu;
    hw->sys_perip_rst_en0 = 0u;

    memset(hw->irq_map, 0, sizeof(hw->irq_map));
    hw->periph_irq_pending = 0u;
    hw->cpu_irq_enable = 0u;
    hw->cpu_irq_type = 0u;
    memset(hw->cpu_irq_prio, 0, sizeof(hw->cpu_irq_prio));
    hw->cpu_irq_thresh = 1u;
    if (hw->cpu) {
        riscv_esp_intc_set_enable(hw->cpu, 0u);
        riscv_esp_intc_set_thresh(hw->cpu, 1u);
    }

    hw->gpio_out = 0u;
    hw->gpio_enable = 0u;
    hw->gpio_status = 0u;
    hw->gpio_prev_in = hw->gpio_ext_levels & hw->gpio_ext_mask;

    memset(hw->uart, 0, sizeof(hw->uart));
    hw->st_conf = (1u << 30); /* TIMER_UNIT0_WORK_EN */
    hw->st_unit_val[0] = hw->st_unit_val[1] = 0u;
    hw->st_int_raw = hw->st_int_ena = 0u;
    hw->st_div_acc = 0u;
    memset(hw->timg, 0, sizeof(hw->timg));
    hw->twai_mode = 1u; /* Reset mode */
    hw->twai_sr = 0x3Cu;
    hw->wifi.status = hw->wifi.attached ? 1u : 0x80000000u;
    hw->bt.status = hw->bt.attached ? 1u : 0x80000000u;
}

static uint32_t esp_gpio_read_in(const esp32c3_device_t *hw) {
    uint32_t out_part = hw->gpio_out & hw->gpio_enable;
    uint32_t in_part = (hw->gpio_ext_levels & hw->gpio_ext_mask) & ~hw->gpio_enable;
    return (out_part | in_part) & 0x003FFFFFu;
}

void esp32c3_gpio_update(esp32c3_device_t *hw) {
    uint32_t cur = esp_gpio_read_in(hw);
    uint32_t diff = cur ^ hw->gpio_prev_in;
    hw->gpio_prev_in = cur;
    for (unsigned p = 0u; p < 22u; ++p) {
        uint32_t bit = 1u << p;
        uint32_t itype = (hw->gpio_pin[p] >> 7) & 7u;
        int fire = 0;
        if (itype == 1u && (diff & bit) && (cur & bit))
            fire = 1; /* Rising */
        else if (itype == 2u && (diff & bit) && !(cur & bit))
            fire = 1; /* Falling */
        else if (itype == 3u && (diff & bit))
            fire = 1; /* Any edge */
        else if (itype == 4u && !(cur & bit))
            fire = 1; /* Low level */
        else if (itype == 5u && (cur & bit))
            fire = 1; /* High level */
        if (fire && (hw->gpio_pin[p] & (1u << 13))) hw->gpio_status |= bit;
    }
    esp_set_periph_irq(hw, ESP32C3_SRC_GPIO, hw->gpio_status != 0u);
}

/* ── GDMA descriptor transfer helper ──────────────────────────────────── */

static void esp_gdma_exec_m2m(esp32c3_device_t *hw, unsigned ch) {
    if (!hw->machine || ch >= 3u) return;
    const emu_bus_t *bus = &hw->machine->bus;
    uint32_t out_desc = hw->gdma[ch].out_link & 0xFFFFFu;
    uint32_t in_desc = hw->gdma[ch].in_link & 0xFFFFFu;
    if (!out_desc || !in_desc) return;
    uint32_t out_addr = 0x3FC00000u | out_desc;
    uint32_t in_addr = 0x3FC00000u | in_desc;

    uint64_t ow0 = 0, ow1 = 0, iw0 = 0, iw1 = 0;
    if (bus->access(bus->context, 0u, EMU_READ, out_addr, 4u, &ow0) != EMU_OK ||
        bus->access(bus->context, 0u, EMU_READ, out_addr + 4u, 4u, &ow1) != EMU_OK ||
        bus->access(bus->context, 0u, EMU_READ, in_addr, 4u, &iw0) != EMU_OK ||
        bus->access(bus->context, 0u, EMU_READ, in_addr + 4u, 4u, &iw1) != EMU_OK)
        return;

    uint32_t len = ((uint32_t)ow0 >> 12) & 0xFFFu;
    uint32_t cap = (uint32_t)iw0 & 0xFFFu;
    if (len > cap) len = cap;
    uint32_t src = (uint32_t)ow1;
    uint32_t dst = (uint32_t)iw1;
    for (uint32_t i = 0u; i < len; ++i) {
        uint64_t b = 0u;
        if (bus->access(bus->context, 0u, EMU_READ, src + i, 1u, &b) != EMU_OK) break;
        if (bus->access(bus->context, 0u, EMU_WRITE, dst + i, 1u, &b) != EMU_OK) break;
    }
    /* Update RX descriptor length & clear owner bit */
    uint64_t new_iw0 = (iw0 & ~UINT64_C(0x80FFF000)) | ((uint64_t)len << 12) | (1u << 30);
    bus->access(bus->context, 0u, EMU_WRITE, in_addr, 4u, &new_iw0);
    hw->gdma[ch].int_raw |= 0x09u; /* IN_SUC_EOF | OUT_EOF */
    esp_set_periph_irq(hw, ESP32C3_SRC_GDMA_CH0 + ch, (hw->gdma[ch].int_raw & hw->gdma[ch].int_ena) != 0u);
}

/* ── Memory & Flash MMU access ────────────────────────────────────────── */

static emu_result_t esp_access_flash_mmu(esp32c3_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    if (op == EMU_WRITE || !hw->flash) return EMU_FAULT;
    uint32_t off = (addr >= ESP32C3_ICACHE_BASE) ? (addr - ESP32C3_ICACHE_BASE) : (addr - ESP32C3_DCACHE_BASE);
    uint32_t vpage = off >> 16;
    if (vpage >= ESP32C3_MMU_ENTRIES) return EMU_FAULT;
    uint32_t entry = hw->mmu_table[vpage];
    if (entry & 0x100u) return EMU_FAULT; /* Invalid MMU page */
    uint32_t paddr = ((entry & 0xFFu) << 16) | (off & 0xFFFFu);
    if (paddr + width > hw->flash_size) return EMU_FAULT;
    uint64_t v = 0u;
    for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->flash[paddr + i] << (8u * i);
    *value = v;
    return EMU_OK;
}

static emu_result_t esp_access_rom(esp32c3_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    if (!hw->rom_loaded) {
        hw->rom_missing = 1u;
        return EMU_FAULT;
    }
    if (op == EMU_WRITE) return EMU_FAULT;
    uint32_t off = addr - ESP32C3_ROM_BASE;
    if (off + width > ESP32C3_ROM_SIZE) return EMU_FAULT;
    uint64_t v = 0u;
    for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->rom[off + i] << (8u * i);
    *value = v;
    return EMU_OK;
}

/* ── Peripheral MMIO Dispatch (0x60000000..0x600CFFFF) ────────────────── */

static emu_result_t esp_access_uart(esp32c3_device_t *hw, unsigned idx, emu_access_t op, uint32_t off, unsigned width, uint64_t *value) {
    esp32c3_uart_t *u = &hw->uart[idx];
    uint32_t reg = off & ~3u;
    if (op == EMU_READ) {
        uint32_t v = 0u;
        switch (reg) {
            case 0x00u: {
                int32_t b = esp_fifo_pop(&u->rx);
                v = b >= 0 ? (uint32_t)b : 0u;
                if (u->rx.count == 0u) u->int_raw &= ~1u;
                esp_set_periph_irq(hw, ESP32C3_SRC_UART0 + idx, (u->int_raw & u->int_ena) != 0u);
                break;
            }
            case 0x04u: v = u->int_raw; break;
            case 0x08u: v = u->int_raw & u->int_ena; break;
            case 0x0Cu: v = u->int_ena; break;
            case 0x14u: v = u->clkdiv; break;
            case 0x1Cu: v = (u->rx.count & 0xFFu) | ((u->tx.count & 0xFFu) << 16); break; /* STATUS */
            case 0x20u: v = u->conf0; break;
            case 0x24u: v = u->conf1; break;
            default: v = 0u; break;
        }
        *value = esp_pack_read(v, off, width);
        return EMU_OK;
    }
    uint32_t wv = (uint32_t)*value;
    switch (reg) {
        case 0x00u:
            esp_fifo_push(&u->tx, (uint8_t)(wv & 0xFFu));
            u->int_raw |= (1u << 14) | (1u << 1); /* TX_DONE | TXFIFO_EMPTY */
            break;
        case 0x0Cu: u->int_ena = wv; break;
        case 0x10u: u->int_raw &= ~wv; break; /* INT_CLR */
        case 0x14u: u->clkdiv = wv; break;
        case 0x20u: u->conf0 = wv; break;
        case 0x24u: u->conf1 = wv; break;
        default: break;
    }
    esp_set_periph_irq(hw, ESP32C3_SRC_UART0 + idx, (u->int_raw & u->int_ena) != 0u);
    return EMU_OK;
}

static emu_result_t esp_access_timg(esp32c3_device_t *hw, unsigned idx, emu_access_t op, uint32_t off, unsigned width, uint64_t *value) {
    esp32c3_timg_t *tg = &hw->timg[idx];
    uint32_t reg = off & ~3u;
    if (op == EMU_READ) {
        uint32_t v = 0u;
        switch (reg) {
            case 0x00u: v = tg->t0_config; break;
            case 0x04u: v = (uint32_t)tg->t0_cnt; break;
            case 0x08u: v = (uint32_t)(tg->t0_cnt >> 32); break;
            case 0x10u: v = (uint32_t)tg->t0_alarm; break;
            case 0x14u: v = (uint32_t)(tg->t0_alarm >> 32); break;
            case 0x18u: v = (uint32_t)tg->t0_load; break;
            case 0x1Cu: v = (uint32_t)(tg->t0_load >> 32); break;
            case 0x48u: v = tg->wdt_config0; break;
            case 0x4Cu: v = tg->wdt_config1; break;
            case 0x50u: v = tg->wdt_config2; break;
            case 0x64u: v = tg->wdt_wprotect; break;
            case 0x70u: v = tg->int_ena; break;
            case 0x74u: v = tg->int_raw; break;
            case 0x78u: v = tg->int_raw & tg->int_ena; break;
            default: v = 0u; break;
        }
        *value = esp_pack_read(v, off, width);
        return EMU_OK;
    }
    uint32_t wv = (uint32_t)*value;
    switch (reg) {
        case 0x00u: tg->t0_config = wv; break;
        case 0x0Cu: break; /* T0UPDATE latch */
        case 0x10u: tg->t0_alarm = (tg->t0_alarm & UINT64_C(0xFFFFFFFF00000000)) | wv; break;
        case 0x14u: tg->t0_alarm = (tg->t0_alarm & 0xFFFFFFFFu) | ((uint64_t)(wv & 0x3FFFFFu) << 32); break;
        case 0x18u: tg->t0_load = (tg->t0_load & UINT64_C(0xFFFFFFFF00000000)) | wv; break;
        case 0x1Cu: tg->t0_load = (tg->t0_load & 0xFFFFFFFFu) | ((uint64_t)(wv & 0x3FFFFFu) << 32); break;
        case 0x20u: tg->t0_cnt = tg->t0_load; break; /* T0LOAD */
        case 0x48u:
            if (tg->wdt_wprotect == 0x50D83AA1u) tg->wdt_config0 = wv;
            break;
        case 0x4Cu:
            if (tg->wdt_wprotect == 0x50D83AA1u) tg->wdt_config1 = wv;
            break;
        case 0x50u:
            if (tg->wdt_wprotect == 0x50D83AA1u) tg->wdt_config2 = wv;
            break;
        case 0x64u: tg->wdt_wprotect = wv; break;
        case 0x70u: tg->int_ena = wv; break;
        case 0x7Cu: tg->int_raw &= ~wv; break; /* INT_CLR */
        default: break;
    }
    unsigned base_src = idx == 0u ? ESP32C3_SRC_TG0_T0 : ESP32C3_SRC_TG1_T0;
    esp_set_periph_irq(hw, base_src, ((tg->int_raw & tg->int_ena) & 1u) != 0u);
    return EMU_OK;
}

static emu_result_t esp_access_periph(esp32c3_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    uint32_t block = addr & 0xFFFFF000u;
    uint32_t off = addr & 0x00000FFFu;
    uint32_t reg = off & ~3u;

    /* UART0 (0x60000000) / UART1 (0x60010000) */
    if (block == 0x60000000u) return esp_access_uart(hw, 0u, op, off, width, value);
    if (block == 0x60010000u) return esp_access_uart(hw, 1u, op, off, width, value);

    /* GPIO (0x60004000) */
    if (block == 0x60004000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x004u)
                v = hw->gpio_out;
            else if (reg == 0x020u)
                v = hw->gpio_enable;
            else if (reg == 0x03Cu)
                v = esp_gpio_read_in(hw);
            else if (reg == 0x044u)
                v = hw->gpio_status;
            else if (reg >= 0x074u && reg < 0x074u + 22u * 4u)
                v = hw->gpio_pin[(reg - 0x074u) >> 2];
            else if (reg >= 0x154u && reg < 0x154u + 128u * 4u)
                v = hw->gpio_func_in[(reg - 0x154u) >> 2];
            else if (reg >= 0x554u && reg < 0x554u + 22u * 4u)
                v = hw->gpio_func_out[(reg - 0x554u) >> 2];
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x004u)
            hw->gpio_out = wv & 0x003FFFFFu;
        else if (reg == 0x008u)
            hw->gpio_out |= (wv & 0x003FFFFFu);
        else if (reg == 0x00Cu)
            hw->gpio_out &= ~wv;
        else if (reg == 0x020u)
            hw->gpio_enable = wv & 0x003FFFFFu;
        else if (reg == 0x024u)
            hw->gpio_enable |= (wv & 0x003FFFFFu);
        else if (reg == 0x028u)
            hw->gpio_enable &= ~wv;
        else if (reg == 0x044u)
            hw->gpio_status = wv & 0x003FFFFFu;
        else if (reg == 0x048u)
            hw->gpio_status |= (wv & 0x003FFFFFu);
        else if (reg == 0x04Cu)
            hw->gpio_status &= ~wv;
        else if (reg >= 0x074u && reg < 0x074u + 22u * 4u)
            hw->gpio_pin[(reg - 0x074u) >> 2] = wv;
        else if (reg >= 0x154u && reg < 0x154u + 128u * 4u)
            hw->gpio_func_in[(reg - 0x154u) >> 2] = wv;
        else if (reg >= 0x554u && reg < 0x554u + 22u * 4u)
            hw->gpio_func_out[(reg - 0x554u) >> 2] = wv;
        esp32c3_gpio_update(hw);
        return EMU_OK;
    }

    /* RTC_CNTL (0x60008000..0x600087FF) and EFUSE (0x60008800..0x60008FFF) */
    if (block == 0x60008000u) {
        if (off >= 0x800u) {
            uint32_t eoff = (off - 0x800u) & ~3u;
            if (op == EMU_READ) {
                uint32_t v = 0u;
                if (eoff >= 0x44u && eoff < 0x54u)
                    v = hw->efuse_rd_mac[(eoff - 0x44u) >> 2];
                else if (eoff >= 0x5Cu && eoff < 0x7Cu)
                    v = hw->efuse_rd_sys[(eoff - 0x5Cu) >> 2];
                *value = esp_pack_read(v, off, width);
                return EMU_OK;
            }
            if (eoff >= 0x5Cu && eoff < 0x7Cu) hw->efuse_rd_sys[(eoff - 0x5Cu) >> 2] = (uint32_t)*value;
            return EMU_OK;
        }
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u)
                v = hw->rtc_options0;
            else if (reg == 0x38u)
                v = hw->reset_cause & 0x3Fu;
            else if (reg >= 0x50u && reg < 0x60u)
                v = hw->rtc_store[(reg - 0x50u) >> 2];
            else if (reg == 0x90u)
                v = hw->rtc_wdt_config0;
            else if (reg == 0xA8u)
                v = hw->rtc_wdt_wprotect;
            else if (reg >= 0xBCu && reg < 0xCCu)
                v = hw->rtc_store[4u + ((reg - 0xBCu) >> 2)];
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->rtc_options0 = wv;
        else if (reg >= 0x50u && reg < 0x60u)
            hw->rtc_store[(reg - 0x50u) >> 2] = wv;
        else if (reg == 0x90u && hw->rtc_wdt_wprotect == 0x50D83AA1u)
            hw->rtc_wdt_config0 = wv;
        else if (reg == 0xA8u)
            hw->rtc_wdt_wprotect = wv;
        else if (reg >= 0xBCu && reg < 0xCCu)
            hw->rtc_store[4u + ((reg - 0xBCu) >> 2)] = wv;
        return EMU_OK;
    }

    /* IO_MUX (0x60009000) */
    if (block == 0x60009000u) {
        uint32_t idx = (reg >= 0x04u) ? ((reg - 0x04u) >> 2) : 22u;
        if (op == EMU_READ) {
            *value = esp_pack_read(idx < 22u ? hw->io_mux[idx] : 0u, off, width);
            return EMU_OK;
        }
        if (idx < 22u) hw->io_mux[idx] = (uint32_t)*value;
        return EMU_OK;
    }

    /* I2C0 (0x60013000) */
    if (block == 0x60013000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x04u)
                v = hw->i2c_ctr;
            else if (reg == 0x08u)
                v = hw->i2c_sr | ((hw->i2c_fifo.count & 0x3Fu) << 8);
            else if (reg == 0x1Cu) {
                int32_t b = esp_fifo_pop(&hw->i2c_fifo);
                v = b >= 0 ? (uint32_t)b : 0u;
            } else if (reg == 0x20u)
                v = hw->i2c_int_raw;
            else if (reg == 0x28u)
                v = hw->i2c_int_ena;
            else if (reg == 0x2Cu)
                v = hw->i2c_int_raw & hw->i2c_int_ena;
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x04u) {
            hw->i2c_ctr = wv;
            if (wv & (1u << 5)) hw->i2c_int_raw |= (1u << 7); /* TRANS_COMPLETE */
        } else if (reg == 0x1Cu)
            esp_fifo_push(&hw->i2c_fifo, (uint8_t)(wv & 0xFFu));
        else if (reg == 0x24u)
            hw->i2c_int_raw &= ~wv;
        else if (reg == 0x28u)
            hw->i2c_int_ena = wv;
        esp_set_periph_irq(hw, ESP32C3_SRC_I2C0, (hw->i2c_int_raw & hw->i2c_int_ena) != 0u);
        return EMU_OK;
    }

    /* RMT (0x60016000) */
    if (block == 0x60016000u) {
        if (reg >= 0x400u && reg < 0x400u + 192u * 4u) {
            unsigned i = (reg - 0x400u) >> 2;
            if (op == EMU_READ)
                *value = esp_pack_read(hw->rmt_ram[i], off, width);
            else
                hw->rmt_ram[i] = (uint32_t)*value;
            return EMU_OK;
        }
        if (reg >= 0x010u && reg < 0x020u) {
            unsigned c = (reg - 0x010u) >> 2;
            if (op == EMU_READ)
                *value = esp_pack_read(hw->rmt_ch_conf[c], off, width);
            else
                hw->rmt_ch_conf[c] = (uint32_t)*value;
            return EMU_OK;
        }
        if (op == EMU_READ) *value = 0u;
        return EMU_OK;
    }

    /* LEDC (0x60019000) */
    if (block == 0x60019000u) {
        if (reg < 6u * 0x14u) {
            unsigned ch = reg / 0x14u, co = reg % 0x14u;
            uint32_t *slot = (co == 0x00u) ? &hw->ledc_ch_conf0[ch] : (co == 0x04u) ? &hw->ledc_ch_hpoint[ch] : &hw->ledc_ch_duty[ch];
            if (op == EMU_READ)
                *value = esp_pack_read(*slot, off, width);
            else
                *slot = (uint32_t)*value;
            return EMU_OK;
        }
        if (reg >= 0xA0u && reg < 0xC0u) {
            unsigned t = (reg - 0xA0u) >> 3;
            if (op == EMU_READ)
                *value = esp_pack_read(hw->ledc_timer_conf[t], off, width);
            else
                hw->ledc_timer_conf[t] = (uint32_t)*value;
            return EMU_OK;
        }
        if (op == EMU_READ) *value = 0u;
        return EMU_OK;
    }

    /* TIMG0 (0x6001F000) & TIMG1 (0x60020000) */
    if (block == 0x6001F000u) return esp_access_timg(hw, 0u, op, off, width, value);
    if (block == 0x60020000u) return esp_access_timg(hw, 1u, op, off, width, value);

    /* SYSTIMER (0x60023000) */
    if (block == 0x60023000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            switch (reg) {
                case 0x00u: v = hw->st_conf; break;
                case 0x04u: v = (1u << 29); break; /* UNIT0_VALUE_VALID */
                case 0x08u: v = (1u << 29); break;
                case 0x40u: v = (uint32_t)(hw->st_unit_val[0] >> 32) & 0xFFFFFu; break;
                case 0x44u: v = (uint32_t)hw->st_unit_val[0]; break;
                case 0x48u: v = (uint32_t)(hw->st_unit_val[1] >> 32) & 0xFFFFFu; break;
                case 0x4Cu: v = (uint32_t)hw->st_unit_val[1]; break;
                case 0x64u: v = hw->st_int_ena; break;
                case 0x68u: v = hw->st_int_raw; break;
                case 0x70u: v = hw->st_int_raw & hw->st_int_ena; break;
                default:
                    if (reg >= 0x1Cu && reg < 0x34u) {
                        unsigned t = (reg - 0x1Cu) >> 3;
                        v = ((reg - 0x1Cu) & 4u) ? (uint32_t)hw->st_target[t] : (uint32_t)(hw->st_target[t] >> 32);
                    } else if (reg >= 0x34u && reg < 0x40u) {
                        v = hw->st_target_conf[(reg - 0x34u) >> 2];
                    }
                    break;
            }
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        switch (reg) {
            case 0x00u: hw->st_conf = wv; break;
            case 0x64u: hw->st_int_ena = wv & 7u; break;
            case 0x6Cu: hw->st_int_raw &= ~wv; break;
            default:
                if (reg >= 0x1Cu && reg < 0x34u) {
                    unsigned t = (reg - 0x1Cu) >> 3;
                    if ((reg - 0x1Cu) & 4u)
                        hw->st_target[t] = (hw->st_target[t] & UINT64_C(0xFFFFF00000000)) | wv;
                    else
                        hw->st_target[t] = (hw->st_target[t] & 0xFFFFFFFFu) | ((uint64_t)(wv & 0xFFFFFu) << 32);
                } else if (reg >= 0x34u && reg < 0x40u) {
                    hw->st_target_conf[(reg - 0x34u) >> 2] = wv;
                }
                break;
        }
        for (unsigned t = 0u; t < 3u; ++t)
            esp_set_periph_irq(hw, ESP32C3_SRC_SYSTIMER_T0 + t, ((hw->st_int_raw & hw->st_int_ena) & (1u << t)) != 0u);
        return EMU_OK;
    }

    /* SPI0/1 (0x60002000/0x60003000) & SPI2 (0x60024000) */
    if (block == 0x60002000u || block == 0x60003000u || block == 0x60024000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u)
                v = hw->spi2_cmd & ~(1u << 24); /* USR self-clears */
            else if (reg == 0x04u)
                v = hw->spi2_addr;
            else if (reg == 0x08u)
                v = hw->spi2_ctrl;
            else if (reg == 0x10u)
                v = hw->spi2_user;
            else if (reg == 0x1Cu)
                v = hw->spi2_ms_dlen;
            else if (reg >= 0x98u && reg < 0xD8u)
                v = hw->spi2_w[(reg - 0x98u) >> 2];
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->spi2_cmd = wv & ~(1u << 24);
        else if (reg == 0x04u)
            hw->spi2_addr = wv;
        else if (reg == 0x08u)
            hw->spi2_ctrl = wv;
        else if (reg == 0x10u)
            hw->spi2_user = wv;
        else if (reg == 0x1Cu)
            hw->spi2_ms_dlen = wv;
        else if (reg >= 0x98u && reg < 0xD8u)
            hw->spi2_w[(reg - 0x98u) >> 2] = wv;
        return EMU_OK;
    }

    /* Hardware RNG (0x60026000) */
    if (block == 0x60026000u) {
        if (op == EMU_READ) {
            *value = esp_pack_read(esp_xorshift32(&hw->rng_state), off, width);
            return EMU_OK;
        }
        return EMU_OK;
    }

    /* TWAI / CAN (0x6002B000) */
    if (block == 0x6002B000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u)
                v = hw->twai_mode;
            else if (reg == 0x08u)
                v = hw->twai_sr;
            else if (reg == 0x0Cu) {
                v = hw->twai_ir;
                hw->twai_ir = 0u;
                esp_set_periph_irq(hw, ESP32C3_SRC_TWAI, 0);
            } else if (reg == 0x10u)
                v = hw->twai_ier;
            else if (reg >= 0x40u && reg < 0x74u)
                v = hw->twai_rx_buf[(reg - 0x40u) >> 2];
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->twai_mode = wv & 0xFu;
        else if (reg == 0x04u) {
            if (wv & ((1u << 0) | (1u << 4))) { /* TX_REQ or SELF_RX_REQ */
                if ((hw->twai_mode & (1u << 2)) || (wv & (1u << 4))) {
                    memcpy(hw->twai_rx_buf, hw->twai_tx_buf, sizeof(hw->twai_rx_buf));
                    hw->twai_sr |= 1u; /* RBS */
                    hw->twai_ir |= 3u; /* RI | TI */
                } else {
                    hw->twai_ir |= 2u; /* TI */
                }
                esp_set_periph_irq(hw, ESP32C3_SRC_TWAI, (hw->twai_ir & hw->twai_ier) != 0u);
            }
            if (wv & (1u << 2)) hw->twai_sr &= ~1u; /* Release RX buffer */
        } else if (reg == 0x10u)
            hw->twai_ier = wv & 0xFFu;
        else if (reg >= 0x40u && reg < 0x74u)
            hw->twai_tx_buf[(reg - 0x40u) >> 2] = (uint8_t)(wv & 0xFFu);
        return EMU_OK;
    }

    /* Reusable Wi-Fi (0x60033000) & BT (0x60031000) virtual interfaces */
    if (block == 0x60033000u || block == 0x60031000u) {
        esp_wifi_bt_t *wb = (block == 0x60033000u) ? &hw->wifi : &hw->bt;
        unsigned src = (block == 0x60033000u) ? ESP32C3_SRC_WIFI_MAC : ESP32C3_SRC_BT_BB;
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u)
                v = wb->ctrl;
            else if (reg == 0x04u)
                v = wb->attached ? (1u | (wb->rx_count ? 4u : 0u) | (wb->tx_count ? 2u : 0u)) : 0x80000000u;
            else if (reg == 0x08u)
                v = wb->int_raw;
            else if (reg == 0x0Cu)
                v = wb->int_ena;
            else if (reg == 0x10u)
                v = wb->rx_count ? wb->rx_len[wb->rx_tail] : 0u;
            else if (reg >= 0x100u && reg < 0x200u && wb->rx_count) {
                uint32_t bo = reg - 0x100u;
                memcpy(&v, &wb->rx_pkt[wb->rx_tail][bo], 4u);
            }
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            wb->ctrl = wv;
            if (!wb->attached) {
                wb->status = 0x80000000u; /* Explicit error: no radio attached */
            } else {
                if ((wv & 2u) && wb->tx_count < ESP_WIFI_QUEUE_DEPTH) { /* TX commit */
                    wb->tx_head = (wb->tx_head + 1u) % ESP_WIFI_QUEUE_DEPTH;
                    wb->tx_count++;
                    wb->int_raw |= 2u;
                }
                if ((wv & 4u) && wb->rx_count > 0u) { /* RX pop */
                    wb->rx_tail = (wb->rx_tail + 1u) % ESP_WIFI_QUEUE_DEPTH;
                    wb->rx_count--;
                }
            }
        } else if (reg == 0x08u)
            wb->int_raw &= ~wv;
        else if (reg == 0x0Cu)
            wb->int_ena = wv;
        else if (reg == 0x14u && wb->attached)
            wb->tx_len[wb->tx_head] = (uint16_t)(wv > ESP_WIFI_MAX_PKT ? ESP_WIFI_MAX_PKT : wv);
        else if (reg >= 0x200u && reg < 0x300u && wb->attached) {
            uint32_t bo = reg - 0x200u;
            memcpy(&wb->tx_pkt[wb->tx_head][bo], &wv, 4u);
        }
        esp_set_periph_irq(hw, src, (wb->int_raw & wb->int_ena) != 0u);
        return EMU_OK;
    }

    /* AES (0x6003A000) — real FIPS-197 AES-128 ECB */
    if (block == 0x6003A000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg < 0x20u)
                v = hw->aes_key[reg >> 2];
            else if (reg >= 0x20u && reg < 0x30u)
                v = hw->aes_text_in[(reg - 0x20u) >> 2];
            else if (reg >= 0x30u && reg < 0x40u)
                v = hw->aes_text_out[(reg - 0x30u) >> 2];
            else if (reg == 0x40u)
                v = hw->aes_mode;
            else if (reg == 0x4Cu)
                v = 0u; /* IDLE */
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg < 0x20u)
            hw->aes_key[reg >> 2] = wv;
        else if (reg >= 0x20u && reg < 0x30u)
            hw->aes_text_in[(reg - 0x20u) >> 2] = wv;
        else if (reg == 0x40u)
            hw->aes_mode = wv;
        else if (reg == 0x48u && (wv & 1u)) { /* TRIGGER */
            uint8_t k[16], in[16], out[16];
            memcpy(k, hw->aes_key, 16u);
            memcpy(in, hw->aes_text_in, 16u);
            emu_aes128_encrypt_block(k, in, out);
            memcpy(hw->aes_text_out, out, 16u);
        }
        return EMU_OK;
    }

    /* SHA (0x6003B000) — real FIPS 180-4 SHA-256 */
    if (block == 0x6003B000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u)
                v = hw->sha_mode;
            else if (reg == 0x18u)
                v = 0u; /* BUSY=0 */
            else if (reg >= 0x40u && reg < 0x60u)
                v = hw->sha_h[(reg - 0x40u) >> 2];
            else if (reg >= 0x80u && reg < 0xC0u)
                v = hw->sha_m[(reg - 0x80u) >> 2];
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->sha_mode = wv;
        else if (reg == 0x10u && (wv & 1u)) { /* START */
            esp_sha256_init(hw->sha_h);
            esp_sha256_compress(hw->sha_h, hw->sha_m);
        } else if (reg == 0x14u && (wv & 1u)) { /* CONTINUE */
            esp_sha256_compress(hw->sha_h, hw->sha_m);
        } else if (reg >= 0x80u && reg < 0xC0u)
            hw->sha_m[(reg - 0x80u) >> 2] = wv;
        return EMU_OK;
    }

    /* HMAC (0x6003E000) — real FIPS 198-1 HMAC-SHA256 using efuse_rd_sys[0..7] key */
    if (block == 0x6003E000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x060u)
                v = 0u; /* QUERY_ERROR = 0 */
            else if (reg == 0x064u)
                v = 0u; /* QUERY_BUSY = 0 */
            else if (reg >= 0x080u && reg < 0x0C0u)
                v = hw->hmac_msg[(reg - 0x080u) >> 2];
            else if (reg >= 0x0C0u && reg < 0x0E0u)
                v = hw->hmac_res[(reg - 0x0C0u) >> 2];
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x044u)
            hw->hmac_purpose = wv & 0xFu;
        else if (reg == 0x048u)
            hw->hmac_key_id = wv & 7u;
        else if (reg == 0x04Cu && (wv & 1u))
            esp_hmac_sha256_init(hw->hmac_inner_h, hw->efuse_rd_sys);
        else if (reg == 0x050u && (wv & 1u))
            esp_sha256_compress(hw->hmac_inner_h, hw->hmac_msg);
        else if (reg == 0x058u && (wv & 1u))
            esp_hmac_sha256_finish(hw->hmac_inner_h, hw->efuse_rd_sys, hw->hmac_res);
        else if (reg == 0x05Cu && (wv & 1u))
            memset(hw->hmac_res, 0, sizeof(hw->hmac_res));
        else if (reg >= 0x080u && reg < 0x0C0u)
            hw->hmac_msg[(reg - 0x080u) >> 2] = wv;
        return EMU_OK;
    }
    /* RSA (0x6003C000) — real big-integer MODEXP / MODMULT / MULT (up to 3072-bit / 96 words) */
    if (block == 0x6003C000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg < 0x180u)
                v = hw->rsa_m[reg >> 2];
            else if (reg >= 0x200u && reg < 0x380u)
                v = hw->rsa_z[(reg - 0x200u) >> 2];
            else if (reg >= 0x400u && reg < 0x580u)
                v = hw->rsa_y[(reg - 0x400u) >> 2];
            else if (reg >= 0x600u && reg < 0x780u)
                v = hw->rsa_x[(reg - 0x600u) >> 2];
            else if (reg == 0x800u)
                v = hw->rsa_m_prime;
            else if (reg == 0x804u)
                v = hw->rsa_mode;
            else if (reg == 0x808u || reg == 0x818u)
                v = 1u; /* QUERY_CLEAN = 1, QUERY_IDLE = 1 */
            else if (reg == 0x82Cu)
                v = hw->rsa_int_ena;
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg < 0x180u)
            hw->rsa_m[reg >> 2] = wv;
        else if (reg >= 0x200u && reg < 0x380u)
            hw->rsa_z[(reg - 0x200u) >> 2] = wv;
        else if (reg >= 0x400u && reg < 0x580u)
            hw->rsa_y[(reg - 0x400u) >> 2] = wv;
        else if (reg >= 0x600u && reg < 0x780u)
            hw->rsa_x[(reg - 0x600u) >> 2] = wv;
        else if (reg == 0x800u)
            hw->rsa_m_prime = wv;
        else if (reg == 0x804u)
            hw->rsa_mode = wv & 0x7Fu;
        else if (reg == 0x80Cu && (wv & 1u)) { /* SET_START_MODEXP: Z = X^Y mod M */
            uint32_t words = hw->rsa_mode + 1u;
            if (words > 96u) words = 96u;
            esp_rsa_modexp(hw->rsa_z, hw->rsa_x, hw->rsa_y, hw->rsa_m, words);
        } else if (reg == 0x810u && (wv & 1u)) { /* SET_START_MODMULT: Z = X*Y mod M */
            uint32_t words = hw->rsa_mode + 1u;
            if (words > 96u) words = 96u;
            esp_rsa_modmult(hw->rsa_z, hw->rsa_x, hw->rsa_y, hw->rsa_m, words);
        } else if (reg == 0x814u && (wv & 1u)) { /* SET_START_MULT: Z = X*Y */
            uint32_t words = (hw->rsa_mode + 1u) >> 1;
            if (words == 0u) words = 1u;
            if (words > 48u) words = 48u;
            esp_rsa_mult(hw->rsa_z, hw->rsa_x, hw->rsa_y, words);
        } else if (reg == 0x82Cu)
            hw->rsa_int_ena = wv & 1u;
        return EMU_OK;
    }
    /* Digital Signature (0x6003D000) is explicitly unimplemented: fall through to EMU_FAULT */

    /* GDMA (0x6003F000) — 3 channels */
    if (block == 0x6003F000u) {
        unsigned ch = (reg >= 0x070u && reg < 0x130u)   ? 0u
                      : (reg >= 0x130u && reg < 0x1F0u) ? 1u
                      : (reg >= 0x1F0u && reg < 0x2B0u) ? 2u
                                                        : 3u;
        if (ch < 3u) {
            uint32_t co = reg - (0x070u + ch * 0xC0u);
            if (op == EMU_READ) {
                uint32_t v = (co == 0x00u)   ? hw->gdma[ch].in_conf0
                             : (co == 0x14u) ? hw->gdma[ch].in_link
                             : (co == 0x60u) ? hw->gdma[ch].out_conf0
                             : (co == 0x74u) ? hw->gdma[ch].out_link
                                             : 0u;
                *value = esp_pack_read(v, off, width);
                return EMU_OK;
            }
            uint32_t wv = (uint32_t)*value;
            if (co == 0x00u)
                hw->gdma[ch].in_conf0 = wv;
            else if (co == 0x14u) {
                hw->gdma[ch].in_link = wv;
                if ((wv & (1u << 22)) && (hw->gdma[ch].out_link & (1u << 22))) esp_gdma_exec_m2m(hw, ch);
            } else if (co == 0x60u)
                hw->gdma[ch].out_conf0 = wv;
            else if (co == 0x74u) {
                hw->gdma[ch].out_link = wv;
                if ((wv & (1u << 22)) && (hw->gdma[ch].in_link & (1u << 22))) esp_gdma_exec_m2m(hw, ch);
            }
            return EMU_OK;
        }
        /* Interrupt registers at 0x000..0x02F */
        if (reg < 0x30u) {
            unsigned ic = reg >> 4, io = reg & 0xFu;
            if (op == EMU_READ) {
                uint32_t v = (io == 0x0u)   ? hw->gdma[ic].int_raw
                             : (io == 0x4u) ? (hw->gdma[ic].int_raw & hw->gdma[ic].int_ena)
                                            : hw->gdma[ic].int_ena;
                *value = esp_pack_read(v, off, width);
                return EMU_OK;
            }
            uint32_t wv = (uint32_t)*value;
            if (io == 0x8u)
                hw->gdma[ic].int_ena = wv;
            else if (io == 0xCu)
                hw->gdma[ic].int_raw &= ~wv;
            esp_set_periph_irq(hw, ESP32C3_SRC_GDMA_CH0 + ic, (hw->gdma[ic].int_raw & hw->gdma[ic].int_ena) != 0u);
            return EMU_OK;
        }
        if (op == EMU_READ) *value = 0u;
        return EMU_OK;
    }

    /* APB_SARADC + Temp Sensor (0x60040000) */
    if (block == 0x60040000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? hw->adc_ctrl
                         : (reg == 0x20u) ? hw->adc_onetime
                         : (reg == 0x2Cu) ? hw->adc_data
                         : (reg == 0x58u) ? (hw->temp_raw | (1u << 22))
                                          : 0u;
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->adc_ctrl = wv;
        else if (reg == 0x20u) {
            hw->adc_onetime = wv;
            if (wv & (1u << 29)) { /* ONETIME_START */
                unsigned ch = (wv >> 25) & 0xFu;
                uint32_t mv = (ch < 6u) ? hw->adc_ch_mv[ch] : 0u;
                if (mv > 3300u) mv = 3300u;
                hw->adc_data = ((mv * 4095u + 1650u) / 3300u) | (ch << 13);
            }
        }
        return EMU_OK;
    }

    /* USB Serial/JTAG (0x60043000) */
    if (block == 0x60043000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u) {
                int32_t b = esp_fifo_pop(&hw->usb_rx);
                v = b >= 0 ? (uint32_t)b : 0u;
            } else if (reg == 0x04u)
                v = (1u << 1) | (hw->usb_rx.count ? (1u << 2) : 0u); /* WR_BUF_FREE | RD_DATA_AVAIL */
            else if (reg == 0x08u)
                v = hw->usb_int_raw;
            else if (reg == 0x0Cu)
                v = hw->usb_int_raw & hw->usb_int_ena;
            else if (reg == 0x10u)
                v = hw->usb_int_ena;
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            esp_fifo_push(&hw->usb_tx, (uint8_t)(wv & 0xFFu));
        else if (reg == 0x04u)
            hw->usb_ep1_conf = wv;
        else if (reg == 0x10u)
            hw->usb_int_ena = wv;
        else if (reg == 0x14u)
            hw->usb_int_raw &= ~wv;
        esp_set_periph_irq(hw, ESP32C3_SRC_USB_JTAG, (hw->usb_int_raw & hw->usb_int_ena) != 0u);
        return EMU_OK;
    }

    /* SYSTEM (0x600C0000) */
    if (block == 0x600C0000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x08u)   ? hw->sys_cpu_per_conf
                         : (reg == 0x10u) ? hw->sys_perip_clk_en0
                         : (reg == 0x18u) ? hw->sys_perip_rst_en0
                                          : 0u;
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x08u)
            hw->sys_cpu_per_conf = wv;
        else if (reg == 0x10u)
            hw->sys_perip_clk_en0 = wv;
        else if (reg == 0x18u)
            hw->sys_perip_rst_en0 = wv;
        return EMU_OK;
    }

    /* INTERRUPT_CORE0 (0x600C2000) */
    if (block == 0x600C2000u) {
        if (reg < ESP32C3_NUM_PERIPH_IRQS * 4u) {
            unsigned src = reg >> 2;
            if (op == EMU_READ)
                *value = esp_pack_read(hw->irq_map[src], off, width);
            else {
                hw->irq_map[src] = (uint8_t)((uint32_t)*value & 0x1Fu);
                esp32c3_update_irqs(hw);
            }
            return EMU_OK;
        }
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x0F8u)
                v = (uint32_t)hw->periph_irq_pending;
            else if (reg == 0x0FCu)
                v = (uint32_t)(hw->periph_irq_pending >> 32);
            else if (reg == 0x104u)
                v = hw->cpu_irq_enable;
            else if (reg == 0x108u)
                v = hw->cpu_irq_type;
            else if (reg == 0x194u)
                v = hw->cpu_irq_thresh;
            else if (reg >= 0x118u && reg < 0x194u)
                v = hw->cpu_irq_prio[1u + ((reg - 0x118u) >> 2)];
            *value = esp_pack_read(v, off, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x104u) {
            hw->cpu_irq_enable = wv & 0xFFFFFFFEu;
            riscv_esp_intc_set_enable(hw->cpu, hw->cpu_irq_enable);
        } else if (reg == 0x108u)
            hw->cpu_irq_type = wv;
        else if (reg == 0x194u) {
            hw->cpu_irq_thresh = wv & 0xFu;
            riscv_esp_intc_set_thresh(hw->cpu, hw->cpu_irq_thresh);
        } else if (reg >= 0x118u && reg < 0x194u) {
            uint32_t line = 1u + ((reg - 0x118u) >> 2);
            hw->cpu_irq_prio[line] = (uint8_t)(wv & 0xFu);
            riscv_esp_intc_set_prio(hw->cpu, line, hw->cpu_irq_prio[line]);
        }
        esp32c3_update_irqs(hw);
        return EMU_OK;
    }

    /* EXTMEM Cache Ctrl (0x600C4000) & Flash MMU Table (0x600C5000) */
    if (block == 0x600C4000u) {
        if (op == EMU_READ)
            *value = esp_pack_read(reg == 0x00u ? hw->icache_ctrl : 0u, off, width);
        else if (reg == 0x00u)
            hw->icache_ctrl = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x600C5000u && reg < ESP32C3_MMU_ENTRIES * 4u) {
        unsigned idx = reg >> 2;
        if (op == EMU_READ)
            *value = esp_pack_read(hw->mmu_table[idx], off, width);
        else
            hw->mmu_table[idx] = (uint32_t)*value & 0x1FFu;
        return EMU_OK;
    }

    /* Unmapped ESP32-C3 peripheral address: fault explicitly (no silent stubs). */
    return EMU_FAULT;
}

static emu_result_t esp32c3_mmio_access(void *ctx, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    (void)core;
    esp32c3_device_t *hw = ctx;
    if (!hw || !value || address > UINT32_MAX) return EMU_FAULT;
    uint32_t addr = (uint32_t)address;
    if (addr >= ESP32C3_ROM_BASE && addr < ESP32C3_ROM_BASE + ESP32C3_ROM_SIZE) return esp_access_rom(hw, op, addr, width, value);
    if ((addr >= ESP32C3_ICACHE_BASE && addr < ESP32C3_ICACHE_BASE + ESP32C3_CACHE_WINDOW) ||
        (addr >= ESP32C3_DCACHE_BASE && addr < ESP32C3_DCACHE_BASE + ESP32C3_CACHE_WINDOW))
        return esp_access_flash_mmu(hw, op, addr, width, value);
    if (addr >= 0x60000000u && addr < 0x600D0000u) return esp_access_periph(hw, op, addr, width, value);
    return EMU_FAULT;
}

/* ── Timed Advance (SYSTIMER 16 MHz + TIMG0/1) ────────────────────────── */

static void esp32c3_advance_bus(void *ctx, const emu_bus_t *bus, uint64_t elapsed_ticks) {
    (void)bus;
    esp32c3_device_t *hw = ctx;
    if (!hw || elapsed_ticks == 0u) return;

    /* SYSTIMER runs at 16 MHz (1 tick per 10 CPU cycles at 160 MHz) */
    uint64_t st_tot = (uint64_t)hw->st_div_acc + elapsed_ticks;
    uint64_t st_steps = st_tot / 10u;
    hw->st_div_acc = (uint32_t)(st_tot % 10u);
    if (st_steps > 0u && (hw->st_conf & (1u << 30))) {
        uint64_t prev = hw->st_unit_val[0];
        hw->st_unit_val[0] = (prev + st_steps) & ((UINT64_C(1) << 52) - 1u);
        for (unsigned t = 0u; t < 3u; ++t) {
            if (!(hw->st_conf & (1u << (24u - t)))) continue; /* TARGETx_WORK_EN */
            uint64_t target = hw->st_target[t];
            if (prev < target && hw->st_unit_val[0] >= target) {
                hw->st_int_raw |= (1u << t);
                if (hw->st_target_conf[t] & (1u << 30)) { /* PERIOD_MODE */
                    uint64_t period = hw->st_target_conf[t] & 0x03FFFFFFu;
                    if (period) hw->st_target[t] += period;
                }
                esp_set_periph_irq(hw, ESP32C3_SRC_SYSTIMER_T0 + t, ((hw->st_int_raw & hw->st_int_ena) & (1u << t)) != 0u);
            }
        }
    }

    /* TIMG0 & TIMG1 T0 counters */
    for (unsigned g = 0u; g < 2u; ++g) {
        esp32c3_timg_t *tg = &hw->timg[g];
        if (!(tg->t0_config & (1u << 31))) continue; /* T0_EN */
        uint32_t div = (tg->t0_config >> 13) & 0xFFFFu;
        if (div == 0u)
            div = 65536u;
        else if (div == 1u)
            div = 2u;
        uint64_t tot = (uint64_t)tg->t0_div_acc + elapsed_ticks;
        uint64_t steps = tot / div;
        tg->t0_div_acc = (uint32_t)(tot % div);
        if (steps > 0u) {
            int up = (tg->t0_config & (1u << 30)) != 0u;
            uint64_t prev = tg->t0_cnt;
            tg->t0_cnt = up ? (prev + steps) : (prev >= steps ? prev - steps : 0u);
            if ((tg->t0_config & (1u << 10)) &&
                ((up && prev < tg->t0_alarm && tg->t0_cnt >= tg->t0_alarm) || (!up && prev > tg->t0_alarm && tg->t0_cnt <= tg->t0_alarm))) {
                tg->int_raw |= 1u;
                tg->t0_config &= ~(1u << 10);                             /* One-shot alarm clears ALARM_EN */
                if (tg->t0_config & (1u << 29)) tg->t0_cnt = tg->t0_load; /* AUTORELOAD */
                esp_set_periph_irq(hw, g == 0u ? ESP32C3_SRC_TG0_T0 : ESP32C3_SRC_TG1_T0, ((tg->int_raw & tg->int_ena) & 1u) != 0u);
            }
        }
    }
}

static void esp32c3_reset_cb(void *ctx) {
    esp32c3_device_t *hw = ctx;
    if (hw) esp32c3_device_reset(hw, 3u);
}

typedef struct {
    uint32_t magic;
    uint32_t version;
    esp32c3_device_t dev;
} esp32c3_snap_t;

static emu_result_t esp32c3_save_cb(const void *ctx, void *buf, size_t *size) {
    const esp32c3_device_t *hw = ctx;
    if (!hw || !size) return EMU_INVALID;
    if (!buf) {
        *size = sizeof(esp32c3_snap_t);
        return EMU_OK;
    }
    if (*size != sizeof(esp32c3_snap_t)) return EMU_INVALID;
    esp32c3_snap_t snap = {ESP32C3_SNAP_MAGIC, ESP32C3_SNAP_VERSION, *hw};
    snap.dev.machine = NULL;
    snap.dev.cpu = NULL;
    snap.dev.flash = NULL;
    snap.dev.rom = NULL;
    snap.dev.sram = NULL;
    memcpy(buf, &snap, sizeof(snap));
    return EMU_OK;
}

static emu_result_t esp32c3_restore_cb(void *ctx, const void *buf, size_t size) {
    esp32c3_device_t *hw = ctx;
    if (!hw || !buf || size != sizeof(esp32c3_snap_t)) return EMU_INVALID;
    esp32c3_snap_t snap;
    memcpy(&snap, buf, sizeof(snap));
    if (snap.magic != ESP32C3_SNAP_MAGIC || snap.version != ESP32C3_SNAP_VERSION) return EMU_INVALID;
    emu_machine_t *m = hw->machine;
    emu_riscv_cpu_t *cpu = hw->cpu;
    uint8_t *flash = hw->flash, *rom = hw->rom, *sram = hw->sram;
    *hw = snap.dev;
    hw->machine = m;
    hw->cpu = cpu;
    hw->flash = flash;
    hw->rom = rom;
    hw->sram = sram;
    return EMU_OK;
}

const emu_device_ops_t esp32c3_device_ops = {
    .access = esp32c3_mmio_access,
    .reset = esp32c3_reset_cb,
    .advance = NULL,
    .save = esp32c3_save_cb,
    .restore = esp32c3_restore_cb,
    .advance_bus = esp32c3_advance_bus,
    .prepare_core = NULL,
};

static emu_result_t esp32c3_noop_save(const void *ctx, void *buf, size_t *size) {
    (void)ctx;
    if (!size) return EMU_INVALID;
    if (!buf) {
        *size = 4u;
        return EMU_OK;
    }
    if (*size != 4u) return EMU_INVALID;
    uint32_t tag = ESP32C3_SNAP_MAGIC;
    memcpy(buf, &tag, 4u);
    return EMU_OK;
}

static emu_result_t esp32c3_noop_restore(void *ctx, const void *buf, size_t size) {
    (void)ctx;
    if (!buf || size != 4u) return EMU_INVALID;
    uint32_t tag = 0u;
    memcpy(&tag, buf, 4u);
    return tag == ESP32C3_SNAP_MAGIC ? EMU_OK : EMU_INVALID;
}

const emu_device_ops_t esp32c3_flash_ops = {
    .access = esp32c3_mmio_access,
    .reset = NULL,
    .advance = NULL,
    .save = esp32c3_noop_save,
    .restore = esp32c3_noop_restore,
    .advance_bus = NULL,
    .prepare_core = NULL,
};
