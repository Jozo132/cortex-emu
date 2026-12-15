# Hardware-in-the-Loop (HIL) Calibration and Tuning Guide

This document defines the procedures, RAM-resident probe structures, and automated exploration workflows for calibrating **Cortex-M CPU core** behavior and **silicon device-family** bus and peripheral timing in `cortex-emu`.

All calibration evidence is collected directly from physical MCUs running freestanding SRAM-resident probes over SWD/JTAG without modifying flash, then replayed offline in `scripts/test_hardware.js` and locked down with minimal unit regressions in `tests/test_basic.c`.

---

## 1. Architectural Ownership: Core vs. Silicon Family

Before tuning any timing or peripheral behavior, classify whether the observed silicon behavior belongs to the **Arm Cortex-M core** or to the **vendor SoC / device family**:

| Layer | Owns | Examples | Where to model in `cortex-emu` |
| --- | --- | --- | --- |
| **Cortex-M Core** | Architectural ISA semantics, zero-wait-state base instruction cycles, exception entry/return stacking, NVIC/SCB core registers, SysTick counter semantics, `DMB`/`DSB`/`ISB`, MPU/FPU/stack limits. | `LDR`/`STR` = 2 cycles on AHB-Lite (1 cycle on M0+ single-cycle I/O port); `NOP` = 1 cycle; `B` taken = 2 cycles; `PUSH`/`POP` = `1 + N` cycles; Thumb-state vector bit checks. | `src/cpu_thumb16.c`, `src/cpu_thumb32.c`, `src/cpu_exceptions.c`, `src/periph_nvic_systick.c` (gated by `core_type` / architecture). |
| **SoC Interconnect & Bus Bridge** | Anything that asserts `HREADY` wait states or buffers transactions outside the core: AHB-to-APB or peripheral bridges, bus clock-divider crossings, posted write buffers, flash wait states/prefetch/cache, bus matrix arbitration. | Per-divider peripheral read wait states, 1-entry or N-entry posted write buffers, flash latency penalties, DMA-vs-CPU bus contention. | `src/cortex_emu.c` memory access hooks, gated strictly by `device_type`. |
| **Device-Family Peripherals** | Register maps, reset values, write masks, clock-gate isolation, peripheral reset bits, alternate-function routing, IRQ line assignments, DMA request routing, timer preload/update rules, UART FIFO thresholds, ADC/CRC/EXTI behavior. | Vendor-specific timer reload/flag rules, UART enable/ack flags, programmable CRC polynomials, interrupt pending clear semantics, GPIO port maps. | `src/periph_*.c` and runtime profiles (`cortex_emu_load_profile`), gated by `device_type` or device profile. |

**Rule of thumb:** Never put an SoC bus bridge wait-state formula on a generic `CORTEX_EMU_CORE_*` selector. Two MCUs with the same Cortex-M core—even from the same vendor—can have different peripheral bridge latencies, write-buffer depths, and I/O port mappings.

---

## 2. RAM-Resident HIL Probe Architecture

Running probes exclusively from SRAM eliminates flash wear, keeps installed firmware byte-for-byte intact, allows sub-second iteration, and executes instructions at zero wait states so bus and peripheral timing is not confounded by flash prefetch or wait states.

### 2.1 Canonical SRAM Memory Map

Reserve fixed, aligned regions inside the target's SRAM (`SRAM_BASE` through `SRAM_BASE + SRAM_SIZE`). Scale the region sizes to fit the smallest target in the device family:

```text
SRAM_BASE + 0x0000  +----------------------------------------------------+
                    | .vectors (SRAM vector table, VTOR = SRAM_BASE)     |
                    | .text / .rodata / .data / .bss                     |  PROBE_CODE_SIZE
REPORT_BASE         +----------------------------------------------------+
                    | HIL Report Buffer (header + (id, value) records)   |  REPORT_SIZE
PARAMS_BASE         +----------------------------------------------------+
                    | Host-Injected Parameter Block (hil_params_t)       |  PARAMS_SIZE
SCRATCH_BASE        +----------------------------------------------------+
                    | Scratchpad & DMA Source/Destination Buffers        |  SCRATCH_SIZE
STACK_LIMIT         +----------------------------------------------------+
                    | Stack (MSP initialized to SRAM_BASE + SRAM_SIZE)   |  STACK_SIZE
SRAM_END            +----------------------------------------------------+
```

