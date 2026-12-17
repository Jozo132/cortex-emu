/* SPDX-License-Identifier: MIT */
#include "emu_machine.h"
#include "riscv_internal.h"
#include <stdlib.h>
#include <string.h>

static const char *const gpr_names[32] = {"x0", "ra", "sp", "gp", "tp", "t0", "t1", "t2", "s0", "s1", "a0",  "a1",  "a2", "a3", "a4", "a5",
                                          "a6", "a7", "s2", "s3", "s4", "s5", "s6", "s7", "s8", "s9", "s10", "s11", "t3", "t4", "t5", "t6"};

static const char *const fpr_names[32] = {"f0",  "f1",  "f2",  "f3",  "f4",  "f5",  "f6",  "f7",  "f8",  "f9",  "f10",
                                          "f11", "f12", "f13", "f14", "f15", "f16", "f17", "f18", "f19", "f20", "f21",
                                          "f22", "f23", "f24", "f25", "f26", "f27", "f28", "f29", "f30", "f31"};

static const emu_register_info_t sys_regs[12] = {
    {"pc", 32u},     {"mstatus", 32u}, {"mie", 32u},      {"mip", 32u},  {"mtvec", 32u},  {"mepc", 32u},
    {"mcause", 32u}, {"mtval", 32u},   {"mscratch", 32u}, {"priv", 32u}, {"mcycle", 64u}, {"minstret", 64u},
};

typedef struct {
    uint32_t magic;
    uint32_t version;
    uint32_t model;
    uint32_t features;
    uint32_t x[32];
    uint32_t f[32];
    uint32_t pc;
    uint32_t priv;
    uint32_t run_state;
    uint32_t mstatus;
    uint32_t misa;
    uint32_t mie;
    uint32_t mip;
    uint32_t mtvec;
    uint32_t mcounteren;
    uint32_t menvcfg;
    uint32_t mcountinhibit;
    uint32_t mscratch;
    uint32_t mepc;
    uint32_t mcause;
    uint32_t mtval;
    uint32_t fcsr;
    uint64_t mcycle;
    uint64_t minstret;
    uint8_t pmpcfg[RV_MAX_PMP];
    uint32_t pmpaddr[RV_MAX_PMP];
    uint32_t h3_pmpcfgm0;
    uint32_t tselect;
    uint32_t tdata1;
    uint32_t tdata2;
    uint32_t dcsr;
    uint32_t dpc;
    uint32_t dscratch0;
    uint32_t h3_meie[2];
    uint32_t h3_meip[2];
    uint32_t h3_meif[2];
    uint8_t h3_meipr[RV_H3_MAX_IRQS];
    uint32_t h3_meicontext;
    uint32_t h3_msleep;
    uint32_t h3_dmdata0;
    uint32_t ext_irq_line;
    uint32_t h3_event_flag;
    uint32_t lr_valid;
    uint32_t lr_addr;
    uint32_t last_load_rd;
} rv_snapshot_t;

static emu_result_t rv_create(const emu_cpu_config_t *cfg, const emu_bus_t *bus, uint32_t core, void **out) {
    if (!cfg || !bus || !out) return EMU_INVALID;
    emu_riscv_cpu_t *cpu = calloc(1, sizeof(*cpu));
    if (!cpu) return EMU_NOMEM;
    emu_result_t r = riscv_cpu_init(cpu, cfg, bus, core);
    if (r != EMU_OK) {
        free(cpu);
        return r;
    }
    *out = cpu;
    return EMU_OK;
}

static void rv_destroy(void *ptr) { free(ptr); }

static emu_result_t rv_reset(void *ptr, uint64_t entry) { return riscv_cpu_reset((emu_riscv_cpu_t *)ptr, entry); }

static emu_result_t rv_step(void *ptr, emu_execution_event_t *event) { return riscv_cpu_step((emu_riscv_cpu_t *)ptr, event); }

static emu_state_t rv_state(const void *ptr) {
    const emu_riscv_cpu_t *cpu = ptr;
    return cpu ? cpu->run_state : EMU_HALTED;
}

static uint64_t rv_pc(const void *ptr) {
    const emu_riscv_cpu_t *cpu = ptr;
    return cpu ? (uint64_t)cpu->pc : 0u;
}

static emu_result_t rv_interrupt(void *ptr, uint32_t source, int asserted) {
    return riscv_cpu_interrupt((emu_riscv_cpu_t *)ptr, source, asserted);
}

