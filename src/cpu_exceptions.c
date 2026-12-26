#include "cortex_emu_internal.h"

int emu_evaluate_condition(const cortex_emu_t *emu, uint32_t cond) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        switch (cond) {
            case 0: return flagZ(emu);
            case 1: return !flagZ(emu);
            case 2: return flagC(emu);
            case 3: return !flagC(emu);
            case 4: return flagN(emu);
            case 5: return !flagN(emu);
            case 6: return flagV(emu);
            case 7: return !flagV(emu);
            case 8: return flagC(emu) && !flagZ(emu);
            case 9: return !flagC(emu) || flagZ(emu);
            case 10: return flagN(emu) == flagV(emu);
            case 11: return flagN(emu) != flagV(emu);
            case 12: return !flagZ(emu) && (flagN(emu) == flagV(emu));
            case 13: return flagZ(emu) || (flagN(emu) != flagV(emu));
            default: return 1;
        }
    }
    switch (cond) {
        case 0: return flagZ(emu);
        case 1: return !flagZ(emu);
        case 2: return flagC(emu);
        case 3: return !flagC(emu);
        case 4: return flagN(emu);
        case 5: return !flagN(emu);
        case 6: return flagV(emu);
        case 7: return !flagV(emu);
        case 8: return flagC(emu) && !flagZ(emu);
        case 9: return !flagC(emu) || flagZ(emu);
        case 10: return flagN(emu) == flagV(emu);
        case 11: return flagN(emu) != flagV(emu);
        case 12: return !flagZ(emu) && (flagN(emu) == flagV(emu));
        case 13: return flagZ(emu) || (flagN(emu) != flagV(emu));
        default: return 1;
    }
}

static uint32_t emu_enter_hard_fault(cortex_emu_t *emu, uint32_t code) {
    emu->hard_fault_count++;
    emu->hard_fault_code = code;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        emu->rp2350_stop[0] = CORTEX_EMU_RP2350_STOP_FAULT;
        emu->rp2350_stop[1] = emu->last_pc;
        emu->rp2350_stop[3] = code;
        emu->halted = 1;
        return 0;
    }
    if (emu->active_exception == 3 || emu->active_exception == 2) {
        emu->lockup = 1;
        emu->halted = 1;
        return 0;
    }
    emu_enter_exception(emu, 3);
    return 3;
}

uint32_t emu_raise_configurable_fault(cortex_emu_t *emu, int32_t fault_exc, uint32_t cfsr_bit, uint32_t fault_addr, int addr_valid,
                                      uint32_t legacy_code) {
    if (emu->core_type <= CORTEX_EMU_CORE_M0PLUS)
        return emu_enter_hard_fault(emu, legacy_code);
    emu->scb_cfsr |= cfsr_bit;
    if (addr_valid) {
        if (fault_exc == 4) {
            emu->scb_mmfar = fault_addr;
            emu->scb_cfsr |= 1u << 7;
        } else if (fault_exc == 5) {
            emu->scb_bfar = fault_addr;
            emu->scb_cfsr |= 1u << 15;
        }
    }
    uint32_t enable_mask = fault_exc == 4 ? (1u << 16) : fault_exc == 5 ? (1u << 17) : fault_exc == 6 ? (1u << 18) : 0u;
    int can_take = (emu->scb_shcsr & enable_mask) != 0 && emu->active_exception != 2 && emu->active_exception != 3 &&
                   !(emu->primask & 1u) && !(emu->faultmask & 1u);
    if (can_take) {
        uint32_t fault_prio = emu_get_sys_exception_priority(emu, fault_exc);
        if ((!emu->basepri || fault_prio < emu->basepri) &&
            (emu->active_exception == 0 || fault_prio < emu_get_active_exception_priority(emu))) {
            emu_enter_exception(emu, fault_exc);
            return (uint32_t)fault_exc;
        }
    }
    emu->scb_hfsr |= 1u << 30;
    return emu_enter_hard_fault(emu, legacy_code);
}

