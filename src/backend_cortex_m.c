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
static emu_result_t step(void *ptr, emu_execution_event_t *event) {
    cortex_backend_t *s = ptr;
    cortex_emu_t *e = s->emu;
    uint32_t pc = cortex_emu_get_reg(e, 15);
    uint32_t exc = e->exception_entry_count, faults = e->hard_fault_count;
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
    uint32_t magic = 0x4d435031u, version = 1, model = e->core_type, features = e->cpu_features;
    snapshot_word(bytes, &offset, &magic, reading);
    snapshot_word(bytes, &offset, &version, reading);
    snapshot_word(bytes, &offset, &model, reading);
    snapshot_word(bytes, &offset, &features, reading);
    if (reading && (magic != 0x4d435031u || version != 1 || model != e->core_type || features != e->cpu_features)) return 0;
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
    if (!buf || size != snapshot(s->emu, NULL, 0)) return EMU_INVALID;
    /* snapshot validates the header before modifying any state. */
    return snapshot(s->emu, (uint8_t *)(uintptr_t)buf, 1) ? EMU_OK : EMU_INVALID;
}
static void watch_enable(void *ptr, int enabled) { ((cortex_backend_t *)ptr)->emu->machine_watch = enabled; }
const emu_cpu_backend_t *emu_cortex_m_backend(void) {
    static const emu_cpu_backend_t backend = {EMU_BACKEND_ABI,
                                              EMU_ARCH_CORTEX_M,
                                              EMU_CAP_REGISTERS | EMU_CAP_INTERRUPT | EMU_CAP_TRACE | EMU_CAP_SNAPSHOT | EMU_CAP_BUS_WATCH,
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
                                              watch_enable};
    return &backend;
}
