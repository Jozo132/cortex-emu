/*
 * cortex-emu — Internal header (not part of public API)
 *
 * Contains the full emulator state struct definition and internal
 * function declarations shared between translation units.
 */

#ifndef CORTEX_EMU_INTERNAL_H
#define CORTEX_EMU_INTERNAL_H

#include "cortex_emu.h"
#include "emu_machine.h"
#include <string.h>

#if defined(_MSC_VER)
#define EMU_NOINLINE __declspec(noinline)
#elif defined(__GNUC__) || defined(__clang__)
#define EMU_NOINLINE __attribute__((noinline))
#else
#define EMU_NOINLINE
#endif

typedef uint32_t emu_reg_offset_t;

uint32_t emu_cortex_step_local(cortex_emu_t *);

/* ── Internal constants ──────────────────────────────────────────────── */
#define REG_COUNT 16
#define MAX_BREAKPOINTS 32
#define MAX_IRQ 32
#define F103_IRQ_COUNT 0x3c
#define F401_IRQ_COUNT 0x55
#define H743_IRQ_COUNT 0x96
#define H723_IRQ_COUNT 0xa4
#define G431_IRQ_COUNT 0x66
#define WB55_IRQ_COUNT 0x3f
#define AIR105_IRQ_COUNT 0x34
#define N657_IRQ_COUNT 0xc2
#define RA8M1_IRQ_COUNT 0x60
#define NVIC_IRQ_CAPACITY 256
#define PC_TRACE_SIZE 16
#define TRACE_REGS 18 /* R0-R15 + xPSR + PRIMASK */
#define SHADOW_STACK_SIZE 64
#define STACK_GUARD_SIZE 64
#define GPIO_PORTS 6 /* A, B, C, F, D, E */
#define DMA_CHANNELS 5
#define DMA_CHANNEL_CAPACITY 7
#define EMU_ARCH_UNKNOWN 0u
#define EMU_ARCH_V6M 1u
#define EMU_ARCH_V7M 2u
#define EMU_ARCH_V7EM 3u
#define EMU_ARCH_V8M_MAIN 4u
#define EMU_ARCH_V81M_MAIN 5u
#define EMU_FEATURE_DSP (1u << 0)
#define EMU_FEATURE_FPU (1u << 1)

typedef enum { UART_RX_IDLE, UART_RX_START, UART_RX_DATA, UART_RX_PARITY, UART_RX_STOP } uart_rx_state_t;

typedef struct {
    uint32_t wait;
    uint16_t data;
    uint8_t index;
    uint8_t errors;
    uart_rx_state_t state;
} uart_serial_rx_t;
#define TIM_N 8 /* TIM1, TIM3, TIM15, TIM2, TIM4, TIM14, TIM17, TIM16 */
#define UART_COUNT 3
#define UART_TX_BUF_SIZE 16
#define ADC_CHANNELS 16
#define GPIO_TRACE_MAX 256
#define WCET_MAX_ROUTINES 128
#define WCET_MAX_LOOPS 128
#define WCET_MAX_EDGES 128
#define WCET_MAX_ISR_CALLEES 256
#define WCET_CALL_STACK_MAX 32

typedef struct {
    uint32_t entry_pc;
    uint32_t call_count;
    uint32_t min_cycles;
    uint32_t max_cycles;
    uint32_t max_self_cycles;
    uint64_t total_cycles;
    uint16_t exception_num;
    uint16_t is_isr;
} wcet_routine_t;

typedef struct {
    uint32_t branch_pc;
    uint32_t target_pc;
    uint32_t exec_count;
    uint32_t min_iters;
    uint32_t max_iters;
    uint32_t total_iters;
    uint32_t active_iters;
    uint32_t active_depth;
} wcet_loop_t;

typedef struct {
    uint32_t src_pc;
    uint32_t dst_pc;
    uint32_t count;
} wcet_edge_t;

typedef struct {
    uint32_t callee_pc;
    uint16_t exc_num;
    uint16_t reserved;
} wcet_isr_callee_t;

typedef struct {
    uint32_t entry_pc;
    uint32_t return_pc;
    uint64_t start_cycle;
    uint64_t child_cycles;
    uint16_t exception_num;
    uint8_t is_isr;
} wcet_frame_t;

#define PERIPH_NOT_HANDLED 0xDEAD0000u

/* Peripheral sub-offsets (relative to CORTEX_EMU_PERIPH_OFFSET) */
#define PERIPH_TIM2_OFF 0x0000
#define PERIPH_TIM3_OFF 0x0400
#define PERIPH_RCC_OFF 0x1000
#define PERIPH_FLASH_OFF 0x2000
#define PERIPH_GPIOA_OFF 0x3000
#define PERIPH_GPIOB_OFF 0x3400
#define PERIPH_GPIOF_OFF 0x3800
#define PERIPH_TIM1_OFF 0x4000
#define PERIPH_ADC_OFF 0x4400
#define PERIPH_DMA_OFF 0x5000
#define PERIPH_TIM14_OFF 0x5800
#define PERIPH_TIM15_OFF 0x5C00
#define PERIPH_UART1_OFF 0x6000
#define PERIPH_UART2_OFF 0x6400
#define PERIPH_SPI1_OFF 0x6800
#define PERIPH_I2C1_OFF 0x6C00
#define PERIPH_IWDG_OFF 0x7000
#define PERIPH_WWDG_OFF 0x7400
#define PERIPH_EXTI_OFF 0x7800
#define PERIPH_SYSCFG_OFF 0x7C00
#define PERIPH_PWR_OFF 0x8000
#define PERIPH_CRC_OFF 0x8400

#define UART_RX_QUEUE_SIZE 16
#define TIM1_TRACE_MAX 512
#define TIM3_TRACE_MAX 64
#define DEBUG_SCOPE_MAX_SIGNALS 32
#define DEBUG_SCOPE_MAX_CHECKPOINTS 256
#define PERIPH_TIM14_LEGACY_OFF 0x5800

/* ── Full emulator state ─────────────────────────────────────────────── */
#include "rp2350_device.h"

typedef struct {
    uint32_t mcr, msr, tsr, ier, btr, fmr, list, scale, fifo, active;
    uint32_t filter[14][2], tx[3][4], rx[2][3][4], status[2];
    uint32_t remaining;
    unsigned mailbox;
} bxcan_t;

