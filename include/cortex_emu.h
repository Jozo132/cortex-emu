/*
 * cortex-emu — Portable ARM Cortex-M Emulator
 *
 * Supports partial Cortex-M0, M0+, M3, M4 and experimental M33 configurations.
 * Features: Partial Thumb/Thumb-2 ISA, NVIC, SysTick, GPIO, Timers,
 *           UART, SPI, I2C, DMA, EXTI, CRC, watchdogs, and more.
 *
 * Build targets:
 *   - Native C library (static/shared) via CMake
 *   - WebAssembly via bare-metal LLVM (clang + wasm-ld, see wasm/build.sh)
 *
 * SPDX-License-Identifier: MIT
 */

#ifndef CORTEX_EMU_H
#define CORTEX_EMU_H

#include <stdint.h>
#include "emu_machine.h"

#define CORTEX_EMU_SCOPE_GPIO_INPUT 1u
#define CORTEX_EMU_SCOPE_GPIO_OUTPUT 2u
#define CORTEX_EMU_SCOPE_ADC_CHANNEL 3u
#define CORTEX_EMU_SCOPE_TIM1_OUTPUT 4u
#define CORTEX_EMU_SCOPE_TIM1_OUTPUT_ENABLE 5u
#define CORTEX_EMU_SCOPE_BLDC_PHASE_CURRENT_MA 6u
#define CORTEX_EMU_SCOPE_BLDC_BUS_CURRENT_MA 7u
#define CORTEX_EMU_SCOPE_BLDC_HALL_STATE 8u
#define CORTEX_EMU_SCOPE_SIMULATED_PWM 9u
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif
#if defined(__wasm__)
#pragma GCC visibility push(default)
#endif

/* ── Core type constants ─────────────────────────────────────────────── */
#define CORTEX_EMU_CORE_M0 0
#define CORTEX_EMU_CORE_M0PLUS 1
#define CORTEX_EMU_CORE_M3 2
#define CORTEX_EMU_CORE_M4 3
#define CORTEX_EMU_CORE_M33 4
#define CORTEX_EMU_CORE_M7 5
#define CORTEX_EMU_CORE_M55 6
#define CORTEX_EMU_CORE_M85 7

#define CORTEX_EMU_DEVICE_GENERIC 0
#define CORTEX_EMU_DEVICE_STM32F401 1
#define CORTEX_EMU_DEVICE_LEGACY_M0 CORTEX_EMU_DEVICE_GENERIC
#define CORTEX_EMU_DEVICE_STM32C0 2
#define CORTEX_EMU_DEVICE_MM32F0010 3
#define CORTEX_EMU_DEVICE_STM32F103 4
#define CORTEX_EMU_DEVICE_CUSTOM 5
#define CORTEX_EMU_DEVICE_RP2350 6
#define CORTEX_EMU_DEVICE_STM32H743 7
#define CORTEX_EMU_DEVICE_STM32H723 8
#define CORTEX_EMU_DEVICE_STM32G431 9
#define CORTEX_EMU_DEVICE_STM32WB55 10
#define CORTEX_EMU_DEVICE_AIR105 11
#define CORTEX_EMU_DEVICE_STM32N657 12
#define CORTEX_EMU_DEVICE_RA8M1 13
#define CORTEX_EMU_DEVICE_NRF52840 14
#define CORTEX_EMU_DEVICE_W600 15

#define CORTEX_EMU_CUSTOM_ABI_VERSION 1u
#define CORTEX_EMU_CUSTOM_READ 0u
#define CORTEX_EMU_CUSTOM_WRITE 1u
#define CORTEX_EMU_CUSTOM_RESET 2u
#define CORTEX_EMU_CUSTOM_TICK 3u
#define CORTEX_EMU_PROFILE_VERSION 1u
#define CORTEX_EMU_PROFILE_DISABLED 0u
#define CORTEX_EMU_PROFILE_LEGACY 1u
#define CORTEX_EMU_PROFILE_HOST 2u
#define CORTEX_EMU_PROFILE_F103_ADC1 3u
#define CORTEX_EMU_PROFILE_IRQ 4u

