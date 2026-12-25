#include "cortex_emu_internal.h"

typedef enum { DMA_REQUEST_NONE, DMA_REQUEST_MUX, DMA_REQUEST_FIXED } dma_request_mode_t;

typedef struct {
    uint32_t register_channels;
    uint32_t transfer_channels;
    dma_request_mode_t request_mode;
} dma_channel_profile_t;

enum {
    F103_DMA_ELEMENT_CYCLES = 6,
    F103_DMA_SRAM_GRANT_CYCLES = 2,
};

static dma_channel_profile_t dma_channel_profile(const cortex_emu_t *emu) {
    switch (emu->device_type) {
        case CORTEX_EMU_DEVICE_STM32F103: return (dma_channel_profile_t){7, 7, DMA_REQUEST_FIXED};
        case CORTEX_EMU_DEVICE_STM32C0: return (dma_channel_profile_t){DMA_CHANNELS, 3, DMA_REQUEST_MUX};
        default: return (dma_channel_profile_t){DMA_CHANNELS, 0, DMA_REQUEST_NONE};
    }
}

static uint32_t dma_stream_width(uint32_t control) {
    uint32_t source_size = (control >> 11) & 3u;
    uint32_t destination_size = (control >> 13) & 3u;
    if ((control & ~0x7801u) != 0x680u || source_size != destination_size || source_size > 2u) return 0;
    return 1u << source_size;
}

static int dma_sram_range(const cortex_emu_t *emu, uint32_t address, uint32_t count, uint32_t width) {
    if ((address & (width - 1u)) || address < emu->sram_base) return 0;
    uint32_t offset = address - emu->sram_base;
    return offset <= emu->sram_size && count <= (emu->sram_size - offset) / width;
}

uint32_t emu_dma_read(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr >= 0x40020800u && addr < 0x4002080Cu)
        return emu->dmamux_ccr[(addr - 0x40020800u) / 4u];
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40020000u;
        if (reg == 0x00) return emu->dma_isr;
        if (reg >= 0x08 && reg < 0x08 + (uint32_t)(DMA_CHANNELS) * 0x14) {
            uint32_t ch_reg = reg - 0x08;
            uint32_t ch = ch_reg / 0x14;
            emu_reg_offset_t off = ch_reg % 0x14;
            if (ch < (uint32_t)DMA_CHANNELS) {
                if (off == 0x00) return emu->dma_ccr[ch];
                if (off == 0x04) return emu->dma_cndtr[ch];
                if (off == 0x08) return emu->dma_cpar[ch];
                if (off == 0x0C) return emu->dma_cmar[ch];
            }
        }
        return 0;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) {
        emu_reg_offset_t reg = addr - 0x40026400u;
        if (reg != 0x00 && reg != 0x10 && reg != 0x14 && reg != 0x18 && reg != 0x1c && reg != 0x20 && reg != 0x24) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return 0;
        }
        if (!(emu->rcc_ahb1enr & 0x400000u)) return 0;
        if (reg == 0x00) return emu->dma_stream_status;
        if (reg == 0x10) return emu->dma_stream_control;
        if (reg == 0x14) return emu->dma_stream_count;
        if (reg == 0x18) return emu->dma_stream_source;
        if (reg == 0x1c) return emu->dma_stream_destination;
        if (reg == 0x20) return 0;
        return 0x20u | emu->dma_stream_fifo;
    }
    emu_reg_offset_t reg = addr - 0x40020000u;
    if (reg == 0x00) return emu->dma_isr;
    uint32_t channels = dma_channel_profile(emu).register_channels;
    if (reg >= 0x08 && reg < 0x08 + channels * 0x14) {
        uint32_t ch_reg = reg - 0x08;
        uint32_t ch = ch_reg / 0x14;
        emu_reg_offset_t off = ch_reg % 0x14;
        if (ch < channels) {
            if (off == 0x00) return emu->dma_ccr[ch];
            if (off == 0x04) return emu->dma_cndtr[ch];
            if (off == 0x08) return emu->dma_cpar[ch];
            if (off == 0x0C) return emu->dma_cmar[ch];
        }
    }
    return 0;
}

