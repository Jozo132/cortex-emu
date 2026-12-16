/*
 * cortex-emu — Core implementation
 *
 * Create/destroy, configure, reset, step, run, memory access,
 * address translation, bit-band support.
 */

#include "cortex_emu_internal.h"
#include "emu_schedule.h"
#include "emu_machine_internal.h"
#include "mcu_support_matrix.h"
static int32_t debug_scope_value(const cortex_emu_t *e, uint32_t type, uint32_t index);
#include <stdlib.h>
#include <string.h>

typedef char cortex_emu_matrix_count_check[(CORTEX_EMU_MCU_MATRIX_COUNT == 12u) ? 1 : -1];
typedef char cortex_emu_mm32_flash_check[(CORTEX_EMU_MCU_MM32F0010_FLASH_SIZE == 16384u) ? 1 : -1];
typedef char cortex_emu_mm32_sram_check[(CORTEX_EMU_MCU_MM32F0010_SRAM_SIZE == 2048u) ? 1 : -1];
typedef char cortex_emu_air105_flash_check[(CORTEX_EMU_MCU_AIR105_FLASH_SIZE == 4194304u) ? 1 : -1];
typedef char cortex_emu_air105_sram_check[(CORTEX_EMU_MCU_AIR105_SRAM_SIZE == 655360u) ? 1 : -1];
typedef char cortex_emu_ra8m1_flash_check[(CORTEX_EMU_MCU_RA8M1_FLASH_SIZE == 2097152u) ? 1 : -1];

#if defined(__wasm__)
_Static_assert(sizeof(cortex_emu_profile_t) == 12 && sizeof(cortex_emu_profile_instance_t) == 16,
               "runtime profile staging layout must match the WASM wrapper");
__attribute__((import_module("env"), import_name("cortex_emu_custom_v1"))) extern uint32_t
emu_custom_host(cortex_emu_t *emu, uint32_t operation, uint32_t address, uint32_t width, uint32_t value);
#endif

static uint32_t custom_event(cortex_emu_t *emu, uint32_t operation, uint32_t address, uint32_t width, uint32_t value) {
    if (emu->custom_callback) return emu->custom_callback(emu, emu->custom_context, operation, address, width, value);
#if defined(__wasm__)
    return emu_custom_host(emu, operation, address, width, value);
#else
    return 0;
#endif
}

static int custom_mmio(const cortex_emu_t *emu, uint32_t address) {
    return emu->device_type == CORTEX_EMU_DEVICE_CUSTOM && address >= 0x40000000u && address < 0x60000000u;
}

int cortex_emu_profile_begin(cortex_emu_t *emu, uint32_t version) {
    if (!emu || version != CORTEX_EMU_PROFILE_VERSION ||
        (emu->device_type != CORTEX_EMU_DEVICE_GENERIC && emu->device_type != CORTEX_EMU_DEVICE_STM32F103))
        return -1;
    emu->profile_active = 1;
    emu->profile_count = 0;
    return 0;
}

int cortex_emu_profile_set_callback(cortex_emu_t *emu, cortex_emu_custom_callback_t callback, void *context) {
    if (!emu || !emu->profile_active) return -1;
    emu->custom_callback = callback;
    emu->custom_context = context;
    return 0;
}

int cortex_emu_profile_map(cortex_emu_t *emu, uint32_t base, uint32_t size, uint32_t operation, uint32_t handler) {
    if (!emu || !emu->profile_active || base < 0x40000000u || base >= 0x60000000u || !size || size > 0x60000000u - base ||
        operation > CORTEX_EMU_PROFILE_IRQ ||
        (operation == CORTEX_EMU_PROFILE_IRQ ? handler > 64u : handler > CORTEX_EMU_PROFILE_F103_ADC1) ||
        (operation != CORTEX_EMU_PROFILE_IRQ && handler == CORTEX_EMU_PROFILE_F103_ADC1 &&
         (emu->device_type != CORTEX_EMU_DEVICE_STM32F103 || base != 0x40012400u || size != 0x400u)) ||
        (operation >= CORTEX_EMU_CUSTOM_RESET && operation != CORTEX_EMU_PROFILE_IRQ && handler == CORTEX_EMU_PROFILE_LEGACY))
        return -1;
    uint32_t index = 0;
    for (; index < emu->profile_count; ++index) {
        uint32_t other_base = emu->profile_instances[index].base, other_size = emu->profile_instances[index].size;
        if (base == other_base && size == other_size) break;
        if (base < other_base + other_size && other_base < base + size) return -1;
    }
    if (index == emu->profile_count) {
        if (index == sizeof(emu->profile_instances) / sizeof(emu->profile_instances[0])) return -1;
        emu->profile_instances[index].base = base;
        emu->profile_instances[index].size = size;
        memset(emu->profile_instances[index].bindings, 0, sizeof(emu->profile_instances[index].bindings));
        ++emu->profile_count;
    }
    emu->profile_instances[index].bindings[operation] = (uint8_t)handler;
    return 0;
}

int cortex_emu_load_profile(cortex_emu_t *emu, const cortex_emu_profile_t *family, const cortex_emu_profile_t *device) {
    if (!emu || !family || family->version != CORTEX_EMU_PROFILE_VERSION || (device && device->version != CORTEX_EMU_PROFILE_VERSION))
        return -1;
    const cortex_emu_profile_t *layers[] = {family, device};
    uint8_t previous[sizeof(emu->profile_instances)];
    memcpy(previous, emu->profile_instances, sizeof(previous));
    uint32_t previous_active = emu->profile_active, previous_count = emu->profile_count;
    if (cortex_emu_profile_begin(emu, family->version)) return -1;
    for (unsigned layer = 0; layer < 2; ++layer) {
        const cortex_emu_profile_t *profile = layers[layer];
        if (!profile) continue;
        if (profile->count && !profile->instances) goto invalid;
        for (uint32_t index = 0; index < profile->count; ++index) {
            const cortex_emu_profile_instance_t *instance = &profile->instances[index];
            for (uint32_t op = 0; op <= CORTEX_EMU_PROFILE_IRQ; ++op) {
                int handler = instance->handlers[op];
                if (handler == -1) continue;
                if (cortex_emu_profile_map(emu, instance->base, instance->size, op, (uint32_t)handler)) goto invalid;
            }
        }
    }
    return 0;
invalid:
    memcpy(emu->profile_instances, previous, sizeof(previous));
    emu->profile_active = previous_active;
    emu->profile_count = previous_count;
    return -1;
}

int cortex_emu_load_device_profile(cortex_emu_t *emu) {
    if (!emu || emu->device_type != CORTEX_EMU_DEVICE_STM32F103) return -1;
#define F1_COMPAT(base)                                                                                                                    \
    {                                                                                                                                      \
        base, 0x400u, { CORTEX_EMU_PROFILE_LEGACY, CORTEX_EMU_PROFILE_LEGACY }                                                             \
    }
    static const cortex_emu_profile_instance_t defaults[] = {
        F1_COMPAT(0x40000000u),
        F1_COMPAT(0x40000400u),
        F1_COMPAT(0x40000800u),
        F1_COMPAT(0x40002c00u),
        F1_COMPAT(0x40003000u),
        F1_COMPAT(0x40004400u),
        F1_COMPAT(0x40004800u),
        F1_COMPAT(0x40005400u),
        F1_COMPAT(0x40007000u),
        F1_COMPAT(0x40010000u),
        F1_COMPAT(0x40010400u),
        F1_COMPAT(0x40010800u),
        F1_COMPAT(0x40010c00u),
        F1_COMPAT(0x40011000u),
        F1_COMPAT(0x40012800u),
        F1_COMPAT(0x40012c00u),
        F1_COMPAT(0x40013000u),
        F1_COMPAT(0x40013800u),
        F1_COMPAT(0x40020000u),
        F1_COMPAT(0x40021000u),
        F1_COMPAT(0x40022000u),
        F1_COMPAT(0x40023000u),
        {0x40012400u,
         0x400u,
         {CORTEX_EMU_PROFILE_F103_ADC1, CORTEX_EMU_PROFILE_F103_ADC1, CORTEX_EMU_PROFILE_F103_ADC1, CORTEX_EMU_PROFILE_F103_ADC1}},
    };
#undef F1_COMPAT
    static const cortex_emu_profile_t family = {CORTEX_EMU_PROFILE_VERSION, sizeof(defaults) / sizeof(defaults[0]), defaults};
    static const cortex_emu_profile_t device = {CORTEX_EMU_PROFILE_VERSION, 0, NULL};
    return cortex_emu_load_profile(emu, &family, &device);
}

int cortex_emu_profile_binding(const cortex_emu_t *emu, uint32_t address, uint32_t width, uint32_t operation) {
    if (!emu || !emu->profile_active || !width || operation > CORTEX_EMU_PROFILE_IRQ) return -1;
    for (uint32_t index = 0; index < emu->profile_count; ++index) {
        uint32_t base = emu->profile_instances[index].base, size = emu->profile_instances[index].size;
        if (address >= base && address - base < size && width <= size - (address - base))
            return emu->profile_instances[index].bindings[operation];
    }
    return -1;
}

int cortex_emu_profile_raise_irq(cortex_emu_t *emu, uint32_t base) {
    if (!emu || !emu->profile_active) return -1;
    for (uint32_t index = 0; index < emu->profile_count; ++index) {
        if (emu->profile_instances[index].base != base) continue;
        int route = emu->profile_instances[index].bindings[CORTEX_EMU_PROFILE_IRQ];
        if (!route || route > emu_irq_count(emu)) return -1;
        emu_set_pending_exception(emu, 15 + route);
        return 0;
    }
    return -1;
}

static int profile_access(cortex_emu_t *emu, uint32_t op, uint32_t address, uint32_t width, uint32_t *value) {
    if (!emu->profile_active || address < 0x40000000u || address >= 0x60000000u) return 0;
    if (address >= 0x42000000u && address < 0x44000000u && emu->core_type >= CORTEX_EMU_CORE_M3) return 0;
    int handler = cortex_emu_profile_binding(emu, address, width, op);
    if (handler == CORTEX_EMU_PROFILE_LEGACY) return 0;
    if (handler == CORTEX_EMU_PROFILE_HOST) {
        uint32_t result = custom_event(emu, op, address, width, *value);
        if (op == CORTEX_EMU_CUSTOM_READ) *value = result;
    } else if (handler == CORTEX_EMU_PROFILE_F103_ADC1 && !(address & 3u)) {
        if (op == CORTEX_EMU_CUSTOM_READ)
            *value = emu_adc_read(emu, address);
        else
            emu_adc_write(emu, address, *value);
    }
    return 1;
}

static void reset_primary_adc(cortex_emu_t *emu) {
    emu->adc_isr = 0;
    emu->adc_ier = 0;
    emu->adc_cr = 0;
    emu->adc_cfgr1 = 0;
    emu->adc_cfgr2 = 0;
    emu->adc_sequence_index = 0;
    emu->adc_conversion_cycles = 0;
    emu->adc_smpr = 0;
    emu->adc_chselr = 0;
    emu->adc_dr = 512;
    emu->adc_sqr1 = 0;
    emu->adc_sqr2 = 0;
    emu->adc_sqr3 = 0;
}

static void profile_event(cortex_emu_t *emu, uint32_t base, int handler, uint32_t operation, uint32_t cycles) {
    if (handler == CORTEX_EMU_PROFILE_HOST)
        custom_event(emu, operation, base, 0, cycles);
    else if (handler == CORTEX_EMU_PROFILE_F103_ADC1) {
        if (operation == CORTEX_EMU_CUSTOM_TICK)
            emu_adc_tick(emu, cycles);
        else
            reset_primary_adc(emu);
    }
}

void emu_profile_reset_instance(cortex_emu_t *emu, uint32_t base) {
    profile_event(emu, base, cortex_emu_profile_binding(emu, base, 1, CORTEX_EMU_CUSTOM_RESET), CORTEX_EMU_CUSTOM_RESET, 0);
}

static void profile_lifecycle(cortex_emu_t *emu, uint32_t operation, uint32_t cycles) {
    for (uint32_t index = 0; index < emu->profile_count; ++index) {
        profile_event(emu, emu->profile_instances[index].base, emu->profile_instances[index].bindings[operation], operation, cycles);
    }
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Lifecycle
 * ═══════════════════════════════════════════════════════════════════════ */

cortex_emu_t *cortex_emu_create(void) {
    cortex_emu_t *emu = (cortex_emu_t *)calloc(1, sizeof(cortex_emu_t) + CORTEX_EMU_MEM_SIZE);
    if (emu) {
        emu->flash_ptr = emu->mem + CORTEX_EMU_FLASH_OFFSET;
        emu->sram_ptr = emu->mem + CORTEX_EMU_SRAM_OFFSET;
    }
    return emu;
}

void cortex_emu_destroy(cortex_emu_t *emu) {
    if (emu) emu_machine_destroy(emu->production_machine);
    if (emu) free(emu->rp2350_core1);
    if (emu) free(emu->rp2350_hw);
    if (emu && emu->extended_memory) free(emu->extended_memory);
    free(emu);
}

void cortex_emu_set_stm32c0(cortex_emu_t *emu, uint32_t enabled) {
    if (enabled)
        cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_STM32C0);
    else if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0))
        cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_GENERIC);
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Configuration
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_configure(cortex_emu_t *emu, uint32_t core, uint32_t flash_base, uint32_t flash_size, uint32_t sram_base,
                          uint32_t sram_size, uint32_t clock_hz) {
    ++emu->production_generation;
    emu_machine_destroy(emu->production_machine);
    emu->production_machine = NULL;
    emu->production_core1_bound = 0;
    if (emu->profile_active) {
        emu->profile_active = emu->profile_count = 0;
        emu->custom_callback = NULL;
        emu->custom_context = NULL;
    }
    free(emu->rp2350_core1);
    emu->rp2350_core1 = NULL;
    free(emu->rp2350_hw);
    emu->rp2350_hw = NULL;
    if (emu->extended_memory) {
        free(emu->extended_memory);
        emu->extended_memory = NULL;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010 || emu->device_type == CORTEX_EMU_DEVICE_RP2350 ||
        (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && core != CORTEX_EMU_CORE_M3))
        emu->device_type = CORTEX_EMU_DEVICE_GENERIC;
    emu->core_type = core;
    emu->stop_on_unimplemented = 0;
    emu->execution_stop = CORTEX_EMU_STOP_NONE;
    emu->cpu_architecture = core == CORTEX_EMU_CORE_M0 || core == CORTEX_EMU_CORE_M0PLUS ? EMU_ARCH_V6M
                            : core == CORTEX_EMU_CORE_M3                                 ? EMU_ARCH_V7M
                            : core == CORTEX_EMU_CORE_M4 || core == CORTEX_EMU_CORE_M7   ? EMU_ARCH_V7EM
                            : core == CORTEX_EMU_CORE_M33                                ? EMU_ARCH_V8M_MAIN
                            : core == CORTEX_EMU_CORE_M55 || core == CORTEX_EMU_CORE_M85 ? EMU_ARCH_V81M_MAIN
                                                                                         : EMU_ARCH_UNKNOWN;
    emu->cpu_features = core == CORTEX_EMU_CORE_M4 || core == CORTEX_EMU_CORE_M7 || core == CORTEX_EMU_CORE_M33 ||
                                core == CORTEX_EMU_CORE_M55 || core == CORTEX_EMU_CORE_M85
                            ? EMU_FEATURE_DSP
                            : 0;
    if (core == CORTEX_EMU_CORE_M4 && emu->device_type == CORTEX_EMU_DEVICE_STM32F401) emu->cpu_features |= EMU_FEATURE_FPU;
    emu->external_irq_count = 0;
    emu->flash_base = flash_base;
    emu->flash_size = flash_size;
    emu->sram_base = sram_base;
    emu->sram_size = sram_size;
    emu->flash_ptr = emu->mem + CORTEX_EMU_FLASH_OFFSET;
    emu->sram_ptr = emu->mem + CORTEX_EMU_SRAM_OFFSET;
    uint32_t hz = clock_hz > 0 ? clock_hz : 48000000u;
    emu->systick_calib = hz / 1000;

    /* Initialize peripheral state to power-on defaults */
    emu_uart_reset(emu);
    emu_spi_reset(emu);
    emu_i2c_reset(emu);
    emu_iwdg_reset(emu);
    emu_wwdg_reset(emu);
    emu_exti_reset(emu);
    emu_syscfg_reset(emu);
    emu_pwr_reset(emu);
    emu_crc_reset(emu);

    /* Fill flash region with 0xFF (erased NOR flash state) */
    uint32_t initial_size = flash_size;
    if (initial_size > CORTEX_EMU_MEM_SIZE - CORTEX_EMU_FLASH_OFFSET) initial_size = CORTEX_EMU_MEM_SIZE - CORTEX_EMU_FLASH_OFFSET;
    memset(emu->mem + CORTEX_EMU_FLASH_OFFSET, 0xFF, initial_size);
}

int cortex_emu_configure_memory(cortex_emu_t *emu, uint32_t core, uint32_t flash_base, uint32_t flash_size, uint32_t sram_base,
                                uint32_t sram_size, uint32_t clock_hz) {
    if (!emu || core > CORTEX_EMU_CORE_M85 || !flash_size || !sram_size || flash_base >= 0x40000000u ||
        flash_size > 0x40000000u - flash_base || sram_base >= 0x40000000u || sram_size > 0x40000000u - sram_base ||
        (flash_base < sram_base + sram_size && sram_base < flash_base + flash_size))
        return -1;
    uint8_t *memory = (uint8_t *)calloc((size_t)flash_size + sram_size, 1);
    if (!memory) return -1;
    cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_GENERIC);
    cortex_emu_configure(emu, core, flash_base, 0, sram_base, sram_size, clock_hz);
    memset(memory, 0xff, flash_size);
    emu->flash_size = flash_size;
    emu->extended_memory = memory;
    emu->flash_ptr = memory;
    emu->sram_ptr = memory + flash_size;
    return 0;
}

int cortex_emu_configure_unimplemented_stop(cortex_emu_t *emu, uint32_t enabled) {
    if (!emu || enabled > 1u || emu->device_type == CORTEX_EMU_DEVICE_RP2350) return -1;
    emu->stop_on_unimplemented = enabled;
    return 0;
}

uint32_t cortex_emu_get_execution_stop(const cortex_emu_t *emu) { return emu ? emu->execution_stop : CORTEX_EMU_STOP_NONE; }
uint32_t cortex_emu_get_execution_stop_address(const cortex_emu_t *emu) { return emu ? emu->execution_stop_address : 0; }

int cortex_emu_configure_fpu(cortex_emu_t *emu, uint32_t enabled) {
    if (!emu || enabled > 1u ||
        (emu->core_type != CORTEX_EMU_CORE_M4 && emu->core_type != CORTEX_EMU_CORE_M7 && emu->core_type != CORTEX_EMU_CORE_M33 &&
         emu->core_type != CORTEX_EMU_CORE_M55 && emu->core_type != CORTEX_EMU_CORE_M85) ||
        emu->device_type == CORTEX_EMU_DEVICE_RP2350)
        return -1;
    if (enabled)
        emu->cpu_features |= EMU_FEATURE_FPU;
    else
        emu->cpu_features &= ~EMU_FEATURE_FPU;
    return 0;
}

int cortex_emu_configure_irq_count(cortex_emu_t *emu, uint32_t count) {
    if (!emu || !emu->extended_memory || !count || count > NVIC_IRQ_CAPACITY ||
        (emu->core_type <= CORTEX_EMU_CORE_M0PLUS && count > MAX_IRQ))
        return -1;
    emu->external_irq_count = count;
    return 0;
}

int cortex_emu_configure_rp2350(cortex_emu_t *emu, uint32_t flash_size) {
    if (flash_size < 8 || flash_size > (32u << 20) ||
        cortex_emu_configure_memory(emu, CORTEX_EMU_CORE_M3, 0x10000000u, flash_size, 0x20000000u, 520u << 10, 125000000u))
        return -1;
    emu->rp2350_hw = calloc(1, sizeof(*emu->rp2350_hw));
    if (!emu->rp2350_hw) return -1;
    emu->core_type = CORTEX_EMU_CORE_M33;
    emu->cpu_architecture = EMU_ARCH_V8M_MAIN;
    emu->cpu_features = EMU_FEATURE_DSP;
    emu->external_irq_count = 52;
    emu->device_type = CORTEX_EMU_DEVICE_RP2350;
    emu->rp2350_hw->rp2350_rom_loaded = 0;
    cortex_emu_set_rp2350_gpio_drive(emu, 0, 0);
    return 0;
}

void cortex_emu_set_rp2350_gpio_drive(cortex_emu_t *emu, uint32_t mask, uint32_t levels) {
    if (!emu || emu->device_type != CORTEX_EMU_DEVICE_RP2350) return;
    emu->rp2350_hw->rp2350_gpio_external_mask = mask & 0x3fffffffu;
    emu->rp2350_hw->rp2350_gpio_external_levels = levels & emu->rp2350_hw->rp2350_gpio_external_mask;
}

int cortex_emu_load_rp2350_rom(cortex_emu_t *emu, const uint8_t *image, uint32_t size) {
    if (!emu || emu->device_type != CORTEX_EMU_DEVICE_RP2350 || !image || size != sizeof(emu->rp2350_hw->rp2350_rom)) return -1;
    memcpy(emu->rp2350_hw->rp2350_rom, image, size);
    emu->rp2350_hw->rp2350_rom_loaded = 1;
    return 0;
}

uint32_t cortex_emu_get_rp2350_stop(const cortex_emu_t *emu, uint32_t field) { return emu && field < 4 ? emu->rp2350_stop[field] : 0; }

int cortex_emu_start_rp2350_core1(cortex_emu_t *emu, uint32_t rom_thumb_entry) {
    if (!emu || emu->device_type != CORTEX_EMU_DEVICE_RP2350 || emu->rp2350_owner || !emu->rp2350_hw->rp2350_rom_loaded ||
        !(rom_thumb_entry & 1u) || rom_thumb_entry >= sizeof(emu->rp2350_hw->rp2350_rom))
        return -1;
    cortex_emu_t *core = emu->rp2350_core1;
    if (!core) {
        core = cortex_emu_create();
        if (!core) return -1;
        emu->rp2350_core1 = core;
    } else
        memset(core, 0, sizeof(*core) + CORTEX_EMU_MEM_SIZE);
    core->rp2350_owner = emu;
    core->rp2350_hw = emu->rp2350_hw;
    core->device_type = emu->device_type;
    core->core_type = emu->core_type;
    core->cpu_architecture = emu->cpu_architecture;
    core->cpu_features = emu->cpu_features;
    core->extended_memory = emu->extended_memory;
    core->flash_ptr = emu->flash_ptr;
    core->sram_ptr = emu->sram_ptr;
    core->sram_base = emu->sram_base;
    core->sram_size = emu->sram_size;
    core->flash_base = emu->flash_base;
    core->flash_size = emu->flash_size;
    core->external_irq_count = emu->external_irq_count;
    core->systick_calib = emu->systick_calib;
    core->total_cycles = emu->rp2350_time;
    core->scb_ccr = 0x200u;
    core->regs[14] = UINT32_MAX;
    core->regs[15] = rom_thumb_entry & ~1u;
    core->xpsr = 0x01000000u;
    emu->rp2350_core1_entry = rom_thumb_entry;
    emu->production_dirty = 1;
    return 0;
}

uint32_t cortex_emu_get_rp2350_core_reg(const cortex_emu_t *emu, uint32_t core, uint32_t reg) {
    if (!emu || core > 1 || emu->device_type != CORTEX_EMU_DEVICE_RP2350) return 0;
    const cortex_emu_t *cpu = core ? emu->rp2350_core1 : emu;
    return cpu ? cortex_emu_get_reg(cpu, reg) : 0;
}

double cortex_emu_get_rp2350_time(const cortex_emu_t *emu) { return emu ? (double)emu->rp2350_time : 0; }
void cortex_emu_set_rp2350_run_control(cortex_emu_t *emu, uint32_t flags) {
    if (emu && emu->device_type == CORTEX_EMU_DEVICE_RP2350) emu->rp2350_hw->rp2350_run_control = flags & 31u;
}

uint32_t cortex_emu_get_rp2350_next_core(const cortex_emu_t *emu) {
    if (!emu) return 0;
    emu_schedule_slot_t slots[2] = {{emu->total_cycles, 1},
                                    {emu->rp2350_core1 ? emu->rp2350_core1->total_cycles : 0, emu->rp2350_core1 && !emu->rp2350_core1_off}};
    return emu_schedule_next(slots, sizeof(slots[0]), 2) == 1;
}

static void rp2350_pio_reset(rp2350_pio_t *pio) {
    memset(pio, 0, sizeof(*pio));
    for (unsigned index = 0; index < 4; ++index) {
        pio->sm[index].clkdiv = 0x10000u;
        pio->sm[index].execctrl = 0x1f000u;
        pio->sm[index].shiftctrl = 0xc0000u;
        pio->sm[index].pinctrl = 0x14000000u;
    }
}

static void rp2350_dma_reset(cortex_emu_t *emu) {
    memset(emu->rp2350_hw->rp2350_dma_channel, 0, sizeof(emu->rp2350_hw->rp2350_dma_channel));
    memset(emu->rp2350_hw->rp2350_dma_inte, 0, sizeof(emu->rp2350_hw->rp2350_dma_inte));
    emu->rp2350_hw->rp2350_dma_busy = emu->rp2350_hw->rp2350_dma_intr = 0;
}

double cortex_emu_get_rp2350_instructions(const cortex_emu_t *emu, uint32_t core) {
    const cortex_emu_t *cpu = emu && core == 1 ? emu->rp2350_core1 : emu;
    return cpu && core < 2 ? (double)cpu->rp2350_instructions : 0;
}

static uint8_t *extended_ptr(cortex_emu_t *emu, uint32_t addr, uint32_t width, int write) {
    if (emu->rp2350_owner) emu = emu->rp2350_owner;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && emu->rp2350_hw->rp2350_rom_loaded && !write &&
        addr < sizeof(emu->rp2350_hw->rp2350_rom) && width <= sizeof(emu->rp2350_hw->rp2350_rom) - addr)
        return emu->rp2350_hw->rp2350_rom + addr;
    uint32_t offset = addr - emu->sram_base;
    if (offset < emu->sram_size && width <= emu->sram_size - offset) return emu->extended_memory + emu->flash_size + offset;
    offset = addr - emu->flash_base;
    if (!write && offset < emu->flash_size && width <= emu->flash_size - offset) return emu->extended_memory + offset;
    return NULL;
}

static int rp2350_rom_contains(const cortex_emu_t *emu, uint32_t addr, uint32_t width) {
    if (emu->rp2350_owner) emu = emu->rp2350_owner;
    return emu->device_type == CORTEX_EMU_DEVICE_RP2350 && emu->rp2350_hw->rp2350_rom_loaded && addr < sizeof(emu->rp2350_hw->rp2350_rom) &&
           width <= sizeof(emu->rp2350_hw->rp2350_rom) - addr;
}

static uint8_t *rp2350_usb_ram(cortex_emu_t *emu, uint32_t addr, uint32_t width) {
    if (emu->rp2350_owner) emu = emu->rp2350_owner;
    uint32_t offset = addr - 0x50100000u;
    if (emu->device_type != CORTEX_EMU_DEVICE_RP2350 || (emu->rp2350_hw->rp2350_reset & (1u << 28)) ||
        offset >= sizeof(emu->rp2350_hw->rp2350_usb_dpram) || width > sizeof(emu->rp2350_hw->rp2350_usb_dpram) - offset)
        return NULL;
    return emu->rp2350_hw->rp2350_usb_dpram + offset;
}
static emu_result_t rp2350_sio_compat(cortex_emu_t *emu, uint32_t core, emu_access_t op, uint32_t addr, uint64_t *value) {
    if (emu->production_machine) return emu_machine_access(emu->production_machine, core, op, addr, 4, value);
    return rp2350_sio_access(emu->rp2350_hw, core, op, addr, 4, value);
}

static void rp2350_usb_reset(cortex_emu_t *emu) {
    memset(emu->rp2350_hw->rp2350_usb_regs, 0, sizeof(emu->rp2350_hw->rp2350_usb_regs));
    emu->rp2350_hw->rp2350_usb_regs[0x40 / 4] = 4;
    emu->rp2350_hw->rp2350_usb_regs[0x74 / 4] = 1;
    emu->rp2350_hw->rp2350_sie_ctrl = 0x8000u;
    emu->rp2350_hw->rp2350_usb_frame_phase = 0;
    emu->rp2350_hw->rp2350_usb_sof_pending = 0;
}

static uint32_t rp2350_usb_interrupts(const cortex_emu_t *emu) {
    uint32_t status = emu->rp2350_hw->rp2350_usb_regs[0x50 / 4];
    return (status & 0x80000u ? 0x1000u : 0) | (status & 0x20000u ? 0x10000u : 0) |
           (emu->rp2350_hw->rp2350_usb_regs[0x58 / 4] ? 0x10u : 0) | (emu->rp2350_hw->rp2350_usb_sof_pending ? 0x20000u : 0);
}

static uint32_t rp2350_usb_masked_interrupts(const cortex_emu_t *emu) {
    return (rp2350_usb_interrupts(emu) & emu->rp2350_hw->rp2350_usb_regs[0x90 / 4]) | emu->rp2350_hw->rp2350_usb_regs[0x94 / 4];
}

