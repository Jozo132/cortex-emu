/* SPDX-License-Identifier: MIT */
#include "esp32_device.h"
#include "emu_machine_internal.h"
#include <string.h>

#define ESP32_SNAP_MAGIC 0x45533332u
#define ESP32_SNAP_VERSION 1u

static inline uint32_t esp32_pack(uint32_t v, uint32_t addr, unsigned width) {
    uint32_t sh = (addr & 3u) * 8u;
    uint32_t mask = (width == 1u) ? 0xFFu : (width == 2u) ? 0xFFFFu : 0xFFFFFFFFu;
    return (v >> sh) & mask;
}

void esp32_route_irq(esp32_device_t *hw, uint32_t src, int asserted) {
    if (!hw || src >= ESP32_NUM_INTR_SRC) return;
    for (uint32_t c = 0u; c < hw->core_count && c < 2u; ++c) {
        if (!hw->cpu[c]) continue;
        uint8_t line = hw->intr_map[c][src];
        if (line < 32u && line != 6u && line != 7u && line != 11u && line != 15u && line != 16u)
            xtensa_cpu_interrupt(hw->cpu[c], line, asserted);
    }
}

void esp32_device_init(esp32_device_t *hw, uint32_t cores, uint8_t *flash, uint32_t flash_size, uint8_t *psram, uint32_t psram_size,
                       uint8_t *rom, uint8_t *dram, uint8_t *iram, uint8_t *rtc_fast, uint8_t *rtc_slow, uint32_t hz) {
    memset(hw, 0, sizeof(*hw));
    hw->core_count = cores;
    hw->cpu_hz = hz;
    hw->flash = flash;
    hw->flash_size = flash_size;
    hw->psram = psram;
    hw->psram_size = psram_size;
    hw->rom = rom;
    hw->dram = dram;
    hw->iram = iram;
    hw->rtc_fast = rtc_fast;
    hw->rtc_slow = rtc_slow;
    hw->efuse_blk0[1] = 0x240AC401u;
    hw->efuse_blk0[2] = 0x00001234u;
    hw->rng_state = 0xE532910Du;
    memset(hw->rom, 0xFF, ESP32_ROM_SIZE);
    esp32_device_reset(hw);
}

void esp32_device_reset(esp32_device_t *hw) {
    hw->appcpu_ctrl_a = 1u; /* APP_CPU held in reset until PRO_CPU releases it */
    hw->appcpu_ctrl_b = 0u;
    hw->appcpu_ctrl_c = 0u;
    hw->appcpu_ctrl_d = 0x40000400u;
    hw->perip_clk_en = 0xFFFFFFFFu;
    hw->perip_rst_en = 0u;
    memset(hw->cpu_intr_from_cpu, 0, sizeof(hw->cpu_intr_from_cpu));
    memset(hw->intr_map, 6, sizeof(hw->intr_map)); /* 6 = disabled/unrouted on ESP32 */
    for (uint32_t i = 0u; i < ESP32_MMU_ENTRIES; ++i) {
        hw->mmu_pro[i] = i;
        hw->mmu_app[i] = i;
    }
    memset(hw->uart_tx, 0, sizeof(hw->uart_tx));
    memset(hw->uart_rx, 0, sizeof(hw->uart_rx));
    memset(hw->uart_int_raw, 0, sizeof(hw->uart_int_raw));
    memset(hw->uart_int_ena, 0, sizeof(hw->uart_int_ena));
    hw->gpio_out = hw->gpio_out1 = hw->gpio_enable = hw->gpio_enable1 = 0u;
    hw->gpio_status = hw->gpio_status1 = 0u;
    hw->gpio_prev_in = hw->gpio_ext_levels & hw->gpio_ext_mask;
    hw->gpio_prev_in1 = hw->gpio_ext_levels1 & hw->gpio_ext_mask1;
    memset(hw->timg, 0, sizeof(hw->timg));
    hw->wifi.status = hw->wifi.attached ? 1u : 0x80000000u;
    hw->bt.status = hw->bt.attached ? 1u : 0x80000000u;
}

static uint32_t esp32_gpio_in_lo(const esp32_device_t *hw) {
    return (hw->gpio_out & hw->gpio_enable) | ((hw->gpio_ext_levels & hw->gpio_ext_mask) & ~hw->gpio_enable);
}

static uint32_t esp32_gpio_in_hi(const esp32_device_t *hw) {
    return ((hw->gpio_out1 & hw->gpio_enable1) | ((hw->gpio_ext_levels1 & hw->gpio_ext_mask1) & ~hw->gpio_enable1)) & 0xFFu;
}