uint32_t emu_hard_fault(cortex_emu_t *emu, uint32_t code) {
    if (code == CORTEX_EMU_FAULT_UNIMPL_32 && emu->stop_on_unimplemented) {
        emu->execution_stop = CORTEX_EMU_STOP_UNCLASSIFIED_INSN;
        emu->execution_stop_address = emu->last_pc;
        emu->halted = 1;
        return 0;
    }
    if (emu->core_type >= CORTEX_EMU_CORE_M3 && emu->device_type != CORTEX_EMU_DEVICE_RP2350) {
        if (code == CORTEX_EMU_FAULT_NO_COPROCESSOR) return emu_raise_configurable_fault(emu, 6, 1u << 19, 0, 0, code);
        if (code == CORTEX_EMU_FAULT_UNDEFINED_INSN || code == CORTEX_EMU_FAULT_BAD_COND || code == CORTEX_EMU_FAULT_BAD_MISC ||
            code == CORTEX_EMU_FAULT_UNIMPL_32)
            return emu_raise_configurable_fault(emu, 6, 1u << 16, 0, 0, code);
        if (code == CORTEX_EMU_FAULT_INVALID_PC) {
            if (!(emu->xpsr & 0x01000000u)) return emu_raise_configurable_fault(emu, 6, 1u << 17, 0, 0, code);
            return emu_raise_configurable_fault(emu, 5, 1u << 8, 0, 0, code);
        }
        if (code == CORTEX_EMU_FAULT_STACK_OVERFLOW && emu_is_v8m(emu)) return emu_raise_configurable_fault(emu, 6, 1u << 20, 0, 0, code);
    }
    return emu_enter_hard_fault(emu, code);
}

void emu_set_pending_exception(cortex_emu_t *emu, int32_t exc_num) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (exc_num >= 16 && exc_num < 16 + MAX_IRQ)
            emu->nvic_pending |= (1u << (exc_num - 16));
        else if (exc_num == 15)
            emu->nvic_pending |= 0x80000000u;
        return;
    }
    int irq_count = emu_irq_count(emu);
    if (exc_num >= 16 && exc_num < 16 + irq_count) {
        int irq = exc_num - 16;
        if (irq < 64)
            emu->nvic_pending |= UINT64_C(1) << irq;
        else
            emu->nvic_pending_ext[(irq - 64) >> 6] |= UINT64_C(1) << (irq & 63);
    } else if (exc_num == 15)
        emu->systick_pending = 1;
    else if (exc_num == 14)
        emu->pendsv_pending = 1;
}

uint32_t emu_get_irq_priority(const cortex_emu_t *emu, int32_t irqn) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (irqn < 0 || irqn >= MAX_IRQ) return 255;
        int byte_idx = irqn >> 2;
        int shift = (irqn & 3) << 3;
        uint32_t prio = (emu->nvic_ipr[byte_idx] >> shift) & 0xFF;
        if (emu->core_type <= CORTEX_EMU_CORE_M0PLUS) return prio >> 6;
        return prio;
    }
    int irq_count = emu_irq_count(emu);
    if (irqn < 0 || irqn >= irq_count) return 255;
    int byte_idx = irqn >> 2;
    int shift = (irqn & 3) << 3;
    uint32_t prio = (emu->nvic_ipr[byte_idx] >> shift) & 0xFF;
    if (emu->core_type <= CORTEX_EMU_CORE_M0PLUS) return prio >> 6;
    return prio;
}