### 2.2 Linker Script Template

Define the region addresses via linker symbols or `--defsym` so one template works across targets with different SRAM bases and sizes:

```ld
ENTRY(probe_start)

MEMORY {
    RAM (rwx) : ORIGIN = 0x20000000, LENGTH = 0x1000
}

SECTIONS {
    .vectors : { KEEP(*(.vectors)) } > RAM
    .text    : { *(.text*) *(.rodata*) } > RAM
    .data    : { *(.data*) } > RAM
    .bss (NOLOAD) : { *(.bss*) *(COMMON) } > RAM
    /DISCARD/ : { *(.comment*) *(.ARM.exidx*) *(.ARM.extab*) }
}

ASSERT(. <= ORIGIN(RAM) + LENGTH(RAM), "Probe image overlaps HIL report memory")
```

### 2.3 Common C Probe ABI (`hil_probe.h`)

Use a fixed binary report header and host-injectable parameter block so a single host runner can sweep experiments without recompiling the probe for every parameter value:

```c
#include <stdint.h>

/* Override per target via compiler -D flags or a target header */
#ifndef HIL_REPORT_ADDR
#define HIL_REPORT_ADDR   0x20001000u
#endif
#ifndef HIL_PARAMS_ADDR
#define HIL_PARAMS_ADDR   0x200014E0u
#endif
#ifndef HIL_SCRATCH_ADDR
#define HIL_SCRATCH_ADDR  0x20001500u
#endif

#define HIL_MAGIC         0x48494C31u /* "HIL1" */
#define HIL_STATUS_RUN    1u
#define HIL_STATUS_DONE   2u
#define HIL_STATUS_FAULT  3u
#define HIL_MAX_RECORDS   120u

typedef struct {
    uint32_t id;
    uint32_t value;
} hil_record_t;

typedef struct {
    uint32_t magic;       /* HIL_MAGIC */
    uint32_t status;      /* 1 = running, 2 = done, 3 = fault */
    uint32_t count;       /* number of valid records */
    uint32_t fault_code;  /* 0 = ok, 1 = HardFault/NMI, 2 = overflow, 3 = bad params */
    hil_record_t records[HIL_MAX_RECORDS];
} hil_report_t;

/* Host-written before releasing CPU from halt; enables automated sweeps */
typedef struct {
    uint32_t experiment_id; /* selects sub-probe or sweep mode */
    uint32_t target_addr;   /* peripheral or memory address under test */
    uint32_t arg0;          /* e.g., bus clock divider encoding or pin mask */
    uint32_t arg1;          /* e.g., NOP spacing between accesses or transfer width */
    uint32_t arg2;          /* e.g., write value or transfer count */
    uint32_t arg3;          /* reserved / extra flags */
} hil_params_t;

#define REG32(addr) (*(volatile uint32_t *)(uintptr_t)(addr))
#define HIL_REPORT  ((volatile hil_report_t *)(uintptr_t)HIL_REPORT_ADDR)
#define HIL_PARAMS  ((const volatile hil_params_t *)(uintptr_t)HIL_PARAMS_ADDR)

static inline void hil_record(uint32_t id, uint32_t value) {
    uint32_t idx = HIL_REPORT->count;
    if (idx >= HIL_MAX_RECORDS) {
        HIL_REPORT->fault_code = 2u;
        HIL_REPORT->status = HIL_STATUS_FAULT;
        for (;;) __asm volatile("nop");
    }
    HIL_REPORT->records[idx].id = id;
    HIL_REPORT->records[idx].value = value;
    HIL_REPORT->count = idx + 1u;
}
```

Compile freestanding Thumb probes with:

```sh
arm-none-eabi-gcc -mcpu=<core> -mthumb -Os -ffreestanding -fno-builtin \
    -fno-unwind-tables -fno-asynchronous-unwind-tables -nostdlib \
    -Wl,-T,<target>_probe.ld probe.c -o probe.elf
arm-none-eabi-objcopy -O binary probe.elf probe.bin
```

Set `<core>` to match the target (`cortex-m0`, `cortex-m0plus`, `cortex-m3`, `cortex-m4`, `cortex-m7`, `cortex-m33`).

---

## 3. Bus & Core Timing Calibration Procedures

### 3.1 Differential Paired-Window Method

