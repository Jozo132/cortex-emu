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
  - QingKe V2A timing (2-stage pipeline, 0/1-WS flash, APB latency, HPE/VTF
    interrupt latency) is classified as `datasheet-estimated` until physical
    CH32V003 silicon probes (via Cortex-Probe / WCH-Link / minichlink SDI)
    calibrate exact branch, DMA contention, and wait-state cycle bounds.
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