static uint32_t rv_reg_count(const void *ptr) {
    const emu_riscv_cpu_t *cpu = ptr;
    if (!cpu) return 0u;
    return (cpu->config.features & EMU_RISCV_FEATURE_F) ? 77u : 44u;
}

static emu_result_t rv_reg_info(const void *ptr, uint32_t reg, emu_register_info_t *out) {
    const emu_riscv_cpu_t *cpu = ptr;
    if (!cpu || !out || reg >= rv_reg_count(cpu)) return EMU_INVALID;
    if (reg < 32u) {
        *out = (emu_register_info_t){gpr_names[reg], 32u};
        return EMU_OK;
    }
    if (reg < 44u) {
        *out = sys_regs[reg - 32u];
        return EMU_OK;
    }
    if (reg < 76u) {
        *out = (emu_register_info_t){fpr_names[reg - 44u], 32u};
        return EMU_OK;
    }
    *out = (emu_register_info_t){"fcsr", 32u};
    return EMU_OK;
}

static emu_result_t rv_reg_read(const void *ptr, uint32_t reg, uint64_t *out) {
    const emu_riscv_cpu_t *cpu = ptr;
    if (!cpu || !out || reg >= rv_reg_count(cpu)) return EMU_INVALID;
    if (reg < 32u) {
        *out = reg == 0u ? 0u : cpu->x[reg];
        return EMU_OK;
    }
    switch (reg) {
        case 32u: *out = cpu->pc; return EMU_OK;
        case 33u: *out = cpu->mstatus; return EMU_OK;
        case 34u: *out = cpu->mie; return EMU_OK;
        case 35u: *out = cpu->mip; return EMU_OK;
        case 36u: *out = cpu->mtvec; return EMU_OK;
        case 37u: *out = cpu->mepc; return EMU_OK;
        case 38u: *out = cpu->mcause; return EMU_OK;
        case 39u: *out = cpu->mtval; return EMU_OK;
        case 40u: *out = cpu->mscratch; return EMU_OK;
        case 41u: *out = cpu->priv; return EMU_OK;
        case 42u: *out = cpu->mcycle; return EMU_OK;
        case 43u: *out = cpu->minstret; return EMU_OK;
        default: break;
    }
    if (reg < 76u) {
        *out = cpu->f[reg - 44u];
        return EMU_OK;
    }
    *out = cpu->fcsr;
    return EMU_OK;
}

static emu_result_t rv_reg_write(void *ptr, uint32_t reg, uint64_t val) {
    emu_riscv_cpu_t *cpu = ptr;
    if (!cpu || reg >= rv_reg_count(cpu)) return EMU_INVALID;
    if (reg < 32u) {
        if (reg != 0u) cpu->x[reg] = (uint32_t)val;
        return EMU_OK;
    }
    switch (reg) {
        case 32u: cpu->pc = (uint32_t)val & ((cpu->config.features & EMU_RISCV_FEATURE_C) ? ~1u : ~3u); return EMU_OK;
        case 33u: cpu->mstatus = (uint32_t)val; return EMU_OK;
        case 34u: cpu->mie = (uint32_t)val & (RV_MIE_MSIE | RV_MIE_MTIE | RV_MIE_MEIE); return EMU_OK;
        case 35u: cpu->mip = (uint32_t)val & (RV_MIE_MSIE | RV_MIE_MTIE | RV_MIE_MEIE); return EMU_OK;
        case 36u: cpu->mtvec = ((uint32_t)val & ~3u) | (((uint32_t)val & 3u) == 1u ? 1u : 0u); return EMU_OK;
        case 37u: cpu->mepc = (uint32_t)val & ((cpu->config.features & EMU_RISCV_FEATURE_C) ? ~1u : ~3u); return EMU_OK;
        case 38u: cpu->mcause = (uint32_t)val; return EMU_OK;
        case 39u: cpu->mtval = (uint32_t)val; return EMU_OK;
        case 40u: cpu->mscratch = (uint32_t)val; return EMU_OK;
        case 41u:
            if (val == RV_PRIV_M || ((cpu->config.features & EMU_RISCV_FEATURE_U) && val == RV_PRIV_U)) {
                cpu->priv = (uint32_t)val;
                return EMU_OK;
            }
            return EMU_INVALID;
        case 42u: cpu->mcycle = val; return EMU_OK;
        case 43u: cpu->minstret = val; return EMU_OK;
        default: break;
    }
    if (reg < 76u) {
        cpu->f[reg - 44u] = (uint32_t)val;
        return EMU_OK;
    }
    cpu->fcsr = (uint32_t)val & 0xFFu;
    return EMU_OK;
}

