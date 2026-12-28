/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include "emu_schedule.h"
#include <stdlib.h>
#include <string.h>
#include <limits.h>
static emu_result_t bus_access(void *, uint32_t, emu_access_t, uint64_t, unsigned, uint64_t *);
static uint8_t *bus_direct(void *, uint64_t, size_t, int);
static emu_result_t bus_interrupt(void *context, uint32_t core, uint32_t source, int asserted) {
    return emu_machine_interrupt(context, core, source, asserted);
}

static emu_result_t bus_core_power(void *context, uint32_t core, int enabled) {
    emu_machine_t *m = context;
    if (core >= m->count) return EMU_INVALID;
    if (enabled && !m->cpu[core].schedule.enabled) {
        emu_result_t result = emu_machine_reset_cpu(m, core, m->cpu[core].entry);
        if (result != EMU_OK) return result;
    }
    return emu_machine_core_enable(m, core, enabled);
}

emu_machine_t *emu_machine_create(uint32_t hz) {
    if (!hz) return NULL;
    emu_machine_t *m = calloc(1, sizeof(*m));
    if (m) {
        m->hz = hz;
        m->bus.context = m;
        m->bus.access = bus_access;
        m->bus.direct = bus_direct;
        m->bus.interrupt = bus_interrupt;
        m->bus.core_power = bus_core_power;
    }
    return m;
}
void emu_machine_destroy(emu_machine_t *m) {
    if (!m) return;
    for (uint32_t i = 0; i < m->count; ++i) m->cpu[i].backend->destroy(m->cpu[i].state);
    for (uint32_t i = 0; i < m->regions; ++i)
        if (m->region[i].owned) free(m->region[i].ram);
    if (m->owned_device && m->owned_device_free) m->owned_device_free(m->owned_device);
    free(m->region);
    free(m->cpu);
    free(m);
}
static emu_result_t map(emu_machine_t *m, uint64_t base, size_t size, int writable, emu_mmio_fn fn, void *ctx, uint8_t *storage) {
    if (!m || !size || size > UINT64_MAX - base) return EMU_INVALID;
    for (uint32_t i = 0; i < m->regions; ++i) {
        region_t *r = &m->region[i];
        if (base < r->base + r->size && r->base < base + size) return EMU_INVALID;
    }
    uint8_t *ram = fn ? NULL : storage ? storage : calloc(size, 1);
    if (!fn && !ram) return EMU_NOMEM;
    region_t *regions = calloc((size_t)m->regions + 1, sizeof(*regions));
    if (!regions) {
        if (!storage) free(ram);
        return EMU_NOMEM;
    }
    if (m->regions) memcpy(regions, m->region, m->regions * sizeof(*regions));
    free(m->region);
    m->region = regions;
    m->region[m->regions++] = (region_t){base, size, ram, !!writable, !!(ram && !storage), fn, ctx, NULL, 0};
    ++m->topology;
    return EMU_OK;
}
emu_result_t emu_machine_map_ram(emu_machine_t *m, uint64_t base, size_t size, int writable) {
    return map(m, base, size, writable, NULL, NULL, NULL);
}
emu_result_t emu_machine_map_memory(emu_machine_t *m, uint64_t base, void *storage, size_t size, int writable) {
    return storage ? map(m, base, size, writable, NULL, NULL, storage) : EMU_INVALID;
}
emu_result_t emu_machine_map_mmio(emu_machine_t *m, uint64_t base, size_t size, emu_mmio_fn fn, void *ctx) {
    return fn ? map(m, base, size, 1, fn, ctx, NULL) : EMU_INVALID;
}
emu_result_t emu_machine_map_device(emu_machine_t *m, uint64_t base, size_t size, const emu_device_ops_t *ops, void *ctx) {
    if (!ops || !ops->access) return EMU_INVALID;
    emu_result_t r = map(m, base, size, 1, ops->access, ctx, NULL);
    if (r == EMU_OK) m->region[m->regions - 1].device = ops;
    if (r == EMU_OK && (ops->advance || ops->advance_bus)) {
        if (!m->has_timed_device) {
            m->device_time = m->time;
            m->timed_ops = ops;
            m->timed_context = ctx;
        } else if (m->timed_ops != ops || m->timed_context != ctx)
            m->multiple_timed = 1;
        m->has_timed_device = 1;
    }
    if (r == EMU_OK && ops->prepare_core) m->has_prepare = 1;
    return r;
}
emu_result_t emu_machine_access(emu_machine_t *m, uint32_t core, emu_access_t op, uint64_t addr, unsigned width, uint64_t *value) {
    if (!m || !value || op > EMU_WRITE || (width != 1 && width != 2 && width != 4 && width != 8)) return EMU_INVALID;
    for (uint32_t i = 0; i < m->regions; ++i) {
        region_t *r = &m->region[i];
        uint64_t off = addr - r->base;
        if (addr < r->base || off >= r->size || width > r->size - off) continue;
        if (r->mmio) return r->mmio(r->context, core, op, addr, width, value);
        if (op == EMU_WRITE) {
            if (!r->writable) return EMU_FAULT;
            for (unsigned j = 0; j < width; ++j) r->ram[off + j] = (uint8_t)(*value >> (8 * j));
        } else {
            *value = 0;
            for (unsigned j = 0; j < width; ++j) *value |= (uint64_t)r->ram[off + j] << (8 * j);
        }
        return EMU_OK;
    }
    return EMU_FAULT;
}
static uint8_t *bus_direct(void *ctx, uint64_t addr, size_t size, int writable) {
    emu_machine_t *m = ctx;
    for (uint32_t i = 0; i < m->regions; ++i) {
        region_t *r = &m->region[i];
        if (r->ram && (!writable || r->writable) && addr >= r->base && addr - r->base < r->size && size <= r->size - (addr - r->base))
            return r->ram + (size_t)(addr - r->base);
    }
    return NULL;
}
emu_result_t emu_machine_memory_access(emu_machine_t *m, uint32_t core, emu_access_t op, uint64_t addr, unsigned width, uint64_t *value) {
    if (!m || !bus_direct(m, addr, width, op == EMU_WRITE)) return EMU_FAULT;
    return emu_machine_access(m, core, op, addr, width, value);
}
static emu_result_t bus_access(void *ctx, uint32_t core, emu_access_t op, uint64_t addr, unsigned width, uint64_t *v) {
    emu_machine_t *m = ctx;
    if (op != EMU_FETCH && core < m->count) {
        cpu_t *c = &m->cpu[core];
        if (c->watch_enabled && addr < c->watch_base + c->watch_size && addr <= UINT64_MAX - width && c->watch_base < addr + width)
            m->debug_stopped = 1;
    }
    emu_result_t result = emu_machine_access(ctx, core, op, addr, width, v);
    if (result == EMU_FAULT && op == EMU_WRITE && (width == 1 || width == 2 || width == 4)) {
        // Some read-only buses acknowledge CPU stores without changing backing storage.
        for (unsigned i = 0; i < m->regions; ++i) {
            const region_t *r = &m->region[i];
            if ((r->ignored_cpu_store_widths & width) && width <= r->size && addr >= r->base &&
                addr - r->base <= r->size - width) return EMU_OK;
        }
    }
    if (result == EMU_OK && op == EMU_WRITE) {
        for (uint32_t i = 0; i < m->count; ++i) {
            cpu_t *c = &m->cpu[i];
            if (i != core && c->backend->memory_written) c->backend->memory_written(c->state, addr, width);
        }
    }
    return result;
}
emu_result_t emu_machine_add_cpu(emu_machine_t *m, const emu_cpu_backend_t *b, const emu_cpu_config_t *c, uint64_t entry, uint32_t *id) {
    if (!m || !b || !c || !id || b->abi != EMU_BACKEND_ABI || !b->create || !b->destroy || !b->reset || !b->step || !b->state || !b->pc ||
        b->architecture != c->architecture || !c->clock_hz || m->hz % c->clock_hz)
        return EMU_INVALID;
    m->bus.access = bus_access;
    m->bus.direct = bus_direct;
    void *state = NULL;
    emu_result_t result = b->create(c, &m->bus, m->count, &state);
    if (result != EMU_OK) return result;
    result = state ? b->reset(state, entry) : EMU_INVALID;
    if (result != EMU_OK) {
        if (state) b->destroy(state);
        return result;
    }
    cpu_t *cpus = calloc((size_t)m->count + 1, sizeof(*cpus));
    if (!cpus) {
        b->destroy(state);
        return EMU_NOMEM;
    }
    if (m->count) memcpy(cpus, m->cpu, m->count * sizeof(*cpus));
    free(m->cpu);
    m->cpu = cpus;
    *id = m->count;
    ++m->topology;
    m->cpu[m->count++] = (cpu_t){.backend = b, .state = state, .schedule = {m->time, 1}, .entry = entry, .scale = m->hz / c->clock_hz};
    return EMU_OK;
}
emu_result_t emu_machine_reset_cpu(emu_machine_t *m, uint32_t core, uint64_t entry) {
    if (!m || core >= m->count) return EMU_INVALID;
    emu_result_t r = m->cpu[core].backend->reset(m->cpu[core].state, entry);
    if (r == EMU_OK) m->cpu[core].entry = entry;
    return r;
}
emu_result_t emu_machine_interrupt(emu_machine_t *m, uint32_t core, uint32_t source, int asserted) {
    if (!m || core >= m->count) return EMU_INVALID;
    cpu_t *c = &m->cpu[core];
    return c->backend->interrupt ? c->backend->interrupt(c->state, source, asserted) : EMU_UNSUPPORTED;
}
/* A device can be mapped at several aliases. Its context and operations
   identify one physical instance for lifecycle and snapshot purposes. */