uint32_t emu_get_sys_exception_priority(const cortex_emu_t *emu, int32_t exc_num) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (exc_num <= 3) return 0;
        uint32_t byte_val = 0;
        if (exc_num >= 8 && exc_num <= 11)
            byte_val = (emu->scb_shpr2 >> (((uint32_t)(exc_num - 8)) << 3)) & 0xFF;
        else if (exc_num >= 12 && exc_num <= 15)
            byte_val = (emu->scb_shpr3 >> (((uint32_t)(exc_num - 12)) << 3)) & 0xFF;
        if (emu->core_type <= CORTEX_EMU_CORE_M0PLUS) return byte_val >> 6;
        return byte_val;
    }
    if (exc_num <= 3) return 0;
    uint32_t byte_val = 0;
    if (exc_num >= 4 && exc_num <= 7 && emu->core_type >= CORTEX_EMU_CORE_M3)
        byte_val = (emu->scb_shpr1 >> (((uint32_t)(exc_num - 4)) << 3)) & 0xFF;
    else if (exc_num >= 8 && exc_num <= 11)
        byte_val = (emu->scb_shpr2 >> (((uint32_t)(exc_num - 8)) << 3)) & 0xFF;
    else if (exc_num >= 12 && exc_num <= 15)
        byte_val = (emu->scb_shpr3 >> (((uint32_t)(exc_num - 12)) << 3)) & 0xFF;
    if (emu->core_type <= CORTEX_EMU_CORE_M0PLUS) return byte_val >> 6;
    return byte_val;
}

uint32_t emu_get_active_exception_priority(const cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (emu->active_exception == 0) return 256;
        if (emu->active_exception < 16) return emu_get_sys_exception_priority(emu, emu->active_exception);
        return emu_get_irq_priority(emu, emu->active_exception - 16);
    }
    if (emu->active_exception == 0) return 256;
    if (emu->active_exception < 16) return emu_get_sys_exception_priority(emu, emu->active_exception);
    return emu_get_irq_priority(emu, emu->active_exception - 16);
}

static int emu_claim_pending_interrupt(cortex_emu_t *emu, int returning_to_thread) {
    if ((emu->primask & 1u) || (emu->faultmask & 1u)) return 0;
    uint32_t active_prio = returning_to_thread ? 256u : emu_get_active_exception_priority(emu);
    uint32_t best_prio = 256u;
    int best_exception = 0;
    if (emu->pendsv_pending) {
        best_prio = emu_get_sys_exception_priority(emu, 14);
        best_exception = 14;
    }
    if (emu->systick_pending && emu_get_sys_exception_priority(emu, 15) < best_prio) {
        best_prio = emu_get_sys_exception_priority(emu, 15);
        best_exception = 15;
    }
    uint64_t pending_lo = emu->nvic_pending & emu->nvic_enabled;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) pending_lo &= ~(uint64_t)emu->f401_deferred_irq;
    uint64_t pending_ext[3] = {emu->nvic_pending_ext[0] & emu->nvic_enabled_ext[0], emu->nvic_pending_ext[1] & emu->nvic_enabled_ext[1],
                               emu->nvic_pending_ext[2] & emu->nvic_enabled_ext[2]};
    if (pending_lo || pending_ext[0] || pending_ext[1] || pending_ext[2]) {
        int irq_count = emu_irq_count(emu);
        for (int irq = 0; irq < irq_count; ++irq) {
            uint64_t pending = irq < 64 ? pending_lo : pending_ext[(irq - 64) >> 6];
            if (!(pending & (UINT64_C(1) << (irq & 63)))) continue;
            uint32_t priority = emu_get_irq_priority(emu, irq);
            if (priority < best_prio) {
                best_prio = priority;
                best_exception = irq + 16;
            }
        }
    }
    if (!best_exception || best_prio >= active_prio ||
        (emu->basepri && emu->core_type > CORTEX_EMU_CORE_M0PLUS && best_prio >= emu->basepri))
        return 0;
    if (best_exception >= 16) {
        int irq = best_exception - 16;
        if (irq < 64)
            emu->nvic_pending &= ~(UINT64_C(1) << irq);
        else
            emu->nvic_pending_ext[(irq - 64) >> 6] &= ~(UINT64_C(1) << (irq & 63));
    } else if (best_exception == 14)
        emu->pendsv_pending = 0;
    else
        emu->systick_pending = 0;
    return best_exception;
}

