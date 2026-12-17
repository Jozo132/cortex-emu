/* SPDX-License-Identifier: MIT */
#include "esp8266_device.h"
#include "emu_machine_internal.h"
#include <string.h>

#define ESP8266_SNAP_MAGIC 0x45533832u
#define ESP8266_SNAP_VERSION 2u

#define ESP8266_IQ_START (1u << 1)
#define ESP8266_IQ_READY (1u << 31)
#define ESP8266_IQ_WINDOW_MASK (0x7fffu << 2)
#define ESP8266_IQ_CONTROL_MASK (1u | ESP8266_IQ_START | ESP8266_IQ_WINDOW_MASK | (1u << 18))
#define ESP8266_IQ_SAMPLE_HZ 40000000u

static inline void esp8266_irq(esp8266_device_t *hw, uint32_t irq, int asserted) {
    if (hw->cpu) xtensa_cpu_interrupt(hw->cpu, irq, asserted);
}

static inline uint32_t esp8266_pack(uint32_t v, uint32_t addr, unsigned width) {
    uint32_t sh = (addr & 3u) * 8u;
    uint32_t mask = (width == 1u) ? 0xFFu : (width == 2u) ? 0xFFFFu : 0xFFFFFFFFu;
    return (v >> sh) & mask;
}

void esp8266_device_init(esp8266_device_t *hw, uint8_t *flash, uint32_t flash_size, uint8_t *rom, uint8_t *iram, uint8_t *dram,
                         uint32_t hz) {
    memset(hw, 0, sizeof(*hw));
    hw->flash = flash;
    hw->flash_size = flash_size;
    hw->rom = rom;
    hw->iram = iram;
    hw->dram = dram;
    hw->cpu_hz = hz;
    hw->dport_mac0 = 0x18FE3401u;
    hw->dport_mac1 = 0x0000A0B0u;
    memset(hw->rom, 0xFF, ESP8266_ROM_SIZE);
    esp8266_device_reset(hw);
}

void esp8266_device_reset(esp8266_device_t *hw) {
    hw->dport_edge_int_en = 0u;
    hw->dport_cpu_clock = (hw->cpu_hz >= ESP8266_MAX_HZ) ? 1u : 0u;
    memset(hw->uart_tx, 0, sizeof(hw->uart_tx));
    memset(hw->uart_rx, 0, sizeof(hw->uart_rx));
    memset(hw->uart_int_raw, 0, sizeof(hw->uart_int_raw));
    memset(hw->uart_int_ena, 0, sizeof(hw->uart_int_ena));
    hw->gpio_out = hw->gpio_enable = hw->gpio_status = 0u;
    hw->gpio_prev_in = hw->gpio_ext_levels & hw->gpio_ext_mask;
    hw->frc1_load = hw->frc1_count = hw->frc1_ctrl = hw->frc1_div_acc = 0u;
    hw->frc2_count = hw->frc2_alarm = hw->frc2_ctrl = hw->frc2_div_acc = 0u;
    hw->wdt_ctl = 0u;
    hw->iq_source_epoch = 0u;
    hw->iq_control = hw->iq_ticks_left = 0u;
    hw->iq_result[0] = hw->iq_result[1] = hw->iq_pending[0] = hw->iq_pending[1] = 0;

    hw->wifi.status = hw->wifi.attached ? 1u : 0x80000000u;
}

static uint32_t esp8266_gpio_read_in(const esp8266_device_t *hw) {
    return ((hw->gpio_out & hw->gpio_enable) | ((hw->gpio_ext_levels & hw->gpio_ext_mask) & ~hw->gpio_enable)) & 0xFFFFu;
}

void esp8266_gpio_update(esp8266_device_t *hw) {
    uint32_t cur = esp8266_gpio_read_in(hw);
    uint32_t diff = cur ^ hw->gpio_prev_in;
    hw->gpio_prev_in = cur;
    for (unsigned p = 0u; p < 16u; ++p) {
        uint32_t bit = 1u << p;
        uint32_t itype = (hw->gpio_pin[p] >> 7) & 7u;
        int fire = (itype == 1u && (diff & bit) && (cur & bit)) || (itype == 2u && (diff & bit) && !(cur & bit)) ||
                   (itype == 3u && (diff & bit)) || (itype == 4u && !(cur & bit)) || (itype == 5u && (cur & bit));
        if (fire) hw->gpio_status |= bit;
    }
    esp8266_irq(hw, ESP8266_IRQ_GPIO, hw->gpio_status != 0u);
}