/* ── HardFault reason codes ──────────────────────────────────────────── */
#define CORTEX_EMU_FAULT_UNKNOWN 0
#define CORTEX_EMU_FAULT_INVALID_PC 1
#define CORTEX_EMU_FAULT_UNDEFINED_INSN 2
#define CORTEX_EMU_FAULT_STACK_OVERFLOW 3
#define CORTEX_EMU_FAULT_BAD_COND 4
#define CORTEX_EMU_FAULT_BAD_MISC 5
#define CORTEX_EMU_FAULT_UNIMPL_32 6
#define CORTEX_EMU_FAULT_RCP 7
#define CORTEX_EMU_FAULT_NO_COPROCESSOR 8

#define CORTEX_EMU_STOP_NONE 0u
#define CORTEX_EMU_STOP_UNCLASSIFIED_INSN 1u

/* ── Register indices for get_reg / set_reg ──────────────────────────── */
#define CORTEX_EMU_REG_XPSR 16
#define CORTEX_EMU_REG_PRIMASK 17
#define CORTEX_EMU_REG_CONTROL 18
#define CORTEX_EMU_REG_MSP 19
#define CORTEX_EMU_REG_PSP 20

/* ── Memory layout constants ─────────────────────────────────────────── */
#define CORTEX_EMU_MEM_SIZE 786432 /* 768 KB */
#define CORTEX_EMU_FLASH_OFFSET 0x00000
#define CORTEX_EMU_SRAM_OFFSET 0x80000
#define CORTEX_EMU_PERIPH_OFFSET 0xA0000
#define CORTEX_EMU_SYSTEM_OFFSET 0xB0000

/* ── Opaque emulator handle ──────────────────────────────────────────── */
typedef struct cortex_emu cortex_emu_t;

/* ═══════════════════════════════════════════════════════════════════════
 *  Lifecycle
 * ═══════════════════════════════════════════════════════════════════════ */

/** Allocate and return a new emulator instance.  Returns NULL on failure. */
cortex_emu_t *cortex_emu_create(void);

/** Free an emulator instance. */
void cortex_emu_destroy(cortex_emu_t *emu);

/* ═══════════════════════════════════════════════════════════════════════
 *  Configuration
 * ═══════════════════════════════════════════════════════════════════════ */

/** Configure the emulator for a specific device.
 *  @param core       One of the CORTEX_EMU_CORE_* selectors.
 *  @param flash_base Flash start address (e.g. 0x08000000).
 *  @param flash_size Flash size in bytes.
 *  @param sram_base  SRAM start address (e.g. 0x20000000).
 *  @param sram_size  SRAM size in bytes.
 *  @param clock_hz   System clock in Hz (0 = default 48 MHz).
 */
void cortex_emu_configure(cortex_emu_t *emu, uint32_t core, uint32_t flash_base, uint32_t flash_size, uint32_t sram_base,
                          uint32_t sram_size, uint32_t clock_hz);
/** Configure separately backed generic flash and SRAM, without a zero-address alias.
 * Use the address-based accessors; the legacy raw memory view does not expose these regions.
 * Returns -1 for invalid geometry, unsupported cores, or allocation failure. */
int cortex_emu_configure_memory(cortex_emu_t *emu, uint32_t core, uint32_t flash_base, uint32_t flash_size, uint32_t sram_base,
                                uint32_t sram_size, uint32_t clock_hz);

/** Configure the optional single-precision FPU on M4/M7/M33 before reset; returns 0 or -1. */
int cortex_emu_configure_fpu(cortex_emu_t *emu, uint32_t enabled);
/** Stop on unclassified Thumb-32 execution instead of entering a guest HardFault.
 * Configure after selecting the core and device. Reset is required after a stop.
 * Returns -1 for invalid arguments or the RP2350 multicore profile. */
int cortex_emu_configure_unimplemented_stop(cortex_emu_t *emu, uint32_t enabled);
uint32_t cortex_emu_get_execution_stop(const cortex_emu_t *emu);
uint32_t cortex_emu_get_execution_stop_address(const cortex_emu_t *emu);