static emu_result_t rv_save(const void *ptr, void *buffer, size_t *size) {
    const emu_riscv_cpu_t *cpu = ptr;
    if (!cpu || !size) return EMU_INVALID;
    if (!buffer) {
        *size = sizeof(rv_snapshot_t);
        return EMU_OK;
    }
    if (*size != sizeof(rv_snapshot_t)) return EMU_INVALID;
    rv_snapshot_t snap;
    memset(&snap, 0, sizeof(snap));
    snap.magic = RV_SNAPSHOT_MAGIC;
    snap.version = RV_SNAPSHOT_VERSION;
    snap.model = cpu->config.model;
    snap.features = cpu->config.features;
    memcpy(snap.x, cpu->x, sizeof(snap.x));
    memcpy(snap.f, cpu->f, sizeof(snap.f));
    snap.pc = cpu->pc;
    snap.priv = cpu->priv;
    snap.run_state = (uint32_t)cpu->run_state;
    snap.mstatus = cpu->mstatus;
    snap.misa = cpu->misa;
    snap.mie = cpu->mie;
    snap.mip = cpu->mip;
    snap.mtvec = cpu->mtvec;
    snap.mcounteren = cpu->mcounteren;
    snap.menvcfg = cpu->menvcfg;
    snap.mcountinhibit = cpu->mcountinhibit;
    snap.mscratch = cpu->mscratch;
    snap.mepc = cpu->mepc;
    snap.mcause = cpu->mcause;
    snap.mtval = cpu->mtval;
    snap.fcsr = cpu->fcsr;
    snap.mcycle = cpu->mcycle;
    snap.minstret = cpu->minstret;
    memcpy(snap.pmpcfg, cpu->pmpcfg, sizeof(snap.pmpcfg));
    memcpy(snap.pmpaddr, cpu->pmpaddr, sizeof(snap.pmpaddr));
    snap.h3_pmpcfgm0 = cpu->h3_pmpcfgm0;
    snap.tselect = cpu->tselect;
    snap.tdata1 = cpu->tdata1;
    snap.tdata2 = cpu->tdata2;
    snap.dcsr = cpu->dcsr;
    snap.dpc = cpu->dpc;
    snap.dscratch0 = cpu->dscratch0;
    memcpy(snap.h3_meie, cpu->h3_meie, sizeof(snap.h3_meie));
    memcpy(snap.h3_meip, cpu->h3_meip, sizeof(snap.h3_meip));
    memcpy(snap.h3_meif, cpu->h3_meif, sizeof(snap.h3_meif));
    memcpy(snap.h3_meipr, cpu->h3_meipr, sizeof(snap.h3_meipr));
    snap.h3_meicontext = cpu->h3_meicontext;
    snap.h3_msleep = cpu->h3_msleep;
    snap.h3_dmdata0 = cpu->h3_dmdata0;
    snap.ext_irq_line = cpu->ext_irq_line;
    snap.h3_event_flag = cpu->h3_event_flag;
    snap.lr_valid = cpu->lr_valid;
    snap.lr_addr = cpu->lr_addr;
    snap.last_load_rd = cpu->last_load_rd;
    memcpy(buffer, &snap, sizeof(snap));
    return EMU_OK;
}

