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
