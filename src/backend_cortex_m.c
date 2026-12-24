/* SPDX-License-Identifier: MIT */
#include "emu_machine.h"
#include "cortex_emu_internal.h"
#include <stdlib.h>

typedef struct {
    cortex_emu_t *emu;
    const emu_bus_t *bus;
    uint32_t core;
} cortex_backend_t;

static int machine_access(void *ctx, uint32_t addr, int write, unsigned width, uint32_t *value) {
    cortex_backend_t *s = ctx;
    uint64_t v = *value;
    emu_result_t r = s->bus->access(s->bus->context, s->core, write ? EMU_WRITE : EMU_READ, addr, width, &v);
    *value = (uint32_t)v;
    return r != EMU_OK;
}
static emu_result_t create(const emu_cpu_config_t *c, const emu_bus_t *bus, uint32_t core, void **out) {
    if (!c || !bus || !bus->direct || c->model > CORTEX_EMU_CORE_M85 ||
        (c->features & ~(EMU_CORTEX_FEATURE_DSP | EMU_CORTEX_FEATURE_FPU)) || c->code_base > UINT32_MAX || c->data_base > UINT32_MAX ||
        !c->code_size || !c->data_size || c->code_base + c->code_size > 0x40000000u || c->data_base + c->data_size > 0x40000000u ||
        (c->code_base < c->data_base + c->data_size && c->data_base < c->code_base + c->code_size))
        return EMU_INVALID;
    uint8_t *code = bus->direct(bus->context, c->code_base, c->code_size, 0);
    uint8_t *data = bus->direct(bus->context, c->data_base, c->data_size, 1);
    if (!code || !data) return EMU_INVALID;
    cortex_backend_t *s = calloc(1, sizeof(*s));
    if (!s) return EMU_NOMEM;
    s->emu = calloc(1, sizeof(*s->emu) + 1);
    if (!s->emu) {
        free(s);
        return EMU_NOMEM;
    }
    cortex_emu_configure(s->emu, c->model, (uint32_t)c->code_base, 0, (uint32_t)c->data_base, c->data_size, c->clock_hz);
    s->emu->flash_size = c->code_size;
    if ((c->features & EMU_CORTEX_FEATURE_FPU) && cortex_emu_configure_fpu(s->emu, 1)) {
        cortex_emu_destroy(s->emu);
        free(s);
        return EMU_UNSUPPORTED;
    }
    if ((c->features & EMU_CORTEX_FEATURE_DSP) && !(s->emu->cpu_features & EMU_FEATURE_DSP)) {
        cortex_emu_destroy(s->emu);
        free(s);
        return EMU_UNSUPPORTED;
    }
    /* The machine owns these mappings. A nonnull extended_memory selects checked fetch. */
    s->emu->flash_ptr = code;
    s->emu->sram_ptr = data;
    s->emu->extended_memory = code;
    s->bus = bus;
    s->core = core;
    s->emu->external_irq_count = c->model <= CORTEX_EMU_CORE_M0PLUS ? 32 : NVIC_IRQ_CAPACITY;
    s->emu->machine_access = machine_access;
    s->emu->machine_context = s;
    *out = s;
    return EMU_OK;
}
static void destroy(void *ptr) {
    cortex_backend_t *s = ptr;
    s->emu->extended_memory = NULL;
    cortex_emu_destroy(s->emu);
    free(s);
}
static emu_result_t reset(void *ptr, uint64_t entry) {
    cortex_backend_t *s = ptr;
    if (entry > UINT32_MAX || (entry & 1u)) return EMU_INVALID;
    cortex_emu_reset(s->emu);
    memset(s->emu->machine_irq_level, 0, sizeof(s->emu->machine_irq_level));
    cortex_emu_set_reg(s->emu, 15, (uint32_t)entry);
    return EMU_OK;
}
static unsigned popcount16(uint32_t v) {
    unsigned c = 0;
    v &= 0xFFFFu;
    while (v) {
        c += v & 1u;
        v >>= 1;
    }
    return c;
}
static int32_t sign_extend(uint32_t val, unsigned bits) {
    uint32_t mask = UINT32_C(1) << (bits - 1u);
    val &= (mask << 1) - 1u;
    return (int32_t)((val ^ mask) - mask);
}
static emu_result_t decode_meta(const void *ptr, const emu_bus_t *bus, uint64_t address, emu_insn_meta_t *out) {
    const cortex_backend_t *s = ptr;
    if (!bus || !bus->access || !out || address > UINT32_MAX || (address & 1u)) return EMU_INVALID;
    uint32_t core = s ? s->core : 0u;
    uint64_t raw1 = 0;
    emu_result_t r = bus->access(bus->context, core, EMU_FETCH, address, 2u, &raw1);
    if (r != EMU_OK) return r;
    uint32_t hw = (uint32_t)raw1 & 0xFFFFu;
    int is32 = (hw >> 11) >= 0x1Du;
    uint32_t pc = (uint32_t)address;
    uint32_t size = is32 ? 4u : 2u;
    uint32_t next_pc = pc + size;
    memset(out, 0, sizeof(*out));
    out->address = pc;
    out->length = size;
    out->next_address = next_pc;
    out->kind = EMU_INSN_ALU;
    out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
    out->base_cycles = 1u;

    if (!is32) {
        if ((hw & 0xF800u) == 0xE000u) {
            out->kind = EMU_INSN_BRANCH;
            out->target = (uint32_t)((int64_t)pc + 4 + ((int64_t)sign_extend(hw & 0x7FFu, 11u) << 1));
            out->flags = EMU_INSN_FLAG_HAS_TARGET;
            out->base_cycles = 3u;
            return EMU_OK;
        }
        if ((hw & 0xF000u) == 0xD000u && ((hw >> 8) & 0xFu) < 14u) {
            out->kind = EMU_INSN_COND_BRANCH;
            out->target = (uint32_t)((int64_t)pc + 4 + ((int64_t)sign_extend(hw & 0xFFu, 8u) << 1));
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
            out->base_cycles = 1u;
            return EMU_OK;
        }
        if ((hw & 0xF500u) == 0xB100u) {
            uint32_t imm = (((hw >> 9) & 1u) << 6) | (((hw >> 3) & 0x1Fu) << 1);
            out->kind = EMU_INSN_COND_BRANCH;
            out->target = pc + 4u + imm;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
            out->base_cycles = 1u;
            return EMU_OK;
        }
        if ((hw & 0xFF87u) == 0x4700u) {
            uint32_t rm = (hw >> 3) & 0xFu;
            out->kind = rm == 14u ? EMU_INSN_RETURN : EMU_INSN_INDIRECT_BRANCH;
            out->flags = EMU_INSN_FLAG_INDIRECT;
            out->base_cycles = 3u;
            return EMU_OK;
        }
        if ((hw & 0xFF87u) == 0x4780u) {
            out->kind = EMU_INSN_INDIRECT_CALL;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_INDIRECT;
            out->base_cycles = 3u;
            return EMU_OK;
        }
        if ((hw & 0xFE00u) == 0xBC00u) {
            unsigned n = popcount16(hw & 0x1FFu);
            int is_ret = (hw & 0x0100u) != 0u;
            out->kind = is_ret ? EMU_INSN_RETURN : EMU_INSN_LOAD_MULTI;
            out->flags = EMU_INSN_FLAG_MEMORY | (is_ret ? 0u : EMU_INSN_FLAG_FALLS_THROUGH);
            out->mem_ops = (uint16_t)(n ? n : 1u);
            out->base_cycles = (uint16_t)(1u + n + (is_ret ? 2u : 0u));
            return EMU_OK;
        }
        if ((hw & 0xFE00u) == 0xB400u) {
            unsigned n = popcount16(hw & 0x1FFu);
            out->kind = EMU_INSN_STORE_MULTI;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = (uint16_t)(n ? n : 1u);
            out->base_cycles = (uint16_t)(1u + n);
            return EMU_OK;
        }
        if ((hw & 0xF000u) == 0xC000u) {
            unsigned n = popcount16(hw & 0xFFu);
            if (!n) n = 1u;
            out->kind = (hw & 0x0800u) ? EMU_INSN_LOAD_MULTI : EMU_INSN_STORE_MULTI;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = (uint16_t)n;
            out->base_cycles = (uint16_t)(1u + n);
            return EMU_OK;
        }
        if ((hw & 0xFF00u) == 0xDF00u || (hw & 0xFF00u) == 0xBF00u || (hw & 0xFFE8u) == 0xB660u) {
            out->kind = EMU_INSN_SYSTEM;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | ((hw & 0xFF00u) == 0xDF00u ? EMU_INSN_FLAG_PRIVILEGED : 0u);
            out->base_cycles = 1u;
            return EMU_OK;
        }
        if ((hw & 0xFFC0u) == 0x4340u) {
            out->kind = EMU_INSN_MUL_DIV;
            out->base_cycles = 1u;
            return EMU_OK;
        }
        uint32_t top4 = hw >> 12;
        if (top4 == 5u || top4 == 6u || top4 == 7u || top4 == 8u || top4 == 9u || (hw & 0xF800u) == 0x4800u) {
            int is_load = (hw & 0xF800u) == 0x4800u || (top4 == 5u && ((hw >> 9) & 7u) >= 3u) ||
                          ((top4 >= 6u && top4 <= 9u) && ((hw >> 11) & 1u) != 0u);
            out->kind = is_load ? EMU_INSN_LOAD : EMU_INSN_STORE;
            out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
            out->mem_ops = 1u;
            out->base_cycles = 2u;
            return EMU_OK;
        }
        return EMU_OK;
    }

    uint64_t raw2 = 0;
    r = bus->access(bus->context, core, EMU_FETCH, address + 2u, 2u, &raw2);
    if (r != EMU_OK) return r;
    uint32_t hw2 = (uint32_t)raw2 & 0xFFFFu;

    if (hw == 0xF3AFu && hw2 == 0x8000u) { /* NOP.W */
        out->kind = EMU_INSN_SYSTEM;
        return EMU_OK;
    }

    if ((hw & 0xF800u) == 0xF000u && (hw2 & 0xD000u) == 0xD000u) {
        uint32_t sv = (hw >> 10) & 1u, j1 = (hw2 >> 13) & 1u, j2 = (hw2 >> 11) & 1u;
        uint32_t i1 = (~(j1 ^ sv)) & 1u, i2 = (~(j2 ^ sv)) & 1u;
        uint32_t imm = (sv << 24) | (i1 << 23) | (i2 << 22) | ((hw & 0x3FFu) << 12) | ((hw2 & 0x7FFu) << 1);
        out->kind = EMU_INSN_CALL;
        out->target = (uint32_t)((int64_t)pc + 4 + sign_extend(imm, 25u));
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET;
        out->base_cycles = 4u;
        return EMU_OK;
    }
    if ((hw & 0xF800u) == 0xF000u && (hw2 & 0xD000u) == 0x9000u) {
        uint32_t sv = (hw >> 10) & 1u, j1 = (hw2 >> 13) & 1u, j2 = (hw2 >> 11) & 1u;
        uint32_t i1 = (~(j1 ^ sv)) & 1u, i2 = (~(j2 ^ sv)) & 1u;
        uint32_t imm = (sv << 24) | (i1 << 23) | (i2 << 22) | ((hw & 0x3FFu) << 12) | ((hw2 & 0x7FFu) << 1);
        out->kind = EMU_INSN_BRANCH;
        out->target = (uint32_t)((int64_t)pc + 4 + sign_extend(imm, 25u));
        out->flags = EMU_INSN_FLAG_HAS_TARGET;
        out->base_cycles = 3u;
        return EMU_OK;
    }
    if ((hw & 0xF800u) == 0xF000u && (hw2 & 0xD000u) == 0x8000u && ((hw >> 6) & 0xFu) < 14u) {
        uint32_t sv = (hw >> 10) & 1u, j1 = (hw2 >> 13) & 1u, j2 = (hw2 >> 11) & 1u;
        uint32_t imm = (sv << 20) | (j2 << 19) | (j1 << 18) | ((hw & 0x3Fu) << 12) | ((hw2 & 0x7FFu) << 1);
        out->kind = EMU_INSN_COND_BRANCH;
        out->target = (uint32_t)((int64_t)pc + 4 + sign_extend(imm, 21u));
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
        out->base_cycles = 1u;
        return EMU_OK;
    }
    if ((hw & 0xFFD0u) == 0xE890u) {
        unsigned n = popcount16(hw2);
        if (!n) n = 1u;
        int is_ret = (hw2 & 0x8000u) != 0u;
        out->kind = is_ret ? EMU_INSN_RETURN : EMU_INSN_LOAD_MULTI;
        out->flags = EMU_INSN_FLAG_MEMORY | (is_ret ? 0u : EMU_INSN_FLAG_FALLS_THROUGH);
        out->mem_ops = (uint16_t)n;
        out->base_cycles = (uint16_t)(1u + n + (is_ret ? 2u : 0u));
        return EMU_OK;
    }
    if ((hw & 0xFFD0u) == 0xE900u || (hw & 0xFFD0u) == 0xE880u) {
        unsigned n = popcount16(hw2);
        if (!n) n = 1u;
        out->kind = EMU_INSN_STORE_MULTI;
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
        out->mem_ops = (uint16_t)n;
        out->base_cycles = (uint16_t)(1u + n);
        return EMU_OK;
    }
    if (((hw & 0xFFF0u) == 0xFB90u || (hw & 0xFFF0u) == 0xFBB0u) && (hw2 & 0xF0F0u) == 0xF0F0u) {
        out->kind = EMU_INSN_MUL_DIV;
        out->base_cycles = 12u;
        return EMU_OK;
    }
    if ((hw & 0xFF00u) == 0xFB00u) {
        out->kind = EMU_INSN_MUL_DIV;
        out->base_cycles = 2u;
        return EMU_OK;
    }
    if ((hw & 0xFF00u) == 0xEE00u) {
        out->kind = EMU_INSN_FPU;
        out->base_cycles = 2u;
        return EMU_OK;
    }
    if ((hw & 0xFE00u) == 0xF800u || (hw & 0xFE00u) == 0xE800u || (hw & 0xFF00u) == 0xED00u) {
        int is_load = ((hw & 0xFF00u) == 0xED00u) ? ((hw & 0x0010u) != 0u) : ((hw & 0x0010u) != 0u);
        out->kind = is_load ? EMU_INSN_LOAD : EMU_INSN_STORE;
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
        out->mem_ops = 1u;
        out->base_cycles = 2u;
        return EMU_OK;
    }
    if ((hw & 0xFFF0u) == 0xF3B0u || (hw & 0xFFE0u) == 0xF380u || (hw & 0xFFF0u) == 0xF3E0u) {
        out->kind = EMU_INSN_SYSTEM;
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_PRIVILEGED;
        out->base_cycles = 2u;
        return EMU_OK;
    }
    return EMU_OK;
}
static emu_result_t step(void *ptr, emu_execution_event_t *event) {
    cortex_backend_t *s = ptr;
    cortex_emu_t *e = s->emu;
    uint32_t pc = cortex_emu_get_reg(e, 15);
    uint32_t exc = e->exception_entry_count, faults = e->hard_fault_count;
    int32_t prev_active_exc = e->active_exception;
    emu_insn_meta_t meta;
    int has_meta = (decode_meta(s, s->bus, pc, &meta) == EMU_OK);
    event->address = pc;
    event->outcome = EMU_IDLE;
    for (unsigned i = 0; i < 4; ++i) {
        if (i == 0)
            e->nvic_pending |= e->machine_irq_level[i];
        else
            e->nvic_pending_ext[i - 1] |= e->machine_irq_level[i];
    }
    e->execution_event = event;
    uint32_t cycles = emu_cortex_step_local(e);
    e->execution_event = NULL;
    if (!cycles) return cortex_emu_is_halted(e) ? EMU_FAULT : EMU_BUSY;
    event->next_address = cortex_emu_get_reg(e, 15);
    event->cycles = cycles;
    if (has_meta) {
        if (!event->length && e->exception_entry_count == exc) event->length = meta.length;
        event->insn_class = meta.kind;
        event->mem_ops = meta.mem_ops;
        event->flags = (uint16_t)meta.flags;
    }
    event->exception = e->active_exception > 0 ? (uint32_t)e->active_exception : 0u;
    if (prev_active_exc > 0 && e->active_exception != prev_active_exc && e->exception_entry_count == exc) {
        event->insn_class = EMU_INSN_EXCEPTION_RETURN;
    }
    if (e->hard_fault_count != faults || cortex_emu_is_halted(e) || e->lockup) {
        event->outcome = EMU_TRAP;
        event->fault = cortex_emu_get_fault_code(e);
    } else if (e->exception_entry_count != exc) {
        event->outcome = event->length ? EMU_EXCEPTION : EMU_INTERRUPT;
    }
    return EMU_OK;
}
static emu_state_t state(const void *ptr) {
    const cortex_backend_t *s = ptr;
    if (s->emu->lockup) return EMU_FAULTED;
    if (cortex_emu_is_halted(s->emu)) return EMU_HALTED;
    return s->emu->sleeping ? EMU_SLEEPING : EMU_RUNNING;
}
static uint64_t pc(const void *ptr) { return cortex_emu_get_reg(((const cortex_backend_t *)ptr)->emu, 15); }
static emu_result_t interrupt(void *ptr, uint32_t source, int asserted) {
    cortex_emu_t *e = ((cortex_backend_t *)ptr)->emu;
    if (source >= (uint32_t)emu_irq_count(e)) return EMU_INVALID;
    uint64_t mask = UINT64_C(1) << (source & 63);
    unsigned bank = source >> 6;
    if (asserted) {
        e->machine_irq_level[bank] |= mask;
        emu_set_pending_exception(e, (int32_t)source + 16);
    } else {
        /* Deasserting a line does not clear an already latched NVIC pending bit. */
        e->machine_irq_level[bank] &= ~mask;
    }
    return EMU_OK;
}
static uint32_t count(const void *ptr) {
    (void)ptr;
    return 21;
}
static emu_result_t info(const void *ptr, uint32_t index, emu_register_info_t *out) {
    static const char *names[] = {"r0",  "r1",  "r2", "r3", "r4", "r5",   "r6",      "r7",      "r8",  "r9", "r10",
                                  "r11", "r12", "sp", "lr", "pc", "xpsr", "primask", "control", "msp", "psp"};
    (void)ptr;
    if (!out || index >= 21) return EMU_INVALID;
    out->name = names[index];
    out->bits = 32;
    return EMU_OK;
}
static emu_result_t read_reg(const void *ptr, uint32_t index, uint64_t *out) {
    if (!out || index >= 21) return EMU_INVALID;
    *out = cortex_emu_get_reg(((const cortex_backend_t *)ptr)->emu, index);
    return EMU_OK;
}
static emu_result_t write_reg(void *ptr, uint32_t index, uint64_t value) {
    if (index >= 21 || value > UINT32_MAX) return EMU_INVALID;
    cortex_emu_set_reg(((cortex_backend_t *)ptr)->emu, index, (uint32_t)value);
    return EMU_OK;
}
/* Portable CPU-local snapshot. Machine memory and device state are saved separately. */
static void snapshot_word(uint8_t *bytes, size_t *offset, uint32_t *value, int reading) {
    size_t i = *offset;
    if (bytes) {
        if (reading)
            *value = (uint32_t)bytes[i] | (uint32_t)bytes[i + 1] << 8 | (uint32_t)bytes[i + 2] << 16 | (uint32_t)bytes[i + 3] << 24;
        else
            for (unsigned j = 0; j < 4; ++j) bytes[i + j] = (uint8_t)(*value >> (8 * j));
    }
    *offset += 4;
}
static size_t snapshot(cortex_emu_t *e, uint8_t *bytes, int reading) {
    size_t offset = 0;
    uint32_t magic = 0x4d435031u, version = e->device_type == CORTEX_EMU_DEVICE_STM32F103 ? 3u : 1u;
    if (e->device_type == CORTEX_EMU_DEVICE_STM32F401) version = 4u;
    uint32_t model = e->core_type, features = e->cpu_features;
    snapshot_word(bytes, &offset, &magic, reading);
    snapshot_word(bytes, &offset, &version, reading);
    snapshot_word(bytes, &offset, &model, reading);
    snapshot_word(bytes, &offset, &features, reading);
    if (reading && (magic != 0x4d435031u || model != e->core_type || features != e->cpu_features)) return 0;
#define WORD(field)                                                                                                                        \
    do {                                                                                                                                   \
        uint32_t v = (uint32_t)e->field;                                                                                                   \
        snapshot_word(bytes, &offset, &v, reading);                                                                                        \
        if (reading) e->field = v;                                                                                                         \
    } while (0)
#define ARRAY(field)                                                                                                                       \
    do {                                                                                                                                   \
        for (unsigned j = 0; j < sizeof(e->field) / sizeof(e->field[0]); ++j) WORD(field[j]);                                              \
    } while (0)
    ARRAY(regs);
    WORD(xpsr);
    WORD(primask);
    WORD(control);
    WORD(basepri);
    WORD(faultmask);
    WORD(msp);
    WORD(psp);
    WORD(msplim);
    WORD(psplim);
    WORD(it_state);
    WORD(halted);
    WORD(sleeping);
    WORD(lockup);
    WORD(active_exception);
    WORD(pending_bus_fault);
    WORD(pending_bus_fault_addr);
    WORD(pending_mem_fault);
    WORD(pending_mem_fault_addr);
    WORD(scb_shpr1);
    WORD(scb_shpr2);
    WORD(scb_shpr3);
    WORD(scb_vtor);
    WORD(scb_shcsr);
    WORD(scb_cfsr);
    WORD(scb_hfsr);
    WORD(scb_mmfar);
    WORD(scb_bfar);
    WORD(scb_ccr);
    WORD(mpu_ctrl);
    WORD(mpu_rnr);
    ARRAY(mpu_rbar);
    ARRAY(mpu_rasr);
    WORD(fpu_cpacr);
    WORD(fpu_fpccr);
    WORD(fpu_fpscr);
    ARRAY(fpu_registers);
    WORD(nvic_iabr);
    ARRAY(nvic_ipr);
    WORD(external_irq_count);
    WORD(pendsv_pending);
    WORD(systick_pending);
    uint64_t *wide[] = {&e->nvic_enabled,        &e->nvic_enabled_ext[0], &e->nvic_enabled_ext[1],
                        &e->nvic_enabled_ext[2], &e->nvic_pending,        &e->nvic_pending_ext[0],
                        &e->nvic_pending_ext[1], &e->nvic_pending_ext[2], &e->total_cycles};
    for (unsigned i = 0; i < sizeof(wide) / sizeof(wide[0]); ++i) {
        uint32_t lo = (uint32_t)*wide[i], hi = (uint32_t)(*wide[i] >> 32);
        snapshot_word(bytes, &offset, &lo, reading);
        snapshot_word(bytes, &offset, &hi, reading);
        if (reading) *wide[i] = (uint64_t)hi << 32 | lo;
    }
    for (unsigned i = 0; i < 4; ++i) {
        uint32_t lo = (uint32_t)e->machine_irq_level[i], hi = (uint32_t)(e->machine_irq_level[i] >> 32);
        snapshot_word(bytes, &offset, &lo, reading);
        snapshot_word(bytes, &offset, &hi, reading);
        if (reading) e->machine_irq_level[i] = (uint64_t)hi << 32 | lo;
    }
    WORD(exception_return_penalty);
    WORD(flash_fetch_last_pc);
    if (version == 2u || version == 3u) {
        WORD(flash_fetch_last_word);
        uint32_t lo = (uint32_t)e->f103_flash_next_line_ready, hi = (uint32_t)(e->f103_flash_next_line_ready >> 32);
        snapshot_word(bytes, &offset, &lo, reading);
        snapshot_word(bytes, &offset, &hi, reading);
        if (reading) e->f103_flash_next_line_ready = (uint64_t)hi << 32 | lo;
    } else if (reading && e->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        e->flash_fetch_last_word = UINT32_MAX;
        e->f103_flash_next_line_ready = 0;
    }
    if (version == 4u) {
        WORD(f401_next_pc);
        WORD(f401_load_phase);
        WORD(f401_deferred_irq);
        WORD(f401_release_cycles);
        WORD(dma_stream_phase);
        WORD(dma_stream_control);
        WORD(dma_stream_initial_count);
        WORD(dma_stream_count);
        WORD(dma_stream_source);
        WORD(dma_stream_destination);
        WORD(dma_stream_fifo);
        WORD(dma_stream_status);
        WORD(rcc_ahb1enr);
        WORD(rcc_cfgr);
    } else if (reading && e->device_type == CORTEX_EMU_DEVICE_STM32F401) {
        e->dma_stream_phase = 0;
        e->f401_next_pc = e->f401_load_phase = e->f401_deferred_irq = e->f401_release_cycles = 0;
    }
    if (version == 3u) {
        WORD(f103_flash_busy_lines);
        WORD(f103_sram_next_pc);
        WORD(f103_sram_pipeline);
    } else if (reading && e->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        e->f103_flash_busy_lines = 0;
        e->f103_sram_next_pc = 0;
        e->f103_sram_pipeline = 0;
    }
#undef ARRAY
#undef WORD
    return offset;
}
static emu_result_t save(const void *ptr, void *buf, size_t *size) {
    const cortex_backend_t *s = ptr;
    if (!size) return EMU_INVALID;
    size_t needed = snapshot(s->emu, NULL, 0);
    if (!buf) {
        *size = needed;
        return EMU_OK;
    }
    if (*size < needed) return EMU_INVALID;
    snapshot(s->emu, buf, 0);
    *size = needed;
    return EMU_OK;
}
static emu_result_t restore(void *ptr, const void *buf, size_t size) {
    cortex_backend_t *s = ptr;
    if (!buf || size < 8u) return EMU_INVALID;
    size_t offset = 4;
    uint32_t version;
    snapshot_word((uint8_t *)(uintptr_t)buf, &offset, &version, 1);
    size_t expected = snapshot(s->emu, NULL, 0);
    int f103 = s->emu->device_type == CORTEX_EMU_DEVICE_STM32F103;
    int f401 = s->emu->device_type == CORTEX_EMU_DEVICE_STM32F401;
    if (version == 1u && f401) expected -= 56u;
    if (version == 1u && f103) expected -= 24u;
    if (version == 2u && f103) expected -= 12u;
    if ((version != 1u && !(version == 4u && f401) && !((version == 2u || version == 3u) && f103)) || size != expected) return EMU_INVALID;
    /* snapshot validates the header before modifying any state. */
    return snapshot(s->emu, (uint8_t *)(uintptr_t)buf, 1) ? EMU_OK : EMU_INVALID;
}
static void watch_enable(void *ptr, int enabled) { ((cortex_backend_t *)ptr)->emu->machine_watch = enabled; }
const emu_cpu_backend_t *emu_cortex_m_backend(void) {
    static const emu_cpu_backend_t backend = {EMU_BACKEND_ABI,
                                              EMU_ARCH_CORTEX_M,
                                              EMU_CAP_REGISTERS | EMU_CAP_INTERRUPT | EMU_CAP_TRACE | EMU_CAP_SNAPSHOT | EMU_CAP_BUS_WATCH |
                                                  EMU_CAP_INSN_META,
                                              create,
                                              destroy,
                                              reset,
                                              step,
                                              state,
                                              pc,
                                              interrupt,
                                              count,
                                              info,
                                              read_reg,
                                              write_reg,
                                              save,
                                              restore,
                                              watch_enable,
                                              NULL,
                                              decode_meta};
    return &backend;
}
