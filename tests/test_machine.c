/* SPDX-License-Identifier: MIT */
#include "emu_machine.h"
#include "../src/rp2350_device.h"
#include "cortex_emu.h"
#undef NDEBUG
#include <assert.h>
#include <stdlib.h>
#include <string.h>

/* Test-only instruction set. Opcodes 1 and 2 have different lengths. */
typedef struct {
    const emu_bus_t *bus;
    uint64_t pc, accumulator;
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
    s->accumulator = 0;
    s->irq = 0;
    s->state = EMU_RUNNING;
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
        e->next_address = s->pc;
        return EMU_OK;
    }
    if (s->bus->access(s->bus->context, s->core, EMU_FETCH, s->pc, 1, &op) != EMU_OK) return EMU_FAULT;
    if (op == 1) {
        ++s->accumulator;
        ++s->pc;
        e->length = 1;
    } else if (op == 2) {
        if (s->bus->access(s->bus->context, s->core, EMU_FETCH, s->pc + 1, 1, &value) != EMU_OK) return EMU_FAULT;
        uint64_t addr = value;
        value = s->accumulator;
        if (s->bus->access(s->bus->context, s->core, EMU_WRITE, addr, 1, &value) != EMU_OK) return EMU_FAULT;
        s->pc += 2;
        e->length = 2;
        e->cycles = 2;
    } else if (op == 3) {
        value = s->accumulator;
        if (s->bus->access(s->bus->context, s->core, EMU_WRITE, 0xd0000054u, 4, &value) != EMU_OK) return EMU_FAULT;
        ++s->pc;
        e->length = 1;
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
static const emu_cpu_backend_t toy = {EMU_BACKEND_ABI, EMU_ARCH_TEST, 31,       toy_create,  toy_destroy, toy_reset,
                                      toy_step,        toy_state,     toy_pc,   toy_irq,     toy_count,   toy_info,
                                      toy_read,        toy_write,     toy_save, toy_restore, NULL};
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
    return 0;
}