/** Configure 1 to 64 external interrupt lines on checked Generic memory (up to 32 on M0/M0+).
 *  Call after configuring memory and before resetting. Returns 0 or -1 on invalid input. */
int cortex_emu_configure_irq_count(cortex_emu_t *emu, uint32_t count);

/** Experimental Secure core-0 startup from flash vectors with XIP already available. */
int cortex_emu_configure_rp2350(cortex_emu_t *emu, uint32_t flash_size);
/** Set external digital drive on RP2350 GPIO 0-29. Unmasked pins are released; fixture drive survives device reset. */
void cortex_emu_set_rp2350_gpio_drive(cortex_emu_t *emu, uint32_t mask, uint32_t levels);
int cortex_emu_load_rp2350_rom(cortex_emu_t *emu, const uint8_t *image, uint32_t size);
int cortex_emu_start_rp2350_core1(cortex_emu_t *emu, uint32_t rom_thumb_entry);
/* Bits 0-1 stall cores, bits 2-3 halt them in debug, bit 4 marks JTAG bus access. */
void cortex_emu_set_rp2350_run_control(cortex_emu_t *emu, uint32_t flags);
uint32_t cortex_emu_get_rp2350_core_reg(const cortex_emu_t *emu, uint32_t core, uint32_t reg);
uint32_t cortex_emu_get_rp2350_next_core(const cortex_emu_t *emu);
double cortex_emu_get_rp2350_instructions(const cortex_emu_t *emu, uint32_t core);
double cortex_emu_get_rp2350_time(const cortex_emu_t *emu);
int cortex_emu_rp2350_usb_bus_reset(cortex_emu_t *emu);
int cortex_emu_rp2350_usb_setup(cortex_emu_t *emu, uint32_t address, const uint8_t setup[8]);
int cortex_emu_rp2350_usb_packet(cortex_emu_t *emu, uint32_t address, uint32_t endpoint, uint8_t *data, uint32_t size);
uint32_t cortex_emu_get_rp2350_stop(const cortex_emu_t *emu, uint32_t field);
#define CORTEX_EMU_RP2350_STOP_KIND 0
#define CORTEX_EMU_RP2350_STOP_ADDRESS 1
#define CORTEX_EMU_RP2350_STOP_WIDTH 2
#define CORTEX_EMU_RP2350_STOP_VALUE 3
#define CORTEX_EMU_RP2350_STOP_READ 1
#define CORTEX_EMU_RP2350_STOP_WRITE 2
#define CORTEX_EMU_RP2350_STOP_FAULT 3
#define CORTEX_EMU_RP2350_STOP_EXCEPTION 4

int cortex_emu_set_device(cortex_emu_t *emu, uint32_t device);
int cortex_emu_profile_begin(cortex_emu_t *emu, uint32_t version);
int cortex_emu_profile_map(cortex_emu_t *emu, uint32_t base, uint32_t size, uint32_t operation, uint32_t handler);
int cortex_emu_profile_binding(const cortex_emu_t *emu, uint32_t address, uint32_t width, uint32_t operation);
int cortex_emu_profile_raise_irq(cortex_emu_t *emu, uint32_t base);
typedef struct {
    uint32_t base, size;
    int8_t handlers[5];
} cortex_emu_profile_instance_t;
typedef struct {
    uint32_t version, count;
    const cortex_emu_profile_instance_t *instances;
} cortex_emu_profile_t;
int cortex_emu_load_profile(cortex_emu_t *emu, const cortex_emu_profile_t *family, const cortex_emu_profile_t *device);
int cortex_emu_load_device_profile(cortex_emu_t *emu);
uint32_t cortex_emu_get_device(const cortex_emu_t *emu);
uint32_t cortex_emu_get_unhandled_peripheral(const cortex_emu_t *emu);

/** Custom device callback. Width is in bytes for MMIO; value is elapsed cycles
 *  for TICK. Only READ uses the return value. The caller owns context. */