void esp32_gpio_update(esp32_device_t *hw) {
    uint32_t cur0 = esp32_gpio_in_lo(hw), diff0 = cur0 ^ hw->gpio_prev_in;
    uint32_t cur1 = esp32_gpio_in_hi(hw), diff1 = cur1 ^ hw->gpio_prev_in1;
    hw->gpio_prev_in = cur0;
    hw->gpio_prev_in1 = cur1;
    for (unsigned p = 0u; p < 40u; ++p) {
        uint32_t itype = (hw->gpio_pin[p] >> 7) & 7u;
        uint32_t bit = 1u << (p & 31u);
        uint32_t c = (p < 32u) ? (cur0 & bit) : (cur1 & bit);
        uint32_t d = (p < 32u) ? (diff0 & bit) : (diff1 & bit);
        int fire = (itype == 1u && d && c) || (itype == 2u && d && !c) || (itype == 3u && d) || (itype == 4u && !c) || (itype == 5u && c);
        if (fire) {
            if (p < 32u)
                hw->gpio_status |= bit;
            else
                hw->gpio_status1 |= bit;
        }
    }
    esp32_route_irq(hw, ESP32_SRC_GPIO, (hw->gpio_status | hw->gpio_status1) != 0u);
}

static void esp32_update_appcpu(esp32_device_t *hw) {
    if (hw->core_count < 2u || !hw->cpu[1]) return;
    int run = ((hw->appcpu_ctrl_a & 1u) == 0u) && ((hw->appcpu_ctrl_b & 1u) != 0u) && ((hw->appcpu_ctrl_c & 1u) == 0u);
    if (run && hw->cpu[1]->run_state == EMU_SLEEPING) {
        hw->cpu[1]->pc = hw->appcpu_ctrl_d;
        hw->cpu[1]->run_state = EMU_RUNNING;
    } else if (!run && hw->cpu[1]->run_state == EMU_RUNNING) {
        hw->cpu[1]->run_state = EMU_SLEEPING;
    }
}