int cortex_emu_rp2350_usb_bus_reset(cortex_emu_t *emu) {
    if (!emu || emu->device_type != CORTEX_EMU_DEVICE_RP2350 || emu->rp2350_owner || (emu->rp2350_hw->rp2350_reset & (1u << 28)) ||
        !(emu->rp2350_hw->rp2350_usb_regs[0x40 / 4] & 1u) || !(emu->rp2350_hw->rp2350_sie_ctrl & 0x10000u))
        return -1;
    emu->rp2350_hw->rp2350_usb_regs[0x50 / 4] = 0x90000u;
    emu->rp2350_hw->rp2350_usb_regs[0x58 / 4] = 0;
    emu->rp2350_hw->rp2350_usb_regs[0x48 / 4] = 0;
    emu->rp2350_hw->rp2350_usb_frame_phase = 0;
    emu->rp2350_hw->rp2350_usb_sof_pending = 0;
    return 0;
}

static int rp2350_usb_addressed(const cortex_emu_t *emu, uint32_t address) {
    return emu && emu->device_type == CORTEX_EMU_DEVICE_RP2350 && !emu->rp2350_owner && !(emu->rp2350_hw->rp2350_reset & (1u << 28)) &&
           (emu->rp2350_hw->rp2350_usb_regs[0x40 / 4] & 1u) && (emu->rp2350_hw->rp2350_sie_ctrl & 0x10000u) &&
           (emu->rp2350_hw->rp2350_usb_regs[0x50 / 4] & 0x10000u) && emu->rp2350_hw->rp2350_usb_regs[0] == address;
}

int cortex_emu_rp2350_usb_setup(cortex_emu_t *emu, uint32_t address, const uint8_t setup[8]) {
    if (!setup || !rp2350_usb_addressed(emu, address)) return -2;
    if (emu->rp2350_hw->rp2350_usb_regs[0x50 / 4] & 0xa0000u) return -1;
    memcpy(emu->rp2350_hw->rp2350_usb_dpram, setup, 8);
    emu->rp2350_hw->rp2350_usb_regs[0x68 / 4] = 0;
    emu->rp2350_hw->rp2350_usb_regs[0x50 / 4] |= 0x20000u;
    return 0;
}

int cortex_emu_rp2350_usb_packet(cortex_emu_t *emu, uint32_t address, uint32_t endpoint, uint8_t *data, uint32_t size) {
    if (!rp2350_usb_addressed(emu, address) || (endpoint & ~0x8fu) || (!data && size)) return -2;
    int in = (endpoint & 0x80u) != 0;
    uint32_t number = endpoint & 15u;
    uint32_t index = 2u * number + !in;
    uint32_t bit = 1u << index;
    if ((emu->rp2350_hw->rp2350_usb_regs[0x58 / 4] | emu->rp2350_hw->rp2350_usb_regs[0x60 / 4]) & bit) return -1;
    uint8_t *ram = emu->rp2350_hw->rp2350_usb_dpram;
    uint32_t control = number ? mem_load32(ram, index * 4u) : 0x80000100u;
    if (!(control & 0x80000000u)) return -1;
    uint32_t buffer = 0x80u + index * 4u;
    uint16_t status = mem_load16(ram, buffer);
    if (status & 0x800u) return -3;
    unsigned bank = 0;
    if (!(status & 0x400u) && (control & 0x40000000u)) {
        bank = 1;
        status = mem_load16(ram, buffer + 2);
    }
    if (!(status & 0x400u) || (!!(status & 0x8000u) != in)) return -1;
    uint32_t offset = (control & 0xffc0u) + bank * 64u;
    uint32_t length = status & 0x3ffu;
    if (offset >= sizeof(emu->rp2350_hw->rp2350_usb_dpram) || length > sizeof(emu->rp2350_hw->rp2350_usb_dpram) - offset || length > 64u ||
        (in ? length > size : size > length))
        return -2;
    if (in) {
        if (length) memcpy(data, ram + offset, length);
        status &= ~0x8400u;
    } else {
        length = size;
        if (length) memcpy(ram + offset, data, length);
        status = (status & ~0x7ffu) | 0x8000u | length;
    }
    mem_store16(ram, buffer + bank * 2u, status);
    if (!(control & 0x40000000u) || bank || length < 64u || !(mem_load16(ram, buffer + 2) & 0x400u))
        emu->rp2350_hw->rp2350_usb_regs[0x58 / 4] |= bit;
    return (int)length;
}

void cortex_emu_load_flash(cortex_emu_t *emu, uint32_t offset, uint32_t value) {
    if (emu->extended_memory) {
        if (offset < emu->flash_size && 4u <= emu->flash_size - offset) mem_store32(emu->extended_memory, offset, value);
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (emu->flash_size < 4u || offset > emu->flash_size - 4u) return;
        uint32_t addr = CORTEX_EMU_FLASH_OFFSET + offset;
        if (addr < (uint32_t)CORTEX_EMU_MEM_SIZE - 3) mem_store32(emu->mem, addr, value);
        return;
    }

    uint32_t addr = CORTEX_EMU_FLASH_OFFSET + offset;
    if (addr < (uint32_t)CORTEX_EMU_MEM_SIZE - 3) mem_store32(emu->mem, addr, value);
}

static uint32_t image_u32(const uint8_t *bytes) {
    return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8) | ((uint32_t)bytes[2] << 16) | ((uint32_t)bytes[3] << 24);
}

static uint32_t image_u16(const uint8_t *bytes) { return (uint32_t)bytes[0] | ((uint32_t)bytes[1] << 8); }

static int image_range(uint32_t start, uint32_t length, uint32_t base, uint32_t capacity) {
    return start >= base && start - base <= capacity && length <= capacity - (start - base);
}

int cortex_emu_load_elf_flash(cortex_emu_t *emu, const uint8_t *image, uint32_t size) {
    if (!emu || !emu->extended_memory || !image || size < 52 || image_u32(image) != 0x464c457fu || image[4] != 1 || image[5] != 1 ||
        image[6] != 1 || image_u16(image + 16) != 2 || image_u16(image + 18) != 40 || image_u32(image + 20) != 1 ||
        image_u16(image + 40) != 52 || image_u16(image + 42) != 32)
        return -1;

    uint32_t table = image_u32(image + 28);
    uint32_t headers = image_u16(image + 44);
    if (table < 52 || !image_range(table, headers * 32, 0, size)) return -1;

    uint32_t flash_end = emu->flash_base;
    for (uint32_t index = 0; index < headers; index++) {
        const uint8_t *header = image + table + index * 32;
        uint32_t length = image_u32(header + 16);
        if (image_u32(header) != 1 || !length) continue;
        uint32_t address = image_u32(header + 12);
        if (address < flash_end || !image_range(address, length, emu->flash_base, emu->flash_size) || length > image_u32(header + 20) ||
            !image_range(image_u32(header + 4), length, 0, size))
            return -1;
        flash_end = address + length;
    }
    if (flash_end == emu->flash_base) return -1;

    for (uint32_t index = 0; index < headers; index++) {
        const uint8_t *header = image + table + index * 32;
        uint32_t length = image_u32(header + 16);
        if (image_u32(header) != 1 || !length) continue;
        memcpy(emu->extended_memory + (image_u32(header + 12) - emu->flash_base), image + image_u32(header + 4), length);
    }
    return 0;
}

int cortex_emu_load_uf2_flash(cortex_emu_t *emu, const uint8_t *image, uint32_t size, uint32_t family_id) {
    if (!emu || !emu->extended_memory || !image || !size || size % 512) return -1;

    uint32_t blocks = size / 512;
    uint32_t flash_end = emu->flash_base;
    for (uint32_t index = 0; index < blocks; index++) {
        const uint8_t *block = image + index * 512;
        uint32_t address = image_u32(block + 12);
        uint32_t length = image_u32(block + 16);
        if (image_u32(block) != 0x0a324655u || image_u32(block + 4) != 0x9e5d5157u || image_u32(block + 8) != 0x2000u ||
            image_u32(block + 20) != index || image_u32(block + 24) != blocks || image_u32(block + 28) != family_id ||
            image_u32(block + 508) != 0x0ab16f30u || !length || length > 476 || address < flash_end ||
            !image_range(address, length, emu->flash_base, emu->flash_size))
            return -1;
        flash_end = address + length;
    }

    for (uint32_t index = 0; index < blocks; index++) {
        const uint8_t *block = image + index * 512;
        memcpy(emu->extended_memory + (image_u32(block + 12) - emu->flash_base), block + 32, image_u32(block + 16));
    }
    return 0;
}

int cortex_emu_set_device(cortex_emu_t *emu, uint32_t device) {
    if (!emu || device > CORTEX_EMU_DEVICE_RA8M1 || device == CORTEX_EMU_DEVICE_RP2350) return -1;
    int extended_allowed =
        device == CORTEX_EMU_DEVICE_GENERIC || (device >= CORTEX_EMU_DEVICE_STM32H743 && device <= CORTEX_EMU_DEVICE_RA8M1);
    if (emu->extended_memory && !extended_allowed) return -1;
    if (device == CORTEX_EMU_DEVICE_CUSTOM && emu->core_type > CORTEX_EMU_CORE_M85) return -1;
#if !defined(__wasm__)
    if (device == CORTEX_EMU_DEVICE_CUSTOM && !emu->custom_callback) return -1;
#endif
    if (device == CORTEX_EMU_DEVICE_STM32F103 && emu->core_type != CORTEX_EMU_CORE_M3) return -1;
    if ((device == CORTEX_EMU_DEVICE_STM32H743 || device == CORTEX_EMU_DEVICE_STM32H723) && emu->core_type != CORTEX_EMU_CORE_M7) return -1;
    if ((device == CORTEX_EMU_DEVICE_STM32G431 || device == CORTEX_EMU_DEVICE_STM32WB55 || device == CORTEX_EMU_DEVICE_AIR105) &&
        emu->core_type != CORTEX_EMU_CORE_M4)
        return -1;
    if (device == CORTEX_EMU_DEVICE_STM32N657 && emu->core_type != CORTEX_EMU_CORE_M55) return -1;
    if (device == CORTEX_EMU_DEVICE_RA8M1 && emu->core_type != CORTEX_EMU_CORE_M85) return -1;
    if (device == CORTEX_EMU_DEVICE_MM32F0010 && (emu->core_type != CORTEX_EMU_CORE_M0 || emu->flash_size != 16384 ||
                                                  emu->sram_size != 2048 || emu->flash_base != 0x08000000 || emu->sram_base != 0x20000000))
        return -1;
    uint32_t previous_device = emu->device_type;
    emu->profile_active = emu->profile_count = 0;
    emu->device_type = device;
    if (previous_device == CORTEX_EMU_DEVICE_STM32F401 && device != previous_device) emu->cpu_features &= ~EMU_FEATURE_FPU;
    if ((device == CORTEX_EMU_DEVICE_STM32F401 || device == CORTEX_EMU_DEVICE_STM32G431 || device == CORTEX_EMU_DEVICE_STM32WB55 ||
         device == CORTEX_EMU_DEVICE_AIR105) &&
        emu->core_type == CORTEX_EMU_CORE_M4)
        emu->cpu_features |= EMU_FEATURE_FPU;
    if ((device == CORTEX_EMU_DEVICE_STM32H743 || device == CORTEX_EMU_DEVICE_STM32H723) && emu->core_type == CORTEX_EMU_CORE_M7)
        emu->cpu_features |= EMU_FEATURE_FPU;
    if ((device == CORTEX_EMU_DEVICE_STM32N657 && emu->core_type == CORTEX_EMU_CORE_M55) ||
        (device == CORTEX_EMU_DEVICE_RA8M1 && emu->core_type == CORTEX_EMU_CORE_M85))
        emu->cpu_features |= EMU_FEATURE_FPU;
    if (device != CORTEX_EMU_DEVICE_CUSTOM) {
        emu->custom_callback = NULL;
        emu->custom_context = NULL;
    }
    if (device == CORTEX_EMU_DEVICE_STM32C0 && previous_device != device) {
        for (int channel = 0; channel < ADC_CHANNELS; channel++) emu->adc_channel_values[channel] = 512;
        emu->flash_optr = 0xAAu;
        emu->flash_optr_nvm = 0xFFFFFEAAu;
        emu->flash_rdp_committed = 0xAAu;
        emu->flash_wrp1ar = 0xFFu;
        emu->flash_wrp1ar_nvm = 0x0000000Fu;
        emu->flash_wrp1br = 0xFFu;
        emu->flash_wrp1br_nvm = 0x0000000Fu;
        emu_flash_reset(emu);
    }
    if (device == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->clock_hsi_hz = 48000000u;
        emu->clock_hse_hz = 8000000u;
    }
    return 0;
}

int cortex_emu_set_custom_device(cortex_emu_t *emu, uint32_t version, cortex_emu_custom_callback_t callback, void *context) {
    if (!emu || version != CORTEX_EMU_CUSTOM_ABI_VERSION || !callback || emu->core_type > CORTEX_EMU_CORE_M85) return -1;
    emu->custom_callback = callback;
    emu->custom_context = context;
    return cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_CUSTOM);
}

uint32_t cortex_emu_get_device(const cortex_emu_t *emu) { return emu->device_type; }

uint32_t cortex_emu_get_unhandled_peripheral(const cortex_emu_t *emu) { return emu->unhandled_peripheral; }

/* ═══════════════════════════════════════════════════════════════════════
 *  Reset
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_reset(cortex_emu_t *emu) {
    ++emu->production_generation;
    emu_machine_destroy(emu->production_machine);
    emu->production_machine = NULL;
    emu->production_core1_bound = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->reset_count++;

        for (int i = 0; i < REG_COUNT; i++) emu->regs[i] = 0;
        emu->xpsr = 0;
        emu->primask = 0;
        emu->control = 0;
        emu->basepri = 0;
        emu->faultmask = 0;
        emu->it_state = 0;
        emu->halted = 0;
        emu->sleeping = 0;
        emu->lockup = 0;
        emu->active_exception = 0;
        emu->total_cycles = 0;

        emu->nvic_enabled = 0;
        emu->nvic_pending = 0;
        emu->nvic_iabr = 0;
        for (int i = 0; i < 8; i++) emu->nvic_ipr[i] = 0;
        emu->scb_shpr2 = 0;
        emu->scb_shpr3 = 0;

        emu->systick_ctrl = 0;
        emu->systick_load = 0;
        emu->systick_val = 0;
        emu->dma_isr = 0;
        for (int i = 0; i < DMA_CHANNEL_CAPACITY; i++) {
            emu->dma_ccr[i] = 0;
            emu->dma_cndtr[i] = 0;
            emu->dma_cpar[i] = 0;
            emu->dma_cmar[i] = 0;
        }

        for (int i = 0; i < GPIO_PORTS; i++) {
            emu->gpio_idr[i] = 0;
            emu->gpio_odr[i] = 0;
            emu->gpio_moder[i] = 0;
            emu->gpio_crl[i] = 0x44444444u;
            emu->gpio_crh[i] = 0x44444444u;
            emu->gpio_ospeedr[i] = 0;
            emu->gpio_pupdr[i] = 0;
            emu->gpio_otyper[i] = 0;
            emu->gpio_lckr[i] = 0;
            emu->gpio_f1_lock_phase[i] = 0;
            emu->gpio_afrl[i] = 0;
            emu->gpio_afrh[i] = 0;
        }

        emu->rcc_cr = 0x00000103u;
        emu->rcc_cfgr = 0;
        emu->rcc_cir = 0;
        emu->rcc_apb2rstr = 0;
        emu->rcc_apb1rstr = 0;
        emu->rcc_ahbenr = 0x14u;
        emu->rcc_apb2enr = 0;
        emu->rcc_apb1enr = 0;
        emu->rcc_csr = 0x08000000u;
        emu->rcc_ahbrstr = 0;

        emu->adc_isr = 0;
        emu->adc_ier = 0;
        emu->adc_cr = 0;
        emu->adc_cfgr1 = 0;
        emu->adc_smpr = 0;
        emu->adc_chselr = 0;
        emu->adc_legacy_layout = 0;
        emu->adc_dr = 512;
        emu->adc_sqr1 = 0;
        emu->adc_sqr3 = 0;
        emu->adc_sequence_index = 0;
        emu->adc_conversion_cycles = 0;
        emu->adc_sample_value = 0;
        emu->adc_sample_channel = 0;
        emu->adc_trigger_level = 0;
        for (int i = 0; i < ADC_CHANNELS; i++) emu->adc_channel_values[i] = 512;
        for (int i = 0; i < 9; i++) emu->adc_channel_results[i] = 0;
        emu->adc_clock_remainder = 0;
        emu_clock_update(emu);

        emu_flash_reset(emu);
        emu_timer_reset(emu);
        emu_uart_reset(emu);
        emu_spi_reset(emu);
        emu_i2c_reset(emu);
        emu_iwdg_reset(emu);
        emu_wwdg_reset(emu);
        emu_exti_reset(emu);
        emu_syscfg_reset(emu);
        emu_pwr_reset(emu);
        emu_crc_reset(emu);

        emu->breakpoint_count = 0;
        emu->breakpoint_hit = 0;
        emu->watch_enabled = 0;
        emu->watch_triggered = 0;

        memset(emu->pc_trace, 0, sizeof(emu->pc_trace));
        memset(emu->reg_trace_data, 0, sizeof(emu->reg_trace_data));
        emu->pc_trace_idx = 0;

        memset(emu->shadow_stack_pc, 0, sizeof(emu->shadow_stack_pc));
        memset(emu->shadow_stack_sp, 0, sizeof(emu->shadow_stack_sp));
        emu->shadow_stack_idx = 0;
        emu->shadow_stack_count = 0;
        emu->hard_fault_code = 0;

        /* Read initial SP and PC from vector table */
        emu->regs[13] = cortex_emu_read32(emu, emu->flash_base);
        emu->msp = emu->regs[13];
        emu->stack_top = emu->regs[13];
        emu->stack_low_water = emu->regs[13];
        emu->regs[15] = cortex_emu_read32(emu, emu->flash_base + 4) & ~(uint32_t)1;
        emu->xpsr = 0x01000000u;
        return;
    }

    emu->reset_count++;

    emu->exception_return_penalty = 0;
    for (int i = 0; i < REG_COUNT; i++) emu->regs[i] = 0;
    emu->xpsr = 0;
    emu->primask = 0;
    emu->control = 0;
    emu->basepri = 0;
    emu->faultmask = 0;
    emu->psp = 0;
    emu->msplim = 0;
    emu->psplim = 0;
    emu->it_state = 0;
    emu->halted = 0;
    emu->execution_stop = CORTEX_EMU_STOP_NONE;
    emu->execution_stop_address = 0;
    emu->sleeping = 0;
    emu->lockup = 0;
    emu->in_cpu_exec = 0;
    emu->pending_bus_fault = 0;
    emu->pending_bus_fault_addr = 0;
    emu->pending_mem_fault = 0;
    emu->pending_mem_fault_addr = 0;
    emu->unhandled_peripheral = 0;
    emu->active_exception = 0;
    emu->total_cycles = 0;
    emu->dwt_control = 0;
    emu->dwt_cycles = 0;
    emu->debug_control = 0;
    emu->dwt_anchor = 0;

    emu->nvic_enabled = 0;
    memset(emu->nvic_enabled_ext, 0, sizeof(emu->nvic_enabled_ext));
    emu->nvic_pending = 0;
    memset(emu->nvic_pending_ext, 0, sizeof(emu->nvic_pending_ext));
    emu->nvic_iabr = 0;
    emu->systick_pending = 0;
    emu->pendsv_pending = 0;
    for (int i = 0; i < NVIC_IRQ_CAPACITY / 4; i++) emu->nvic_ipr[i] = 0;
    emu->scb_shpr1 = 0;
    emu->scb_shpr2 = 0;
    emu->scb_shpr3 = 0;
    emu->scb_shcsr = 0;
    emu->scb_cfsr = 0;
    emu->scb_hfsr = 0;
    emu->scb_mmfar = 0;
    emu->scb_bfar = 0;
    emu->scb_ccr = 0x200u;
    emu->mpu_ctrl = 0;
    emu->mpu_rnr = 0;
    memset(emu->mpu_rbar, 0, sizeof(emu->mpu_rbar));
    memset(emu->mpu_rasr, 0, sizeof(emu->mpu_rasr));
    emu->fpu_cpacr = 0;
    emu->fpu_fpccr = 0xc0000000u;
    emu->fpu_fpscr = 0;
    memset(emu->fpu_registers, 0, sizeof(emu->fpu_registers));
    emu->scb_vtor = emu->extended_memory ? emu->flash_base : 0;

    emu->systick_ctrl = 0;
    emu->systick_load = 0;
    emu->systick_val = 0;
    emu->systick_clock_phase = 0;
    emu->instruction_bus_cycles = 0;
    emu->apb_write_free_cycle = 0;
    emu->apb_dma_free_cycle = 0;
    emu->sram_dma_start_cycle = 0;
    emu->sram_dma_free_cycle = 0;
    emu->dma_bus_free_cycle = 0;
    emu->dma_isr = 0;
    memset(emu->dmamux_ccr, 0, sizeof emu->dmamux_ccr);
    for (int i = 0; i < DMA_CHANNEL_CAPACITY; i++) {
        emu->dma_ccr[i] = 0;
        emu->dma_cndtr[i] = 0;
        emu->dma_cpar[i] = 0;
        emu->dma_cmar[i] = 0;
        emu->dma_initial_count[i] = 0;
        emu->dma_progress[i] = 0;
        emu->dma_next_cycle[i] = 0;
    }
    emu->dma_stream_status = 0;
    emu->dma_stream_control = 0;
    emu->dma_stream_count = 0;
    emu->dma_stream_initial_count = 0;
    emu->dma_stream_source = 0;
    emu->dma_stream_destination = 0;
    emu->dma_stream_fifo = 1;

    for (int i = 0; i < GPIO_PORTS; i++) {
        if (emu->device_type != CORTEX_EMU_DEVICE_STM32C0) emu->gpio_idr[i] = 0;
        emu->gpio_odr[i] = 0;
        emu->gpio_moder[i] = 0;
        emu->gpio_crl[i] = 0x44444444u;
        emu->gpio_crh[i] = 0x44444444u;
        emu->gpio_ospeedr[i] = 0;
        emu->gpio_pupdr[i] = 0;
        emu->gpio_otyper[i] = 0;
        emu->gpio_lckr[i] = 0;
        emu->gpio_f1_lock_phase[i] = 0;
        emu->gpio_afrl[i] = 0;
        emu->gpio_afrh[i] = 0;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) {
        emu->gpio_moder[0] = 0xa8000000u;
        emu->gpio_ospeedr[0] = 0x0c000000u;
        emu->gpio_pupdr[0] = 0x64000000u;
        emu->gpio_moder[1] = 0x280u;
        emu->gpio_ospeedr[1] = 0xc0u;
        emu->gpio_pupdr[1] = 0x100u;
    }

    emu->rcc_cr = emu->device_type == CORTEX_EMU_DEVICE_STM32F401 ? 0x83u : 0;
    emu->rcc_cfgr = 0;
    emu->rcc_cir = 0;
    emu->rcc_pllcfgr = 0x24003010u;
    emu->rcc_csr = 0;
    if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0)) emu->rcc_cr = 0x1540u;
    emu->rcc_apb2rstr = 0;
    emu->rcc_apb1rstr = 0;
    emu->rcc_ahbenr = 0;
    emu->rcc_ahb1enr = 0;
    emu->rcc_ahb2enr = 0;
    emu->rcc_apb2enr = 0;
    emu->rcc_apb1enr = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu_clock_update(emu);
    emu->otg_fs_gahbcfg = 0;
    emu->otg_fs_gusbcfg = 0x1440u;
    emu->otg_fs_gintmsk = 0;
    emu->otg_fs_dctl = 0;
    emu->otg_fs_gccfg = 0xffffu;

    if (!emu->profile_active) reset_primary_adc(emu);
    if (emu->device_type != CORTEX_EMU_DEVICE_STM32C0) {
        for (int i = 0; i < ADC_CHANNELS; i++) emu->adc_channel_values[i] = 512;
    }
    emu->adc_internal_values[0] = emu->adc_internal_values[1] = 512;
    memset(emu->adc_secondary_regs, 0, sizeof emu->adc_secondary_regs);

    emu->flash_acr = 0;
    emu->flash_locked = 1;
    emu->flash_key_stage = 0;
    emu_flash_reset(emu);
    emu_rtc_reset(emu);
    emu_bkp_reset(emu);
    memset(emu->ext_rcc_regs, 0, sizeof(emu->ext_rcc_regs));
    memset(emu->air105_sysctrl, 0, sizeof(emu->air105_sysctrl));
    memset(emu->air105_gpio_iodr, 0, sizeof(emu->air105_gpio_iodr));
    memset(emu->air105_gpio_oen, 0, sizeof(emu->air105_gpio_oen));
    memset(emu->air105_gpio_alt, 0, sizeof(emu->air105_gpio_alt));
    memset(emu->air105_gpio_pue, 0, sizeof(emu->air105_gpio_pue));
    emu->air105_trng_state = 0x5A3C96A5u;
    emu->ra8m1_prcr = 0;
    emu->ra8m1_sckscr = 0;
    emu->ra8m1_sckdivcr = 0;
    emu->ra8m1_oscsf = 0x01u; /* HOCOSF ready at reset */
    memset(emu->ra8m1_port_pdr, 0, sizeof(emu->ra8m1_port_pdr));
    memset(emu->ra8m1_port_podr, 0, sizeof(emu->ra8m1_port_podr));
    memset(emu->ra8m1_ielsr, 0, sizeof(emu->ra8m1_ielsr));
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32H743 || emu->device_type == CORTEX_EMU_DEVICE_STM32H723 ||
        emu->device_type == CORTEX_EMU_DEVICE_STM32N657)
        emu->rcc_cr = 0x00000005u;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32WB55) emu->rcc_cr = 0x00000061u;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32G431) emu->rcc_cr = 0x00000500u;
    emu_timer_reset(emu);
    emu_uart_reset(emu);
    emu_spi_reset(emu);
    emu_i2c_reset(emu);
    emu_iwdg_reset(emu);
    emu_wwdg_reset(emu);
    emu_exti_reset(emu);
    emu_syscfg_reset(emu);
    emu_pwr_reset(emu);
    emu_crc_reset(emu);

    emu->breakpoint_count = 0;
    emu->breakpoint_hit = 0;
    emu->watch_enabled = 0;
    emu->watch_triggered = 0;

    memset(emu->pc_trace, 0, sizeof(emu->pc_trace));
    memset(emu->reg_trace_data, 0, sizeof(emu->reg_trace_data));
    emu->pc_trace_idx = 0;

    memset(emu->shadow_stack_pc, 0, sizeof(emu->shadow_stack_pc));
    memset(emu->shadow_stack_sp, 0, sizeof(emu->shadow_stack_sp));
    emu->shadow_stack_idx = 0;
    emu->shadow_stack_count = 0;
    emu->hard_fault_code = 0;

    /* Read initial SP and PC from vector table */
    emu->regs[13] = cortex_emu_read32(emu, emu->flash_base);
    emu->msp = emu->regs[13];
    emu->regs[15] = cortex_emu_read32(emu, emu->flash_base + 4) & ~(uint32_t)1;
    emu->xpsr = 0x01000000u;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        uint32_t vector = cortex_emu_read32(emu, emu->flash_base + 4);
        free(emu->rp2350_core1);
        emu->rp2350_core1 = NULL;
        emu->rp2350_time = 0;
        emu->rp2350_instructions = 0;
        emu->rp2350_core1_entry = 0;
        emu->rp2350_core1_off = 0;
        emu->rp2350_event = 0;
        emu->rp2350_scr = 0;
        emu->rp2350_mpu_ctrl = 0;
        emu->rp2350_mpu_rnr = 0;
        memset(emu->rp2350_mpu_rbar, 0, sizeof(emu->rp2350_mpu_rbar));
        memset(emu->rp2350_mpu_rlar, 0, sizeof(emu->rp2350_mpu_rlar));
        emu->rp2350_hw->rp2350_spinlocks = 0;
        memset(emu->rp2350_hw->rp2350_fifo_head, 0, sizeof(emu->rp2350_hw->rp2350_fifo_head));
        memset(emu->rp2350_hw->rp2350_fifo_count, 0, sizeof(emu->rp2350_hw->rp2350_fifo_count));
        memset(emu->rp2350_hw->rp2350_fifo_errors, 0, sizeof(emu->rp2350_hw->rp2350_fifo_errors));
        memset(emu->rp2350_stop, 0, sizeof(emu->rp2350_stop));
        emu->scb_vtor = emu->flash_base;
        memset(emu->rp2350_hw->rp2350_bootram, 0, sizeof(emu->rp2350_hw->rp2350_bootram));
        mem_store32(emu->rp2350_hw->rp2350_bootram, 0x3f8, 0x434f5254u);
        mem_store32(emu->rp2350_hw->rp2350_bootram, 0x3fc, 0x45584d55u);
        emu->rp2350_hw->rp2350_bootlocks = 0xffu;
        emu->rp2350_rcp_sequence = 0;
        emu->rp2350_exclusive_width = 0;
        emu->rp2350_actlr = 0;
        emu->rp2350_hw->rp2350_gpio_out = 0;
        emu->rp2350_hw->rp2350_gpio_oe = 0;
        for (unsigned pin = 0; pin < 30; ++pin) {
            emu->rp2350_hw->rp2350_gpio_ctrl[pin] = 0x1fu;
            emu->rp2350_hw->rp2350_gpio_pad[pin] = 0x116u;
        }
        emu->rp2350_hw->rp2350_reset = 0x1fffffffu & ~((1u << 7) | (1u << 10));
        emu->rp2350_hw->rp2350_wdsel = 0;
        rp2350_usb_reset(emu);
        memset(emu->rp2350_hw->rp2350_usb_dpram, 0, sizeof(emu->rp2350_hw->rp2350_usb_dpram));
        for (unsigned pio = 0; pio < 3; ++pio) rp2350_pio_reset(&emu->rp2350_hw->rp2350_pio[pio]);
        rp2350_dma_reset(emu);
        emu->rp2350_hw->rp2350_resus_ctrl = 0xffu;
        emu->rp2350_hw->rp2350_xosc_ctrl = 0;
        emu->rp2350_hw->rp2350_xosc_startup = 0;
        emu->rp2350_hw->rp2350_xosc_enabled_at = 0;
        memset(emu->rp2350_hw->rp2350_clocks, 0, sizeof(emu->rp2350_hw->rp2350_clocks));
        for (uint32_t clock = 0; clock < 6; clock++) emu->rp2350_hw->rp2350_clocks[clock][1] = 0x10000u;
        memset(emu->rp2350_hw->rp2350_ticks, 0, sizeof(emu->rp2350_hw->rp2350_ticks));
        emu->rp2350_hw->rp2350_watchdog_ctrl = 0x07000000u;
        emu->rp2350_hw->rp2350_watchdog_time = emu->rp2350_hw->rp2350_watchdog_reason = 0;
        emu->rp2350_hw->rp2350_watchdog_select = emu->rp2350_hw->rp2350_watchdog_pending = emu->rp2350_hw->rp2350_run_control = 0;
        emu->rp2350_hw->rp2350_watchdog_phase = 0;
        memset(emu->rp2350_hw->rp2350_watchdog_scratch, 0, sizeof(emu->rp2350_hw->rp2350_watchdog_scratch));
        memset(emu->rp2350_hw->rp2350_timer_armed, 0, sizeof(emu->rp2350_hw->rp2350_timer_armed));
        memset(emu->rp2350_hw->rp2350_timer_alarm, 0, sizeof(emu->rp2350_hw->rp2350_timer_alarm));
        memset(emu->rp2350_hw->rp2350_timer_intr, 0, sizeof(emu->rp2350_hw->rp2350_timer_intr));
        memset(emu->rp2350_hw->rp2350_timer_intf, 0, sizeof(emu->rp2350_hw->rp2350_timer_intf));
        memset(emu->rp2350_hw->rp2350_timer_inte, 0, sizeof(emu->rp2350_hw->rp2350_timer_inte));
        memset(emu->rp2350_hw->rp2350_timer_count, 0, sizeof(emu->rp2350_hw->rp2350_timer_count));
        memset(emu->rp2350_hw->rp2350_timer_phase, 0, sizeof(emu->rp2350_hw->rp2350_timer_phase));
        for (uint32_t pll = 0; pll < 2; pll++) {
            emu->rp2350_hw->rp2350_pll[pll][0] = 1;
            emu->rp2350_hw->rp2350_pll[pll][1] = 0x2du;
            emu->rp2350_hw->rp2350_pll[pll][2] = 0;
            emu->rp2350_hw->rp2350_pll[pll][3] = 0x77000u;
            emu->rp2350_hw->rp2350_pll_changed_at[pll] = 0;
        }
        emu->regs[14] = UINT32_MAX;
        if (!(vector & 1u) || (emu->msp & 7u) || emu->msp <= emu->sram_base || emu->msp > emu->sram_base + emu->sram_size ||
            !extended_ptr(emu, vector & ~1u, 2, 0))
            emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);
    }
    if (emu->profile_active)
        profile_lifecycle(emu, CORTEX_EMU_CUSTOM_RESET, 0);
    else if (emu->device_type == CORTEX_EMU_DEVICE_CUSTOM)
        custom_event(emu, CORTEX_EMU_CUSTOM_RESET, 0, 0, 0);
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Address Translation
 * ═══════════════════════════════════════════════════════════════════════ */