struct cortex_emu {
    bxcan_t can;
    uint32_t exception_return_penalty;
    uint32_t stack_limit;
    uint32_t stack_top;
    uint32_t stack_low_water;
    uint32_t rcc_ahbrstr;
    uint32_t clock_hsi_hz;
    uint32_t clock_hse_hz;
    uint32_t clock_sysclk_hz;
    uint32_t clock_hclk_hz;
    uint32_t clock_pclk_hz;
    uint32_t clock_tim_hz;
    uint32_t clock_adc_hz;
    uint32_t tim_clock_remainder[TIM_N];
    uint32_t adc_clock_remainder;
    int bldc_enabled;
    int bldc_virtual_drive_enabled;
    int bldc_hall_direction;
    int bldc_phase_direction;
    int32_t bldc_virtual_duty_permille;
    uint32_t bldc_pole_pairs;
    double bldc_vbus_v;
    double bldc_phase_r;
    double bldc_phase_l;
    double bldc_kt;
    double bldc_inertia;
    double bldc_friction;
    double bldc_load_torque;
    double bldc_phase_current[3];
    double bldc_mechanical_angle;
    double bldc_motor_position;
    double bldc_omega;
    double bldc_bus_current;
    double bldc_dm_filtered_current;
    uint32_t bldc_hall_state;
    double bldc_gear_ratio;
    double bldc_backlash_rad;
    double bldc_gear_stiffness;
    double bldc_gear_damping;
    double bldc_output_position;
    double bldc_output_omega;
    double bldc_output_inertia;
    double bldc_output_friction;
    double bldc_output_load;
    uint32_t bldc_encoder_cpr;
    uint32_t bldc_ntc_resistance_ohm;
    uint8_t adc_legacy_layout;
    uint32_t adc_internal_values[2];
    uint32_t adc_secondary_regs[20];
    uint32_t adc2_cycles, adc2_sample, adc2_slot;
    uint32_t adc_channel_results[9];
    uint32_t adc_conversion_cycles;
    uint32_t adc_sample_value;
    uint32_t adc_sample_channel;
    uint32_t adc_trigger_level;
    uint32_t tim_ext[TIM_N * 9];
    uint32_t tim_psc_eff[TIM_N];
    uint32_t tim_arr_eff[TIM_N];
    uint32_t tim_ccr_eff[TIM_N * 4];
    uint32_t tim1_output_state;
    uint32_t tim1_output_enable;
    uint32_t tim1_pending_state[3];
    uint32_t tim1_deadtime_count[3];
    uint32_t tim1_reference_last;
    uint32_t tim1_trgo_level;
    uint64_t tim1_event_cycle;
    uint32_t tim1_trace_log[TIM1_TRACE_MAX * 4];
    uint32_t tim1_trace_count;
    int tim1_trace_enabled;
    uint32_t tim3_trace_log[TIM3_TRACE_MAX * 4];
    uint32_t tim3_trace_count;
    int tim3_trace_enabled;
    uint16_t uart_tx_holding[UART_COUNT];
    uint8_t uart_tx_holding_full[UART_COUNT];
    uint8_t uart_tx_shift_active[UART_COUNT];
    uint8_t uart_tx_bit[UART_COUNT];
    uint8_t uart_tx_level[UART_COUNT];
    uint64_t uart_tx_phase[UART_COUNT];
    uart_serial_rx_t uart_serial_rx[UART_COUNT];
    uint8_t uart_rx_wave_data[UART_RX_QUEUE_SIZE];
    uint8_t uart_rx_wave_stop[UART_RX_QUEUE_SIZE];
    uint8_t uart_rx_wave_pin[UART_RX_QUEUE_SIZE];
    uint32_t uart_rx_wave_baud[UART_RX_QUEUE_SIZE];
    uint8_t uart_rx_wave_head;
    uint8_t uart_rx_wave_tail;
    uint8_t uart_rx_wave_count;
    uint8_t uart_rx_wave_active;
    uint8_t uart_rx_wave_bit;
    uint8_t uart_rx_wave_level;
    uint8_t uart_rx_wave_current_data;
    uint8_t uart_rx_wave_current_stop;
    uint8_t uart_rx_wave_current_pin;
    uint32_t uart_rx_wave_current_baud;
    uint64_t uart_rx_wave_phase;
    uint64_t uart_rx_wave_start_cycle;
    uint32_t uart_rx_sample_index;
    uint32_t uart_rx_sample_count;
    uint32_t uart_rx_sample_last_displacement;
    uint32_t uart_rx_sample_max_displacement;
    uint32_t i2c_dr;
    uint32_t i2c_sshr;
    uint32_t i2c_sslr;
    uint32_t i2c_fshr;
    uint32_t i2c_fslr;
    uint32_t i2c_imr;
    uint32_t i2c_rawisr;
    uint32_t i2c_rxtlr;
    uint32_t i2c_txtlr;
    uint32_t i2c_enr;
    uint32_t i2c_txflr;
    uint32_t i2c_rxflr;
    uint32_t i2c_hold;
    uint32_t i2c_setup;
    uint32_t i2c_gcr;
    uint32_t i2c_slvmask;
    uint32_t i2c_slvrcvaddr;
    uint32_t iwdg_cycle_remainder;
    uint32_t iwdg_prescaler_remainder;
    uint32_t irq_entry_count[MAX_IRQ];
    uint32_t debug_scope_types[DEBUG_SCOPE_MAX_SIGNALS];
    uint32_t debug_scope_indices[DEBUG_SCOPE_MAX_SIGNALS];
    int32_t debug_scope_last_values[DEBUG_SCOPE_MAX_SIGNALS];
    uint64_t debug_scope_sim_pwm_start[DEBUG_SCOPE_MAX_SIGNALS];
    uint64_t debug_scope_sim_pwm_end[DEBUG_SCOPE_MAX_SIGNALS];
    uint64_t debug_scope_sim_pwm_period[DEBUG_SCOPE_MAX_SIGNALS];
    uint64_t debug_scope_sim_pwm_high[DEBUG_SCOPE_MAX_SIGNALS];
    uint64_t debug_scope_cycles[DEBUG_SCOPE_MAX_CHECKPOINTS];
    uint32_t debug_scope_masks[DEBUG_SCOPE_MAX_CHECKPOINTS];
    int32_t debug_scope_values[DEBUG_SCOPE_MAX_CHECKPOINTS * DEBUG_SCOPE_MAX_SIGNALS];
    uint64_t debug_scope_epoch_cycles;
    uint32_t debug_scope_signal_count;
    uint32_t debug_scope_head;
    uint32_t debug_scope_count;
    uint32_t debug_scope_overflow_count;
    int debug_scope_enabled;
    int debug_scope_has_baseline;
    /* ── CPU Registers ──────────────────────────────────────────────── */
    uint32_t regs[REG_COUNT];
    uint32_t xpsr;
    uint32_t primask;
    uint32_t control;
    uint32_t basepri;
    uint32_t faultmask;
    uint32_t msp;
    uint32_t psp;
    uint32_t msplim;
    uint32_t psplim;
    uint32_t it_state;