static void esp8266_iq_configure(esp8266_device_t *hw, uint32_t value) {
    uint32_t previous = hw->iq_control;
    hw->iq_control = value & ESP8266_IQ_CONTROL_MASK;
    if (!(hw->iq_control & ESP8266_IQ_START)) {
        hw->iq_ticks_left = 0u;
        return;
    }
    if (previous & ESP8266_IQ_START) {
        hw->iq_control |= previous & ESP8266_IQ_READY;
        return;
    }

    uint32_t samples = ((value & ESP8266_IQ_WINDOW_MASK) >> 2) + 1u;
    /* The machine clock remains fixed across guest DPORT clock changes. One
       sample is 25 ns. The model adds eight sample periods of fixed latency. */
    uint32_t ticks_per_sample = hw->machine->hz / ESP8266_IQ_SAMPLE_HZ;
    hw->iq_ticks_left = (samples + 8u) * ticks_per_sample;
    int32_t i_sum = 0, q_sum = 0;
    uint32_t count = hw->iq_source_count;
    if (count) {
        uint32_t whole_periods = samples / count;
        i_sum = hw->iq_period_sum[0] * (int32_t)whole_periods;
        q_sum = hw->iq_period_sum[1] * (int32_t)whole_periods;
        uint64_t ticks = hw->machine->time - hw->iq_source_epoch;
        uint32_t index = (uint32_t)((ticks / ticks_per_sample) % count);
        for (uint32_t remaining = samples % count; remaining; --remaining) {
            i_sum += hw->iq_source[index][0];
            q_sum += hw->iq_source[index][1];
            if (++index == count) index = 0;
        }
    }
    hw->iq_pending[0] = i_sum * 64;
    hw->iq_pending[1] = q_sum * 64;
}