Measuring a single block of $N$ instructions includes fixed overhead (reading the counter before/after, branch into the block, pipeline refill). Always measure **two unrolled straight-line windows** of lengths $N_{\text{short}}$ and $N_{\text{long}}$ (for example, 16 and 64) and record all three values:

- `id + 0`: `short_window` ($N_{\text{short}}$ ops — diagnostic)
- `id + 1`: `long_window` ($N_{\text{long}}$ ops — diagnostic)
- `id + 2`: `delta = long_window - short_window` ($\Delta N = N_{\text{long}} - N_{\text{short}}$ ops — **gated calibration metric**)

This cancels fixed entry/exit overhead and isolates the exact steady-state cost per operation:

$$\text{cycles per op} = \frac{\text{long\_window} - \text{short\_window}}{N_{\text{long}} - N_{\text{short}}}$$

### 3.2 Core Baseline Timing Probe

Use a core-local cycle counter:
- **ARMv6-M (Cortex-M0 / M0+):** SysTick `CVR` (`0xE000E018`, down-counting on processor clock with `CSR = 5`).
- **ARMv7-M / ARMv8-M (Cortex-M3 / M4 / M7 / M33):** `DWT->CYCCNT` (`0xE0001004`, up-counting) or SysTick `CVR`.

```c
#define TIMING_STR(x) #x
#define DEFINE_BUS_WINDOW(fn, count)                                                               \
    __attribute__((noinline)) static uint32_t fn(uint32_t addr, uint32_t mode, uint32_t ctr,       \
                                                 uint32_t down_counting) {                         \
        uint32_t start, finish, scratch;                                                           \
        __asm volatile(                                                                            \
            "ldr %[start], [%[ctr]]\n"                                                             \
            "cmp %[mode], #0\nbne 1f\n"                                                            \
            ".rept " TIMING_STR(count) "\nnop\n.endr\nb 3f\n"                                      \
            "1: cmp %[mode], #1\nbne 2f\n"                                                         \
            ".rept " TIMING_STR(count) "\nldr %[scratch], [%[addr]]\n.endr\nb 3f\n"                \
            "2:\n"                                                                                 \
            ".rept " TIMING_STR(count) "\nstr %[mode], [%[addr]]\n.endr\n"                         \
            "3: ldr %[finish], [%[ctr]]\n"                                                         \
            : [start] "=&l"(start), [finish] "=&l"(finish), [scratch] "=&l"(scratch)               \
            : [addr] "l"(addr), [mode] "l"(mode), [ctr] "l"(ctr)                                   \
            : "cc", "memory");                                                                     \
        uint32_t elapsed = down_counting ? (start - finish) : (finish - start);                    \
        return elapsed & 0xFFFFFFu;                                                                \
    }

DEFINE_BUS_WINDOW(window_16, 16)
DEFINE_BUS_WINDOW(window_64, 64)
```

Verify the **core baseline** against zero-wait-state SRAM first before measuring any peripheral bus:
1. `mode = 0` (`NOP`): confirms 1 cycle/op ($\Delta = \Delta N$).
2. `mode = 1` (`LDR` from SRAM): confirms base load cost on the core's data bus (e.g., 2 cycles/op on AHB-Lite).
3. `mode = 2` (`STR` to SRAM): confirms base store cost on the core's data bus (e.g., 2 cycles/op on AHB-Lite, or 1 cycle/op if the core implements write-pipelining/single-cycle stores).
4. Optional single-cycle I/O port check (Cortex-M0+): measure `LDR`/`STR` against a peripheral mapped to the IOPORT region to verify 1 cycle/op access.
5. Alternate SysTick clock check (if implemented, e.g., `HCLK/N`): confirms divider ratio and phase jitter ($\pm 1$ tick) across repeated captures.

### 3.3 SoC Bus Bridge & Posted Write-Buffer Exploration

To characterize a peripheral bus bridge across its clock dividers ($D \in \{1, 2, 4, 8, \dots\}$), run five targeted sweeps against a side-effect-free read/write peripheral register (such as an unused timer compare register):

1. **Back-to-back peripheral reads (`LDR`):** Sweeping the bus divider $D$ yields the bridge read wait-state law as a function of $D$ (for example, `extra_cycles(D) = a * D + b`).
2. **Back-to-back peripheral writes (`STR`):** Detects whether the bridge has a posted write buffer and measures its steady-state write throughput:
   - An **unbuffered** bridge stalls every write for the full bus transaction.
   - A **1-entry posted write buffer** accepts an isolated write without stalling, then stalls back-to-back writes on `HREADY` until the prior peripheral bus phase finishes. At $D = 1$, this can produce a fractional steady-state rate (e.g., alternating 2-cycle accept and 3-cycle stall = 2.5 cycles/write).