static emu_result_t esp32_access_periph(esp32_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    uint32_t block = addr & 0xFFFFF000u;
    uint32_t reg = addr & 0x00000FFCu;

    /* DPORT (0x3FF00000) */
    if (block == 0x3FF00000u) {
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x02Cu)
                v = hw->appcpu_ctrl_a;
            else if (reg == 0x030u)
                v = hw->appcpu_ctrl_b;
            else if (reg == 0x034u)
                v = hw->appcpu_ctrl_c;
            else if (reg == 0x038u)
                v = hw->appcpu_ctrl_d;
            else if (reg == 0x0C0u)
                v = hw->perip_clk_en;
            else if (reg == 0x0C4u)
                v = hw->perip_rst_en;
            else if (reg >= 0x0DCu && reg <= 0x0E8u)
                v = hw->cpu_intr_from_cpu[(reg - 0x0DCu) >> 2];
            else if (reg >= 0x104u && reg < 0x104u + ESP32_NUM_INTR_SRC * 4u)
                v = hw->intr_map[0][(reg - 0x104u) >> 2];
            else if (reg >= 0x218u && reg < 0x218u + ESP32_NUM_INTR_SRC * 4u)
                v = hw->intr_map[1][(reg - 0x218u) >> 2];
            *value = esp32_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x02Cu) {
            hw->appcpu_ctrl_a = wv;
            esp32_update_appcpu(hw);
        } else if (reg == 0x030u) {
            hw->appcpu_ctrl_b = wv;
            esp32_update_appcpu(hw);
        } else if (reg == 0x034u) {
            hw->appcpu_ctrl_c = wv;
            esp32_update_appcpu(hw);
        } else if (reg == 0x038u)
            hw->appcpu_ctrl_d = wv;
        else if (reg == 0x0C0u)
            hw->perip_clk_en = wv;
        else if (reg == 0x0C4u)
            hw->perip_rst_en = wv;
        else if (reg >= 0x0DCu && reg <= 0x0E8u) {
            uint32_t i = (reg - 0x0DCu) >> 2;
            hw->cpu_intr_from_cpu[i] = wv & 1u;
            esp32_route_irq(hw, ESP32_SRC_CPU_FROM_CPU0 + i, (wv & 1u) != 0u);
        } else if (reg >= 0x104u && reg < 0x104u + ESP32_NUM_INTR_SRC * 4u)
            hw->intr_map[0][(reg - 0x104u) >> 2] = (uint8_t)(wv & 0x1Fu);
        else if (reg >= 0x218u && reg < 0x218u + ESP32_NUM_INTR_SRC * 4u)
            hw->intr_map[1][(reg - 0x218u) >> 2] = (uint8_t)(wv & 0x1Fu);
        return EMU_OK;
    }

    /* AES (0x3FF01000) via esp_common */
    if (block == 0x3FF01000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x04u)                  ? 1u
                         : (reg == 0x08u)                ? hw->aes_mode
                         : (reg >= 0x10u && reg < 0x30u) ? hw->aes_key[(reg - 0x10u) >> 2]
                         : (reg >= 0x30u && reg < 0x40u) ? hw->aes_text[(reg - 0x30u) >> 2]
                                                         : 0u;
            *value = esp32_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u && (wv & 1u)) {
            uint8_t key[16], blk[16], out[16];
            for (unsigned i = 0u; i < 4u; ++i) {
                key[i * 4u] = (uint8_t)(hw->aes_key[i] >> 24);
                key[i * 4u + 1u] = (uint8_t)(hw->aes_key[i] >> 16);
                key[i * 4u + 2u] = (uint8_t)(hw->aes_key[i] >> 8);
                key[i * 4u + 3u] = (uint8_t)hw->aes_key[i];
                blk[i * 4u] = (uint8_t)(hw->aes_text[i] >> 24);
                blk[i * 4u + 1u] = (uint8_t)(hw->aes_text[i] >> 16);
                blk[i * 4u + 2u] = (uint8_t)(hw->aes_text[i] >> 8);
                blk[i * 4u + 3u] = (uint8_t)hw->aes_text[i];
            }
            esp_aes128_encrypt_block(key, blk, out);
            for (unsigned i = 0u; i < 4u; ++i)
                hw->aes_text[i] = ((uint32_t)out[i * 4u] << 24) | ((uint32_t)out[i * 4u + 1u] << 16) | ((uint32_t)out[i * 4u + 2u] << 8) |
                                  out[i * 4u + 3u];
        } else if (reg == 0x08u)
            hw->aes_mode = wv;
        else if (reg >= 0x10u && reg < 0x30u)
            hw->aes_key[(reg - 0x10u) >> 2] = wv;
        else if (reg >= 0x30u && reg < 0x40u)
            hw->aes_text[(reg - 0x30u) >> 2] = wv;
        return EMU_OK;
    }

    /* RSA (0x3FF02000): honestly unimplemented -> explicit EMU_FAULT */
    if (block == 0x3FF02000u) return EMU_FAULT;

    /* SHA (0x3FF03000) via esp_common */
    if (block == 0x3FF03000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg < 0x80u) ? hw->sha_text[reg >> 2] : (reg == 0x9Cu || reg == 0xACu) ? 0u : 0u;
            *value = esp32_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg < 0x80u)
            hw->sha_text[reg >> 2] = wv;
        else if (reg == 0x90u && (wv & 1u)) { /* SHA256_START */
            esp_sha256_init(hw->sha_hash);
            esp_sha256_compress(hw->sha_hash, hw->sha_text);
            memcpy(hw->sha_text, hw->sha_hash, 32u);
        } else if (reg == 0x94u && (wv & 1u)) { /* SHA256_CONTINUE */
            esp_sha256_compress(hw->sha_hash, hw->sha_text);
            memcpy(hw->sha_text, hw->sha_hash, 32u);
        }
        return EMU_OK;
    }

    /* Flash MMU tables (PRO: 0x3FF10000, APP: 0x3FF12000) */
    if (block == 0x3FF10000u || block == 0x3FF12000u) {
        uint32_t *tbl = (block == 0x3FF10000u) ? hw->mmu_pro : hw->mmu_app;
        uint32_t idx = reg >> 2;
        if (idx >= ESP32_MMU_ENTRIES) return EMU_FAULT;
        if (op == EMU_READ)
            *value = esp32_pack(tbl[idx], addr, width);
        else
            tbl[idx] = (uint32_t)*value;
        return EMU_OK;
    }

    /* UART0 (0x3FF40000), UART1 (0x3FF50000), UART2 (0x3FF6E000) */
    if (block == 0x3FF40000u || block == 0x3FF50000u || block == 0x3FF6E000u) {
        unsigned u = (block == 0x3FF40000u) ? 0u : (block == 0x3FF50000u) ? 1u : 2u;
        if (op == EMU_READ) {
            uint32_t v = 0u;
            if (reg == 0x00u) {
                int32_t b = esp_fifo_pop(&hw->uart_rx[u]);
                v = b >= 0 ? (uint32_t)b : 0u;
            } else if (reg == 0x04u)
                v = hw->uart_int_raw[u];
            else if (reg == 0x08u)
                v = hw->uart_int_raw[u] & hw->uart_int_ena[u];
            else if (reg == 0x0Cu)
                v = hw->uart_int_ena[u];
            else if (reg == 0x14u)
                v = hw->uart_clkdiv[u];
            else if (reg == 0x1Cu)
                v = (hw->uart_rx[u].count & 0xFFu) | ((hw->uart_tx[u].count & 0xFFu) << 16);
            else if (reg == 0x20u)
                v = hw->uart_conf0[u];
            *value = esp32_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            esp_fifo_push(&hw->uart_tx[u], (uint8_t)(wv & 0xFFu));
            hw->uart_int_raw[u] |= (1u << 1);
        } else if (reg == 0x0Cu)
            hw->uart_int_ena[u] = wv;
        else if (reg == 0x10u)
            hw->uart_int_raw[u] &= ~wv;
        else if (reg == 0x14u)
            hw->uart_clkdiv[u] = wv;
        else if (reg == 0x20u)
            hw->uart_conf0[u] = wv;
        esp32_route_irq(hw, ESP32_SRC_UART0 + u, (hw->uart_int_raw[u] & hw->uart_int_ena[u]) != 0u);
        return EMU_OK;
    }

    /* SPI0..3 (0x3FF43000, 0x3FF42000, 0x3FF64000, 0x3FF65000) */
    if (block == 0x3FF43000u || block == 0x3FF42000u || block == 0x3FF64000u || block == 0x3FF65000u) {
        unsigned s = (block == 0x3FF43000u) ? 0u : (block == 0x3FF42000u) ? 1u : (block == 0x3FF64000u) ? 2u : 3u;
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)                  ? (hw->spi_cmd[s] & ~(1u << 18))
                         : (reg == 0x08u)                ? hw->spi_ctrl[s]
                         : (reg == 0x1Cu)                ? hw->spi_user[s]
                         : (reg >= 0x80u && reg < 0xC0u) ? hw->spi_w[s][(reg - 0x80u) >> 2]
                                                         : 0u;
            *value = esp32_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->spi_cmd[s] = wv & ~(1u << 18);
        else if (reg == 0x08u)
            hw->spi_ctrl[s] = wv;
        else if (reg == 0x1Cu)
            hw->spi_user[s] = wv;
        else if (reg >= 0x80u && reg < 0xC0u)
            hw->spi_w[s][(reg - 0x80u) >> 2] = wv;
        return EMU_OK;
    }

    /* GPIO (0x3FF44000) */
    if (block == 0x3FF44000u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x04u)                             ? hw->gpio_out
                         : (reg == 0x10u)                           ? hw->gpio_out1
                         : (reg == 0x20u)                           ? hw->gpio_enable
                         : (reg == 0x2Cu)                           ? hw->gpio_enable1
                         : (reg == 0x3Cu)                           ? esp32_gpio_in_lo(hw)
                         : (reg == 0x40u)                           ? esp32_gpio_in_hi(hw)
                         : (reg == 0x44u)                           ? hw->gpio_status
                         : (reg == 0x50u)                           ? hw->gpio_status1
                         : (reg >= 0x88u && reg < 0x88u + 40u * 4u) ? hw->gpio_pin[(reg - 0x88u) >> 2]
                                                                    : 0u;
            *value = esp32_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x04u)
            hw->gpio_out = wv;
        else if (reg == 0x08u)
            hw->gpio_out |= wv;
        else if (reg == 0x0Cu)
            hw->gpio_out &= ~wv;
        else if (reg == 0x10u)
            hw->gpio_out1 = wv & 0xFFu;
        else if (reg == 0x14u)
            hw->gpio_out1 |= (wv & 0xFFu);
        else if (reg == 0x18u)
            hw->gpio_out1 &= ~wv;
        else if (reg == 0x20u)
            hw->gpio_enable = wv;
        else if (reg == 0x24u)
            hw->gpio_enable |= wv;
        else if (reg == 0x28u)
            hw->gpio_enable &= ~wv;
        else if (reg == 0x2Cu)
            hw->gpio_enable1 = wv & 0xFFu;
        else if (reg == 0x30u)
            hw->gpio_enable1 |= (wv & 0xFFu);
        else if (reg == 0x34u)
            hw->gpio_enable1 &= ~wv;
        else if (reg == 0x4Cu)
            hw->gpio_status &= ~wv;
        else if (reg == 0x58u)
            hw->gpio_status1 &= ~wv;
        else if (reg >= 0x88u && reg < 0x88u + 40u * 4u)
            hw->gpio_pin[(reg - 0x88u) >> 2] = wv;
        esp32_gpio_update(hw);
        return EMU_OK;
    }

    /* RTC_CNTL (0x3FF48000) & SENS ADC/DAC (0x3FF48800) */
    if (block == 0x3FF48000u) {
        if (reg >= 0x800u) {
            uint32_t sreg = reg - 0x800u;
            if (op == EMU_READ) {
                uint32_t v = (sreg == 0x054u) ? ((hw->adc_mv[0] * 4095u) / 3300u) | (1u << 16) : hw->sens_ctrl;
                *value = esp32_pack(v, addr, width);
                return EMU_OK;
            }
            if (sreg == 0x098u) {
                hw->dac_val[0] = ((uint32_t)*value >> 19) & 0xFFu;
                hw->dac_val[1] = ((uint32_t)*value >> 11) & 0xFFu;
            } else
                hw->sens_ctrl = (uint32_t)*value;
            return EMU_OK;
        }
        if (op == EMU_READ)
            *value = esp32_pack(reg == 0x00u ? hw->rtc_cntl_options : hw->rtc_cntl_state, addr, width);
        else if (reg == 0x00u)
            hw->rtc_cntl_options = (uint32_t)*value;
        else
            hw->rtc_cntl_state = (uint32_t)*value;
        return EMU_OK;
    }

    /* IO_MUX (0x3FF49000) */
    if (block == 0x3FF49000u && (reg >> 2) < 40u) {
        if (op == EMU_READ)
            *value = esp32_pack(hw->iomux[reg >> 2], addr, width);
        else
            hw->iomux[reg >> 2] = (uint32_t)*value;
        return EMU_OK;
    }

    /* TIMG0 (0x3FF5F000) & TIMG1 (0x3FF60000) */
    if (block == 0x3FF5F000u || block == 0x3FF60000u) {
        unsigned g = (block == 0x3FF60000u) ? 1u : 0u;
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? hw->timg[g].t0_config
                         : (reg == 0x04u) ? (uint32_t)hw->timg[g].t0_cnt
                         : (reg == 0x08u) ? (uint32_t)(hw->timg[g].t0_cnt >> 32)
                         : (reg == 0x10u) ? hw->timg[g].t0_alarmlo
                         : (reg == 0x14u) ? hw->timg[g].t0_alarmhi
                         : (reg == 0x48u) ? hw->timg[g].wdt_config0
                         : (reg == 0x98u) ? hw->timg[g].int_ena
                         : (reg == 0x9Cu) ? hw->timg[g].int_raw
                         : (reg == 0xA0u) ? (hw->timg[g].int_raw & hw->timg[g].int_ena)
                                          : 0u;
            *value = esp32_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->timg[g].t0_config = wv;
        else if (reg == 0x10u)
            hw->timg[g].t0_alarmlo = wv;
        else if (reg == 0x14u)
            hw->timg[g].t0_alarmhi = wv;
        else if (reg == 0x18u)
            hw->timg[g].t0_loadlo = wv;
        else if (reg == 0x1Cu)
            hw->timg[g].t0_loadhi = wv;
        else if (reg == 0x20u)
            hw->timg[g].t0_cnt = ((uint64_t)hw->timg[g].t0_loadhi << 32) | hw->timg[g].t0_loadlo;
        else if (reg == 0x48u)
            hw->timg[g].wdt_config0 = wv;
        else if (reg == 0x64u)
            hw->timg[g].wdt_wprotect = wv;
        else if (reg == 0x98u)
            hw->timg[g].int_ena = wv;
        else if (reg == 0xA4u)
            hw->timg[g].int_raw &= ~wv;
        esp32_route_irq(hw, g ? ESP32_SRC_TIMG1_T0 : ESP32_SRC_TIMG0_T0, (hw->timg[g].int_raw & hw->timg[g].int_ena) != 0u);
        return EMU_OK;
    }

    /* LEDC (0x3FF59000), MCPWM0/1 (0x3FF5E000/0x3FF6C000), RMT (0x3FF56000), PCNT (0x3FF57000) */
    if (block == 0x3FF59000u) {
        unsigned ch = (reg >> 4) & 15u;
        if (op == EMU_READ)
            *value = esp32_pack((reg & 0xCu) == 0x4u ? hw->ledc_ch_duty[ch] : hw->ledc_ch_conf[ch], addr, width);
        else if ((reg & 0xCu) == 0x4u)
            hw->ledc_ch_duty[ch] = (uint32_t)*value;
        else
            hw->ledc_ch_conf[ch] = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x3FF5E000u || block == 0x3FF6C000u) {
        unsigned m = (block == 0x3FF6C000u) ? 1u : 0u;
        unsigned i = (reg >> 2) & 7u;
        if (op == EMU_READ)
            *value = esp32_pack(hw->mcpwm_cfg[m][i], addr, width);
        else
            hw->mcpwm_cfg[m][i] = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x3FF56000u) {
        unsigned i = (reg >> 2) & 7u;
        if (op == EMU_READ)
            *value = esp32_pack(hw->rmt_ch_conf[i], addr, width);
        else
            hw->rmt_ch_conf[i] = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x3FF57000u) {
        unsigned i = (reg >> 2) & 7u;
        if (op == EMU_READ)
            *value = esp32_pack(reg >= 0x60u ? hw->pcnt_cnt[i] : hw->pcnt_conf[i], addr, width);
        else
            hw->pcnt_conf[i] = (uint32_t)*value;
        return EMU_OK;
    }

    /* I2C0/1 (0x3FF53000/0x3FF67000), I2S0/1 (0x3FF4F000/0x3FF6D000), TWAI (0x3FF6B000), SDMMC (0x3FF68000), EMAC (0x3FF69000) */
    if (block == 0x3FF53000u || block == 0x3FF67000u) {
        unsigned i = (block == 0x3FF67000u) ? 1u : 0u;
        if (op == EMU_READ)
            *value = esp32_pack(reg == 0x08u ? hw->i2c_sr[i] : hw->i2c_ctr[i], addr, width);
        else
            hw->i2c_ctr[i] = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x3FF4F000u || block == 0x3FF6D000u) {
        unsigned i = (block == 0x3FF6D000u) ? 1u : 0u;
        if (op == EMU_READ)
            *value = esp32_pack(hw->i2s_conf[i], addr, width);
        else
            hw->i2s_conf[i] = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x3FF6B000u) {
        if (op == EMU_READ)
            *value = esp32_pack(reg == 0x08u ? hw->twai_status : hw->twai_mode, addr, width);
        else
            hw->twai_mode = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x3FF68000u) {
        if (op == EMU_READ)
            *value = esp32_pack(hw->sdmmc_ctrl, addr, width);
        else
            hw->sdmmc_ctrl = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x3FF69000u) {
        if (op == EMU_READ)
            *value = esp32_pack(hw->emac_ctrl, addr, width);
        else
            hw->emac_ctrl = (uint32_t)*value;
        return EMU_OK;
    }

    /* EFUSE (0x3FF5A000), Wi-Fi (0x3FF73000), BT (0x3FF71000), RNG (0x3FF75000) */
    if (block == 0x3FF5A000u && (reg >> 2) < 8u) {
        if (op == EMU_READ) *value = esp32_pack(hw->efuse_blk0[reg >> 2], addr, width);
        return EMU_OK;
    }
    if (block == 0x3FF73000u || block == 0x3FF71000u) {
        esp_wifi_bt_t *w = (block == 0x3FF73000u) ? &hw->wifi : &hw->bt;
        if (op == EMU_READ)
            *value = esp32_pack(reg == 0x00u ? w->ctrl : (w->attached ? 1u : 0x80000000u), addr, width);
        else if (reg == 0x00u)
            w->ctrl = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x3FF75000u && reg == 0x144u) {
        if (op == EMU_READ) {
            hw->rng_state ^= hw->rng_state << 13;
            hw->rng_state ^= hw->rng_state >> 17;
            hw->rng_state ^= hw->rng_state << 5;
            *value = esp32_pack(hw->rng_state, addr, width);
            return EMU_OK;
        }
        return EMU_OK;
    }

    /* Unmapped peripheral address (including absent USB Serial/JTAG on original ESP32): explicit EMU_FAULT */
    return EMU_FAULT;
}