static int32_t translate_periph_addr(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        uint32_t off = addr & 0x0FFFFFFFu;
        if (off < 0x400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM2_OFF + off);
        if (off >= 0x400 && off < 0x800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM3_OFF + (off - 0x400));
        if (off >= 0x800 && off < 0xC00) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM2_OFF + off);
        if (off >= 0x2000 && off < 0x2400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM14_LEGACY_OFF + (off - 0x2000));
        if (off >= 0x2C00 && off < 0x3000) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_WWDG_OFF + (off - 0x2C00));
        if (off >= 0x3000 && off < 0x3400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_IWDG_OFF + (off - 0x3000));
        if (off >= 0x4400 && off < 0x4800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_UART2_OFF + (off - 0x4400));
        if (off >= 0x5400 && off < 0x5800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_I2C1_OFF + (off - 0x5400));
        if (off >= 0x7000 && off < 0x7400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_PWR_OFF + (off - 0x7000));
        if (off >= 0x10000 && off < 0x10400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_SYSCFG_OFF + (off - 0x10000));
        if (off >= 0x10400 && off < 0x10800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_EXTI_OFF + (off - 0x10400));
        if (off >= 0x10800 && off < 0x10C00) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOA_OFF + (off - 0x10800));
        if (off >= 0x10C00 && off < 0x11000) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOB_OFF + (off - 0x10C00));
        if (off >= 0x11000 && off < 0x11400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOF_OFF + (off - 0x11000));
        if (off >= 0x12400 && off < 0x12800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_ADC_OFF + (off - 0x12400));
        if (off >= 0x12C00 && off < 0x13000) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM1_OFF + (off - 0x12C00));
        if (off >= 0x13000 && off < 0x13400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_SPI1_OFF + (off - 0x13000));
        if (off >= 0x13800 && off < 0x13C00) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_UART1_OFF + (off - 0x13800));
        if (off >= 0x14000 && off < 0x14400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM14_OFF + (off - 0x14000));
        if (off >= 0x20000 && off < 0x20400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_DMA_OFF + (off - 0x20000));
        if (off >= 0x21000 && off < 0x21400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_RCC_OFF + (off - 0x21000));
        if (off >= 0x22000 && off < 0x22400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_FLASH_OFF + (off - 0x22000));
        if (off >= 0x23000 && off < 0x23400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_CRC_OFF + (off - 0x23000));
        if (addr >= 0x48000000u && addr < 0x48000400u) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOA_OFF + (addr - 0x48000000u));
        if (addr >= 0x48000400u && addr < 0x48000800u) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOB_OFF + (addr - 0x48000400u));
        if (addr >= 0x48001400u && addr < 0x48001800u) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOF_OFF + (addr - 0x48001400u));
        return -1;
    }
    uint32_t off = addr & 0x0FFFFFFFu;
    (void)emu;
    if (off < 0x400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM2_OFF + off);
    if (off >= 0x400 && off < 0x800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM3_OFF + (off - 0x400));
    if (off >= 0x800 && off < 0xC00) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM2_OFF + off);
    if (off >= 0x2000 && off < 0x2400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM14_OFF + (off - 0x2000));
    if (off >= 0x2C00 && off < 0x3000) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_WWDG_OFF + (off - 0x2C00));
    if (off >= 0x3000 && off < 0x3400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_IWDG_OFF + (off - 0x3000));
    if (off >= 0x4400 && off < 0x4800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_UART2_OFF + (off - 0x4400));
    if (off >= 0x5400 && off < 0x5800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_I2C1_OFF + (off - 0x5400));
    if (off >= 0x7000 && off < 0x7400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_PWR_OFF + (off - 0x7000));
    if (off >= 0x10000 && off < 0x10400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_SYSCFG_OFF + (off - 0x10000));
    if (off >= 0x10400 && off < 0x10800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_EXTI_OFF + (off - 0x10400));
    if (off >= 0x10800 && off < 0x10C00) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOA_OFF + (off - 0x10800));
    if (off >= 0x10C00 && off < 0x11000) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOB_OFF + (off - 0x10C00));
    if (off >= 0x11000 && off < 0x11400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOF_OFF + (off - 0x11000));
    if (off >= 0x12400 && off < 0x12800) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_ADC_OFF + (off - 0x12400));
    if (off >= 0x12C00 && off < 0x13000) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM1_OFF + (off - 0x12C00));
    if (off >= 0x13000 && off < 0x13400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_SPI1_OFF + (off - 0x13000));
    if (off >= 0x13800 && off < 0x13C00) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_UART1_OFF + (off - 0x13800));
    if (off >= 0x14000 && off < 0x14400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_TIM15_OFF + (off - 0x14000));
    if (off >= 0x20000 && off < 0x20400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_DMA_OFF + (off - 0x20000));
    if (off >= 0x21000 && off < 0x21400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_RCC_OFF + (off - 0x21000));
    if (off >= 0x22000 && off < 0x22400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_FLASH_OFF + (off - 0x22000));
    if (off >= 0x23000 && off < 0x23400) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_CRC_OFF + (off - 0x23000));
    if (addr >= 0x48000000u && addr < 0x48000400u) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOA_OFF + (addr - 0x48000000u));
    if (addr >= 0x48000400u && addr < 0x48000800u) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOB_OFF + (addr - 0x48000400u));
    if (addr >= 0x48001400u && addr < 0x48001800u) return (int32_t)(CORTEX_EMU_PERIPH_OFFSET + PERIPH_GPIOF_OFF + (addr - 0x48001400u));
    return -1;
}

static int32_t translate_system_addr(uint32_t addr) {
    uint32_t off = addr - 0xE000E000u;
    if (off < 0x1000) return (int32_t)(CORTEX_EMU_SYSTEM_OFFSET + off);
    return -1;
}

int32_t emu_translate_addr(cortex_emu_t *emu, uint32_t addr) {
    /* Machine-backed CPUs have no legacy flat address space. */
    if (emu->machine_access) return -1;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if ((emu->syscfg_cfgr1 & 3u) == 3u && addr < emu->sram_size) return (int32_t)(CORTEX_EMU_SRAM_OFFSET + addr);
        if (addr < emu->flash_size) return (int32_t)(CORTEX_EMU_FLASH_OFFSET + addr);
        if (addr >= emu->flash_base && addr < emu->flash_base + emu->flash_size)
            return (int32_t)(CORTEX_EMU_FLASH_OFFSET + (addr - emu->flash_base));
        if (addr >= emu->sram_base && addr < emu->sram_base + emu->sram_size)
            return (int32_t)(CORTEX_EMU_SRAM_OFFSET + (addr - emu->sram_base));
        if (addr >= 0x40000000u && addr < 0x60000000u) return translate_periph_addr(emu, addr);
        if (addr >= 0xE0000000u && addr < 0xE0100000u) return translate_system_addr(addr);
        return -1;
    }
    if (addr < emu->flash_size) return (int32_t)(CORTEX_EMU_FLASH_OFFSET + addr);
    if (addr >= emu->flash_base && addr < emu->flash_base + emu->flash_size)
        return (int32_t)(CORTEX_EMU_FLASH_OFFSET + (addr - emu->flash_base));
    if (addr >= emu->sram_base && addr < emu->sram_base + emu->sram_size)
        return (int32_t)(CORTEX_EMU_SRAM_OFFSET + (addr - emu->sram_base));
    if (addr >= 0x40000000u && addr < 0x60000000u) return translate_periph_addr(emu, addr);
    if (addr >= 0xE0000000u && addr < 0xE0100000u) return translate_system_addr(addr);
    return -1;
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Bit-band support (Cortex-M3/M4)
 * ═══════════════════════════════════════════════════════════════════════ */

int emu_is_bitband(uint32_t addr) { return (addr >= 0x42000000u && addr < 0x44000000u) || (addr >= 0x22000000u && addr < 0x24000000u); }

uint32_t emu_bitband_read(cortex_emu_t *emu, uint32_t alias) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        uint32_t base = 0, region_base;
        if (alias >= 0x42000000u && alias < 0x44000000u) {
            base = 0x42000000u;
            region_base = 0x40000000u;
        } else if (alias >= 0x22000000u && alias < 0x24000000u) {
            base = 0x22000000u;
            region_base = 0x20000000u;
        } else
            return 0;
        uint32_t off = alias - base;
        uint32_t byte_off = off >> 5;
        uint32_t bit_num = (off >> 2) & 7;
        uint32_t word_addr = region_base + (byte_off & ~(uint32_t)3);
        uint32_t bit_in_word = ((byte_off & 3) << 3) + bit_num;
        return (cortex_emu_read32(emu, word_addr) >> bit_in_word) & 1;
    }
    uint32_t base = 0, region_base;
    if (alias >= 0x42000000u && alias < 0x44000000u) {
        base = 0x42000000u;
        region_base = 0x40000000u;
    } else if (alias >= 0x22000000u && alias < 0x24000000u) {
        base = 0x22000000u;
        region_base = 0x20000000u;
    } else
        return 0;
    uint32_t off = alias - base;
    uint32_t byte_off = off >> 5;
    uint32_t bit_num = (off >> 2) & 7;
    uint32_t word_addr = region_base + (byte_off & ~(uint32_t)3);
    uint32_t bit_in_word = ((byte_off & 3) << 3) + bit_num;
    return (cortex_emu_read32(emu, word_addr) >> bit_in_word) & 1;
}

void emu_bitband_write(cortex_emu_t *emu, uint32_t alias, uint32_t val) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        uint32_t base = 0, region_base;
        if (alias >= 0x42000000u && alias < 0x44000000u) {
            base = 0x42000000u;
            region_base = 0x40000000u;
        } else if (alias >= 0x22000000u && alias < 0x24000000u) {
            base = 0x22000000u;
            region_base = 0x20000000u;
        } else
            return;
        uint32_t off = alias - base;
        uint32_t byte_off = off >> 5;
        uint32_t bit_num = (off >> 2) & 7;
        uint32_t word_addr = region_base + (byte_off & ~(uint32_t)3);
        uint32_t bit_in_word = ((byte_off & 3) << 3) + bit_num;
        uint32_t word = cortex_emu_read32(emu, word_addr);
        if (val & 1)
            word |= (1u << bit_in_word);
        else
            word &= ~(1u << bit_in_word);
        cortex_emu_write32(emu, word_addr, word);
        return;
    }
    uint32_t base = 0, region_base;
    if (alias >= 0x42000000u && alias < 0x44000000u) {
        base = 0x42000000u;
        region_base = 0x40000000u;
    } else if (alias >= 0x22000000u && alias < 0x24000000u) {
        base = 0x22000000u;
        region_base = 0x20000000u;
    } else
        return;
    uint32_t off = alias - base;
    uint32_t byte_off = off >> 5;
    uint32_t bit_num = (off >> 2) & 7;
    uint32_t word_addr = region_base + (byte_off & ~(uint32_t)3);
    uint32_t bit_in_word = ((byte_off & 3) << 3) + bit_num;
    uint32_t word = cortex_emu_read32(emu, word_addr);
    if (val & 1)
        word |= (1u << bit_in_word);
    else
        word &= ~(1u << bit_in_word);
    cortex_emu_write32(emu, word_addr, word);
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Memory Access (address-space, routes through peripherals)
 * ═══════════════════════════════════════════════════════════════════════ */

static int emu_reject_flash_write(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type != CORTEX_EMU_DEVICE_STM32F401 ||
        (addr >= emu->flash_size && (addr < emu->flash_base || addr - emu->flash_base >= emu->flash_size)))
        return 0;
    emu->unhandled_peripheral = addr;
    emu->halted = 1;
    return 1;
}

static uint32_t rp2350_atomic_write(uint32_t address, uint32_t state, uint32_t value) {
    switch ((address >> 12) & 3u) {
        case 1: return state ^ value;
        case 2: return state | value;
        case 3: return state & ~value;
        default: return value;
    }
}

static int rp2350_pio_instance(const cortex_emu_t *emu, uint32_t addr) {
    uint32_t offset = addr - 0x50200000u;
    unsigned instance = offset >> 20;
    if (instance >= 3 || (offset & 0xfc003u) || (emu->rp2350_hw->rp2350_reset & (1u << (11 + instance)))) return -1;
    return (int)instance;
}

static unsigned rp2350_pio_fifo_capacity(const rp2350_pio_sm_t *sm, int tx) {
    unsigned join = sm->shiftctrl >> 30;
    if (!join) return 4;
    return join == (tx ? 1u : 2u) ? 8u : 0u;
}

static uint32_t *rp2350_pio_sm_config(rp2350_pio_sm_t *sm, uint32_t offset, uint32_t *mask) {
    *mask = UINT32_MAX;
    switch (offset) {
        case 0: *mask = 0xffffff00u; return &sm->clkdiv;
        case 4: *mask = 0x7fffffffu; return &sm->execctrl;
        case 8: *mask = 0xffffc01fu; return &sm->shiftctrl;
        case 20: return &sm->pinctrl;
        default: return NULL;
    }
}

static void rp2350_memory_stop(cortex_emu_t *emu, uint32_t addr, uint32_t width, uint32_t write, uint32_t value) {
    if (!emu->rp2350_stop[0]) {
        emu->rp2350_stop[0] = write ? CORTEX_EMU_RP2350_STOP_WRITE : CORTEX_EMU_RP2350_STOP_READ;
        emu->rp2350_stop[1] = addr;
        emu->rp2350_stop[2] = width;
        emu->rp2350_stop[3] = value;
    }
    emu->halted = 1;
}

static int rp2350_dma_offset(const cortex_emu_t *emu, uint32_t addr) {
    uint32_t offset = addr - 0x50000000u;
    return offset < 0x4000u && !(offset & 3u) && !(emu->rp2350_hw->rp2350_reset & 4u) ? (int)(offset & 0xfffu) : -1;
}

static unsigned rp2350_dma_field(unsigned offset) {
    static const uint8_t fields[] = {0, 1, 2, 3, 3, 0, 1, 2, 3, 2, 0, 1, 3, 1, 2, 0};
    return fields[(offset >> 2) & 15u];
}

static void rp2350_dma_trigger(cortex_emu_t *emu, unsigned channel) {
    uint32_t *regs = emu->rp2350_hw->rp2350_dma_channel[channel];
    if (!(emu->rp2350_hw->rp2350_dma_busy & (1u << channel)) && (regs[3] & 1u) && regs[4]) {
        regs[2] = regs[4];
        emu->rp2350_hw->rp2350_dma_busy |= 1u << channel;
    }
}

static void rp2350_peripheral_stop(cortex_emu_t *emu, uint32_t addr, uint32_t value) {
    emu->rp2350_stop[0] = CORTEX_EMU_RP2350_STOP_FAULT;
    emu->rp2350_stop[1] = addr;
    emu->rp2350_stop[3] = value;
    emu->halted = 1;
}

static unsigned rp2350_gpio_override(unsigned value, unsigned selector) { return selector < 2u ? value ^ selector : selector & 1u; }

static void rp2350_pio_set_pins(uint32_t *pins, const rp2350_pio_sm_t *sm, unsigned value) {
    unsigned base = (sm->pinctrl >> 5) & 31u, count = (sm->pinctrl >> 26) & 7u;
    for (unsigned bit = 0; bit < count && bit < 5u; ++bit) {
        uint32_t mask = 1u << ((base + bit) & 31u);
        *pins = (*pins & ~mask) | ((value & (1u << bit)) ? mask : 0);
    }
}

static uint32_t rp2350_gpio_status(const cortex_emu_t *emu, unsigned pin) {
    uint32_t pad = emu->rp2350_hw->rp2350_gpio_pad[pin], ctrl = emu->rp2350_hw->rp2350_gpio_ctrl[pin];
    unsigned function = ctrl & 31u, sio = function == 5u;
    unsigned direction = sio && ((emu->rp2350_hw->rp2350_gpio_oe >> pin) & 1u);
    unsigned value = sio && ((emu->rp2350_hw->rp2350_gpio_out >> pin) & 1u);
    if (function >= 6u && function <= 8u) {
        const rp2350_pio_t *pio = &emu->rp2350_hw->rp2350_pio[function - 6u];
        if (pin >= pio->gpio_base) {
            direction = (pio->pin_dirs >> (pin - pio->gpio_base)) & 1u;
            value = (pio->pin_values >> (pin - pio->gpio_base)) & 1u;
        }
    }
    unsigned oe = rp2350_gpio_override(direction, (ctrl >> 14) & 3u);
    unsigned out = rp2350_gpio_override(value, (ctrl >> 12) & 3u);
    unsigned level = 0;
    if ((pad & 0x140u) == 0x40u) {
        if (!(pad & 0x80u) && oe)
            level = out;
        else if (emu->rp2350_hw->rp2350_gpio_external_mask & (1u << pin))
            level = (emu->rp2350_hw->rp2350_gpio_external_levels >> pin) & 1u;
        else
            level = (pad & 0xcu) == 8u;
    }
    return (out << 9) | (oe << 13) | (level << 17);
}

static unsigned rp2350_gpio_input(const cortex_emu_t *emu, unsigned pin) {
    if (pin >= 30u) return 0;
    return rp2350_gpio_override((rp2350_gpio_status(emu, pin) >> 17) & 1u, (emu->rp2350_hw->rp2350_gpio_ctrl[pin] >> 16) & 3u);
}

static int rp2350_pio_step(cortex_emu_t *emu, rp2350_pio_t *pio, unsigned index) {
    rp2350_pio_sm_t *sm = &pio->sm[index];
    if (sm->delay) {
        --sm->delay;
        return 0;
    }
    unsigned instruction = pio->program[sm->pc];
    unsigned next = sm->pc == ((sm->execctrl >> 12) & 31u) ? (sm->execctrl >> 7) & 31u : (sm->pc + 1u) & 31u;
    if ((sm->pinctrl >> 29) && (instruction & 0x1f00u)) return -1;
    unsigned operand = instruction & 31u;
    unsigned source = (instruction >> 5) & 7u;
    switch (instruction >> 13) {
        case 0:
            switch (source) {
                case 0: next = operand; break;
                case 1:
                    if (!sm->x) next = operand;
                    break;
                case 2:
                    if (sm->x-- != 0) next = operand;
                    break;
                case 3:
                    if (!sm->y) next = operand;
                    break;
                case 4:
                    if (sm->y-- != 0) next = operand;
                    break;
                case 5:
                    if (sm->x != sm->y) next = operand;
                    break;
                case 6:
                    if (rp2350_gpio_input(emu, pio->gpio_base + ((sm->execctrl >> 24) & 31u))) next = operand;
                    break;
                default: return -1;
            }
            break;
        case 1:
            if (source & 3u) return -1;
            if (rp2350_gpio_input(emu, operand) != (source >> 2)) return 0;
            break;
        case 2: {
            if (source > 2) return -1;
            unsigned bits = operand ? operand : 32u;
            unsigned threshold = (sm->shiftctrl >> 20) & 31u;
            int push = (sm->shiftctrl & 0x10000u) && sm->shift_count + bits >= (threshold ? threshold : 32u);
            if (push && sm->rx_count >= rp2350_pio_fifo_capacity(sm, 0)) {
                pio->debug |= 1u << index;
                return 0;
            }
            uint32_t value = source == 1 ? sm->x : source == 2 ? sm->y : 0;
            if (!source) {
                unsigned base = (sm->pinctrl >> 15) & 31u;
                unsigned count = sm->shiftctrl & 31u;
                for (unsigned bit = 0; bit < bits && (!count || bit < count); ++bit)
                    value |= rp2350_gpio_input(emu, pio->gpio_base + ((base + bit) & 31u)) << bit;
            }
            value &= UINT32_MAX >> (32u - bits);
            if (bits == 32u)
                sm->isr = value;
            else if (sm->shiftctrl & 0x40000u)
                sm->isr = (sm->isr >> bits) | (value << (32u - bits));
            else
                sm->isr = (sm->isr << bits) | value;
            if (push) {
                sm->rx[(sm->rx_head + sm->rx_count++) & 7u] = sm->isr;
                sm->shift_count = sm->isr = 0;
            } else if (sm->shift_count < 32u) {
                sm->shift_count += bits;
                if (sm->shift_count > 32u) sm->shift_count = 32u;
            }
            break;
        }
        case 3: {
            if ((source != 0 && source != 1 && source != 4) || (sm->shiftctrl & 0x20000u)) return -1;
            unsigned bits = operand ? operand : 32u;
            unsigned base = sm->pinctrl & 31u, count = (sm->pinctrl >> 20) & 63u;
            int right = (sm->shiftctrl & 0x80000u) != 0;
            uint32_t value = right ? sm->osr : sm->osr >> (32u - bits);
            value &= UINT32_MAX >> (32u - bits);
            sm->osr = bits == 32u ? 0 : right ? sm->osr >> bits : sm->osr << bits;
            if (source == 1) {
                sm->x = value;
                break;
            }
            uint32_t *pins = source == 4 ? &pio->pin_dirs : &pio->pin_values;
            for (unsigned bit = 0; bit < count && bit < 32u; ++bit) {
                uint32_t mask = 1u << ((base + bit) & 31u);
                *pins = (*pins & ~mask) | ((value & (1u << bit)) ? mask : 0);
            }
            break;
        }
        case 4:
            if ((instruction & 0xffu) == 0 || (instruction & 0xffu) == 0x20u) {
                if (sm->rx_count < rp2350_pio_fifo_capacity(sm, 0))
                    sm->rx[(sm->rx_head + sm->rx_count++) & 7u] = sm->isr;
                else {
                    pio->debug |= 1u << index;
                    if (instruction & 0x20u) return 0;
                }
                sm->isr = sm->shift_count = 0;
                break;
            }
            if ((instruction & 0xffu) != 0xa0u) return -1;
            if (!sm->tx_count) {
                pio->debug |= 1u << (24u + index);
                return 0;
            }
            sm->osr = sm->tx[sm->tx_head];
            sm->tx_head = (sm->tx_head + 1u) & 7u;
            --sm->tx_count;
            break;
        case 5: {
            uint32_t value;
            switch (operand & 7u) {
                case 1: value = sm->x; break;
                case 2: value = sm->y; break;
                case 3: value = 0; break;
                case 5: {
                    unsigned fifo = (sm->execctrl >> 5) & 3u;
                    if (fifo > 1) return -1;
                    value = (fifo ? sm->rx_count : sm->tx_count) < (sm->execctrl & 31u) ? UINT32_MAX : 0;
                    break;
                }
                case 6: value = sm->isr; break;
                case 7: value = sm->osr; break;
                default: return -1;
            }
            if ((operand >> 3) == 1)
                value = ~value;
            else if (operand >> 3)
                return -1;
            if (source == 1)
                sm->x = value;
            else if (source == 2)
                sm->y = value;
            else if (source == 6) {
                sm->isr = value;
                sm->shift_count = 0;
            } else if (source == 7)
                sm->osr = value;
            else
                return -1;
            break;
        }
        case 7:
            if (source == 0)
                rp2350_pio_set_pins(&pio->pin_values, sm, operand);
            else if (source == 1)
                sm->x = operand;
            else if (source == 2)
                sm->y = operand;
            else if (source == 4)
                rp2350_pio_set_pins(&pio->pin_dirs, sm, operand);
            else
                return -1;
            break;
        default: return -1;
    }
    sm->delay = (instruction >> 8) & 31u;
    sm->pc = next;
    return 0;
}

static void rp2350_advance_capture_io(cortex_emu_t *emu, uint64_t cycles) {
    for (unsigned block = 0; block < 3; ++block) {
        rp2350_pio_t *pio = &emu->rp2350_hw->rp2350_pio[block];
        for (unsigned index = 0; index < 4; ++index) {
            if (!(pio->control & (1u << index))) continue;
            rp2350_pio_sm_t *sm = &pio->sm[index];
            uint32_t divisor = sm->clkdiv >> 8;
            if (!(divisor >> 8)) divisor = 65536u * 256u;
            uint64_t phase = sm->phase + cycles * 256u;
            while (phase >= divisor) {
                if (rp2350_pio_step(emu, pio, index)) {
                    rp2350_peripheral_stop(emu, 0x50200048u + (block << 20) + sm->pc * 4u, pio->program[sm->pc]);
                    return;
                }
                phase -= divisor;
            }
            sm->phase = (uint32_t)phase;
        }
    }
    if (!emu->rp2350_hw->rp2350_dma_busy) return;
    uint32_t ready = emu->rp2350_hw->rp2350_dma_busy;
    for (unsigned channel = 0; channel < 16; ++channel) {
        uint32_t *regs = emu->rp2350_hw->rp2350_dma_channel[channel];
        if (!(ready & (1u << channel)) || !(regs[3] & 1u)) continue;
        unsigned dreq = (regs[3] >> 17) & 63u;
        unsigned block = dreq >> 3, index = dreq & 3u;
        int receive = (dreq & 4u) != 0;
        uint32_t fifo = 0x50200010u + (block << 20) + index * 4u + (receive ? 0x10u : 0);
        if (block >= 3 || regs[receive ? 0 : 1] != fifo || (regs[3] & ~(receive ? 0x00ffff4bu : 0x00ffe01bu)) || (regs[3] & 0xcu) != 8u ||
            regs[2] >> 28) {
            rp2350_peripheral_stop(emu, 0x5000000cu + channel * 64u, regs[3]);
            return;
        }
        rp2350_pio_sm_t *sm = &emu->rp2350_hw->rp2350_pio[block].sm[index];
        if (receive) {
            if (!sm->rx_count) continue;
            uint32_t value = sm->rx[sm->rx_head];
            if (!extended_ptr(emu, regs[1], 4, 1)) {
                rp2350_memory_stop(emu, regs[1], 4, 1, value);
                return;
            }
            cortex_emu_write32(emu, regs[1], value);
            sm->rx_head = (sm->rx_head + 1u) & 7u;
            --sm->rx_count;
            if (regs[3] & 0x40u) {
                unsigned ring_bits = (regs[3] & 0x1000u) ? (regs[3] >> 8) & 15u : 0;
                uint32_t mask = ring_bits ? (1u << ring_bits) - 1u : UINT32_MAX;
                regs[1] = (regs[1] & ~mask) | ((regs[1] + 4u) & mask);
            }
        } else {
            if (sm->tx_count >= rp2350_pio_fifo_capacity(sm, 1)) continue;
            if (!extended_ptr(emu, regs[0], 4, 0)) {
                rp2350_memory_stop(emu, regs[0], 4, 0, 0);
                return;
            }
            sm->tx[(sm->tx_head + sm->tx_count++) & 7u] = cortex_emu_read32(emu, regs[0]);
            if (regs[3] & 0x10u) regs[0] += 4u;
        }
        if (--regs[2] == 0) {
            emu->rp2350_hw->rp2350_dma_busy &= ~(1u << channel);
            if (!(regs[3] & 0x800000u)) emu->rp2350_hw->rp2350_dma_intr |= 1u << channel;
            unsigned peer = (regs[3] >> 13) & 15u;
            if (peer != channel) rp2350_dma_trigger(emu, peer);
        }
    }
}

