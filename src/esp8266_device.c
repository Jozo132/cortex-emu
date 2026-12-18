/* SPDX-License-Identifier: MIT */
#include "esp8266_device.h"
#include "emu_machine_internal.h"
#include <string.h>

#define ESP8266_SNAP_MAGIC 0x45533832u
#define ESP8266_SNAP_VERSION 3u

#define ESP8266_IQ_START (1u << 1)
#define ESP8266_IQ_READY (1u << 31)
#define ESP8266_IQ_WINDOW_MASK (0x7fffu << 2)
#define ESP8266_IQ_CONTROL_MASK (1u | ESP8266_IQ_START | ESP8266_IQ_WINDOW_MASK | (1u << 18))
#define ESP8266_IQ_SAMPLE_HZ 40000000u

enum {
    SPI_COMMAND = 0x00 / 4,
    SPI_ADDRESS = 0x04 / 4,
    SPI_STATUS = 0x10 / 4,
    SPI_USER2 = 0x24 / 4,
    SPI_DATA = 0x40 / 4,
};

#define SPI_FLASH_READ (1u << 31)
#define SPI_FLASH_WREN (1u << 30)
#define SPI_FLASH_WRDI (1u << 29)
#define SPI_FLASH_RDID (1u << 28)
#define SPI_FLASH_RDSR (1u << 27)
#define SPI_FLASH_WRSR (1u << 26)
#define SPI_FLASH_PROGRAM (1u << 25)
#define SPI_FLASH_ERASE_SECTOR (1u << 24)

#define ESP8266_PLL_CONTROL 0x60009b60u
#define SPI_USER_START (1u << 18)

static void esp8266_spi0_finish(esp8266_device_t *hw) {
    uint32_t *spi = hw->spi[0];
    uint32_t command = spi[SPI_COMMAND];
    uint32_t size = spi[SPI_ADDRESS] >> 24;
    uint32_t offset = spi[SPI_ADDRESS] & 0x00ffffffu;
    if (command & SPI_FLASH_READ) {
        memset(spi + SPI_DATA, 0, 16u * sizeof(uint32_t));
        if (size > 64u) size = 64u;
        for (uint32_t i = 0; i < size; ++i) {
            uint32_t address = (offset + i) % hw->flash_size;
            uint32_t byte = hw->flash[address];
            spi[SPI_DATA + i / 4u] |= byte << ((i & 3u) * 8u);
        }
    } else if (command & SPI_FLASH_RDID) {
        spi[SPI_DATA] = hw->flash_jedec_id;
    } else if (command & SPI_FLASH_RDSR) {
        spi[SPI_STATUS] = hw->flash_status;
    } else if (command & SPI_FLASH_WREN) {
        hw->flash_status |= 2u;
    } else if (command & SPI_FLASH_WRDI) {
        hw->flash_status &= ~2u;
    } else if ((command & SPI_FLASH_WRSR) && (hw->flash_status & 2u)) {
        hw->flash_status = spi[SPI_STATUS] & 0xfffcu;
    } else if ((command & SPI_FLASH_PROGRAM) && (hw->flash_status & 2u)) {
        offset %= hw->flash_size;
        if (size > 64u) size = 64u;
        uint32_t page = offset & ~0xffu;
        for (uint32_t i = 0; i < size; ++i) {
            uint32_t address = page | ((offset + i) & 0xffu);
            uint8_t byte = (uint8_t)(spi[SPI_DATA + i / 4u] >> ((i & 3u) * 8u));
            if (address < hw->flash_size) hw->flash[address] &= byte;
        }
        hw->flash_status &= ~2u;
    } else if ((command & SPI_FLASH_ERASE_SECTOR) && (hw->flash_status & 2u)) {
        uint32_t sector = (offset % hw->flash_size) & ~0xfffu;
        memset(hw->flash + sector, 0xff, 4096u);
        hw->flash_status &= ~2u;
    } else if (command & SPI_USER_START) {
        unsigned opcode = spi[SPI_USER2] & 0xffu;
        if (opcode == 0x05u) spi[SPI_DATA] = hw->flash_status & 0xffu;
        if (opcode == 0x35u) spi[SPI_DATA] = hw->flash_status >> 8;
    }
    spi[SPI_COMMAND] = 0u;
}