static emu_result_t esp32_mmio_access(void *ctx, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    esp32_device_t *hw = ctx;
    if (!hw || !value || address > UINT32_MAX) return EMU_FAULT;
    uint32_t addr = (uint32_t)address;

    /* ROM (0x40000000..0x4006FFFF) */
    if (addr >= ESP32_ROM_BASE && addr < ESP32_ROM_BASE + ESP32_ROM_SIZE) {
        if (!hw->rom_loaded) {
            hw->rom_missing = 1u;
            return EMU_FAULT;
        }
        if (op == EMU_WRITE) return EMU_FAULT;
        uint32_t off = addr - ESP32_ROM_BASE;
        if (off + width > ESP32_ROM_SIZE) return EMU_FAULT;
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->rom[off + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }

    /* MMU-translated DCache (0x3F400000) & ICache (0x400D0000) Flash XIP windows */
    if ((addr >= ESP32_DCACHE_XIP_BASE && addr < ESP32_DCACHE_XIP_BASE + ESP32_DCACHE_XIP_SIZE) ||
        (addr >= ESP32_ICACHE_XIP_BASE && addr < ESP32_ICACHE_XIP_BASE + ESP32_ICACHE_XIP_SIZE)) {
        if (op == EMU_WRITE) return EMU_FAULT;
        uint32_t base = (addr >= ESP32_ICACHE_XIP_BASE) ? ESP32_ICACHE_XIP_BASE : ESP32_DCACHE_XIP_BASE;
        uint32_t rel = addr - base;
        uint32_t slot = rel >> 16;
        const uint32_t *mmu = (core == 1u) ? hw->mmu_app : hw->mmu_pro;
        uint32_t entry = (slot < ESP32_MMU_ENTRIES) ? mmu[slot] : 0x100u;
        if (entry & 0x100u) return EMU_FAULT; /* invalid MMU entry */
        uint32_t foff = ((entry & 0xFFu) << 16) | (rel & 0xFFFFu);
        if (foff + width > hw->flash_size) return EMU_FAULT;
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->flash[foff + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }

    /* Optional PSRAM (0x3F800000) */
    if (addr >= ESP32_PSRAM_BASE && addr < ESP32_PSRAM_BASE + ESP32_PSRAM_SIZE) {
        if (!hw->psram || addr - ESP32_PSRAM_BASE + width > hw->psram_size) return EMU_FAULT;
        uint32_t off = addr - ESP32_PSRAM_BASE;
        if (op == EMU_READ) {
            uint64_t v = 0u;
            for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->psram[off + i] << (8u * i);
            *value = v;
        } else {
            for (unsigned i = 0u; i < width; ++i) hw->psram[off + i] = (uint8_t)(*value >> (8u * i));
        }
        return EMU_OK;
    }

    /* RTC FAST alias at 0x400C0000 */
    if (addr >= ESP32_RTC_FAST_I_BASE && addr < ESP32_RTC_FAST_I_BASE + ESP32_RTC_FAST_SIZE) {
        uint32_t off = addr - ESP32_RTC_FAST_I_BASE;
        if (off + width > ESP32_RTC_FAST_SIZE) return EMU_FAULT;
        if (op == EMU_READ) {
            uint64_t v = 0u;
            for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->rtc_fast[off + i] << (8u * i);
            *value = v;
        } else {
            for (unsigned i = 0u; i < width; ++i) hw->rtc_fast[off + i] = (uint8_t)(*value >> (8u * i));
        }
        return EMU_OK;
    }

    return esp32_access_periph(hw, op, addr, width, value);
}

static void esp32_advance_bus(void *ctx, const emu_bus_t *bus, uint64_t elapsed_ticks) {
    (void)bus;
    esp32_device_t *hw = ctx;
    if (!hw || !elapsed_ticks) return;
    for (unsigned g = 0u; g < 2u; ++g) {
        if (!(hw->timg[g].t0_config & (1u << 31))) continue;
        uint32_t div = (hw->timg[g].t0_config >> 13) & 0xFFFFu;
        if (div < 2u) div = 2u;
        uint64_t tot = (uint64_t)hw->timg[g].t0_div_acc + elapsed_ticks;
        uint64_t steps = tot / div;
        hw->timg[g].t0_div_acc = (uint32_t)(tot % div);
        if (steps > 0u) {
            uint64_t prev = hw->timg[g].t0_cnt;
            hw->timg[g].t0_cnt = (hw->timg[g].t0_config & (1u << 30)) ? (prev + steps) : (prev >= steps ? prev - steps : 0u);
            uint64_t alarm = ((uint64_t)hw->timg[g].t0_alarmhi << 32) | hw->timg[g].t0_alarmlo;
            if ((hw->timg[g].t0_config & (1u << 10)) && prev < alarm && hw->timg[g].t0_cnt >= alarm) {
                hw->timg[g].int_raw |= 1u;
                if (hw->timg[g].t0_config & (1u << 29))
                    hw->timg[g].t0_cnt = ((uint64_t)hw->timg[g].t0_loadhi << 32) | hw->timg[g].t0_loadlo;
                esp32_route_irq(hw, g ? ESP32_SRC_TIMG1_T0 : ESP32_SRC_TIMG0_T0, (hw->timg[g].int_raw & hw->timg[g].int_ena) != 0u);
            }
        }
    }
}

static void esp32_reset_cb(void *ctx) {
    if (ctx) esp32_device_reset(ctx);
}

typedef struct {
    uint32_t magic, version;
    esp32_device_t dev;
} esp32_snap_t;

static emu_result_t esp32_save_cb(const void *ctx, void *buf, size_t *size) {
    const esp32_device_t *hw = ctx;
    if (!hw || !size) return EMU_INVALID;
    if (!buf) {
        *size = sizeof(esp32_snap_t);
        return EMU_OK;
    }
    if (*size != sizeof(esp32_snap_t)) return EMU_INVALID;
    esp32_snap_t s = {ESP32_SNAP_MAGIC, ESP32_SNAP_VERSION, *hw};
    s.dev.machine = NULL;
    s.dev.cpu[0] = s.dev.cpu[1] = NULL;
    s.dev.flash = s.dev.psram = s.dev.rom = s.dev.dram = s.dev.iram = s.dev.rtc_fast = s.dev.rtc_slow = NULL;
    memcpy(buf, &s, sizeof(s));
    return EMU_OK;
}

static emu_result_t esp32_restore_cb(void *ctx, const void *buf, size_t size) {
    esp32_device_t *hw = ctx;
    if (!hw || !buf || size != sizeof(esp32_snap_t)) return EMU_INVALID;
    esp32_snap_t s;
    memcpy(&s, buf, sizeof(s));
    if (s.magic != ESP32_SNAP_MAGIC || s.version != ESP32_SNAP_VERSION) return EMU_INVALID;
    emu_machine_t *m = hw->machine;
    emu_xtensa_cpu_t *c0 = hw->cpu[0], *c1 = hw->cpu[1];
    uint8_t *fl = hw->flash, *ps = hw->psram, *rm = hw->rom, *dr = hw->dram, *ir = hw->iram, *rf = hw->rtc_fast, *rs = hw->rtc_slow;
    *hw = s.dev;
    hw->machine = m;
    hw->cpu[0] = c0;
    hw->cpu[1] = c1;
    hw->flash = fl;
    hw->psram = ps;
    hw->rom = rm;
    hw->dram = dr;
    hw->iram = ir;
    hw->rtc_fast = rf;
    hw->rtc_slow = rs;
    return EMU_OK;
}

const emu_device_ops_t esp32_device_ops = {
    .access = esp32_mmio_access,
    .reset = esp32_reset_cb,
    .advance = NULL,
    .save = esp32_save_cb,
    .restore = esp32_restore_cb,
    .advance_bus = esp32_advance_bus,
    .prepare_core = NULL,
};

static emu_result_t esp32_noop_save(const void *ctx, void *buf, size_t *size) {
    (void)ctx;
    if (!size) return EMU_INVALID;
    if (!buf) {
        *size = 4u;
        return EMU_OK;
    }
    if (*size != 4u) return EMU_INVALID;
    uint32_t tag = ESP32_SNAP_MAGIC;
    memcpy(buf, &tag, 4u);
    return EMU_OK;
}

static emu_result_t esp32_noop_restore(void *ctx, const void *buf, size_t size) {
    (void)ctx;
    if (!buf || size != 4u) return EMU_INVALID;
    uint32_t tag = 0u;
    memcpy(&tag, buf, 4u);
    return tag == ESP32_SNAP_MAGIC ? EMU_OK : EMU_INVALID;
}

const emu_device_ops_t esp32_flash_ops = {
    .access = esp32_mmio_access,
    .reset = NULL,
    .advance = NULL,
    .save = esp32_noop_save,
    .restore = esp32_noop_restore,
    .advance_bus = NULL,
    .prepare_core = NULL,
};