static uint32_t rp2350_usb_mask(uint32_t address) {
    switch (address) {
        case 0x50110000u: return 0x7fu;
        case 0x50110040u: return 7u;
        case 0x50110068u: return 3u;
        case 0x50110074u: return 0x8000001fu;
        case 0x50110078u: return 0x3fu;
        case 0x50110090u:
        case 0x50110094u: return 0x00ffffffu;
        default: return 0;
    }
}

static uint32_t rp2350_xosc_status(const cortex_emu_t *emu) {
    if ((emu->rp2350_hw->rp2350_xosc_ctrl >> 12) != 0xfabu) return 0;
    uint64_t delay = (uint64_t)(emu->rp2350_hw->rp2350_xosc_startup & 0x3fffu) * 256u;
    if (emu->rp2350_hw->rp2350_xosc_startup & 0x100000u) delay *= 4u;
    return 0x1000u | (emu->total_cycles - emu->rp2350_hw->rp2350_xosc_enabled_at >= delay ? 0x80000000u : 0);
}

static int rp2350_pll_lock(const cortex_emu_t *emu, uint32_t pll) {
    const uint32_t *regs = emu->rp2350_hw->rp2350_pll[pll];
    uint32_t reference = regs[0] & 0x3fu;
    if (!reference || !(rp2350_xosc_status(emu) & 0x80000000u) || (regs[1] & 0x21u) || (emu->rp2350_hw->rp2350_reset & (1u << (14 + pll))))
        return 0;
    uint64_t vco = 12000000ull * regs[2] / reference;
    return vco >= 750000000u && vco <= 1600000000u && emu->total_cycles - emu->rp2350_hw->rp2350_pll_changed_at[pll] >= 32u;
}

enum {
    RP2350_WATCHDOG_CTRL = 0x400d8000u,
    RP2350_WATCHDOG_LOAD = 0x400d8004u,
    RP2350_WATCHDOG_REASON = 0x400d8008u,
    RP2350_WATCHDOG_SCRATCH = 0x400d800cu,
    RP2350_PSM_WDSEL = 0x40018008u,
    RP2350_WATCHDOG_TICK = 0x40108030u
};

static void rp2350_watchdog_reset(cortex_emu_t *emu) {
    uint32_t reason = emu->rp2350_hw->rp2350_watchdog_pending, select = emu->rp2350_hw->rp2350_watchdog_select;
    emu->rp2350_hw->rp2350_watchdog_pending = 0;
    if (!select) {
        emu->rp2350_hw->rp2350_watchdog_reason = reason;
        emu->rp2350_hw->rp2350_watchdog_ctrl &= ~0x40000000u;
        return;
    }
    if ((select & 0x01fffff3u) != 0x01fffff3u) {
        rp2350_peripheral_stop(emu, RP2350_PSM_WDSEL, select);
        return;
    }
    uint32_t scratch[8], core1_entry = emu->rp2350_core1_entry;
    uint32_t xosc_ctrl = emu->rp2350_hw->rp2350_xosc_ctrl, xosc_startup = emu->rp2350_hw->rp2350_xosc_startup;
    uint64_t now = emu->rp2350_time, xosc_enabled_at = emu->rp2350_hw->rp2350_xosc_enabled_at;
    cortex_emu_t *core1 = emu->rp2350_core1;
    memcpy(scratch, emu->rp2350_hw->rp2350_watchdog_scratch, sizeof(scratch));
    emu->rp2350_core1 = NULL;
    cortex_emu_reset(emu);
    emu->rp2350_core1 = core1;
    emu->rp2350_time = emu->total_cycles = now;
    if (!(select & 8u)) {
        emu->rp2350_hw->rp2350_xosc_ctrl = xosc_ctrl;
        emu->rp2350_hw->rp2350_xosc_startup = xosc_startup;
        emu->rp2350_hw->rp2350_xosc_enabled_at = xosc_enabled_at;
    }
    memcpy(emu->rp2350_hw->rp2350_watchdog_scratch, scratch, sizeof(scratch));
    emu->rp2350_hw->rp2350_watchdog_reason = reason;
    if (core1_entry && cortex_emu_start_rp2350_core1(emu, core1_entry)) rp2350_peripheral_stop(emu, RP2350_PSM_WDSEL, select);
}

static uint32_t rp2350_watchdog_divider(const cortex_emu_t *emu) {
    uint32_t divisor = emu->rp2350_hw->rp2350_ticks[4][1];
    return divisor ? divisor : 512u;
}

static void rp2350_timer_clock_ratio(const cortex_emu_t *emu, uint32_t *sys_num, uint32_t *sys_den) {
    *sys_num = *sys_den = 1;
    if ((emu->rp2350_hw->rp2350_clocks[1][0] & 1u) && !(emu->rp2350_hw->rp2350_clocks[1][0] & 0xe0u)) {
        const uint32_t *pll = emu->rp2350_hw->rp2350_pll[0];
        *sys_num = pll[2];
        *sys_den = (pll[0] & 63u) * ((pll[3] >> 16) & 7u) * ((pll[3] >> 12) & 7u);
    }
}

static uint32_t rp2350_watchdog_tick_count(const cortex_emu_t *emu) {
    uint32_t sys_num, sys_den;
    rp2350_timer_clock_ratio(emu, &sys_num, &sys_den);
    if (!emu->rp2350_hw->rp2350_ticks[4][0] || !sys_num || !sys_den) return 0;
    uint32_t divider = rp2350_watchdog_divider(emu);
    return (divider - (uint32_t)(emu->rp2350_hw->rp2350_watchdog_phase / sys_num % divider)) & 0x1ffu;
}

static void rp2350_advance_timers(cortex_emu_t *emu, uint64_t cycles) {
    if (!cycles) return;
    uint32_t sys_num, sys_den;
    rp2350_timer_clock_ratio(emu, &sys_num, &sys_den);
    if (!sys_num || !sys_den) return;
    if (emu->rp2350_hw->rp2350_ticks[4][0] & 1u) {
        uint64_t period = (uint64_t)sys_num * rp2350_watchdog_divider(emu);
        emu->rp2350_hw->rp2350_watchdog_phase += cycles * sys_den;
        uint64_t ticks = emu->rp2350_hw->rp2350_watchdog_phase / period;
        emu->rp2350_hw->rp2350_watchdog_phase %= period;
        uint32_t pause = ((emu->rp2350_hw->rp2350_run_control & 12u) << 23) | ((emu->rp2350_hw->rp2350_run_control & 16u) << 20);
        if (ticks && (emu->rp2350_hw->rp2350_watchdog_ctrl & 0x40000000u) && !(emu->rp2350_hw->rp2350_watchdog_ctrl & pause)) {
            if (ticks >= emu->rp2350_hw->rp2350_watchdog_time) {
                emu->rp2350_hw->rp2350_watchdog_time = 0;
                if (!emu->rp2350_hw->rp2350_watchdog_pending) emu->rp2350_hw->rp2350_watchdog_pending = 1;
            } else
                emu->rp2350_hw->rp2350_watchdog_time -= (uint32_t)ticks;
        }
    }
    for (unsigned timer = 0; timer < 2; ++timer) {
        if (!(emu->rp2350_hw->rp2350_ticks[2 + timer][0] & 1u) || (emu->rp2350_hw->rp2350_reset & (1u << (23 + timer)))) continue;
        uint32_t divisor = emu->rp2350_hw->rp2350_ticks[2 + timer][1];
        uint64_t period = (uint64_t)sys_num * (divisor ? divisor : 512u);
        emu->rp2350_hw->rp2350_timer_phase[timer] += cycles * sys_den;
        uint32_t before = (uint32_t)emu->rp2350_hw->rp2350_timer_count[timer];
        uint64_t elapsed = emu->rp2350_hw->rp2350_timer_phase[timer] / period;
        emu->rp2350_hw->rp2350_timer_count[timer] += elapsed;
        for (unsigned alarm = 0; elapsed && alarm < 4; ++alarm) {
            uint32_t bit = 1u << alarm;
            uint64_t distance = (uint64_t)(uint32_t)(emu->rp2350_hw->rp2350_timer_alarm[timer][alarm] - before - 1u) + 1u;
            if ((emu->rp2350_hw->rp2350_timer_armed[timer] & bit) && distance <= elapsed) {
                emu->rp2350_hw->rp2350_timer_armed[timer] &= ~bit;
                emu->rp2350_hw->rp2350_timer_intr[timer] |= bit;
            }
        }
        emu->rp2350_hw->rp2350_timer_phase[timer] %= period;
    }
    if (rp2350_usb_addressed(emu, emu->rp2350_hw->rp2350_usb_regs[0])) {
        uint64_t period = (uint64_t)sys_num * 12000u;
        emu->rp2350_hw->rp2350_usb_frame_phase += cycles * sys_den;
        uint64_t frames = emu->rp2350_hw->rp2350_usb_frame_phase / period;
        if (frames) {
            emu->rp2350_hw->rp2350_usb_frame_phase %= period;
            emu->rp2350_hw->rp2350_usb_regs[0x48 / 4] = (emu->rp2350_hw->rp2350_usb_regs[0x48 / 4] + frames) & 0x7ffu;
            emu->rp2350_hw->rp2350_usb_sof_pending = 1;
        }
    }
}

static int rp2350_pll_offset(uint32_t addr, uint32_t *pll, uint32_t *reg) {
    if ((addr & 3u) || (addr & 0xfffu) > 0x0cu || (addr & 0xffffc000u) < 0x40050000u || (addr & 0xffffc000u) > 0x40058000u ||
        (addr & 0x4000u))
        return 0;
    *pll = (addr >> 15) & 1u;
    *reg = (addr & 0xfu) >> 2;
    return 1;
}

static int rp2350_reject_access(cortex_emu_t *emu, uint32_t addr, uint32_t width, uint32_t write, uint32_t value) {
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && write && emu->rp2350_exclusive_width &&
        (addr & ~3u) == (emu->rp2350_exclusive_address & ~3u))
        emu->rp2350_exclusive_width = 0;
    if (emu->device_type != CORTEX_EMU_DEVICE_RP2350 || extended_ptr(emu, addr, width, write)) return 0;
    if (width == 4 && addr == 0xe000ed08u) return 0;
    rp2350_memory_stop(emu, addr, width, write, value);
    return 1;
}

static int rp2350_nvic_word(uint32_t addr) {
    if (addr >= 0xe000e400u && addr <= 0xe000e430u && !(addr & 3u)) return 1;
    return addr >= 0xe000e100u && addr <= 0xe000e284u && (addr & 0x7bu) == 0;
}

static int emu_mpu_check(const cortex_emu_t *emu, uint32_t addr, uint32_t width, int write, int exec) {
    if (emu->core_type < CORTEX_EMU_CORE_M3 || emu->device_type == CORTEX_EMU_DEVICE_RP2350) return 1;
    if (!(emu->mpu_ctrl & 1u)) return 1;
    if ((emu->active_exception == 2 || emu->active_exception == 3) && !(emu->mpu_ctrl & 2u)) return 1;
    if (addr >= 0xE0000000u) return 1; /* PPB is always accessible */
    int privileged = emu->active_exception != 0 || !(emu->control & 1u);
    uint64_t end = (uint64_t)addr + (width ? width - 1u : 0u);
    for (int r = 7; r >= 0; r--) {
        uint32_t rasr = emu->mpu_rasr[r];
        if (!(rasr & 1u)) continue;
        uint32_t rbar = emu->mpu_rbar[r];
        uint64_t base, limit;
        if (emu_is_v8m(emu)) {
            base = rbar & ~0x1Fu;
            limit = rasr | 0x1Fu;
        } else {
            uint32_t size_enc = (rasr >> 1) & 0x1Fu;
            if (size_enc < 4u) continue;
            uint64_t region_size = UINT64_C(1) << (size_enc + 1u);
            base = rbar & ~(uint32_t)(region_size - 1u);
            limit = base + region_size - 1u;
        }
        if ((uint64_t)addr < base || end > limit) continue;
        if (emu_is_v8m(emu)) {
            if (exec && (rbar & 1u)) return 0;
            uint32_t ap = (rbar >> 1) & 3u;
            if (ap == 0u) return privileged;
            if (ap == 1u) return 1;
            if (ap == 2u) return privileged && !write;
            return !write;
        } else {
            if (exec && (rasr & (1u << 28))) return 0;
            uint32_t ap = (rasr >> 24) & 7u;
            if (ap == 0u) return 0;
            if (ap == 1u) return privileged;
            if (ap == 2u) return privileged || !write;
            if (ap == 3u) return 1;
            if (ap == 5u) return privileged && !write;
            if (ap == 6u || ap == 7u) return !write;
            return 0;
        }
    }
    return privileged && (emu->mpu_ctrl & 4u);
}

static int emu_mpu_reject_data(cortex_emu_t *emu, uint32_t addr, uint32_t width, int write) {
    if (!emu->in_cpu_exec || !(emu->mpu_ctrl & 1u)) return 0;
    if (emu_mpu_check(emu, addr, width, write, 0)) return 0;
    if (!emu->pending_mem_fault) {
        emu->pending_mem_fault = 1;
        emu->pending_mem_fault_addr = addr;
    }
    return 1;
}

static int emu_reject_sram_access(cortex_emu_t *emu, uint32_t addr, uint32_t width) {
    if (addr < emu->sram_base || addr >= 0x22000000u) return 0;
    uint32_t offset = addr - emu->sram_base;
    if (offset < emu->sram_size && width <= emu->sram_size - offset) return 0;
    if (emu->in_cpu_exec && emu->core_type >= CORTEX_EMU_CORE_M3 && emu->device_type != CORTEX_EMU_DEVICE_RP2350) {
        if (!emu->pending_bus_fault) {
            emu->pending_bus_fault = 1;
            emu->pending_bus_fault_addr = addr;
        }
        return 1;
    }
    if (emu->device_type != CORTEX_EMU_DEVICE_STM32F401) return 0;
    emu->unhandled_peripheral = addr;
    emu->halted = 1;
    return 1;
}

static inline int emu_fetch16_fast(const cortex_emu_t *emu, uint32_t pc, uint32_t *out_hw) {
    uint32_t off = pc - emu->flash_base;
    if (off + 2u <= emu->flash_size && pc >= emu->flash_base) {
        *out_hw = mem_load16(emu->flash_ptr, off);
        return 1;
    }
    off = pc - emu->sram_base;
    if (off + 2u <= emu->sram_size && pc >= emu->sram_base) {
        *out_hw = mem_load16(emu->sram_ptr, off);
        return 1;
    }
    if (!emu->extended_memory && pc + 2u <= emu->flash_size) {
        if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010 && (emu->syscfg_cfgr1 & 3u) == 3u && pc + 2u <= emu->sram_size) {
            *out_hw = mem_load16(emu->sram_ptr, pc);
            return 1;
        }
        *out_hw = mem_load16(emu->flash_ptr, pc);
        return 1;
    }
    return 0;
}

static inline void stm32c0_account_sram_contention(cortex_emu_t *emu) {
    if (emu->sram_dma_free_cycle > emu->total_cycles && emu->in_cpu_exec && emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        uint64_t now = emu->total_cycles + (uint64_t)(emu->instruction_bus_cycles > 0 ? emu->instruction_bus_cycles : 0);
        if (now >= emu->sram_dma_start_cycle && now < emu->sram_dma_free_cycle) {
            emu->instruction_bus_cycles += 1;
        }
    }
}

static void stm32c0_account_bus_read(cortex_emu_t *emu, uint32_t addr) {
    if (!emu->in_cpu_exec || emu->device_type != CORTEX_EMU_DEVICE_STM32C0) return;
    if (addr >= 0x50000000u && addr < 0x50001800u) {
        emu->instruction_bus_cycles -= 1;
        return;
    }
    if (addr < 0x40000000u || addr >= 0x40020000u) return;
    uint32_t divider = emu->clock_pclk_hz ? emu->clock_hclk_hz / emu->clock_pclk_hz : 1u;
    uint64_t now = emu->total_cycles + (uint64_t)(emu->instruction_bus_cycles > 0 ? emu->instruction_bus_cycles : 0);
    int drained_write = 0;
    uint64_t bridge_free = emu->apb_write_free_cycle;
    if (emu->apb_dma_free_cycle > bridge_free) bridge_free = emu->apb_dma_free_cycle;
    if (bridge_free > now) {
        if (emu->apb_write_free_cycle >= emu->apb_dma_free_cycle && emu->apb_write_free_cycle > now) drained_write = 1;
        emu->instruction_bus_cycles += (int32_t)(bridge_free - now);
        now = bridge_free;
        if (emu->apb_write_free_cycle <= now) emu->apb_write_free_cycle = 0;
    }
    uint32_t read_extra = divider > 1u ? 3u * divider - (drained_write ? 3u : 2u) : 2u;
    emu->instruction_bus_cycles += (int32_t)read_extra;
    uint64_t read_done = now + 2u + read_extra;
    if (read_done > emu->apb_dma_free_cycle) emu->apb_dma_free_cycle = read_done;
}

static void stm32c0_account_bus_write(cortex_emu_t *emu, uint32_t addr) {
    if (!emu->in_cpu_exec || emu->device_type != CORTEX_EMU_DEVICE_STM32C0) return;
    if (addr >= 0x50000000u && addr < 0x50001800u) {
        emu->instruction_bus_cycles -= 1;
        return;
    }
    if (addr < 0x40000000u || addr >= 0x40020000u) return;
    uint32_t divider = emu->clock_pclk_hz ? emu->clock_hclk_hz / emu->clock_pclk_hz : 1u;
    uint64_t now = emu->total_cycles + (uint64_t)(emu->instruction_bus_cycles > 0 ? emu->instruction_bus_cycles : 0);
    uint32_t apb_cycles = 2u * divider;
    uint64_t bridge_free = emu->apb_write_free_cycle;
    if (emu->apb_dma_free_cycle > bridge_free) bridge_free = emu->apb_dma_free_cycle;
    if (bridge_free > now) {
        emu->instruction_bus_cycles += (int32_t)(bridge_free - now);
        emu->apb_write_free_cycle = bridge_free + apb_cycles;
    } else {
        emu->apb_write_free_cycle = now + 1u + apb_cycles;
    }
}

static void mm32_account_flash_read(cortex_emu_t *emu, uint32_t address) {
    if (!emu->in_cpu_exec) return;
    if (address - emu->flash_base < emu->flash_size ||
        (address < emu->flash_size && ((emu->syscfg_cfgr1 & 3u) != 3u || address >= emu->sram_size)))
        emu->instruction_bus_cycles += (int32_t)(1u + (emu->flash_acr & 7u));
}

uint32_t cortex_emu_read8(cortex_emu_t *emu, uint32_t addr) {
    if (emu_mpu_reject_data(emu, addr, 1, 0)) return 0;
    if (addr < 0x40000000u && !emu->machine_watch && !emu->profile_active && emu->device_type != CORTEX_EMU_DEVICE_RP2350) {
        uint32_t off = addr - emu->sram_base;
        if (off < emu->sram_size) {
            stm32c0_account_sram_contention(emu);
            return (uint32_t)mem_load8(emu->sram_ptr, off);
        }
        off = addr - emu->flash_base;
        if (off < emu->flash_size) {
            if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) mm32_account_flash_read(emu, addr);
            return (uint32_t)mem_load8(emu->flash_ptr, off);
        }
    }
    if (emu->machine_access && addr < 0xe0000000u) {
        uint32_t value = 0;
        if (emu->machine_access(emu->machine_context, addr, 0, 1, &value)) {
            emu->pending_bus_fault = 1;
            emu->pending_bus_fault_addr = addr;
        }
        return value;
    }
    uint32_t result = 0;
    if (profile_access(emu, CORTEX_EMU_CUSTOM_READ, addr, 1, &result)) return result & 0xffu;
    uint8_t *usb = rp2350_usb_ram(emu, addr, 1);
    if (usb) return *usb;
    if (rp2350_reject_access(emu, addr, 1, 0, 0)) return 0;
    if (emu->extended_memory && addr < 0x40000000u) {
        uint8_t *memory = extended_ptr(emu, addr, 1, 0);
        return memory ? mem_load8(memory, 0) : 0;
    }
    if (custom_mmio(emu, addr)) return custom_event(emu, CORTEX_EMU_CUSTOM_READ, addr, 1, 0) & 0xFFu;
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        mm32_account_flash_read(emu, addr);
        if (0) return emu_bitband_read(emu, addr);
        uint32_t sr = emu_periph_read(emu, addr);
        if (sr != PERIPH_NOT_HANDLED) return sr & 0xFF;
        int32_t off = emu_translate_addr(emu, addr);
        if (off < 0 || off >= CORTEX_EMU_MEM_SIZE) return 0;
        return (uint32_t)mem_load8(emu->mem, (uint32_t)off);
    }

    if (emu_reject_sram_access(emu, addr, 1)) return 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr == 0x4001300cu) return emu_spi_read(emu, addr) & 0xffu;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr >= 0x40000000u && addr < 0x60000000u) {
        emu->unhandled_peripheral = addr;
        emu->halted = 1;
        return 0;
    }
    if (emu_is_bitband(addr)) return emu_bitband_read(emu, addr);
    uint32_t sr = emu_periph_read(emu, addr);
    if (sr != PERIPH_NOT_HANDLED) return sr & 0xFF;
    int32_t off = emu_translate_addr(emu, addr);
    if (off < 0 || off >= CORTEX_EMU_MEM_SIZE) return 0;
    return (uint32_t)mem_load8(emu->mem, (uint32_t)off);
}

uint32_t cortex_emu_read16(cortex_emu_t *emu, uint32_t addr) {
    if (emu_mpu_reject_data(emu, addr, 2, 0)) return 0;
    if (addr < 0x40000000u && !emu->machine_watch && !emu->profile_active && emu->device_type != CORTEX_EMU_DEVICE_RP2350) {
        uint32_t off = addr - emu->sram_base;
        if (off < emu->sram_size && 2u <= emu->sram_size - off) {
            stm32c0_account_sram_contention(emu);
            return (uint32_t)mem_load16(emu->sram_ptr, off);
        }
        off = addr - emu->flash_base;
        if (off < emu->flash_size && 2u <= emu->flash_size - off) {
            if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) mm32_account_flash_read(emu, addr);
            return (uint32_t)mem_load16(emu->flash_ptr, off);
        }
    }
    if (emu->machine_access && addr < 0xe0000000u) {
        uint32_t value = 0;
        if (emu->machine_access(emu->machine_context, addr, 0, 2, &value)) {
            emu->pending_bus_fault = 1;
            emu->pending_bus_fault_addr = addr;
        }
        return value;
    }
    uint32_t result = 0;
    if (profile_access(emu, CORTEX_EMU_CUSTOM_READ, addr, 2, &result)) return result & 0xffffu;
    uint8_t *usb = rp2350_usb_ram(emu, addr, 2);
    if (usb) return mem_load16(usb, 0);
    if (rp2350_reject_access(emu, addr, 2, 0, 0)) return 0;
    if (emu->extended_memory && addr < 0x40000000u) {
        uint8_t *memory = extended_ptr(emu, addr, 2, 0);
        return memory ? mem_load16(memory, 0) : 0;
    }
    if (custom_mmio(emu, addr)) return custom_event(emu, CORTEX_EMU_CUSTOM_READ, addr, 2, 0) & 0xFFFFu;
    stm32c0_account_bus_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        mm32_account_flash_read(emu, addr);
        if (0) return emu_bitband_read(emu, addr);
        uint32_t sr = emu_periph_read(emu, addr);
        if (sr != PERIPH_NOT_HANDLED) return sr & 0xFFFF;
        int32_t off = emu_translate_addr(emu, addr);
        if (off < 0 || off >= CORTEX_EMU_MEM_SIZE - 1) return 0;
        return (uint32_t)mem_load16(emu->mem, (uint32_t)off);
    }

    if (emu_reject_sram_access(emu, addr, 2)) return 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr >= 0x40000000u && addr < 0x60000000u) {
        emu->unhandled_peripheral = addr;
        emu->halted = 1;
        return 0;
    }
    if (emu_is_bitband(addr)) return emu_bitband_read(emu, addr);
    uint32_t sr = emu_periph_read(emu, addr);
    if (sr != PERIPH_NOT_HANDLED) return sr & 0xFFFF;
    int32_t off = emu_translate_addr(emu, addr);
    if (off < 0 || off >= CORTEX_EMU_MEM_SIZE - 1) return 0;
    return (uint32_t)mem_load16(emu->mem, (uint32_t)off);
}