static emu_result_t esp8266_access_periph(esp8266_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    /* DPORT (0x3FF00000..0x3FF000FF) */
    if (addr >= 0x3FF00000u && addr < 0x3FF00100u) {
        uint32_t reg = (addr - 0x3FF00000u) & ~3u;
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x04u)   ? hw->dport_edge_int_en
                         : (reg == 0x14u) ? hw->dport_cpu_clock
                         : (reg == 0x50u) ? hw->dport_mac0
                         : (reg == 0x54u) ? hw->dport_mac1
                                          : 0u;
            *value = esp8266_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x04u)
            hw->dport_edge_int_en = wv;
        else if (reg == 0x14u) {
            hw->dport_cpu_clock = wv & 1u;
            hw->cpu_hz = (wv & 1u) ? ESP8266_MAX_HZ : ESP8266_DEFAULT_HZ;
        }
        return EMU_OK;
    }

    /* Wi-Fi virtual interface (0x3FF20000..0x3FF20FFF, Wi-Fi only — no BT on ESP8266) */
    if (addr >= 0x3FF20000u && addr < 0x3FF21000u) {
        uint32_t reg = (addr - 0x3FF20000u) & ~3u;
        if (reg >= 0x100u && reg < 0x200u) {
            uint32_t off = reg - 0x100u + (addr & 3u);
            if (off + width > ESP_WIFI_MAX_PKT) return EMU_FAULT;
            if (op == EMU_READ) {
                uint64_t v = 0u;
                for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->wifi_buf[off + i] << (8u * i);
                *value = v;
            } else {
                for (unsigned i = 0u; i < width; ++i) hw->wifi_buf[off + i] = (uint8_t)(*value >> (8u * i));
            }
            return EMU_OK;
        }
        if (op == EMU_READ) {
            uint32_t st = hw->wifi.attached ? (1u | (hw->wifi.tx_count ? 2u : 0u) | (hw->wifi.rx_count ? 4u : 0u)) : 0x80000000u;
            uint32_t v = (reg == 0x00u)   ? hw->wifi.ctrl
                         : (reg == 0x04u) ? st
                         : (reg == 0x08u) ? (hw->wifi.rx_count ? hw->wifi.rx_len[hw->wifi.rx_tail] : 0u)
                                          : 0u;
            *value = esp8266_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            hw->wifi.ctrl = wv;
            if (hw->wifi.attached && (wv & 1u)) {
                uint32_t len = (wv >> 8) & 0xFFu;
                if (len == 0u) len = 1u;
                esp_wifi_push_pkt(hw->wifi.tx_pkt, hw->wifi.tx_len, &hw->wifi.tx_head, &hw->wifi.tx_count, hw->wifi_buf, len);
            } else if (hw->wifi.attached && (wv & 2u)) {
                esp_wifi_pop_pkt(hw->wifi.rx_pkt, hw->wifi.rx_len, &hw->wifi.rx_tail, &hw->wifi.rx_count, hw->wifi_buf, ESP_WIFI_MAX_PKT);
            }
        }
        return EMU_OK;
    }

    /* 0x60000000..0x600013FF peripheral & RTC memory window */
    if (addr >= 0x60001000u && addr < 0x60001300u) {
        uint32_t off = addr - 0x60001000u;
        if (off + width > sizeof(hw->rtc_mem)) return EMU_FAULT;
        if (op == EMU_READ) {
            uint64_t v = 0u;
            for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->rtc_mem[off + i] << (8u * i);
            *value = v;
        } else {
            for (unsigned i = 0u; i < width; ++i) hw->rtc_mem[off + i] = (uint8_t)(*value >> (8u * i));
        }
        return EMU_OK;
    }

    uint32_t block = addr & 0xFFFFFF00u;
    uint32_t reg = addr & 0x000000FCu;

    /* Receive calibration window and signed I/Q sums. Unverified power and
       second-order estimator registers are left unmapped. */
    if (block == 0x60000500u) {
        if (op == EMU_FETCH || width != 4u || (addr & 3u)) return EMU_FAULT;
        if (reg == 0x7cu) {
            if (op == EMU_READ)
                *value = hw->iq_control;
            else
                esp8266_iq_configure(hw, (uint32_t)*value);
            return EMU_OK;
        }
        if (op == EMU_READ && (reg == 0xdcu || reg == 0xe0u)) {
            *value = (uint32_t)hw->iq_result[reg == 0xe0u];
            return EMU_OK;
        }
        return EMU_FAULT;
    }

    /* UART0 (0x60000000) & UART1 (0x60000F00) */
    if (block == 0x60000000u || block == 0x60000F00u) {
        unsigned u = (block == 0x60000F00u) ? 1u : 0u;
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
            *value = esp8266_pack(v, addr, width);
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
        esp8266_irq(hw, ESP8266_IRQ_UART,
                    ((hw->uart_int_raw[0] & hw->uart_int_ena[0]) | (hw->uart_int_raw[1] & hw->uart_int_ena[1])) != 0u);
        return EMU_OK;
    }

    /* SPI1/HSPI (0x60000100) & SPI0 (0x60000200) */
    if (block == 0x60000100u || block == 0x60000200u) {
        unsigned s = (block == 0x60000200u) ? 0u : 1u;
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)                  ? (hw->spi_cmd[s] & ~(1u << 18))
                         : (reg == 0x08u)                ? hw->spi_ctrl[s]
                         : (reg == 0x1Cu)                ? hw->spi_user[s]
                         : (reg >= 0x40u && reg < 0x80u) ? hw->spi_w[s][(reg - 0x40u) >> 2]
                                                         : 0u;
            *value = esp8266_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->spi_cmd[s] = wv & ~(1u << 18);
        else if (reg == 0x08u)
            hw->spi_ctrl[s] = wv;
        else if (reg == 0x1Cu)
            hw->spi_user[s] = wv;
        else if (reg >= 0x40u && reg < 0x80u)
            hw->spi_w[s][(reg - 0x40u) >> 2] = wv;
        return EMU_OK;
    }

    /* GPIO (0x60000300) */
    if (block == 0x60000300u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)                  ? hw->gpio_out
                         : (reg == 0x0Cu)                ? hw->gpio_enable
                         : (reg == 0x18u)                ? esp8266_gpio_read_in(hw)
                         : (reg == 0x1Cu)                ? hw->gpio_status
                         : (reg >= 0x28u && reg < 0x68u) ? hw->gpio_pin[(reg - 0x28u) >> 2]
                                                         : 0u;
            *value = esp8266_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u)
            hw->gpio_out = wv & 0xFFFFu;
        else if (reg == 0x04u)
            hw->gpio_out |= (wv & 0xFFFFu);
        else if (reg == 0x08u)
            hw->gpio_out &= ~wv;
        else if (reg == 0x0Cu)
            hw->gpio_enable = wv & 0xFFFFu;
        else if (reg == 0x10u)
            hw->gpio_enable |= (wv & 0xFFFFu);
        else if (reg == 0x14u)
            hw->gpio_enable &= ~wv;
        else if (reg == 0x24u)
            hw->gpio_status &= ~wv;
        else if (reg >= 0x28u && reg < 0x68u)
            hw->gpio_pin[(reg - 0x28u) >> 2] = wv;
        esp8266_gpio_update(hw);
        return EMU_OK;
    }

    /* TIMER FRC1/FRC2 (0x60000600) */
    if (block == 0x60000600u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)   ? hw->frc1_load
                         : (reg == 0x04u) ? hw->frc1_count
                         : (reg == 0x08u) ? hw->frc1_ctrl
                         : (reg == 0x24u) ? hw->frc2_count
                         : (reg == 0x28u) ? hw->frc2_ctrl
                         : (reg == 0x30u) ? hw->frc2_alarm
                                          : 0u;
            *value = esp8266_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            hw->frc1_load = wv & 0x7FFFFFu;
            hw->frc1_count = hw->frc1_load;
        } else if (reg == 0x08u)
            hw->frc1_ctrl = wv & 0xFFu;
        else if (reg == 0x0Cu) {
            hw->frc1_ctrl &= ~(1u << 8);
            esp8266_irq(hw, ESP8266_IRQ_FRC1, 0);
        } else if (reg == 0x28u)
            hw->frc2_ctrl = wv & 0xFFu;
        else if (reg == 0x2Cu) {
            hw->frc2_ctrl &= ~(1u << 8);
            esp8266_irq(hw, ESP8266_IRQ_FRC2, 0);
        } else if (reg == 0x30u)
            hw->frc2_alarm = wv;
        return EMU_OK;
    }

    /* RTC (0x60000700), IOMUX (0x60000800), WDT (0x60000900), SLC (0x60000B00), I2S (0x60000E00) */
    if (block == 0x60000700u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x68u)   ? hw->rtc_gpio_out
                         : (reg == 0x74u) ? hw->rtc_gpio_en
                         : (reg == 0x50u) ? ((hw->adc_mv * 1023u) / 1000u)
                                          : hw->rtc_ctrl;
            *value = esp8266_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x68u)
            hw->rtc_gpio_out = wv;
        else if (reg == 0x74u)
            hw->rtc_gpio_en = wv;
        else
            hw->rtc_ctrl = wv;
        return EMU_OK;
    }
    if (block == 0x60000800u && reg < 0x40u) {
        unsigned i = reg >> 2;
        if (op == EMU_READ)
            *value = esp8266_pack(hw->iomux[i], addr, width);
        else
            hw->iomux[i] = (uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x60000900u) {
        if (op == EMU_READ)
            *value = esp8266_pack(reg == 0x00u   ? hw->wdt_ctl
                                  : reg == 0x04u ? hw->wdt_op
                                  : reg == 0x14u ? hw->wdt_expired
                                                 : hw->wdt_op_nd,
                                  addr, width);
        else if (reg == 0x00u) {
            hw->wdt_ctl = (uint32_t)*value;
            if (hw->wdt_ctl & 1u) hw->wdt_cnt = hw->wdt_op ? hw->wdt_op : 1000u;
        } else if (reg == 0x04u) {
            hw->wdt_op = (uint32_t)*value;
            hw->wdt_cnt = hw->wdt_op;
        } else if (reg == 0x14u && ((uint32_t)*value == 0x73u)) { /* WDT feed */
            hw->wdt_cnt = hw->wdt_op ? hw->wdt_op : 1000u;
            hw->wdt_expired = 0u;
            esp8266_irq(hw, ESP8266_IRQ_WDT, 0);
        }
        return EMU_OK;
    }
    if (block == 0x60000B00u) {
        if (op == EMU_READ)
            *value = esp8266_pack(reg == 0x00u ? hw->slc_conf0 : reg == 0x04u ? hw->slc_int_raw : hw->slc_int_ena, addr, width);
        else if (reg == 0x00u)
            hw->slc_conf0 = (uint32_t)*value;
        else if (reg == 0x0Cu)
            hw->slc_int_ena = (uint32_t)*value;
        else if (reg == 0x10u)
            hw->slc_int_raw &= ~(uint32_t)*value;
        return EMU_OK;
    }
    if (block == 0x60000E00u) {
        if (op == EMU_READ)
            *value = esp8266_pack(hw->i2s_conf, addr, width);
        else if (reg == 0x08u)
            hw->i2s_conf = (uint32_t)*value;
        return EMU_OK;
    }

    /* Unmapped ESP8266 peripheral address (including absent hardware I2C/PWM/BT): explicit EMU_FAULT */
    return EMU_FAULT;
}