static emu_result_t rv_restore(void *ptr, const void *buffer, size_t size) {
    emu_riscv_cpu_t *cpu = ptr;
    if (!cpu || !buffer || size != sizeof(rv_snapshot_t)) return EMU_INVALID;
    rv_snapshot_t snap;
    memcpy(&snap, buffer, sizeof(snap));
    if (snap.magic != RV_SNAPSHOT_MAGIC || snap.version != RV_SNAPSHOT_VERSION || snap.model != cpu->config.model ||
        snap.features != cpu->config.features)
        return EMU_INVALID;
    memcpy(cpu->x, snap.x, sizeof(cpu->x));
    memcpy(cpu->f, snap.f, sizeof(cpu->f));
    cpu->pc = snap.pc;
    cpu->priv = snap.priv;
    cpu->run_state = (emu_state_t)snap.run_state;
    cpu->mstatus = snap.mstatus;
    cpu->misa = snap.misa;
    cpu->mie = snap.mie;
    cpu->mip = snap.mip;
    cpu->mtvec = snap.mtvec;
    cpu->mcounteren = snap.mcounteren;
    cpu->menvcfg = snap.menvcfg;
    cpu->mcountinhibit = snap.mcountinhibit;
    cpu->mscratch = snap.mscratch;
    cpu->mepc = snap.mepc;
    cpu->mcause = snap.mcause;
    cpu->mtval = snap.mtval;
    cpu->fcsr = snap.fcsr;
    cpu->mcycle = snap.mcycle;
    cpu->minstret = snap.minstret;
    memcpy(cpu->pmpcfg, snap.pmpcfg, sizeof(cpu->pmpcfg));
    memcpy(cpu->pmpaddr, snap.pmpaddr, sizeof(cpu->pmpaddr));
    cpu->h3_pmpcfgm0 = snap.h3_pmpcfgm0;
    cpu->tselect = snap.tselect;
    cpu->tdata1 = snap.tdata1;
    cpu->tdata2 = snap.tdata2;
    cpu->dcsr = snap.dcsr;
    cpu->dpc = snap.dpc;
    cpu->dscratch0 = snap.dscratch0;
    memcpy(cpu->h3_meie, snap.h3_meie, sizeof(cpu->h3_meie));
    memcpy(cpu->h3_meip, snap.h3_meip, sizeof(cpu->h3_meip));
    memcpy(cpu->h3_meif, snap.h3_meif, sizeof(cpu->h3_meif));
    memcpy(cpu->h3_meipr, snap.h3_meipr, sizeof(cpu->h3_meipr));
    cpu->h3_meicontext = snap.h3_meicontext;
    cpu->h3_msleep = snap.h3_msleep;
    cpu->h3_dmdata0 = snap.h3_dmdata0;
    cpu->ext_irq_line = snap.ext_irq_line;
    cpu->h3_event_flag = snap.h3_event_flag;
    cpu->lr_valid = snap.lr_valid;
    cpu->lr_addr = snap.lr_addr;
    cpu->last_load_rd = snap.last_load_rd;
    return EMU_OK;
}

static void rv_watch_enable(void *ptr, int enabled) {
    emu_riscv_cpu_t *cpu = ptr;
    if (cpu) cpu->watch_enabled = !!enabled;
}

static void rv_memory_written(void *ptr, uint64_t address, unsigned width) {
    riscv_cpu_memory_written((emu_riscv_cpu_t *)ptr, address, width);
}

static emu_result_t rv_decode_meta_cb(const void *ptr, const emu_bus_t *bus, uint64_t address, emu_insn_meta_t *out) {
    return riscv_decode_meta((const emu_riscv_cpu_t *)ptr, bus, address, out);
}

static const emu_cpu_backend_t riscv_backend = {
    .abi = EMU_BACKEND_ABI,
    .architecture = EMU_ARCH_RISCV,
    .capabilities = EMU_CAP_REGISTERS | EMU_CAP_SNAPSHOT | EMU_CAP_INTERRUPT | EMU_CAP_TRACE | EMU_CAP_BUS_WATCH | EMU_CAP_INSN_META,
    .create = rv_create,
    .destroy = rv_destroy,
    .reset = rv_reset,
    .step = rv_step,
    .state = rv_state,
    .pc = rv_pc,
    .interrupt = rv_interrupt,
    .register_count = rv_reg_count,
    .register_info = rv_reg_info,
    .register_read = rv_reg_read,
    .register_write = rv_reg_write,
    .save = rv_save,
    .restore = rv_restore,
    .watch_enable = rv_watch_enable,
    .memory_written = rv_memory_written,
    .decode_meta = rv_decode_meta_cb,
};

const emu_cpu_backend_t *emu_riscv_backend(void) { return &riscv_backend; }

int32_t emu_machine_add_riscv(emu_machine_t *m, uint32_t model, uint32_t features, uint32_t hz, uint32_t code_base, uint32_t code_size,
                              uint32_t data_base, uint32_t data_size, uint32_t entry) {
    emu_cpu_config_t config = {EMU_ARCH_RISCV, model, features, hz, code_base, data_base, code_size, data_size};
    uint32_t id = 0;
    emu_result_t r = emu_machine_add_cpu(m, emu_riscv_backend(), &config, entry, &id);
    return r == EMU_OK ? (int32_t)id : (int32_t)r;
}