typedef uint32_t (*cortex_emu_custom_callback_t)(cortex_emu_t *emu, void *context, uint32_t operation, uint32_t address, uint32_t width,
                                                 uint32_t value);
int cortex_emu_profile_set_callback(cortex_emu_t *emu, cortex_emu_custom_callback_t callback, void *context);

/** Select a native custom device after configure(). Reset explicitly after loading flash. */
int cortex_emu_set_custom_device(cortex_emu_t *emu, uint32_t version, cortex_emu_custom_callback_t callback, void *context);

/** Load a 32-bit word into flash at the given byte offset. */
void cortex_emu_warm_reset(cortex_emu_t *emu);
void cortex_emu_set_stack_limit(cortex_emu_t *emu, uint32_t address);
uint32_t cortex_emu_get_stack_limit(const cortex_emu_t *emu);
void cortex_emu_bldc_configure(cortex_emu_t *emu, uint32_t vbus_mv, uint32_t phase_resistance_mohm, uint32_t phase_inductance_uh,
                               uint32_t torque_constant_unm_per_amp, uint32_t inertia_ug_m2, uint32_t pole_pairs);
void cortex_emu_bldc_set_enabled(cortex_emu_t *emu, int enabled);
void cortex_emu_bldc_set_hall_direction(cortex_emu_t *emu, int direction);
void cortex_emu_bldc_set_phase_direction(cortex_emu_t *emu, int direction);
void cortex_emu_bldc_set_virtual_drive(cortex_emu_t *emu, int enabled, int32_t duty_permille);
void cortex_emu_bldc_set_rotor(cortex_emu_t *emu, int32_t angle_mdeg, int32_t speed_mrpm);
void cortex_emu_bldc_set_load(cortex_emu_t *emu, int32_t torque_unm);
void cortex_emu_bldc_configure_gear(cortex_emu_t *emu, uint32_t ratio_milli, uint32_t backlash_mdeg, uint32_t output_inertia_ug_m2,
                                    uint32_t output_friction_unm_per_rad_s, uint32_t encoder_cpr);
void cortex_emu_bldc_set_output_load(cortex_emu_t *emu, int32_t torque_unm);
void cortex_emu_bldc_set_output_rotor(cortex_emu_t *emu, int32_t angle_mdeg, int32_t speed_mrpm);
void cortex_emu_bldc_set_ntc_resistance(cortex_emu_t *emu, uint32_t resistance_ohm);
int32_t cortex_emu_bldc_get_phase_current_ma(const cortex_emu_t *emu, uint32_t phase);
int32_t cortex_emu_bldc_get_bus_current_ma(const cortex_emu_t *emu);
int32_t cortex_emu_bldc_get_speed_mrpm(const cortex_emu_t *emu);
int32_t cortex_emu_bldc_get_angle_mdeg(const cortex_emu_t *emu);
uint32_t cortex_emu_bldc_get_hall_state(const cortex_emu_t *emu);
int32_t cortex_emu_bldc_get_output_angle_mdeg(const cortex_emu_t *emu);
int32_t cortex_emu_bldc_get_output_speed_mrpm(const cortex_emu_t *emu);
int32_t cortex_emu_bldc_get_encoder_count(const cortex_emu_t *emu);
int cortex_emu_uart_schedule_pa11(cortex_emu_t *emu, uint32_t data, uint32_t baud, int stop_high);
int cortex_emu_uart_schedule_pin(cortex_emu_t *emu, uint32_t pin, uint32_t data, uint32_t baud, int stop_high);
void cortex_emu_uart_clear_pa11_metrics(cortex_emu_t *emu);
uint32_t cortex_emu_uart_pa11_sample_count(const cortex_emu_t *emu);
uint32_t cortex_emu_uart_pa11_last_displacement(const cortex_emu_t *emu);
uint32_t cortex_emu_uart_pa11_max_displacement(const cortex_emu_t *emu);
void cortex_emu_i2c_request_read(cortex_emu_t *emu);
void cortex_emu_i2c_stop(cortex_emu_t *emu);
uint32_t cortex_emu_get_irq_entry_count(const cortex_emu_t *emu, uint32_t irq);
uint32_t cortex_emu_get_stack_low_water(const cortex_emu_t *emu);
uint32_t cortex_emu_get_peak_stack_usage(const cortex_emu_t *emu);
void cortex_emu_debug_scope_start(cortex_emu_t *emu);
void cortex_emu_debug_scope_stop(cortex_emu_t *emu);
void cortex_emu_debug_scope_clear(cortex_emu_t *emu);
void cortex_emu_debug_scope_checkpoint(cortex_emu_t *emu);
void cortex_emu_debug_scope_configure_simulated_pwm(cortex_emu_t *emu, uint32_t channel, uint32_t start_cycles, uint32_t end_cycles,
                                                    uint32_t period_cycles, uint32_t high_cycles);