static inline void esp8266_irq(esp8266_device_t *hw, uint32_t irq, int asserted) {
    if (hw->cpu) xtensa_cpu_interrupt(hw->cpu, irq, asserted);
}

void esp8266_uart_update(esp8266_device_t *hw, unsigned uart) {
    uint32_t conf = hw->uart_conf1[uart];
    unsigned rx_threshold = conf & 127u, tx_threshold = (conf >> 8) & 127u;
    unsigned rx_count = hw->uart_rx[uart].count;
    uint32_t raw = hw->uart_int_raw[uart] & ~3u;
    if (rx_count && rx_count >= rx_threshold) raw |= 1u;
    if (hw->uart_tx[uart].count <= tx_threshold) raw |= 2u;
    if (!rx_count) raw &= ~(1u << 8);
    hw->uart_int_raw[uart] = raw;
    esp8266_irq(hw, ESP8266_IRQ_UART, ((hw->uart_int_raw[0] & hw->uart_int_ena[0]) | (hw->uart_int_raw[1] & hw->uart_int_ena[1])) != 0u);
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
    hw->otp[0] = 0x18fe3401u;
    hw->otp[1] = 0x0000a0b0u;
    hw->otp[2] = 1u << 15;
    uint32_t capacity = 0;
    for (uint32_t size = flash_size; size > 1u; size >>= 1) ++capacity;
    hw->flash_jedec_id = 0x40efu | (capacity << 16);
    memset(hw->rom, 0xFF, ESP8266_ROM_SIZE);
    esp8266_device_reset(hw);
}