uint32_t cortex_emu_read32(cortex_emu_t *emu, uint32_t addr) {
    if (emu_mpu_reject_data(emu, addr, 4, 0)) return 0;
    if (addr < 0x40000000u && !emu->machine_watch && !emu->profile_active && emu->device_type != CORTEX_EMU_DEVICE_RP2350) {
        uint32_t off = addr - emu->sram_base;
        if (off < emu->sram_size && 4u <= emu->sram_size - off) {
            stm32c0_account_sram_contention(emu);
            return mem_load32(emu->sram_ptr, off);
        }
        off = addr - emu->flash_base;
        if (off < emu->flash_size && 4u <= emu->flash_size - off) {
            if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) mm32_account_flash_read(emu, addr);
            return mem_load32(emu->flash_ptr, off);
        }
    }
    if (emu->machine_access && addr < 0xe0000000u) {
        uint32_t value = 0;
        if (emu->machine_access(emu->machine_context, addr, 0, 4, &value)) {
            emu->pending_bus_fault = 1;
            emu->pending_bus_fault_addr = addr;
        }
        return value;
    }
    uint32_t result = 0;
    if (profile_access(emu, CORTEX_EMU_CUSTOM_READ, addr, 4, &result)) return result;
    uint8_t *usb = rp2350_usb_ram(emu, addr, 4);
    if (usb) return mem_load32(usb, 0);
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        cortex_emu_t *cpu = emu;
        uint32_t core = cpu->rp2350_owner != NULL;
        cortex_emu_t *emu = core ? cpu->rp2350_owner : cpu;
        uint32_t pll, reg;
        if (addr == RP2350_WATCHDOG_CTRL) return emu->rp2350_hw->rp2350_watchdog_ctrl | emu->rp2350_hw->rp2350_watchdog_time;
        if (addr == RP2350_WATCHDOG_REASON) return emu->rp2350_hw->rp2350_watchdog_reason;
        if (addr == RP2350_PSM_WDSEL) return emu->rp2350_hw->rp2350_watchdog_select;
        if (addr >= RP2350_WATCHDOG_SCRATCH && addr < RP2350_WATCHDOG_SCRATCH + 32u && !(addr & 3u))
            return emu->rp2350_hw->rp2350_watchdog_scratch[(addr - RP2350_WATCHDOG_SCRATCH) / 4u];
        if (addr == RP2350_WATCHDOG_TICK) return emu->rp2350_hw->rp2350_ticks[4][0] ? 3u : 0;
        if (addr == RP2350_WATCHDOG_TICK + 4u) return emu->rp2350_hw->rp2350_ticks[4][1];
        if (addr == RP2350_WATCHDOG_TICK + 8u) return rp2350_watchdog_tick_count(emu);
        if (addr == 0xe000e008u) return cpu->rp2350_actlr;
        if (addr == 0xe000ed00u) return 0x411fd210u;
        if (addr == 0xe000ed10u) return cpu->rp2350_scr;
        if (addr == 0xe000ed88u) return cpu->fpu_cpacr;
        if (addr == 0xe000ed90u) return 8u << 8;
        if (addr == 0xe000ed94u) return cpu->rp2350_mpu_ctrl;
        if (addr == 0xe000ed98u) return cpu->rp2350_mpu_rnr;
        if (addr == 0xe000ed9cu) return cpu->rp2350_mpu_rbar[cpu->rp2350_mpu_rnr];
        if (addr == 0xe000eda0u) return cpu->rp2350_mpu_rlar[cpu->rp2350_mpu_rnr];
        if (addr >= 0xe000e010u && addr <= 0xe000e01cu && !(addr & 3u)) return emu_systick_read(cpu, addr);
        if (addr == 0x40000004u) return 0;
        if (addr == 0x40000008u) return 2;
        if (addr >= 0x40028000u && addr <= 0x400280e8u && !(addr & 7u)) return rp2350_gpio_status(emu, (addr - 0x40028000u) / 8u);
        if (addr >= 0x40028004u && addr <= 0x400280ecu && (addr & 7u) == 4u)
            return emu->rp2350_hw->rp2350_gpio_ctrl[(addr - 0x40028004u) / 8];
        if (addr >= 0x40038004u && addr <= 0x40038078u && (addr & 3u) == 0)
            return emu->rp2350_hw->rp2350_gpio_pad[(addr - 0x40038004u) / 4];
        if (rp2350_nvic_word(addr)) return emu_nvic_read(cpu, addr);
        if (addr == 0x400b0020u || addr == 0x400b8020u) return emu->rp2350_hw->rp2350_timer_armed[(addr >> 15) & 1u];
        if (addr == 0x400b0024u || addr == 0x400b8024u) return (uint32_t)(emu->rp2350_hw->rp2350_timer_count[(addr >> 15) & 1u] >> 32);
        if (addr == 0x400b0028u || addr == 0x400b8028u) return (uint32_t)emu->rp2350_hw->rp2350_timer_count[(addr >> 15) & 1u];
        if ((addr & 0xffff7000u) == 0x400b0000u) {
            unsigned timer = (addr >> 15) & 1u, offset = addr & 0xfffu;
            if (offset >= 0x10u && offset <= 0x1cu) return emu->rp2350_hw->rp2350_timer_alarm[timer][(offset - 0x10u) / 4u];
            if (offset == 0x3cu) return emu->rp2350_hw->rp2350_timer_intr[timer];
            if (offset == 0x40u) return emu->rp2350_hw->rp2350_timer_inte[timer];
            if (offset == 0x44u) return emu->rp2350_hw->rp2350_timer_intf[timer];
            if (offset == 0x48u)
                return (emu->rp2350_hw->rp2350_timer_intr[timer] & emu->rp2350_hw->rp2350_timer_inte[timer]) |
                       emu->rp2350_hw->rp2350_timer_intf[timer];
        }
        if (!(addr & 0x3000u) && rp2350_pll_offset(addr, &pll, &reg))
            return emu->rp2350_hw->rp2350_pll[pll][reg] | (!reg && rp2350_pll_lock(emu, pll) ? 0x80000000u : 0);
        if (addr >= 0x40010030u && addr < 0x40010078u && !(addr & 3u)) {
            uint32_t word = (addr - 0x40010030u) >> 2;
            uint32_t clock = word / 3u, field = word % 3u;
            uint32_t control = emu->rp2350_hw->rp2350_clocks[clock][0];
            if (field < 2) return emu->rp2350_hw->rp2350_clocks[clock][field];
            if (clock == 0) {
                uint32_t source = control & 3u;
                if (source == 0 || (source == 2 && (rp2350_xosc_status(emu) & 0x80000000u))) return 1u << source;
                return 0;
            }
            if (clock == 1 && (control & 1u))
                return !(control & 0xe0u) && rp2350_pll_lock(emu, 0) && !(emu->rp2350_hw->rp2350_pll[0][1] & 8u) ? 2 : 0;
            return 1;
        }
        if (addr == 0xd0000004u) {
            uint32_t pins = 0;
            for (unsigned pin = 0; pin < 30; ++pin) pins |= rp2350_gpio_input(emu, pin) << pin;
            return pins;
        }
        if (addr >= 0xd0000000u && addr < 0xd0000180u) {
            uint64_t value = 0;
            if (rp2350_sio_compat(emu, core, EMU_READ, addr, &value) == EMU_OK) return (uint32_t)value;
        }
        if (addr == 0x40018004u) return emu->rp2350_core1_off;
        if (addr == 0x40020000u) return emu->rp2350_hw->rp2350_reset;
        if (addr == 0x40020004u) return emu->rp2350_hw->rp2350_wdsel;
        if (addr == 0x40020008u) return ~emu->rp2350_hw->rp2350_reset & 0x1fffffffu;
        int dma = rp2350_dma_offset(emu, addr);
        if (dma >= 0 && dma < 0x400) {
            unsigned channel = (unsigned)dma >> 6, field = rp2350_dma_field((unsigned)dma);
            uint32_t busy = field == 3 && (emu->rp2350_hw->rp2350_dma_busy & (1u << channel)) ? 0x4000000u : 0;
            return emu->rp2350_hw->rp2350_dma_channel[channel][field] | busy;
        }
        if (dma == 0x400) return emu->rp2350_hw->rp2350_dma_intr;
        if (dma == 0x450) return 0;
        int pio = rp2350_pio_instance(emu, addr);
        if (pio >= 0) {
            rp2350_pio_t *block = &emu->rp2350_hw->rp2350_pio[pio];
            uint32_t offset = addr & 0x3fffu;
            if (offset == 0x168u) return block->gpio_base;
            if (offset == 0) return block->control;
            if (offset == 4) {
                uint32_t status = 0;
                for (unsigned index = 0; index < 4; ++index) {
                    rp2350_pio_sm_t *sm = &block->sm[index];
                    if (!sm->rx_count) status |= 1u << (8u + index);
                    if (!sm->tx_count) status |= 1u << (24u + index);
                    if (sm->rx_count >= rp2350_pio_fifo_capacity(sm, 0)) status |= 1u << index;
                    if (sm->tx_count >= rp2350_pio_fifo_capacity(sm, 1)) status |= 1u << (16u + index);
                }
                return status;
            }
            if (offset == 8) return block->debug;
            if (offset == 0x3cu) return block->pin_values;
            if (offset == 0x40u) return block->pin_dirs;
            if (offset >= 0x20u && offset < 0x30u && !(offset & 3u)) {
                unsigned index = (offset - 0x20u) / 4u;
                rp2350_pio_sm_t *sm = &block->sm[index];
                if (!sm->rx_count) {
                    block->debug |= 1u << (8u + index);
                    return 0;
                }
                uint32_t word = sm->rx[sm->rx_head];
                sm->rx_head = (sm->rx_head + 1u) & 7u;
                --sm->rx_count;
                return word;
            }
            if (offset == 0xcu) {
                uint32_t levels = 0;
                for (unsigned index = 0; index < 4; ++index)
                    levels |= ((uint32_t)block->sm[index].tx_count | ((uint32_t)block->sm[index].rx_count << 4)) << (8 * index);
                return levels;
            }
            if (offset >= 0xc8u && offset < 0x128u) {
                rp2350_pio_sm_t *sm = &block->sm[(offset - 0xc8u) / 24u];
                uint32_t sm_offset = (offset - 0xc8u) % 24u, mask;
                uint32_t *config = rp2350_pio_sm_config(sm, sm_offset, &mask);
                if (config) return *config;
                if (sm_offset == 12) return sm->pc;
                if (sm_offset == 16) return block->program[sm->pc];
            }
        }
        if (addr == 0x5011004cu) return emu->rp2350_hw->rp2350_sie_ctrl;
        if (!(emu->rp2350_hw->rp2350_reset & (1u << 28))) {
            if (addr == 0x50110048u) {
                emu->rp2350_hw->rp2350_usb_sof_pending = 0;
                return emu->rp2350_hw->rp2350_usb_regs[0x48 / 4];
            }
            if (rp2350_usb_mask(addr) || addr == 0x50110050u || addr == 0x50110058u || addr == 0x50110060u || addr == 0x50110064u)
                return emu->rp2350_hw->rp2350_usb_regs[(addr - 0x50110000u) >> 2];
            if (addr == 0x5011008cu) return rp2350_usb_interrupts(emu);
            if (addr == 0x50110098u) return rp2350_usb_masked_interrupts(emu);
        }
        if (addr == 0x40010084u) return emu->rp2350_hw->rp2350_resus_ctrl;
        if (addr == 0x40048000u) return emu->rp2350_hw->rp2350_xosc_ctrl;
        if (addr == 0x40048004u) return rp2350_xosc_status(emu);
        if (addr == 0x4004800cu) return emu->rp2350_hw->rp2350_xosc_startup;
        if (addr >= 0x400e0000u && addr < 0x400e0400u && !(addr & 3u))
            return mem_load32(emu->rp2350_hw->rp2350_bootram, addr - 0x400e0000u);
        if (addr == 0x400e0808u) return emu->rp2350_hw->rp2350_bootlocks;
        if (addr >= 0x400e080cu && addr <= 0x400e0828u && !(addr & 3u)) {
            uint32_t lock = 1u << ((addr - 0x400e080cu) >> 2);
            uint32_t claimed = emu->rp2350_hw->rp2350_bootlocks & lock;
            emu->rp2350_hw->rp2350_bootlocks &= ~lock;
            return claimed;
        }
    }
    if (rp2350_reject_access(emu, addr, 4, 0, 0)) return 0;
    if (emu->extended_memory && addr < 0x40000000u) {
        uint8_t *memory = extended_ptr(emu, addr, 4, 0);
        return memory ? mem_load32(memory, 0) : 0;
    }
    if (custom_mmio(emu, addr)) return custom_event(emu, CORTEX_EMU_CUSTOM_READ, addr, 4, 0);
    stm32c0_account_bus_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        mm32_account_flash_read(emu, addr);
        if (0) return emu_bitband_read(emu, addr);
        uint32_t sr = emu_periph_read(emu, addr);
        if (sr != PERIPH_NOT_HANDLED) return sr;
        int32_t off = emu_translate_addr(emu, addr);
        if (off < 0 || off >= CORTEX_EMU_MEM_SIZE - 3) return 0;
        return mem_load32(emu->mem, (uint32_t)off);
    }

    if (emu_reject_sram_access(emu, addr, 4)) return 0;
    if (emu_is_bitband(addr)) return emu_bitband_read(emu, addr);
    uint32_t sr = emu_periph_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr >= 0x40000000u && addr < 0x60000000u) return sr;
    if (sr != PERIPH_NOT_HANDLED) return sr;
    int32_t off = emu_translate_addr(emu, addr);
    if (off < 0 || off >= CORTEX_EMU_MEM_SIZE - 3) return 0;
    return mem_load32(emu->mem, (uint32_t)off);
}

void cortex_emu_write8(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu_mpu_reject_data(emu, addr, 1, 1)) return;
    if (addr < 0x40000000u && !emu->machine_watch && !emu->watch_enabled && !emu->profile_active &&
        emu->device_type != CORTEX_EMU_DEVICE_RP2350) {
        uint32_t off = addr - emu->sram_base;
        if (off < emu->sram_size) {
            stm32c0_account_sram_contention(emu);
            mem_store8(emu->sram_ptr, off, (uint8_t)val);
            return;
        }
    }
    uint32_t data = val & 0xffu;
    if (emu->machine_access && addr < 0xe0000000u) {
        if (emu->machine_access(emu->machine_context, addr, 1, 1, &val)) {
            emu->pending_bus_fault = 1;
            emu->pending_bus_fault_addr = addr;
        }
        return;
    }
    if (profile_access(emu, CORTEX_EMU_CUSTOM_WRITE, addr, 1, &data)) return;
    if (rp2350_rom_contains(emu, addr, 1)) return;
    uint8_t *usb = rp2350_usb_ram(emu, addr, 1);
    if (usb) {
        *usb = val;
        return;
    }
    if (rp2350_reject_access(emu, addr, 1, 1, val)) return;
    if (emu->extended_memory && addr < 0x40000000u) {
        uint8_t *memory = extended_ptr(emu, addr, 1, 1);
        if (memory) mem_store8(memory, 0, (uint8_t)val);
        if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
        return;
    }
    if (custom_mmio(emu, addr)) {
        custom_event(emu, CORTEX_EMU_CUSTOM_WRITE, addr, 1, val & 0xFFu);
        return;
    }
    stm32c0_account_bus_write(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr == 0x40023000u) {
        emu_crc_write_data(emu, val & 0xFFu, 8u);
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (0) {
            emu_bitband_write(emu, addr, val);
            return;
        }
        if (emu_periph_write(emu, addr, val)) return;
        if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
        int32_t off = emu_translate_addr(emu, addr);
        if (off < 0 || off >= CORTEX_EMU_MEM_SIZE) return;
        if ((uint32_t)off < CORTEX_EMU_SRAM_OFFSET) return;
        mem_store8(emu->mem, (uint32_t)off, (uint8_t)(val & 0xFF));
        return;
    }

    if (emu_reject_sram_access(emu, addr, 1)) return;
    if (emu_reject_flash_write(emu, addr)) return;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr == 0x4001300cu) {
        emu_spi_write(emu, addr, val & 0xffu);
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr == 0x40023c00u) {
        uint32_t byte = val & 0xffu;
        if (byte & 0xf8u) {
            emu->unhandled_peripheral = addr;
            emu->halted = 1;
        } else
            emu->flash_acr = (emu->flash_acr & ~7u) | byte;
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr >= 0x40000000u && addr < 0x60000000u) {
        emu->unhandled_peripheral = addr;
        emu->halted = 1;
        return;
    }
    if (emu_is_bitband(addr)) {
        emu_bitband_write(emu, addr, val);
        return;
    }
    if (emu_periph_write(emu, addr, val)) return;
    if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
    int32_t off = emu_translate_addr(emu, addr);
    if (off < 0 || off >= CORTEX_EMU_MEM_SIZE) return;
    if ((uint32_t)off < CORTEX_EMU_SRAM_OFFSET) return;
    mem_store8(emu->mem, (uint32_t)off, (uint8_t)(val & 0xFF));
}

void cortex_emu_write16(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu_mpu_reject_data(emu, addr, 2, 1)) return;
    if (addr < 0x40000000u && !emu->machine_watch && !emu->watch_enabled && !emu->profile_active &&
        emu->device_type != CORTEX_EMU_DEVICE_RP2350) {
        uint32_t off = addr - emu->sram_base;
        if (off < emu->sram_size && 2u <= emu->sram_size - off) {
            stm32c0_account_sram_contention(emu);
            mem_store16(emu->sram_ptr, off, (uint16_t)val);
            return;
        }
    }
    uint32_t data = val & 0xffffu;
    if (emu->machine_access && addr < 0xe0000000u) {
        if (emu->machine_access(emu->machine_context, addr, 1, 2, &val)) {
            emu->pending_bus_fault = 1;
            emu->pending_bus_fault_addr = addr;
        }
        return;
    }
    if (profile_access(emu, CORTEX_EMU_CUSTOM_WRITE, addr, 2, &data)) return;
    if (rp2350_rom_contains(emu, addr, 2)) return;
    uint8_t *usb = rp2350_usb_ram(emu, addr, 2);
    if (usb) {
        mem_store16(usb, 0, val);
        return;
    }
    if (rp2350_reject_access(emu, addr, 2, 1, val)) return;
    if (emu->extended_memory && addr < 0x40000000u) {
        uint8_t *memory = extended_ptr(emu, addr, 2, 1);
        if (memory) mem_store16(memory, 0, (uint16_t)val);
        if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
        return;
    }
    if (custom_mmio(emu, addr)) {
        custom_event(emu, CORTEX_EMU_CUSTOM_WRITE, addr, 2, val & 0xFFFFu);
        return;
    }
    stm32c0_account_bus_write(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && addr == 0x40023000u) {
        emu_crc_write_data(emu, val & 0xFFFFu, 16u);
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        uint32_t flash_offset = addr - emu->flash_base;
        if (flash_offset < emu->flash_size) {
            emu_mm32_flash_program16(emu, flash_offset, (uint16_t)val);
            return;
        }
        if (0) {
            emu_bitband_write(emu, addr, val);
            return;
        }
        if (emu_periph_write(emu, addr, val)) return;
        if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
        int32_t off = emu_translate_addr(emu, addr);
        if (off < 0 || off >= CORTEX_EMU_MEM_SIZE - 1) return;
        if ((uint32_t)off < CORTEX_EMU_SRAM_OFFSET) return;
        mem_store16(emu->mem, (uint32_t)off, (uint16_t)(val & 0xFFFF));
        return;
    }

    if (emu_reject_sram_access(emu, addr, 2)) return;
    if (emu_reject_flash_write(emu, addr)) return;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && addr >= 0x40000000u && addr < 0x60000000u) {
        emu->unhandled_peripheral = addr;
        emu->halted = 1;
        return;
    }
    if (emu_is_bitband(addr)) {
        emu_bitband_write(emu, addr, val);
        return;
    }
    if (emu_periph_write(emu, addr, val)) return;
    if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
    int32_t off = emu_translate_addr(emu, addr);
    if (off < 0 || off >= CORTEX_EMU_MEM_SIZE - 1) return;
    if ((uint32_t)off < CORTEX_EMU_SRAM_OFFSET) return;
    mem_store16(emu->mem, (uint32_t)off, (uint16_t)(val & 0xFFFF));
}

void cortex_emu_write32(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    if (emu_mpu_reject_data(emu, addr, 4, 1)) return;
    if (addr < 0x40000000u && !emu->machine_watch && !emu->watch_enabled && !emu->profile_active &&
        emu->device_type != CORTEX_EMU_DEVICE_RP2350) {
        uint32_t off = addr - emu->sram_base;
        if (off < emu->sram_size && 4u <= emu->sram_size - off) {
            stm32c0_account_sram_contention(emu);
            mem_store32(emu->sram_ptr, off, val);
            return;
        }
    }
    if (emu->machine_access && addr < 0xe0000000u) {
        if (emu->machine_access(emu->machine_context, addr, 1, 4, &val)) {
            emu->pending_bus_fault = 1;
            emu->pending_bus_fault_addr = addr;
        }
        return;
    }
    if (profile_access(emu, CORTEX_EMU_CUSTOM_WRITE, addr, 4, &val)) return;
    if (rp2350_rom_contains(emu, addr, 4)) return;
    uint8_t *usb = rp2350_usb_ram(emu, addr, 4);
    if (usb) {
        mem_store32(usb, 0, val);
        return;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        cortex_emu_t *cpu = emu;
        uint32_t core = cpu->rp2350_owner != NULL;
        cortex_emu_t *emu = core ? cpu->rp2350_owner : cpu;
        uint32_t normal = addr & ~0x3000u;
        uint32_t pll, reg;
        if (normal == RP2350_WATCHDOG_CTRL) {
            uint32_t control = rp2350_atomic_write(addr, emu->rp2350_hw->rp2350_watchdog_ctrl, val);
            emu->rp2350_hw->rp2350_watchdog_ctrl = control & 0x47000000u;
            if (control & 0x80000000u) emu->rp2350_hw->rp2350_watchdog_pending = 2;
            return;
        }
        if (normal == RP2350_WATCHDOG_LOAD) {
            emu->rp2350_hw->rp2350_watchdog_time = val & 0xffffffu;
            if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
            return;
        }
        if (normal == RP2350_PSM_WDSEL) {
            emu->rp2350_hw->rp2350_watchdog_select = rp2350_atomic_write(addr, emu->rp2350_hw->rp2350_watchdog_select, val) & 0x01ffffffu;
            return;
        }
        if (normal >= RP2350_WATCHDOG_SCRATCH && normal < RP2350_WATCHDOG_SCRATCH + 32u && !(addr & 3u)) {
            uint32_t *scratch = &emu->rp2350_hw->rp2350_watchdog_scratch[(normal - RP2350_WATCHDOG_SCRATCH) / 4u];
            *scratch = rp2350_atomic_write(addr, *scratch, val);
            return;
        }
        if (addr >= 0xd0000000u && addr < 0xd0000180u) {
            uint64_t value = val;
            if (rp2350_sio_compat(emu, core, EMU_WRITE, addr, &value) == EMU_OK) return;
        }
        if (normal == 0x40018004u && !core && !(val & ~0x01000000u)) {
            uint32_t previous = emu->rp2350_core1_off;
            emu->rp2350_core1_off = rp2350_atomic_write(addr, previous, val);
            emu->production_dirty = 1;
            if (emu->rp2350_core1_off || !previous || !cortex_emu_start_rp2350_core1(emu, emu->rp2350_core1_entry)) return;
        }
        if (normal >= 0x40028004u && normal <= 0x400280ecu && (normal & 7u) == 4u) {
            uint32_t *ctrl = &emu->rp2350_hw->rp2350_gpio_ctrl[(normal - 0x40028004u) / 8];
            *ctrl = rp2350_atomic_write(addr, *ctrl, val) & 0x3003f01fu;
            return;
        }
        if (normal >= 0x40038004u && normal <= 0x40038078u && (normal & 3u) == 0) {
            uint32_t *pad = &emu->rp2350_hw->rp2350_gpio_pad[(normal - 0x40038004u) / 4];
            *pad = rp2350_atomic_write(addr, *pad, val) & 0x1ffu;
            return;
        }
        if (addr == 0xe000e008u && !(val & ~0x20000000u)) {
            cpu->rp2350_actlr = val;
            return;
        }
        if (addr == 0xe000ed88u) {
            cpu->fpu_cpacr = val & 0x00f0ffffu;
            return;
        }
        if (addr == 0xe000ed10u) {
            cpu->rp2350_scr = val & 0x16u;
            return;
        }
        if (addr == 0xe000ed94u) {
            cpu->rp2350_mpu_ctrl = val & 7u;
            return;
        }
        if (addr == 0xe000ed98u && val < 8u) {
            cpu->rp2350_mpu_rnr = val;
            return;
        }
        if (addr == 0xe000ed9cu) {
            cpu->rp2350_mpu_rbar[cpu->rp2350_mpu_rnr] = val;
            return;
        }
        if (addr == 0xe000eda0u) {
            cpu->rp2350_mpu_rlar[cpu->rp2350_mpu_rnr] = val;
            return;
        }
        if (addr >= 0xe000e010u && addr <= 0xe000e01cu && !(addr & 3u)) {
            emu_systick_write(cpu, addr, val);
            return;
        }
        if (rp2350_nvic_word(addr)) {
            emu_nvic_write(cpu, addr, addr >= 0xe000e400u ? val & 0xf0f0f0f0u : val);
            return;
        }
        if (addr == 0x400b0020u || addr == 0x400b8020u) {
            emu->rp2350_hw->rp2350_timer_armed[(addr >> 15) & 1u] &= ~(val & 0xfu);
            return;
        }
        if ((normal & 0xfffff000u) == 0x400b0000u || (normal & 0xfffff000u) == 0x400b8000u) {
            unsigned timer = (normal >> 15) & 1u, offset = normal & 0xfffu;
            if (offset >= 0x10u && offset <= 0x1cu) {
                unsigned alarm = (offset - 0x10u) / 4u;
                uint32_t *target = &emu->rp2350_hw->rp2350_timer_alarm[timer][alarm];
                *target = rp2350_atomic_write(addr, *target, val);
                emu->rp2350_hw->rp2350_timer_armed[timer] |= 1u << alarm;
                return;
            }
            if (offset == 0x3cu && addr == normal) {
                emu->rp2350_hw->rp2350_timer_intr[timer] &= ~(val & 0xfu);
                return;
            }
            if (offset == 0x44u) {
                uint32_t *force = &emu->rp2350_hw->rp2350_timer_intf[timer];
                *force = rp2350_atomic_write(addr, *force, val) & 0xfu;
                return;
            }
        }
        if (normal == 0x400b0040u || normal == 0x400b8040u) {
            uint32_t *value = &emu->rp2350_hw->rp2350_timer_inte[(addr >> 15) & 1u];
            *value = rp2350_atomic_write(addr, *value, val) & 0xfu;
            return;
        }
        if (rp2350_pll_offset(addr, &pll, &reg)) {
            static const uint32_t masks[] = {0x13fu, 0x2du, 0xfffu, 0x77000u};
            uint32_t *value = &emu->rp2350_hw->rp2350_pll[pll][reg];
            if (!(emu->rp2350_hw->rp2350_reset & (1u << (14 + pll)))) {
                uint32_t next = rp2350_atomic_write(addr, *value, val) & masks[reg];
                if (reg < 3 && next != *value && (reg != 1 || ((next ^ *value) & 0x21u)))
                    emu->rp2350_hw->rp2350_pll_changed_at[pll] = emu->total_cycles;
                *value = next;
            }
            return;
        }
        if (normal >= 0x40010030u && normal < 0x40010078u && !(addr & 3u)) {
            uint32_t word = (normal - 0x40010030u) >> 2;
            if (word % 3u < 2) {
                uint32_t *value = &emu->rp2350_hw->rp2350_clocks[word / 3u][word % 3u];
                *value = rp2350_atomic_write(addr, *value, val);
                return;
            }
        }
        if (normal >= 0x40108000u && normal < 0x40108048u && !(addr & 3u)) {
            uint32_t word = (normal - 0x40108000u) >> 2;
            if (word % 3u < 2) {
                uint32_t *value = &emu->rp2350_hw->rp2350_ticks[word / 3u][word % 3u];
                *value = rp2350_atomic_write(addr, *value, val) & (word % 3u == 0 ? 1u : 0x1ffu);
                if (word / 3u == 4u) emu->rp2350_hw->rp2350_watchdog_phase = 0;
                return;
            }
        }
        if (normal == 0x40010084u && val == 0) {
            emu->rp2350_hw->rp2350_resus_ctrl = rp2350_atomic_write(addr, emu->rp2350_hw->rp2350_resus_ctrl, val);
            return;
        }
        if (normal == 0x40048000u) {
            uint32_t next = rp2350_atomic_write(addr, emu->rp2350_hw->rp2350_xosc_ctrl, val) & 0xffffffu;
            if ((next & 0xfffu) == 0xaa0u && (!(next >> 12) || (next >> 12) == 0xfabu || (next >> 12) == 0xd1eu)) {
                if ((next >> 12) == 0xfabu && (emu->rp2350_hw->rp2350_xosc_ctrl >> 12) != 0xfabu)
                    emu->rp2350_hw->rp2350_xosc_enabled_at = emu->total_cycles;
                emu->rp2350_hw->rp2350_xosc_ctrl = next;
                return;
            }
        }
        if (normal == 0x4004800cu) {
            emu->rp2350_hw->rp2350_xosc_startup = rp2350_atomic_write(addr, emu->rp2350_hw->rp2350_xosc_startup, val) & 0x103fffu;
            return;
        }
        if (normal == 0x40020000u) {
            uint32_t previous = emu->rp2350_hw->rp2350_reset;
            emu->rp2350_hw->rp2350_reset = rp2350_atomic_write(addr, previous, val) & 0x1fffffffu;
            if ((emu->rp2350_hw->rp2350_reset & ~previous) & (1u << 28)) rp2350_usb_reset(emu);
            if ((emu->rp2350_hw->rp2350_reset & ~previous) & 4u) rp2350_dma_reset(emu);
            for (unsigned pio = 0; pio < 3; ++pio) {
                if ((emu->rp2350_hw->rp2350_reset & ~previous) & (1u << (11 + pio))) rp2350_pio_reset(&emu->rp2350_hw->rp2350_pio[pio]);
            }
            for (pll = 0; pll < 2; pll++) {
                if ((emu->rp2350_hw->rp2350_reset & ~previous) & (1u << (14 + pll))) {
                    emu->rp2350_hw->rp2350_pll[pll][0] = 1;
                    emu->rp2350_hw->rp2350_pll[pll][1] = 0x2du;
                    emu->rp2350_hw->rp2350_pll[pll][2] = 0;
                    emu->rp2350_hw->rp2350_pll[pll][3] = 0x77000u;
                }
            }
            return;
        }
        if (normal == 0x40020004u) {
            emu->rp2350_hw->rp2350_wdsel = rp2350_atomic_write(addr, emu->rp2350_hw->rp2350_wdsel, val) & 0x1fffffffu;
            return;
        }
        int pio = rp2350_pio_instance(emu, addr);
        uint32_t pio_register = addr & 0xfffu;
        if (pio >= 0) {
            rp2350_pio_t *block = &emu->rp2350_hw->rp2350_pio[pio];
            if (pio_register == 0x168u) {
                block->gpio_base = rp2350_atomic_write(addr, block->gpio_base, val) & 0x10u;
                return;
            }
            if (pio_register == 0 && !(val & ~0x07ff0fffu)) {
                uint32_t next = rp2350_atomic_write(addr, block->control, val);
                block->control = next & 15u;
                for (unsigned index = 0; index < 4; ++index) {
                    rp2350_pio_sm_t *sm = &block->sm[index];
                    if (next & (0x10u << index)) sm->isr = sm->shift_count = sm->delay = 0;
                    if (next & (0x100u << index)) sm->phase = 0;
                }
                for (unsigned direction = 0; direction < 2; ++direction) {
                    rp2350_pio_t *neighbor = &emu->rp2350_hw->rp2350_pio[(pio + 2u - direction) % 3u];
                    unsigned mask = (next >> (16u + 4u * direction)) & 15u;
                    if (next & (1u << 25))
                        neighbor->control &= ~mask;
                    else if (next & (1u << 24))
                        neighbor->control |= mask;
                    if (next & (1u << 26)) {
                        for (unsigned index = 0; index < 4; ++index)
                            if (mask & (1u << index)) neighbor->sm[index].phase = 0;
                    }
                }
                return;
            }
            if (pio_register == 8 && (addr & 0x3000u) == 0) {
                block->debug &= ~val;
                return;
            }
            if (pio_register >= 0x10u && pio_register < 0x20u && (addr & 0x3000u) == 0) {
                unsigned index = (pio_register - 0x10u) / 4u;
                rp2350_pio_sm_t *sm = &block->sm[index];
                if (sm->tx_count < rp2350_pio_fifo_capacity(sm, 1))
                    sm->tx[(sm->tx_head + sm->tx_count++) & 7u] = val;
                else
                    block->debug |= 1u << (16u + index);
                return;
            }
            if (pio_register >= 0x48u && pio_register < 0xc8u) {
                uint16_t *instruction = &block->program[(pio_register - 0x48u) / 4u];
                *instruction = (uint16_t)rp2350_atomic_write(addr, *instruction, val);
                return;
            }
            if (pio_register >= 0xc8u && pio_register < 0x128u) {
                rp2350_pio_sm_t *sm = &block->sm[(pio_register - 0xc8u) / 24u];
                uint32_t sm_offset = (pio_register - 0xc8u) % 24u, mask;
                uint32_t *config = rp2350_pio_sm_config(sm, sm_offset, &mask);
                if (config) {
                    uint32_t next = rp2350_atomic_write(addr, *config, val) & mask;
                    if (sm_offset == 8 && ((next ^ *config) >> 30)) sm->tx_head = sm->rx_head = sm->tx_count = sm->rx_count = 0;
                    *config = next;
                    return;
                }
                if (sm_offset == 16 && val <= 31u && (addr & 0x3000u) == 0) {
                    sm->pc = val;
                    return;
                }
                if (sm_offset == 16 && (val & ~0x9fu) == 0xe000u && (addr & 0x3000u) == 0) {
                    rp2350_pio_set_pins(val & 0x80u ? &block->pin_dirs : &block->pin_values, sm, val & 31u);
                    return;
                }
            }
        }
        int dma = rp2350_dma_offset(emu, addr);
        if (dma >= 0 && dma < 0x400) {
            unsigned channel = (unsigned)dma >> 6, field = rp2350_dma_field((unsigned)dma);
            uint32_t *regs = emu->rp2350_hw->rp2350_dma_channel[channel];
            uint32_t next = rp2350_atomic_write(addr, regs[field], val);
            if (field == 3) next &= 0x03ffffffu;
            if (field == 2) regs[4] = next;
            if (field != 2 || !(emu->rp2350_hw->rp2350_dma_busy & (1u << channel))) regs[field] = next;
            if (((unsigned)dma & 15u) == 12u && (addr & 0x3000u) == 0 && val) rp2350_dma_trigger(emu, channel);
            return;
        }
        if (dma == 0x400 && (addr & 0x3000u) == 0) {
            emu->rp2350_hw->rp2350_dma_intr &= ~val;
            return;
        }
        if (dma >= 0x404 && dma <= 0x434 && ((dma - 0x404) & 15) == 0) {
            uint32_t *inte = &emu->rp2350_hw->rp2350_dma_inte[(dma - 0x404) / 16];
            *inte = rp2350_atomic_write(addr, *inte, val) & 0xffffu;
            return;
        }
        if (dma == 0x450 && (addr & 0x3000u) == 0) {
            for (unsigned channel = 0; channel < 16; ++channel)
                if (val & (1u << channel)) rp2350_dma_trigger(emu, channel);
            return;
        }
        if (dma == 0x464 && (addr & 0x3000u) == 0) {
            emu->rp2350_hw->rp2350_dma_busy &= ~val;
            return;
        }
        if (normal == 0x5011004cu && addr == 0x5011204cu && val == 0x40000u) {
            emu->rp2350_hw->rp2350_sie_ctrl = rp2350_atomic_write(addr, emu->rp2350_hw->rp2350_sie_ctrl, val);
            return;
        }
        if (!(emu->rp2350_hw->rp2350_reset & (1u << 28))) {
            uint32_t mask = rp2350_usb_mask(normal);
            if (mask) {
                uint32_t *value = &emu->rp2350_hw->rp2350_usb_regs[(normal - 0x50110000u) >> 2];
                *value = rp2350_atomic_write(addr, *value, val) & mask;
                return;
            }
            if (normal == 0x5011004cu) {
                emu->rp2350_hw->rp2350_sie_ctrl = rp2350_atomic_write(addr, emu->rp2350_hw->rp2350_sie_ctrl, val) & 0x7f0fbf5fu;
                return;
            }
            if ((addr == 0x50113050u || addr == 0x50110050u) && !(val & ~0xff8f1f1du)) {
                emu->rp2350_hw->rp2350_usb_regs[0x50 / 4] &= ~val;
                return;
            }
            if (addr == 0x50113058u || addr == 0x50110058u) {
                emu->rp2350_hw->rp2350_usb_regs[0x58 / 4] &= ~val;
                return;
            }
            if (normal == 0x50110060u) {
                uint32_t *abort = &emu->rp2350_hw->rp2350_usb_regs[0x60 / 4];
                uint32_t next = rp2350_atomic_write(addr, *abort, val);
                emu->rp2350_hw->rp2350_usb_regs[0x64 / 4] |= next & ~*abort;
                *abort = next;
                return;
            }
            if (addr == 0x50113064u || addr == 0x50110064u) {
                emu->rp2350_hw->rp2350_usb_regs[0x64 / 4] &= ~val;
                return;
            }
        }
        if (addr >= 0x400e0000u && addr < 0x400e0400u && !(addr & 3u)) {
            mem_store32(emu->rp2350_hw->rp2350_bootram, addr - 0x400e0000u, val);
            return;
        }
        if (addr >= 0x400e080cu && addr <= 0x400e0828u && !(addr & 3u)) {
            emu->rp2350_hw->rp2350_bootlocks |= 1u << ((addr - 0x400e080cu) >> 2);
            return;
        }
    }
    if (rp2350_reject_access(emu, addr, 4, 1, val)) return;
    if (emu->extended_memory && addr < 0x40000000u) {
        uint8_t *memory = extended_ptr(emu, addr, 4, 1);
        if (memory) mem_store32(memory, 0, val);
        if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
        return;
    }
    if (custom_mmio(emu, addr)) {
        custom_event(emu, CORTEX_EMU_CUSTOM_WRITE, addr, 4, val);
        return;
    }
    stm32c0_account_bus_write(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (0) {
            emu_bitband_write(emu, addr, val);
            return;
        }
        if (emu_periph_write(emu, addr, val)) return;
        if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
        int32_t off = emu_translate_addr(emu, addr);
        if (off < 0 || off >= CORTEX_EMU_MEM_SIZE - 3) return;
        if ((uint32_t)off < CORTEX_EMU_SRAM_OFFSET) return;
        mem_store32(emu->mem, (uint32_t)off, val);
        return;
    }

    if (emu_reject_sram_access(emu, addr, 4)) return;
    if (emu_reject_flash_write(emu, addr)) return;
    if (emu_is_bitband(addr)) {
        emu_bitband_write(emu, addr, val);
        return;
    }
    if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0) &&
        (addr < emu->flash_size || (addr >= emu->flash_base && addr - emu->flash_base < emu->flash_size))) {
        emu_flash_program32(emu, addr, val);
        return;
    }
    if (emu_periph_write(emu, addr, val)) return;
    if (emu->watch_enabled && addr == emu->watch_addr) emu->watch_triggered = 1;
    int32_t off = emu_translate_addr(emu, addr);
    if (off < 0 || off >= CORTEX_EMU_MEM_SIZE - 3) return;
    if ((uint32_t)off < CORTEX_EMU_SRAM_OFFSET) return;
    mem_store32(emu->mem, (uint32_t)off, val);
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Opt-in WCET Profiler (routines, ISRs, loops, indirect edges)
 * ═══════════════════════════════════════════════════════════════════════ */