    /* ── CPU State ──────────────────────────────────────────────────── */
    uint32_t core_type;
    uint32_t cpu_architecture;
    uint32_t cpu_features;
    uint32_t device_type;
    cortex_emu_custom_callback_t custom_callback;
    uint32_t profile_active;
    uint32_t profile_count;
    struct {
        uint32_t base, size;
        uint8_t bindings[5];
    } profile_instances[32];
    void *custom_context;
    uint32_t unhandled_peripheral;
    uint32_t stop_on_unimplemented;
    uint32_t execution_stop;
    uint32_t execution_stop_address;
    int halted;
    int sleeping;
    int lockup;
    uint8_t in_cpu_exec;
    uint8_t pending_bus_fault;
    uint32_t pending_bus_fault_addr;
    uint8_t pending_mem_fault;
    uint32_t pending_mem_fault_addr;
    int32_t active_exception;
    uint64_t total_cycles;
    uint32_t last_pc;
    uint32_t dwt_control;
    uint32_t dwt_cycles;
    uint32_t debug_control;
    uint64_t dwt_anchor;

    /* ── Memory Configuration ───────────────────────────────────────── */
    uint32_t flash_base;
    uint32_t flash_size;
    uint32_t sram_base;
    uint32_t sram_size;
    uint8_t *flash_ptr;
    uint8_t *sram_ptr;
    uint8_t tim_active_mask;
    uint8_t reg_trace_enabled;

    /* ── NVIC ───────────────────────────────────────────────────────── */
    uint64_t nvic_enabled;
    uint64_t nvic_enabled_ext[3];
    uint64_t nvic_pending;
    uint64_t nvic_pending_ext[3];
    uint32_t nvic_iabr;
    uint32_t nvic_ipr[NVIC_IRQ_CAPACITY / 4];
    uint32_t external_irq_count;
    struct cortex_emu *rp2350_owner;
    struct cortex_emu *rp2350_core1;
    uint64_t rp2350_time;
    uint64_t rp2350_instructions;
    uint32_t rp2350_core1_entry;
    uint32_t rp2350_core1_off;
    uint32_t rp2350_event;
    uint32_t rp2350_scr;
    uint32_t rp2350_mpu_ctrl;
    uint32_t rp2350_mpu_rnr;
    uint32_t rp2350_mpu_rbar[8];
    uint32_t rp2350_mpu_rlar[8];
    rp2350_device_t *rp2350_hw;
    uint32_t rp2350_stop[4];
    uint32_t rp2350_rcp_sequence;
    uint32_t rp2350_rcp_salt[2];
    uint8_t tz_nonsecure;
    uint32_t tz_fnc_ret_addr;
    uint32_t sau_ctrl;
    uint32_t sau_rnr;
    uint32_t sau_rbar[8];
    uint32_t sau_rlar[8];
    uint32_t msp_ns, psp_ns, msplim_ns, psplim_ns;
    uint32_t primask_ns, basepri_ns, faultmask_ns, control_ns;
    uint32_t rp2350_exclusive_address;
    uint32_t rp2350_exclusive_width;
    uint32_t rp2350_actlr;
    uint32_t scb_shpr1;
    uint32_t scb_shpr2;
    uint32_t scb_vtor;
    uint32_t scb_shpr3;
    uint32_t scb_shcsr;
    uint32_t scb_cfsr;
    uint32_t scb_hfsr;
    uint32_t scb_mmfar;
    uint32_t scb_bfar;
    uint32_t scb_ccr;
    uint32_t mpu_ctrl;
    uint32_t mpu_rnr;
    uint32_t mpu_rbar[8];
    uint32_t mpu_rasr[8];
    uint32_t fpu_cpacr;
    uint32_t fpu_fpccr;
    uint32_t fpu_fpscr;
    uint32_t fpu_registers[32];

    /* ── SysTick ────────────────────────────────────────────────────── */
    uint32_t systick_ctrl;
    uint32_t systick_load;
    uint32_t systick_val;
    uint32_t systick_calib;
    uint32_t systick_fire_count;
    uint32_t systick_pending;
    uint32_t systick_clock_phase;
    int32_t instruction_bus_cycles;
    uint8_t f103_sram_word_reads;
    uint8_t f103_sram_word_writes;
    uint8_t f103_flash_word_reads;
    uint8_t f103_sram_read;
    uint8_t f103_sram_write;
    uint8_t f103_dma_write_recovery;
    uint32_t f401_next_pc;
    uint32_t f401_load_phase;
    uint32_t f401_deferred_irq;
    uint32_t f401_release_cycles;
    uint32_t f103_sram_next_pc;
    uint32_t f103_sram_pipeline;
    uint64_t apb_write_free_cycle;
    uint64_t apb_dma_free_cycle;
    uint64_t sram_dma_start_cycle;
    uint64_t sram_dma_free_cycle;
    uint64_t dma_bus_free_cycle;
    uint32_t pendsv_pending;