3. **Write-buffer drain depth (`STR` + $k \times$ `NOP` sweep):** Insert $k = 0, 1, 2, \dots, 16$ `NOP`s between consecutive peripheral `STR`s to measure the exact spacing $k$ where stalling disappears and determine both buffer depth and drain latency:

```c
#define DEFINE_SPACED_WRITE(fn, count, nops)                                                       \
    __attribute__((noinline)) static uint32_t fn(uint32_t addr, uint32_t val, uint32_t ctr,        \
                                                 uint32_t down_counting) {                         \
        uint32_t start, finish;                                                                    \
        __asm volatile(                                                                            \
            "ldr %[start], [%[ctr]]\n"                                                             \
            ".rept " TIMING_STR(count) "\nstr %[val], [%[addr]]\n.rept " TIMING_STR(nops) "\nnop\n.endr\n.endr\n" \
            "ldr %[finish], [%[ctr]]\n"                                                            \
            : [start] "=&l"(start), [finish] "=&l"(finish)                                         \
            : [addr] "l"(addr), [val] "l"(val), [ctr] "l"(ctr)                                     \
            : "memory");                                                                           \
        uint32_t elapsed = down_counting ? (start - finish) : (finish - start);                    \
        return elapsed & 0xFFFFFFu;                                                                \
    }
```

4. **Read-after-write hazard (`STR` immediately followed by `LDR` to the same bus):** Confirms whether a peripheral read must drain an in-flight posted write before issuing its own read phase.
5. **Peripheral timer clock scaling:** Configure a general-purpose timer on the target bus with prescaler = 0, then measure the same $\Delta N$-`NOP` window using the timer's counter register (`TIMER->CNT`) across each bus divider $D$. This verifies whether the SoC clock tree applies a timer clock multiplier (e.g., `2×` when $D > 1$) or divides the timer clock directly by $D$.

### 3.4 Flash Fetch & Wait-State Calibration (Optional)

When calibrating flash execution timing (separate from SRAM bus timing), place a small read-only calibration loop in a dedicated scratch flash page (or measure an already-flashed fixed routine) and sweep the flash controller's wait-state latency (`0, 1, 2, ...`) and prefetch/cache enable bits. Record both sequential straight-line execution and tight taken-branch loops.

---

## 4. Peripheral & Arbitration Calibration Probes

Structure functional peripheral probes into independent, deterministic variants so any failure pinpoints one subsystem:

| Variant | Target Scope | What to Observe |
| --- | --- | --- |
| `core` | CPU + Clock Control + NVIC + Timer register semantics | Byte/halfword loads/stores, shifts, overflow flags, `PRIMASK`, clock-control reset states, NVIC priority/enable/pending registers, `SVC`/`PendSV`/`SysTick`/external IRQ entry, timer prescaler/reload/counter width, peripheral reset, and clock-gating isolation. |
| `extended` | Digital on-chip peripherals (no external pins) | CRC reset/data/polynomials/reversals/narrow writes; software-triggered external interrupt masking, pending clear, and NVIC routing; DMA memory-to-memory 8/16/32-bit transfers, remaining-count, status flags, and channel-enable retention on completion. |
| `arbitration` | Multi-channel DMA priority & tie-breaking | 3 competing DMA channels writing distinct words to the same SRAM address: all equal priority (tie-break order), then raising each channel's programmed priority in turn. |
| `io` | Pin-touching peripherals (**isolated hardware only**) | GPIO mode/type/speed/pull, atomic set/reset precedence, output/input readback, clock gating; UART baud/enable-ack/TX/FIFO/IRQ; ADC calibration, single conversion, continuous DMA scan; timer update/one-pulse/downcount and PWM output readback on the pin input register. |
| `timing` | Cycle-level bus & clock calibration | Paired short/long windows for SRAM baseline, peripheral bus reads, buffered peripheral writes, timer clock scaling, and alternate SysTick clock across 4 independent captures. |

### Safety Rules for `io` Probes