void emu_dma_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr >= 0x40020800u && addr < 0x4002080Cu) {
        emu->dmamux_ccr[(addr - 0x40020800u) / 4u] = val;
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_reg_offset_t reg = addr - 0x40020000u;
        if (reg == 0x04) {
            emu->dma_isr &= ~val;
            return;
        }
        if (reg >= 0x08 && reg < 0x08 + (uint32_t)(DMA_CHANNELS) * 0x14) {
            uint32_t ch_reg = reg - 0x08;
            uint32_t ch = ch_reg / 0x14;
            emu_reg_offset_t off = ch_reg % 0x14;
            if (ch < DMA_CHANNELS) {
                if (off == 0x00) {
                    emu->dma_ccr[ch] = val;
                    return;
                }
                if (off == 0x04) {
                    emu->dma_cndtr[ch] = val;
                    return;
                }
                if (off == 0x08) {
                    emu->dma_cpar[ch] = val;
                    return;
                }
                if (off == 0x0C) {
                    emu->dma_cmar[ch] = val;
                    return;
                }
            }
        }
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) {
        emu_reg_offset_t reg = addr - 0x40026400u;
        if (reg != 0x08 && reg != 0x10 && reg != 0x14 && reg != 0x18 && reg != 0x1c && reg != 0x24) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return;
        }
        if (!(emu->rcc_ahb1enr & 0x400000u)) return;
        if (reg == 0x08 && !(val & ~0x3du)) {
            emu->dma_stream_status &= ~val;
            return;
        }
        if (emu->dma_stream_control & 1u) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
            return;
        }
        uint32_t width = dma_stream_width(val);
        if (reg == 0x10 && (val == 0 || (width && !(val & 1u))))
            emu->dma_stream_control = val;
        else if (reg == 0x14 && val <= 0xffffu)
            emu->dma_stream_count = val;
        else if (reg == 0x18)
            emu->dma_stream_source = val;
        else if (reg == 0x1c)
            emu->dma_stream_destination = val;
        else if (reg == 0x24 && (val == 1 || val == 7 || val == 0x21 || val == 0x27))
            emu->dma_stream_fifo = val & 7u;
        else if (reg == 0x10 && width && (val & 1u) && emu->dma_stream_fifo == 7 && emu->dma_stream_count &&
                 dma_sram_range(emu, emu->dma_stream_source, emu->dma_stream_count, width) &&
                 dma_sram_range(emu, emu->dma_stream_destination, emu->dma_stream_count, width) &&
                 ((uint64_t)emu->dma_stream_source + (uint64_t)width * emu->dma_stream_count <= emu->dma_stream_destination ||
                  (uint64_t)emu->dma_stream_destination + (uint64_t)width * emu->dma_stream_count <= emu->dma_stream_source)) {
            emu->dma_stream_control = val;
            emu->dma_stream_initial_count = emu->dma_stream_count;
            emu->dma_stream_phase = 0;
        } else {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
        }
        return;
    }
    emu_reg_offset_t reg = addr - 0x40020000u;
    dma_channel_profile_t profile = dma_channel_profile(emu);
    uint32_t channels = profile.register_channels;
    if (profile.request_mode == DMA_REQUEST_FIXED && !(emu->rcc_ahbenr & 1u)) return;
    if (reg == 0x04) {
        if (profile.request_mode != DMA_REQUEST_NONE) {
            for (uint32_t channel = 0u; channel < profile.transfer_channels; channel++) {
                uint32_t shift = channel * 4u;
                uint32_t clear = (val >> shift) & 0x0Fu;
                if (clear & 1u) clear = 0x0Fu;
                emu->dma_isr &= ~(clear << shift);
                if (!(emu->dma_isr & (0x0Eu << shift))) emu->dma_isr &= ~(1u << shift);
            }
            return;
        }
        emu->dma_isr &= ~val;
        return;
    }
    if (reg >= 0x08 && reg < 0x08 + channels * 0x14) {
        uint32_t ch_reg = reg - 0x08;
        uint32_t ch = ch_reg / 0x14;
        emu_reg_offset_t off = ch_reg % 0x14;
        if (ch < channels) {
            if (off == 0x00) {
                if (profile.request_mode != DMA_REQUEST_NONE && (val & 1u) && !(emu->dma_ccr[ch] & 1u)) {
                    emu->dma_initial_count[ch] = emu->dma_cndtr[ch];
                    emu->dma_progress[ch] = 0u;
                    unsigned first_grant = F103_DMA_ELEMENT_CYCLES;
                    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && emu->in_cpu_exec &&
                        emu->last_pc - emu->sram_base < emu->sram_size && emu->last_pc == emu->f103_sram_next_pc &&
                        !(emu->f103_sram_pipeline & F103_SRAM_REFILL)) {
                        /* Sequential SRAM fetch queues ahead of the DMA
                           enable write. A recent pipeline refill does not. */
                        ++first_grant;
                    }
                    emu->dma_next_cycle[ch] = (val & 0x4000u) ? emu->total_cycles + first_grant : 0;
                }
                emu->dma_ccr[ch] = val;
                if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && !(val & 1u) &&
                    !((emu->dma_ccr[0] | emu->dma_ccr[1] | emu->dma_ccr[2]) & 1u)) {
                    emu->dma_bus_free_cycle = 0;
                    emu->apb_dma_free_cycle = 0;
                    emu->sram_dma_start_cycle = 0;
                    emu->sram_dma_free_cycle = 0;
                }
                return;
            }
            if (off == 0x04) {
                emu->dma_cndtr[ch] = val;
                return;
            }
            if (off == 0x08) {
                emu->dma_cpar[ch] = val;
                return;
            }
            if (off == 0x0C) {
                emu->dma_cmar[ch] = val;
                return;
            }
        }
    }
}

