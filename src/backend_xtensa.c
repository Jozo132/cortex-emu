/* SPDX-License-Identifier: MIT */
#include "emu_machine.h"
#include "xtensa_internal.h"
#include <stdlib.h>
#include <string.h>

static const char *const ar_names[16] = {"a0", "a1", "a2",  "a3",  "a4",  "a5",  "a6",  "a7",
                                         "a8", "a9", "a10", "a11", "a12", "a13", "a14", "a15"};

static const char *const fp_names[16] = {"f0", "f1", "f2",  "f3",  "f4",  "f5",  "f6",  "f7",
                                         "f8", "f9", "f10", "f11", "f12", "f13", "f14", "f15"};

static const emu_register_info_t xt_sys_regs[16] = {
    {"pc", 32u},       {"ps", 32u},         {"sar", 32u},         {"vecbase", 32u},   {"epc1", 32u}, {"exccause", 32u},
    {"excvaddr", 32u}, {"ccount", 32u},     {"intenable", 32u},   {"interrupt", 32u}, {"lbeg", 32u}, {"lend", 32u},
    {"lcount", 32u},   {"windowbase", 32u}, {"windowstart", 32u}, {"scompare1", 32u},
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t model;
    uint32_t features;
    emu_xtensa_cpu_t state;
} xt_snapshot_t;

static emu_result_t xt_create(const emu_cpu_config_t *cfg, const emu_bus_t *bus, uint32_t core, void **out) {
    if (!cfg || !bus || !out) return EMU_INVALID;
    emu_xtensa_cpu_t *cpu = calloc(1, sizeof(*cpu));
    if (!cpu) return EMU_NOMEM;
    emu_result_t r = xtensa_cpu_init(cpu, cfg, bus, core);
    if (r != EMU_OK) {
        free(cpu);
        return r;
    }
    *out = cpu;
    return EMU_OK;
}

static void xt_destroy(void *ptr) { free(ptr); }
static emu_result_t xt_reset(void *ptr, uint64_t entry) { return xtensa_cpu_reset((emu_xtensa_cpu_t *)ptr, entry); }
static emu_result_t xt_step(void *ptr, emu_execution_event_t *ev) { return xtensa_cpu_step((emu_xtensa_cpu_t *)ptr, ev); }
static emu_state_t xt_state(const void *ptr) { return ptr ? ((const emu_xtensa_cpu_t *)ptr)->run_state : EMU_HALTED; }
static uint64_t xt_pc(const void *ptr) { return ptr ? (uint64_t)((const emu_xtensa_cpu_t *)ptr)->pc : 0u; }
static emu_result_t xt_interrupt(void *ptr, uint32_t src, int asserted) {
    return xtensa_cpu_interrupt((emu_xtensa_cpu_t *)ptr, src, asserted);
}

static uint32_t xt_reg_count(const void *ptr) {
    const emu_xtensa_cpu_t *cpu = ptr;
    if (!cpu) return 0u;
    /* 16 visible ARs + 16 sys regs (+ 16 FPRs + fcr + fsr when FP enabled) */
    return (cpu->config.features & EMU_XTENSA_FEATURE_FP) ? 50u : 32u;
}

static emu_result_t xt_reg_info(const void *ptr, uint32_t reg, emu_register_info_t *out) {
    const emu_xtensa_cpu_t *cpu = ptr;
    if (!cpu || !out || reg >= xt_reg_count(cpu)) return EMU_INVALID;
    if (reg < 16u) {
        *out = (emu_register_info_t){ar_names[reg], 32u};
        return EMU_OK;
    }
    if (reg < 32u) {
        *out = xt_sys_regs[reg - 16u];
        return EMU_OK;
    }
    if (reg < 48u) {
        *out = (emu_register_info_t){fp_names[reg - 32u], 32u};
        return EMU_OK;
    }
    *out = (emu_register_info_t){reg == 48u ? "fcr" : "fsr", 32u};
    return EMU_OK;
}