- **Never hardcode board-specific pins** inside a generic probe; pass the allowed port base and pin bitmask via `HIL_PARAMS` and reject debug pins (SWD/JTAG) inside the probe itself.
- **Confirm external isolation** before driving any pin connected to a power stage, actuator driver, or external bus.
- **Restore all touched GPIOs to high-impedance/analog mode** at the end of the probe, before halting.

---

## 5. Automated Exploration & Capture Workflow

### 5.1 Safe Host Capture Sequence (Per Run)

Every automated HIL run must follow this recovery-safe transaction:

1. **Snapshot baseline flash** (`FLASH_BASE`, full size) and compute its SHA-256.
2. **Halt CPU & snapshot full SRAM** (`SRAM_BASE`, full size) before writing anything.
3. **Verify flash hash** matches the baseline.
4. **Load probe binary to `SRAM_BASE`** and write `HIL_PARAMS` (`HIL_PARAMS_ADDR`) for the current sweep point.
5. **Reset core registers and run from SRAM:** set `MSP = SRAM_BASE + SRAM_SIZE`, `PC = entry_point`, `XPSR = 0x01000000`, `PRIMASK = 1`, release CPU.
6. **Halt & read report buffer** (`HIL_REPORT_ADDR`, `REPORT_SIZE`); verify `magic == HIL_MAGIC`, `status == HIL_STATUS_DONE`, `fault_code == 0`.
7. **Always in `finally`:** restore full SRAM, read SRAM back to verify byte equality, read full flash back to verify SHA-256 is unchanged, and issue a hardware reset so the installed application resumes cleanly.

### 5.2 Automated Parameter Sweep Specification

Define exploratory sweeps declaratively in JSON so a host script can explore a new MCU family automatically and emit candidate models:

```json
{
  "target": "<device-name>",
  "core": "<cortex-m-core>",
  "clockHz": 12000000,
  "repeats": 4,
  "sweeps": [
    {
      "name": "periph_bus_read_write_divider",
      "experimentId": 1,
      "targetAddr": "<periph-rw-reg-addr>",
      "grid": {
        "arg0_bus_divider_reg": [0, 4, 5, 6],
        "arg1_nop_spacing": [0, 1, 2, 4, 8]
      }
    }
  ]
}
```

For each sweep point, run the same probe binary and `HIL_PARAMS` in both **physical silicon** and **`cortex-emu`** (`emulateProbe(image, inputs)`), then tabulate `(silicon, emulator, diff)` to identify:
- Exact deterministic mismatches (`diff != 0` across all repeats) $\Rightarrow$ missing model behavior.
- Phase jitter (`max(silicon) - min(silicon) > 0` across repeats, e.g., divided clock or bus-bridge phase alignment) $\Rightarrow$ bounded tolerance interval `[min - phaseBudget, max + phaseBudget]`.

### 5.3 Fixture Provenance Format

Store retained silicon evidence under `tests/hardware/<device>-<variant>-observations.json` with:
- `probe.sourceSha256` and `probe.linkerSha256`: SHA-256 of the source and linker script with **CRLF normalized to LF** (for cross-platform reproducibility).
- `probe.imageBase64` and `probe.imageSha256`: exact binary bytes executed on silicon.
- `inputs`: host-injected `HIL_PARAMS` entries (`[{ "address": ..., "value": ... }]`).
- `observations`: ordered `[{ "id": "0x....", "value": ... }]` from capture 0.
- `captures` (for timing fixtures): array of 4 independent raw captures to document silicon phase variance.

---

## 6. Tuning & Verification Checklist

1. **Implement the model change** at the right ownership layer (`cpu_*.c` for core ISA, `device_type`-gated logic in `src/cortex_emu.c` or `src/periph_*.c` for SoC bus/peripherals).
2. **Add a minimal unit regression** in `tests/test_basic.c` using the smallest instruction sequence or register setup that exercises the behavior.
3. **Gate the silicon check** in `scripts/test_hardware.js` (exact `assert.deepEqual` for deterministic observations, tight phase-bounded intervals for timing deltas).
4. **Run the full validation suite:**
   ```sh
   npm run build
   npm run test:native
   npm run format:check
   ```
5. **Validate on a separate holdout case** (e.g., a different divider, spacing, or real firmware workload) before expanding support claims in `coverage/mcu-matrix.json` and the root [README.md](../../README.md).
6. **Keep public artifacts clean:** use repository-relative paths only, and never commit application firmware, board secrets, or workstation paths into `cortex-emu`.
