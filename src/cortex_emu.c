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

typedef char cortex_emu_matrix_count_check[(CORTEX_EMU_MCU_MATRIX_COUNT == 14u) ? 1 : -1];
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
        F1_COMPAT(0x40003800u),
        F1_COMPAT(0x40004400u),
        F1_COMPAT(0x40004800u),
        F1_COMPAT(0x40005400u),
        F1_COMPAT(0x40006400u),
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
    if (emu) emu_nrf52840_free(emu);
    if (emu) emu_w600_free(emu);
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
    emu->cpu_features = EMU_FEATURE_DSP | EMU_FEATURE_FPU;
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
    if (emu->production_machine && !emu->rp2350_hw->rp2350_rom_loaded &&
        emu_machine_map_memory(emu->production_machine, 0, emu->rp2350_hw->rp2350_rom, size, 0) != EMU_OK)
        return -1;
    memcpy(emu->rp2350_hw->rp2350_rom, image, size);
    emu->rp2350_hw->rp2350_rom_loaded = 1;
    return 0;
}

uint32_t cortex_emu_get_rp2350_stop(const cortex_emu_t *emu, uint32_t field) { return emu && field < 4 ? emu->rp2350_stop[field] : 0; }

int cortex_emu_start_rp2350_core1(cortex_emu_t *emu, uint32_t rom_thumb_entry) {
    if (!emu || emu->device_type != CORTEX_EMU_DEVICE_RP2350 || emu->rp2350_owner || !(rom_thumb_entry & 1u)) return -1;
    uint32_t entry_addr = rom_thumb_entry & ~1u;
    int in_rom = emu->rp2350_hw->rp2350_rom_loaded && entry_addr < sizeof(emu->rp2350_hw->rp2350_rom);
    int in_sram = entry_addr >= emu->sram_base && entry_addr < emu->sram_base + emu->sram_size;
    if (!in_rom && !in_sram) return -1;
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
    core->regs[13] = in_sram ? (emu->sram_base + 0x34000u) : 0u;
    core->regs[14] = UINT32_MAX;
    core->regs[15] = entry_addr;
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
static emu_result_t rp2350_compat_access(cortex_emu_t *emu, uint32_t core, emu_access_t op, uint32_t addr, uint64_t *value) {
    if (!((addr >= 0x40000000u && addr < 0x60000000u) || (addr >= 0xd0000000u && addr < 0xd0000200u))) return EMU_UNSUPPORTED;
    emu->rp2350_hw->clock_now = emu->total_cycles;
    if (emu->production_machine) return emu_machine_access(emu->production_machine, core, op, addr, 4, value);
    return rp2350_device_ops.access(emu->rp2350_hw, core, op, addr, 4, value);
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
    emu->rp2350_hw->irq_valid = 0;
    return 0;
}

int cortex_emu_rp2350_usb_setup(cortex_emu_t *emu, uint32_t address, const uint8_t setup[8]) {
    if (!setup || !rp2350_usb_addressed(emu && emu->device_type == CORTEX_EMU_DEVICE_RP2350 ? emu->rp2350_hw : NULL, address)) return -2;
    if (emu->rp2350_hw->rp2350_usb_regs[0x50 / 4] & 0xa0000u) return -1;
    memcpy(emu->rp2350_hw->rp2350_usb_dpram, setup, 8);
    emu->rp2350_hw->rp2350_usb_regs[0x68 / 4] = 0;
    emu->rp2350_hw->rp2350_usb_regs[0x50 / 4] |= 0x20000u;
    emu->rp2350_hw->irq_valid = 0;
    return 0;
}

int cortex_emu_rp2350_usb_packet(cortex_emu_t *emu, uint32_t address, uint32_t endpoint, uint8_t *data, uint32_t size) {
    if (!rp2350_usb_addressed(emu && emu->device_type == CORTEX_EMU_DEVICE_RP2350 ? emu->rp2350_hw : NULL, address) ||
        (endpoint & ~0x8fu) || (!data && size))
        return -2;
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
    emu->rp2350_hw->irq_valid = 0;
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
    if (!emu || device > CORTEX_EMU_DEVICE_W600 || device == CORTEX_EMU_DEVICE_RP2350) return -1;
    int extended_allowed =
        device == CORTEX_EMU_DEVICE_GENERIC || (device >= CORTEX_EMU_DEVICE_STM32H743 && device <= CORTEX_EMU_DEVICE_W600);
    if (emu->extended_memory && !extended_allowed) return -1;
    if (device == CORTEX_EMU_DEVICE_CUSTOM && emu->core_type > CORTEX_EMU_CORE_M85) return -1;
#if !defined(__wasm__)
    if (device == CORTEX_EMU_DEVICE_CUSTOM && !emu->custom_callback) return -1;
#endif
    if ((device == CORTEX_EMU_DEVICE_STM32F103 || device == CORTEX_EMU_DEVICE_W600) && emu->core_type != CORTEX_EMU_CORE_M3) return -1;
    if ((device == CORTEX_EMU_DEVICE_STM32H743 || device == CORTEX_EMU_DEVICE_STM32H723) && emu->core_type != CORTEX_EMU_CORE_M7) return -1;
    if ((device == CORTEX_EMU_DEVICE_STM32G431 || device == CORTEX_EMU_DEVICE_STM32WB55 || device == CORTEX_EMU_DEVICE_AIR105 ||
         device == CORTEX_EMU_DEVICE_NRF52840) &&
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
         device == CORTEX_EMU_DEVICE_AIR105 || device == CORTEX_EMU_DEVICE_NRF52840) &&
        emu->core_type == CORTEX_EMU_CORE_M4)
        emu->cpu_features |= EMU_FEATURE_FPU;
    if (device == CORTEX_EMU_DEVICE_NRF52840) emu_nrf52840_reset(emu);
    if (device == CORTEX_EMU_DEVICE_W600) emu_w600_reset(emu);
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

static void reset_device_state(cortex_emu_t *emu);

void cortex_emu_reset(cortex_emu_t *emu) {
    ++emu->production_generation;
    emu_machine_destroy(emu->production_machine);
    emu->production_machine = NULL;
    emu->production_core1_bound = 0;
    reset_device_state(emu);
}

static void reset_device_state(cortex_emu_t *emu) {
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
    emu->f401_next_pc = emu->f401_load_phase = 0;
    emu->f401_deferred_irq = emu->f401_release_cycles = 0;
    emu->f103_sram_next_pc = 0;
    emu->f103_sram_pipeline = 0;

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
    emu->f103_dma_write_recovery = 0;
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
    emu->dma_stream_phase = 0;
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
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
        emu->gpio_moder[2] = 0xF0000000u; /* GPIOC: PC14/PC15 analog */
        emu->gpio_moder[3] = 0x00000030u; /* GPIOF: PF2-NRST analog */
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
    emu->adc2_cycles = 0;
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
    emu_can_reset(emu);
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
        memset(emu->rp2350_stop, 0, sizeof(emu->rp2350_stop));
        emu->scb_vtor = emu->flash_base;
        rp2350_device_reset(emu->rp2350_hw);
        emu->rp2350_rcp_sequence = 0;
        emu->rp2350_rcp_salt[0] = 0x89abcdefu;
        emu->rp2350_rcp_salt[1] = 0x01234567u;
        emu->tz_nonsecure = 0;
        emu->tz_fnc_ret_addr = 0;
        emu->sau_ctrl = 0;
        emu->sau_rnr = 0;
        memset(emu->sau_rbar, 0, sizeof(emu->sau_rbar));
        memset(emu->sau_rlar, 0, sizeof(emu->sau_rlar));
        emu->msp_ns = emu->psp_ns = emu->msplim_ns = emu->psplim_ns = 0;
        emu->primask_ns = emu->basepri_ns = emu->faultmask_ns = emu->control_ns = 0;
        emu->rp2350_exclusive_width = 0;
        emu->rp2350_actlr = 0;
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

static void rp2350_memory_stop(cortex_emu_t *emu, uint32_t addr, uint32_t width, uint32_t write, uint32_t value) {
    if (!emu->rp2350_stop[0]) {
        emu->rp2350_stop[0] = write ? CORTEX_EMU_RP2350_STOP_WRITE : CORTEX_EMU_RP2350_STOP_READ;
        emu->rp2350_stop[1] = addr;
        emu->rp2350_stop[2] = width;
        emu->rp2350_stop[3] = value;
    }
    emu->halted = 1;
}

static void rp2350_peripheral_stop(cortex_emu_t *emu, uint32_t addr, uint32_t value) {
    emu->rp2350_stop[0] = CORTEX_EMU_RP2350_STOP_FAULT;
    emu->rp2350_stop[1] = addr;
    emu->rp2350_stop[3] = value;
    emu->halted = 1;
}

static void rp2350_watchdog_reset(cortex_emu_t *emu) {
    uint32_t reason = emu->rp2350_hw->rp2350_watchdog_pending, select = emu->rp2350_hw->rp2350_watchdog_select;
    emu->rp2350_hw->rp2350_watchdog_pending = 0;
    if (!select) {
        emu->rp2350_hw->rp2350_watchdog_reason = reason;
        emu->rp2350_hw->rp2350_watchdog_ctrl &= ~0x40000000u;
        return;
    }
    if ((select & 0x01fffff3u) != 0x01fffff3u) {
        rp2350_peripheral_stop(emu, 0x40018008u, select);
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
    if (core1_entry && cortex_emu_start_rp2350_core1(emu, core1_entry)) rp2350_peripheral_stop(emu, 0x40018008u, select);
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
    if (!emu->in_cpu_exec) return 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        if (!(emu->rp2350_mpu_ctrl & 1u)) return 0;
        if ((emu->active_exception == 2 || emu->active_exception == 3) && !(emu->rp2350_mpu_ctrl & 2u)) return 0;
        if (addr >= 0xE0000000u) return 0;
        int privileged = (emu->active_exception != 0) || !(emu->control & 1u);
        unsigned matches = 0;
        int allowed = 0;
        for (unsigned r = 0; r < 8u; ++r) {
            uint32_t rbar = emu->rp2350_mpu_rbar[r];
            uint32_t rlar = emu->rp2350_mpu_rlar[r];
            if (!(rlar & 1u)) continue;
            uint32_t base = rbar & ~31u;
            uint32_t limit = rlar | 31u;
            if (addr >= base && addr + width - 1u <= limit) {
                ++matches;
                uint32_t ap = (rbar >> 1) & 3u;
                if (ap == 0u) allowed = privileged;
                else if (ap == 1u) allowed = 1;
                else if (ap == 2u) allowed = privileged && !write;
                else allowed = !write;
            }
        }
        int ok = (matches == 1u) ? allowed : (matches == 0u && privileged && (emu->rp2350_mpu_ctrl & 4u));
        if (ok) return 0;
        if (!emu->pending_mem_fault) {
            emu->pending_mem_fault = 1;
            emu->pending_mem_fault_addr = addr;
        }
        return 1;
    }
    if (!(emu->mpu_ctrl & 1u)) return 0;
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
    if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 && pc >= 0x00800000u && pc - 0x00800000u + 2u <= emu->sram_size) {
        *out_hw = mem_load16(emu->sram_ptr, pc - 0x00800000u);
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

static void mm32_account_bus_access(cortex_emu_t *emu, uint32_t addr, int write) {
    if (!emu->in_cpu_exec || emu->device_type != CORTEX_EMU_DEVICE_MM32F0010) return;
    if (addr < 0x40000000u || addr >= 0x40020000u) return;
    uint32_t ppre1 = (emu->rcc_cfgr >> 8) & 7u;
    uint32_t divider = ppre1 < 4u ? 1u : (1u << (ppre1 - 3u));
    uint32_t extra = divider == 1u ? (write ? 3u : 2u) : (divider == 2u ? 4u : divider + 2u);
    emu->instruction_bus_cycles += (int32_t)extra;
}

static void stm32c0_account_flash_read(cortex_emu_t *emu, uint32_t address) {
    if (!emu->in_cpu_exec || emu->device_type != CORTEX_EMU_DEVICE_STM32C0) return;
    uint32_t wait_states = emu->flash_acr & 7u;
    if (!wait_states) return;
    if (address - emu->flash_base >= emu->flash_size && address >= emu->flash_size) return;
    uint32_t line = address >> 3; /* 64-bit STM32C0 Flash read buffer */
    if (line != emu->flash_data_last_line) {
        emu->instruction_bus_cycles += (int32_t)wait_states;
        emu->flash_data_last_line = line;
    }
}

static inline void stm32f103_account_apb_word(cortex_emu_t *emu, uint32_t addr, int write) {
    if (!emu->in_cpu_exec || emu->device_type != CORTEX_EMU_DEVICE_STM32F103 || (addr & 3u)) return;
    /* DMA1 ISR polls from SRAM take one more HCLK than ordinary loads. */
    if (!write && addr == 0x40020000u) {
        ++emu->instruction_bus_cycles;
        return;
    }
    unsigned shift;
    if (addr - 0x40000000u < 0x400u || addr - 0x40003800u < 0x400u)
        shift = 8; /* TIM2 and SPI2 on APB1 */
    else if (addr - 0x40012400u < 0xc00u || addr - 0x40010800u < 0x1c00u)
        shift = 11; /* TIM1, ADC1/2 and GPIOA-G on APB2 */
    else
        return;

    unsigned ppre = (emu->rcc_cfgr >> shift) & 7u;
    unsigned divider = ppre < 4u ? 1u : 1u << (ppre - 3u);
    /* Rounded-up sustained cycles for aligned timer words issued from SRAM.
       Dividers 1, 2 and 4 were measured. Larger dividers extrapolate the bridge. */
    unsigned access_cycles = divider == 1u ? (write ? 4u : 5u) : 2u * divider + (write ? 1u : 2u);
    if (shift == 8u && divider == 2u && (emu->last_pc - emu->flash_base < emu->flash_size || emu->last_pc < emu->flash_size))
        access_cycles = 4;
    emu->instruction_bus_cycles += (int32_t)(access_cycles - 2u);
}

static int stm32f103_direct_branch_taken(cortex_emu_t *emu, uint32_t pc, uint32_t hw, uint32_t hw2, int wide) {
    if (wide) {
        if ((hw & 0xf800u) != 0xf000u) return 0;
        if ((hw2 & 0xd000u) == 0x9000u) return 1;
        uint32_t condition = (hw >> 6) & 0xfu;
        return (hw2 & 0xd000u) == 0x8000u && condition < 14u && emu_evaluate_condition(emu, condition);
    }
    if ((hw & 0xf800u) == 0xe000u) return 1;
    if ((hw & 0xf000u) == 0xd000u) {
        uint32_t condition = (hw >> 8) & 0xfu;
        return condition < 14u && emu_evaluate_condition(emu, condition);
    }
    return (hw & 0xf500u) == 0xb100u && emu->regs[15] != pc + 2u;
}

enum { F103_SRAM_LOAD = 16, F103_SRAM_LOAD_OVERLAPPED = 8, F103_SRAM_STORE = 32, F103_SRAM_DATA = 64 };

static uint32_t stm32f103_sram_insn_cycles(cortex_emu_t *emu, uint32_t pc, uint32_t hw, uint32_t hw2, int wide, int taken, uint32_t cycles,
                                           f103_sram_restart_t *restart) {
    /* Aligned narrow word loads can overlap by one cycle in pairs. A read
       of the preceding load's destination as the base must wait for it. */
    int sequential = pc == emu->f103_sram_next_pc;
    uint32_t previous = sequential ? emu->f103_sram_pipeline : 0;
    emu->f103_sram_next_pc = pc + (wide ? 4u : 2u);
    emu->f103_sram_pipeline = emu->f103_sram_read || emu->f103_sram_write ? F103_SRAM_DATA : 0;
    if (!sequential) emu->f103_sram_pipeline |= F103_SRAM_REFILL;
    if (!wide && (hw & 0xf800u) == 0x6800u && emu->f103_sram_word_reads == 1) {
        int overlap = (previous & (F103_SRAM_LOAD | F103_SRAM_LOAD_OVERLAPPED)) == F103_SRAM_LOAD && ((hw >> 3) & 7u) != (previous & 7u);
        emu->f103_sram_pipeline |= F103_SRAM_LOAD | (overlap ? F103_SRAM_LOAD_OVERLAPPED : 0) | (hw & 7u);
        return overlap ? 1u : 2u;
    }
    if (!wide && (hw & 0xf800u) == 0x6000u && emu->f103_sram_word_writes == 1) {
        /* Sustained stores fill the write pipeline. DWT resolves one
           additional cycle per eight aligned word stores. */
        uint32_t phase = ((previous & F103_SRAM_STORE ? previous & 7u : 0u) + 1u) & 7u;
        if (previous & F103_SRAM_STORE) *restart = F103_SRAM_STORE_RESTART;
        emu->f103_sram_pipeline |= F103_SRAM_STORE | phase;
        return phase ? 2u : 3u;
    }
    if (taken) return 4u;
    if (!wide && (hw & 0xf000u) == 0xc000u) {
        if (emu->f103_sram_word_reads) return emu->f103_sram_word_reads + 2u;
        if (emu->f103_sram_word_writes) return emu->f103_sram_word_writes + 2u;
    }
    if (!wide) return cycles;
    if (hw == 0xf3bfu && ((hw2 & 0xfff0u) == 0x8f40u || (hw2 & 0xfff0u) == 0x8f50u)) return 4u;
    if ((hw & 0xffd0u) == 0xe890u && emu->f103_sram_word_reads) return emu->f103_sram_word_reads + 2u;
    if ((hw & 0xffd0u) == 0xe880u && emu->f103_sram_word_writes) return emu->f103_sram_word_writes + 3u;
    if (((hw & 0xfff0u) == 0xf8c0u && emu->f103_sram_word_writes) || (hw & 0xfff0u) == 0xfba0u) return 3u;
    if (((hw & 0xfff0u) == 0xfb90u || (hw & 0xfff0u) == 0xfbb0u) && (hw2 & 0xf0f0u) == 0xf0f0u) return 10u;
    return cycles < 2u ? 2u : cycles;
}

static int stm32f103_cpu_sram_access(const cortex_emu_t *emu, uint32_t addr) {
    return emu->in_cpu_exec && emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr - emu->sram_base < emu->sram_size;
}

static uint32_t stm32f103_flash_insn_cycles(cortex_emu_t *emu, uint32_t offset, int wide, int taken, uint32_t cycles) {
    unsigned wait = emu->flash_acr & 7u;
    if (!(emu->flash_acr & 0x10u)) {
        emu->flash_fetch_last_word = UINT32_MAX;
        emu->f103_flash_busy_lines = 0;
        if (taken) return 2u + 2u * wait;
        /* Without prefetch, two consecutive narrow instructions share a fetched word. */
        unsigned word_cost = wide ? wait + 1u : ((offset & 2u) || wait < 2u ? 1u : wait);
        return cycles > word_cost ? cycles : word_cost;
    }

    /* One active 64-bit line and a sequential fill in flight. Its latency
       can hide behind instruction execution when the next line is reached. */
    uint32_t first = offset >> 3;
    uint32_t last = (offset + (wide ? 3u : 1u)) >> 3;
    uint64_t now = emu->total_cycles;
    for (uint32_t line = first; line <= last; ++line) {
        if (line == emu->flash_fetch_last_word) continue;
        if (emu->flash_fetch_last_word != UINT32_MAX && line == emu->flash_fetch_last_word + 1u) {
            if (wait && emu->f103_flash_next_line_ready >= now) {
                now = emu->f103_flash_next_line_ready;
                /* DWT shows one extra HCLK per four consecutive demand-limited
                   fills at both one and two wait states. Slack breaks the run. */
                if (++emu->f103_flash_busy_lines == 4u) {
                    ++now;
                    emu->f103_flash_busy_lines = 0;
                }
            } else {
                emu->f103_flash_busy_lines = 0;
            }
        } else {
            now += wait;
            emu->f103_flash_busy_lines = 0;
        }
        emu->flash_fetch_last_word = line;
        emu->f103_flash_next_line_ready = now + wait + 1u;
    }
    if (taken) {
        cycles = 2u;
        uint32_t target = emu->regs[15] >= emu->flash_base ? emu->regs[15] - emu->flash_base : emu->regs[15];
        /* A forward redirect that skips the sequential fetch block and
           lands in an upper word needs a second word across the boundary.
           A same-lane stride of one line keeps the sequential request. */
        if (target < emu->flash_size && target > offset + 8u && (target & 4u)) {
            uint32_t target_line = target >> 3;
            cycles += wait;
            if (wait == 2u && target_line == last + 1u) ++cycles;
        }
    }
    return cycles + (uint32_t)(now - emu->total_cycles);
}

static uint32_t stm32f103_exception_entry_cycles(const cortex_emu_t *emu, uint32_t interrupted_pc) {
    if (interrupted_pc - emu->sram_base < emu->sram_size && emu->regs[15] - emu->sram_base < emu->sram_size &&
        emu->scb_vtor - emu->sram_base < emu->sram_size && emu->regs[13] - emu->sram_base < emu->sram_size)
        return 18u;
    return 12u + (emu->flash_acr & 7u);
}

static uint32_t stm32f103_flash_data_cycles(const cortex_emu_t *emu, int code_in_flash) {
    unsigned wait = emu->flash_acr & 7u;
    if (!code_in_flash) return wait + 1u;
    /* Sustained aligned DCode reads contend with instruction fetches on the array. */
    static const uint8_t without_prefetch[] = {2u, 4u, 7u};
    static const uint8_t with_prefetch[] = {2u, 3u, 5u};
    return wait <= 2u ? (emu->flash_acr & 0x10u ? with_prefetch : without_prefetch)[wait] : 3u * (wait + 1u);
}

static int stm32f103_nvic_priority_lane(const cortex_emu_t *emu, uint32_t addr, unsigned width) {
    uint32_t offset = addr - 0xe000e400u;
    return emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && !(addr & (width - 1u)) && offset <= (uint32_t)emu_irq_count(emu) - width;
}

static void f103_flash_wait(cortex_emu_t *emu, uint32_t address) {
    if (emu->device_type != CORTEX_EMU_DEVICE_STM32F103 || !emu->flash_busy_cycles ||
        (address >= emu->flash_size && address - emu->flash_base >= emu->flash_size)) return;
    emu->instruction_bus_cycles += (int32_t)emu->flash_busy_cycles;
    emu_flash_tick(emu, emu->flash_busy_cycles);
}

uint32_t cortex_emu_read8(cortex_emu_t *emu, uint32_t addr) {
    if (emu->in_cpu_exec) f103_flash_wait(emu, addr);
    if (emu_mpu_reject_data(emu, addr, 1, 0)) return 0;
    if (stm32f103_nvic_priority_lane(emu, addr, 1u)) return (emu_nvic_read(emu, addr & ~3u) >> ((addr & 3u) * 8u)) & 0xffu;
    if (stm32f103_cpu_sram_access(emu, addr)) emu->f103_sram_read = 1;
    if (addr < 0x40000000u && !emu->machine_watch && !emu->profile_active) {
        if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 && addr >= 0x00800000u && addr - 0x00800000u < emu->sram_size) {
            return emu->sram_ptr[addr - 0x00800000u];
        }
        uint32_t off = addr - emu->sram_base;
        if (off < emu->sram_size) {
            stm32c0_account_sram_contention(emu);
            return (uint32_t)mem_load8(emu->sram_ptr, off);
        }
        off = addr - emu->flash_base;
        if (off < emu->flash_size) {
            if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010)
                mm32_account_flash_read(emu, addr);
            else if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0)
                stm32c0_account_flash_read(emu, addr);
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
    if (emu->in_cpu_exec) f103_flash_wait(emu, addr);
    if (emu_mpu_reject_data(emu, addr, 2, 0)) return 0;
    if (stm32f103_nvic_priority_lane(emu, addr, 2u)) return (emu_nvic_read(emu, addr & ~3u) >> ((addr & 3u) * 8u)) & 0xffffu;
    if (stm32f103_cpu_sram_access(emu, addr)) emu->f103_sram_read = 1;
    if (addr < 0x40000000u && !emu->machine_watch && !emu->profile_active) {
        if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 && addr >= 0x00800000u && addr - 0x00800000u + 2u <= emu->sram_size) {
            return mem_load16(emu->sram_ptr, addr - 0x00800000u);
        }
        uint32_t off = addr - emu->sram_base;
        if (off < emu->sram_size && 2u <= emu->sram_size - off) {
            stm32c0_account_sram_contention(emu);
            return (uint32_t)mem_load16(emu->sram_ptr, off);
        }
        off = addr - emu->flash_base;
        if (off < emu->flash_size && 2u <= emu->flash_size - off) {
            if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010)
                mm32_account_flash_read(emu, addr);
            else if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0)
                stm32c0_account_flash_read(emu, addr);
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
        mm32_account_bus_access(emu, addr, 0);
        if (0) return emu_bitband_read(emu, addr);
        uint32_t sr = emu_periph_read(emu, addr);
        if (sr != PERIPH_NOT_HANDLED) return sr & 0xFFFF;
        int32_t off = emu_translate_addr(emu, addr);
        if (off < 0 || off >= CORTEX_EMU_MEM_SIZE - 1) return 0;
        return (uint32_t)mem_load16(emu->mem, (uint32_t)off);
    }

    if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 && addr >= 0x00800000u && addr - 0x00800000u + 2u <= emu->sram_size) {
        return (uint32_t)mem_load16(emu->sram_ptr, addr - 0x00800000u);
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
    if (emu->in_cpu_exec) f103_flash_wait(emu, addr);
    if (emu_mpu_reject_data(emu, addr, 4, 0)) return 0;
    stm32f103_account_apb_word(emu, addr, 0);
    if (stm32f103_cpu_sram_access(emu, addr)) emu->f103_sram_read = 1;
    if (emu->in_cpu_exec && emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && !(addr & 3u)) {
        if (addr - emu->sram_base < emu->sram_size)
            ++emu->f103_sram_word_reads;
        else if (addr - emu->flash_base < emu->flash_size || addr < emu->flash_size)
            ++emu->f103_flash_word_reads;
    }
    if (emu->in_cpu_exec && emu->device_type == CORTEX_EMU_DEVICE_NRF52840 && addr == 0xe0001004u) {
        emu->instruction_bus_cycles -= 1;
    }
    if (emu->in_cpu_exec && emu->device_type == CORTEX_EMU_DEVICE_W600) {
        if (addr == 0xe000e018u) emu->instruction_bus_cycles -= 1;
        else if (addr >= emu->flash_base && addr < emu->flash_base + emu->flash_size) emu->instruction_bus_cycles += 74;
        else if (addr >= 0x40010000u && addr < 0x40020000u) emu->instruction_bus_cycles += (w600_cpu_div(emu) <= 2u ? 7 : 4);
    }
    if (addr < 0x40000000u && !emu->machine_watch && !emu->profile_active) {
        if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 && addr >= 0x00800000u && addr - 0x00800000u + 4u <= emu->sram_size) {
            return mem_load32(emu->sram_ptr, addr - 0x00800000u);
        }
        uint32_t off = addr - emu->sram_base;
        if (off < emu->sram_size && 4u <= emu->sram_size - off) {
            stm32c0_account_sram_contention(emu);
            return mem_load32(emu->sram_ptr, off);
        }
        off = addr - emu->flash_base;
        if (off < emu->flash_size && 4u <= emu->flash_size - off) {
            if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010)
                mm32_account_flash_read(emu, addr);
            else if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0)
                stm32c0_account_flash_read(emu, addr);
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
        cortex_emu_t *cpu = emu, *owner = cpu->rp2350_owner ? cpu->rp2350_owner : cpu;
        if (addr == 0xe0001000u || addr == 0xe0001004u || addr == 0xe000edfcu) return emu_periph_read(cpu, addr);
        if (addr == 0xe000e008u) return cpu->rp2350_actlr;
        if (addr == 0xe000ed00u) return 0x411fd210u;
        if (addr == 0xe000ed04u || addr == 0xe000ed08u || addr == 0xe000ed24u || addr == 0xe000ed28u) return emu_scb_read(cpu, addr);
        if (addr == 0xe000ed10u) return cpu->rp2350_scr;
        if (addr == 0xe000ed88u) return cpu->fpu_cpacr;
        if (addr == 0xe000ed90u) return 8u << 8;
        if (addr == 0xe000ed94u) return cpu->rp2350_mpu_ctrl;
        if (addr == 0xe000ed98u) return cpu->rp2350_mpu_rnr;
        if (addr == 0xe000ed9cu) return cpu->rp2350_mpu_rbar[cpu->rp2350_mpu_rnr];
        if (addr == 0xe000eda0u) return cpu->rp2350_mpu_rlar[cpu->rp2350_mpu_rnr];
        if (addr == 0xe000edc0u || addr == 0xe000edc4u) return emu_periph_read(cpu, addr);
        if (addr == 0xe000edd0u) return cpu->sau_ctrl;
        if (addr == 0xe000edd4u) return 8u; /* SAU_TYPE: 8 regions on RP2350 Cortex-M33 */
        if (addr == 0xe000edd8u) return cpu->sau_rnr;
        if (addr == 0xe000eddcu) return cpu->sau_rbar[cpu->sau_rnr];
        if (addr == 0xe000ede0u) return cpu->sau_rlar[cpu->sau_rnr];
        if (addr >= 0xe000e010u && addr <= 0xe000e01cu && !(addr & 3u)) return emu_systick_read(cpu, addr);
        if (rp2350_nvic_word(addr)) return emu_nvic_read(cpu, addr);
        if (addr == 0x40018004u) return owner->rp2350_core1_off;
        uint64_t value = 0;
        if (rp2350_compat_access(owner, cpu != owner, EMU_READ, addr, &value) == EMU_OK) return (uint32_t)value;
    }
    if (rp2350_reject_access(emu, addr, 4, 0, 0)) return 0;
    if (emu->extended_memory && addr < 0x40000000u) {
        if (emu->core_type >= CORTEX_EMU_CORE_M3 && emu_is_bitband(addr)) return emu_bitband_read(emu, addr);
        if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 && addr >= 0x10000000u && addr < 0x10002000u)
            return emu_nrf52840_read(emu, addr);
        uint8_t *memory = extended_ptr(emu, addr, 4, 0);
        return memory ? mem_load32(memory, 0) : 0;
    }
    if (custom_mmio(emu, addr)) return custom_event(emu, CORTEX_EMU_CUSTOM_READ, addr, 4, 0);
    stm32c0_account_bus_read(emu, addr);
    if (emu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
        mm32_account_flash_read(emu, addr);
        mm32_account_bus_access(emu, addr, 0);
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
    if (stm32f103_nvic_priority_lane(emu, addr, 1u)) {
        unsigned shift = (addr & 3u) * 8u;
        uint32_t word = emu_nvic_read(emu, addr & ~3u);
        emu_nvic_write(emu, addr & ~3u, (word & ~(0xffu << shift)) | ((val & 0xf0u) << shift));
        return;
    }
    if (stm32f103_cpu_sram_access(emu, addr)) emu->f103_sram_write = 1;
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
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && addr >= 0xe000e400u && addr < 0xe000e440u) {
        uint32_t aligned = addr & ~3u;
        uint32_t shift = (addr & 3u) * 8u;
        uint32_t cur = emu_nvic_read(emu, aligned);
        cur = (cur & ~(0xffu << shift)) | (((uint32_t)val & 0xf0u) << shift);
        emu_nvic_write(emu, aligned, cur);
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
    if (stm32f103_nvic_priority_lane(emu, addr, 2u)) {
        unsigned shift = (addr & 3u) * 8u;
        uint32_t word = emu_nvic_read(emu, addr & ~3u);
        emu_nvic_write(emu, addr & ~3u, (word & ~(0xffffu << shift)) | ((val & 0xf0f0u) << shift));
        return;
    }
    if (stm32f103_cpu_sram_access(emu, addr)) emu->f103_sram_write = 1;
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

    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && addr - emu->flash_base < emu->flash_size) {
        emu_f103_program16(emu, addr - emu->flash_base, (uint16_t)val);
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
    stm32f103_account_apb_word(emu, addr, 1);
    if (stm32f103_cpu_sram_access(emu, addr)) emu->f103_sram_write = 1;
    if (emu->in_cpu_exec && emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && !(addr & 3u) && addr - emu->sram_base < emu->sram_size)
        ++emu->f103_sram_word_writes;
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
        cortex_emu_t *cpu = emu, *owner = cpu->rp2350_owner ? cpu->rp2350_owner : cpu;
        uint32_t normal = addr & ~0x3000u;
        if (normal == 0x40018004u && cpu == owner && !(val & ~0x01000000u)) {
            uint32_t previous = owner->rp2350_core1_off;
            owner->rp2350_core1_off = rp2350_atomic_write(addr, previous, val);
            owner->rp2350_hw->core1_off = owner->rp2350_core1_off;
            owner->production_dirty = 1;
            if (owner->rp2350_core1_off || !previous || !cortex_emu_start_rp2350_core1(owner, owner->rp2350_core1_entry)) return;
        }
        if (addr == 0xe0001000u || addr == 0xe0001004u || addr == 0xe000edfcu) {
            emu_periph_write(cpu, addr, val);
            return;
        }
        if (addr == 0xe000ef00u) {
            unsigned irq = val & 0x1ffu;
            if (irq < 64u) cpu->nvic_pending |= UINT64_C(1) << irq;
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
        if (addr == 0xe000ed04u || addr == 0xe000ed08u || addr == 0xe000ed24u || addr == 0xe000ed28u) {
            emu_scb_write(cpu, addr, val);
            return;
        }
        if (addr == 0xe000edc0u || addr == 0xe000edc4u) return;
        if (addr == 0xe000edd0u) {
            cpu->sau_ctrl = val & 3u;
            return;
        }
        if (addr == 0xe000edd8u && val < 8u) {
            cpu->sau_rnr = val;
            return;
        }
        if (addr == 0xe000eddcu) {
            cpu->sau_rbar[cpu->sau_rnr] = val & ~31u;
            return;
        }
        if (addr == 0xe000ede0u) {
            cpu->sau_rlar[cpu->sau_rnr] = val & ~28u;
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
        uint64_t value = val;
        if (rp2350_compat_access(owner, cpu != owner, EMU_WRITE, addr, &value) == EMU_OK) {
            if (owner->watch_enabled && addr == owner->watch_addr) owner->watch_triggered = 1;
            return;
        }
    }
    if (rp2350_reject_access(emu, addr, 4, 1, val)) return;
    if (emu->extended_memory && addr < 0x40000000u) {
        if (emu->core_type >= CORTEX_EMU_CORE_M3 && emu_is_bitband(addr)) {
            emu_bitband_write(emu, addr, val);
            return;
        }
        if (emu_mpu_reject_data(emu, addr, 4, 1)) return;
        if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840 && addr < emu->flash_size &&
            emu_nrf52840_flash_write32(emu, addr, val))
            return;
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
        mm32_account_bus_access(emu, addr, 1);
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

static void emu_wcet_on_event(cortex_emu_t *emu, const emu_execution_event_t *event, uint32_t hw, uint32_t hw2) {
    uint32_t pc = (uint32_t)event->address, next_pc = (uint32_t)event->next_address;
    int is_thumb32 = event->length == 4;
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
/* The decoder supplies its already fetched instruction for ARM call metadata.
   Timing and control-flow accounting consume the common execution event. */
static void emu_wcet_instruction(cortex_emu_t *emu, uint32_t pc, uint32_t hw, uint32_t hw2, int wide, uint32_t cycles) {
    emu_execution_event_t local = {.address = pc, .length = wide ? 4u : 2u, .outcome = EMU_INSN};
    emu_execution_event_t *event = emu->execution_event ? emu->execution_event : &local;
    event->next_address = emu->regs[15];
    event->cycles = cycles;
    emu_wcet_on_event(emu, event, hw, hw2);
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

/* F401RC HSI SRAM observations, see docs/stm32f401-timing.md.
   Repeated aligned word loads overlap every other fetch after startup.
   A short backwards conditional refill depends on both halfword positions. */
static uint32_t f401_sram_cycles(cortex_emu_t *emu, uint32_t pc, uint32_t hw, uint32_t address, uint32_t cycles) {
    unsigned sequential = emu->f401_next_pc == pc;
    unsigned phase = sequential && (emu->f401_load_phase & ~3u) == address ? emu->f401_load_phase & 3u : 0;
    emu->f401_load_phase = 0;
    emu->f401_next_pc = emu->regs[15];
    unsigned sram = address - emu->sram_base < emu->sram_size;
    unsigned timer = address >= 0x40000000u && address < 0x40000400u;
    unsigned gpio = address >= 0x40020000u && address < 0x40020400u;
    if ((hw & 0xf800u) == 0x6800u && !(address & 3u) && (sram || timer || gpio)) {
        cycles = (timer ? 4u : 2u) - (phase == 2u);
        emu->f401_load_phase = address | (phase == 1u ? 2u : 1u);
    } else if ((hw & 0xf800u) == 0x6000u && sram && !(address & 3u) && !sequential) {
        ++cycles;
    } else if ((hw & 0xf000u) == 0xd000u && (hw & 0xf00u) < 0xe00u && emu->regs[15] < pc && emu->regs[15] >= emu->sram_base &&
               pc - emu->regs[15] <= 4u) {
        cycles += ((pc & 2u) == 0) + ((emu->regs[15] & 2u) != 0);
    }
    return cycles + (!sequential && (pc & 2u));
}

static uint32_t execute_step(cortex_emu_t *emu) {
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
        if (emu->wcet_enabled) emu_wcet_instruction(emu, pc, hw, hw2, is_thumb32, cycles);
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
            if (emu->can.remaining) emu_can_tick(emu, 1);
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
                emu_adc_tick(emu, 1);
                emu_dma_tick(emu);
            }
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) emu_f401_dma_advance(emu, 1u);
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
                if (emu->flash_busy_cycles) emu_flash_tick(emu, 1);
                if (!emu->profile_active && (emu->adc_conversion_cycles || emu->adc2_cycles)) emu_adc_tick(emu, 1);
                emu_f103_dma_advance(emu, 1, 0, 0, 0);
                if (emu->rcc_ahbenr & 1u) emu_dma_tick(emu);
            }
            emu->total_cycles++;
            if (emu->profile_active)
                profile_lifecycle(emu, CORTEX_EMU_CUSTOM_TICK, 1);
            else if (emu->device_type == CORTEX_EMU_DEVICE_CUSTOM)
                custom_event(emu, CORTEX_EMU_CUSTOM_TICK, 0, 0, 1);
            return 1;
        }
    }

    if (!(emu->xpsr & 0x01000000u)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);
    int f401_hsi = emu_f401_hsi_timing(emu);
    if (!(emu->primask & 1u) && !(emu->faultmask & 1u) &&
        ((emu->nvic_pending & emu->nvic_enabled) || emu->systick_pending || emu->pendsv_pending ||
         (emu->nvic_pending_ext[0] & emu->nvic_enabled_ext[0]) || (emu->nvic_pending_ext[1] & emu->nvic_enabled_ext[1]) ||
         (emu->nvic_pending_ext[2] & emu->nvic_enabled_ext[2]))) {
        int32_t exception_before = emu->active_exception;
        uint32_t interrupted_pc = emu->regs[15];
        emu_check_pending_interrupts(emu);
        if ((f401_hsi || emu->device_type == CORTEX_EMU_DEVICE_STM32C0 || emu->device_type == CORTEX_EMU_DEVICE_RP2350 ||
             emu->device_type == CORTEX_EMU_DEVICE_STM32F103) &&
            emu->active_exception != exception_before) {
            uint32_t entry_cycles =
                emu->device_type == CORTEX_EMU_DEVICE_STM32F103 ? stm32f103_exception_entry_cycles(emu, interrupted_pc) : 16u;
            if (f401_hsi) {
                entry_cycles = 12u;
                emu->f401_next_pc = emu->f401_load_phase = 0;
            }
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
                emu->f103_sram_pipeline = 0;
                emu->f103_sram_next_pc = 0;
                entry_cycles = emu_f103_dma_advance(emu, entry_cycles, 0, 0, 0);
            }
            if ((emu->systick_ctrl & 1u) || emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu_systick_tick(emu, entry_cycles);
            if (emu->tim_active_mask) emu_timer_tick(emu, entry_cycles);
            if (emu->uart_cr1[0] | emu->uart_cr1[1] | emu->uart_rx_wave_active) emu_uart_tick(emu, entry_cycles);
            if (emu->spi_tx_remaining || emu->spi2_countdown) emu_spi_tick(emu, entry_cycles);
            if (emu->can.remaining) emu_can_tick(emu, entry_cycles);
            if (!emu->profile_active && (emu->adc_conversion_cycles || emu->adc2_cycles)) emu_adc_tick(emu, entry_cycles);
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && emu->flash_busy_cycles) emu_flash_tick(emu, entry_cycles);
            emu->total_cycles += entry_cycles;
            if (f401_hsi)
                emu_f401_dma_advance(emu, entry_cycles);
            else if (emu->rcc_ahbenr & 1u)
                emu_dma_tick(emu);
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
    f103_flash_wait(emu, pc);
    emu->f103_sram_word_reads = 0;
    emu->f103_sram_word_writes = 0;
    emu->f103_flash_word_reads = 0;
    emu->f103_sram_read = 0;
    emu->f103_sram_write = 0;
    uint32_t hw = 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        const uint8_t *instruction = extended_ptr(emu, pc, 2, 0);
        if (!instruction || !rp2350_can_execute(emu, pc)) return emu_hard_fault(emu, CORTEX_EMU_FAULT_INVALID_PC);
        hw = emu->machine_access || emu->profile_active ? cortex_emu_read16(emu, pc) : mem_load16(instruction, 0);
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
            uint32_t cycles = 1;
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
                emu->f103_sram_pipeline = 0;
                int code_in_sram = pc - emu->sram_base < emu->sram_size;
                emu->f103_sram_next_pc = code_in_sram ? emu->regs[15] : 0;
                uint32_t offset = pc >= emu->flash_base ? pc - emu->flash_base : pc;
                if (offset < emu->flash_size) cycles = stm32f103_flash_insn_cycles(emu, offset, (hw >> 11) >= 0x1du, 0, cycles);
                cycles = emu_f103_dma_advance(emu, cycles + (uint32_t)emu->instruction_bus_cycles, code_in_sram, 0, 0);
                if (emu->flash_busy_cycles) emu_flash_tick(emu, cycles);
                if (!emu->profile_active && (emu->adc_conversion_cycles || emu->adc2_cycles)) emu_adc_tick(emu, cycles);
            }
            if ((emu->systick_ctrl & 1u) || emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu_systick_tick(emu, cycles);
            if (emu->tim_active_mask) emu_timer_tick(emu, cycles);
            if (emu->uart_cr1[0] | emu->uart_cr1[1] | emu->uart_rx_wave_active) emu_uart_tick(emu, cycles);
            if (emu->spi_tx_remaining || emu->spi2_countdown) emu_spi_tick(emu, cycles);
            if (emu->can.remaining) emu_can_tick(emu, cycles);
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0) {
                if (emu->adc_conversion_cycles) emu_adc_tick(emu, cycles);
                if (emu->rcc_ahbenr & 1u) emu_dma_tick(emu);
            }
            if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && (emu->dma_stream_control & 1u)) emu_f401_dma_advance(emu, cycles);
            if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840) emu_nrf52840_tick(emu, cycles);
            if (emu->device_type == CORTEX_EMU_DEVICE_W600) emu_w600_tick(emu, cycles);
            emu->total_cycles += cycles;
            if (emu->profile_active) profile_lifecycle(emu, CORTEX_EMU_CUSTOM_TICK, cycles);
            return cycles;
        }
    }

    uint32_t cycles;
    uint32_t hw2 = 0;
    int is_thumb32 = (hw >> 11) >= 0x1D;
    int32_t exception_before_insn = emu->active_exception;
    uint32_t address = 0;
    if (f401_hsi && (hw & 0xf000u) == 0x6000u) address = emu->regs[(hw >> 3) & 7u] + ((hw >> 6) & 31u) * 4u;
    uint32_t pending_before = f401_hsi ? (uint32_t)emu->nvic_pending : 0;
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

    if (f401_hsi && pc - emu->sram_base < emu->sram_size) {
        cycles = f401_sram_cycles(emu, pc, hw, address, cycles);
        if (address == 0xe000e200u && (hw & 0xf800u) == 0x6000u && !emu->f401_release_cycles) {
            emu->f401_deferred_irq = (uint32_t)emu->nvic_pending & ~pending_before;
            if (emu->f401_deferred_irq) emu->f401_release_cycles = cycles + 3u;
        }
    }
    if (emu->f401_release_cycles) {
        if (cycles >= emu->f401_release_cycles)
            emu->f401_release_cycles = emu->f401_deferred_irq = 0;
        else
            emu->f401_release_cycles -= cycles;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_W600) {
        uint32_t seq_pc = pc + (is_thumb32 ? 4u : 2u);
        int taken = (emu->regs[15] != seq_pc);
        if (pc >= emu->sram_base && pc - emu->sram_base < emu->sram_size) {
            /* W600 Cortex-M3 r2p1 System-bus SRAM: 3-cycle 32-bit fetch (1.5 cyc/16-bit, 3 cyc/32-bit), +4-cycle branch refill */
            if (is_thumb32) {
                /* LDMIA/LDMDB multi-word burst on W600 SRAM: +4 cycles for 4-word burst */
                if ((hw & 0xfe50u) == 0xe810u && (hw2 & 0xffffu)) {
                    uint32_t wcnt = (uint32_t)__builtin_popcount(hw2 & 0xffffu);
                    if (wcnt > 1u) cycles = 3u + wcnt;
                }
                if (cycles < 3u) cycles = 3u;
            } else {
                uint32_t fetch_floor = (pc & 2u) ? 2u : 1u;
                /* Single 16-bit LDR from SRAM/ROM pipelines into the 3-cycle/2-instr fetch */
                if (((hw & 0xf800u) == 0x6800u || (hw & 0xf800u) == 0x4800u || (hw & 0xfe00u) == 0x5800u) &&
                    emu->instruction_bus_cycles == 0 && cycles == 2u) {
                    cycles = fetch_floor;
                } else if ((hw & 0xf800u) == 0x6000u && emu->instruction_bus_cycles == 0) {
                    /* Single 16-bit STR to SRAM: ~2.4 cyc/instr */
                    cycles = (pc & 2u) ? 3u : 2u;
                } else if (cycles < fetch_floor) {
                    cycles = fetch_floor;
                }
            }
            if (taken) cycles += 4u;
        }
        int32_t adjusted = (int32_t)cycles + emu->instruction_bus_cycles;
        cycles = adjusted > 1 ? (uint32_t)adjusted : 1u;
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840) {
        uint32_t seq_pc = pc + (is_thumb32 ? 4u : 2u);
        int taken = (emu->regs[15] != seq_pc);
        if (pc >= emu->sram_base && pc - emu->sram_base < emu->sram_size) {
            /* nRF52840 SRAM at 0x20000000 sits on the System AHB bus (2-cycle 32-bit fetch, +2-cycle branch refill) */
            if (is_thumb32 && cycles < 2u && emu->flash_fetch_last_word != 1u) cycles = 2u;
            if (taken) cycles += 2u;
            emu->flash_fetch_last_word = (!is_thumb32 && !taken && cycles >= 2u) ? 1u : 0u;
        } else {
            /* ICode bus: Flash (0x00000000) or Code RAM alias (0x00800000) */
            if (taken && cycles == 3u) cycles = 2u;
            if (pc < emu->flash_size && !nrf52840_icache_enabled(emu)) {
                if (is_thumb32 && cycles == 1u && (pc & 4u)) cycles += 1u;
            }
            emu->flash_fetch_last_word = 0u;
        }
        int32_t adjusted = (int32_t)cycles + emu->instruction_bus_cycles;
        cycles = adjusted > 1 ? (uint32_t)adjusted : 1u;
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
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        int taken = stm32f103_direct_branch_taken(emu, pc, hw, hw2, is_thumb32);
        uint32_t offset = pc >= emu->flash_base ? pc - emu->flash_base : pc;
        int code_in_flash = offset < emu->flash_size;
        int code_in_sram = pc - emu->sram_base < emu->sram_size;
        int data_request = emu->f103_sram_read || emu->f103_sram_write;
        uint32_t next_hw;
        int load_before_nop = code_in_sram && !is_thumb32 && emu->f103_sram_read && !emu->f103_sram_write && emu->regs[15] == pc + 2u &&
                              emu_fetch16_fast(emu, pc + 2u, &next_hw) && next_hw == 0xbf00u;
        int consecutive = pc == emu->f103_sram_next_pc && (emu->f103_sram_pipeline & F103_SRAM_DATA);
        unsigned dma_turnaround = code_in_sram && data_request ? (consecutive ? 3u : 1u) : 0u;
        f103_sram_restart_t restart = emu->f103_sram_read ? F103_SRAM_LOAD_RESTART : F103_SRAM_NO_RESTART;
        if (code_in_flash) {
            cycles = stm32f103_flash_insn_cycles(emu, offset, is_thumb32, taken, cycles);
            emu->f103_sram_next_pc = 0;
            emu->f103_sram_pipeline = 0;
        } else {
            emu->flash_fetch_last_word = UINT32_MAX;
            emu->f103_flash_busy_lines = 0;
            if (code_in_sram) {
                cycles = stm32f103_sram_insn_cycles(emu, pc, hw, hw2, is_thumb32, taken, cycles, &restart);
                /* The upper halfword load can overlap its following NOP
                   with the sequential SRAM instruction fetch. */
                if (load_before_nop && (pc & 2u) && cycles == 2u) --cycles;
            } else {
                emu->f103_sram_next_pc = 0;
                emu->f103_sram_pipeline = 0;
            }
        }
        if (emu->f103_flash_word_reads) {
            uint32_t data_cycles = emu->f103_flash_word_reads * stm32f103_flash_data_cycles(emu, code_in_flash);
            if (cycles < data_cycles) cycles = data_cycles;
        }
        if (!is_thumb32 && (hw & 0xff00u) == 0xdf00u && emu->active_exception != exception_before_insn)
            cycles += stm32f103_exception_entry_cycles(emu, pc) - 1u;
        uint32_t sram_request = data_request ? cycles : (unsigned)code_in_sram;
        if (code_in_sram && !consecutive && !is_thumb32 && restart == F103_SRAM_LOAD_RESTART && cycles == 2u)
            restart = F103_SRAM_FETCH_THEN_LOAD;
        cycles += (uint32_t)emu->instruction_bus_cycles + emu->exception_return_penalty;
        /* Only the shared SRAM instruction/data path adds DMA turnaround.
           A Flash fetch does not use the SRAM slave. */
        cycles = emu_f103_dma_advance(emu, cycles, sram_request, dma_turnaround, restart);
        emu->exception_return_penalty = 0u;
    }
    if ((emu->systick_ctrl & 1u) || emu->device_type == CORTEX_EMU_DEVICE_STM32C0) emu_systick_tick(emu, cycles);
    if (emu->tim_active_mask) emu_timer_tick(emu, cycles);
    if (emu->uart_cr1[0] | emu->uart_cr1[1] | emu->uart_rx_wave_active) emu_uart_tick(emu, cycles);
    if (emu->spi_tx_remaining || emu->spi2_countdown) emu_spi_tick(emu, cycles);
    if (emu->can.remaining) emu_can_tick(emu, cycles);
    emu->total_cycles += (uint64_t)cycles;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32C0 || emu->device_type == CORTEX_EMU_DEVICE_STM32F103) {
        if (emu->flash_busy_cycles) emu_flash_tick(emu, cycles);
        if (!emu->profile_active && (emu->adc_conversion_cycles || emu->adc2_cycles)) emu_adc_tick(emu, cycles);
        if (emu->rcc_ahbenr & 1u) emu_dma_tick(emu);
    }
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && (emu->dma_stream_control & 1u)) emu_f401_dma_advance(emu, cycles);
    if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840) emu_nrf52840_tick(emu, cycles);
    if (emu->device_type == CORTEX_EMU_DEVICE_W600) emu_w600_tick(emu, cycles);
    if (emu->wcet_enabled) emu_wcet_instruction(emu, pc, hw, hw2, is_thumb32, cycles);
    if (emu->profile_active)
        profile_lifecycle(emu, CORTEX_EMU_CUSTOM_TICK, cycles);
    else if (emu->device_type == CORTEX_EMU_DEVICE_CUSTOM)
        custom_event(emu, CORTEX_EMU_CUSTOM_TICK, 0, 0, cycles);
    return cycles;
}