static int first_device(const emu_machine_t *m, uint32_t index) {
    const region_t *r = &m->region[index];
    if (!r->device) return 0;
    for (uint32_t i = 0; i < index; ++i)
        if (m->region[i].device == r->device && m->region[i].context == r->context) return 0;
    return 1;
}
emu_result_t emu_machine_step(emu_machine_t *m, emu_execution_event_t *event) {
    if (!m || !event || !m->count) return EMU_INVALID;
    if (m->debug_stopped) return EMU_BUSY;
    uint32_t id = emu_schedule_next(m->cpu, sizeof(*m->cpu), m->count);
    if (id == UINT32_MAX) return EMU_BUSY;
    cpu_t *c = &m->cpu[id];
    if (c->break_enabled && c->backend->pc(c->state) == c->breakpoint && !m->skip_break) {
        m->debug_stopped = 1;
        return EMU_BUSY;
    }
    m->skip_break = 0;
    if (m->has_prepare && !m->defer_devices) {
        for (uint32_t i = 0; i < m->regions; ++i) {
            region_t *r = &m->region[i];
            if (first_device(m, i) && r->device->prepare_core) r->device->prepare_core(r->context, &m->bus, id);
        }
    }
    emu_state_t state = c->backend->state(c->state);
    if (state == EMU_HALTED || state == EMU_FAULTED) return EMU_BUSY;
    memset(event, 0, sizeof(*event));
    emu_result_t r = c->backend->step(c->state, event);
    if (r != EMU_OK) return r;
    if (event->mem_ops) {
        uint64_t extra = (uint64_t)event->mem_ops * m->bus_timing.dma_contention_cycles;
        if (m->count > 1 && m->bus_timing.multicore_contention_cycles) {
            uint32_t active_cores = 0;
            for (uint32_t i = 0; i < m->count; ++i)
                if (m->cpu[i].schedule.enabled) ++active_cores;
            if (active_cores > 1) extra += (uint64_t)event->mem_ops * m->bus_timing.multicore_contention_cycles;
        }
        uint32_t waits = event->flags & EMU_INSN_FLAG_MMIO ? m->bus_timing.mmio_wait_states : m->bus_timing.sram_wait_states;
        extra += (uint64_t)event->mem_ops * waits;
        if (extra > UINT64_MAX - event->cycles) return EMU_FAULT;
        event->cycles += extra;
    }
    if (m->bus_timing.flash_wait_states && event->length) {
        uint64_t fetch_extra = m->bus_timing.flash_wait_states;
        if (fetch_extra > UINT64_MAX - event->cycles) return EMU_FAULT;
        event->cycles += fetch_extra;
    }
    if (!event->cycles || event->cycles > (UINT64_MAX - c->schedule.deadline) / c->scale || event->cycles > UINT64_MAX - c->cycles)
        return EMU_FAULT;
    event->core = id;
    c->cycles += event->cycles;
    c->schedule.deadline += event->cycles * c->scale;
    m->time = emu_schedule_time(m->cpu, sizeof(*m->cpu), m->count, m->time);
    if (!m->defer_devices) emu_machine_flush_devices(m);
    if (m->trace) {
        m->in_trace = 1;
        m->trace(m->trace_context, event);
        m->in_trace = 0;
    }
    return EMU_OK;
}
emu_result_t emu_machine_run(emu_machine_t *m, uint64_t until) {
    if (!m) return EMU_INVALID;
    while (m->time < until) {
        emu_execution_event_t event;
        emu_result_t r = emu_machine_step(m, &event);
        if (r != EMU_OK) return r;
    }
    return EMU_OK;
}
/* The compatibility owner can execute a single CPU in a batch when no
   machine-level observers or devices need instruction boundaries. */