static int dma_request_ready(cortex_emu_t *emu, dma_request_mode_t mode, uint32_t channel, uint64_t now) {
    uint32_t control = emu->dma_ccr[channel];
    if (!(control & 1u) || !emu->dma_cndtr[channel]) return 0;
    if (control & 0x4000u) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (now < emu->dma_next_cycle[channel] || now < emu->dma_bus_free_cycle))
            return 0;
        return 1;
    }
    if (mode == DMA_REQUEST_FIXED && emu->dma_cpar[channel] == 0x4000380cu) {
        unsigned request = control & 0x10u ? 2u : 1u;
        if (!(emu->rcc_apb1enr & (1u << 14)) || (emu->rcc_apb1rstr & (1u << 14)) || !(emu->spi2_cr1 & 0x40u) ||
            channel != 2u + request || !(emu->spi2_cr2 & emu->spi2_sr & request)) {
            emu->dma_next_cycle[channel] = 0;
            return 0;
        }
        /* Empirical request-to-service delay from SRAM polling at APB1 /1, /2 and /4.
           Include the bridge clock phase separately from the SRAM grant. */
        if (!emu->dma_next_cycle[channel]) {
            unsigned ppre = (emu->rcc_cfgr >> 8) & 7u;
            unsigned divider = ppre < 4u ? 1u : 1u << (ppre - 3u);
            emu->dma_next_cycle[channel] = now + F103_DMA_ELEMENT_CYCLES + 4u * divider + (divider > 1u ? 4u : 0u);
        }
        return now >= emu->dma_next_cycle[channel] && now >= emu->dma_bus_free_cycle;
    }
    if (mode == DMA_REQUEST_FIXED)
        return !channel && !(control & 0x10u) && emu->dma_cpar[channel] == 0x4001244cu && (emu->adc_cr & 0x101u) == 0x101u &&
               (emu->adc_isr & 2u);
    uint32_t request = emu->dmamux_ccr[channel] & 0x7Fu;
    uint32_t peripheral = emu->dma_cpar[channel];
    if (request == 5u && !(control & 0x10u) && peripheral == 0x40012440u) return (emu->adc_cfgr1 & 1u) && (emu->adc_isr & 4u);
    if ((emu->uart_cr1[0] & 1u) == 0u) return 0;
    if (request == 0x32u && !(control & 0x10u) && peripheral == 0x40013824u)
        return (emu->uart_cr3[0] & 0x40u) && (emu->uart_isr[0] & 0x20u);
    if (request == 0x33u && (control & 0x10u) && peripheral == 0x40013828u)
        return (emu->uart_cr1[0] & 8u) && (emu->uart_cr3[0] & 0x80u) && (emu->uart_isr[0] & 0x80u);
    return 0;
}