void emu_check_pending_interrupts(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (emu->primask & 1) return;
        uint32_t active_prio = emu_get_active_exception_priority(emu);
        /* SysTick */
        if (emu->nvic_pending & 0x80000000u) {
            uint32_t systick_prio = emu_get_sys_exception_priority(emu, 15);
            if (emu->active_exception == 0 || systick_prio < active_prio) {
                emu->nvic_pending &= ~0x80000000u;
                emu_enter_exception(emu, 15);
                return;
            }
        }
        uint32_t pending = emu->nvic_pending & emu->nvic_enabled;
        if (pending == 0) return;
        int best_irq = -1;
        uint32_t best_prio = 256;
        for (int i = 0; i < MAX_IRQ; i++) {
            if (pending & (1u << i)) {
                uint32_t prio = emu_get_irq_priority(emu, i);
                if (prio < best_prio) {
                    best_prio = prio;
                    best_irq = i;
                }
            }
        }
        if (best_irq >= 0) {
            if (emu->active_exception == 0 || best_prio < active_prio) {
                emu->nvic_pending &= ~(1u << best_irq);
                emu_enter_exception(emu, best_irq + 16);
            }
        }
        return;
    }
    int exception = emu_claim_pending_interrupt(emu, 0);
    if (exception) emu_enter_exception(emu, exception);
}

static void emu_set_exception_target(cortex_emu_t *emu, int32_t exc_num, uint32_t vector_addr) {
    emu->regs[15] = vector_addr & ~1u;
    emu->active_exception = exc_num;
    emu->xpsr = (emu->xpsr & 0xFFFFFE00u) | (uint32_t)(exc_num & 0x1FF);
    emu->xpsr = (emu->xpsr & ~0x01000000u) | ((vector_addr & 1u) << 24);
    emu->it_state = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_W600) {
        emu->total_cycles += 20u;
        if (emu->systick_ctrl & 1u) emu_systick_tick(emu, 20u);
    }
    if (emu->wcet_enabled) emu_wcet_on_exception_enter(emu, exc_num, vector_addr & ~1u);
}

