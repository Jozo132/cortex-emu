/* SPDX-License-Identifier: MIT */
#include "emu_machine.h"
#include "emu_wcet.h"
#include "../src/rp2350_device.h"
#include "cortex_emu.h"
#undef NDEBUG
#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* Test-only instruction set. Opcodes have variable lengths (1 or 2 bytes). */
typedef struct {
    const emu_bus_t *bus;
    uint64_t pc, lr, accumulator;
    uint32_t core, irq;
    emu_state_t state;
} toy_t;
typedef struct {
    uint64_t pc, accumulator;
    uint32_t irq, state;
} snapshot_t;
static emu_result_t toy_create(const emu_cpu_config_t *c, const emu_bus_t *bus, uint32_t core, void **out) {
    (void)c;
    toy_t *s = calloc(1, sizeof(*s));
    if (!s) return EMU_NOMEM;
    s->bus = bus;
    s->core = core;
    *out = s;
    return EMU_OK;
}
static void toy_destroy(void *p) { free(p); }
static emu_result_t toy_reset(void *p, uint64_t entry) {
    toy_t *s = p;
    s->pc = entry;
    s->lr = 0;
    s->accumulator = 0;
    s->irq = 0;
    s->state = EMU_RUNNING;
    return EMU_OK;
}
static emu_result_t toy_decode_meta(const void *p, const emu_bus_t *bus, uint64_t addr, emu_insn_meta_t *out) {
    const toy_t *s = p;
    uint64_t op = 0, arg = 0;
    if (bus->access(bus->context, s ? s->core : 0u, EMU_FETCH, addr, 1, &op) != EMU_OK) return EMU_FAULT;
    memset(out, 0, sizeof(*out));
    out->address = addr;
    if (op == 1) {
        out->length = 1;
        out->kind = EMU_INSN_ALU;
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH;
        out->base_cycles = 1;
    } else if (op == 2) {
        out->length = 2;
        out->kind = EMU_INSN_STORE;
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
        out->mem_ops = 1;
        out->base_cycles = 2;
    } else if (op == 3) {
        out->length = 1;
        out->kind = EMU_INSN_STORE;
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_MEMORY;
        out->mem_ops = 1;
        out->base_cycles = 1;
    } else if (op == 4) {
        if (bus->access(bus->context, s ? s->core : 0u, EMU_FETCH, addr + 1, 1, &arg) != EMU_OK) return EMU_FAULT;
        out->length = 2;
        out->kind = EMU_INSN_CALL;
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET;
        out->target = (addr & ~UINT64_C(0xFF)) | arg;
        out->base_cycles = 2;
    } else if (op == 5) {
        out->length = 1;
        out->kind = EMU_INSN_RETURN;
        out->base_cycles = 1;
    } else if (op == 6) {
        if (bus->access(bus->context, s ? s->core : 0u, EMU_FETCH, addr + 1, 1, &arg) != EMU_OK) return EMU_FAULT;
        out->length = 2;
        out->kind = EMU_INSN_COND_BRANCH;
        out->flags = EMU_INSN_FLAG_FALLS_THROUGH | EMU_INSN_FLAG_HAS_TARGET | EMU_INSN_FLAG_CONDITIONAL;
        out->target = (addr & ~UINT64_C(0xFF)) | arg;
        out->base_cycles = 1;
    } else {
        out->length = 1;
        out->kind = EMU_INSN_SYSTEM;
        out->base_cycles = 1;
    }
    out->next_address = addr + out->length;
    return EMU_OK;
}
static emu_result_t toy_step(void *p, emu_execution_event_t *e) {
    toy_t *s = p;
    uint64_t op = 0, value = 0;
    e->address = s->pc;
    e->cycles = 1;
    if (s->irq) {
        s->irq = 0;
        e->outcome = EMU_INTERRUPT;
        e->exception = 1;
        e->next_address = s->pc;
        return EMU_OK;
    }
    if (s->bus->access(s->bus->context, s->core, EMU_FETCH, s->pc, 1, &op) != EMU_OK) return EMU_FAULT;
    if (op == 1) {
        ++s->accumulator;
        ++s->pc;
        e->length = 1;
        e->insn_class = EMU_INSN_ALU;
    } else if (op == 2) {
        if (s->bus->access(s->bus->context, s->core, EMU_FETCH, s->pc + 1, 1, &value) != EMU_OK) return EMU_FAULT;
        uint64_t addr = value;
        value = s->accumulator;
        if (s->bus->access(s->bus->context, s->core, EMU_WRITE, addr, 1, &value) != EMU_OK) return EMU_FAULT;
        s->pc += 2;
        e->length = 2;
        e->cycles = 2;
        e->insn_class = EMU_INSN_STORE;
        e->mem_ops = 1;
    } else if (op == 3) {
        value = s->accumulator;
        if (s->bus->access(s->bus->context, s->core, EMU_WRITE, 0xd0000054u, 4, &value) != EMU_OK) return EMU_FAULT;
        ++s->pc;
        e->length = 1;
        e->insn_class = EMU_INSN_STORE;
        e->mem_ops = 1;
    } else if (op == 4) {
        if (s->bus->access(s->bus->context, s->core, EMU_FETCH, s->pc + 1, 1, &value) != EMU_OK) return EMU_FAULT;
        s->lr = s->pc + 2;
        s->pc = (s->pc & ~UINT64_C(0xFF)) | value;
        e->length = 2;
        e->cycles = 2;
        e->insn_class = EMU_INSN_CALL;
    } else if (op == 5) {
        s->pc = s->lr;
        e->length = 1;
        e->insn_class = EMU_INSN_RETURN;
    } else if (op == 6) {
        if (s->bus->access(s->bus->context, s->core, EMU_FETCH, s->pc + 1, 1, &value) != EMU_OK) return EMU_FAULT;
        if (s->accumulator > 0) --s->accumulator;
        s->pc = s->accumulator ? ((s->pc & ~UINT64_C(0xFF)) | value) : (s->pc + 2);
        e->length = 2;
        e->insn_class = EMU_INSN_COND_BRANCH;
    } else {
        s->state = EMU_FAULTED;
        e->outcome = EMU_TRAP;
        e->fault = 1;
    }
    e->next_address = s->pc;
    return EMU_OK;
}
static emu_state_t toy_state(const void *p) { return ((const toy_t *)p)->state; }
static uint64_t toy_pc(const void *p) { return ((const toy_t *)p)->pc; }
static emu_result_t toy_irq(void *p, uint32_t source, int asserted) {
    if (source >= 256) return EMU_INVALID;
    ((toy_t *)p)->irq = !!asserted;
    return EMU_OK;
}
static uint32_t toy_count(const void *p) {
    (void)p;
    return 1;
}
static emu_result_t toy_info(const void *p, uint32_t i, emu_register_info_t *out) {
    (void)p;
    if (i || !out) return EMU_INVALID;
    out->name = "accumulator";
    out->bits = 64;
    return EMU_OK;
}
static emu_result_t toy_read(const void *p, uint32_t i, uint64_t *v) {
    if (i || !v) return EMU_INVALID;
    *v = ((const toy_t *)p)->accumulator;
    return EMU_OK;
}
static emu_result_t toy_write(void *p, uint32_t i, uint64_t v) {
    if (i) return EMU_INVALID;
    ((toy_t *)p)->accumulator = v;
    return EMU_OK;
}
static emu_result_t toy_save(const void *p, void *buf, size_t *size) {
    const toy_t *s = p;
    if (!size) return EMU_INVALID;
    if (!buf) {
        *size = sizeof(snapshot_t);
        return EMU_OK;
    }
    if (*size < sizeof(snapshot_t)) return EMU_INVALID;
    snapshot_t snap = {s->pc, s->accumulator, s->irq, s->state};
    memcpy(buf, &snap, sizeof(snap));
    *size = sizeof(snap);
    return EMU_OK;
}
static emu_result_t toy_restore(void *p, const void *buf, size_t size) {
    if (!buf || size != sizeof(snapshot_t)) return EMU_INVALID;
    snapshot_t snap;
    memcpy(&snap, buf, size);
    if (snap.state > EMU_FAULTED) return EMU_INVALID;
    toy_t *s = p;
    s->pc = snap.pc;
    s->accumulator = snap.accumulator;
    s->irq = snap.irq;
    s->state = snap.state;
    return EMU_OK;
}
static const emu_cpu_backend_t toy = {EMU_BACKEND_ABI, EMU_ARCH_TEST, 31 | EMU_CAP_INSN_META,
                                      toy_create,      toy_destroy,   toy_reset,
                                      toy_step,        toy_state,     toy_pc,
                                      toy_irq,         toy_count,     toy_info,
                                      toy_read,        toy_write,     toy_save,
                                      toy_restore,     NULL,          NULL,
                                      toy_decode_meta};