static int dma_apb_range(uint32_t address) { return address >= 0x40000000u && address < 0x40020000u; }

static void dma_tick_at(cortex_emu_t *emu, uint64_t now, int memory_only) {
    dma_channel_profile_t profile = dma_channel_profile(emu);
    if (profile.request_mode != DMA_REQUEST_NONE) {
        if (!(emu->rcc_ahbenr & 1u)) return;
        uint32_t channels = profile.transfer_channels;
        int is_c0 = emu->device_type == CORTEX_EMU_DEVICE_STM32C0;
        for (uint32_t iter = 0u; iter < (is_c0 ? 8u : 1u); iter++) {
            if (is_c0 && iter > 0u && emu->dma_bus_free_cycle > emu->total_cycles) break;
            uint32_t selected = channels;
            uint32_t selected_priority = 0u;
            for (uint32_t channel = 0u; channel < channels; channel++) {
                if (memory_only && !(emu->dma_ccr[channel] & 0x4000u)) continue;
                uint32_t priority = (emu->dma_ccr[channel] >> 12) & 3u;
                int ready = dma_request_ready(emu, profile.request_mode, channel, now);
                if (ready && is_c0 && emu->dma_progress[channel] > 0u && emu->dma_bus_free_cycle > emu->total_cycles) ready = 0;
                if (ready && (selected == channels || priority > selected_priority)) {
                    selected = channel;
                    selected_priority = priority;
                }
            }
            if (selected == channels) break;
            uint32_t channel = selected;
            if (profile.request_mode == DMA_REQUEST_FIXED && !(emu->dma_ccr[channel] & 0x4000u)) emu->dma_next_cycle[channel] = 0;
            uint32_t control = emu->dma_ccr[channel];
            uint32_t count = emu->dma_cndtr[channel];
            uint32_t peripheral = emu->dma_cpar[channel];
            uint32_t transmit = control & 0x10u;
            uint32_t peripheral_width = 1u << ((control >> 8) & 3u);
            uint32_t memory_width = 1u << ((control >> 10) & 3u);
            uint32_t progress = emu->dma_progress[channel];
            uint32_t memory = emu->dma_cmar[channel] + ((control & 0x80u) ? progress * memory_width : 0u);
            peripheral += (control & 0x40u) ? progress * peripheral_width : 0u;
            uint32_t source = transmit ? memory : peripheral;
            uint32_t destination = transmit ? peripheral : memory;
            uint32_t source_width = transmit ? memory_width : peripheral_width;
            uint32_t destination_width = transmit ? peripheral_width : memory_width;
            uint32_t flags = 0u;
            int dest_valid = (control & 0x4000u)
                                 ? (dma_sram_range(emu, destination, 1u, destination_width) || (is_c0 && dma_apb_range(destination)))
                                 : dma_sram_range(emu, memory, 1u, memory_width);
            if (source_width > 4u || destination_width > 4u || (source & (source_width - 1u)) || (destination & (destination_width - 1u)) ||
                !dest_valid ||
                (profile.request_mode == DMA_REQUEST_FIXED && (control & 0x4000u) && !dma_sram_range(emu, source, 1u, source_width))) {
                flags = 8u;
                emu->dma_ccr[channel] &= ~1u;
            } else {
                uint32_t value = source_width == 1u   ? cortex_emu_read8(emu, source)
                                 : source_width == 2u ? cortex_emu_read16(emu, source)
                                                      : cortex_emu_read32(emu, source);
                if (destination_width == 1u)
                    cortex_emu_write8(emu, destination, value);
                else if (destination_width == 2u)
                    cortex_emu_write16(emu, destination, value);
                else
                    cortex_emu_write32(emu, destination, value);
                emu->dma_progress[channel]++;
                emu->dma_cndtr[channel] = --count;
                if (is_c0) {
                    uint32_t divider = emu->clock_pclk_hz ? emu->clock_hclk_hz / emu->clock_pclk_hz : 1u;
                    int src_apb = dma_apb_range(source);
                    int dst_apb = dma_apb_range(destination);
                    int src_sram = dma_sram_range(emu, source, 1u, source_width);
                    int dst_sram = dma_sram_range(emu, destination, 1u, destination_width);
                    uint64_t start = emu->dma_bus_free_cycle > emu->total_cycles ? emu->dma_bus_free_cycle : emu->total_cycles;
                    uint64_t apb_busy =
                        emu->apb_write_free_cycle > emu->apb_dma_free_cycle ? emu->apb_write_free_cycle : emu->apb_dma_free_cycle;
                    if ((src_apb || dst_apb) && apb_busy > start) start = apb_busy;
                    uint32_t beat_cycles = 4u;
                    if (src_apb && dst_apb) {
                        uint32_t apb_cost = divider > 1u ? 4u * divider : 4u;
                        emu->apb_dma_free_cycle = start + apb_cost;
                        beat_cycles = apb_cost + (divider > 1u ? 2u * divider : 4u);
                    } else if (src_apb) {
                        uint32_t apb_cost = divider > 1u ? 2u * divider : 3u;
                        emu->apb_dma_free_cycle = start + apb_cost;
                        if (dst_sram) {
                            emu->sram_dma_start_cycle = start + apb_cost;
                            emu->sram_dma_free_cycle = start + apb_cost + 1u;
                        }
                        beat_cycles = apb_cost + (divider > 1u ? divider : 2u);
                    } else if (dst_apb) {
                        uint32_t apb_cost = divider > 1u ? 2u * divider + 2u : 2u;
                        if (src_sram) {
                            emu->sram_dma_start_cycle = start + 1u;
                            emu->sram_dma_free_cycle = start + 2u;
                        }
                        emu->apb_dma_free_cycle = start + apb_cost;
                        beat_cycles = apb_cost + (divider > 1u ? divider : 2u);
                    } else if (src_sram || dst_sram) {
                        emu->sram_dma_start_cycle = start;
                        emu->sram_dma_free_cycle = start + 6u;
                        beat_cycles = 6u;
                    }
                    emu->dma_bus_free_cycle = start + beat_cycles;
                }
                if (profile.request_mode == DMA_REQUEST_FIXED && !(control & 0x4000u) && peripheral == 0x4000380cu) {
                    emu->sram_dma_start_cycle = now;
                    emu->sram_dma_free_cycle = now + F103_DMA_SRAM_GRANT_CYCLES;
                }
                if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (control & 0x4000u)) {
                    emu->dma_bus_free_cycle = now + F103_DMA_ELEMENT_CYCLES;
                    emu->sram_dma_start_cycle = now;
                    emu->sram_dma_free_cycle = now + F103_DMA_SRAM_GRANT_CYCLES;
                    /* A sustained CPU store stream loses a write-buffer
                       slot on the first grant and every fifth thereafter. */
                    emu->f103_dma_write_recovery = emu->dma_progress[channel] % 5u == 1u;
                }
                if (count == emu->dma_initial_count[channel] / 2u) flags |= 4u;
                if (!count) {
                    flags |= 2u;
                    if (control & 0x20u) {
                        emu->dma_cndtr[channel] = emu->dma_initial_count[channel];
                        emu->dma_progress[channel] = 0u;
                    }
                }
            }
            uint32_t shift = channel * 4u;
            uint32_t previous = (emu->dma_isr >> shift) & 0x0Fu;
            if (flags) emu->dma_isr |= (flags | 1u) << shift;
            if ((flags & ~previous & control & 0x0Eu) != 0u)
                emu_set_pending_exception(emu, 16u + (profile.request_mode == DMA_REQUEST_FIXED ? 11u + channel
                                                      : channel == 0u                           ? 9u
                                                                                                : 10u));
        }
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        for (int ch = 0; ch < DMA_CHANNELS; ch++) {
            uint32_t ccr = emu->dma_ccr[ch];
            if (!(ccr & 1)) continue;
            uint32_t cnt = emu->dma_cndtr[ch];
            if (cnt == 0) continue;
            uint32_t periph = emu->dma_cpar[ch];
            uint32_t mem = emu->dma_cmar[ch];
            uint32_t dir = (ccr >> 4) & 1;
            uint32_t msize = (ccr >> 10) & 3;
            uint32_t psize = (ccr >> 8) & 3;
            uint32_t minc = (ccr >> 7) & 1;
            uint32_t pinc = (ccr >> 6) & 1;
            if (dir == 0) {
                cortex_emu_write32(emu, mem, cortex_emu_read32(emu, periph));
            } else {
                cortex_emu_write32(emu, periph, cortex_emu_read32(emu, mem));
            }
            cnt--;
            emu->dma_cndtr[ch] = cnt;
            if (minc) emu->dma_cmar[ch] = mem + (1u << msize);
            if (pinc) emu->dma_cpar[ch] = emu->dma_cpar[ch] + (1u << psize);
            if (cnt == 0) {
                emu->dma_isr |= 1u << ((uint32_t)ch * 4 + 1);
                if (ccr & 2) {
                    int irq;
                    if (ch == 0)
                        irq = 9;
                    else if (ch <= 2)
                        irq = 10;
                    else
                        irq = 11;
                    emu->nvic_pending |= (1u << irq);
                }
            }
        }
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) {
        if (!(emu->rcc_ahb1enr & 0x400000u) || !(emu->dma_stream_control & 1u)) return;
        uint32_t index = emu->dma_stream_initial_count - emu->dma_stream_count;
        uint32_t width = dma_stream_width(emu->dma_stream_control);
        uint32_t source = emu->dma_stream_source + width * index;
        uint32_t destination = emu->dma_stream_destination + width * index;
        if (width == 1)
            cortex_emu_write8(emu, destination, cortex_emu_read8(emu, source));
        else if (width == 2)
            cortex_emu_write16(emu, destination, cortex_emu_read16(emu, source));
        else
            cortex_emu_write32(emu, destination, cortex_emu_read32(emu, source));
        emu->dma_stream_count--;
        if (emu->dma_stream_count == emu->dma_stream_initial_count / 2u) emu->dma_stream_status |= 0x10u;
        if (!emu->dma_stream_count) {
            emu->dma_stream_status |= 0x20u;
            emu->dma_stream_control &= ~1u;
        }
        return;
    }
    for (int ch = 0; ch < DMA_CHANNELS; ch++) {
        uint32_t ccr = emu->dma_ccr[ch];
        if (!(ccr & 1)) continue;
        uint32_t cnt = emu->dma_cndtr[ch];
        if (cnt == 0) continue;
        uint32_t periph = emu->dma_cpar[ch];
        uint32_t mem = emu->dma_cmar[ch];
        uint32_t dir = (ccr >> 4) & 1;
        uint32_t msize = (ccr >> 10) & 3;
        uint32_t psize = (ccr >> 8) & 3;
        uint32_t minc = (ccr >> 7) & 1;
        uint32_t pinc = (ccr >> 6) & 1;
        if (dir == 0) {
            cortex_emu_write32(emu, mem, cortex_emu_read32(emu, periph));
        } else {
            cortex_emu_write32(emu, periph, cortex_emu_read32(emu, mem));
        }
        cnt--;
        emu->dma_cndtr[ch] = cnt;
        if (minc) emu->dma_cmar[ch] = mem + (1u << msize);
        if (pinc) emu->dma_cpar[ch] = emu->dma_cpar[ch] + (1u << psize);
        if (cnt == 0) {
            emu->dma_isr |= 1u << ((uint32_t)ch * 4 + 1);
            if (ccr & 2) {
                int irq;
                if (ch == 0)
                    irq = 9;
                else if (ch <= 2)
                    irq = 10;
                else
                    irq = 11;
                emu->nvic_pending |= (1u << irq);
            }
        }
    }
}