void emu_enter_exception(cortex_emu_t *emu, int32_t exc_num) {
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && exc_num != 4 && exc_num != 5 && exc_num != 6 && exc_num != 11 &&
        exc_num != 14 && exc_num != 15 && (exc_num < 16 || exc_num >= 16 + emu_irq_count(emu))) {
        emu->exception_entry_count++;
        emu->rp2350_stop[0] = CORTEX_EMU_RP2350_STOP_EXCEPTION;
        emu->rp2350_stop[1] = emu->regs[15];
        emu->rp2350_stop[3] = (uint32_t)exc_num;
        emu->halted = 1;
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->exception_entry_count++;
        if (exc_num >= 16 && exc_num < 16 + MAX_IRQ) emu->irq_entry_count[exc_num - 16]++;
        uint32_t sp = emu->regs[13];
        sp -= 32;
        emu_record_stack_pointer(emu, sp);
        emu_record_shadow_stack(emu, emu->regs[15], sp);
        if (exc_num != 3 && emu_check_stack_overflow(emu, sp)) {
            emu_hard_fault(emu, CORTEX_EMU_FAULT_STACK_OVERFLOW);
            return;
        }
        cortex_emu_write32(emu, sp + 0, emu->regs[0]);
        cortex_emu_write32(emu, sp + 4, emu->regs[1]);
        cortex_emu_write32(emu, sp + 8, emu->regs[2]);
        cortex_emu_write32(emu, sp + 12, emu->regs[3]);
        cortex_emu_write32(emu, sp + 16, emu->regs[12]);
        cortex_emu_write32(emu, sp + 20, emu->regs[14]);
        cortex_emu_write32(emu, sp + 24, emu->regs[15]);
        uint32_t it = emu->it_state;
        uint32_t saved_xpsr = (emu->xpsr & 0xF9FF03FFu) | ((it & 0x03u) << 25) | ((it & 0xFCu) << 8);
        cortex_emu_write32(emu, sp + 28, saved_xpsr);
        emu->regs[13] = sp;
        emu->regs[14] = (emu->active_exception != 0) ? 0xFFFFFFF1u : 0xFFFFFFF9u;
        uint32_t vector_base = (emu->syscfg_cfgr1 & 3u) == 3u ? emu->sram_base : emu->flash_base;
        uint32_t vector_addr = cortex_emu_read32(emu, vector_base + (uint32_t)(exc_num * 4));
        emu_set_exception_target(emu, exc_num, vector_addr);
        return;
    }
    emu->exception_entry_count++;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        emu->rp2350_exclusive_width = 0;
        if (exc_num >= 16 && exc_num < 16 + MAX_IRQ) ++emu->irq_entry_count[exc_num - 16];
    }
    int use_psp = emu->active_exception == 0 && (emu->control & 2u);
    int extended = (emu->cpu_features & EMU_FEATURE_FPU) && (emu->control & 4u);
    uint32_t sp = emu->regs[13];
    uint32_t alignment = (emu->scb_ccr & 0x200u) && (sp & 4u) ? 4u : 0u;
    sp -= (extended ? 104u : 32u) + alignment;
    emu_record_shadow_stack(emu, emu->regs[15], sp);
    if (exc_num != 3 && emu_check_stack_overflow(emu, sp)) {
        if (emu->core_type >= CORTEX_EMU_CORE_M3) emu->scb_hfsr |= 1u << 30;
        emu_enter_hard_fault(emu, CORTEX_EMU_FAULT_STACK_OVERFLOW);
        return;
    }
    cortex_emu_write32(emu, sp + 0, emu->regs[0]);
    cortex_emu_write32(emu, sp + 4, emu->regs[1]);
    cortex_emu_write32(emu, sp + 8, emu->regs[2]);
    cortex_emu_write32(emu, sp + 12, emu->regs[3]);
    cortex_emu_write32(emu, sp + 16, emu->regs[12]);
    cortex_emu_write32(emu, sp + 20, emu->regs[14]);
    cortex_emu_write32(emu, sp + 24, emu->regs[15]);
    uint32_t it = emu->it_state;
    uint32_t saved_xpsr = (emu->xpsr & 0xF9FF01FFu) | ((it & 0x03u) << 25) | ((it & 0xFCu) << 8) | (alignment ? 0x200u : 0u);
    cortex_emu_write32(emu, sp + 28, saved_xpsr);
    if (extended) {
        for (uint32_t index = 0; index < 16; index++) cortex_emu_write32(emu, sp + 32 + index * 4, emu->fpu_registers[index]);
        cortex_emu_write32(emu, sp + 96, emu->fpu_fpscr);
        cortex_emu_write32(emu, sp + 100, 0);
    }
    if (use_psp) {
        emu->psp = sp;
        emu->regs[13] = emu->msp;
    } else {
        emu->regs[13] = sp;
    }
    emu->regs[14] = emu->active_exception != 0 ? 0xFFFFFFF1u : use_psp ? 0xFFFFFFFDu : 0xFFFFFFF9u;
    if (extended) emu->regs[14] &= ~0x10u;
    if (emu->cpu_features & EMU_FEATURE_FPU) emu->control &= ~4u;
    uint32_t vector_addr = cortex_emu_read32(emu, emu->scb_vtor + (uint32_t)(exc_num * 4));
    emu_set_exception_target(emu, exc_num, vector_addr);
}