int cortex_emu_debug_scope_select(cortex_emu_t *emu, uint32_t type, uint32_t index);
uint32_t cortex_emu_debug_scope_signal_count(const cortex_emu_t *emu);
uint32_t cortex_emu_debug_scope_count(const cortex_emu_t *emu);
uint32_t cortex_emu_debug_scope_overflow_count(const cortex_emu_t *emu);
uint32_t cortex_emu_debug_scope_get(const cortex_emu_t *emu, uint32_t checkpoint, uint32_t field);
void cortex_emu_debug_scope_discard(cortex_emu_t *emu, uint32_t checkpoints);
uint32_t cortex_emu_get_tim1_reference_state(const cortex_emu_t *emu);
uint32_t cortex_emu_get_tim1_output_state(const cortex_emu_t *emu);
uint32_t cortex_emu_get_tim1_output_enable(const cortex_emu_t *emu);
uint32_t cortex_emu_get_sysclk_hz(const cortex_emu_t *emu);
uint32_t cortex_emu_get_hclk_hz(const cortex_emu_t *emu);
uint32_t cortex_emu_get_pclk_hz(const cortex_emu_t *emu);
uint32_t cortex_emu_get_timer_clock_hz(const cortex_emu_t *emu);
uint32_t cortex_emu_get_adc_clock_hz(const cortex_emu_t *emu);
void cortex_emu_tim1_trace_start(cortex_emu_t *emu);
void cortex_emu_tim1_trace_stop(cortex_emu_t *emu);
uint32_t cortex_emu_tim1_trace_count(const cortex_emu_t *emu);
uint32_t cortex_emu_tim1_trace_get(const cortex_emu_t *emu, uint32_t index, uint32_t field);
void cortex_emu_tim3_trace_start(cortex_emu_t *emu);
void cortex_emu_tim3_trace_stop(cortex_emu_t *emu);
uint32_t cortex_emu_tim3_trace_count(const cortex_emu_t *emu);
uint32_t cortex_emu_tim3_trace_get(const cortex_emu_t *emu, uint32_t index, uint32_t field);

int cortex_emu_set_mm32f0010(cortex_emu_t *emu, uint32_t enabled);

/* Nordic nRF52840 2.4 GHz multiprotocol RADIO virtual-air helpers */
uint32_t cortex_emu_nrf52_radio_tx_count(const cortex_emu_t *emu);
uint32_t cortex_emu_nrf52_radio_tx_len(const cortex_emu_t *emu);
uint32_t cortex_emu_nrf52_radio_tx_crc(const cortex_emu_t *emu);
uint32_t cortex_emu_nrf52_radio_tx_byte(const cortex_emu_t *emu, uint32_t index);
int32_t cortex_emu_nrf52_radio_inject_rx_word(cortex_emu_t *emu, uint32_t word_index, uint32_t value);
int32_t cortex_emu_nrf52_radio_commit_rx(cortex_emu_t *emu, uint32_t len, uint32_t rssi_dbm, uint32_t crc_valid);
int32_t cortex_emu_nrf52_radio_inject_rx(cortex_emu_t *emu, const uint8_t *data, uint32_t len, uint32_t rssi_dbm, uint32_t crc_valid);