static uint32_t step_cpu(cortex_emu_t *emu) {
    uint32_t cycles = execute_step(emu);
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F103 && (emu->iwdg_running || (emu->wwdg_cr & 0x80u) || emu->watchdog_cause)) {
        emu_f103_watchdogs(emu, cycles);
        if (emu->watchdog_cause) {
            /* The scheduler owns the running machine. Reset the device in place,
               retaining SRAM, elapsed machine time and sticky reset flags. */
            uint64_t elapsed = emu->total_cycles;
            uint32_t flags = (emu->rcc_csr & 0xfc000000u) | emu->watchdog_cause | (1u << 26);
            reset_device_state(emu);
            emu->total_cycles = elapsed;
            emu->rcc_csr = flags;
        }
    }
    return cycles;
}

/* Compatibility CPU adapter: hardware state remains owned by the device.
   Both legacy and new callers dispatch through the machine scheduler. */
uint32_t emu_cortex_step_local(cortex_emu_t *emu) { return step_cpu(emu); }
static uint32_t rp2350_step_core(cortex_emu_t *emu, cortex_emu_t *cpu) {
    uint32_t core = cpu != emu;
    uint64_t lines = rp2350_cached_interrupt_lines(emu->rp2350_hw, core);
    if ((cpu->active_exception >= 16 && cpu->active_exception < 24) || cpu->active_exception == 30)
        lines &= ~(UINT64_C(1) << (cpu->active_exception - 16));
    if (emu->rp2350_hw->rp2350_fifo_count[core] || emu->rp2350_hw->rp2350_fifo_errors[core]) {
        const uint64_t fifo_irq = UINT64_C(1) << 25;
        if (!(cpu->nvic_pending & fifo_irq) && (cpu->rp2350_scr & 16u)) {
            cpu->rp2350_event = cpu->sleeping != 2;
            if (cpu->sleeping == 2) cpu->sleeping = 0;
        }
    }
    while (lines) {
        unsigned irq = 0;
        uint64_t bit = lines & (0ull - lines);
        while ((bit >> irq) != 1ull) ++irq;
        emu_machine_interrupt(emu->production_machine, core, irq, 1);
        lines &= lines - 1;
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
static emu_result_t borrowed_interrupt(void *state, uint32_t source, int asserted) {
    cortex_emu_t *cpu = state;
    if (source >= 64) return EMU_INVALID;
    if (asserted) cpu->nvic_pending |= UINT64_C(1) << source;
    return EMU_OK;
}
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
static void borrowed_memory_written(void *state, uint64_t address, unsigned width) {
    cortex_emu_t *cpu = state;
    if (cpu->rp2350_exclusive_width && (address & ~UINT64_C(3)) == (cpu->rp2350_exclusive_address & ~3u)) cpu->rp2350_exclusive_width = 0;
    cortex_emu_t *owner = cpu->rp2350_owner ? cpu->rp2350_owner : cpu;
    if (owner->watch_enabled && address == owner->watch_addr) owner->watch_triggered = 1;
    (void)width;
}
static const emu_cpu_backend_t borrowed_backend = {.abi = EMU_BACKEND_ABI,
                                                   .architecture = EMU_ARCH_CORTEX_M,
                                                   .destroy = borrowed_destroy,
                                                   .reset = borrowed_reset,
                                                   .step = borrowed_step,
                                                   .state = borrowed_state,
                                                   .pc = borrowed_pc,
                                                   .interrupt = borrowed_interrupt,
                                                   .save = borrowed_save,
                                                   .restore = borrowed_restore,
                                                   .memory_written = borrowed_memory_written};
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
             (emu->rp2350_hw->rp2350_rom_loaded && emu_machine_map_memory(emu->production_machine, 0, emu->rp2350_hw->rp2350_rom,
                                                                          sizeof(emu->rp2350_hw->rp2350_rom), 0) != EMU_OK) ||
             emu_machine_map_device(emu->production_machine, 0x40000000u, 0x20000000u, &rp2350_device_ops, emu->rp2350_hw) != EMU_OK ||
             emu_machine_map_device(emu->production_machine, 0xd0000000u, 0x200, &rp2350_device_ops, emu->rp2350_hw) != EMU_OK)) {
            emu_machine_destroy(emu->production_machine);
            emu->production_machine = NULL;
            return 0;
        }
        if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) emu->production_machine->defer_devices = 1;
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
static inline void production_rp2350_advance(cortex_emu_t *emu) {
    emu_machine_t *machine = emu->production_machine;
    rp2350_device_t *d = emu->rp2350_hw;
    if (machine->time == machine->device_time && !d->io_fault_pending && !d->rp2350_watchdog_pending) return;
    emu_machine_flush_devices(emu->production_machine);
    emu->rp2350_time = emu->production_machine->time;
    if (d->io_fault_pending) {
        d->io_fault_pending = 0;
        if (d->io_fault_kind == 2)
            rp2350_peripheral_stop(emu, d->io_fault_address, d->io_fault_value);
        else
            rp2350_memory_stop(emu, d->io_fault_address, d->io_fault_width, d->io_fault_kind, d->io_fault_value);
    }
    if (d->rp2350_watchdog_pending) rp2350_watchdog_reset(emu);
}
static __attribute__((noinline)) uint32_t cortex_emu_step_observed(cortex_emu_t *emu) {
    emu_execution_event_t event;
    emu_result_t result = emu_machine_step(emu->production_machine, &event);
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350) {
        if (emu->production_dirty && !production_sync(emu)) return 0;
        production_rp2350_advance(emu);
    }
    return result == EMU_OK ? (uint32_t)event.cycles : 0;
}
uint32_t cortex_emu_step(cortex_emu_t *emu) {
    if (emu->halted || emu->lockup) return 0;
    if ((!emu->production_machine || emu->production_dirty) && !production_sync(emu)) return 0;
    if (emu->device_type == CORTEX_EMU_DEVICE_RP2350 && !emu->production_trace) {
        uint32_t cycles = emu_machine_step_borrowed(emu->production_machine, borrowed_fast_step);
        if (emu->production_dirty && !production_sync(emu)) return 0;
        production_rp2350_advance(emu);
        return cycles;
    }
    return cortex_emu_step_observed(emu);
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
    if (index == 15u) emu->f401_next_pc = 0;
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
        if (port == 1 && (e->rcc_apb1enr & (1u << 14)) && (e->spi2_cr1 & 0x44u) == 0x44u) {
            for (unsigned pin = 13; pin <= 15; pin += 2) {
                uint32_t config = e->gpio_crh[1] >> (4 * (pin - 8));
                if (!(config & 3u) || (config & 12u) != 8u) continue;
                uint32_t level = pin == 13 ? e->spi2_sck : e->spi2_mosi;
                output = (output & ~(1u << pin)) | (level << pin);
            }
        }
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
        }
        static const unsigned tx_pins[] = {9, 2, 10};
        for (unsigned uart = 0; uart < sizeof(tx_pins) / sizeof(tx_pins[0]); ++uart) {
            if (port != (uart == 2u)) continue;
            if (uart == 2u && (!(e->rcc_apb1enr & (1u << 18)) || (e->afio_mapr & (3u << 4)))) continue;
            unsigned pin = tx_pins[uart];
            uint32_t config = (pin < 8 ? e->gpio_crl[port] : e->gpio_crh[port]) >> (4 * (pin % 8));
            if (!(config & 3u) || (config & 12u) != 8u || (e->uart_cr1[uart] & 0x2008u) != 0x2008u) continue;
            uint32_t level = !e->uart_tx_shift_active[uart] || e->uart_tx_level[uart];
            output = (output & ~(1u << pin)) | (level << pin);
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