/* Advance the single DMA1 master in HCLK time, including deadlines between
   CPU instructions. A successful SRAM copy element arbitrates for a read
   and a write. CPU requests that overlap those grants can lose SRAM clocks. */
uint32_t emu_f103_dma_advance(cortex_emu_t *emu, uint32_t cycles, uint32_t sram_request_cycles, unsigned turnaround,
                              f103_sram_restart_t restart) {
    if (!(emu->rcc_ahbenr & 1u)) return cycles;
    uint64_t end = emu->total_cycles + cycles;
    uint64_t request_end = emu->total_cycles + sram_request_cycles;
    unsigned channels = dma_channel_profile(emu).transfer_channels;
    if (sram_request_cycles && emu->total_cycles < emu->sram_dma_free_cycle) {
        unsigned restart_cycles = restart == F103_SRAM_LOAD_RESTART || (restart == F103_SRAM_STORE_RESTART && emu->f103_dma_write_recovery);
        uint32_t wait = (uint32_t)(emu->sram_dma_free_cycle - emu->total_cycles) + restart_cycles;
        end += wait;
        request_end += wait;
        /* An isolated load executes its fetch before requesting data on
           the SRAM slave. A busy grant at issue delays only that fetch. */
        if (restart != F103_SRAM_FETCH_THEN_LOAD) emu->dma_bus_free_cycle += turnaround;
        emu->sram_dma_free_cycle = emu->total_cycles;
    }
    for (;;) {
        uint64_t event = UINT64_MAX;
        for (unsigned channel = 0; channel < channels; channel++) {
            if ((emu->dma_ccr[channel] & 0x4001u) != 0x4001u || !emu->dma_cndtr[channel]) continue;
            uint64_t ready = emu->dma_next_cycle[channel];
            if (ready < emu->total_cycles) ready = emu->total_cycles;
            if (ready < emu->dma_bus_free_cycle) ready = emu->dma_bus_free_cycle;
            if (ready < event) event = ready;
        }
        if (event > end) break;
        dma_tick_at(emu, event, 1);
        if (sram_request_cycles && event < request_end && emu->sram_dma_free_cycle == event + F103_DMA_SRAM_GRANT_CYCLES) {
            int during_fetch = restart == F103_SRAM_FETCH_THEN_LOAD && event == emu->total_cycles;
            unsigned restart_cycles = restart == F103_SRAM_LOAD_RESTART || (restart == F103_SRAM_FETCH_THEN_LOAD && !during_fetch) ||
                                      (restart == F103_SRAM_STORE_RESTART && emu->f103_dma_write_recovery);
            uint32_t wait = F103_DMA_SRAM_GRANT_CYCLES + restart_cycles;
            end += wait;
            request_end += wait;
            /* The CPU can keep the SRAM slave across overlapping data
               phases, in addition to the single isolated transaction. */
            if (!during_fetch) emu->dma_bus_free_cycle += turnaround;
            /* This instruction already waited for the grant. */
            emu->sram_dma_free_cycle = event;
        }
    }
    return (uint32_t)(end - emu->total_cycles);
}

void emu_dma_tick(cortex_emu_t *emu) { dma_tick_at(emu, emu->total_cycles, 0); }

/* Effective SRAM word service under CPU polling, not an isolated bus latency.
   See docs/stm32f401-timing.md for the differential calibration. */
void emu_f401_dma_advance(cortex_emu_t *emu, uint32_t cycles) {
    if (!(emu->rcc_ahb1enr & 0x400000u) || !(emu->dma_stream_control & 1u)) return;
    if (!emu_f401_hsi_timing(emu) || dma_stream_width(emu->dma_stream_control) != 4u) {
        emu_dma_tick(emu);
        return;
    }
    /* Quarter-cycle units retain fractional throughput over successive words. */
    emu->dma_stream_phase += 4u * cycles;
    while (emu->dma_stream_phase >= 21u && (emu->dma_stream_control & 1u)) {
        emu->dma_stream_phase -= 21u;
        emu_dma_tick(emu);
    }
}