static emu_result_t xt_reg_read(const void *ptr, uint32_t reg, uint64_t *out) {
    const emu_xtensa_cpu_t *cpu = ptr;
    if (!cpu || !out || reg >= xt_reg_count(cpu)) return EMU_INVALID;
    if (reg < 16u) {
        uint32_t idx =
            (cpu->config.features & EMU_XTENSA_FEATURE_WINDOWED) ? (((cpu->windowbase * 4u) + reg) & (cpu->num_aregs - 1u)) : reg;
        *out = cpu->ar[idx];
        return EMU_OK;
    }
    switch (reg - 16u) {
        case 0u: *out = cpu->pc; return EMU_OK;
        case 1u: *out = cpu->ps; return EMU_OK;
        case 2u: *out = cpu->sar; return EMU_OK;
        case 3u: *out = cpu->vecbase; return EMU_OK;
        case 4u: *out = cpu->epc[0]; return EMU_OK;
        case 5u: *out = cpu->exccause; return EMU_OK;
        case 6u: *out = cpu->excvaddr; return EMU_OK;
        case 7u: *out = cpu->ccount; return EMU_OK;
        case 8u: *out = cpu->intenable; return EMU_OK;
        case 9u: *out = cpu->interrupt; return EMU_OK;
        case 10u: *out = cpu->lbeg; return EMU_OK;
        case 11u: *out = cpu->lend; return EMU_OK;
        case 12u: *out = cpu->lcount; return EMU_OK;
        case 13u: *out = cpu->windowbase; return EMU_OK;
        case 14u: *out = cpu->windowstart; return EMU_OK;
        case 15u: *out = cpu->scompare1; return EMU_OK;
        default: break;
    }
    if (reg < 48u) {
        *out = cpu->f[reg - 32u];
        return EMU_OK;
    }
    *out = (reg == 48u) ? cpu->fcr : cpu->fsr;
    return EMU_OK;
}

static emu_result_t xt_reg_write(void *ptr, uint32_t reg, uint64_t val) {
    emu_xtensa_cpu_t *cpu = ptr;
    if (!cpu || reg >= xt_reg_count(cpu)) return EMU_INVALID;
    if (reg < 16u) {
        uint32_t idx =
            (cpu->config.features & EMU_XTENSA_FEATURE_WINDOWED) ? (((cpu->windowbase * 4u) + reg) & (cpu->num_aregs - 1u)) : reg;
        cpu->ar[idx] = (uint32_t)val;
        return EMU_OK;
    }
    switch (reg - 16u) {
        case 0u: cpu->pc = (uint32_t)val; return EMU_OK;
        case 1u: cpu->ps = (uint32_t)val & 0x0007FF3Fu; return EMU_OK;
        case 2u: cpu->sar = (uint32_t)val & 0x3Fu; return EMU_OK;
        case 3u: cpu->vecbase = (uint32_t)val & ~0x3FFu; return EMU_OK;
        case 4u: cpu->epc[0] = (uint32_t)val; return EMU_OK;
        case 5u: cpu->exccause = (uint32_t)val & 0x3Fu; return EMU_OK;
        case 6u: cpu->excvaddr = (uint32_t)val; return EMU_OK;
        case 7u: cpu->ccount = (uint32_t)val; return EMU_OK;
        case 8u: cpu->intenable = (uint32_t)val; return EMU_OK;
        case 9u: cpu->interrupt = (uint32_t)val; return EMU_OK;
        case 10u: cpu->lbeg = (uint32_t)val; return EMU_OK;
        case 11u: cpu->lend = (uint32_t)val; return EMU_OK;
        case 12u: cpu->lcount = (uint32_t)val; return EMU_OK;
        case 13u: cpu->windowbase = (uint32_t)val & ((cpu->num_aregs >> 2) - 1u); return EMU_OK;
        case 14u: cpu->windowstart = (uint32_t)val & ((1u << (cpu->num_aregs >> 2)) - 1u); return EMU_OK;
        case 15u: cpu->scompare1 = (uint32_t)val; return EMU_OK;
        default: break;
    }
    if (reg < 48u) {
        cpu->f[reg - 32u] = (uint32_t)val;
        return EMU_OK;
    }
    if (reg == 48u)
        cpu->fcr = (uint32_t)val & 0x7Fu;
    else
        cpu->fsr = (uint32_t)val & 0xF80u;
    return EMU_OK;
}

