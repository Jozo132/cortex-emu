# Milestone 1 qualification

## Performance

Native measurements used GCC 13, Release `-O3`, one million production
RP2350 dual-core steps per sample, process CPU time, and 55 samples per
revision after warm-up. Runs were interleaved with baseline `55d5196`.

| Build | Baseline median Msteps/s | Current median Msteps/s |
| --- | ---: | ---: |
| Release | 50.221 | 45.931 |
| Release with LTO | 51.156 | 57.547 |

The non-LTO measurement preceded the final interrupt caching and scheduler
changes. It was 8.5% below baseline. The LTO result used the final production
path and was 12.5% above the equivalent LTO baseline. Native Release enables
supported IPO by default through `CORTEX_EMU_RELEASE_IPO`. Unsupported
toolchains fall back to ordinary compilation.

WASM benchmark checksums matched the earlier benchmark. Five-run median
throughput in Mcycles/s was 86.06 for Thumb ALU and branches, 113.38 for
SRAM and DSP, 98.66 for floating point, 98.74 for MMIO and interrupts, and
103.45 for extended memory and MPU. Earlier measurements were 70.04, 102.09,
87.68, 84.62 and 95.48 respectively. These workloads do not establish WASM
RP2350 DMA or multicore throughput parity.

For the native dual-core configuration, each CPU object and inline memory
uses 858,048 bytes, with 4,767,704 bytes of shared storage. Baseline used
1,685,240 bytes per CPU and 4,726,784 bytes shared. Allocator overhead and
machine bookkeeping are excluded.

## Verification

Native sanitizer CTest passed both tests. The full npm suite, differential
suite, Wicro extensions and clang-format check passed. The machine tests
exercise the synthetic backend, shared RP2350 registers, DMA and snapshots.
Production snapshot tests exercise active PIO, DMA and multicore replay.

Profiling used gprof on the production benchmark. The scheduler shares its
deadline selection with the generic machine, and the optimized path retains
peripheral advancement and interrupt checks. Hardware arbitration, portable
snapshot interchange and architecture-independent static WCET remain outside
this checkpoint.

# Milestone 3 qualification — RISC-V, Hazard3 and RP2350-RV

## Coverage and evidence

- **Instruction inventory**: `coverage/riscv-instructions.json` tracks RV32I, M,
  A, F, C (Zca/Zcf), Zicsr, Zifencei, Zba, Zbb, Zbs, Zbkb, Zcb, Zcmp,
  privileged M/U/PMP, and Hazard3 `Xh3bextm`, `Xh3irq`, `Xh3pmpm`, `Xh3power`.
- **Native unit verification**: `tests/test_riscv.c` verifies configuration
  rejection (Hazard3 + FPU, `F | ZCMP`, Zcb without C), RV32IMAC + Zba/Zbb/Zbs/
  Zbkb/Zcb/Zcmp/Xh3bextm semantics, multicore LR/SC reservation invalidation,
  RV32F SoftFloat arithmetic, Xh3irq priority preemption, cause-0 misaligned
  traps, and snapshot restoration.
- **WASM and LLVM cross-compiled verification**: `tests/riscv-rp2350.test.cjs`
  compiles real C workloads with `clang --target=riscv32-unknown-elf`
  (`-march=rv32imac_zicsr_zifencei_zba_zbb_zbs_zbkb_zcb_zcmp` and
  `-march=rv32imafc_zicsr`) and `arm-none-eabi-gcc -mcpu=cortex-m33`, verifying:
  - ELF and RP2350 RISC-V UF2 (`0xE48BFF5A`) loading and execution.
  - Shared RP2350 hardware parity between Cortex-M33 and Hazard3 (compute,
    GPIO, spinlocks, watchdog scratch, PIO0 + dual-channel DMA).
  - Dual-core Hazard3 SIO FIFO, Doorbell, Timer0 alarm Xh3irq, and `mtime`
    `MTIP` interrupts.
  - WCET `decode_meta` side-effect freedom, dynamic `EmuWcetProfiler` routine/
    loop capture, static/hybrid CFG bounds, and bus wait-state non-double-counting.