uint32_t emu_machine_run_borrowed(emu_machine_t *m, uint32_t limit, uint32_t (*run)(void *, uint32_t)) {
    if (!m || m->count != 1 || m->has_timed_device || m->trace || m->debug_stopped || !run) return 0;
    cpu_t *c = &m->cpu[0];
    if (!c->schedule.enabled || c->scale != 1 || c->break_enabled || c->watch_enabled) return 0;
    uint32_t cycles = run(c->state, limit);
    c->cycles += cycles;
    c->schedule.deadline += cycles;
    m->time = c->schedule.deadline;
    return cycles;
}
uint64_t emu_machine_time(const emu_machine_t *m) { return m ? m->time : 0; }
uint64_t emu_machine_core_cycles(const emu_machine_t *m, uint32_t i) { return m && i < m->count ? m->cpu[i].cycles : 0; }
uint32_t emu_machine_cpu_count(const emu_machine_t *m) { return m ? m->count : 0; }
const emu_cpu_backend_t *emu_machine_backend(const emu_machine_t *m, uint32_t i) { return m && i < m->count ? m->cpu[i].backend : NULL; }
void *emu_machine_cpu_state(emu_machine_t *m, uint32_t i) { return m && i < m->count ? m->cpu[i].state : NULL; }
void emu_machine_set_trace(emu_machine_t *m, emu_trace_fn fn, void *ctx) {
    if (m) {
        m->trace = fn;
        m->trace_context = ctx;
    }
}
emu_result_t emu_machine_decode_meta(const emu_machine_t *m, uint32_t core, uint64_t address, emu_insn_meta_t *out) {
    if (!m || !out || core >= m->count) return EMU_INVALID;
    const cpu_t *c = &m->cpu[core];
    if (!c->backend->decode_meta) return EMU_UNSUPPORTED;
    memset(out, 0, sizeof(*out));
    return c->backend->decode_meta(c->state, &m->bus, address, out);
}
emu_result_t emu_machine_set_bus_timing(emu_machine_t *m, const emu_bus_timing_t *timing) {
    if (!m || !timing) return EMU_INVALID;
    m->bus_timing = *timing;
    return EMU_OK;
}