static void wcet_record_routine(cortex_emu_t *emu, uint32_t entry_pc, uint16_t exception_num, uint8_t is_isr, uint64_t inclusive,
                                uint64_t self_cycles) {
    uint32_t inc32 = inclusive > UINT32_MAX ? UINT32_MAX : (uint32_t)inclusive;
    uint32_t self32 = self_cycles > UINT32_MAX ? UINT32_MAX : (uint32_t)self_cycles;
    for (uint32_t i = 0; i < emu->wcet_routine_count; i++) {
        wcet_routine_t *r = &emu->wcet_routines[i];
        if (r->entry_pc == entry_pc && r->exception_num == exception_num) {
            r->call_count++;
            if (inc32 < r->min_cycles) r->min_cycles = inc32;
            if (inc32 > r->max_cycles) r->max_cycles = inc32;
            if (self32 > r->max_self_cycles) r->max_self_cycles = self32;
            r->total_cycles += inclusive;
            return;
        }
    }
    if (emu->wcet_routine_count < WCET_MAX_ROUTINES) {
        wcet_routine_t *r = &emu->wcet_routines[emu->wcet_routine_count++];
        r->entry_pc = entry_pc;
        r->call_count = 1u;
        r->min_cycles = inc32;
        r->max_cycles = inc32;
        r->max_self_cycles = self32;
        r->total_cycles = inclusive;
        r->exception_num = exception_num;
        r->is_isr = is_isr;
    }
}

static void wcet_record_isr_callee(cortex_emu_t *emu, uint16_t exc_num, uint32_t callee_pc) {
    if (!exc_num) return;
    for (uint32_t i = 0; i < emu->wcet_isr_callee_count; i++) {
        if (emu->wcet_isr_callees[i].exc_num == exc_num && emu->wcet_isr_callees[i].callee_pc == callee_pc) return;
    }
    if (emu->wcet_isr_callee_count < WCET_MAX_ISR_CALLEES) {
        wcet_isr_callee_t *entry = &emu->wcet_isr_callees[emu->wcet_isr_callee_count++];
        entry->callee_pc = callee_pc;
        entry->exc_num = exc_num;
        entry->reserved = 0u;
    }
}

static void wcet_record_edge(cortex_emu_t *emu, uint32_t src_pc, uint32_t dst_pc) {
    for (uint32_t i = 0; i < emu->wcet_edge_count; i++) {
        if (emu->wcet_edges[i].src_pc == src_pc && emu->wcet_edges[i].dst_pc == dst_pc) {
            emu->wcet_edges[i].count++;
            return;
        }
    }
    if (emu->wcet_edge_count < WCET_MAX_EDGES) {
        wcet_edge_t *e = &emu->wcet_edges[emu->wcet_edge_count++];
        e->src_pc = src_pc;
        e->dst_pc = dst_pc;
        e->count = 1u;
    }
}

static void wcet_close_loop(wcet_loop_t *loop, uint32_t iters) {
    loop->exec_count++;
    if (loop->exec_count == 1u || iters < loop->min_iters) loop->min_iters = iters;
    if (iters > loop->max_iters) loop->max_iters = iters;
    loop->total_iters += iters;
    loop->active_iters = 0u;
    loop->active_depth = 0u;
}

static void wcet_close_loops_for_depth(cortex_emu_t *emu, uint32_t depth) {
    for (uint32_t i = 0; i < emu->wcet_loop_count; i++) {
        wcet_loop_t *l = &emu->wcet_loops[i];
        if (l->active_iters > 0u && l->active_depth >= depth) {
            wcet_close_loop(l, l->active_iters);
        }
    }
}

void emu_wcet_on_exception_enter(cortex_emu_t *emu, int32_t exc_num, uint32_t handler_pc) {
    if (emu->wcet_stack_depth >= WCET_CALL_STACK_MAX) return;
    wcet_frame_t *frame = &emu->wcet_stack[emu->wcet_stack_depth++];
    frame->entry_pc = handler_pc;
    frame->return_pc = 0u;
    frame->start_cycle = emu->total_cycles;
    frame->child_cycles = 0u;
    frame->exception_num = (uint16_t)(exc_num & 0x1FF);
    frame->is_isr = 1u;
}

void emu_wcet_on_exception_exit(cortex_emu_t *emu) {
    while (emu->wcet_stack_depth > 0u) {
        wcet_close_loops_for_depth(emu, emu->wcet_stack_depth);
        wcet_frame_t frame = emu->wcet_stack[--emu->wcet_stack_depth];
        uint64_t end_cycle = emu->total_cycles + emu->exception_return_penalty;
        uint64_t inclusive = end_cycle >= frame.start_cycle ? (end_cycle - frame.start_cycle) : 0u;
        uint64_t self_cycles = inclusive >= frame.child_cycles ? (inclusive - frame.child_cycles) : 0u;
        wcet_record_routine(emu, frame.entry_pc, frame.exception_num, frame.is_isr, inclusive, self_cycles);
        if (emu->wcet_stack_depth > 0u) emu->wcet_stack[emu->wcet_stack_depth - 1u].child_cycles += inclusive;
        if (frame.is_isr) break;
    }
}

static void emu_wcet_on_step(cortex_emu_t *emu, uint32_t pc, uint32_t hw, uint32_t hw2, int is_thumb32, uint32_t next_pc) {
    int is_call = 0;
    if (is_thumb32) {
        if ((hw & 0xF800u) == 0xF000u && (hw2 & 0xD000u) == 0xD000u) is_call = 1; /* BL */
    } else {
        if ((hw & 0xFF87u) == 0x4780u) {
            is_call = 1; /* BLX Rm */
            wcet_record_edge(emu, pc, next_pc);
        } else if ((hw & 0xFF87u) == 0x4700u) {
            uint32_t rm = (hw >> 3) & 0xFu;
            if (rm != 14u) wcet_record_edge(emu, pc, next_pc); /* Indirect BX Rm */
        }
    }

    if (is_call) {
        if (emu->active_exception > 0) wcet_record_isr_callee(emu, (uint16_t)(emu->active_exception & 0x1FF), next_pc);
        if (emu->wcet_stack_depth < WCET_CALL_STACK_MAX) {
            wcet_frame_t *frame = &emu->wcet_stack[emu->wcet_stack_depth++];
            frame->entry_pc = next_pc;
            frame->return_pc = pc + (is_thumb32 ? 4u : 2u);
            frame->start_cycle = emu->total_cycles;
            frame->child_cycles = 0u;
            frame->exception_num = 0u;
            frame->is_isr = 0u;
        }
        return;
    }

    if (emu->wcet_stack_depth > 0u) {
        wcet_frame_t *top = &emu->wcet_stack[emu->wcet_stack_depth - 1u];
        if (!top->is_isr && next_pc == top->return_pc) {
            wcet_close_loops_for_depth(emu, emu->wcet_stack_depth);
            wcet_frame_t frame = emu->wcet_stack[--emu->wcet_stack_depth];
            uint64_t inclusive = emu->total_cycles >= frame.start_cycle ? (emu->total_cycles - frame.start_cycle) : 0u;
            uint64_t self_cycles = inclusive >= frame.child_cycles ? (inclusive - frame.child_cycles) : 0u;
            wcet_record_routine(emu, frame.entry_pc, 0u, 0u, inclusive, self_cycles);
            if (emu->wcet_stack_depth > 0u) emu->wcet_stack[emu->wcet_stack_depth - 1u].child_cycles += inclusive;
            return;
        }
    }

    int is_return_insn = (!is_thumb32 && ((hw & 0xFFF8u) == 0x4770u || (hw & 0xFF00u) == 0xBD00u)) ||
                         (is_thumb32 && (hw & 0xFFD0u) == 0xE890u && (hw2 & 0x8000u) != 0u);
    if (is_return_insn) {
        wcet_close_loops_for_depth(emu, emu->wcet_stack_depth);
        return;
    }

    if (next_pc <= pc && next_pc != pc) {
        for (uint32_t i = 0; i < emu->wcet_loop_count; i++) {
            wcet_loop_t *l = &emu->wcet_loops[i];
            if (l->branch_pc == pc && l->target_pc == next_pc) {
                if (l->active_iters == 0u) l->active_depth = emu->wcet_stack_depth;
                l->active_iters++;
                return;
            }
        }
        if (emu->wcet_loop_count < WCET_MAX_LOOPS) {
            wcet_loop_t *l = &emu->wcet_loops[emu->wcet_loop_count++];
            l->branch_pc = pc;
            l->target_pc = next_pc;
            l->exec_count = 0u;
            l->min_iters = 0u;
            l->max_iters = 0u;
            l->total_iters = 0u;
            l->active_iters = 1u;
            l->active_depth = emu->wcet_stack_depth;
        }
    } else if (next_pc > pc) {
        for (uint32_t i = 0; i < emu->wcet_loop_count; i++) {
            wcet_loop_t *l = &emu->wcet_loops[i];
            if (l->branch_pc == pc && l->active_iters > 0u) {
                wcet_close_loop(l, l->active_iters + 1u);
                return;
            }
        }
    }
}

void cortex_emu_wcet_reset(cortex_emu_t *emu) {
    if (!emu) return;
    emu->wcet_routine_count = 0u;
    emu->wcet_loop_count = 0u;
    emu->wcet_edge_count = 0u;
    emu->wcet_isr_callee_count = 0u;
    emu->wcet_stack_depth = 0u;
}

void cortex_emu_set_wcet_enabled(cortex_emu_t *emu, uint32_t enabled) {
    if (!emu) return;
    emu->wcet_enabled = enabled ? 1u : 0u;
    if (enabled) cortex_emu_wcet_reset(emu);
}

uint32_t cortex_emu_wcet_routine_count(const cortex_emu_t *emu) { return emu ? emu->wcet_routine_count : 0u; }

uint32_t cortex_emu_wcet_routine_get(const cortex_emu_t *emu, uint32_t index, uint32_t field) {
    if (!emu || index >= emu->wcet_routine_count) return 0u;
    const wcet_routine_t *r = &emu->wcet_routines[index];
    switch (field) {
        case 0u: return r->entry_pc;
        case 1u: return r->call_count;
        case 2u: return r->min_cycles;
        case 3u: return r->max_cycles;
        case 4u: return r->max_self_cycles;
        case 5u: return (uint32_t)(r->total_cycles & 0xFFFFFFFFu);
        case 6u: return (uint32_t)(r->total_cycles >> 32);
        case 7u: return r->exception_num;
        default: return 0u;
    }
}

uint32_t cortex_emu_wcet_loop_count(const cortex_emu_t *emu) { return emu ? emu->wcet_loop_count : 0u; }

uint32_t cortex_emu_wcet_loop_get(const cortex_emu_t *emu, uint32_t index, uint32_t field) {
    if (!emu || index >= emu->wcet_loop_count) return 0u;
    const wcet_loop_t *l = &emu->wcet_loops[index];
    uint32_t max_it = l->active_iters > l->max_iters ? l->active_iters : l->max_iters;
    switch (field) {
        case 0u: return l->branch_pc;
        case 1u: return l->target_pc;
        case 2u: return l->exec_count;
        case 3u: return l->min_iters;
        case 4u: return max_it;
        case 5u: return l->total_iters + l->active_iters;
        default: return 0u;
    }
}

uint32_t cortex_emu_wcet_edge_count(const cortex_emu_t *emu) { return emu ? emu->wcet_edge_count : 0u; }

uint32_t cortex_emu_wcet_edge_get(const cortex_emu_t *emu, uint32_t index, uint32_t field) {
    if (!emu || index >= emu->wcet_edge_count) return 0u;
    const wcet_edge_t *e = &emu->wcet_edges[index];
    switch (field) {
        case 0u: return e->src_pc;
        case 1u: return e->dst_pc;
        case 2u: return e->count;
        default: return 0u;
    }
}

uint32_t cortex_emu_wcet_isr_callee_count(const cortex_emu_t *emu) { return emu ? emu->wcet_isr_callee_count : 0u; }

uint32_t cortex_emu_wcet_isr_callee_get(const cortex_emu_t *emu, uint32_t index, uint32_t field) {
    if (!emu || index >= emu->wcet_isr_callee_count) return 0u;
    const wcet_isr_callee_t *entry = &emu->wcet_isr_callees[index];
    switch (field) {
        case 0u: return entry->exc_num;
        case 1u: return entry->callee_pc;
        default: return 0u;
    }
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Execution Loop (step / run)
 * ═══════════════════════════════════════════════════════════════════════ */

static int rp2350_can_execute(const cortex_emu_t *emu, uint32_t pc) {
    if (!(emu->rp2350_mpu_ctrl & 1u)) return 1;
    unsigned matches = 0;
    for (unsigned region = 0; region < 8; ++region) {
        uint32_t base = emu->rp2350_mpu_rbar[region];
        uint32_t limit = emu->rp2350_mpu_rlar[region];
        if ((limit & 1u) && pc >= (base & ~31u) && pc <= (limit | 31u)) {
            if (base & 1u) return 0;
            ++matches;
        }
    }
    return matches == 1 || (!matches && (emu->rp2350_mpu_ctrl & 4u) && !(emu->control & 1u));
}

static uint32_t step_cpu(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (emu->halted || emu->lockup) return 0;
        if (emu->sleeping) {
            if (emu->nvic_pending & emu->nvic_enabled)
                emu->sleeping = 0;
            else if (emu->nvic_pending & 0x80000000u)
                emu->sleeping = 0;
            else {
                emu_systick_tick(emu, 1);
                emu_timer_tick(emu, 1);
                emu_uart_tick(emu, 1);
                emu_iwdg_tick(emu, 1);
                emu->total_cycles++;
                emu_debug_scope_sample(emu);
                return 1;
            }
        }

        if (emu->core_type <= CORTEX_EMU_CORE_M0PLUS && !(emu->xpsr & 0x01000000u)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);

        int32_t exception_before = emu->active_exception;
        emu_check_pending_interrupts(emu);
        if (emu->core_type <= CORTEX_EMU_CORE_M0PLUS && emu->active_exception != exception_before) {
            /* ARMv6-M exception entry takes 16 core clocks before the first handler
               instruction. Peripherals continue running during stacking. */
            const uint32_t entry_cycles = 16u;
            emu_systick_tick(emu, entry_cycles);
            emu_timer_tick(emu, entry_cycles);
            emu_uart_tick(emu, entry_cycles);
            emu_iwdg_tick(emu, entry_cycles);
            emu->total_cycles += entry_cycles;
            emu_debug_scope_sample(emu);
            return entry_cycles;
        }
        uint32_t pc = emu->regs[15];
        emu->last_pc = pc;

        /* Record PC trace (full 18-word register snapshot is opt-in) */
        emu->pc_trace[emu->pc_trace_idx] = pc;
        if (emu->reg_trace_enabled) {
            int tr_base = emu->pc_trace_idx * TRACE_REGS;
            for (int r = 0; r < 16; r++) emu->reg_trace_data[tr_base + r] = emu->regs[r];
            emu->reg_trace_data[tr_base + 16] = emu->xpsr;
            emu->reg_trace_data[tr_base + 17] = emu->primask;
        }
        emu->pc_trace_idx = (emu->pc_trace_idx + 1) & (PC_TRACE_SIZE - 1);

        /* Validate PC and fetch first halfword */
        uint32_t hw = 0;
        if (!emu_fetch16_fast(emu, pc, &hw)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);
        if (emu->execution_event) {
            emu->execution_event->length = (hw >> 11) >= 0x1D ? 4 : 2;
            emu->execution_event->outcome = EMU_INSN;
        }

        /* Breakpoint check */
        if (emu->breakpoint_count) {
            for (int i = 0; i < emu->breakpoint_count; i++) {
                if (emu->breakpoints[i] == pc) {
                    emu->breakpoint_hit = 1;
                    return 0;
                }
            }
        }

        /* IT block conditional execution */
        int in_it_block = (emu->it_state & 0x0Fu) != 0;
        if (in_it_block) {
            uint32_t cond = emu->it_state >> 4;
            int cond_passed = emu_evaluate_condition(emu, cond);
            emu->it_state = (emu->it_state & 0xE0) | ((emu->it_state << 1) & 0x1F);
            if ((emu->it_state & 0x0F) == 0) emu->it_state = 0;
            if (!cond_passed) {
                if ((hw >> 11) >= 0x1D)
                    emu->regs[15] = pc + 4;
                else
                    emu->regs[15] = pc + 2;
                emu_systick_tick(emu, 1);
                emu_timer_tick(emu, 1);
                emu_uart_tick(emu, 1);
                emu_iwdg_tick(emu, 1);
                emu->total_cycles++;
                emu_debug_scope_sample(emu);
                return 1;
            }
        }

        uint32_t cycles;
        uint32_t hw2 = 0;
        int is_thumb32 = (hw >> 11) >= 0x1D;
        if (is_thumb32) hw2 = cortex_emu_read16(emu, pc + 2);
        emu->instruction_bus_cycles = 0;
        emu->pending_bus_fault = 0;
        emu->in_cpu_exec = 1;
        emu->regs[15] = pc + (is_thumb32 ? 4u : 2u);
        if (is_thumb32)
            cycles = emu_exec_thumb32(emu, hw, hw2);
        else
            cycles = emu_exec_thumb16(emu, hw, in_it_block);
        emu->in_cpu_exec = 0;
        if (emu->pending_bus_fault) {
            emu->pending_bus_fault = 0;
            emu->regs[15] = pc;
            return emu_hard_fault(emu, CORTEX_EMU_FAULT_UNKNOWN);
        }

        if (pc - emu->flash_base < emu->flash_size) {
            uint32_t wait_states = emu->flash_acr & 7u;
            uint32_t next = emu->flash_fetch_last_pc;
            if (next == 0xffffffffu)
                cycles += 1u + 2u * wait_states;
            else if (pc < next)
                cycles += 3u + 3u * wait_states;
            else if (pc != next)
                cycles += 1u + 2u * wait_states;
            emu->flash_fetch_last_pc = pc + (is_thumb32 ? 4u : 2u);
        } else {
            emu->flash_fetch_last_pc = 0xffffffffu;
        }
        cycles += emu->exception_return_penalty + (uint32_t)emu->instruction_bus_cycles;
        emu->exception_return_penalty = 0u;

        emu_systick_tick(emu, cycles);
        emu_flash_tick(emu, cycles);
        emu_timer_tick(emu, cycles);
        emu_uart_tick(emu, cycles);
        emu_iwdg_tick(emu, cycles);
        emu->total_cycles += (uint64_t)cycles;
        if (emu->wcet_enabled) emu_wcet_on_step(emu, pc, hw, hw2, is_thumb32, emu->regs[15]);
        emu_debug_scope_sample(emu);
        return cycles;
    }

    if (emu->halted || emu->lockup) return 0;
    if (emu->sleeping) {
        if ((emu->nvic_pending & emu->nvic_enabled) || (emu->nvic_pending_ext[0] & emu->nvic_enabled_ext[0]) ||
            (emu->nvic_pending_ext[1] & emu->nvic_enabled_ext[1]) || (emu->nvic_pending_ext[2] & emu->nvic_enabled_ext[2]))
            emu->sleeping = 0;
        else if (emu->systick_pending || emu->pendsv_pending)
            emu->sleeping = 0;
        else {
            emu_systick_tick(emu, 1);
            emu_timer_tick(emu, 1);
            emu_uart_tick(emu, 1);
            emu_spi_tick(emu, 1);
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
                emu_adc_tick(emu, 1);
                emu_dma_tick(emu);
            }
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) emu_dma_tick(emu);
            emu->total_cycles++;
            if (emu->profile_active)
                profile_lifecycle(emu, CORTEX_EMU_CUSTOM_TICK, 1);
            else if (emu->device_type == CORTEX_EMU_DEVICE_CUSTOM)
                custom_event(emu, CORTEX_EMU_CUSTOM_TICK, 0, 0, 1);
            return 1;
        }
    }

    if (!(emu->xpsr & 0x01000000u)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);
    if (!(emu->primask & 1u) && !(emu->faultmask & 1u) &&
        ((emu->nvic_pending & emu->nvic_enabled) || emu->systick_pending || emu->pendsv_pending ||
         (emu->nvic_pending_ext[0] & emu->nvic_enabled_ext[0]) || (emu->nvic_pending_ext[1] & emu->nvic_enabled_ext[1]) ||
         (emu->nvic_pending_ext[2] & emu->nvic_enabled_ext[2]))) {
        int32_t exception_before = emu->active_exception;
        emu_check_pending_interrupts(emu);
        if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0 || emu->device_type == CORTEX_EMU_DEVICE_RP2350) &&
            emu->active_exception != exception_before) {
            const uint32_t entry_cycles = 16u;
            if ((emu->systick_ctrl & 1u) || emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu_systick_tick(emu, entry_cycles);
            if (emu->tim_active_mask) emu_timer_tick(emu, entry_cycles);
            if (emu->uart_cr1[0] | emu->uart_cr1[1] | emu->uart_rx_wave_active) emu_uart_tick(emu, entry_cycles);
            if (emu->spi_tx_remaining) emu_spi_tick(emu, entry_cycles);
            if (emu->adc_conversion_cycles) emu_adc_tick(emu, entry_cycles);
            if (emu->rcc_ahbenr & 1u) emu_dma_tick(emu);
            emu->total_cycles += entry_cycles;
            if (emu->profile_active) profile_lifecycle(emu, CORTEX_EMU_CUSTOM_TICK, entry_cycles);
            return entry_cycles;
        }
        if (!(emu->xpsr & 0x01000000u)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);
    }
    uint32_t pc = emu->regs[15];
    emu->last_pc = pc;

    /* Record PC trace (full 18-word register snapshot is opt-in) */
    emu->pc_trace[emu->pc_trace_idx] = pc;
    if (emu->reg_trace_enabled) {
        int tr_base = emu->pc_trace_idx * TRACE_REGS;
        for (int r = 0; r < 16; r++) emu->reg_trace_data[tr_base + r] = emu->regs[r];
        emu->reg_trace_data[tr_base + 16] = emu->xpsr;
        emu->reg_trace_data[tr_base + 17] = emu->primask;
    }
    emu->pc_trace_idx = (emu->pc_trace_idx + 1) & (PC_TRACE_SIZE - 1);

    /* Validate PC and fetch first halfword */
    emu->instruction_bus_cycles = 0;
    uint32_t hw = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        if (!extended_ptr(emu, pc, 2, 0) || !rp2350_can_execute(emu, pc)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);
        hw = cortex_emu_read16(emu, pc);
    } else {
        if (!emu_fetch16_fast(emu, pc, &hw)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);
        if ((emu->mpu_ctrl & 1u) && !emu_mpu_check(emu, pc, 2, 0, 1))
            return emu_raise_configurable_fault(emu, 4, 1u << 0, pc, 0, CORTEX_EMU_FAULT_INVALID_PC);
    }

    if (emu->execution_event) {
        emu->execution_event->length = (hw >> 11) >= 0x1D ? 4 : 2;
        emu->execution_event->outcome = EMU_INSN;
    }

    /* Breakpoint check */
    if (emu->breakpoint_count) {
        for (int i = 0; i < emu->breakpoint_count; i++) {
            if (emu->breakpoints[i] == pc) {
                emu->breakpoint_hit = 1;
                return 0;
            }
        }
    }

    /* IT block conditional execution */
    int in_it_block = (emu->it_state & 0x0Fu) != 0;
    if (in_it_block) {
        uint32_t cond = emu->it_state >> 4;
        int cond_passed = emu_evaluate_condition(emu, cond);
        emu->it_state = (emu->it_state & 0xE0) | ((emu->it_state << 1) & 0x1F);
        if ((emu->it_state & 0x0F) == 0) emu->it_state = 0;
        if (!cond_passed) {
            if ((hw >> 11) >= 0x1D)
                emu->regs[15] = pc + 4;
            else
                emu->regs[15] = pc + 2;
            if ((emu->systick_ctrl & 1u) || emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu_systick_tick(emu, 1);
            if (emu->tim_active_mask) emu_timer_tick(emu, 1);
            if (emu->uart_cr1[0] | emu->uart_cr1[1] | emu->uart_rx_wave_active) emu_uart_tick(emu, 1);
            if (emu->spi_tx_remaining) emu_spi_tick(emu, 1);
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
                if (emu->adc_conversion_cycles) emu_adc_tick(emu, 1);
                if (emu->rcc_ahbenr & 1u) emu_dma_tick(emu);
            }
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && (emu->dma_stream_control & 1u)) emu_dma_tick(emu);
            emu->total_cycles++;
            if (emu->profile_active) profile_lifecycle(emu, CORTEX_EMU_CUSTOM_TICK, 1);
            return 1;
        }
    }

    uint32_t cycles;
    uint32_t hw2 = 0;
    int is_thumb32 = (hw >> 11) >= 0x1D;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && emu->halted) return 0;
    emu->pending_bus_fault = 0;
    emu->pending_mem_fault = 0;
    emu->in_cpu_exec = 1;
    if (is_thumb32) {
        if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
            hw2 = cortex_emu_read16(emu, pc + 2);
            if (emu->halted) {
                emu->in_cpu_exec = 0;
                return 0;
            }
        } else if (!emu_fetch16_fast(emu, pc + 2, &hw2)) {
            hw2 = cortex_emu_read16(emu, pc + 2);
        }
        emu->regs[15] = pc + 4;
        cycles = emu_exec_thumb32(emu, hw, hw2);
    } else {
        emu->regs[15] = pc + 2;
        cycles = emu_exec_thumb16(emu, hw, in_it_block);
    }
    emu->in_cpu_exec = 0;
    if (emu->pending_mem_fault) {
        uint32_t fault_addr = emu->pending_mem_fault_addr;
        emu->pending_mem_fault = 0;
        emu->regs[15] = pc;
        return emu_raise_configurable_fault(emu, 4, 1u << 1, fault_addr, 1, CORTEX_EMU_FAULT_INVALID_PC);
    }
    if (emu->pending_bus_fault) {
        uint32_t fault_addr = emu->pending_bus_fault_addr;
        emu->pending_bus_fault = 0;
        emu->regs[15] = pc;
        return emu_raise_configurable_fault(emu, 5, 1u << 9, fault_addr, 1, CORTEX_EMU_FAULT_INVALID_PC);
    }

    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        uint32_t flash_ws = 0u;
        if (pc >= emu->flash_base && pc < emu->flash_base + emu->flash_size) {
            uint32_t wait_states = emu->flash_acr & 7u;
            uint32_t line = pc >> 3;
            int sequential = (pc == emu->flash_fetch_last_pc);
            int prften = (emu->flash_acr & 0x0100u) != 0u;
            int icen = (emu->flash_acr & 0x0200u) != 0u;
            if (wait_states > 0u) {
                int hit = 0;
                if (icen) {
                    for (uint32_t slot = 0u; slot < 4u; slot++) {
                        if ((emu->flash_icache_valid & (1u << slot)) && emu->flash_icache_tags[slot] == line) {
                            hit = 1;
                            break;
                        }
                    }
                }
                if (!hit && sequential && (line == emu->flash_fetch_last_word || (prften && line == emu->flash_fetch_last_word + 1u))) {
                    hit = 1;
                }
                if (!hit) {
                    flash_ws = wait_states;
                    if (icen) {
                        uint8_t slot = emu->flash_icache_next & 3u;
                        emu->flash_icache_tags[slot] = line;
                        emu->flash_icache_valid |= (uint8_t)(1u << slot);
                        emu->flash_icache_next = (uint8_t)((slot + 1u) & 3u);
                    }
                }
            }
            emu->flash_fetch_last_word = line;
            emu->flash_fetch_last_pc = pc + (is_thumb32 ? 4u : 2u);
        } else {
            emu->flash_fetch_last_pc = 0xFFFFFFFFu;
        }
        int32_t adjusted = (int32_t)cycles + (int32_t)flash_ws + (int32_t)emu->exception_return_penalty + emu->instruction_bus_cycles;
        cycles = adjusted > 1 ? (uint32_t)adjusted : 1u;
        emu->exception_return_penalty = 0;
    }
    if ((emu->systick_ctrl & 1u) || emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu_systick_tick(emu, cycles);
    if (emu->tim_active_mask) emu_timer_tick(emu, cycles);
    if (emu->uart_cr1[0] | emu->uart_cr1[1] | emu->uart_rx_wave_active) emu_uart_tick(emu, cycles);
    if (emu->spi_tx_remaining) emu_spi_tick(emu, cycles);
    emu->total_cycles += (uint64_t)cycles;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 || emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 && emu->flash_busy_cycles) emu_flash_tick(emu, cycles);
        if (!emu->profile_active && emu->adc_conversion_cycles) emu_adc_tick(emu, cycles);
        if (emu->rcc_ahbenr & 1u) emu_dma_tick(emu);
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && (emu->dma_stream_control & 1u)) emu_dma_tick(emu);
    if (emu->wcet_enabled) emu_wcet_on_step(emu, pc, hw, hw2, is_thumb32, emu->regs[15]);
    if (emu->profile_active)
        profile_lifecycle(emu, CORTEX_EMU_CUSTOM_TICK, cycles);
    else if (emu->device_type == CORTEX_EMU_DEVICE_CUSTOM)
        custom_event(emu, CORTEX_EMU_CUSTOM_TICK, 0, 0, cycles);
    return cycles;
}