void esp8266_device_reset(esp8266_device_t *hw) {
    hw->dport_edge_int_en = 0u;
    hw->cache_control = hw->cache_config = hw->radio_clock = 0u;
    memset(hw->spi, 0, sizeof(hw->spi));
    hw->spi0_ticks_left = 0u;
    memset(hw->analog_control, 0, sizeof(hw->analog_control));
    memset(hw->analog_command, 0, sizeof(hw->analog_command));
    memset(hw->analog_register, 0, sizeof(hw->analog_register));
    hw->flash_status &= ~3u;
    memset(hw->rtc, 0, sizeof(hw->rtc));
    hw->rtc[0x14u / 4u] = 1u; /* Power-on reset. */
    uint32_t straps = (hw->gpio_ext_levels & hw->gpio_ext_mask) | (5u & ~hw->gpio_ext_mask);
    unsigned mode = ((straps >> 13) & 4u) | ((straps << 1) & 2u) | ((straps >> 2) & 1u);
    hw->gpio_boot_state = 0xc0000000u | (mode << 16);
    hw->rtc[0x18u / 4u] = 0x808u;
    hw->rtc[0x28u / 4u] = 5u; /* RTC interrupt enable state observed on ESP-01. */
    hw->dport_cpu_clock = (hw->cpu_hz >= ESP8266_MAX_HZ) ? 1u : 0u;
    memset(hw->uart_tx, 0, sizeof(hw->uart_tx));
    memset(hw->uart_rx, 0, sizeof(hw->uart_rx));
    memset(hw->uart_int_raw, 0, sizeof(hw->uart_int_raw));
    memset(hw->uart_int_ena, 0, sizeof(hw->uart_int_ena));
    memset(hw->uart_conf0, 0, sizeof(hw->uart_conf0));
    memset(hw->uart_conf1, 0, sizeof(hw->uart_conf1));
    memset(hw->uart_rx_ticks, 0, sizeof(hw->uart_rx_ticks));
    hw->uart_int_raw[0] = hw->uart_int_raw[1] = 2u;
    hw->gpio_out = hw->gpio_enable = hw->gpio_status = 0u;
    hw->gpio_prev_in = hw->gpio_ext_levels & hw->gpio_ext_mask;
    hw->frc1_load = hw->frc1_count = hw->frc1_ctrl = hw->frc1_div_acc = 0u;
    hw->frc2_count = hw->frc2_alarm = hw->frc2_ctrl = hw->frc2_div_acc = 0u;
    hw->wdt_ctl = hw->wdt_op = hw->wdt_op_nd = hw->wdt_cnt = hw->wdt_expired = 0u;
    memset(hw->radio_gain_config, 0, sizeof(hw->radio_gain_config));
    memset(hw->radio, 0, sizeof(hw->radio));
    hw->pll_ticks_left = 0u;
    memset(hw->phy_control, 0, sizeof(hw->phy_control));
    hw->phy_control[0xc8u / 4u] = 0xff000104u;
    hw->iq_source_epoch = 0u;
    hw->iq_control = hw->iq_ticks_left = 0u;
    hw->iq_result[0] = hw->iq_result[1] = hw->iq_pending[0] = hw->iq_pending[1] = 0;
    hw->iq_power = hw->iq_pending_power = 0u;
    memset(hw->iq_products, 0, sizeof(hw->iq_products));
    memset(hw->iq_pending_products, 0, sizeof(hw->iq_pending_products));

    memset(hw->wifi_register, 0, sizeof(hw->wifi_register));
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

static int32_t esp8266_iq_saturate(int64_t value) {
    if (value > INT32_MAX) return INT32_MAX;
    if (value < INT32_MIN) return INT32_MIN;
    return (int32_t)value;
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
    int64_t products[3] = {0, 0, 0};
    uint32_t count = hw->iq_source_count;
    if (count) {
        uint32_t whole_periods = samples / count;
        for (unsigned j = 0; j < 3; ++j) products[j] = hw->iq_period_products[j] * whole_periods;
        i_sum = hw->iq_period_sum[0] * (int32_t)whole_periods;
        q_sum = hw->iq_period_sum[1] * (int32_t)whole_periods;
        uint64_t ticks = hw->machine->time - hw->iq_source_epoch;
        uint32_t index = (uint32_t)((ticks / ticks_per_sample) % count);
        for (uint32_t remaining = samples % count; remaining; --remaining) {
            int32_t i = hw->iq_source[index][0], q = hw->iq_source[index][1];
            i_sum += i;
            q_sum += q;
            products[0] += i * i;
            products[1] += i * q;
            products[2] += q * q;
            if (++index == count) index = 0;
        }
    }
    hw->iq_pending[0] = i_sum * 64;
    hw->iq_pending[1] = q_sum * 64;
    for (unsigned j = 0; j < 3; ++j) hw->iq_pending_products[j] = esp8266_iq_saturate(products[j]);
    hw->iq_pending_power = (uint32_t)esp8266_iq_saturate(products[0] + products[2]);
}

static emu_result_t esp8266_access_periph(esp8266_device_t *hw, emu_access_t op, uint32_t addr, unsigned width, uint64_t *value) {
    if (addr >= ESP8266_RADIO_BASE && addr < ESP8266_RADIO_BASE + ESP8266_RADIO_SIZE && width == 4u && !(addr & 3u)) {
        uint32_t *reg = &hw->radio[(addr - ESP8266_RADIO_BASE) / 4u];
        if (op == EMU_READ)
            *value = *reg;
        else if (addr == ESP8266_PLL_CONTROL) {
            uint32_t next = (uint32_t)*value & ~2u;
            if ((next & 1u) && !(*reg & 1u)) hw->pll_ticks_left = 80u;
            *reg = next | (hw->pll_ticks_left ? 2u : 0u);
        } else
            *reg = (uint32_t)*value;
        return EMU_OK;
    }

    /* DPORT (0x3FF00000..0x3FF000FF) */
    if (addr >= 0x3FF00000u && addr < 0x3FF00100u) {
        uint32_t reg = (addr - 0x3FF00000u) & ~3u;
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x04u)                   ? hw->dport_edge_int_en
                         : (reg == 0x0cu)                 ? hw->cache_control
                         : (reg == 0x14u)                 ? hw->dport_cpu_clock
                         : (reg == 0x18u)                 ? hw->radio_clock
                         : (reg == 0x24u)                 ? hw->cache_config
                         : (reg >= 0x50u && reg <= 0x5cu) ? hw->otp[(reg - 0x50u) / 4u]
                                                          : 0u;
            *value = esp8266_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x04u)
            hw->dport_edge_int_en = wv;
        else if (reg == 0x0cu)
            hw->cache_control = (wv & ~2u) | (hw->cache_control & 2u) | ((wv & 1u) << 1);
        else if (reg == 0x18u)
            hw->radio_clock = wv;
        else if (reg == 0x24u)
            hw->cache_config = wv;
        else if (reg == 0x14u) {
            hw->dport_cpu_clock = wv & 1u;
            hw->cpu_hz = (wv & 1u) ? ESP8266_MAX_HZ : ESP8266_DEFAULT_HZ;
        }
        return EMU_OK;
    }

    /* WDev control and the virtual packet transport facade. */
    if (addr >= 0x3FF20000u && addr < 0x3FF30000u) {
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
            uint32_t v = (reg == 0x00u)    ? hw->wifi.ctrl
                         : (reg == 0x04u)  ? st
                         : (reg == 0x08u)  ? (hw->wifi.rx_count ? hw->wifi.rx_len[hw->wifi.rx_tail] : 0u)
                         : (reg == 0xc00u) ? (uint32_t)(hw->machine->time / (hw->machine->hz / 1000000u))
                                           : hw->wifi_register[reg / 4u];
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
        } else {
            hw->wifi_register[reg / 4u] = wv;
        }
        return EMU_OK;
    }

    /* 0x60000000..0x600013FF peripheral & RTC memory window */
    if (addr >= 0x60001000u && addr < 0x60001400u) {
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

    if (block == 0x60000400u && reg < sizeof(hw->radio_gain_config) && width == 4u && !(addr & 3u)) {
        uint32_t *slot = &hw->radio_gain_config[reg / 4u];
        if (op == EMU_READ)
            *value = *slot;
        else
            *slot = (uint32_t)*value;
        return EMU_OK;
    }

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
        if (reg >= 0x80u && reg <= 0x8cu && op == EMU_READ) {
            unsigned product = reg == 0x80u ? 0u : (reg == 0x8cu ? 2u : 1u);
            *value = (uint32_t)hw->iq_products[product];
            return EMU_OK;
        }
        if (reg == 0xe4u && op == EMU_READ) {
            *value = hw->iq_power;
            return EMU_OK;
        }
        if (reg < 0x7cu || (reg >= 0x90u && reg < 0xdcu) || reg >= 0xe8u) {
            if (op == EMU_READ)
                *value = hw->phy_control[reg / 4u];
            else
                hw->phy_control[reg / 4u] = (uint32_t)*value;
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
                esp8266_uart_update(hw, u);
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
            else if (reg == 0x24u)
                v = hw->uart_conf1[u];
            *value = esp8266_pack(v, addr, width);
            return EMU_OK;
        }
        uint32_t wv = (uint32_t)*value;
        if (reg == 0x00u) {
            esp_fifo_push(&hw->uart_tx[u], (uint8_t)(wv & 0xFFu));
        } else if (reg == 0x0Cu)
            hw->uart_int_ena[u] = wv;
        else if (reg == 0x10u)
            hw->uart_int_raw[u] &= ~wv;
        else if (reg == 0x14u)
            hw->uart_clkdiv[u] = wv;
        else if (reg == 0x20u) {
            hw->uart_conf0[u] = wv;
            if (wv & (1u << 17)) memset(&hw->uart_rx[u], 0, sizeof(hw->uart_rx[u]));
            if (wv & (1u << 18)) memset(&hw->uart_tx[u], 0, sizeof(hw->uart_tx[u]));
        } else if (reg == 0x24u)
            hw->uart_conf1[u] = wv;
        esp8266_uart_update(hw, u);
        return EMU_OK;
    }

    /* The flash controller uses the same register layout as HSPI. */
    if ((block == 0x60000100u || block == 0x60000200u) && (reg < 0x80u || reg >= 0xf0u)) {
        unsigned port = block == 0x60000200u ? 0u : 1u;
        unsigned index = reg / 4u;
        if (op == EMU_READ) {
            *value = esp8266_pack(hw->spi[port][index], addr, width);
        } else if (index != SPI_COMMAND) {
            hw->spi[port][index] = (uint32_t)*value;
        } else if (port == 0u && !hw->spi0_ticks_left && *value) {
            uint32_t bytes = (*value & SPI_FLASH_READ) ? (hw->spi[0][SPI_ADDRESS] >> 24) : 1u;
            hw->spi[0][SPI_COMMAND] = (uint32_t)*value;
            /* Estimated controller latency; no calibrated flash timing. */
            hw->spi0_ticks_left = 16u + 8u * bytes;
        } else if (port == 1u) {
            hw->spi[port][SPI_COMMAND] = (uint32_t)*value & ~SPI_USER_START;
        }
        return EMU_OK;
    }

    /* The internal analog bus uses independent command ports. */
    if (block == 0x60000d00u && width == 4u && !(addr & 3u)) {
        if (reg >= 0x40u && reg <= 0x60u) {
            uint32_t *control = &hw->analog_control[(reg - 0x40u) / 4u];
            if (op == EMU_READ)
                *value = *control;
            else
                *control = (uint32_t)*value;
            return EMU_OK;
        }
        if (op == EMU_READ && reg >= 0x80u && reg < 0xa0u) {
            /* Representative on-board SAR samples for PHY startup with no
               external stimulus. The raw sample encoding is eleven bits. */
            static const uint16_t idle_samples[] = {0x65du, 0x573u, 0x575u, 0x573u, 0x435u, 0x435u, 0x661u, 0x662u};
            *value = idle_samples[(reg - 0x80u) / 4u];
            return EMU_OK;
        }
        if (reg < 0x40u) {
            uint32_t *command = &hw->analog_command[reg / 4u];
            if (op == EMU_READ) {
                *value = *command;
            } else {
                uint32_t word = (uint32_t)*value;
                unsigned device = word & 0xffu;
                unsigned offset = (word >> 8) & 0xffu;
                uint32_t data = 0u;
                if (device >= 0x60u && device < 0x80u) {
                    uint8_t *cell = &hw->analog_register[device - 0x60u][offset];
                    if (word & (1u << 24)) *cell = (uint8_t)(word >> 16);
                    data = *cell;
                }
                *command = (word & 0x0100ffffu) | (data << 16);
            }
            return EMU_OK;
        }
    }

    if (block == 0x60000300u) {
        if (op == EMU_READ) {
            uint32_t v = (reg == 0x00u)                  ? hw->gpio_out
                         : (reg == 0x0Cu)                ? hw->gpio_enable
                         : (reg == 0x18u)                ? esp8266_gpio_read_in(hw) | hw->gpio_boot_state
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
            uint32_t v = reg == 0x50u ? ((hw->adc_mv * 1023u) / 1000u) : hw->rtc[reg / 4u];
            *value = esp8266_pack(v, addr, width);
        } else if (reg != 0x14u) {
            hw->rtc[reg / 4u] = (uint32_t)*value;
        }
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
        if (op == EMU_READ) {
            uint32_t v = reg == 0x00u   ? hw->wdt_ctl
                         : reg == 0x04u ? hw->wdt_op
                         : reg == 0x08u ? hw->wdt_op_nd
                         : reg == 0x10u ? hw->wdt_expired
                                        : 0u;
            *value = esp8266_pack(v, addr, width);
        } else if (reg == 0x00u) {
            hw->wdt_ctl = (uint32_t)*value;
            if (hw->wdt_ctl & 1u)
                hw->wdt_cnt = 1u << (16u + (hw->wdt_op & 15u));
            else
                esp8266_irq(hw, ESP8266_IRQ_WDT, 0);
        } else if (reg == 0x04u) {
            hw->wdt_op = (uint32_t)*value & 15u;
        } else if (reg == 0x08u) {
            hw->wdt_op_nd = (uint32_t)*value & 15u;
        } else if (reg == 0x14u && (uint32_t)*value == 0x73u) {
            hw->wdt_cnt = 1u << (16u + hw->wdt_op);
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

    for (unsigned u = 0; u < 2; ++u) {
        uint32_t conf = hw->uart_conf1[u];
        if (!hw->uart_rx[u].count || !(conf & (1u << 31)) || (hw->uart_int_raw[u] & (1u << 8))) continue;
        uint32_t limit = ((conf >> 24) & 127u) * (hw->uart_clkdiv[u] & 0xfffffu) * 10u;
        uint64_t ticks = hw->uart_rx_ticks[u] + elapsed_ticks;
        if (ticks >= limit) {
            hw->uart_rx_ticks[u] = 0u;
            hw->uart_int_raw[u] |= 1u << 8;
            esp8266_uart_update(hw, u);
        } else {
            hw->uart_rx_ticks[u] = (uint32_t)ticks;
        }
    }

    if (hw->pll_ticks_left) {
        if (elapsed_ticks >= hw->pll_ticks_left) {
            hw->pll_ticks_left = 0u;
            hw->radio[(ESP8266_PLL_CONTROL - ESP8266_RADIO_BASE) / 4u] &= ~2u;
        } else {
            hw->pll_ticks_left -= (uint32_t)elapsed_ticks;
        }
    }

    if (hw->spi0_ticks_left) {
        if (elapsed_ticks >= hw->spi0_ticks_left) {
            hw->spi0_ticks_left = 0u;
            esp8266_spi0_finish(hw);
        } else {
            hw->spi0_ticks_left -= (uint32_t)elapsed_ticks;
        }
    }

    if (hw->iq_ticks_left) {
        if (elapsed_ticks >= hw->iq_ticks_left) {
            hw->iq_ticks_left = 0u;
            hw->iq_result[0] = hw->iq_pending[0];
            hw->iq_result[1] = hw->iq_pending[1];
            hw->iq_power = hw->iq_pending_power;
            memcpy(hw->iq_products, hw->iq_pending_products, sizeof(hw->iq_products));
            hw->iq_control |= ESP8266_IQ_READY;
        } else
            hw->iq_ticks_left -= (uint32_t)elapsed_ticks;
    }

    if ((hw->wdt_ctl & 1u) && !hw->wdt_expired) {
        if (elapsed_ticks >= hw->wdt_cnt) {
            hw->wdt_cnt = 0u;
            hw->wdt_expired = 1u;
            esp8266_irq(hw, ESP8266_IRQ_WDT, 1);
        } else {
            hw->wdt_cnt -= (uint32_t)elapsed_ticks;
        }
    }
    /* FRC1 (23-bit down counter) */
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
    const uint32_t header[] = {ESP8266_SNAP_MAGIC, ESP8266_SNAP_VERSION};
    memcpy(buf, header, sizeof(header));
    uint8_t *data = (uint8_t *)buf + offsetof(esp8266_snap_t, dev);
    /* Runtime references occupy the prefix of esp8266_device_t. */
    size_t state = offsetof(esp8266_device_t, rtc_mem);
    memset(data, 0, state);
    memcpy(data + offsetof(esp8266_device_t, flash_size), &hw->flash_size, sizeof(hw->flash_size));
    memcpy(data + state, (const uint8_t *)hw + state, sizeof(*hw) - state);
    return EMU_OK;
}

static emu_result_t esp8266_restore_cb(void *ctx, const void *buf, size_t size) {
    esp8266_device_t *hw = ctx;
    if (!hw || !buf || size != sizeof(esp8266_snap_t)) return EMU_INVALID;
    uint32_t header[2];
    memcpy(header, buf, sizeof(header));
    if (header[0] != ESP8266_SNAP_MAGIC || header[1] != ESP8266_SNAP_VERSION) return EMU_INVALID;
    const uint8_t *data = (const uint8_t *)buf + offsetof(esp8266_snap_t, dev);
    uint32_t flash_size;
    memcpy(&flash_size, data + offsetof(esp8266_device_t, flash_size), sizeof(flash_size));
    if (flash_size != hw->flash_size) return EMU_INVALID;
    size_t state = offsetof(esp8266_device_t, rtc_mem);
    memcpy((uint8_t *)hw + state, data + state, sizeof(*hw) - state);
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