emu_result_t emu_machine_breakpoint(emu_machine_t *m, uint32_t core, uint64_t address, int enabled) {
    if (!m || core >= m->count) return EMU_INVALID;
    m->cpu[core].breakpoint = address;
    m->cpu[core].break_enabled = !!enabled;
    return EMU_OK;
}
emu_result_t emu_machine_watchpoint(emu_machine_t *m, uint32_t core, uint64_t address, size_t size, int enabled) {
    if (!m || core >= m->count || (enabled && (!size || size > UINT64_MAX - address))) return EMU_INVALID;
    if (enabled && !(m->cpu[core].backend->capabilities & EMU_CAP_BUS_WATCH)) return EMU_UNSUPPORTED;
    m->cpu[core].watch_base = address;
    m->cpu[core].watch_size = size;
    m->cpu[core].watch_enabled = !!enabled;
    if (m->cpu[core].backend->watch_enable) m->cpu[core].backend->watch_enable(m->cpu[core].state, !!enabled);
    return EMU_OK;
}
int emu_machine_debug_stopped(const emu_machine_t *m) { return m && m->debug_stopped; }
void emu_machine_debug_resume(emu_machine_t *m) {
    if (m) {
        m->skip_break = m->debug_stopped;
        m->debug_stopped = 0;
    }
}