- **Timing calibration status**: Hazard3 pipeline/divider/branch timing is
  currently `datasheet-estimated` (offline-verified). Physical RP2350 Hazard3
  silicon timing calibration remains pending authorized hardware probe runs.

# Milestone 3 scope expansion — QingKe V2A and CH32V003

## Architecture and coverage

- **Generalized RISC-V backend (`src/cpu_riscv.c`, `src/backend_riscv.c`)**:
  Supports configurable RV32I (32 GPRs) and RV32E (16 GPRs, ILP32E) within the
  single shared RISC-V engine. Encodings referencing `x16..x31` in RV32E mode
  and disabled extensions (M, A, F on QingKe V2A) trap with illegal instruction
  (cause 2).
- **Reusable QingKe processor infrastructure (`EMU_RISCV_MODEL_QINGKE_V2A/V3/V4`)**:
  Implements WCH `Xwchc` (`XW`) compressed instructions (`C.LBU`, `C.LHU`,
  `C.SB`, `C.SH`, `C.LBUSP`, `C.LHUSP`, `C.SBSP`, `C.SHSP`), QingKe custom CSRs
  (`gintenr`, `intsyscr`, `corecfgr`, `cgcr`), PFIC interrupt arbitration with
  configurable priority bits, threshold (`ITHRESDR`), 2-level nesting, Hardware
  Prologue/Epilogue (HPE), Vector Table Free (VTF), `mtvec` modes 0/1/2/3,
  `WFI`/`WFE`/event signaling, and SDI `DMDATA0`/`DMDATA1`.
- **Complete CH32V003 device model (`src/ch32v003_device.c`, `src/ch32v003.c`)**:
  Covers all four package variants (`CH32V003F4P6`, `F4U6`, `A4M6`, `J4M6`),
  shared backing storage for `0x08000000` Flash and `0x00000000` boot-dependent
  alias, explicit missing system bootloader ROM fault reporting, 2 KiB SRAM,
  ESIG, Option Bytes, GPIO/AFIO/EXTI, RCC (HSI 24 MHz / PLL 48 MHz / LSI 128 kHz),
  Flash IAP (1 KiB standard + 64 B fast erase/program + WRPR), 7-channel DMA1,
  TIM1 (complementary PWM + BDTR dead-time), TIM2 (PWM/capture/quadrature encoder),
  QingKe SysTick, USART1, SPI1, I2C1, 10-bit ADC1, OPA/EXTEN, PWR/AWU, IWDG,
  and WWDG.
- **Inventories**: `coverage/riscv-instructions.json` (`qingke-v2a`, `RV32E`,
  `Xwchc`, `QingKe-PFIC`) and `coverage/ch32v003-matrix.json`.

## Verification and limitations

- **Native & WASM parity**: `tests/test_riscv.c` (C99 native) and
  `tests/ch32v003.test.cjs` (WASM + LLVM 21 `clang --target=riscv32
  -march=rv32ec_xwchc -mabi=ilp32e`) verify RV32E enforcement, all 8 Xwchc
  instructions, PFIC HPE/VTF/2-level nesting, WFI/WFE, all peripherals, Flash
  IAP aliasing, missing boot ROM handling, snapshot/restore, dynamic WCET
  profiling, and `discoverQingkeVectors` static analysis.
