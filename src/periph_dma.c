#include "cortex_emu_internal.h"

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

void emu_dma_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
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
        } else {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
        }
        return;
    }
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
}

void emu_dma_tick(cortex_emu_t *emu) {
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
