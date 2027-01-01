/* SPDX-License-Identifier: MIT */
#ifndef EMU_MACHINE_H
#define EMU_MACHINE_H
#include <stddef.h>
#include <stdint.h>
#if defined(__wasm__)
#pragma GCC visibility push(default)
#endif
#ifdef __cplusplus
extern "C" {
#endif

#define EMU_BACKEND_ABI 1u
#define EMU_ARCH_CORTEX_M 1u
#define EMU_ARCH_RISCV 2u
#define EMU_ARCH_XTENSA 3u
#define EMU_ARCH_MCS51 4u
#define EMU_ARCH_ARMV5 5u
#define EMU_ARCH_TEST 0x80000000u
#define EMU_CORTEX_FEATURE_DSP 1u
#define EMU_CORTEX_FEATURE_FPU 2u
/* RISC-V processor models and architectural extension flags. */
#define EMU_RISCV_MODEL_GENERIC 0u
#define EMU_RISCV_MODEL_HAZARD3 1u
#define EMU_RISCV_MODEL_QINGKE_V2A 2u
#define EMU_RISCV_MODEL_QINGKE_V3 3u
#define EMU_RISCV_MODEL_QINGKE_V4 4u
#define EMU_RISCV_MODEL_ESP32C3 5u
#define EMU_RISCV_MODEL_QINGKE_V4F EMU_RISCV_MODEL_QINGKE_V4
#define EMU_RISCV_FEATURE_M (1u << 0)
#define EMU_RISCV_FEATURE_A (1u << 1)
#define EMU_RISCV_FEATURE_F (1u << 2)
#define EMU_RISCV_FEATURE_C (1u << 3)
#define EMU_RISCV_FEATURE_ZICSR (1u << 4)
#define EMU_RISCV_FEATURE_ZIFENCEI (1u << 5)
#define EMU_RISCV_FEATURE_ZBA (1u << 6)
#define EMU_RISCV_FEATURE_ZBB (1u << 7)
#define EMU_RISCV_FEATURE_ZBS (1u << 8)
#define EMU_RISCV_FEATURE_ZBKB (1u << 9)
#define EMU_RISCV_FEATURE_ZCB (1u << 10)
#define EMU_RISCV_FEATURE_ZCMP (1u << 11)
#define EMU_RISCV_FEATURE_U (1u << 12)
#define EMU_RISCV_FEATURE_PMP (1u << 13)
#define EMU_RISCV_FEATURE_XH3BEXTM (1u << 14)
#define EMU_RISCV_FEATURE_XH3IRQ (1u << 15)
#define EMU_RISCV_FEATURE_XH3PMPM (1u << 16)
#define EMU_RISCV_FEATURE_XH3POWER (1u << 17)
#define EMU_RISCV_FEATURE_E (1u << 18)
#define EMU_RISCV_FEATURE_XW (1u << 19)
#define EMU_RISCV_FEATURE_QINGKE_PFIC (1u << 20)
#define EMU_RISCV_FEATURE_ESP_INTC (1u << 21)
#define EMU_RISCV_FEATURE_ALL_MASK ((1u << 22) - 1u)
/* Exact RP2350 Hazard3 feature set: RV32IMAC + Zicsr + Zifencei + Zba/Zbb/Zbs/Zbkb + Zcb/Zcmp + U/PMP + Xh3*. No F/D. */
#define EMU_RISCV_HAZARD3_FEATURES                                                                                                         \
    (EMU_RISCV_FEATURE_M | EMU_RISCV_FEATURE_A | EMU_RISCV_FEATURE_C | EMU_RISCV_FEATURE_ZICSR | EMU_RISCV_FEATURE_ZIFENCEI |              \
     EMU_RISCV_FEATURE_ZBA | EMU_RISCV_FEATURE_ZBB | EMU_RISCV_FEATURE_ZBS | EMU_RISCV_FEATURE_ZBKB | EMU_RISCV_FEATURE_ZCB |              \
     EMU_RISCV_FEATURE_ZCMP | EMU_RISCV_FEATURE_U | EMU_RISCV_FEATURE_PMP | EMU_RISCV_FEATURE_XH3BEXTM | EMU_RISCV_FEATURE_XH3IRQ |        \
     EMU_RISCV_FEATURE_XH3PMPM | EMU_RISCV_FEATURE_XH3POWER)
/* Exact CH32V003 QingKe V2A feature set: RV32EC + Zicsr + XW (Xwchc) + QingKe PFIC/HPE/VTF. No M/A/F/U/PMP. */
#define EMU_RISCV_QINGKE_V2A_FEATURES                                                                                                      \
    (EMU_RISCV_FEATURE_E | EMU_RISCV_FEATURE_C | EMU_RISCV_FEATURE_ZICSR | EMU_RISCV_FEATURE_XW | EMU_RISCV_FEATURE_QINGKE_PFIC)
/* Exact CH32V307 QingKe V4F feature set: RV32IMACF + Zicsr + Zifencei + XW + QingKe PFIC/HPE/VTF. */
#define EMU_RISCV_QINGKE_V4F_FEATURES                                                                                                      \
    (EMU_RISCV_FEATURE_M | EMU_RISCV_FEATURE_A | EMU_RISCV_FEATURE_F | EMU_RISCV_FEATURE_C | EMU_RISCV_FEATURE_ZICSR |                     \
     EMU_RISCV_FEATURE_ZIFENCEI | EMU_RISCV_FEATURE_XW | EMU_RISCV_FEATURE_QINGKE_PFIC)
/* Exact CH32V208 QingKe V4C feature set: RV32IMAC + Zicsr + Zifencei + XW + QingKe PFIC/HPE/VTF. No FPU. */
#define EMU_RISCV_QINGKE_V4C_FEATURES                                                                                                      \
    (EMU_RISCV_FEATURE_M | EMU_RISCV_FEATURE_A | EMU_RISCV_FEATURE_C | EMU_RISCV_FEATURE_ZICSR | EMU_RISCV_FEATURE_ZIFENCEI |              \
     EMU_RISCV_FEATURE_XW | EMU_RISCV_FEATURE_QINGKE_PFIC)
/* Exact ESP32-C3 feature set: RV32IMC + Zicsr + Zifencei + PMP + Espressif 31-line INTC. No A/F/U/XW/Xh3. */
#define EMU_RISCV_ESP32C3_FEATURES                                                                                                         \
    (EMU_RISCV_FEATURE_M | EMU_RISCV_FEATURE_C | EMU_RISCV_FEATURE_ZICSR | EMU_RISCV_FEATURE_ZIFENCEI | EMU_RISCV_FEATURE_PMP |            \
     EMU_RISCV_FEATURE_ESP_INTC)
/* Xtensa processor models and architectural option flags. */
#define EMU_XTENSA_MODEL_GENERIC 0u
#define EMU_XTENSA_MODEL_LX106 1u
#define EMU_XTENSA_MODEL_LX6 2u
#define EMU_XTENSA_MODEL_LX7 3u
#define EMU_XTENSA_FEATURE_DENSITY (1u << 0)
#define EMU_XTENSA_FEATURE_WINDOWED (1u << 1)
#define EMU_XTENSA_FEATURE_LOOP (1u << 2)
#define EMU_XTENSA_FEATURE_MUL16 (1u << 3)
#define EMU_XTENSA_FEATURE_MUL32 (1u << 4)
#define EMU_XTENSA_FEATURE_MUL32HIGH (1u << 5)
#define EMU_XTENSA_FEATURE_DIV32 (1u << 6)
#define EMU_XTENSA_FEATURE_NSA (1u << 7)
#define EMU_XTENSA_FEATURE_MINMAX (1u << 8)
#define EMU_XTENSA_FEATURE_SEXT (1u << 9)
#define EMU_XTENSA_FEATURE_CLAMPS (1u << 10)
#define EMU_XTENSA_FEATURE_MAC16 (1u << 11)
#define EMU_XTENSA_FEATURE_BOOLEAN (1u << 12)
#define EMU_XTENSA_FEATURE_FP (1u << 13)
#define EMU_XTENSA_FEATURE_S32C1I (1u << 14)
#define EMU_XTENSA_FEATURE_DEBUG (1u << 15)
#define EMU_XTENSA_FEATURE_THREADPTR (1u << 16)
#define EMU_XTENSA_FEATURE_TIMER_INT (1u << 17)
#define EMU_XTENSA_FEATURE_HIGHPRI_INT (1u << 18)
#define EMU_XTENSA_FEATURE_REGION_PROTECTION (1u << 19)
#define EMU_XTENSA_FEATURE_ALL_MASK ((1u << 20) - 1u)
/* Exact ESP8266 LX106 feature set: 16 ARs, CALL0, Density, MUL16/32, NSA, Timer, Debug. No Windowed/Loop/FP/MAC16/DIV32/S32C1I. */
#define EMU_XTENSA_LX106_FEATURES                                                                                                          \
    (EMU_XTENSA_FEATURE_DENSITY | EMU_XTENSA_FEATURE_MUL16 | EMU_XTENSA_FEATURE_MUL32 | EMU_XTENSA_FEATURE_NSA |                           \
     EMU_XTENSA_FEATURE_DEBUG | EMU_XTENSA_FEATURE_TIMER_INT | EMU_XTENSA_FEATURE_REGION_PROTECTION)
/* Exact ESP32 LX6 feature set: 64 ARs, Windowed, Loop, MUL16/32/HIGH, DIV32, NSA, MINMAX, SEXT, CLAMPS, MAC16, Boolean, FP, S32C1I. */
#define EMU_XTENSA_LX6_FEATURES (EMU_XTENSA_FEATURE_ALL_MASK & ~EMU_XTENSA_FEATURE_REGION_PROTECTION)
/* CH32V003 package variants. */
#define EMU_CH32V003_PKG_F4P6 0u /* TSSOP20: 18 GPIOs (CHIPID 0x00300500) */
#define EMU_CH32V003_PKG_F4U6 1u /* QFN20:   18 GPIOs (CHIPID 0x00310500) */
#define EMU_CH32V003_PKG_A4M6 2u /* SOP16:   14 GPIOs (CHIPID 0x00320500) */
#define EMU_CH32V003_PKG_J4M6 3u /* SOP8:     6 GPIOs (CHIPID 0x00330500) */
/* CH32V003 boot modes. */
#define EMU_CH32V003_BOOT_FLASH 0u
#define EMU_CH32V003_BOOT_SYSTEM 1u
/* ARMv5 level inputs, held until the source deasserts. */
#define EMU_ARMV5_IRQ 0u
#define EMU_ARMV5_FIQ 1u
/* Core-local RISC-V interrupt sources passed to emu_machine_interrupt (0..511 are external IRQ lines). */
#define EMU_RISCV_IRQ_MSIP 0x80000003u
#define EMU_RISCV_IRQ_MTIP 0x80000007u
#define EMU_RISCV_IRQ_MEIP 0x8000000Bu
#define EMU_CAP_REGISTERS 1u
#define EMU_CAP_SNAPSHOT 2u
#define EMU_CAP_INTERRUPT 4u
#define EMU_CAP_TRACE 8u
#define EMU_CAP_BUS_WATCH 16u
#define EMU_CAP_INSN_META 32u

typedef enum { EMU_OK = 0, EMU_INVALID = -1, EMU_UNSUPPORTED = -2, EMU_FAULT = -3, EMU_NOMEM = -4, EMU_BUSY = -5 } emu_result_t;
typedef enum { EMU_RUNNING, EMU_SLEEPING, EMU_HALTED, EMU_FAULTED } emu_state_t;
typedef enum { EMU_INSN, EMU_INTERRUPT, EMU_IDLE, EMU_TRAP, EMU_EXCEPTION } emu_outcome_t;

/* Architecture-independent instruction semantic and control-flow classes. */
typedef enum {
    EMU_INSN_ALU = 0,
    EMU_INSN_MUL_DIV = 1,
    EMU_INSN_FPU = 2,
    EMU_INSN_LOAD = 3,
    EMU_INSN_STORE = 4,
    EMU_INSN_LOAD_MULTI = 5,
    EMU_INSN_STORE_MULTI = 6,
    EMU_INSN_BRANCH = 7,
    EMU_INSN_COND_BRANCH = 8,
    EMU_INSN_INDIRECT_BRANCH = 9,
    EMU_INSN_CALL = 10,
    EMU_INSN_INDIRECT_CALL = 11,
    EMU_INSN_RETURN = 12,
    EMU_INSN_EXCEPTION_RETURN = 13,
    EMU_INSN_SYSTEM = 14,
    EMU_INSN_CLASS_COUNT = 15
} emu_insn_class_t;

#define EMU_INSN_FLAG_FALLS_THROUGH 1u
#define EMU_INSN_FLAG_HAS_TARGET 2u
#define EMU_INSN_FLAG_CONDITIONAL 4u
#define EMU_INSN_FLAG_MEMORY 8u
#define EMU_INSN_FLAG_INDIRECT 16u
#define EMU_INSN_FLAG_PRIVILEGED 32u
#define EMU_INSN_FLAG_HW_LOOP 64u
#define EMU_INSN_FLAG_MMIO 128u

typedef struct {
    uint64_t address;
    uint64_t target;
    uint64_t next_address;
    uint32_t length;
    uint32_t kind;  /* emu_insn_class_t */
    uint32_t flags; /* EMU_INSN_FLAG_* */
    uint16_t mem_ops;
    uint16_t base_cycles;
} emu_insn_meta_t;

typedef struct {
    uint32_t flash_wait_states;
    uint32_t sram_wait_states;
    uint32_t mmio_wait_states;
    uint32_t dma_contention_cycles;
    uint32_t multicore_contention_cycles;
} emu_bus_timing_t;

typedef struct {
    uint32_t architecture, model, features, clock_hz;
    uint64_t code_base, data_base;
    uint32_t code_size, data_size;
} emu_cpu_config_t;
typedef struct {
    uint32_t core, length;
    uint64_t address, next_address, cycles;
    emu_outcome_t outcome;
    uint32_t fault;
    uint32_t insn_class; /* emu_insn_class_t */
    uint32_t exception;  /* active exception/IRQ id, 0 in thread/normal mode */
    uint16_t mem_ops;    /* memory transfers performed by this instruction */
    uint16_t flags;      /* EMU_INSN_FLAG_* */
} emu_execution_event_t;
typedef struct {
    const char *name;
    uint32_t bits;
} emu_register_info_t;

/* Width is 1, 2, 4 or 8 bytes. Values are in target little-endian order.
   Fetch, read and write are distinct so a bus can enforce permissions. */
typedef enum { EMU_FETCH, EMU_READ, EMU_WRITE } emu_access_t;
typedef struct {
    void *context;
    emu_result_t (*access)(void *, uint32_t core, emu_access_t, uint64_t address, unsigned width, uint64_t *value);
    /* Optional stable contiguous mapping for backends with direct memory fast paths. */
    uint8_t *(*direct)(void *, uint64_t address, size_t size, int writable);
    emu_result_t (*interrupt)(void *, uint32_t core, uint32_t source, int asserted);
    /* Apply a device-requested core power transition at an interval boundary. */
    emu_result_t (*core_power)(void *, uint32_t core, int enabled);
} emu_bus_t;

/* Backend owns its state. Optional operations return EMU_UNSUPPORTED when absent.
   step advances at most one instruction or one bounded idle/exception transition.
   A successful step must return nonzero cycles. reset receives an explicit entry. */
typedef struct {
    uint32_t abi, architecture, capabilities;
    emu_result_t (*create)(const emu_cpu_config_t *, const emu_bus_t *, uint32_t core, void **state);
    void (*destroy)(void *);
    emu_result_t (*reset)(void *, uint64_t entry);
    emu_result_t (*step)(void *, emu_execution_event_t *);
    emu_state_t (*state)(const void *);
    uint64_t (*pc)(const void *);
    emu_result_t (*interrupt)(void *, uint32_t source, int asserted);
    uint32_t (*register_count)(const void *);
    emu_result_t (*register_info)(const void *, uint32_t, emu_register_info_t *);
    emu_result_t (*register_read)(const void *, uint32_t, uint64_t *);
    emu_result_t (*register_write)(void *, uint32_t, uint64_t);
    /* Backend-defined, versioned byte representation. NULL buffer queries size. */
    emu_result_t (*save)(const void *, void *, size_t *);
    emu_result_t (*restore)(void *, const void *, size_t);
    /* Optional notification when bus watchpoints require instrumented accesses. */
    void (*watch_enable)(void *, int);
    /* Notify a backend about writes by other bus masters, including DMA. */
    void (*memory_written)(void *, uint64_t address, unsigned width);
    /* Optional static instruction and control-flow metadata decoder. */
    emu_result_t (*decode_meta)(const void *, const emu_bus_t *, uint64_t address, emu_insn_meta_t *);
} emu_cpu_backend_t;

/* Built-in adapter for the existing Thumb Cortex-M implementation. */
const emu_cpu_backend_t *emu_cortex_m_backend(void);
/* Built-in RV32 / Hazard3 / QingKe / ESP32-C3 execution backend. */
const emu_cpu_backend_t *emu_riscv_backend(void);
/* Built-in Xtensa LX106 / LX6 / LX7 execution backend. */
const emu_cpu_backend_t *emu_xtensa_backend(void);
/* MCS-51 core with N76E003 nominal instruction timings. */
#define EMU_MCS51_MODEL_N76E003 0u
#define EMU_MCS51_SFR_OFFSET 0x100u
#define EMU_MCS51_PORT_LATCH_OFFSET 0x200u
#define EMU_MCS51_TIMER_IRQ_ACK_OFFSET 0x280u
#define EMU_N76E003_CLOCK_CHANGED_OFFSET 0x281u /* Read-only analysis flag, sticky until reset. */
#define EMU_MCS51_TCON_MASKED_WRITE_OFFSET 0x282u
#define EMU_N76E003_IAP_CYCLES_OFFSET 0x284u /* Word reads give CPU stall cycles, byte reads indicate APROM modification. */
#define EMU_MCS51_XDATA_OFFSET 0x10000u
#define EMU_N76E003_DATA_BASE 0x10000u
const emu_cpu_backend_t *emu_mcs51_backend(void);
const emu_cpu_backend_t *emu_armv5_backend(void);

typedef struct emu_machine emu_machine_t;
typedef emu_result_t (*emu_mmio_fn)(void *, uint32_t, emu_access_t, uint64_t, unsigned, uint64_t *);
typedef struct {
    uint32_t architecture, bits, big_endian;
    uint64_t entry;
} emu_image_info_t;
/* ELF loading does not reset a CPU. Only mapped RAM is modified. */
emu_result_t emu_image_inspect_elf(const void *, size_t, emu_image_info_t *);
emu_result_t emu_machine_load_elf(emu_machine_t *, const void *, size_t, uint32_t architecture, emu_image_info_t *);
emu_result_t emu_image_inspect_esp(const void *, size_t, emu_image_info_t *);
emu_result_t emu_machine_load_esp(emu_machine_t *, const void *, size_t, uint32_t architecture, emu_image_info_t *);
emu_result_t emu_machine_breakpoint(emu_machine_t *, uint32_t core, uint64_t address, int enabled);
emu_result_t emu_machine_watchpoint(emu_machine_t *, uint32_t core, uint64_t address, size_t size, int enabled);
int emu_machine_debug_stopped(const emu_machine_t *);
void emu_machine_debug_resume(emu_machine_t *);
typedef struct {
    emu_mmio_fn access;
    void (*reset)(void *);
    void (*advance)(void *, uint64_t elapsed_ticks);
    /* Optional portable device state. NULL buffer queries the required size. */
    emu_result_t (*save)(const void *, void *, size_t *);
    emu_result_t (*restore)(void *, const void *, size_t);
    /* Optional bus-aware advance. Called once per elapsed machine interval. */
    void (*advance_bus)(void *, const emu_bus_t *, uint64_t elapsed_ticks);
    /* Re-evaluate level-sensitive lines before the selected CPU executes. */
    void (*prepare_core)(void *, const emu_bus_t *, uint32_t core);
} emu_device_ops_t;
typedef struct emu_snapshot emu_snapshot_t;
/* Snapshots are bound to the creating machine and its current topology. */
emu_result_t emu_machine_snapshot(const emu_machine_t *, emu_snapshot_t **);
emu_result_t emu_machine_restore(emu_machine_t *, const emu_snapshot_t *);
void emu_snapshot_destroy(emu_snapshot_t *);
typedef void (*emu_trace_fn)(void *, const emu_execution_event_t *);

/* time_hz must be divisible by every configured CPU clock. Regions cannot overlap. */
emu_machine_t *emu_machine_create(uint32_t time_hz);
void emu_machine_destroy(emu_machine_t *);
emu_result_t emu_machine_map_ram(emu_machine_t *, uint64_t base, size_t size, int writable);
/* Map caller-owned storage. It must outlive the machine and remain at the same address. */
emu_result_t emu_machine_map_memory(emu_machine_t *, uint64_t base, void *storage, size_t size, int writable);
emu_result_t emu_machine_map_mmio(emu_machine_t *, uint64_t base, size_t size, emu_mmio_fn, void *);
emu_result_t emu_machine_map_device(emu_machine_t *, uint64_t base, size_t size, const emu_device_ops_t *, void *);
emu_result_t emu_machine_reset(emu_machine_t *);
emu_result_t emu_machine_access(emu_machine_t *, uint32_t core, emu_access_t, uint64_t, unsigned, uint64_t *);
/* Restrict a bus transaction to mapped memory, excluding MMIO devices. */
emu_result_t emu_machine_memory_access(emu_machine_t *, uint32_t core, emu_access_t, uint64_t, unsigned, uint64_t *);
emu_result_t emu_machine_add_cpu(emu_machine_t *, const emu_cpu_backend_t *, const emu_cpu_config_t *, uint64_t entry, uint32_t *core);
emu_result_t emu_machine_core_enable(emu_machine_t *, uint32_t core, int enabled);
emu_result_t emu_machine_reset_cpu(emu_machine_t *, uint32_t core, uint64_t entry);
emu_result_t emu_machine_interrupt(emu_machine_t *, uint32_t core, uint32_t source, int asserted);
emu_result_t emu_machine_step(emu_machine_t *, emu_execution_event_t *);
emu_result_t emu_machine_run(emu_machine_t *, uint64_t until_tick);
/* Scratch storage for foreign-function callers. */
void *emu_machine_scratch_create(void);
void emu_machine_scratch_destroy(void *);
/* Scalar convenience entry points for WASM clients. */
int32_t emu_machine_add_armv5(emu_machine_t *, uint32_t hz, uint32_t entry);
/* Partial BL2028N downloader-state profile. UART index zero is UART1. */
emu_machine_t *emu_bl2028n_create(uint32_t hz, uint32_t entry);
/* Opt-in 80 MHz instruction-RAM scenarios. Select before running a workload. */
enum { EMU_BL2028N_DEFAULT, EMU_BL2028N_FIRST_PASS, EMU_BL2028N_WARM };
emu_result_t emu_bl2028n_timing(emu_machine_t *, unsigned scenario);
/* Timer clocks are independent of the instruction RAM timing scenario.
 * Select before execution. The profile persists across resets. */
enum { EMU_BL2028N_TIMERS_NOMINAL, EMU_BL2028N_TIMERS_CUCO_Z6_N };
emu_result_t emu_bl2028n_timer_profile(emu_machine_t *, unsigned profile);
/* Bit per timer bank accessed since reset, for conditional timing reports. */
uint32_t emu_bl2028n_timer_accesses(const emu_machine_t *);
/* Copy a 4 MiB physical dump. Expose the 32-byte payload of each 34-byte
 * record in the instruction window. No validation of the two trailer bytes. */
emu_result_t emu_bl2028n_load_flash(emu_machine_t *, const uint8_t *, size_t);
/* Copy persistent NOR only, excluding volatile FIFO and controller state. */
emu_result_t emu_bl2028n_copy_flash(const emu_machine_t *, uint8_t *image, size_t size);
/* Constant SARADC input code, 0..65535. -1 or reset detaches the source. */
emu_result_t emu_bl2028n_adc_input(emu_machine_t *, unsigned channel, int sample);
/* Supply one external word to the simulated random source. Empty reads fault. */
emu_result_t emu_bl2028n_supply_random(emu_machine_t *, uint32_t word);
/* Attach/update a BL0942 with 21 payload bytes in wire order. NULL or machine reset detaches. */
emu_result_t emu_bl2028n_bl0942(emu_machine_t *, unsigned uart, unsigned address, const uint8_t *sample);
/* Host packet bridge. TX returns length or negative emu_result_t. RX returns emu_result_t.
 * BLE uses two header bytes plus data. Wi-Fi uses contiguous MPDUs excluding FCS, queues 0..4. */
int emu_bl2028n_ble_tx(emu_machine_t *, unsigned tx, uint8_t *packet, unsigned capacity);
emu_result_t emu_bl2028n_ble_rx(emu_machine_t *, unsigned rx, unsigned capacity, const uint8_t *packet, unsigned size);
// Synthetic BLE constant tone extension samples, I then Q, 1..82 pairs.
// DFCURRENTPTR selects a guest-posted descriptor in exchange RAM.
emu_result_t emu_bl2028n_ble_cte(emu_machine_t *, const uint8_t *iq, unsigned pairs);
// Synthetic interleaved signed 12-bit I,Q pairs (-2048..2047, 0..4096 pairs)
// replayed at 40 MHz on SCTRL_DEBUG14_MODEM_BANK, RC RXAVG and ADC RSSI.
emu_result_t emu_bl2028n_set_iq_source(emu_machine_t *, const int16_t *interleaved, uint32_t pairs);
int emu_bl2028n_wifi_tx(emu_machine_t *, unsigned queue, uint8_t *packet, unsigned capacity);
emu_result_t emu_bl2028n_wifi_rx(emu_machine_t *, const uint8_t *packet, unsigned size);
/* One clear BLE PDU between distinct machines. Descriptor and data pointers are byte offsets in exchange RAM. */
emu_result_t emu_bl2028n_ble_exchange(emu_machine_t *sender, unsigned tx, emu_machine_t *receiver,
                                     unsigned rx, unsigned capacity);
emu_result_t emu_bl2028n_inputs(emu_machine_t *, uint32_t levels);
/* Bitmask of bonded GPIO pads actively driven high as GPIO outputs. */
uint32_t emu_bl2028n_outputs(const emu_machine_t *);
/* Count of watchdog-triggered resets since the last explicit machine reset. */
uint32_t emu_bl2028n_watchdog_resets(const emu_machine_t *);
/* Upper 24 bits count writes, low byte holds the last byte. */
uint32_t emu_bl2028n_tx(const emu_machine_t *, unsigned uart);
int32_t emu_machine_add_cortex_m(emu_machine_t *, uint32_t model, uint32_t hz, uint32_t code_base, uint32_t code_size, uint32_t data_base,
                                 uint32_t data_size, uint32_t entry);
int32_t emu_machine_add_xtensa(emu_machine_t *, uint32_t model, uint32_t features, uint32_t hz, uint32_t code_base, uint32_t code_size,
                               uint32_t data_base, uint32_t data_size, uint32_t entry);
int32_t emu_machine_add_riscv(emu_machine_t *, uint32_t model, uint32_t features, uint32_t hz, uint32_t code_base, uint32_t code_size,
                              uint32_t data_base, uint32_t data_size, uint32_t entry);
/* Partial N76E003 device profile. A null, zero-length image creates an erased APROM. */
emu_machine_t *emu_n76e003_create(const void *code, size_t size, uint32_t clock_hz);
emu_result_t emu_n76e003_load_aprom(emu_machine_t *, const void *code, size_t size);
emu_result_t emu_n76e003_set_gpio_input(emu_machine_t *, unsigned port, uint8_t mask, uint8_t levels);
/* Set a channel voltage or pass UINT16_MAX to use the digital pad level. */
emu_result_t emu_n76e003_set_analog_input(emu_machine_t *, unsigned channel, uint16_t millivolts);
emu_result_t emu_n76e003_set_supply(emu_machine_t *, uint16_t millivolts);
emu_result_t emu_n76e003_get_gpio(const emu_machine_t *, unsigned port, uint8_t *levels, uint8_t *strong_output);
emu_result_t emu_machine_load_uf2(emu_machine_t *, const void *, size_t, uint32_t family_id, emu_image_info_t *);
/* Production RP2350-RV machine setup sharing rp2350_device_t peripherals. */
emu_machine_t *emu_rp2350_rv_create(uint32_t flash_size, uint32_t entry0, uint32_t entry1);
emu_result_t emu_rp2350_rv_load_rom(emu_machine_t *, const void *, size_t);
emu_result_t emu_rp2350_rv_start_core1(emu_machine_t *, uint32_t entry);
emu_result_t emu_rp2350_rv_set_gpio_external(emu_machine_t *, uint32_t mask, uint32_t levels);
/* Production CH32V003 machine setup (QingKe V2A RV32EC + XW + PFIC + full peripheral model). */
emu_machine_t *emu_ch32v003_create(uint32_t package_variant, uint32_t boot_mode);
emu_result_t emu_ch32v003_load_flash(emu_machine_t *, uint32_t offset, const void *, size_t);
emu_result_t emu_ch32v003_load_boot_rom(emu_machine_t *, const void *, size_t);
emu_result_t emu_ch32v003_set_boot_mode(emu_machine_t *, uint32_t boot_mode);
emu_result_t emu_ch32v003_set_gpio_input(emu_machine_t *, uint32_t port, uint32_t mask, uint32_t levels);
uint32_t emu_ch32v003_get_gpio_output(const emu_machine_t *, uint32_t port);
emu_result_t emu_ch32v003_set_adc_channel(emu_machine_t *, uint32_t channel, uint32_t mv);
emu_result_t emu_ch32v003_uart_push_rx(emu_machine_t *, uint8_t byte);
int32_t emu_ch32v003_uart_pop_tx(emu_machine_t *);
emu_result_t emu_ch32v003_spi_push_rx(emu_machine_t *, uint8_t byte);
int32_t emu_ch32v003_spi_pop_tx(emu_machine_t *);
emu_result_t emu_ch32v003_i2c_set_slave_response(emu_machine_t *, uint8_t addr7, const uint8_t *data, size_t len);
int32_t emu_ch32v003_i2c_pop_tx(emu_machine_t *);
uint32_t emu_ch32v003_get_reset_count(const emu_machine_t *);
uint32_t emu_ch32v003_get_boot_rom_missing(const emu_machine_t *);
uint32_t emu_ch32v003_get_tim1_outputs(const emu_machine_t *);
/* Production ESP32-C3 machine setup (RV32IMC + Zicsr + Zifencei + PMP + Espressif 31-line INTC). */
emu_machine_t *emu_esp32c3_create(uint32_t flash_size);
emu_result_t emu_esp32c3_load_rom(emu_machine_t *, const void *, size_t);
emu_result_t emu_esp32c3_load_flash(emu_machine_t *, uint32_t offset, const void *, size_t);
emu_result_t emu_esp32c3_set_gpio_input(emu_machine_t *, uint32_t mask, uint32_t levels);
uint32_t emu_esp32c3_get_gpio_output(const emu_machine_t *);
emu_result_t emu_esp32c3_uart_push_rx(emu_machine_t *, uint32_t uart_idx, uint8_t byte);
int32_t emu_esp32c3_uart_pop_tx(emu_machine_t *, uint32_t uart_idx);
emu_result_t emu_esp32c3_usb_jtag_push_rx(emu_machine_t *, uint8_t byte);
int32_t emu_esp32c3_usb_jtag_pop_tx(emu_machine_t *);
emu_result_t emu_esp32c3_set_adc_channel(emu_machine_t *, uint32_t channel, uint32_t mv);
emu_result_t emu_esp32c3_wifi_attach(emu_machine_t *, int attached);
emu_result_t emu_esp32c3_wifi_push_rx(emu_machine_t *, const void *, size_t);
int32_t emu_esp32c3_wifi_pop_tx(emu_machine_t *, void *, size_t);
uint32_t emu_esp32c3_get_rom_missing(const emu_machine_t *);
uint32_t emu_esp32c3_get_reset_cause(const emu_machine_t *);
/* Production CH32V307VCT6 machine setup (QingKe V4F RV32IMACF + XW + 104-IRQ PFIC). */
emu_machine_t *emu_ch32v307_create(uint32_t sram_cfg, uint32_t boot_mode);
emu_machine_t *emu_ch32v208_create(uint32_t boot_mode);
int32_t emu_ch32v208_ble_pop_tx(emu_machine_t *, uint8_t *out, size_t max_len, uint32_t *out_chan, uint32_t *out_crc24);
emu_result_t emu_ch32v208_ble_push_rx(emu_machine_t *, const uint8_t *pdu, size_t len, uint32_t chan, int32_t rssi_dbm);
emu_result_t emu_ch32v307_load_flash(emu_machine_t *, uint32_t offset, const void *, size_t);
emu_result_t emu_ch32v307_load_boot_rom(emu_machine_t *, const void *, size_t);
emu_result_t emu_ch32v307_set_gpio_input(emu_machine_t *, uint32_t port, uint32_t mask, uint32_t levels);
uint32_t emu_ch32v307_get_gpio_output(const emu_machine_t *, uint32_t port);
emu_result_t emu_ch32v307_set_adc_channel(emu_machine_t *, uint32_t adc_idx, uint32_t channel, uint32_t mv);
emu_result_t emu_ch32v307_uart_push_rx(emu_machine_t *, uint32_t uart_idx, uint8_t byte);
int32_t emu_ch32v307_uart_pop_tx(emu_machine_t *, uint32_t uart_idx);
uint32_t emu_ch32v307_get_dac_output(const emu_machine_t *, uint32_t channel);
uint32_t emu_ch32v307_get_boot_rom_missing(const emu_machine_t *);
/* Production ESP8266EX machine setup (Xtensa LX106, 80/160 MHz). */
emu_machine_t *emu_esp8266_create(uint32_t flash_size, uint32_t cpu_hz);
emu_result_t emu_esp8266_load_rom(emu_machine_t *, const void *, size_t);
emu_result_t emu_esp8266_load_flash(emu_machine_t *, uint32_t offset, const void *, size_t);
emu_result_t emu_esp8266_set_identity(emu_machine_t *, uint32_t otp0, uint32_t otp1, uint32_t otp2, uint32_t otp3, uint32_t flash_jedec_id);
emu_result_t emu_esp8266_set_gpio_input(emu_machine_t *, uint32_t mask, uint32_t levels);
uint32_t emu_esp8266_get_gpio_output(const emu_machine_t *);
emu_result_t emu_esp8266_uart_push_rx(emu_machine_t *, uint32_t uart_idx, uint8_t byte);
int32_t emu_esp8266_uart_pop_tx(emu_machine_t *, uint32_t uart_idx);
emu_result_t emu_esp8266_set_adc_mv(emu_machine_t *, uint32_t mv);
/* Periodic complex input sampled at 40 MHz, using signed 10-bit sample units.
   Copies interleaved I,Q pairs and restarts their phase at current machine time.
   Passing zero pairs selects silence. Returns EMU_BUSY during acquisition. */
#define EMU_ESP8266_IQ_MAX_SAMPLES 4096u
emu_result_t emu_esp8266_set_iq_source(emu_machine_t *, const int16_t *interleaved, uint32_t pairs);
emu_result_t emu_esp8266_wifi_attach(emu_machine_t *, int attached);
emu_result_t emu_esp8266_wifi_push_rx(emu_machine_t *, const void *data, uint32_t len);
int32_t emu_esp8266_wifi_pop_tx(emu_machine_t *, void *out, uint32_t max_len);
uint32_t emu_esp8266_get_rom_missing(const emu_machine_t *);
/* Production original ESP32 machine setup (Single or Dual-Core Xtensa LX6, 80/160/240 MHz). */
emu_machine_t *emu_esp32_create(uint32_t core_count, uint32_t flash_size, uint32_t psram_size, uint32_t cpu_hz);
emu_result_t emu_esp32_load_rom(emu_machine_t *, const void *, size_t);
emu_result_t emu_esp32_load_flash(emu_machine_t *, uint32_t offset, const void *, size_t);
emu_result_t emu_esp32_set_gpio_input(emu_machine_t *, uint64_t mask, uint64_t levels);
uint64_t emu_esp32_get_gpio_output(const emu_machine_t *);
emu_result_t emu_esp32_uart_push_rx(emu_machine_t *, uint32_t uart_idx, uint8_t byte);
int32_t emu_esp32_uart_pop_tx(emu_machine_t *, uint32_t uart_idx);
emu_result_t emu_esp32_set_adc_mv(emu_machine_t *, uint32_t channel, uint32_t mv);
emu_result_t emu_esp32_wireless_attach(emu_machine_t *, int wifi_attached, int bt_attached);
emu_result_t emu_esp32_pcnt_pulse(emu_machine_t *, uint32_t unit, int32_t delta);
emu_result_t emu_esp32_wifi_push_rx(emu_machine_t *, const void *data, uint32_t len);
int32_t emu_esp32_wifi_pop_tx(emu_machine_t *, void *out, uint32_t max_len);
uint32_t emu_esp32_get_rom_missing(const emu_machine_t *);
uint32_t emu_machine_register_count(const emu_machine_t *, uint32_t core);
emu_result_t emu_machine_register_info(const emu_machine_t *, uint32_t core, uint32_t reg, emu_register_info_t *);
emu_result_t emu_machine_register_read(const emu_machine_t *, uint32_t core, uint32_t reg, uint64_t *);
emu_result_t emu_machine_register_write(emu_machine_t *, uint32_t core, uint32_t reg, uint64_t);
uint64_t emu_machine_time(const emu_machine_t *);
uint64_t emu_machine_core_cycles(const emu_machine_t *, uint32_t);
uint32_t emu_machine_cpu_count(const emu_machine_t *);
const emu_cpu_backend_t *emu_machine_backend(const emu_machine_t *, uint32_t);
void *emu_machine_cpu_state(emu_machine_t *, uint32_t);
void emu_machine_set_trace(emu_machine_t *, emu_trace_fn, void *);
emu_result_t emu_machine_decode_meta(const emu_machine_t *, uint32_t core, uint64_t address, emu_insn_meta_t *);
emu_result_t emu_machine_set_bus_timing(emu_machine_t *, const emu_bus_timing_t *);
#ifdef __cplusplus
}
#endif
#if defined(__wasm__)
#pragma GCC visibility pop
#endif
#endif