/* Compatibility CPU adapter: hardware state remains owned by the device.
   Both legacy and new callers dispatch through the machine scheduler. */
uint32_t emu_cortex_step_local(cortex_emu_t *emu) { return step_cpu(emu); }
static uint32_t rp2350_step_core(cortex_emu_t *emu, cortex_emu_t *cpu) {
    uint32_t core = cpu != emu;
    if (cpu->active_exception != 30 && rp2350_usb_masked_interrupts(emu)) cpu->nvic_pending |= UINT64_C(1) << 14;
    for (unsigned timer = 0; timer < 2; ++timer) {
        uint32_t active = (emu->rp2350_hw->rp2350_timer_intr[timer] & emu->rp2350_hw->rp2350_timer_inte[timer]) |
                          emu->rp2350_hw->rp2350_timer_intf[timer];
        for (unsigned alarm = 0; alarm < 4; ++alarm) {
            unsigned irq = timer * 4u + alarm;
            if ((active & (1u << alarm)) && cpu->active_exception != 16 + (int)irq) cpu->nvic_pending |= UINT64_C(1) << irq;
        }
    }
    if (emu->rp2350_hw->rp2350_fifo_count[core] || emu->rp2350_hw->rp2350_fifo_errors[core]) {
        const uint64_t fifo_irq = UINT64_C(1) << 25;
        if (!(cpu->nvic_pending & fifo_irq) && (cpu->rp2350_scr & 16u)) {
            cpu->rp2350_event = cpu->sleeping != 2;
            if (cpu->sleeping == 2) cpu->sleeping = 0;
        }
        cpu->nvic_pending |= fifo_irq;
    }
    int waiting = cpu->sleeping && !(cpu->nvic_enabled & cpu->nvic_pending) && !cpu->systick_pending && !cpu->pendsv_pending;
    uint32_t entries_before = cpu->exception_entry_count;
    uint32_t cycles;
    if (emu->rp2350_hw->rp2350_run_control & ((1u | 4u) << core)) {
        cycles = 1;
        ++cpu->total_cycles;
        waiting = 1;
    } else
        cycles = step_cpu(cpu);
    if (cycles && !cpu->halted && !waiting && entries_before == cpu->exception_entry_count) ++cpu->rp2350_instructions;
    if (cpu != emu && cpu->halted) {
        memcpy(emu->rp2350_stop, cpu->rp2350_stop, sizeof(emu->rp2350_stop));
        emu->halted = 1;
    }
    return cycles;
}
static uint32_t borrowed_fast_step(void *state) {
    cortex_emu_t *cpu = state;
    cortex_emu_t *owner = cpu->rp2350_owner ? cpu->rp2350_owner : cpu;
    return rp2350_step_core(owner, cpu);
}
static void borrowed_destroy(void *state) { (void)state; }
static emu_result_t borrowed_reset(void *state, uint64_t entry) {
    (void)state;
    (void)entry;
    return EMU_UNSUPPORTED;
}
static emu_state_t borrowed_state(const void *state) {
    const cortex_emu_t *cpu = state;
    return cpu->lockup ? EMU_FAULTED : cpu->halted ? EMU_HALTED : cpu->sleeping ? EMU_SLEEPING : EMU_RUNNING;
}
static uint64_t borrowed_pc(const void *state) { return ((const cortex_emu_t *)state)->regs[15]; }
/* Compatibility snapshots are bound to this live instance and build.
   The machine separately saves scheduling and mapped device state. */
static size_t borrowed_snapshot_size(const cortex_emu_t *cpu) {
    size_t extra = !cpu->rp2350_owner && cpu->extended_memory ? (size_t)cpu->flash_size + cpu->sram_size : 0;
    return sizeof(*cpu) + CORTEX_EMU_MEM_SIZE + extra;
}
static emu_result_t borrowed_save(const void *state, void *buffer, size_t *size) {
    const cortex_emu_t *cpu = state;
    if (!size) return EMU_INVALID;
    if (cpu->custom_callback || cpu->profile_active || cpu->execution_event) return EMU_UNSUPPORTED;
    size_t needed = borrowed_snapshot_size(cpu);
    if (!buffer) {
        *size = needed;
        return EMU_OK;
    }
    if (*size < needed) return EMU_INVALID;
    size_t inline_size = sizeof(*cpu) + CORTEX_EMU_MEM_SIZE;
    memcpy(buffer, cpu, inline_size);
    if (needed > inline_size) memcpy((uint8_t *)buffer + inline_size, cpu->extended_memory, needed - inline_size);
    *size = needed;
    return EMU_OK;
}
static emu_result_t borrowed_restore(void *state, const void *buffer, size_t size) {
    cortex_emu_t *cpu = state;
    if (!buffer || size != borrowed_snapshot_size(cpu)) return EMU_INVALID;
    const cortex_emu_t *saved = buffer;
    if (saved->production_machine != cpu->production_machine || saved->rp2350_owner != cpu->rp2350_owner ||
        saved->rp2350_core1 != cpu->rp2350_core1 || saved->rp2350_hw != cpu->rp2350_hw || saved->extended_memory != cpu->extended_memory ||
        saved->production_generation != cpu->production_generation)
        return EMU_INVALID;
    emu_trace_fn trace = cpu->production_trace;
    void *trace_context = cpu->production_trace_context;
    size_t inline_size = sizeof(*cpu) + CORTEX_EMU_MEM_SIZE;
    memcpy(cpu, buffer, inline_size);
    cpu->production_trace = trace;
    cpu->production_trace_context = trace_context;
    if (size > inline_size) memcpy(cpu->extended_memory, (const uint8_t *)buffer + inline_size, size - inline_size);
    return EMU_OK;
}
static emu_result_t borrowed_step(void *state, emu_execution_event_t *event) {
    cortex_emu_t *cpu = state;
    cortex_emu_t *owner = cpu->rp2350_owner ? cpu->rp2350_owner : cpu;
    uint32_t exceptions = cpu->exception_entry_count, faults = cpu->hard_fault_count;
    event->address = cpu->regs[15];
    event->outcome = EMU_IDLE;
    cpu->execution_event = event;
    uint32_t cycles = owner->device_type == CORTEX_EMU_DEVICE_RP2350 ? rp2350_step_core(owner, cpu) : step_cpu(cpu);
    cpu->execution_event = NULL;
    event->next_address = cpu->regs[15];
    event->cycles = cycles;
    if (cpu->hard_fault_count != faults || cpu->lockup) {
        event->outcome = EMU_TRAP;
        event->fault = cpu->hard_fault_code;
    } else if (cpu->exception_entry_count != exceptions) {
        event->outcome = event->length ? EMU_EXCEPTION : EMU_INTERRUPT;
    }
    if (!cycles) return EMU_BUSY;
    return EMU_OK;
}
static const emu_cpu_backend_t borrowed_backend = {.abi = EMU_BACKEND_ABI,
                                                   .architecture = EMU_ARCH_CORTEX_M,
                                                   .destroy = borrowed_destroy,
                                                   .reset = borrowed_reset,
                                                   .step = borrowed_step,
                                                   .state = borrowed_state,
                                                   .pc = borrowed_pc,
                                                   .save = borrowed_save,
                                                   .restore = borrowed_restore};
static int production_sync(cortex_emu_t *emu) {
    uint32_t id;
    if (!emu->production_machine) {
        emu->production_machine = emu_machine_create(1);
        if (!emu->production_machine) return 0;
        if (emu_machine_bind_cpu(emu->production_machine, &borrowed_backend, emu, emu->total_cycles, &id) != EMU_OK) {
            emu_machine_destroy(emu->production_machine);
            emu->production_machine = NULL;
            return 0;
        }
        if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 &&
            (emu_machine_map_memory(emu->production_machine, emu->flash_base, emu->flash_ptr, emu->flash_size, 0) != EMU_OK ||
             emu_machine_map_memory(emu->production_machine, emu->sram_base, emu->sram_ptr, emu->sram_size, 1) != EMU_OK ||
             emu_machine_map_device(emu->production_machine, 0xd0000000u, 0x180, &rp2350_sio_ops, emu->rp2350_hw) != EMU_OK)) {
            emu_machine_destroy(emu->production_machine);
            emu->production_machine = NULL;
            return 0;
        }
        emu_machine_set_trace(emu->production_machine, emu->production_trace, emu->production_trace_context);
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        if (emu->rp2350_core1 && !emu->production_core1_bound) {
            if (emu_machine_bind_cpu(emu->production_machine, &borrowed_backend, emu->rp2350_core1, emu->rp2350_core1->total_cycles, &id) !=
                EMU_OK)
                return 0;
            emu->production_core1_bound = 1;
        }
        if (emu->production_core1_bound && emu->rp2350_core1)
            emu_machine_sync_cpu(emu->production_machine, 1, emu->rp2350_core1->total_cycles, !emu->rp2350_core1_off);
    }
    emu->production_dirty = 0;
    return 1;
}
struct cortex_emu_snapshot {
    cortex_emu_t *owner;
    emu_machine_t *machine;
    uint64_t generation;
    emu_snapshot_t *state;
};
emu_result_t cortex_emu_snapshot_create(cortex_emu_t *emu, cortex_emu_snapshot_t **out) {
    if (!emu || !out) return EMU_INVALID;
    *out = NULL;
    if (emu->execution_event || emu->custom_callback || emu->profile_active) return EMU_UNSUPPORTED;
    if ((!emu->production_machine || emu->production_dirty) && !production_sync(emu)) return EMU_NOMEM;
    cortex_emu_snapshot_t *s = calloc(1, sizeof(*s));
    if (!s) return EMU_NOMEM;
    emu_result_t r = emu_machine_snapshot(emu->production_machine, &s->state);
    if (r != EMU_OK) {
        free(s);
        return r;
    }
    s->owner = emu;
    s->machine = emu->production_machine;
    s->generation = emu->production_generation;
    *out = s;
    return EMU_OK;
}
emu_result_t cortex_emu_snapshot_restore(cortex_emu_t *emu, const cortex_emu_snapshot_t *s) {
    if (!emu || !s || s->owner != emu || s->generation != emu->production_generation || s->machine != emu->production_machine)
        return EMU_INVALID;
    return emu_machine_restore(emu->production_machine, s->state);
}
void cortex_emu_snapshot_destroy(cortex_emu_snapshot_t *s) {
    if (!s) return;
    emu_snapshot_destroy(s->state);
    free(s);
}
void cortex_emu_set_execution_trace(cortex_emu_t *emu, emu_trace_fn trace, void *context) {
    if (!emu) return;
    emu->production_trace = trace;
    emu->production_trace_context = context;
    if (emu->production_machine) emu_machine_set_trace(emu->production_machine, trace, context);
}
uint32_t cortex_emu_step(cortex_emu_t *emu) {
    if (emu->halted || emu->lockup) return 0;
    if ((!emu->production_machine || emu->production_dirty) && !production_sync(emu)) return 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && !emu->production_trace) {
        uint32_t cycles = emu_machine_step_borrowed(emu->production_machine, borrowed_fast_step);
        if (emu->production_dirty && !production_sync(emu)) return 0;
        uint64_t next_time = emu_machine_time(emu->production_machine);
        uint64_t elapsed = next_time - emu->rp2350_time;
        if (elapsed) {
            rp2350_advance_timers(emu, elapsed);
            emu->rp2350_time = next_time;
        }
        if (emu->rp2350_hw->rp2350_watchdog_pending)
            rp2350_watchdog_reset(emu);
        else if (elapsed)
            rp2350_advance_capture_io(emu, elapsed);
        return cycles;
    }
    emu_execution_event_t event;
    emu_result_t result = emu_machine_step(emu->production_machine, &event);
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        if (emu->production_dirty && !production_sync(emu)) return 0;
        uint64_t next_time = emu_machine_time(emu->production_machine);
        uint64_t elapsed = next_time - emu->rp2350_time;
        if (elapsed) {
            rp2350_advance_timers(emu, elapsed);
            emu->rp2350_time = next_time;
        }
        if (emu->rp2350_hw->rp2350_watchdog_pending)
            rp2350_watchdog_reset(emu);
        else if (elapsed)
            rp2350_advance_capture_io(emu, elapsed);
    }
    return result == EMU_OK ? (uint32_t)event.cycles : 0;
}

static uint32_t borrowed_run(void *state, uint32_t max_cycles) {
    cortex_emu_t *emu = state;
    uint32_t cycles_run = 0;
    while (cycles_run < max_cycles) {
        if (emu->halted || emu->lockup || emu->breakpoint_hit || emu->watch_triggered) break;
        uint32_t c = step_cpu(emu);
        if (!c) break;
        cycles_run += c;
    }
    return cycles_run;
}

uint32_t cortex_emu_run(cortex_emu_t *emu, uint32_t max_cycles) {
    uint32_t cycles_run = 0;
    emu->breakpoint_hit = 0;
    emu->watch_triggered = 0;
    if (emu->device_type != CORTEX_EMU_DEVICE_RP2350 && !emu->production_trace) {
        if (!max_cycles || emu->halted || emu->lockup || !production_sync(emu)) return 0;
        return emu_machine_run_borrowed(emu->production_machine, max_cycles, borrowed_run);
    }
    while (cycles_run < max_cycles) {
        if (emu->halted || emu->lockup || emu->breakpoint_hit || emu->watch_triggered) break;
        uint32_t c = cortex_emu_step(emu);
        if (c == 0) break;
        cycles_run += c;
    }
    return cycles_run;
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Register Access
 * ═══════════════════════════════════════════════════════════════════════ */

uint32_t cortex_emu_get_reg(const cortex_emu_t *emu, uint32_t index) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (index < 16) return emu->regs[index];
        if (index == 16) return emu->xpsr;
        if (index == 17) return emu->primask;
        if (index == 18) return emu->control;
        if (index == 19) return (emu->control & 2u) ? emu->msp : emu->regs[13];
        if (index == 20) return emu->psp;
        return 0;
    }

    if (index < 16) return emu->regs[index];
    if (index == 16) return emu->xpsr;
    if (index == 17) return emu->primask;
    if (index == 18) return emu->control;
    if (index == 19) return emu->active_exception || !(emu->control & 2u) ? emu->regs[13] : emu->msp;
    if (index == 20) return !emu->active_exception && (emu->control & 2u) ? emu->regs[13] : emu->psp;
    return 0;
}

void cortex_emu_set_reg(cortex_emu_t *emu, uint32_t index, uint32_t value) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (index < 16) {
            emu->regs[index] = value;
            if (index == 13) emu_record_stack_pointer(emu, value);
            return;
        }
        if (index == 16) {
            emu->xpsr = value;
            return;
        }
        if (index == 17) {
            emu->primask = value;
            return;
        }
        if (index == 18) {
            emu->control = value;
            return;
        }
        if (index == 19) {
            emu->msp = value;
            return;
        }
        if (index == 20) {
            emu->psp = value;
            return;
        }
        return;
    }

    if (index < 16) {
        emu->regs[index] = value;
        return;
    }
    if (index == 16) {
        emu->xpsr = value;
        return;
    }
    if (index == 17) {
        emu->primask = value;
        return;
    }
    if (index == 18) {
        if (!emu->active_exception && ((emu->control ^ value) & 2u)) {
            if (value & 2u) {
                emu->msp = emu->regs[13];
                emu->regs[13] = emu->psp;
            } else {
                emu->psp = emu->regs[13];
                emu->regs[13] = emu->msp;
            }
        }
        emu->control = value;
        return;
    }
    if (index == 19) {
        if (emu->active_exception || !(emu->control & 2u))
            emu->regs[13] = value;
        else
            emu->msp = value;
        return;
    }
    if (index == 20) {
        if (!emu->active_exception && (emu->control & 2u))
            emu->regs[13] = value;
        else
            emu->psp = value;
        return;
    }
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Debugger: Breakpoints & Watchpoints
 * ═══════════════════════════════════════════════════════════════════════ */

int cortex_emu_add_breakpoint(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (emu->breakpoint_count >= MAX_BREAKPOINTS) return 0;
        emu->breakpoints[emu->breakpoint_count++] = addr;
        return 1;
    }

    if (emu->breakpoint_count >= MAX_BREAKPOINTS) return 0;
    emu->breakpoints[emu->breakpoint_count++] = addr;
    return 1;
}

int cortex_emu_remove_breakpoint(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        for (int i = 0; i < emu->breakpoint_count; i++) {
            if (emu->breakpoints[i] == addr) {
                for (int j = i; j < emu->breakpoint_count - 1; j++) emu->breakpoints[j] = emu->breakpoints[j + 1];
                emu->breakpoint_count--;
                return 1;
            }
        }
        return 0;
    }

    for (int i = 0; i < emu->breakpoint_count; i++) {
        if (emu->breakpoints[i] == addr) {
            for (int j = i; j < emu->breakpoint_count - 1; j++) emu->breakpoints[j] = emu->breakpoints[j + 1];
            emu->breakpoint_count--;
            return 1;
        }
    }
    return 0;
}

void cortex_emu_clear_breakpoints(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->breakpoint_count = 0;
        return;
    }
    emu->breakpoint_count = 0;
}

void cortex_emu_set_watchpoint(cortex_emu_t *emu, uint32_t addr) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->watch_addr = addr;
        emu->watch_enabled = 1;
        emu->watch_triggered = 0;
        return;
    }

    emu->watch_addr = addr;
    emu->watch_enabled = 1;
    emu->watch_triggered = 0;
}

void cortex_emu_clear_watchpoint(cortex_emu_t *emu) {
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu->watch_enabled = 0;
        emu->watch_triggered = 0;
        return;
    }

    emu->watch_enabled = 0;
    emu->watch_triggered = 0;
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Status & Diagnostics (public API)
 * ═══════════════════════════════════════════════════════════════════════ */

int cortex_emu_is_halted(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->halted;
    }
    return e->halted;
}
int cortex_emu_is_sleeping(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->sleeping;
    }
    return e->sleeping;
}
int cortex_emu_is_lockup(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->lockup;
    }
    return e->lockup;
}
int cortex_emu_is_breakpoint_hit(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->breakpoint_hit;
    }
    return e->breakpoint_hit;
}
int cortex_emu_is_watch_triggered(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->watch_triggered;
    }
    return e->watch_triggered;
}
uint32_t cortex_emu_get_last_pc(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->last_pc;
    }
    return e->last_pc;
}
uint64_t cortex_emu_get_total_cycles(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->total_cycles;
    }
    return e->total_cycles;
}
uint32_t cortex_emu_get_active_exception(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return (uint32_t)e->active_exception;
    }
    return (uint32_t)e->active_exception;
}
void cortex_emu_set_halted(cortex_emu_t *e, int h) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        e->halted = h;
        return;
    }
    e->halted = h;
}
uint32_t cortex_emu_get_fault_count(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->hard_fault_count;
    }
    return e->hard_fault_count;
}
uint32_t cortex_emu_get_fault_code(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->hard_fault_code;
    }
    return e->hard_fault_code;
}
uint32_t cortex_emu_get_reset_count(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->reset_count;
    }
    return e->reset_count;
}
uint32_t cortex_emu_get_systick_fire_count(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->systick_fire_count;
    }
    return e->systick_fire_count;
}
uint32_t cortex_emu_get_exception_entry_count(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->exception_entry_count;
    }
    return e->exception_entry_count;
}
uint32_t cortex_emu_get_exception_exit_count(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->exception_exit_count;
    }
    return e->exception_exit_count;
}

void cortex_emu_set_reg_trace_enabled(cortex_emu_t *e, uint32_t enabled) {
    if (e) e->reg_trace_enabled = enabled ? 1u : 0u;
}

uint32_t cortex_emu_get_pc_trace(const cortex_emu_t *e, uint32_t i) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (i >= PC_TRACE_SIZE) return 0;
        int idx = (e->pc_trace_idx + (int)i) % PC_TRACE_SIZE;
        return e->pc_trace[idx];
    }

    if (i >= PC_TRACE_SIZE) return 0;
    int idx = (e->pc_trace_idx + (int)i) % PC_TRACE_SIZE;
    return e->pc_trace[idx];
}

uint32_t cortex_emu_get_reg_trace(const cortex_emu_t *e, uint32_t entry, uint32_t reg_idx) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (entry >= PC_TRACE_SIZE || reg_idx >= TRACE_REGS) return 0;
        int idx = ((e->pc_trace_idx + (int)entry) % PC_TRACE_SIZE) * TRACE_REGS + (int)reg_idx;
        return e->reg_trace_data[idx];
    }

    if (entry >= PC_TRACE_SIZE || reg_idx >= TRACE_REGS) return 0;
    int idx = ((e->pc_trace_idx + (int)entry) % PC_TRACE_SIZE) * TRACE_REGS + (int)reg_idx;
    return e->reg_trace_data[idx];
}

uint32_t cortex_emu_get_shadow_stack_size(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return (uint32_t)e->shadow_stack_count;
    }
    return (uint32_t)e->shadow_stack_count;
}

uint32_t cortex_emu_get_shadow_stack_pc(const cortex_emu_t *e, uint32_t i) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (i >= (uint32_t)e->shadow_stack_count) return 0;
        int oldest = e->shadow_stack_count < SHADOW_STACK_SIZE ? 0 : e->shadow_stack_idx;
        int idx = (oldest + (int)i) % SHADOW_STACK_SIZE;
        return e->shadow_stack_pc[idx];
    }

    if (i >= (uint32_t)e->shadow_stack_count) return 0;
    int oldest = e->shadow_stack_count < SHADOW_STACK_SIZE ? 0 : e->shadow_stack_idx;
    int idx = (oldest + (int)i) % SHADOW_STACK_SIZE;
    return e->shadow_stack_pc[idx];
}

uint32_t cortex_emu_get_shadow_stack_sp(const cortex_emu_t *e, uint32_t i) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (i >= (uint32_t)e->shadow_stack_count) return 0;
        int oldest = e->shadow_stack_count < SHADOW_STACK_SIZE ? 0 : e->shadow_stack_idx;
        int idx = (oldest + (int)i) % SHADOW_STACK_SIZE;
        return e->shadow_stack_sp[idx];
    }

    if (i >= (uint32_t)e->shadow_stack_count) return 0;
    int oldest = e->shadow_stack_count < SHADOW_STACK_SIZE ? 0 : e->shadow_stack_idx;
    int idx = (oldest + (int)i) % SHADOW_STACK_SIZE;
    return e->shadow_stack_sp[idx];
}