    /* ── DMA ────────────────────────────────────────────────────────── */
    uint32_t dma_isr;
    uint32_t dma_ccr[DMA_CHANNEL_CAPACITY];
    uint32_t dma_cndtr[DMA_CHANNEL_CAPACITY];
    uint32_t dma_cpar[DMA_CHANNEL_CAPACITY];
    uint32_t dma_cmar[DMA_CHANNEL_CAPACITY];
    uint32_t dmamux_ccr[DMA_CHANNELS];
    uint32_t dma_initial_count[DMA_CHANNEL_CAPACITY];
    uint32_t dma_progress[DMA_CHANNEL_CAPACITY];
    uint64_t dma_next_cycle[DMA_CHANNEL_CAPACITY];
    uint32_t dma_stream_status;
    uint32_t dma_stream_control;
    uint32_t dma_stream_count;
    uint32_t dma_stream_initial_count;
    uint32_t dma_stream_phase;
    uint32_t dma_stream_source;
    uint32_t dma_stream_destination;
    uint32_t dma_stream_fifo;

    /* ── GPIO ───────────────────────────────────────────────────────── */
    uint32_t gpio_idr[GPIO_PORTS];
    uint32_t gpio_odr[GPIO_PORTS];
    uint32_t gpio_moder[GPIO_PORTS];
    uint32_t gpio_crl[GPIO_PORTS];
    uint32_t gpio_crh[GPIO_PORTS];
    uint32_t gpio_ospeedr[GPIO_PORTS];
    uint32_t gpio_pupdr[GPIO_PORTS];
    uint32_t gpio_otyper[GPIO_PORTS];
    uint32_t gpio_lckr[GPIO_PORTS];
    uint8_t gpio_f1_lock_phase[GPIO_PORTS];
    uint32_t gpio_afrl[GPIO_PORTS];
    uint32_t gpio_afrh[GPIO_PORTS];
    uint32_t gpio_c0_pin_state[GPIO_PORTS];

    /* ── RCC ────────────────────────────────────────────────────────── */
    uint32_t rcc_cr;
    uint32_t rcc_pllcfgr;
    uint32_t rcc_csr;
    uint32_t rcc_cfgr;
    uint32_t rcc_cir;
    uint32_t rcc_apb2rstr;
    uint32_t rcc_apb1rstr;
    uint32_t rcc_ahbenr;
    uint32_t rcc_ahb1enr;
    uint32_t rcc_ahb2enr;
    uint32_t otg_fs_gahbcfg;
    uint32_t otg_fs_gusbcfg;
    uint32_t otg_fs_gintmsk;
    uint32_t otg_fs_dctl;
    uint32_t otg_fs_gccfg;
    uint32_t rcc_apb2enr;
    uint32_t rcc_apb1enr;

    /* ── ADC ────────────────────────────────────────────────────────── */
    uint32_t adc_isr;
    uint32_t adc_ier;
    uint32_t adc_cr;
    uint32_t adc_cfgr1;
    uint32_t adc_cfgr2;
    uint32_t adc_sequence_index;
    uint32_t adc_smpr;
    uint32_t adc_chselr;
    uint32_t adc_dr;
    uint32_t adc_sqr1;
    uint32_t adc_sqr3;
    uint32_t adc_channel_values[ADC_CHANNELS];

    /* ── Flash Interface ────────────────────────────────────────────── */
    uint32_t flash_acr;
    uint32_t flash_locked;
    uint32_t flash_sr, flash_cr, flash_optr, flash_wrp1ar, flash_wrp1br;
    uint32_t flash_optr_nvm, flash_wrp1ar_nvm, flash_wrp1br_nvm;
    uint32_t flash_key_stage, flash_optkey_stage;
    uint32_t flash_pending_address, flash_pending_value, flash_pending;

    /* ── Timers ─────────────────────────────────────────────────────── */
    uint32_t tim_cr1[TIM_N];
    uint32_t tim_cr2[TIM_N];
    uint32_t tim_smcr[TIM_N];
    uint32_t tim_dier[TIM_N];
    uint32_t tim_sr[TIM_N];
    uint32_t tim_ccmr1[TIM_N];
    uint32_t tim_ccmr2[TIM_N];
    uint32_t tim_ccer[TIM_N];
    uint32_t tim_cnt[TIM_N];
    uint32_t tim_psc[TIM_N];
    uint32_t tim_arr[TIM_N];
    uint32_t tim_rcr[TIM_N];
    uint32_t tim_ccr[TIM_N * 4];
    uint32_t tim_bdtr[TIM_N];
    /* CCPC shadow (effective) registers */
    uint32_t tim_ccmr1_eff[TIM_N];
    uint32_t tim_ccmr2_eff[TIM_N];
    uint32_t tim_ccer_eff[TIM_N];
    uint32_t tim_rcr_cnt[TIM_N];
    /* Internal timer state */
    uint32_t tim_pscnt[TIM_N];
    uint32_t tim_active_psc[TIM_N];
    uint32_t tim_clock_phase[TIM_N];
    uint32_t tim_irq_asserted[TIM_N];
    int32_t tim_dir[TIM_N];
    uint8_t tim_oc_ref_latch[TIM_N];
    struct {
        uint32_t key;
        uint16_t phase[2];
        uint8_t samples[2], captures[2], levels, valid;
    } tim_encoder[TIM_N];

    /* ── UART ───────────────────────────────────────────────────────── */
    uint32_t uart_cr1[UART_COUNT];
    uint32_t uart_cr2[UART_COUNT];
    uint32_t uart_cr3[UART_COUNT];
    uint32_t uart_brr[UART_COUNT];
    uint32_t uart_gtpr[UART_COUNT];
    uint32_t uart_rtor[UART_COUNT];
    uint32_t uart_rqr[UART_COUNT];
    uint32_t uart_isr[UART_COUNT];
    uint32_t uart_icr[UART_COUNT];
    uint32_t uart_rdr[UART_COUNT];
    uint32_t uart_tdr[UART_COUNT];
    uint32_t uart_tx_remaining[UART_COUNT];
    uint32_t uart_rx_idle_remaining[UART_COUNT];
    uint32_t uart_tx_aborted_on_reset[UART_COUNT];
    uint32_t uart_tx_pending[UART_COUNT];
    uint32_t uart_tx_shift[UART_COUNT];
    uint32_t uart_tx_pin_active[UART_COUNT];
    uint16_t uart_rx_fifo[UART_COUNT][8];
    uint16_t uart_tx_fifo[UART_COUNT][8];
    uint8_t uart_rx_fifo_head[UART_COUNT];
    uint8_t uart_rx_fifo_count[UART_COUNT];
    uint8_t uart_tx_fifo_head[UART_COUNT];
    uint8_t uart_rx_frame_valid;
    uint8_t uart_tx_buf[UART_COUNT * UART_TX_BUF_SIZE];
    int32_t uart_tx_head[UART_COUNT];
    int32_t uart_tx_tail[UART_COUNT];
    int32_t uart_tx_count[UART_COUNT];

