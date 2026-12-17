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
