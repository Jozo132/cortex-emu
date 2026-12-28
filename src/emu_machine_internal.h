/* SPDX-License-Identifier: MIT */
#ifndef EMU_MACHINE_INTERNAL_H
#define EMU_MACHINE_INTERNAL_H
#include "emu_machine.h"
#include "emu_schedule.h"
#include <stdbool.h>
typedef struct {
    uint32_t flash_loads, last_load_pc, last_load_address, last_load_cycles;
} emu_armv5_read_state;
typedef uint32_t (*emu_armv5_read_cost)(emu_armv5_read_state *, unsigned, uint32_t, uint32_t, bool);
void emu_armv5_set_read_cost(void *state, emu_armv5_read_cost cost, unsigned scenario);
/* N76E003 timer flag eligible to win arbitration but too early to start dispatch. */
#define MCS51_IRQ_CONTENDER 0x80000000u
/* Borrow a compatibility CPU. Its owner retains lifetime and reset control. */
emu_result_t emu_machine_bind_cpu(emu_machine_t *, const emu_cpu_backend_t *, void *, uint64_t deadline, uint32_t *);
emu_result_t emu_machine_sync_cpu(emu_machine_t *, uint32_t, uint64_t deadline, int enabled);
uint32_t emu_machine_run_borrowed(emu_machine_t *, uint32_t, uint32_t (*)(void *, uint32_t));

typedef struct {
    uint64_t base;
    size_t size;
    uint8_t *ram;
    int writable, owned;
    emu_mmio_fn mmio;
    void *context;
    const emu_device_ops_t *device;
    unsigned ignored_cpu_store_widths;
} region_t;
typedef struct {
    emu_schedule_slot_t schedule;
    const emu_cpu_backend_t *backend;
    void *state;
    uint64_t breakpoint, watch_base;
    size_t watch_size;
    int break_enabled, watch_enabled;
    uint64_t cycles, entry;
    uint32_t scale;
} cpu_t;
struct emu_machine {
    uint32_t hz, count, regions;
    uint64_t time, device_time, topology;
    region_t *region;
    cpu_t *cpu;
    emu_bus_t bus;
    emu_trace_fn trace;
    void *trace_context;
    int debug_stopped, skip_break, has_timed_device, in_trace, defer_devices, has_prepare;
    const emu_device_ops_t *timed_ops;
    void *timed_context;
    int multiple_timed;
    emu_bus_timing_t bus_timing;
    void *owned_device;
    void (*owned_device_free)(void *);
};
static inline void emu_machine_flush_devices(emu_machine_t *m) {
    if (m->time <= m->device_time) return;
    uint64_t elapsed = m->time - m->device_time;
    m->device_time = m->time;
    if (!m->has_timed_device) return;
    if (!m->multiple_timed) {
        if (m->timed_ops->advance_bus)
            m->timed_ops->advance_bus(m->timed_context, &m->bus, elapsed);
        else
            m->timed_ops->advance(m->timed_context, elapsed);
        return;
    }
    for (uint32_t i = 0; i < m->regions; ++i) {
        region_t *r = &m->region[i];
        if (!r->device || (!r->device->advance && !r->device->advance_bus)) continue;
        uint32_t j = 0;
        for (; j < i; ++j)
            if (m->region[j].device == r->device && m->region[j].context == r->context) break;
        if (j != i) continue;
        if (r->device->advance_bus)
            r->device->advance_bus(r->context, &m->bus, elapsed);
        else
            r->device->advance(r->context, elapsed);
    }
}

/* The shared scheduler's private, observer-free compatibility specialization.
   The caller receives the new machine time in the same operation. */
static inline uint32_t emu_machine_step_borrowed(emu_machine_t *m, uint32_t (*step)(void *)) {
    if (!m || !m->count || m->trace || m->debug_stopped) return 0;
    uint32_t id = emu_schedule_next(m->cpu, sizeof(*m->cpu), m->count);
    if (id == UINT32_MAX) return 0;
    cpu_t *c = &m->cpu[id];
    if (c->scale != 1 || c->break_enabled || c->watch_enabled) return 0;
    uint32_t cycles = step(c->state);
    c->cycles += cycles;
    c->schedule.deadline += cycles;
    if (m->count == 2) {
        const emu_schedule_slot_t *other = &m->cpu[id ^ 1u].schedule;
        m->time = other->enabled && other->deadline < c->schedule.deadline ? other->deadline : c->schedule.deadline;
    } else {
        m->time = emu_schedule_time(m->cpu, sizeof(*m->cpu), m->count, m->time);
    }
    return cycles;
}
#endif