static uint64_t image_uint(const uint8_t *p, unsigned n, int big) {
    uint64_t value = 0;
    for (unsigned i = 0; i < n; ++i) value |= (uint64_t)p[big ? n - 1 - i : i] << (8 * i);
    return value;
}
emu_result_t emu_image_inspect_elf(const void *image, size_t size, emu_image_info_t *out) {
    const uint8_t *p = image;
    if (!p || !out || size < 52 || memcmp(p, "\177ELF", 4) || (p[4] != 1 && p[4] != 2) || (p[5] != 1 && p[5] != 2) || p[6] != 1 ||
        (p[4] == 2 && size < 64))
        return EMU_INVALID;
    int big = p[5] == 2;
    if (image_uint(p + 16, 2, big) != 2 || image_uint(p + 20, 4, big) != 1) return EMU_INVALID;
    uint64_t machine = image_uint(p + 18, 2, big);
    uint32_t arch = machine == 40 ? EMU_ARCH_CORTEX_M : machine == 243 ? EMU_ARCH_RISCV : machine == 94 ? EMU_ARCH_XTENSA : 0;
    if (!arch) return EMU_UNSUPPORTED;
    *out = (emu_image_info_t){arch, p[4] == 1 ? 32u : 64u, (uint32_t)big, image_uint(p + 24, p[4] == 1 ? 4 : 8, big)};
    return EMU_OK;
}
static uint8_t *image_ram(emu_machine_t *m, uint64_t address, uint64_t length) {
    for (uint32_t i = 0; i < m->regions; ++i) {
        region_t *r = &m->region[i];
        if (r->ram && address >= r->base && address - r->base <= r->size && length <= r->size - (address - r->base))
            return r->ram + (size_t)(address - r->base);
    }
    return NULL;
}
emu_result_t emu_machine_load_elf(emu_machine_t *m, const void *image, size_t size, uint32_t arch, emu_image_info_t *out) {
    if (!m || !out) return EMU_INVALID;
    emu_image_info_t info;
    emu_result_t result = emu_image_inspect_elf(image, size, &info);
    if (result != EMU_OK) return result;
    if (info.architecture != arch) return EMU_UNSUPPORTED;
    const uint8_t *p = image;
    int wide = info.bits == 64, big = info.big_endian;
    unsigned width = wide ? 8 : 4;
    uint64_t table = image_uint(p + (wide ? 32 : 28), width, big);
    uint64_t stride = image_uint(p + (wide ? 54 : 42), 2, big);
    uint64_t count = image_uint(p + (wide ? 56 : 44), 2, big);
    if (stride != (wide ? 56u : 32u) || table > size || count > (size - table) / stride) return EMU_INVALID;
    int loaded = 0;
    /* Validate every segment before changing memory. */
    for (int pass = 0; pass < 2; ++pass)
        for (uint64_t i = 0; i < count; ++i) {
            const uint8_t *h = p + (size_t)(table + i * stride);
            if (image_uint(h, 4, big) != 1) continue;
            uint64_t offset = image_uint(h + (wide ? 8 : 4), width, big);
            uint64_t address = image_uint(h + (wide ? 24 : 12), width, big);
            uint64_t filesz = image_uint(h + (wide ? 32 : 16), width, big);
            uint64_t memsz = image_uint(h + (wide ? 40 : 20), width, big);
            if (!memsz) continue;
            if (filesz > memsz || offset > size || filesz > size - offset || memsz > SIZE_MAX) return EMU_INVALID;
            uint8_t *dest = image_ram(m, address, memsz);
            if (!dest) return EMU_INVALID;
            loaded = 1;
            if (pass) {
                memcpy(dest, p + (size_t)offset, (size_t)filesz);
                memset(dest + filesz, 0, (size_t)(memsz - filesz));
            }
        }
    if (!loaded) return EMU_INVALID;
    *out = info;
    return EMU_OK;
}

emu_result_t emu_machine_load_uf2(emu_machine_t *m, const void *image, size_t size, uint32_t family_id, emu_image_info_t *out) {
    if (!m || !image || !size || (size % 512u) != 0u) return EMU_INVALID;
    const uint8_t *p = image;
    size_t blocks = size / 512u;
    uint64_t lowest = UINT64_MAX;
    uint32_t detected_family = 0u;
    int loaded = 0;
    for (int pass = 0; pass < 2; ++pass) {
        for (size_t i = 0; i < blocks; ++i) {
            const uint8_t *b = p + i * 512u;
            if (image_uint(b, 4, 0) != 0x0A324655u || image_uint(b + 4, 4, 0) != 0x9E5D5157u || image_uint(b + 508, 4, 0) != 0x0AB16F30u)
                return EMU_INVALID;
            uint32_t flags = (uint32_t)image_uint(b + 8, 4, 0);
            uint32_t addr = (uint32_t)image_uint(b + 12, 4, 0);
            uint32_t len = (uint32_t)image_uint(b + 16, 4, 0);
            uint32_t fam = (flags & 0x00002000u) ? (uint32_t)image_uint(b + 28, 4, 0) : 0u;
            if (flags & 0x00000001u) continue; /* NOT_MAIN_FLASH */
            if (family_id && (!(flags & 0x00002000u) || fam != family_id)) return EMU_UNSUPPORTED;
            if (!len || len > 476u) return EMU_INVALID;
            uint8_t *dest = image_ram(m, addr, len);
            if (!dest) return EMU_INVALID;
            if (!loaded || addr < lowest) lowest = addr;
            if (!detected_family) detected_family = fam;
            loaded = 1;
            if (pass) memcpy(dest, b + 32, len);
        }
    }
    if (!loaded) return EMU_INVALID;
    if (out) {
        uint32_t arch = (detected_family == 0xE48BFF5Au) ? EMU_ARCH_RISCV : (detected_family == 0xE48BFF59u) ? EMU_ARCH_CORTEX_M : 0u;
        *out = (emu_image_info_t){arch, 32u, 0u, lowest};
    }
    return EMU_OK;
}