void emu_exit_exception(cortex_emu_t *emu, uint32_t exc_return) {
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        uint32_t normalized = (emu->cpu_features & EMU_FEATURE_FPU) ? (exc_return | 0x10u) : exc_return;
        if (emu->active_exception == 0 || (normalized != 0xfffffff1u && normalized != 0xfffffff9u && normalized != 0xfffffffdu)) {
            emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);
            return;
        }
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->exception_exit_count++;
        uint32_t sp = emu->regs[13];
        emu->regs[0] = cortex_emu_read32(emu, sp + 0);
        emu->regs[1] = cortex_emu_read32(emu, sp + 4);
        emu->regs[2] = cortex_emu_read32(emu, sp + 8);
        emu->regs[3] = cortex_emu_read32(emu, sp + 12);
        emu->regs[12] = cortex_emu_read32(emu, sp + 16);
        emu->regs[14] = cortex_emu_read32(emu, sp + 20);
        emu->regs[15] = cortex_emu_read32(emu, sp + 24);
        uint32_t stacked_xpsr = cortex_emu_read32(emu, sp + 28);
        emu->it_state = (uint8_t)(((stacked_xpsr >> 25) & 0x03u) | ((stacked_xpsr >> 8) & 0xFCu));
        emu->xpsr = stacked_xpsr & 0xF9FF03FFu;
        sp += 32;
        emu->regs[13] = sp;
        emu->active_exception = (int32_t)(emu->xpsr & 0x1FF);
        /* Cortex-M0 architectural unstack/return latency. It is charged by the
           execution loop after the EXC_RETURN instruction completes. */
        if (emu->core_type <= CORTEX_EMU_CORE_M0PLUS) emu->exception_return_penalty += 15u;
        if (emu->wcet_enabled) emu_wcet_on_exception_exit(emu);
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu->exception_return_penalty += 15u;
    emu->exception_exit_count++;
    emu_timer_exception_return(emu, emu->active_exception);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && emu->active_exception > 0) {
        /* Basic frame, returning to Thread on MSP. Reuse the stacked frame if
           another interrupt is eligible against Thread's execution priority. */
        int next = exc_return == 0xfffffff9u ? emu_claim_pending_interrupt(emu, 1) : 0;
        if (next) {
            uint32_t vector = cortex_emu_read32(emu, emu->scb_vtor + (uint32_t)next * 4u);
            int sram = emu->last_pc - emu->sram_base < emu->sram_size && (vector & ~1u) - emu->sram_base < emu->sram_size &&
                       emu->scb_vtor - emu->sram_base < emu->sram_size;
            emu->exception_return_penalty += sram ? 10u : 3u;
            if (emu->wcet_enabled) emu_wcet_on_exception_exit(emu);
            emu->exception_entry_count++;
            if (next >= 16 && next < 16 + MAX_IRQ) ++emu->irq_entry_count[next - 16];
            emu->regs[14] = exc_return;
            emu_set_exception_target(emu, next, vector);
            return;
        }
        emu->exception_return_penalty += 9u;
    }
    int use_psp = (exc_return & 4u) != 0;
    uint32_t sp = use_psp ? emu->psp : emu->regs[13];
    emu->regs[0] = cortex_emu_read32(emu, sp + 0);
    emu->regs[1] = cortex_emu_read32(emu, sp + 4);
    emu->regs[2] = cortex_emu_read32(emu, sp + 8);
    emu->regs[3] = cortex_emu_read32(emu, sp + 12);
    emu->regs[12] = cortex_emu_read32(emu, sp + 16);
    emu->regs[14] = cortex_emu_read32(emu, sp + 20);
    emu->regs[15] = cortex_emu_read32(emu, sp + 24);
    uint32_t stacked_xpsr = cortex_emu_read32(emu, sp + 28);
    emu->it_state = (uint8_t)(((stacked_xpsr >> 25) & 0x03u) | ((stacked_xpsr >> 8) & 0xFCu));
    emu->xpsr = stacked_xpsr & 0xF9FF01FFu;
    if (!(exc_return & 0x10u)) {
        for (uint32_t index = 0; index < 16; index++) emu->fpu_registers[index] = cortex_emu_read32(emu, sp + 32 + index * 4);
        emu->fpu_fpscr = cortex_emu_read32(emu, sp + 96);
        sp += 104;
    } else
        sp += 32;
    if (stacked_xpsr & 0x200u) sp += 4;
    if (use_psp) {
        emu->msp = emu->regs[13];
        emu->psp = sp;
        emu->control |= 2u;
    } else if (exc_return & 8u) {
        emu->control &= ~2u;
    }
    if (emu->cpu_features & EMU_FEATURE_FPU) {
        if (exc_return & 0x10u)
            emu->control &= ~4u;
        else
            emu->control |= 4u;
    }
    emu->regs[13] = sp;
    emu->active_exception = (int32_t)(emu->xpsr & 0x1FF);
    if (emu->device_type == CORTEX_EMU_DEVICE_W600) {
        emu->total_cycles += 6u;
        if (emu->systick_ctrl & 1u) emu_systick_tick(emu, 6u);
    }
    if (emu->wcet_enabled) emu_wcet_on_exception_exit(emu);
}