static emu_result_t xt_save(const void *ptr, void *buffer, size_t *size) {
    const emu_xtensa_cpu_t *cpu = ptr;
    if (!cpu || !size) return EMU_INVALID;
    if (!buffer) {
        *size = sizeof(xt_snapshot_t);
        return EMU_OK;
    }
    if (*size != sizeof(xt_snapshot_t)) return EMU_INVALID;
    xt_snapshot_t snap = {XT_SNAPSHOT_MAGIC, XT_SNAPSHOT_VERSION, cpu->config.model, cpu->config.features, *cpu};
    snap.state.bus = NULL;
    memcpy(buffer, &snap, sizeof(snap));
    return EMU_OK;
}

static emu_result_t xt_restore(void *ptr, const void *buffer, size_t size) {
    emu_xtensa_cpu_t *cpu = ptr;
    if (!cpu || !buffer || size != sizeof(xt_snapshot_t)) return EMU_INVALID;
    xt_snapshot_t snap;
    memcpy(&snap, buffer, sizeof(snap));
    if (snap.magic != XT_SNAPSHOT_MAGIC || snap.version != XT_SNAPSHOT_VERSION || snap.model != cpu->config.model ||
        snap.features != cpu->config.features)
        return EMU_INVALID;
    const emu_bus_t *bus = cpu->bus;
    *cpu = snap.state;
    cpu->bus = bus;
    return EMU_OK;
}

static void xt_watch_enable(void *ptr, int enabled) {
    emu_xtensa_cpu_t *cpu = ptr;
    if (cpu) cpu->watch_enabled = !!enabled;
}

static emu_result_t xt_decode_meta_cb(const void *ptr, const emu_bus_t *bus, uint64_t address, emu_insn_meta_t *out) {
    return xtensa_decode_meta((const emu_xtensa_cpu_t *)ptr, bus, address, out);
}

static const emu_cpu_backend_t xtensa_backend = {
    .abi = EMU_BACKEND_ABI,
    .architecture = EMU_ARCH_XTENSA,
    .capabilities = EMU_CAP_REGISTERS | EMU_CAP_SNAPSHOT | EMU_CAP_INTERRUPT | EMU_CAP_TRACE | EMU_CAP_BUS_WATCH | EMU_CAP_INSN_META,
    .create = xt_create,
    .destroy = xt_destroy,
    .reset = xt_reset,
    .step = xt_step,
    .state = xt_state,
    .pc = xt_pc,
    .interrupt = xt_interrupt,
    .register_count = xt_reg_count,
    .register_info = xt_reg_info,
    .register_read = xt_reg_read,
    .register_write = xt_reg_write,
    .save = xt_save,
    .restore = xt_restore,
    .watch_enable = xt_watch_enable,
    .memory_written = NULL,
    .decode_meta = xt_decode_meta_cb,
};

const emu_cpu_backend_t *emu_xtensa_backend(void) { return &xtensa_backend; }

int32_t emu_machine_add_xtensa(emu_machine_t *m, uint32_t model, uint32_t features, uint32_t hz, uint32_t code_base, uint32_t code_size,
                               uint32_t data_base, uint32_t data_size, uint32_t entry) {
    emu_cpu_config_t cfg = {EMU_ARCH_XTENSA, model, features, hz, code_base, data_base, code_size, data_size};
    uint32_t id = 0u;
    emu_result_t r = emu_machine_add_cpu(m, emu_xtensa_backend(), &cfg, entry, &id);
    return r == EMU_OK ? (int32_t)id : (int32_t)r;
}