int32_t emu_machine_add_cortex_m(emu_machine_t *m, uint32_t model, uint32_t hz, uint32_t code_base, uint32_t code_size, uint32_t data_base,
                                 uint32_t data_size, uint32_t entry) {
    emu_cpu_config_t config = {EMU_ARCH_CORTEX_M, model, 0, hz, code_base, data_base, code_size, data_size};
    uint32_t id;
    emu_result_t r = emu_machine_add_cpu(m, emu_cortex_m_backend(), &config, entry, &id);
    return r == EMU_OK ? (int32_t)id : (int32_t)r;
}

/* ESP application images with the extended 24-byte header. Hash-appended
   images require verification and are explicitly unsupported until available. */
static emu_result_t esp_image(emu_machine_t *m, const void *image, size_t size, emu_image_info_t *out, int write) {
    if (!image || !out || size < 24) return EMU_INVALID;
    const uint8_t *p = image;
    if (p[0] != 0xe9 || !p[1] || p[1] > 16) return EMU_INVALID;
    if (p[23]) return EMU_UNSUPPORTED;
    uint32_t chip = (uint32_t)image_uint(p + 12, 2, 0);
    uint32_t arch = chip == 0 ? EMU_ARCH_XTENSA : chip == 5 ? EMU_ARCH_RISCV : 0;
    if (!arch) return EMU_UNSUPPORTED;
    size_t pos = 24;
    uint8_t checksum = 0xef;
    for (unsigned i = 0; i < p[1]; ++i) {
        if (size - pos < 8) return EMU_INVALID;
        uint64_t address = image_uint(p + pos, 4, 0);
        uint64_t length = image_uint(p + pos + 4, 4, 0);
        pos += 8;
        if (length > size - pos || address + length > UINT64_C(0x100000000)) return EMU_INVALID;
        uint8_t *dest = m && length ? image_ram(m, address, length) : NULL;
        if (m && length && !dest) return EMU_INVALID;
        for (size_t j = 0; j < length; ++j) checksum ^= p[pos + j];
        if (write && length) memcpy(dest, p + pos, (size_t)length);
        pos += (size_t)length;
    }
    size_t padding = 15 - (pos & 15);
    if (padding >= size - pos || p[pos + padding] != checksum) return EMU_INVALID;
    if (pos + padding + 1 != size) return EMU_UNSUPPORTED;
    *out = (emu_image_info_t){arch, 32, 0, image_uint(p + 4, 4, 0)};
    return EMU_OK;
}
emu_result_t emu_image_inspect_esp(const void *image, size_t size, emu_image_info_t *out) { return esp_image(NULL, image, size, out, 0); }
emu_result_t emu_machine_load_esp(emu_machine_t *m, const void *image, size_t size, uint32_t arch, emu_image_info_t *out) {
    if (!m || !out) return EMU_INVALID;
    emu_image_info_t info;
    emu_result_t r = esp_image(m, image, size, &info, 0);
    if (r != EMU_OK) return r;
    if (info.architecture != arch) return EMU_UNSUPPORTED;
    r = esp_image(m, image, size, &info, 1);
    if (r == EMU_OK) *out = info;
    return r;
}

emu_result_t emu_machine_reset(emu_machine_t *m) {
    if (!m) return EMU_INVALID;
    m->time = 0;
    m->device_time = 0;
    m->debug_stopped = m->skip_break = 0;
    for (uint32_t i = 0; i < m->regions; ++i) {
        region_t *r = &m->region[i];
        if (first_device(m, i) && r->device->reset) r->device->reset(r->context);
    }
    for (uint32_t i = 0; i < m->count; ++i) {
        cpu_t *c = &m->cpu[i];
        c->cycles = c->schedule.deadline = 0;
        c->schedule.enabled = 1;
        emu_result_t r = c->backend->reset(c->state, c->entry);
        if (r != EMU_OK) return r;
    }
    return EMU_OK;
}