    /* ── SPI ────────────────────────────────────────────────────────── */
    uint32_t spi_cr1;
    uint32_t spi_cr2;
    uint32_t spi_sr;
    uint32_t spi_dr;
    uint32_t spi_crcpr;
    uint32_t spi_rxcrcr;
    uint32_t spi_txcrcr;
    uint32_t spi_i2scfgr;
    uint32_t spi_i2spr;
    uint32_t spi_rx_data;
    uint32_t spi_slave_rx_shift;
    uint8_t spi_slave_rx_bits;
    uint32_t spi_tx_remaining;
    uint32_t spi2_cr1, spi2_cr2, spi2_sr, spi2_dr, spi2_rx_data;
    uint32_t spi2_half_cycles, spi2_countdown, spi2_tx_shift, spi2_rx_shift;
    uint8_t spi2_bits, spi2_sck, spi2_mosi, spi2_tx_pending, spi2_overrun_read;

    /* ── I2C ────────────────────────────────────────────────────────── */
    uint32_t i2c_cr1;
    uint32_t i2c_cr2;
    uint32_t i2c_oar1;
    uint32_t i2c_oar2;
    uint32_t i2c_timingr;
    uint32_t i2c_timeoutr;
    uint32_t i2c_isr;
    uint32_t i2c_icr;
    uint32_t i2c_pecr;
    uint32_t i2c_rxdr;
    uint32_t i2c_txdr;

    /* ── IWDG ───────────────────────────────────────────────────────── */
    uint32_t iwdg_kr;
    uint32_t iwdg_pr;
    uint32_t iwdg_rlr;
    uint32_t iwdg_sr;
    uint32_t iwdg_winr;
    uint32_t iwdg_counter;
    int iwdg_running;
    int iwdg_unlocked;

    /* ── WWDG ───────────────────────────────────────────────────────── */
    uint32_t wwdg_cr;
    uint32_t wwdg_cfr;
    uint32_t wwdg_sr, wwdg_phase, watchdog_cause;

    /* ── EXTI ───────────────────────────────────────────────────────── */
    uint32_t exti_imr;
    uint32_t exti_emr;
    uint32_t exti_rtsr;
    uint32_t exti_ftsr;
    uint32_t exti_swier;
    uint32_t exti_pr;
    uint32_t exti_fpr;
    uint32_t exti_exticr[4];
    uint32_t flash_fetch_last_pc;
    uint32_t flash_fetch_last_word;
    uint32_t flash_data_last_line;
    uint64_t f103_flash_next_line_ready;
    uint32_t f103_flash_busy_lines;
    uint32_t flash_icache_tags[4];
    uint8_t flash_icache_valid;
    uint8_t flash_icache_next;
    uint32_t flash_busy_cycles;
    uint8_t flash_rdp_committed;

    /* ── SYSCFG / AFIO ──────────────────────────────────────────────── */
    uint32_t syscfg_cfgr1;
    uint32_t afio_mapr;
    uint32_t syscfg_exticr[4];
    uint32_t syscfg_cfgr2;
    uint32_t adc_sqr2;

    /* ── PWR ────────────────────────────────────────────────────────── */
    uint32_t pwr_cr;
    uint32_t pwr_csr;
    uint32_t pwr_cr3;
    uint32_t pwr_cr4;
    uint32_t pwr_sr1;
    uint32_t pwr_sr2;
    uint32_t pwr_pucr[6];
    uint32_t pwr_pdcr[6];

    /* ── CRC ────────────────────────────────────────────────────────── */
    uint32_t crc_dr;
    uint32_t crc_poly;
    uint32_t crc_idr;
    uint32_t crc_cr;
    uint32_t crc_init;
    uint32_t rtc_tr;
    uint32_t rtc_dr;
    uint32_t rtc_icsr;
    uint32_t rtc_prer;
    uint32_t rtc_cr;
    uint32_t rtc_alrmar;
    uint32_t rtc_sr;
    uint32_t rtc_cnt;
    uint32_t rtc_alr;
    uint32_t rtc_prl;
    uint8_t rtc_wpr_stage;
    uint8_t rtc_unlocked;
    uint16_t bkp_dr[10];
    uint32_t bkp_rtccr;
    uint32_t bkp_cr;
    uint32_t bkp_csr;
    uint32_t ext_rcc_regs[16];
    uint32_t air105_sysctrl[20];
    uint32_t air105_gpio_iodr[6];
    uint32_t air105_gpio_oen[6];
    uint32_t air105_gpio_alt[6];
    uint32_t air105_gpio_pue[6];
    uint32_t air105_trng_state;
    uint32_t ra8m1_prcr;
    uint32_t ra8m1_sckscr;
    uint32_t ra8m1_sckdivcr;
    uint32_t ra8m1_oscsf;
    struct nrf52840_state *nrf52840;
    struct w600_state *w600;
    uint32_t ra8m1_port_pdr[12];
    uint32_t ra8m1_port_podr[12];
    uint32_t ra8m1_ielsr[96];

    /* ── Debugger State ─────────────────────────────────────────────── */
    uint32_t breakpoints[MAX_BREAKPOINTS];
    int32_t breakpoint_count;
    int breakpoint_hit;
    uint32_t watch_addr;
    int watch_enabled;
    int watch_triggered;

    /* ── Diagnostic Counters ────────────────────────────────────────── */
    uint32_t hard_fault_count;
    uint32_t hard_fault_code;
    uint32_t reset_count;
    uint32_t exception_entry_count;
    uint32_t exception_exit_count;

    /* ── Shadow Stack ───────────────────────────────────────────────── */
    uint32_t shadow_stack_pc[SHADOW_STACK_SIZE];
    uint32_t shadow_stack_sp[SHADOW_STACK_SIZE];
    int32_t shadow_stack_idx;
    int32_t shadow_stack_count;

    /* ── PC / Register Trace ────────────────────────────────────────── */
    uint32_t pc_trace[PC_TRACE_SIZE];
    uint32_t reg_trace_data[PC_TRACE_SIZE * TRACE_REGS];
    int32_t pc_trace_idx;