static uint64_t elapsed;
static void device_reset(void *p) {
    *(uint64_t *)p = 0;
    elapsed = 0;
}
static void device_advance(void *p, uint64_t ticks) {
    (void)p;
    elapsed += ticks;
}
static unsigned traces;
static void trace(void *p, const emu_execution_event_t *e) {
    (void)p;
    assert(e->cycles);
    ++traces;
}
static emu_result_t mmio(void *p, uint32_t core, emu_access_t op, uint64_t addr, unsigned width, uint64_t *v) {
    (void)core;
    (void)addr;
    if ((width != 1 && width != 4) || op == EMU_FETCH) return EMU_FAULT;
    if (op == EMU_WRITE)
        *(uint64_t *)p = *v;
    else
        *v = *(uint64_t *)p;
    return EMU_OK;
}
static emu_result_t device_save(const void *p, void *out, size_t *size) {
    if (!size) return EMU_INVALID;
    if (!out) {
        *size = sizeof(uint64_t) * 2;
        return EMU_OK;
    }
    if (*size != sizeof(uint64_t) * 2) return EMU_INVALID;
    memcpy(out, p, sizeof(uint64_t));
    memcpy((uint8_t *)out + sizeof(uint64_t), &elapsed, sizeof(uint64_t));
    return EMU_OK;
}
static emu_result_t device_restore(void *p, const void *in, size_t size) {
    if (size != sizeof(uint64_t) * 2) return EMU_INVALID;
    memcpy(p, in, sizeof(uint64_t));
    memcpy(&elapsed, (const uint8_t *)in + sizeof(uint64_t), sizeof(uint64_t));
    return EMU_OK;
}
static const emu_device_ops_t device_ops = {mmio, device_reset, device_advance, device_save, device_restore};
int main(void) {
    emu_machine_t *m = emu_machine_create(12);
    assert(m);
    assert(emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    uint64_t peripheral = 0, v = 1;
    assert(emu_machine_map_device(m, 64, 8, &device_ops, &peripheral) == EMU_OK);
    assert(emu_machine_map_ram(m, 60, 8, 1) == EMU_INVALID);
    assert(emu_machine_map_device(m, 80, 8, &device_ops, &peripheral) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_WRITE, 0, 1, &v) == EMU_OK);
    v = 2;
    assert(emu_machine_access(m, 0, EMU_WRITE, 1, 1, &v) == EMU_OK);
    v = 64;
    assert(emu_machine_access(m, 0, EMU_WRITE, 2, 1, &v) == EMU_OK);
    emu_cpu_config_t c = {EMU_ARCH_TEST, 0, 0, 6, 0, 0, 0, 0};
    uint32_t id;
    assert(emu_machine_add_cpu(m, &toy, &c, 0, &id) == EMU_OK && id == 0);
    c.clock_hz = 4;
    assert(emu_machine_add_cpu(m, &toy, &c, 0, &id) == EMU_OK && id == 1);
    emu_machine_set_trace(m, trace, NULL);
    assert(emu_machine_interrupt(m, 0, 0, 1) == EMU_OK);
    emu_execution_event_t e;
    assert(emu_machine_step(m, &e) == EMU_OK && e.outcome == EMU_INTERRUPT && e.core == 0);
    assert(emu_machine_breakpoint(m, 1, 0, 1) == EMU_OK);
    assert(emu_machine_step(m, &e) == EMU_BUSY && emu_machine_debug_stopped(m));
    emu_machine_debug_resume(m);
    assert(emu_machine_run(m, 9) == EMU_OK);
    assert(peripheral == 1 && traces >= 4 && elapsed == emu_machine_time(m));
    emu_snapshot_t *machine_snapshot = NULL;
    assert(emu_machine_snapshot(m, &machine_snapshot) == EMU_OK);
    uint64_t saved_time = emu_machine_time(m);
    assert(emu_machine_step(m, &e) == EMU_OK);
    v = 99;
    assert(emu_machine_access(m, 0, EMU_WRITE, 64, 1, &v) == EMU_OK);
    assert(emu_machine_restore(m, machine_snapshot) == EMU_OK && emu_machine_time(m) == saved_time);
    assert(peripheral == 1 && elapsed == saved_time);
    emu_snapshot_destroy(machine_snapshot);
    void *s = emu_machine_cpu_state(m, 0);
    size_t size = 0;
    assert(toy.save(s, NULL, &size) == EMU_OK);
    void *buf = malloc(size);
    assert(buf && toy.save(s, buf, &size) == EMU_OK);
    assert(toy.reset(s, 0) == EMU_OK && toy.restore(s, buf, size) == EMU_OK);
    free(buf);
    assert(emu_machine_reset(m) == EMU_OK && elapsed == 0 && peripheral == 0);
    emu_machine_destroy(m);

    /* Mix Cortex-M and a synthetic CPU on the same machine and memory. */
    m = emu_machine_create(12);
    assert(emu_machine_map_ram(m, 0x08000000, 256, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x20000000, 256, 1) == EMU_OK);
    v = 0x20000100;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x08000000, 4, &v) == EMU_OK);
    v = 0x08000009;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x08000004, 4, &v) == EMU_OK);
    v = 0x21012001;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x08000008, 4, &v) == EMU_OK);
    v = 0xe7fe;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x0800000c, 2, &v) == EMU_OK);
    c = (emu_cpu_config_t){EMU_ARCH_CORTEX_M, CORTEX_EMU_CORE_M0, 0, 6, 0x08000000, 0x20000000, 256, 256};
    assert(emu_machine_add_cpu(m, emu_cortex_m_backend(), &c, 0x08000008, &id) == EMU_OK);
    c = (emu_cpu_config_t){EMU_ARCH_TEST, 0, 0, 4, 0, 0, 0, 0};
    assert(emu_machine_add_cpu(m, &toy, &c, 0x08000008, &id) == EMU_OK);
    assert(emu_machine_step(m, &e) == EMU_OK && e.length == 2);
    uint64_t reg = 0;
    s = emu_machine_cpu_state(m, 0);
    assert(emu_cortex_m_backend()->register_read(s, 0, &reg) == EMU_OK && reg == 1);
    const emu_cpu_backend_t *arm = emu_cortex_m_backend();
    assert(emu_machine_interrupt(m, 0, 32, 1) == EMU_INVALID);
    size = 0;
    assert(arm->save(s, NULL, &size) == EMU_OK);
    buf = malloc(size);
    assert(buf && arm->save(s, buf, &size) == EMU_OK);
    assert(arm->register_write(s, 0, 99) == EMU_OK);
    assert(arm->restore(s, buf, size) == EMU_OK);
    assert(arm->register_read(s, 0, &reg) == EMU_OK && reg == 1);
    free(buf);
    assert(emu_machine_watchpoint(m, 0, 0x20000000, 4, 1) == EMU_OK);
    assert(emu_machine_reset(m) == EMU_OK && emu_machine_time(m) == 0);
    peripheral = 0;
    assert(emu_machine_map_mmio(m, 0x40000000, 4, mmio, &peripheral) == EMU_OK);
    v = 0x6008;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x08000008, 2, &v) == EMU_OK);
    assert(arm->register_write(s, 0, 42) == EMU_OK);
    assert(arm->register_write(s, 1, 0x40000000) == EMU_OK);
    assert(emu_machine_watchpoint(m, 0, 0x40000000, 4, 1) == EMU_OK);
    assert(emu_machine_step(m, &e) == EMU_OK && peripheral == 42);
    assert(emu_machine_debug_stopped(m));
    emu_machine_debug_resume(m);
    emu_machine_destroy(m);

    m = emu_machine_create(12);
    assert(emu_machine_map_ram(m, 0x08000000, 256, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x20000000, 256, 1) == EMU_OK);
    c = (emu_cpu_config_t){EMU_ARCH_CORTEX_M, CORTEX_EMU_CORE_M3, 0, 6, 0x08000000, 0x20000000, 256, 256};
    assert(emu_machine_add_cpu(m, arm, &c, 0x08000008, &id) == EMU_OK);
    assert(emu_machine_interrupt(m, 0, 255, 1) == EMU_OK);
    assert(emu_machine_interrupt(m, 0, 255, 0) == EMU_OK);
    assert(emu_machine_interrupt(m, 0, 256, 1) == EMU_INVALID);
    assert(emu_machine_snapshot(m, &machine_snapshot) == EMU_OK);
    emu_snapshot_destroy(machine_snapshot);
    emu_machine_destroy(m);

    /* ELF machine metadata is checked before any mapped bytes change. */
    unsigned char elf[88] = {0x7f, 'E', 'L', 'F', 1, 1, 1};
    elf[16] = 2;
    elf[18] = 243;
    elf[20] = 1;
    elf[24] = 4;
    elf[28] = 52;
    elf[40] = 52;
    elf[42] = 32;
    elf[44] = 1;
    elf[52] = 1;
    elf[56] = 84;
    elf[64] = 4;
    elf[68] = 4;
    elf[72] = 8;
    elf[84] = 1;
    elf[85] = 2;
    elf[86] = 3;
    elf[87] = 4;
    m = emu_machine_create(1);
    assert(emu_machine_map_ram(m, 0, 16, 0) == EMU_OK);
    emu_image_info_t image;
    assert(emu_image_inspect_elf(elf, sizeof(elf), &image) == EMU_OK && image.architecture == EMU_ARCH_RISCV);
    assert(emu_machine_load_elf(m, elf, sizeof(elf), EMU_ARCH_CORTEX_M, &image) == EMU_UNSUPPORTED);
    assert(emu_machine_load_elf(m, elf, sizeof(elf), EMU_ARCH_RISCV, &image) == EMU_OK);
    v = 0;
    assert(emu_machine_access(m, 0, EMU_READ, 4, 4, &v) == EMU_OK && v == 0x04030201);
    emu_machine_destroy(m);
    unsigned char esp[48] = {0xe9, 1};
    esp[4] = 4;
    esp[12] = 5;
    esp[28] = 4;
    esp[32] = 1;
    esp[33] = 2;
    esp[34] = 3;
    esp[35] = 4;
    esp[47] = 0xef ^ 1 ^ 2 ^ 3 ^ 4;
    m = emu_machine_create(1);
    assert(emu_machine_map_ram(m, 0, 16, 1) == EMU_OK);
    assert(emu_image_inspect_esp(esp, sizeof(esp), &image) == EMU_OK && image.architecture == EMU_ARCH_RISCV);
    assert(emu_machine_load_esp(m, esp, sizeof(esp), EMU_ARCH_XTENSA, &image) == EMU_UNSUPPORTED);
    esp[47] ^= 1;
    assert(emu_machine_load_esp(m, esp, sizeof(esp), EMU_ARCH_RISCV, &image) == EMU_INVALID);
    assert(emu_machine_access(m, 0, EMU_READ, 0, 4, &v) == EMU_OK && v == 0);
    esp[47] ^= 1;
    assert(emu_machine_load_esp(m, esp, sizeof(esp), EMU_ARCH_RISCV, &image) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, 0, 4, &v) == EMU_OK && v == 0x04030201);
    emu_machine_destroy(m);
    rp2350_device_t *rp = calloc(1, sizeof(*rp));
    assert(rp);
    m = emu_machine_create(1);
    uint8_t shared_ram[16] = {0};
    assert(emu_machine_map_memory(m, 0x20000000u, shared_ram, sizeof(shared_ram), 1) == EMU_OK);
    assert(emu_machine_map_device(m, 0xd0000000u, 0x180, &rp2350_device_ops, rp) == EMU_OK);
    v = 0x12345678;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0xd0000054u, 4, &v) == EMU_OK);
    assert(emu_machine_snapshot(m, &machine_snapshot) == EMU_OK);
    assert(emu_machine_access(m, 1, EMU_READ, 0xd0000058u, 4, &v) == EMU_OK && v == 0x12345678);
    assert(emu_machine_access(m, 0, EMU_READ, 0xd0000100u, 4, &v) == EMU_OK && v == 1);
    assert(emu_machine_access(m, 1, EMU_READ, 0xd0000100u, 4, &v) == EMU_OK && v == 0);
    assert(emu_machine_access(m, 1, EMU_WRITE, 0xd0000100u, 4, &v) == EMU_OK);
    shared_ram[0] = 9;
    assert(emu_machine_restore(m, machine_snapshot) == EMU_OK && shared_ram[0] == 0);
    assert(emu_machine_access(m, 1, EMU_READ, 0xd0000058u, 4, &v) == EMU_OK && v == 0x12345678);
    emu_snapshot_destroy(machine_snapshot);
    assert(emu_machine_map_ram(m, 0x1000, 4, 1) == EMU_OK);
    v = 3;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x1000, 1, &v) == EMU_OK);
    c = (emu_cpu_config_t){EMU_ARCH_TEST, 0, 0, 1, 0, 0, 0, 0};
    assert(emu_machine_add_cpu(m, &toy, &c, 0x1000, &id) == EMU_OK);
    assert(emu_machine_register_write(m, id, 0, 0x42) == EMU_OK);
    emu_execution_event_t event;
    assert(emu_machine_step(m, &event) == EMU_OK);
    assert(emu_machine_access(m, 1, EMU_READ, 0xd0000058u, 4, &v) == EMU_OK && v == 0x42);
    rp->rp2350_pio[0].sm[0].rx[0] = 0xabcdef12;
    rp->rp2350_pio[0].sm[0].rx_count = 1;
    rp->rp2350_dma_channel[0][0] = 0x50200020;
    rp->rp2350_dma_channel[0][1] = 0x20000000;
    rp->rp2350_dma_channel[0][2] = rp->rp2350_dma_channel[0][4] = 1;
    rp->rp2350_dma_channel[0][3] = (4u << 17) | 9u;
    rp->rp2350_dma_busy = 1;
    shared_ram[0] = 0;
    v = 1;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x1001, 1, &v) == EMU_OK);
    assert(emu_machine_step(m, &event) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, 0x20000000u, 4, &v) == EMU_OK && v == 0xabcdef12);
    emu_machine_destroy(m);
    free(rp);

    /* Milestone 2: Architecture-independent metadata, dynamic WCET profiler, and bus contention */
    m = emu_machine_create(12);
    assert(m);
    assert(emu_machine_map_ram(m, 0x00000000u, 256, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x08000000u, 256, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x20000000u, 256, 1) == EMU_OK);
    assert(emu_machine_map_ram(m, 0x30000000u, 256, 1) == EMU_OK);

    /* Core 0: Cortex-M calling worker(0x08000020) that loops 3 times */
    v = 0x20000100u;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x08000000u, 4, &v) == EMU_OK);
    v = 0x08000009u;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x08000004u, 4, &v) == EMU_OK);
    /* 0x08: MOVS R0, #3 (2003); 0x0A: BL 0x20 (F000 F809 -> 0x0A+4+0x12=0x20); 0x0E: B . (E7FE) */
    v = 0xF0002003u;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x08000008u, 4, &v) == EMU_OK);
    v = 0xE7FEF809u;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x0800000Cu, 4, &v) == EMU_OK);
    /* 0x20: SUBS R0, #1 (3801); BNE 0x20 (D1FD); BX LR (4770) */
    v = 0xD1FD3801u;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x08000020u, 4, &v) == EMU_OK);
    v = 0x00004770u;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x08000024u, 2, &v) == EMU_OK);

    /* Core 1: Synthetic toy backend calling 0x30000020 (which loops 4 times) */
    /* 0x30000000: op 4, 0x20 (CALL 0x30000020); op 2, 0x40 (STORE); op 1 (ALU)... */
    uint8_t toy_prog[] = {4, 0x20, 2, 0x40, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1};
    for (size_t i = 0; i < sizeof(toy_prog); ++i) {
        v = toy_prog[i];
        assert(emu_machine_access(m, 1, EMU_WRITE, 0x30000000u + i, 1, &v) == EMU_OK);
    }
    /* 0x30000020: op 6, 0x20 (DEC_BNZ 0x30000020); op 5 (RET) */
    uint8_t toy_fn[] = {6, 0x20, 5};
    for (size_t i = 0; i < sizeof(toy_fn); ++i) {
        v = toy_fn[i];
        assert(emu_machine_access(m, 1, EMU_WRITE, 0x30000020u + i, 1, &v) == EMU_OK);
    }

    emu_cpu_config_t cm_cfg = {EMU_ARCH_CORTEX_M, CORTEX_EMU_CORE_M0PLUS, 0, 12, 0x08000000u, 0x20000000u, 256, 256};
    uint32_t cm_id = 99, toy_id = 99;
    assert(emu_machine_add_cpu(m, emu_cortex_m_backend(), &cm_cfg, 0x08000008u, &cm_id) == EMU_OK && cm_id == 0);
    c = (emu_cpu_config_t){EMU_ARCH_TEST, 0, 0, 12, 0, 0, 0, 0};
    assert(emu_machine_add_cpu(m, &toy, &c, 0x30000000u, &toy_id) == EMU_OK && toy_id == 1);
    assert(emu_machine_register_write(m, toy_id, 0, 4) == EMU_OK);

    /* Verify decode_meta on both Cortex-M and synthetic backends */
    emu_insn_meta_t meta;
    assert(emu_machine_decode_meta(m, cm_id, 0x0800000Au, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_CALL && meta.length == 4 && meta.target == 0x08000020u);
    assert(emu_machine_decode_meta(m, cm_id, 0x08000022u, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_COND_BRANCH && meta.length == 2 && meta.target == 0x08000020u);
    assert(emu_machine_decode_meta(m, cm_id, 0x08000024u, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_RETURN && meta.length == 2);

    assert(emu_machine_decode_meta(m, toy_id, 0x30000000u, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_CALL && meta.length == 2 && meta.target == 0x30000020u);
    assert(emu_machine_decode_meta(m, toy_id, 0x30000020u, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_COND_BRANCH && meta.length == 2 && meta.target == 0x30000020u);
    assert(emu_machine_decode_meta(m, toy_id, 0x30000022u, &meta) == EMU_OK);
    assert(meta.kind == EMU_INSN_RETURN && meta.length == 1);

    /* Attach architecture-independent WCET profiler and run mixed dual-core machine */
    emu_wcet_profiler_t *prof = emu_wcet_create();
    assert(prof);
    emu_wcet_attach(m, prof);
    for (int i = 0; i < 40; ++i) {
        if (emu_machine_step(m, &event) != EMU_OK) break;
    }

    assert(emu_wcet_routine_count(prof) >= 2);
    int found_cm_fn = 0, found_toy_fn = 0;
    for (uint32_t i = 0; i < emu_wcet_routine_count(prof); ++i) {
        emu_wcet_routine_t rinfo;
        assert(emu_wcet_routine_info(prof, i, &rinfo) == EMU_OK);
        if (rinfo.core == 0 && rinfo.entry_pc == 0x08000020u && rinfo.calls == 1 && rinfo.max_cycles > 0) found_cm_fn = 1;
        if (rinfo.core == 1 && rinfo.entry_pc == 0x30000020u && rinfo.calls == 1 && rinfo.max_cycles > 0) found_toy_fn = 1;
    }
    assert(found_cm_fn && found_toy_fn);

    int found_cm_loop = 0;
    for (uint32_t i = 0; i < emu_wcet_loop_count(prof); ++i) {
        emu_wcet_loop_t linfo;
        assert(emu_wcet_loop_info(prof, i, &linfo) == EMU_OK);
        if (linfo.core == 0 && linfo.target_pc == 0x08000020u && linfo.max_iters == 3) found_cm_loop = 1;
    }
    assert(found_cm_loop);

    emu_wcet_core_stats_t cs0, cs1;
    assert(emu_wcet_core_stats(prof, 0, &cs0) == EMU_OK && cs0.instructions > 0 && cs0.classes[EMU_INSN_CALL].count == 1);
    assert(emu_wcet_core_stats(prof, 1, &cs1) == EMU_OK && cs1.instructions > 0 && cs1.classes[EMU_INSN_CALL].count == 1 &&
           cs1.mem_ops >= 1);

    /* Verify bus timing (DMA + multicore contention + wait states) adds deterministic cycles */
    assert(emu_machine_reset(m) == EMU_OK);
    assert(emu_machine_register_write(m, toy_id, 0, 1) == EMU_OK);
    emu_bus_timing_t bt = {.flash_wait_states = 1, .sram_wait_states = 1, .dma_contention_cycles = 2, .multicore_contention_cycles = 3};
    assert(emu_machine_set_bus_timing(m, &bt) == EMU_OK);
    /* Step core 1 through CALL (2 cyc + 1 flash WS), DEC_BNZ (1+1), RET (1+1), STORE (2 + 1 flash + 1 sram + 2 dma + 3 mc = 9) */
    int saw_contended_store = 0;
    for (int i = 0; i < 20; ++i) {
        if (emu_machine_step(m, &event) != EMU_OK) break;
        if (event.core == 1 && event.insn_class == EMU_INSN_STORE && event.mem_ops == 1) {
            assert(event.cycles == 9);
            saw_contended_store = 1;
        }
    }
    assert(saw_contended_store);

    emu_wcet_attach(m, NULL);
    emu_wcet_destroy(prof);
    emu_machine_destroy(m);
    return 0;
}