uint32_t emu_machine_register_count(const emu_machine_t *m, uint32_t core) {
    if (!m || core >= m->count) return 0;
    const cpu_t *c = &m->cpu[core];
    return c->backend->register_count ? c->backend->register_count(c->state) : 0;
}
emu_result_t emu_machine_register_info(const emu_machine_t *m, uint32_t core, uint32_t reg, emu_register_info_t *out) {
    if (!m || core >= m->count || !out) return EMU_INVALID;
    const cpu_t *c = &m->cpu[core];
    return c->backend->register_info ? c->backend->register_info(c->state, reg, out) : EMU_UNSUPPORTED;
}
emu_result_t emu_machine_register_read(const emu_machine_t *m, uint32_t core, uint32_t reg, uint64_t *value) {
    if (!m || core >= m->count || !value) return EMU_INVALID;
    const cpu_t *c = &m->cpu[core];
    return c->backend->register_read ? c->backend->register_read(c->state, reg, value) : EMU_UNSUPPORTED;
}
emu_result_t emu_machine_register_write(emu_machine_t *m, uint32_t core, uint32_t reg, uint64_t value) {
    if (!m || core >= m->count) return EMU_INVALID;
    cpu_t *c = &m->cpu[core];
    return c->backend->register_write ? c->backend->register_write(c->state, reg, value) : EMU_UNSUPPORTED;
}

void *emu_machine_scratch_create(void) {
    size_t sz = sizeof(emu_execution_event_t);
    if (sizeof(emu_insn_meta_t) > sz) sz = sizeof(emu_insn_meta_t);
    if (sizeof(emu_bus_timing_t) > sz) sz = sizeof(emu_bus_timing_t);
    return calloc(1, sz);
}
void emu_machine_scratch_destroy(void *p) { free(p); }

typedef struct {
    void *data;
    size_t size;
} snapshot_blob_t;
struct emu_snapshot {
    const emu_machine_t *owner;
    uint64_t topology, time, device_time;
    uint32_t count, regions;
    cpu_t *cpus;
    snapshot_blob_t *cpu_data, *region_data;
};
void emu_snapshot_destroy(emu_snapshot_t *s) {
    if (!s) return;
    if (s->cpu_data)
        for (uint32_t i = 0; i < s->count; ++i) free(s->cpu_data[i].data);
    if (s->region_data)
        for (uint32_t i = 0; i < s->regions; ++i) free(s->region_data[i].data);
    free(s->cpu_data);
    free(s->region_data);
    free(s->cpus);
    free(s);
}
static emu_result_t save_blob(snapshot_blob_t *b, const void *state, emu_result_t (*save)(const void *, void *, size_t *)) {
    if (!save) return EMU_UNSUPPORTED;
    emu_result_t r = save(state, NULL, &b->size);
    if (r != EMU_OK) return r;
    if (!b->size) return EMU_INVALID;
    b->data = malloc(b->size);
    if (!b->data) return EMU_NOMEM;
    return save(state, b->data, &b->size);
}
emu_result_t emu_machine_snapshot(const emu_machine_t *m, emu_snapshot_t **out) {
    if (!m || !out) return EMU_INVALID;
    if (m->in_trace) return EMU_BUSY;
    *out = NULL;
    emu_snapshot_t *s = calloc(1, sizeof(*s));
    if (!s) return EMU_NOMEM;
    s->owner = m;
    s->topology = m->topology;
    s->time = m->time;
    s->device_time = m->device_time;
    s->count = m->count;
    s->regions = m->regions;
    s->cpus = calloc(s->count ? s->count : 1, sizeof(*s->cpus));
    s->cpu_data = calloc(s->count ? s->count : 1, sizeof(*s->cpu_data));
    s->region_data = calloc(s->regions ? s->regions : 1, sizeof(*s->region_data));
    emu_result_t result = EMU_NOMEM;
    if (!s->cpus || !s->cpu_data || !s->region_data) goto fail;
    if (s->count) memcpy(s->cpus, m->cpu, s->count * sizeof(*s->cpus));
    for (uint32_t i = 0; i < m->count; ++i) {
        const cpu_t *c = &m->cpu[i];
        if (!c->backend->restore) {
            result = EMU_UNSUPPORTED;
            goto fail;
        }
        result = save_blob(&s->cpu_data[i], c->state, c->backend->save);
        if (result != EMU_OK) goto fail;
    }
    for (uint32_t i = 0; i < m->regions; ++i) {
        const region_t *r = &m->region[i];
        snapshot_blob_t *b = &s->region_data[i];
        if (r->ram) {
            b->size = r->size;
            b->data = malloc(b->size);
            if (!b->data) {
                result = EMU_NOMEM;
                goto fail;
            }
            memcpy(b->data, r->ram, b->size);
        } else if (first_device(m, i)) {
            if (!r->device->restore) {
                result = EMU_UNSUPPORTED;
                goto fail;
            }
            result = save_blob(b, r->context, r->device->save);
            if (result != EMU_OK) goto fail;
        } else if (!r->device) {
            result = EMU_UNSUPPORTED;
            goto fail;
        }
    }
    *out = s;
    return EMU_OK;
fail:
    emu_snapshot_destroy(s);
    return result;
}
static emu_result_t restore_snapshot(emu_machine_t *m, const emu_snapshot_t *s) {
    for (uint32_t i = 0; i < m->count; ++i) {
        cpu_t *c = &m->cpu[i];
        emu_result_t r = c->backend->restore(c->state, s->cpu_data[i].data, s->cpu_data[i].size);
        if (r != EMU_OK) return r;
        c->cycles = s->cpus[i].cycles;
        c->schedule = s->cpus[i].schedule;
        c->entry = s->cpus[i].entry;
    }
    for (uint32_t i = 0; i < m->regions; ++i) {
        region_t *r = &m->region[i];
        const snapshot_blob_t *b = &s->region_data[i];
        if (r->ram)
            memcpy(r->ram, b->data, b->size);
        else if (first_device(m, i)) {
            emu_result_t result = r->device->restore(r->context, b->data, b->size);
            if (result != EMU_OK) return result;
        }
    }
    m->time = s->time;
    m->device_time = s->device_time;
    m->debug_stopped = m->skip_break = 0;
    return EMU_OK;
}
emu_result_t emu_machine_restore(emu_machine_t *m, const emu_snapshot_t *s) {
    if (!m || !s || s->owner != m || s->topology != m->topology) return EMU_INVALID;
    if (m->in_trace) return EMU_BUSY;
    /* Preserve the current state if a backend rejects the snapshot. */
    emu_snapshot_t *backup = NULL;
    emu_result_t r = emu_machine_snapshot(m, &backup);
    if (r != EMU_OK) return r;
    r = restore_snapshot(m, s);
    if (r != EMU_OK && restore_snapshot(m, backup) != EMU_OK) r = EMU_FAULT;
    emu_snapshot_destroy(backup);
    return r;
}