    /* ── GPIO Write Trace ───────────────────────────────────────────── */
    uint32_t gpio_trace_log[GPIO_TRACE_MAX * 3];
    int32_t gpio_trace_idx;
    int gpio_trace_enabled;

    /* ── WCET Profiler State (opt-in, zero-cost when disabled) ──────── */
    uint8_t wcet_enabled;
    uint8_t wcet_in_handler;
    uint16_t wcet_cur_exc;
    uint32_t wcet_routine_count;
    uint32_t wcet_loop_count;
    uint32_t wcet_edge_count;
    uint32_t wcet_isr_callee_count;
    uint32_t wcet_stack_depth;
    wcet_routine_t wcet_routines[WCET_MAX_ROUTINES];
    wcet_loop_t wcet_loops[WCET_MAX_LOOPS];
    wcet_edge_t wcet_edges[WCET_MAX_EDGES];
    wcet_isr_callee_t wcet_isr_callees[WCET_MAX_ISR_CALLEES];
    wcet_frame_t wcet_stack[WCET_CALL_STACK_MAX];

    /* ── Flat Memory Buffer (MUST be last — ~768 KB) ────────────────── */
    /* Optional machine bus bridge, used only by architecture-neutral machines. */
    int (*machine_access)(void *, uint32_t, int, unsigned, uint32_t *);
    void *machine_context;
    int machine_watch;
    emu_machine_t *production_machine;
    uint32_t production_core1_bound;
    uint32_t production_dirty;
    uint64_t production_generation;
    emu_trace_fn production_trace;
    void *production_trace_context;
    emu_execution_event_t *execution_event;
    uint64_t machine_irq_level[4];
    uint8_t *extended_memory;
    uint8_t mem[];
};

/* ═══════════════════════════════════════════════════════════════════════
 *  Internal memory access helpers (host byte order, little-endian ARM)
 * ═══════════════════════════════════════════════════════════════════════ */

static inline uint8_t mem_load8(const uint8_t *buf, uint32_t off) { return buf[off]; }

static inline uint16_t mem_load16(const uint8_t *buf, uint32_t off) {
    uint16_t v;
    memcpy(&v, buf + off, 2);
    return v;
}

static inline uint32_t mem_load32(const uint8_t *buf, uint32_t off) {
    uint32_t v;
    memcpy(&v, buf + off, 4);
    return v;
}

static inline void mem_store8(uint8_t *buf, uint32_t off, uint8_t v) { buf[off] = v; }

static inline void mem_store16(uint8_t *buf, uint32_t off, uint16_t v) { memcpy(buf + off, &v, 2); }

static inline void mem_store32(uint8_t *buf, uint32_t off, uint32_t v) { memcpy(buf + off, &v, 4); }

/* ═══════════════════════════════════════════════════════════════════════
 *  Flag helpers
 * ═══════════════════════════════════════════════════════════════════════ */

static inline int flagN(const cortex_emu_t *e) { return (e->xpsr & 0x80000000u) != 0; }
static inline int flagZ(const cortex_emu_t *e) { return (e->xpsr & 0x40000000u) != 0; }
static inline int flagC(const cortex_emu_t *e) { return (e->xpsr & 0x20000000u) != 0; }
static inline int flagV(const cortex_emu_t *e) { return (e->xpsr & 0x10000000u) != 0; }

static inline void setNZ(cortex_emu_t *e, uint32_t result) {
    e->xpsr &= ~0xC0000000u;
    if (result & 0x80000000u) e->xpsr |= 0x80000000u;
    if (result == 0) e->xpsr |= 0x40000000u;
}

static inline void setNZC(cortex_emu_t *e, uint32_t result, int carry) {
    e->xpsr &= ~0xE0000000u;
    if (result & 0x80000000u) e->xpsr |= 0x80000000u;
    if (result == 0) e->xpsr |= 0x40000000u;
    if (carry) e->xpsr |= 0x20000000u;
}

static inline uint32_t addWithCarry(cortex_emu_t *e, uint32_t a, uint32_t b, uint32_t carryIn) {
    uint64_t r64 = (uint64_t)a + (uint64_t)b + (uint64_t)carryIn;
    uint32_t result = (uint32_t)r64;
    int carry = r64 > 0xFFFFFFFFu;
    int overflow = (int)(((a ^ result) & (b ^ result) & 0x80000000u) != 0);
    e->xpsr &= ~0xF0000000u;
    if (result & 0x80000000u) e->xpsr |= 0x80000000u;
    if (result == 0) e->xpsr |= 0x40000000u;
    if (carry) e->xpsr |= 0x20000000u;
    if (overflow) e->xpsr |= 0x10000000u;
    return result;
}

static inline uint32_t addNoFlags(uint32_t a, uint32_t b, uint32_t carryIn) {
    return (uint32_t)((uint64_t)a + (uint64_t)b + (uint64_t)carryIn);
}

static inline uint32_t signedSat32(cortex_emu_t *e, int64_t val) {
    if (val > (int64_t)0x7FFFFFFF) {
        e->xpsr |= (1u << 27);
        return 0x7FFFFFFFu;
    }
    if (val < (int64_t)-0x80000000LL) {
        e->xpsr |= (1u << 27);
        return (uint32_t)(int32_t)(-0x80000000LL);
    }
    return (uint32_t)(int32_t)val;
}

/* ═══════════════════════════════════════════════════════════════════════
 *  Internal function declarations (cross-file)
 * ═══════════════════════════════════════════════════════════════════════ */

/* Address translation */
int32_t emu_translate_addr(cortex_emu_t *emu, uint32_t addr);

/* Memory I/O (public API wrappers call these, instruction decoders use them) */
/* These are the public cortex_emu_read/write functions declared in cortex_emu.h */

/* Peripheral dispatch */
uint32_t emu_periph_read(cortex_emu_t *emu, uint32_t addr);
int emu_periph_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);