static emu_result_t esp8266_mmio_access(void *ctx, uint32_t core, emu_access_t op, uint64_t address, unsigned width, uint64_t *value) {
    (void)core;
    esp8266_device_t *hw = ctx;
    if (!hw || !value || address > UINT32_MAX) return EMU_FAULT;
    uint32_t addr = (uint32_t)address;
    if (addr >= ESP8266_ROM_BASE && addr < ESP8266_ROM_BASE + ESP8266_ROM_SIZE) {
        if (!hw->rom_loaded) {
            hw->rom_missing = 1u;
            return EMU_FAULT;
        }
        if (op == EMU_WRITE) return EMU_FAULT;
        uint32_t off = addr - ESP8266_ROM_BASE;
        if (off + width > ESP8266_ROM_SIZE) return EMU_FAULT;
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->rom[off + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }
    if (addr >= ESP8266_FLASH_XIP_BASE && addr < ESP8266_FLASH_XIP_BASE + hw->flash_size) {
        if (op == EMU_WRITE) return EMU_FAULT;
        uint32_t off = addr - ESP8266_FLASH_XIP_BASE;
        if (off + width > hw->flash_size) return EMU_FAULT;
        uint64_t v = 0u;
        for (unsigned i = 0u; i < width; ++i) v |= (uint64_t)hw->flash[off + i] << (8u * i);
        *value = v;
        return EMU_OK;
    }
    return esp8266_access_periph(hw, op, addr, width, value);
}

static void esp8266_advance_bus(void *ctx, const emu_bus_t *bus, uint64_t elapsed_ticks) {
    (void)bus;
    esp8266_device_t *hw = ctx;
    if (!hw || !elapsed_ticks) return;

    if (hw->iq_ticks_left) {
        if (elapsed_ticks >= hw->iq_ticks_left) {
            hw->iq_ticks_left = 0u;
            hw->iq_result[0] = hw->iq_pending[0];
            hw->iq_result[1] = hw->iq_pending[1];
            hw->iq_control |= ESP8266_IQ_READY;
        } else
            hw->iq_ticks_left -= (uint32_t)elapsed_ticks;
    }

    /* FRC1 (23-bit down counter) */
    if (hw->wdt_ctl & 1u) {
        if (elapsed_ticks >= hw->wdt_cnt) {
            hw->wdt_cnt = 0u;
            hw->wdt_expired = 1u;
            esp8266_irq(hw, ESP8266_IRQ_WDT, 1);
        } else {
            hw->wdt_cnt -= (uint32_t)elapsed_ticks;
        }
    }
    if (hw->frc1_ctrl & (1u << 7)) {
        uint32_t div = ((hw->frc1_ctrl >> 2) & 3u) == 1u ? 16u : ((hw->frc1_ctrl >> 2) & 3u) == 2u ? 256u : 1u;
        uint64_t tot = (uint64_t)hw->frc1_div_acc + elapsed_ticks;
        uint64_t steps = tot / div;
        hw->frc1_div_acc = (uint32_t)(tot % div);
        if (steps > 0u) {
            if (steps >= hw->frc1_count) {
                hw->frc1_ctrl |= (1u << 8);
                esp8266_irq(hw, ESP8266_IRQ_FRC1, 1);
                hw->frc1_count = (hw->frc1_ctrl & (1u << 6)) ? hw->frc1_load : 0u;
            } else {
                hw->frc1_count -= (uint32_t)steps;
            }
        }
    }

    /* FRC2 (32-bit up counter + alarm) */
    if (hw->frc2_ctrl & (1u << 7)) {
        uint32_t div = ((hw->frc2_ctrl >> 2) & 3u) == 1u ? 16u : ((hw->frc2_ctrl >> 2) & 3u) == 2u ? 256u : 1u;
        uint64_t tot = (uint64_t)hw->frc2_div_acc + elapsed_ticks;
        uint64_t steps = tot / div;
        hw->frc2_div_acc = (uint32_t)(tot % div);
        if (steps > 0u) {
            uint32_t prev = hw->frc2_count;
            hw->frc2_count += (uint32_t)steps;
            if (prev < hw->frc2_alarm && hw->frc2_count >= hw->frc2_alarm) {
                hw->frc2_ctrl |= (1u << 8);
                esp8266_irq(hw, ESP8266_IRQ_FRC2, 1);
            }
        }
    }
}

static void esp8266_reset_cb(void *ctx) {
    if (ctx) esp8266_device_reset(ctx);
}

typedef struct {
    uint32_t magic, version;
    esp8266_device_t dev;
} esp8266_snap_t;

static emu_result_t esp8266_save_cb(const void *ctx, void *buf, size_t *size) {
    const esp8266_device_t *hw = ctx;
    if (!hw || !size) return EMU_INVALID;
    if (!buf) {
        *size = sizeof(esp8266_snap_t);
        return EMU_OK;
    }
    if (*size != sizeof(esp8266_snap_t)) return EMU_INVALID;
    esp8266_snap_t s = {ESP8266_SNAP_MAGIC, ESP8266_SNAP_VERSION, *hw};
    s.dev.machine = NULL;
    s.dev.cpu = NULL;
    s.dev.flash = s.dev.rom = s.dev.iram = s.dev.dram = NULL;
    memcpy(buf, &s, sizeof(s));
    return EMU_OK;
}

static emu_result_t esp8266_restore_cb(void *ctx, const void *buf, size_t size) {
    esp8266_device_t *hw = ctx;
    if (!hw || !buf || size != sizeof(esp8266_snap_t)) return EMU_INVALID;
    esp8266_snap_t s;
    memcpy(&s, buf, sizeof(s));
    if (s.magic != ESP8266_SNAP_MAGIC || s.version != ESP8266_SNAP_VERSION) return EMU_INVALID;
    emu_machine_t *m = hw->machine;
    emu_xtensa_cpu_t *cpu = hw->cpu;
    uint8_t *fl = hw->flash, *rm = hw->rom, *ir = hw->iram, *dr = hw->dram;
    *hw = s.dev;
    hw->machine = m;
    hw->cpu = cpu;
    hw->flash = fl;
    hw->rom = rm;
    hw->iram = ir;
    hw->dram = dr;
    return EMU_OK;
}

const emu_device_ops_t esp8266_device_ops = {
    .access = esp8266_mmio_access,
    .reset = esp8266_reset_cb,
    .advance = NULL,
    .save = esp8266_save_cb,
    .restore = esp8266_restore_cb,
    .advance_bus = esp8266_advance_bus,
    .prepare_core = NULL,
};

static emu_result_t esp8266_noop_save(const void *ctx, void *buf, size_t *size) {
    (void)ctx;
    if (!size) return EMU_INVALID;
    if (!buf) {
        *size = 4u;
        return EMU_OK;
    }
    if (*size != 4u) return EMU_INVALID;
    uint32_t tag = ESP8266_SNAP_MAGIC;
    memcpy(buf, &tag, 4u);
    return EMU_OK;
}

static emu_result_t esp8266_noop_restore(void *ctx, const void *buf, size_t size) {
    (void)ctx;
    if (!buf || size != 4u) return EMU_INVALID;
    uint32_t tag = 0u;
    memcpy(&tag, buf, 4u);
    return tag == ESP8266_SNAP_MAGIC ? EMU_OK : EMU_INVALID;
}

const emu_device_ops_t esp8266_flash_ops = {
    .access = esp8266_mmio_access,
    .reset = NULL,
    .advance = NULL,
    .save = esp8266_noop_save,
    .restore = esp8266_noop_restore,
    .advance_bus = NULL,
    .prepare_core = NULL,
};