emu_result_t emu_machine_core_enable(emu_machine_t *m, uint32_t core, int enabled) {
    if (!m || core >= m->count) return EMU_INVALID;
    cpu_t *c = &m->cpu[core];
    if (enabled && !c->schedule.enabled && c->schedule.deadline < m->time) c->schedule.deadline = m->time;
    c->schedule.enabled = !!enabled;
    return EMU_OK;
}

emu_result_t emu_machine_bind_cpu(emu_machine_t *m, const emu_cpu_backend_t *b, void *state, uint64_t deadline, uint32_t *id) {
    if (!m || !b || !state || !id || b->abi != EMU_BACKEND_ABI || !b->destroy || !b->step || !b->state || !b->pc) return EMU_INVALID;
    cpu_t *cpus = calloc((size_t)m->count + 1, sizeof(*cpus));
    if (!cpus) return EMU_NOMEM;
    if (m->count) memcpy(cpus, m->cpu, m->count * sizeof(*cpus));
    free(m->cpu);
    m->cpu = cpus;
    *id = m->count;
    m->cpu[m->count++] = (cpu_t){.schedule = {deadline, 1}, .backend = b, .state = state, .scale = 1, .cycles = deadline};
    ++m->topology;
    m->time = emu_schedule_time(m->cpu, sizeof(*m->cpu), m->count, m->time);
    return EMU_OK;
}
emu_result_t emu_machine_sync_cpu(emu_machine_t *m, uint32_t id, uint64_t deadline, int enabled) {
    if (!m || id >= m->count) return EMU_INVALID;
    if (m->cpu[id].schedule.deadline == deadline && m->cpu[id].schedule.enabled == !!enabled) return EMU_OK;
    m->cpu[id].schedule = (emu_schedule_slot_t){deadline, !!enabled};
    m->time = emu_schedule_time(m->cpu, sizeof(*m->cpu), m->count, m->time);
    return EMU_OK;
}