/* Individual peripherals */
uint32_t emu_nvic_read(cortex_emu_t *emu, uint32_t addr);
void emu_nvic_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
uint32_t emu_systick_read(cortex_emu_t *emu, uint32_t addr);
void emu_systick_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_systick_tick(cortex_emu_t *emu, uint32_t n);
uint32_t emu_scb_read(cortex_emu_t *emu, uint32_t addr);
void emu_scb_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
uint32_t emu_gpio_read(cortex_emu_t *emu, uint32_t addr);
void emu_gpio_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
uint32_t emu_gpio_c0_visible_state(const cortex_emu_t *emu, int port);
uint32_t emu_rcc_read(cortex_emu_t *emu, uint32_t addr);
void emu_rcc_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
uint32_t emu_adc_read(cortex_emu_t *emu, uint32_t addr);
void emu_adc_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
uint32_t emu_flash_read(cortex_emu_t *emu, uint32_t addr);
void emu_flash_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_flash_reset(cortex_emu_t *emu);
void emu_f103_program16(cortex_emu_t *emu, uint32_t offset, uint16_t value);
void emu_mm32_flash_program16(cortex_emu_t *emu, uint32_t offset, uint16_t value);
void emu_flash_program32(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_flash_tick(cortex_emu_t *emu, uint32_t cycles);
int32_t emu_timer_index(const cortex_emu_t *emu, uint32_t addr);
uint32_t emu_timer_read(cortex_emu_t *emu, uint32_t addr);
void emu_timer_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_timer_tick(cortex_emu_t *emu, uint32_t ticks);
void emu_timer_reset(cortex_emu_t *emu);
void emu_timer_exception_return(cortex_emu_t *emu, int32_t exception);
uint32_t emu_dma_read(cortex_emu_t *emu, uint32_t addr);
void emu_dma_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
static inline int emu_f401_hsi_timing(const cortex_emu_t *emu) {
    return emu->device_type == CORTEX_EMU_DEVICE_STM32F401 && emu->systick_calib == 16000u && !(emu->rcc_cfgr & 0xfcffu);
}
void emu_f401_dma_advance(cortex_emu_t *emu, uint32_t cycles);
void emu_dma_tick(cortex_emu_t *emu);
enum { F103_SRAM_REFILL = 128 };
typedef enum {
    F103_SRAM_NO_RESTART,
    F103_SRAM_LOAD_RESTART,
    F103_SRAM_FETCH_THEN_LOAD,
    F103_SRAM_STORE_RESTART,
} f103_sram_restart_t;
uint32_t emu_f103_dma_advance(cortex_emu_t *emu, uint32_t cycles, uint32_t sram_request_cycles, unsigned turnaround,
                              f103_sram_restart_t restart);
int32_t emu_uart_index(const cortex_emu_t *emu, uint32_t addr);
uint32_t emu_uart_read(cortex_emu_t *emu, uint32_t addr);
void emu_uart_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_uart_reset(cortex_emu_t *emu);
void emu_uart_tick(cortex_emu_t *emu, uint32_t cycles);
void emu_uart_pins_changed(cortex_emu_t *emu, uint32_t port, uint32_t old, uint32_t pins);
uint32_t emu_spi_read(cortex_emu_t *emu, uint32_t addr);
void emu_spi_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_spi_reset(cortex_emu_t *emu);
void emu_can_reset(cortex_emu_t *emu);
uint32_t emu_can_read(cortex_emu_t *emu, uint32_t reg);
void emu_can_write(cortex_emu_t *emu, uint32_t reg, uint32_t value);
void emu_can_tick(cortex_emu_t *emu, uint32_t cycles);
void emu_spi2_reset(cortex_emu_t *emu);
void emu_spi_tick(cortex_emu_t *emu, uint32_t cycles);
void emu_spi_pins_changed(cortex_emu_t *emu, uint32_t port, uint32_t old, uint32_t pins);
uint32_t emu_i2c_read(cortex_emu_t *emu, uint32_t addr);
void emu_i2c_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_i2c_reset(cortex_emu_t *emu);
uint32_t emu_iwdg_read(cortex_emu_t *emu, uint32_t addr);
void emu_iwdg_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_iwdg_reset(cortex_emu_t *emu);
uint32_t emu_wwdg_read(cortex_emu_t *emu, uint32_t addr);
void emu_wwdg_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_wwdg_reset(cortex_emu_t *emu);
uint32_t emu_exti_read(cortex_emu_t *emu, uint32_t addr);
void emu_exti_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_exti_reset(cortex_emu_t *emu);
void emu_exti_gpio_update(cortex_emu_t *emu, int port, uint32_t new_state);
uint32_t emu_syscfg_read(cortex_emu_t *emu, uint32_t addr);
void emu_syscfg_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_syscfg_reset(cortex_emu_t *emu);
uint32_t emu_pwr_read(cortex_emu_t *emu, uint32_t addr);
void emu_pwr_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_pwr_reset(cortex_emu_t *emu);
uint32_t emu_crc_read(cortex_emu_t *emu, uint32_t addr);
void emu_crc_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_crc_write_data(cortex_emu_t *emu, uint32_t value, uint32_t bits);
void emu_crc_reset(cortex_emu_t *emu);
uint32_t emu_rtc_read(cortex_emu_t *emu, uint32_t addr);
void emu_rtc_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_rtc_reset(cortex_emu_t *emu);
uint32_t emu_bkp_read(cortex_emu_t *emu, uint32_t addr);
void emu_bkp_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_bkp_reset(cortex_emu_t *emu);

typedef struct nrf52840_state nrf52840_state_t;
int nrf52840_icache_enabled(const cortex_emu_t *emu);
void emu_nrf52840_reset(cortex_emu_t *emu);
void emu_nrf52840_free(cortex_emu_t *emu);
uint32_t emu_nrf52840_read(cortex_emu_t *emu, uint32_t addr);
void emu_nrf52840_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
int emu_nrf52840_flash_write32(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_nrf52840_tick(cortex_emu_t *emu, uint32_t cycles);

typedef struct w600_state w600_state_t;
uint32_t w600_cpu_div(const cortex_emu_t *emu);
void emu_w600_reset(cortex_emu_t *emu);
void emu_w600_free(cortex_emu_t *emu);
void emu_w600_uart_receive(cortex_emu_t *emu, uint32_t uart, uint32_t data);
uint32_t emu_w600_read(cortex_emu_t *emu, uint32_t addr);
void emu_w600_write(cortex_emu_t *emu, uint32_t addr, uint32_t val);
void emu_w600_tick(cortex_emu_t *emu, uint32_t cycles);

/* Exception handling */
static inline int emu_is_v8m(const cortex_emu_t *emu) {
    return emu->core_type == CORTEX_EMU_CORE_M33 || emu->core_type == CORTEX_EMU_CORE_M55 || emu->core_type == CORTEX_EMU_CORE_M85;
}

static inline int32_t emu_irq_count(const cortex_emu_t *emu) {
    if (emu->external_irq_count) return (int32_t)emu->external_irq_count;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32F401) return F401_IRQ_COUNT;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32H743) return H743_IRQ_COUNT;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32H723) return H723_IRQ_COUNT;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32G431) return G431_IRQ_COUNT;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32WB55) return WB55_IRQ_COUNT;
    if (emu->device_type == CORTEX_EMU_DEVICE_AIR105) return AIR105_IRQ_COUNT;
    if (emu->device_type == CORTEX_EMU_DEVICE_STM32N657) return N657_IRQ_COUNT;
    if (emu->device_type == CORTEX_EMU_DEVICE_RA8M1) return RA8M1_IRQ_COUNT;
    if (emu->device_type == CORTEX_EMU_DEVICE_NRF52840) return 48;
    if (emu->device_type == CORTEX_EMU_DEVICE_W600) return 42;
    return emu->device_type == CORTEX_EMU_DEVICE_STM32F103 ? F103_IRQ_COUNT : MAX_IRQ;
}