- **Timing, analog, and physical silicon limitations**:
  - The same-image CH32V003 bench replay measured 512 silicon versus 384
    simulated HCLK ticks for a branch loop and 768 versus 512 for a loop
    with an SRAM load. The timing model remains `datasheet-estimated`.
    The campaign also records a reset clock divider mismatch and ADC
    trigger-sequence differences.
    [CH32V003 probe qualification](https://github.com/Jozo132/cortex-probe/blob/master/evidence/ch32v003/probe-calibration.md)
  - Analog blocks (10-bit ADC SAR quantization, OPA/comparator routing) use
    idealized digital transfer models; analog nonlinearity, sample-and-hold
    impedance, and supply brown-out dynamics are not modeled.
  - WCH single-wire debug (SDI) wire-level timing is out of scope for the
    functional emulator; architectural `DMDATA0`/`DMDATA1` and debug CSRs are
    exposed for host printf/semihosting and debugger integration.
  - Independent RISC-V ISA differential conformance against Sail, Spike, or
    QEMU and full unmodified upstream vendor SDK (WCH EVT / ch32fun / Arduino
    CH32 / FreeRTOS / Zephyr) binary matrices remain open until those external
    reference tools and toolchains are provisioned in CI.

# Milestone 4 qualification — ESP32-C3 and CH32V307VCT6

## Architecture and coverage

- **ESP32-C3 (`EMU_RISCV_MODEL_ESP32C3`, `src/esp_common.h`, `src/esp32c3_device.c`, `src/esp32c3.c`)**:
  - RV32IMC + Zicsr + Zifencei + 16-region PMP + Espressif 31-line prioritized
    INTC and custom performance/GPIO CSRs (`mpcer`/`mpcmr`/`mpccr`/`mcpu_gpio_*`);
    unsupported extensions (`A`, `F`, `E`, `U`, `XW`, `Zcb`/`Zcmp`) are
    explicitly rejected and fail closed in `decode_meta`.
  - Complete memory map: 384 KiB internal ROM (`0x40000000`, explicit
    `rom_missing` fault when unloaded), shared 400 KiB IRAM (`0x4037C000`) /
    384 KiB DRAM (`0x3FC80000`) backing storage, 8 KiB RTC Fast Memory, and
    64 KiB-page Flash MMU (`0x600C5000`) backing ICache (`0x42000000`) and
    DCache (`0x3C000000`).
  - Documented peripherals: `UART0/1`, `SPI0/1/2`, `GPIO` + GPIO Matrix +
    `IO_MUX`, `RTC_CNTL`, `EFUSE`, `I2C0`, `RMT`, `LEDC`, `TIMG0/1`,
    `SYSTIMER` (16 MHz), `RNG`, `TWAI` (CAN), `GDMA` (3 ch), `APB_SARADC` +
    temp sensor, `USB_SERIAL_JTAG`, real FIPS-197 `AES-128`, real FIPS 180-4
    `SHA-256`, `RSA`/`DS`/`HMAC`, `SYSTEM`, `INTERRUPT_CORE0` (62→31 matrix),
    and reusable `esp_wifi_bt_t` virtual wireless interface (explicit
    `0x80000000` error when unattached; virtual packet RX/TX when attached).
- **CH32V307VCT6 (`EMU_RISCV_MODEL_QINGKE_V4F`, `src/ch32v307_device.c`, `src/ch32v307.c`)**:
  - QingKe V4F RV32IMACF + Zicsr + Zifencei + XW + 104-IRQ PFIC (4-bit
    priorities, 3-level HPE nesting, 4 VTF channels, 64-bit SysTick), full 32
    integer + 32 single-precision floating-point registers (`fcsr`), and
    configurable Flash/SRAM splits (256K/64K, 192K/128K, 224K/96K, 288K/32K).
  - Documented peripherals: `GPIOA..E`, `AFIO`, `EXTI`, `RCC`, `FLASH`,
    `DMA1/2` (7+11 ch), `TIM1..10`, `ADC1/2` (12-bit), `DAC` (2x 12-bit),
    `USART1..3`/`UART4..8`, `SPI1..3`, `I2C1/2`, `CAN1/2`, `ETH` (MAC+MDIO),
    `USBHD`/`OTG_FS`, `SDIO`, `DVP`, `FSMC`, `RTC`/`BKP`, IEEE `CRC-32`, `RNG`,
    `IWDG`, `WWDG`, `PWR`, `PFIC`, and `SDI`.
- **Inventories & WCET**: `coverage/riscv-instructions.json`,
  `coverage/esp32c3-matrix.json`, `coverage/ch32v307-matrix.json`,
  `discoverEsp32c3Vectors` in `scripts/wcet-engine.cjs`, and `esp32c3` /
  `ch32v307` timing models in `scripts/wcet.cjs`.

## Verification and limitations

- **Native & WASM parity**: `tests/test_riscv.c` (C99 native, 8/8 pass) and
  `tests/esp32c3.test.cjs` + `tests/ch32v307.test.cjs` (WASM + LLVM 21
  `rv32imc_zicsr_zifencei` and `rv32imacf_zicsr_zifencei_xwchc`/`ilp32f` ELF
  binaries) pass alongside full `npm test` with zero regressions across
  Cortex-M, RP2350-RV, and CH32V003.
- **Reusable Milestone 5 components**: `src/esp_common.h` (`esp_fifo_t`,
  `esp_wifi_bt_t`, FIPS-197 AES-128, FIPS 180-4 SHA-256) is structured for
  direct reuse by Milestone 5 Xtensa ESP32/ESP32-S3 device models.
- **Remaining limitations**:
  - ESP32-C3 and QingKe V4F timing models are classified `datasheet-estimated`
    pending physical silicon probe calibration.
  - Wi-Fi/BLE RF physical layer and proprietary ESP32-C3/CH32V307 mask ROM
    binaries are not bundled; missing ROMs fault explicitly and unattached
    wireless blocks report explicit error status.
  - Independent Sail/Spike/QEMU differential conformance and unmodified
    upstream ESP-IDF / WCH EVT full-SDK suites remain open until those
    external toolchains/simulators are provisioned in CI.

# Milestone 5 qualification — Xtensa Architecture, ESP8266 and ESP32

## Architecture and coverage

- **Configurable Xtensa Backend (`EMU_ARCH_XTENSA`, `src/xtensa_internal.h`, `src/cpu_xtensa.c`, `src/backend_xtensa.c`)**:
  - Single feature-gated Xtensa backend (`emu_xtensa_backend()`) supporting
    **LX106** (16 ARs, CALL0 ABI, 16-bit Density, MUL16/32, NSA, Timer, Debug)
    and **LX6** (64 physical ARs, 16-reg Windowed ABI with `CALL4/8/12`,
    `ENTRY`, `RETW`/`RETW.N`, `MOVSP`, `ROTW`, `RFWO`/`RFWU`,
    WindowOverflow/Underflow exceptions, Hardware Loops `LOOP`/`LOOPNEZ`/`LOOPGTZ`,
    `MUL32HIGH`, `DIV32`, `MAC16`, `MINMAX`, `SEXT`, `CLAMPS`, Boolean `BR`,
    IEEE-754 SoftFloat single-precision FP, atomic `S32C1I`, high-priority
    interrupts, and `VECBASE`), with model IDs ready for future LX7 (ESP32-S2/S3).
  - Single authoritative classifier (`xt_classify` / `xt_classify_full`) drives
    both execution and fail-closed `xtensa_decode_meta()` (`EMU_INSN_CLASS_COUNT`,
    `base_cycles = 0` for unrecognized or feature-disabled encodings).
- **ESP8266EX (`src/esp8266_device.h`, `src/esp8266_device.c`, `src/esp8266.c`)**:
  - LX106 at 80/160 MHz, 64 KiB IRAM (`0x40100000`), 96 KiB DRAM (`0x3FFE8000`),
    64 KiB internal ROM (`0x40000000`, explicit `rom_missing` fault when unloaded),
    configurable Flash XIP (`0x40200000`, up to 4 MiB), `DPORT`, `UART0/1`,
    `SPI0/1`, 16-pin `GPIO`/`IOMUX`, `FRC1`/`FRC2` timers + IRQs, `WDT`, `RTC` +
    768B `RTC_MEM` + `ADC`, `SLC`/`I2S`, and Wi-Fi-only virtual interface
    (`0x80000000` when detached). Absent silicon blocks (hardware PWM/I2C/BT) and
    unmapped peripheral addresses return explicit `EMU_FAULT`.
- **Original ESP32 (`src/esp32_device.h`, `src/esp32_device.c`, `src/esp32.c`)**:
  - Single/Dual-Core LX6 (`PRO_CPU` core 0 + `APP_CPU` core 1) at 80/160/240 MHz
    on the deterministic scheduler, with `DPORT_APPCPU_CTRL_A..D`, per-core
    Interrupt Matrix, `CPU_INTR_FROM_CPU_0..3` IPIs, and `S32C1I` atomic CAS.
  - 448 KiB ROM (`0x40000000`, explicit `rom_missing` fault), 328 KiB DRAM
    (`0x3FFAE000`), 192 KiB IRAM (`0x40070000`), 8 KiB RTC FAST (`0x3FF80000` /
    `0x400C0000`), 8 KiB RTC SLOW (`0x50000000`), 256-entry 64 KiB-page Flash
    MMU for DCache (`0x3F400000`) & ICache (`0x400D0000`), and optional PSRAM
    (`0x3F800000`, faults when disabled).
  - Reuses shared `src/esp_common.h` FIPS-197 AES-128 and FIPS 180-4 SHA-256;
    `UART0..2`, 40-pin `GPIO`/`IO_MUX`, `TIMG0/1` 54-bit timers + alarms,
    `SENS` ADC/DAC, `RNG`, `EFUSE`, `RTC_CNTL`, register models for
    `SPI0..3`/`I2C0..1`/`I2S0..1`/`LEDC`/`MCPWM0..1`/`RMT`/`PCNT`/`TWAI`/`SDMMC`/`EMAC`,
    and virtual Wi-Fi/BT interfaces. Unimplemented `RSA` (`0x3FF02000`) and
    absent `USB_SERIAL_JTAG` explicitly return `EMU_FAULT`.
- **Inventories & WCET**: `coverage/xtensa-instructions.json`,
  `coverage/esp8266-matrix.json`, `coverage/esp32-matrix.json`,
  `discoverXtensaVectors` in `scripts/wcet-engine.cjs`, and `esp8266` / `esp32`
  timing models + `analyzeFirmware()` dispatch in `scripts/wcet.cjs`.

## Verification and limitations

- **Native & WASM parity**: `tests/test_xtensa.c` (C99 native, LX106 CALL0/Density/feature-gating
  + LX6 Windowed ABI/Hardware Loops/SoftFloat FP/Snapshots) and `tests/esp8266.test.cjs`
  + `tests/esp32.test.cjs` (WASM ESP 0xE9 images, ROM-missing faults, dual-core
  PRO_CPU/APP_CPU execution, Flash MMU, PSRAM, AES-128, peripherals, unmapped/RSA
  faults, snapshots, and WCET `analyzeFirmware()` + `--require-calibrated` gate)
  pass alongside full `npm test` (`wasm/dist/cortex_emu.wasm`: 479 KB).
- **Remaining limitations**:
  - ESP8266 LX106 and ESP32 LX6 timing models are classified `datasheet-estimated`
    pending physical silicon probe calibration.
  - External Xtensa toolchains and reference simulators (`xtensa-lx106-elf-gcc`,
    `xtensa-esp32-elf-gcc`, `qemu-system-xtensa`) are not installed in this
    environment; differential conformance against QEMU and unmodified upstream
    ESP8266_RTOS_SDK / ESP-IDF binary suites remain open until provisioned in CI.
  - Proprietary ESP8266/ESP32 mask ROMs and Wi-Fi/BT RF/PHY layers are not
    bundled; ESP32 RSA returns explicit `EMU_FAULT`.

# Milestone 6 qualification — Emulation Completeness, WCET Qualification and Offline Verification

## Completed offline deliverables

- **Functional Espressif & Peripheral Engines**:
  - Exact big-integer RSA accelerator (`MODEXP`, `MODMULT`, `MULT` up to 4096-bit)
    in `src/esp_common.h`, wired into both **ESP32** (`0x3FF02000`) and
    **ESP32-C3** (`0x6003C000`) and verified with cryptographic RSA encrypt/decrypt
    round-trips. (ESP32-C3 Digital Signature `0x6003D000` remains explicitly
    faulted with `EMU_FAULT`.)
  - Functional **ESP32** `LEDC` PWM timers/duty, `MCPWM0/1` dead-time &
    combinational fault trip, `RMT` 8×64 RAM + TX completion, `PCNT` 8-unit
    signed pulse counter + limit wrap, `I2C0/1` FIFO loopback, **ESP8266** `WDT`
    countdown/IRQ, and deterministic **ESP32 ↔ ESP8266** virtual Wi-Fi packet
    exchange.
- **WCET Soundness & Multicore Isolation**:
  - Xtensa `LOOP`/`LOOPNEZ`/`LOOPGTZ` hardware-loop back-edges (`LEND -> LBEG`),
    conditional exits, and conditional branches ending at `LEND` are reconstructed
    in `buildStaticCfg`. Direct `WSR` writes to `LBEG`/`LEND`/`LCOUNT` fail
    closed (`dynamic-hw-loop-register`).
  - Multicore WCET profiling keys routines, loops, edges, machine decoders,
    solver caches, and vector discovery (`activeVtors`) by core ID.
  - Profiler capacity exhaustion is detected via `emu_wcet_overflow_count()` /
    `prof.overflows()` and reported in `validationErrors`.
- **Unified Coverage, Benchmarks & Compiler Differential Verification**:
  - `scripts/unified-matrix.cjs` generates and validates
    `coverage/unified-support-matrix.json` (3 architectures, 18 devices) with
    explicit provenance and external blockers.
  - `tests/conformance.test.cjs` executes real `arm-none-eabi-gcc` Cortex-M4
    firmware against native x86_64 `gcc` ground truth (alongside
    `tests/riscv-differential.test.cjs` for `clang --target=riscv32`) and fails
    explicitly when `REQUIRE_EXTERNAL_REFS=1` is set and external reference
    simulators are missing.
  - `scripts/benchmark-multiarch.cjs` measures WASM throughput across all three
    architectures (Cortex-M0+ 16.98, RP2350-RV 11.22, CH32V003 17.22, ESP32-C3
    8.21, CH32V307 10.90, ESP8266 LX106 14.32, ESP32 LX6 15.11 MCycles/s;
    `wasm/dist/cortex_emu.wasm` 490 KB).
  - All 4 native C99 test suites (`test_basic.c`, `test_machine.c`,
    `test_riscv.c`, `test_xtensa.c`) are registered in `CMakeLists.txt` / CTest
    and verified with MinGW64 `gcc -std=c99 -O2 -Wall -Wextra`.

## Explicit external blockers (not provisioned locally)

- Reference simulators `qemu-system-arm`, `qemu-system-riscv32`,
  `qemu-system-xtensa`, `spike`, and `sail_riscv_sim`.
- Xtensa cross-compilers `xtensa-lx106-elf-gcc` and `xtensa-esp32-elf-gcc`.
- Upstream vendor SDK checkouts (STM32Cube, Pico SDK, WCH EVT, ch32fun,
  ESP-IDF, ESP8266 RTOS SDK, FreeRTOS, Zephyr).
- Physical hardware silicon calibration (explicitly deferred outside Milestone 6).