void cortex_emu_load_flash(cortex_emu_t *emu, uint32_t offset, uint32_t value);

/** Load flash-backed PT_LOAD data from a little-endian ARM ELF32 executable into checked memory.
 *  File-backed segments must be in ascending, nonoverlapping physical flash address order.
 *  Does not initialize SRAM, reset, or execute the CPU.
 *  Returns 0 on success or -1 without changing flash on failure. */
int cortex_emu_load_elf_flash(cortex_emu_t *emu, const uint8_t *image, uint32_t size);

/** Load a complete flash-only UF2 into checked memory. Blocks must carry the specified family ID
 *  and be in block-number order with ascending, nonoverlapping flash addresses.
 *  Returns 0 on success or -1 without changing flash on failure. */
int cortex_emu_load_uf2_flash(cortex_emu_t *emu, const uint8_t *image, uint32_t size, uint32_t family_id);

void cortex_emu_set_stm32c0(cortex_emu_t *emu, uint32_t enabled);

/* ═══════════════════════════════════════════════════════════════════════
 *  Execution
 * ═══════════════════════════════════════════════════════════════════════ */

/** Reset the CPU (reads SP and PC from vector table). */
void cortex_emu_reset(cortex_emu_t *emu);

/** Execute one instruction.  Returns cycle count (0 if halted/lockup). */
uint32_t cortex_emu_step(cortex_emu_t *emu);
/* Trace actual execution boundaries on the compatibility production machine.
   The callback and context must remain valid until cleared. */
void cortex_emu_set_execution_trace(cortex_emu_t *emu, emu_trace_fn trace, void *context);
/* Instance-bound snapshots. Reset or reconfiguration invalidates them.
   Custom peripheral callbacks and runtime profiles are currently unsupported. */
typedef struct cortex_emu_snapshot cortex_emu_snapshot_t;
emu_result_t cortex_emu_snapshot_create(cortex_emu_t *, cortex_emu_snapshot_t **);
emu_result_t cortex_emu_snapshot_restore(cortex_emu_t *, const cortex_emu_snapshot_t *);
void cortex_emu_snapshot_destroy(cortex_emu_snapshot_t *);

/** Execute up to max_cycles.  Returns actual cycles executed. */
uint32_t cortex_emu_run(cortex_emu_t *emu, uint32_t max_cycles);

/* ═══════════════════════════════════════════════════════════════════════
 *  Registers
 * ═══════════════════════════════════════════════════════════════════════ */

/** Read a register (0-15 = R0-R15, 16+ = special, see CORTEX_EMU_REG_*). */
uint32_t cortex_emu_get_reg(const cortex_emu_t *emu, uint32_t index);

/** Write a register. */
void cortex_emu_set_reg(cortex_emu_t *emu, uint32_t index, uint32_t value);

/* ═══════════════════════════════════════════════════════════════════════
 *  Memory Access (address-space, goes through peripherals)
 * ═══════════════════════════════════════════════════════════════════════ */