void emu_enter_exception(cortex_emu_t *emu, int32_t exc_num);
void emu_exit_exception(cortex_emu_t *emu, uint32_t exc_return);
void emu_check_pending_interrupts(cortex_emu_t *emu);
uint32_t emu_hard_fault(cortex_emu_t *emu, uint32_t code);
uint32_t emu_raise_configurable_fault(cortex_emu_t *emu, int32_t fault_exc, uint32_t cfsr_bit, uint32_t fault_addr, int addr_valid,
                                      uint32_t legacy_code);
void emu_set_pending_exception(cortex_emu_t *emu, int32_t exc_num);
uint32_t emu_get_irq_priority(const cortex_emu_t *emu, int32_t irqn);
uint32_t emu_get_sys_exception_priority(const cortex_emu_t *emu, int32_t exc_num);
uint32_t emu_get_active_exception_priority(const cortex_emu_t *emu);
int emu_evaluate_condition(const cortex_emu_t *emu, uint32_t cond);
void emu_wcet_on_exception_enter(cortex_emu_t *emu, int32_t exc_num, uint32_t handler_pc);
void emu_wcet_on_exception_exit(cortex_emu_t *emu);

/* Shadow stack */
static inline void emu_record_shadow_stack(cortex_emu_t *e, uint32_t pc, uint32_t sp) {
    e->shadow_stack_pc[e->shadow_stack_idx] = pc;
    e->shadow_stack_sp[e->shadow_stack_idx] = sp;
    e->shadow_stack_idx = (e->shadow_stack_idx + 1) % SHADOW_STACK_SIZE;
    if (e->shadow_stack_count < SHADOW_STACK_SIZE) e->shadow_stack_count++;
}

static inline int emu_check_stack_overflow(const cortex_emu_t *e, uint32_t sp) {
    if (emu_is_v8m(e)) {
        uint32_t limit = (!e->active_exception && (e->control & 2u)) ? e->psplim : e->msplim;
        if (limit && sp < limit) return 1;
    }
    return sp < e->sram_base + STACK_GUARD_SIZE || sp > e->sram_base + e->sram_size;
}

/* GPIO trace */
static inline void emu_gpio_trace_record(cortex_emu_t *e, int port, uint32_t reg, uint32_t val) {
    if (!e->gpio_trace_enabled || e->gpio_trace_idx >= GPIO_TRACE_MAX) return;
    int base = e->gpio_trace_idx * 3;
    e->gpio_trace_log[base] = (uint32_t)port;
    e->gpio_trace_log[base + 1] = reg;
    e->gpio_trace_log[base + 2] = val;
    e->gpio_trace_idx++;
}

/* Instruction decoders */
uint32_t emu_exec_thumb16(cortex_emu_t *emu, uint32_t hw, int in_it_block);
uint32_t emu_exec_thumb32(cortex_emu_t *emu, uint32_t hw1, uint32_t hw2);

/* Bit-band helpers (M3/M4) */
int emu_is_bitband(uint32_t addr);
uint32_t emu_bitband_read(cortex_emu_t *emu, uint32_t alias_addr);
void emu_bitband_write(cortex_emu_t *emu, uint32_t alias_addr, uint32_t val);

uint32_t emu_gpio_output_state(const cortex_emu_t *emu, uint32_t port);
void emu_timers_pins_changed(cortex_emu_t *emu, uint32_t port, uint32_t old, uint32_t val);
void emu_clock_update(cortex_emu_t *emu);
void emu_bldc_reset(cortex_emu_t *emu);
void emu_bldc_tick(cortex_emu_t *emu, uint32_t timer_ticks);
void emu_adc_trigger(cortex_emu_t *emu);
void emu_adc_toggle_trigger(cortex_emu_t *emu);
void emu_adc_tick(cortex_emu_t *emu, uint32_t cycles);
void emu_profile_reset_instance(cortex_emu_t *emu, uint32_t base);
void emu_adc_timer_trigger(cortex_emu_t *emu, unsigned timer_slot);
void emu_uart_note_pa11_sample(cortex_emu_t *emu);
void emu_timer_reset_one(cortex_emu_t *emu, int32_t timer);
uint32_t emu_mm32_timer_pin_level(const cortex_emu_t *emu, unsigned timer, unsigned channel, unsigned complement);
uint32_t emu_tim1_reference_state(const cortex_emu_t *emu);
uint32_t emu_tim1_output_state(const cortex_emu_t *emu);
uint32_t emu_tim1_output_enable(const cortex_emu_t *emu);
void emu_uart_reset_one(cortex_emu_t *emu, int32_t uart);
void emu_f103_watchdogs(cortex_emu_t *emu, uint32_t cycles);
void emu_iwdg_tick(cortex_emu_t *emu, uint32_t cycles);
void emu_debug_scope_sample(cortex_emu_t *emu);

static inline void emu_record_stack_pointer(cortex_emu_t *emu, uint32_t sp) {
    if (sp < emu->stack_low_water) emu->stack_low_water = sp;
}

#endif