/* ═══════════════════════════════════════════════════════════════════════
 *  GPIO / ADC / UART / SPI / I2C / EXTI / DMA / Timer public API
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_set_gpio_input(cortex_emu_t *e, uint32_t port, uint32_t val) {
    if (port >= GPIO_PORTS) return;
    uint32_t old = e->gpio_idr[port];
    e->gpio_idr[port] = val;
    emu_spi_pins_changed(e, port, old, val);
    emu_uart_pins_changed(e, port, old, val);
    emu_timers_pins_changed(e, port, old, val);
    if (e->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        emu_exti_gpio_update(e, (int)port, emu_gpio_c0_visible_state(e, (int)port));
        return;
    }
    switch (e->device_type) {
        case CORTEX_EMU_DEVICE_STM32F103:
        case CORTEX_EMU_DEVICE_MM32F0010: break;
        default: return;
    }
    uint32_t changed = (old ^ val) & 0xffffu;
    for (uint32_t line = 0; line < 16u && changed; ++line) {
        uint32_t mask = 1u << line;
        if (!(changed & mask)) continue;
        changed &= ~mask;
        uint32_t mapped = (e->syscfg_exticr[line / 4u] >> ((line % 4u) * 4u)) & 15u;
        uint32_t selector = port;
        if (e->device_type == CORTEX_EMU_DEVICE_STM32F103 && port >= 3) selector = port == 3 ? 5 : port - 1;
        if (mapped == selector) cortex_emu_trigger_exti(e, line, (val & mask) != 0u);
    }
}
uint32_t cortex_emu_get_gpio_input(const cortex_emu_t *e, uint32_t port) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return port < GPIO_PORTS ? e->gpio_idr[port] : 0;
    }

    return port < GPIO_PORTS ? e->gpio_idr[port] : 0;
}
uint32_t cortex_emu_get_gpio_output(const cortex_emu_t *e, uint32_t port) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return emu_gpio_output_state(e, port);
    }
    if (e->device_type == CORTEX_EMU_DEVICE_STM32F103 && port < 2) {
        static const struct {
            uint8_t port, pin, slot;
        } routes[] = {{0, 8, 0}, {0, 0, 3}, {0, 6, 1}, {1, 6, 4}};
        uint32_t output = e->gpio_odr[port];
        for (unsigned index = 0; index < sizeof routes / sizeof routes[0]; ++index) {
            if (routes[index].port != port) continue;
            unsigned pin = routes[index].pin, slot = routes[index].slot;
            uint32_t config = (pin < 8 ? e->gpio_crl[port] : e->gpio_crh[port]) >> (4 * (pin % 8));
            uint32_t timer_clock = index == 0 ? e->rcc_apb2enr & (1u << 11) : e->rcc_apb1enr & (1u << (index - 1));
            if (!(config & 3u) || (config & 12u) != 8u || !timer_clock || !(e->tim_cr1[slot] & 1u) || !(e->tim_ccer_eff[slot] & 1u) ||
                (index == 0 && !(e->tim_bdtr[slot] & (1u << 15))))
                continue;
            uint32_t mode = (e->tim_ccmr1_eff[slot] >> 4) & 7u;
            if ((e->tim_ccmr1_eff[slot] & 3u) || (mode != 6u && mode != 7u)) continue;
            uint32_t active = e->tim_cnt[slot] < e->tim_ccr[slot * 4];
            uint32_t level = active ^ (mode == 7u) ^ ((e->tim_ccer_eff[slot] >> 1) & 1u);
            output = (output & ~(1u << pin)) | (level << pin);
        }
        if (!port) {
            if ((e->rcc_apb2enr & (1u << 11)) && (e->tim_bdtr[0] & (1u << 15)) && ((e->afio_mapr >> 6) & 3u) < 2u) {
                for (unsigned channel = 0; channel < 3; ++channel) {
                    unsigned pin = 8 + channel;
                    uint32_t gpio = (e->gpio_crh[0] >> (4 * channel)) & 15u;
                    uint32_t control = e->tim_ccer_eff[0] >> (4 * channel);
                    uint32_t config = (channel < 2 ? e->tim_ccmr1_eff[0] : e->tim_ccmr2_eff[0]) >> (8 * (channel & 1u));
                    if (!(gpio & 3u) || (gpio & 12u) != 8u || !(control & 1u) || (config & 3u)) continue;
                    unsigned mode = (config >> 4) & 7u;
                    uint32_t level = (e->tim_oc_ref_latch[0] >> channel) & 1u;
                    if (mode >= 6) level = (e->tim_cnt[0] < e->tim_ccr[channel]) ^ (mode == 7);
                    if (mode >= 6 && !e->tim_psc[0]) {
                        level = ((emu_tim1_output_state(e) >> (2 * channel)) & 1u) ^ ((control >> 1) & 1u);
                    }
                    output = (output & ~(1u << pin)) | ((level ^ ((control >> 1) & 1u)) << pin);
                }
            }
            for (unsigned uart = 0; uart < UART_COUNT; ++uart) {
                unsigned pin = uart ? 2 : 9;
                uint32_t config = (pin < 8 ? e->gpio_crl[0] : e->gpio_crh[0]) >> (4 * (pin % 8));
                if (!(config & 3u) || (config & 12u) != 8u || (e->uart_cr1[uart] & 0x2008u) != 0x2008u) continue;
                uint32_t level = !e->uart_tx_shift_active[uart] || e->uart_tx_level[uart];
                output = (output & ~(1u << pin)) | (level << pin);
            }
        }
        if ((e->rcc_apb2enr & (1u << 11)) && (e->tim_bdtr[0] & (1u << 15)) && !e->tim_psc[0]) {
            unsigned remap = (e->afio_mapr >> 6) & 3u;
            if (remap < 2u) {
                for (unsigned channel = 0; channel < 3; ++channel) {
                    if (port != (remap && !channel ? 0u : 1u)) continue;
                    unsigned pin = remap ? (channel ? channel - 1u : 7u) : 13u + channel;
                    uint32_t gpio = (pin < 8 ? e->gpio_crl[port] : e->gpio_crh[port]) >> (4 * (pin % 8));
                    uint32_t config = (channel < 2 ? e->tim_ccmr1_eff[0] : e->tim_ccmr2_eff[0]) >> (8 * (channel & 1u));
                    uint32_t enabled = e->tim_ccer_eff[0] >> (4 * channel);
                    if (!(gpio & 3u) || (gpio & 12u) != 8u || (config & 3u) || ((config >> 4) & 7u) < 6u || !(enabled & 4u)) continue;
                    uint32_t level = (emu_tim1_output_state(e) >> (2 * channel + 1)) & 1u;
                    output = (output & ~(1u << pin)) | (level << pin);
                }
            }
        }
        return output;
    }

    return port < GPIO_PORTS ? e->gpio_odr[port] : 0;
}
uint32_t cortex_emu_get_gpio_mode(const cortex_emu_t *e, uint32_t port) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return port < GPIO_PORTS ? e->gpio_moder[port] : 0;
    }

    return port < GPIO_PORTS ? e->gpio_moder[port] : 0;
}
uint32_t cortex_emu_get_gpio_crl(const cortex_emu_t *e, uint32_t port) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return port < GPIO_PORTS ? e->gpio_crl[port] : 0;
    }

    return port < GPIO_PORTS ? e->gpio_crl[port] : 0;
}
uint32_t cortex_emu_get_gpio_crh(const cortex_emu_t *e, uint32_t port) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return port < GPIO_PORTS ? e->gpio_crh[port] : 0;
    }

    return port < GPIO_PORTS ? e->gpio_crh[port] : 0;
}

void cortex_emu_set_adc_value(cortex_emu_t *e, uint32_t val) {
    if (e->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        for (int channel = 0; channel < ADC_CHANNELS; ++channel) e->adc_channel_values[channel] = val & 0xfffu;
        e->adc_internal_values[0] = e->adc_internal_values[1] = val & 0xfffu;
    }
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        e->adc_dr = val & 0xFFF;
        return;
    }
    e->adc_dr = val & 0xFFF;
}
void cortex_emu_set_adc_channel_value(cortex_emu_t *e, uint32_t ch, uint32_t val) {
    if (e->device_type == CORTEX_EMU_DEVICE_STM32F103 && ch >= ADC_CHANNELS && ch < ADC_CHANNELS + 2u) {
        e->adc_internal_values[ch - ADC_CHANNELS] = val & 0xfffu;
        return;
    }
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if ((int32_t)ch < ADC_CHANNELS) e->adc_channel_values[ch] = val & 0xFFF;
        e->adc_dr = val & 0xFFF;
        return;
    }

    if ((int32_t)ch < ADC_CHANNELS) e->adc_channel_values[ch] = val & 0xFFF;
    e->adc_dr = val & 0xFFF;
}

int32_t cortex_emu_uart_read_tx(cortex_emu_t *e, uint32_t idx) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if ((int32_t)idx >= UART_COUNT) return -1;
        int u = (int)idx;
        if (e->uart_tx_count[u] == 0) return -1;
        int tail = e->uart_tx_tail[u];
        int32_t data = (int32_t)e->uart_tx_buf[u * UART_TX_BUF_SIZE + tail];
        e->uart_tx_tail[u] = (tail + 1) % UART_TX_BUF_SIZE;
        e->uart_tx_count[u]--;
        return data;
    }

    if ((int32_t)idx >= UART_COUNT) return -1;
    int u = (int)idx;
    if (e->uart_tx_count[u] == 0) return -1;
    int tail = e->uart_tx_tail[u];
    int32_t data = (int32_t)e->uart_tx_buf[u * UART_TX_BUF_SIZE + tail];
    e->uart_tx_tail[u] = (tail + 1) % UART_TX_BUF_SIZE;
    e->uart_tx_count[u]--;
    return data;
}

int32_t cortex_emu_uart_tx_pending(const cortex_emu_t *e, uint32_t idx) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if ((int32_t)idx >= UART_COUNT) return 0;
        return e->uart_tx_count[idx];
    }

    if ((int32_t)idx >= UART_COUNT) return 0;
    return e->uart_tx_count[idx];
}

void cortex_emu_set_spi_rx(cortex_emu_t *e, uint32_t data) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (e->core_type < CORTEX_EMU_CORE_M3 && (e->rcc_apb1enr & (1u << 12)) == 0) return;
        e->spi_rx_data = data & 0xFFFF;
        e->spi_sr |= 1;
        if (e->spi_cr2 & (1u << 6)) e->nvic_pending |= (1u << 25);
        return;
    }

    e->spi_rx_data = data & 0xFFFF;
    e->spi_sr |= 1;
    if (e->spi_cr2 & (1u << 6)) e->nvic_pending |= (1u << 25);
}

uint32_t cortex_emu_get_spi_tx(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->spi_dr;
    }
    return e->spi_dr;
}

void cortex_emu_i2c_receive(cortex_emu_t *e, uint32_t data) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        if (e->core_type < CORTEX_EMU_CORE_M3 && (e->rcc_apb1enr & (1u << 21)) == 0) return;
        if ((e->i2c_enr & 1u) == 0u || (e->i2c_cr1 & (1u << 6)) != 0u) return;
        e->i2c_dr = data & 0xffu;
        e->i2c_rxflr = 1u;
        e->i2c_rawisr |= (1u << 2); /* RX_FULL */
        if ((e->i2c_imr & (1u << 2)) != 0u) e->nvic_pending |= (1u << 23);
        return;
    }

    e->i2c_rxdr = data & 0xFF;
    e->i2c_isr |= (1u << 2);
    if (e->i2c_cr1 & (1u << 2)) e->nvic_pending |= (1u << 23);
}

uint32_t cortex_emu_get_i2c_tx(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->i2c_dr;
    }
    return e->i2c_txdr;
}

void cortex_emu_trigger_irq(cortex_emu_t *e, uint32_t irq) {
    if (irq < (uint32_t)emu_irq_count(e)) emu_set_pending_exception(e, (int32_t)irq + 16);
}

void cortex_emu_trigger_exti(cortex_emu_t *e, uint32_t line, int rising) {
    if (e->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (line >= 16u) return;
        uint32_t mask = 1u << line;
        if ((rising ? e->exti_rtsr : e->exti_ftsr) & mask) {
            e->exti_pr |= mask;
            if (e->exti_imr & mask) {
                uint32_t irq = line < 5u ? line + 6u : line < 10u ? 23u : 40u;
                emu_set_pending_exception(e, 16u + irq);
            }
        }
        return;
    }
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        uint32_t mask = 1u << line;
        int triggered = 0;
        if (rising && (e->exti_rtsr & mask)) triggered = 1;
        if (!rising && (e->exti_ftsr & mask)) triggered = 1;
        if (triggered) e->exti_pr |= mask;
        if (triggered && (e->exti_imr & mask)) {
            if (line <= 1)
                e->nvic_pending |= (1u << 5);
            else if (line <= 3)
                e->nvic_pending |= (1u << 6);
            else
                e->nvic_pending |= (1u << 7);
        }
        return;
    }

    uint32_t mask = 1u << line;
    int triggered = 0;
    if (rising && (e->exti_rtsr & mask)) triggered = 1;
    if (!rising && (e->exti_ftsr & mask)) triggered = 1;
    if (triggered && (e->exti_imr & mask)) {
        e->exti_pr |= mask;
        if (line <= 1)
            e->nvic_pending |= (1u << 5);
        else if (line <= 3)
            e->nvic_pending |= (1u << 6);
        else
            e->nvic_pending |= (1u << 7);
    }
}

void cortex_emu_inject_tim3_capture(cortex_emu_t *e, uint32_t period, uint32_t pulse_width) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        int t = 1; /* TIM3 = index 1 */
        e->tim_ccr[t * 4 + 0] = period;
        e->tim_ccr[t * 4 + 1] = pulse_width;
        uint32_t sr = e->tim_sr[t];
        sr |= (1u << 1) | (1u << 2);
        uint32_t smcr = e->tim_smcr[t];
        if ((smcr & 7) == 4) {
            e->tim_cnt[t] = 0;
            sr &= ~1u;
        }
        e->tim_sr[t] = sr;
        uint32_t dier = e->tim_dier[t];
        if ((sr & dier) != 0) e->nvic_pending |= (1u << 16);
        return;
    }

    int t = 1; /* TIM3 = index 1 */
    e->tim_ccr[t * 4 + 0] = period;
    e->tim_ccr[t * 4 + 1] = pulse_width;
    uint32_t sr = e->tim_sr[t];
    sr |= (1u << 1) | (1u << 2);
    uint32_t smcr = e->tim_smcr[t];
    if ((smcr & 7) == 4) {
        e->tim_cnt[t] = 0;
        sr &= ~1u;
    }
    e->tim_sr[t] = sr;
    uint32_t dier = e->tim_dier[t];
    if ((sr & dier) != 0) e->nvic_pending |= (1u << 16);
}

void cortex_emu_dma_step(cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        emu_dma_tick(e);
        return;
    }
    emu_dma_tick(e);
}

void cortex_emu_gpio_trace_start(cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        e->gpio_trace_idx = 0;
        e->gpio_trace_enabled = 1;
        return;
    }
    e->gpio_trace_idx = 0;
    e->gpio_trace_enabled = 1;
}
void cortex_emu_gpio_trace_stop(cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        e->gpio_trace_enabled = 0;
        return;
    }
    e->gpio_trace_enabled = 0;
}
uint32_t cortex_emu_gpio_trace_count(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return (uint32_t)e->gpio_trace_idx;
    }
    return (uint32_t)e->gpio_trace_idx;
}
uint32_t cortex_emu_gpio_trace_get(const cortex_emu_t *e, uint32_t i, uint32_t field) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        int base = (int)i * 3;
        if (base + (int)field < GPIO_TRACE_MAX * 3) return e->gpio_trace_log[base + (int)field];
        return 0;
    }

    int base = (int)i * 3;
    if (base + (int)field < GPIO_TRACE_MAX * 3) return e->gpio_trace_log[base + (int)field];
    return 0;
}

uint32_t cortex_emu_get_tim1_eff_ccmr1(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->tim_ccmr1_eff[0];
    }
    return e->tim_ccmr1_eff[0];
}
uint32_t cortex_emu_get_tim1_eff_ccmr2(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->tim_ccmr2_eff[0];
    }
    return e->tim_ccmr2_eff[0];
}
uint32_t cortex_emu_get_tim1_eff_ccer(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->tim_ccer_eff[0];
    }
    return e->tim_ccer_eff[0];
}

uint32_t cortex_emu_get_mem_size(void) { return CORTEX_EMU_MEM_SIZE; }
uint32_t cortex_emu_get_flash_offset(void) { return CORTEX_EMU_FLASH_OFFSET; }
uint32_t cortex_emu_get_sram_offset(void) { return CORTEX_EMU_SRAM_OFFSET; }
const uint8_t *cortex_emu_get_mem_ptr(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->mem;
    }
    return e->mem;
}
uint32_t cortex_emu_get_it_state(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->it_state;
    }
    return e->it_state;
}
uint32_t cortex_emu_get_xpsr(const cortex_emu_t *e) {
    if (e->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        return e->xpsr;
    }
    return e->xpsr;
}

int cortex_emu_set_mm32f0010(cortex_emu_t *emu, uint32_t enabled) {
    if (!enabled) {
        if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) return cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_GENERIC) == 0;
        return 1;
    }
    if ((emu->device_type == CORTEX_EMU_DEVICE_STM32C0)) return 0;
    return cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_MM32F0010) == 0;
}

void cortex_emu_set_stack_limit(cortex_emu_t *emu, uint32_t address) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    if (emu == NULL) return;
    emu->stack_limit = address;
}

uint32_t cortex_emu_get_stack_limit(const cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return emu != NULL ? emu->stack_limit : 0u;
}

void cortex_emu_warm_reset(cortex_emu_t *emu) {
    if (emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    uint64_t total_cycles = emu->total_cycles;
    cortex_emu_reset(emu);
    emu->total_cycles = total_cycles;
}

uint32_t cortex_emu_get_irq_entry_count(const cortex_emu_t *e, uint32_t irq) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return irq < MAX_IRQ ? e->irq_entry_count[irq] : 0;
}

uint32_t cortex_emu_get_stack_low_water(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->stack_low_water;
}

uint32_t cortex_emu_get_peak_stack_usage(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->stack_low_water <= e->stack_top ? e->stack_top - e->stack_low_water : 0u;
}

static int32_t debug_scope_value(const cortex_emu_t *e, uint32_t type, uint32_t index) {
    uint32_t port = index >> 4;
    uint32_t pin = index & 15u;
    switch (type) {
        case CORTEX_EMU_SCOPE_GPIO_INPUT: return port < GPIO_PORTS ? (int32_t)((e->gpio_idr[port] >> pin) & 1u) : 0;
        case CORTEX_EMU_SCOPE_GPIO_OUTPUT: return port < GPIO_PORTS ? (int32_t)((emu_gpio_output_state(e, port) >> pin) & 1u) : 0;
        case CORTEX_EMU_SCOPE_ADC_CHANNEL: return index < ADC_CHANNELS ? (int32_t)e->adc_channel_values[index] : 0;
        case CORTEX_EMU_SCOPE_TIM1_OUTPUT: return index < 6u ? (int32_t)((e->tim1_output_state >> index) & 1u) : 0;
        case CORTEX_EMU_SCOPE_TIM1_OUTPUT_ENABLE: return index < 6u ? (int32_t)((e->tim1_output_enable >> index) & 1u) : 0;
        case CORTEX_EMU_SCOPE_BLDC_PHASE_CURRENT_MA: return index < 3u ? (int32_t)(e->bldc_phase_current[index] * 1000.0) : 0;
        case CORTEX_EMU_SCOPE_BLDC_BUS_CURRENT_MA: return (int32_t)(e->bldc_bus_current * 1000.0);
        case CORTEX_EMU_SCOPE_BLDC_HALL_STATE: return (int32_t)e->bldc_hall_state;
        case CORTEX_EMU_SCOPE_SIMULATED_PWM:
            if (index >= DEBUG_SCOPE_MAX_SIGNALS || e->debug_scope_sim_pwm_period[index] == 0 ||
                e->total_cycles < e->debug_scope_sim_pwm_start[index] || e->total_cycles >= e->debug_scope_sim_pwm_end[index])
                return 0;
            return (int32_t)(((e->total_cycles - e->debug_scope_sim_pwm_start[index]) % e->debug_scope_sim_pwm_period[index]) <
                             e->debug_scope_sim_pwm_high[index]);
        default: return 0;
    }
}

void emu_debug_scope_sample(cortex_emu_t *e) {
    if (!e->debug_scope_enabled || e->debug_scope_signal_count == 0u) return;
    int32_t values[DEBUG_SCOPE_MAX_SIGNALS];
    uint32_t changed = 0;
    for (uint32_t signal = 0; signal < e->debug_scope_signal_count; signal++) {
        values[signal] = debug_scope_value(e, e->debug_scope_types[signal], e->debug_scope_indices[signal]);
        if (e->debug_scope_has_baseline && values[signal] != e->debug_scope_last_values[signal]) changed |= 1u << signal;
    }
    if (!e->debug_scope_has_baseline) {
        e->debug_scope_epoch_cycles = e->total_cycles;
        e->debug_scope_has_baseline = 1;
        changed = e->debug_scope_signal_count == 32u ? 0xffffffffu : (1u << e->debug_scope_signal_count) - 1u;
    }
    if (changed != 0u) {
        if (e->debug_scope_count >= DEBUG_SCOPE_MAX_CHECKPOINTS) {
            e->debug_scope_overflow_count++;
        } else {
            uint32_t slot = (e->debug_scope_head + e->debug_scope_count) % DEBUG_SCOPE_MAX_CHECKPOINTS;
            e->debug_scope_cycles[slot] = e->total_cycles - e->debug_scope_epoch_cycles;
            e->debug_scope_masks[slot] = changed;
            for (uint32_t signal = 0; signal < e->debug_scope_signal_count; signal++)
                e->debug_scope_values[slot * DEBUG_SCOPE_MAX_SIGNALS + signal] = values[signal];
            e->debug_scope_count++;
        }
    }
    for (uint32_t signal = 0; signal < e->debug_scope_signal_count; signal++) e->debug_scope_last_values[signal] = values[signal];
}

void cortex_emu_debug_scope_start(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    e->debug_scope_enabled = 1;
}

void cortex_emu_debug_scope_stop(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    e->debug_scope_enabled = 0;
}

void cortex_emu_debug_scope_clear(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    e->debug_scope_head = 0;
    e->debug_scope_count = 0;
    e->debug_scope_overflow_count = 0;
    e->debug_scope_has_baseline = 0;
}

void cortex_emu_debug_scope_checkpoint(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    if (!e->debug_scope_enabled || e->debug_scope_signal_count == 0u || e->debug_scope_count >= DEBUG_SCOPE_MAX_CHECKPOINTS) return;
    uint32_t slot = (e->debug_scope_head + e->debug_scope_count) % DEBUG_SCOPE_MAX_CHECKPOINTS;
    if (!e->debug_scope_has_baseline) {
        e->debug_scope_epoch_cycles = e->total_cycles;
        e->debug_scope_has_baseline = 1;
    }
    for (uint32_t signal = 0; signal < e->debug_scope_signal_count; signal++) {
        int32_t value = debug_scope_value(e, e->debug_scope_types[signal], e->debug_scope_indices[signal]);
        e->debug_scope_values[slot * DEBUG_SCOPE_MAX_SIGNALS + signal] = value;
        e->debug_scope_last_values[signal] = value;
    }
    e->debug_scope_cycles[slot] = e->total_cycles - e->debug_scope_epoch_cycles;
    e->debug_scope_masks[slot] = e->debug_scope_signal_count == 32u ? 0xffffffffu : (1u << e->debug_scope_signal_count) - 1u;
    e->debug_scope_count++;
}

void cortex_emu_debug_scope_configure_simulated_pwm(cortex_emu_t *e, uint32_t channel, uint32_t start_cycles, uint32_t end_cycles,
                                                    uint32_t period_cycles, uint32_t high_cycles) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    if (channel >= DEBUG_SCOPE_MAX_SIGNALS || start_cycles >= end_cycles || period_cycles == 0 || high_cycles > period_cycles) return;
    e->debug_scope_sim_pwm_start[channel] = start_cycles;
    e->debug_scope_sim_pwm_end[channel] = end_cycles;
    e->debug_scope_sim_pwm_period[channel] = period_cycles;
    e->debug_scope_sim_pwm_high[channel] = high_cycles;
}

int cortex_emu_debug_scope_select(cortex_emu_t *e, uint32_t type, uint32_t index) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    if (e->debug_scope_signal_count >= DEBUG_SCOPE_MAX_SIGNALS || e->debug_scope_has_baseline) return 0;
    uint32_t signal = e->debug_scope_signal_count++;
    e->debug_scope_types[signal] = type;
    e->debug_scope_indices[signal] = index;
    return 1;
}

uint32_t cortex_emu_debug_scope_signal_count(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->debug_scope_signal_count;
}

uint32_t cortex_emu_debug_scope_count(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->debug_scope_count;
}

uint32_t cortex_emu_debug_scope_overflow_count(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->debug_scope_overflow_count;
}

uint32_t cortex_emu_debug_scope_get(const cortex_emu_t *e, uint32_t checkpoint, uint32_t field) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    if (checkpoint >= e->debug_scope_count || field >= 3u + DEBUG_SCOPE_MAX_SIGNALS) return 0;
    uint32_t slot = (e->debug_scope_head + checkpoint) % DEBUG_SCOPE_MAX_CHECKPOINTS;
    if (field == 0u) return (uint32_t)e->debug_scope_cycles[slot];
    if (field == 1u) return (uint32_t)(e->debug_scope_cycles[slot] >> 32);
    if (field == 2u) return e->debug_scope_masks[slot];
    return (uint32_t)e->debug_scope_values[slot * DEBUG_SCOPE_MAX_SIGNALS + field - 3u];
}

void cortex_emu_debug_scope_discard(cortex_emu_t *e, uint32_t checkpoints) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    if (checkpoints > e->debug_scope_count) checkpoints = e->debug_scope_count;
    e->debug_scope_head = (e->debug_scope_head + checkpoints) % DEBUG_SCOPE_MAX_CHECKPOINTS;
    e->debug_scope_count -= checkpoints;
}

void cortex_emu_i2c_request_read(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    if (e->core_type < CORTEX_EMU_CORE_M3 && (e->rcc_apb1enr & (1u << 21)) == 0) return;
    if ((e->i2c_enr & 1u) == 0u || (e->i2c_cr1 & (1u << 6)) != 0u) return;
    e->i2c_rawisr |= (1u << 5); /* RD_REQ */
    if ((e->i2c_imr & (1u << 5)) != 0u) e->nvic_pending |= (1u << 23);
}

void cortex_emu_i2c_stop(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    if (e->core_type < CORTEX_EMU_CORE_M3 && (e->rcc_apb1enr & (1u << 21)) == 0) return;
    if ((e->i2c_enr & 1u) == 0u || (e->i2c_cr1 & (1u << 6)) != 0u) return;
    e->i2c_rawisr |= (1u << 9); /* STOP_DET */
    if ((e->i2c_imr & (1u << 9)) != 0u) e->nvic_pending |= (1u << 23);
}

uint32_t cortex_emu_get_tim1_reference_state(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return emu_tim1_reference_state(e);
}

uint32_t cortex_emu_get_tim1_output_state(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return emu_tim1_output_state(e);
}

uint32_t cortex_emu_get_tim1_output_enable(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return emu_tim1_output_enable(e);
}

uint32_t cortex_emu_get_sysclk_hz(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->clock_sysclk_hz;
}

uint32_t cortex_emu_get_hclk_hz(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->clock_hclk_hz;
}

uint32_t cortex_emu_get_pclk_hz(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->clock_pclk_hz;
}

uint32_t cortex_emu_get_timer_clock_hz(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->clock_tim_hz;
}

uint32_t cortex_emu_get_adc_clock_hz(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->clock_adc_hz;
}

void cortex_emu_tim1_trace_start(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    e->tim1_trace_count = 0;
    e->tim1_trace_enabled = 1;
}

void cortex_emu_tim1_trace_stop(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    e->tim1_trace_enabled = 0;
}

uint32_t cortex_emu_tim1_trace_count(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->tim1_trace_count;
}

uint32_t cortex_emu_tim1_trace_get(const cortex_emu_t *e, uint32_t index, uint32_t field) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    if (index >= e->tim1_trace_count || field >= 4) return 0;
    return e->tim1_trace_log[index * 4 + field];
}

void cortex_emu_tim3_trace_start(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    e->tim3_trace_count = 0;
    e->tim3_trace_enabled = 1;
}

void cortex_emu_tim3_trace_stop(cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    e->tim3_trace_enabled = 0;
}

uint32_t cortex_emu_tim3_trace_count(const cortex_emu_t *e) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    return e->tim3_trace_count;
}

uint32_t cortex_emu_tim3_trace_get(const cortex_emu_t *e, uint32_t index, uint32_t field) {
    if (e->device_type != CORTEX_EMU_DEVICE_MM32F0010) return 0;
    if (index >= e->tim3_trace_count || field >= 4) return 0;
    return e->tim3_trace_log[index * 4 + field];
}