uint32_t cortex_emu_read8(cortex_emu_t *emu, uint32_t addr);
uint32_t cortex_emu_read16(cortex_emu_t *emu, uint32_t addr);
uint32_t cortex_emu_read32(cortex_emu_t *emu, uint32_t addr);
void cortex_emu_write8(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void cortex_emu_write16(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void cortex_emu_write32(cortex_emu_t *emu, uint32_t addr, uint32_t val);

/* ═══════════════════════════════════════════════════════════════════════
 *  GPIO
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_set_gpio_input(cortex_emu_t *emu, uint32_t port, uint32_t value);
uint32_t cortex_emu_get_gpio_input(const cortex_emu_t *emu, uint32_t port);
uint32_t cortex_emu_get_gpio_output(const cortex_emu_t *emu, uint32_t port);
uint32_t cortex_emu_get_gpio_mode(const cortex_emu_t *emu, uint32_t port);
uint32_t cortex_emu_get_gpio_crl(const cortex_emu_t *emu, uint32_t port);
uint32_t cortex_emu_get_gpio_crh(const cortex_emu_t *emu, uint32_t port);

/* ═══════════════════════════════════════════════════════════════════════
 *  ADC
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_set_adc_value(cortex_emu_t *emu, uint32_t value);
void cortex_emu_set_adc_channel_value(cortex_emu_t *emu, uint32_t channel, uint32_t value);

/* ═══════════════════════════════════════════════════════════════════════
 *  UART
 * ═══════════════════════════════════════════════════════════════════════ */

/** Inject a received byte into UART RDR (external input). */
void cortex_emu_uart_receive(cortex_emu_t *emu, uint32_t uart_idx, uint32_t data);

/** Inject receiver error flags (PE|FE|NE|ORE|RTOF) into UART status, honoring OVRDIS. */
void cortex_emu_uart_inject_error(cortex_emu_t *emu, uint32_t uart_idx, uint32_t isr_error_mask);

/** Read next transmitted byte from UART TX buffer. Returns -1 if empty. */
int32_t cortex_emu_uart_read_tx(cortex_emu_t *emu, uint32_t uart_idx);

/** Get count of bytes pending in UART TX buffer. */
int32_t cortex_emu_uart_tx_pending(const cortex_emu_t *emu, uint32_t uart_idx);

/** Get count of in-flight UART TX bytes aborted by reset. */
uint32_t cortex_emu_uart_tx_aborted_on_reset(const cortex_emu_t *emu, uint32_t uart_idx);

/* ═══════════════════════════════════════════════════════════════════════
 *  SPI
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_set_spi_rx(cortex_emu_t *emu, uint32_t data);
uint32_t cortex_emu_get_spi_tx(const cortex_emu_t *emu);

/* ═══════════════════════════════════════════════════════════════════════
 *  I2C
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_i2c_receive(cortex_emu_t *emu, uint32_t data);
uint32_t cortex_emu_get_i2c_tx(const cortex_emu_t *emu);

/* ═══════════════════════════════════════════════════════════════════════
 *  Interrupts & External Events
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_trigger_irq(cortex_emu_t *emu, uint32_t irq_num);
void cortex_emu_trigger_exti(cortex_emu_t *emu, uint32_t line, int rising);

/* ═══════════════════════════════════════════════════════════════════════
 *  Timer Injection
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_inject_tim3_capture(cortex_emu_t *emu, uint32_t period, uint32_t pulse_width);

/* ═══════════════════════════════════════════════════════════════════════
 *  DMA
 * ═══════════════════════════════════════════════════════════════════════ */

void cortex_emu_dma_step(cortex_emu_t *emu);

/* ═══════════════════════════════════════════════════════════════════════
 *  Debugger: Breakpoints & Watchpoints
 * ═══════════════════════════════════════════════════════════════════════ */

int cortex_emu_add_breakpoint(cortex_emu_t *emu, uint32_t addr);
int cortex_emu_remove_breakpoint(cortex_emu_t *emu, uint32_t addr);
void cortex_emu_clear_breakpoints(cortex_emu_t *emu);
void cortex_emu_set_watchpoint(cortex_emu_t *emu, uint32_t addr);
void cortex_emu_clear_watchpoint(cortex_emu_t *emu);

/* ═══════════════════════════════════════════════════════════════════════
 *  Status Queries
 * ═══════════════════════════════════════════════════════════════════════ */

int cortex_emu_is_halted(const cortex_emu_t *emu);
int cortex_emu_is_sleeping(const cortex_emu_t *emu);
int cortex_emu_is_lockup(const cortex_emu_t *emu);
int cortex_emu_is_breakpoint_hit(const cortex_emu_t *emu);
int cortex_emu_is_watch_triggered(const cortex_emu_t *emu);
uint32_t cortex_emu_get_last_pc(const cortex_emu_t *emu);
uint64_t cortex_emu_get_total_cycles(const cortex_emu_t *emu);
uint32_t cortex_emu_get_active_exception(const cortex_emu_t *emu);
void cortex_emu_set_halted(cortex_emu_t *emu, int halted);

/* ═══════════════════════════════════════════════════════════════════════
 *  Diagnostics
 * ═══════════════════════════════════════════════════════════════════════ */

uint32_t cortex_emu_get_fault_count(const cortex_emu_t *emu);
uint32_t cortex_emu_get_fault_code(const cortex_emu_t *emu);
uint32_t cortex_emu_get_reset_count(const cortex_emu_t *emu);
uint32_t cortex_emu_get_systick_fire_count(const cortex_emu_t *emu);
uint32_t cortex_emu_get_exception_entry_count(const cortex_emu_t *emu);
uint32_t cortex_emu_get_exception_exit_count(const cortex_emu_t *emu);

/* PC / register trace (circular buffer, 0 = oldest) */
uint32_t cortex_emu_get_pc_trace(const cortex_emu_t *emu, uint32_t index);
uint32_t cortex_emu_get_reg_trace(const cortex_emu_t *emu, uint32_t entry, uint32_t reg_idx);

/* Shadow stack (ring buffer of PC+SP at PUSH / exception entry) */
uint32_t cortex_emu_get_shadow_stack_size(const cortex_emu_t *emu);
uint32_t cortex_emu_get_shadow_stack_pc(const cortex_emu_t *emu, uint32_t index);
uint32_t cortex_emu_get_shadow_stack_sp(const cortex_emu_t *emu, uint32_t index);

/* GPIO write trace */
void cortex_emu_gpio_trace_start(cortex_emu_t *emu);
void cortex_emu_gpio_trace_stop(cortex_emu_t *emu);
uint32_t cortex_emu_gpio_trace_count(const cortex_emu_t *emu);
uint32_t cortex_emu_gpio_trace_get(const cortex_emu_t *emu, uint32_t index, uint32_t field);

/* TIM1 effective (shadow / active) output control registers */
uint32_t cortex_emu_get_tim1_eff_ccmr1(const cortex_emu_t *emu);
uint32_t cortex_emu_get_tim1_eff_ccmr2(const cortex_emu_t *emu);
uint32_t cortex_emu_get_tim1_eff_ccer(const cortex_emu_t *emu);

/* Raw memory buffer access (for external inspection) */
uint32_t cortex_emu_get_mem_size(void);
uint32_t cortex_emu_get_flash_offset(void);
uint32_t cortex_emu_get_sram_offset(void);
const uint8_t *cortex_emu_get_mem_ptr(const cortex_emu_t *emu);
uint32_t cortex_emu_get_it_state(const cortex_emu_t *emu);
uint32_t cortex_emu_get_xpsr(const cortex_emu_t *emu);
void cortex_emu_set_reg_trace_enabled(cortex_emu_t *emu, uint32_t enabled);

/* Opt-in WCET profiler (routines, ISRs, loops, indirect edges; zero overhead when off) */
void cortex_emu_set_wcet_enabled(cortex_emu_t *emu, uint32_t enabled);
void cortex_emu_wcet_reset(cortex_emu_t *emu);
uint32_t cortex_emu_wcet_routine_count(const cortex_emu_t *emu);
uint32_t cortex_emu_wcet_routine_get(const cortex_emu_t *emu, uint32_t index, uint32_t field);
uint32_t cortex_emu_wcet_loop_count(const cortex_emu_t *emu);
uint32_t cortex_emu_wcet_loop_get(const cortex_emu_t *emu, uint32_t index, uint32_t field);
uint32_t cortex_emu_wcet_edge_count(const cortex_emu_t *emu);
uint32_t cortex_emu_wcet_edge_get(const cortex_emu_t *emu, uint32_t index, uint32_t field);
uint32_t cortex_emu_wcet_isr_callee_count(const cortex_emu_t *emu);
uint32_t cortex_emu_wcet_isr_callee_get(const cortex_emu_t *emu, uint32_t index, uint32_t field);

#if defined(__wasm__)
#pragma GCC visibility pop
#endif
#ifdef __cplusplus
}
#endif

#endif /* CORTEX_EMU_H */
