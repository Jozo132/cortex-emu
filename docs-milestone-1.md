# Architecture foundation verification

## Baseline

The starting revision was `55d5196` on `master`. The existing ARM core
contains CPU registers, NVIC, peripheral state, debug and WCET state in
`struct cortex_emu`. Instruction fetch and Thumb decoding are in
`src/cortex_emu.c` and `src/cpu_thumb16.c` / `src/cpu_thumb32.c`.
Exception stacking and return are in `src/cpu_exceptions.c`.
Peripheral dispatch and timing use device-specific branches throughout
`src/periph_*.c` and the main execution loop. Legacy ELF loading requires
ARM machine ID 40. The WASM wrapper exposes the same ARM register indices.

RP2350 core 1 is a second legacy state object sharing the owner's extended
memory. The stepping loop chooses the lagging core, advances shared timers
by elapsed time, and routes FIFO interrupts and reset through the owner.
Legacy WCET instruction classification is Thumb-specific. Existing incomplete
instructions and timing limitations remain independently tracked in the CPU
coverage inventory.

## Verification

Baseline and final runs used Node 22.22.3, Clang 18 and wasm-ld.
The following commands were run from the emulator root, with CLANG and
WASM_LD set to the installed LLVM tools.

- `npm run build`
- `npm run test:skip-build`
- `npm run test:differential:skip-build`
- `npm run test:wicro-extensions:skip-build`
- `cmake -S . -B <build> -DCMAKE_BUILD_TYPE=Debug`
- `cmake --build <build> -j4` and `ctest --test-dir <build> --output-on-failure`
- `node --test tests/machine-wasm.test.cjs`
- `node scripts/benchmark.cjs --json`

The Wicro extension suite passed three tests and skipped the CMSIS test
because its external include paths were not configured. Native tests also
ran with address and undefined-behavior sanitizers. Cortex-probe passed
its host tests, macro timed SDK tests and both MM32 offline replay suites.
No physical hardware was modified.

The benchmark measures legacy WASM workloads. Throughput varies with host
load. The following measurements compare the starting revision with this
checkpoint using the same toolchain.

| Measurement | Before | After |
| --- | ---: | ---: |
| WASM bytes | 262737 | 277910 |
| Native release archive text bytes | 252093 | 280165 |
| Legacy CPU allocation bytes | 898808 | 898832 |
| Thumb-16 Mcycles/s | 70.04 | 77.43 |
| Thumb-32 DSP Mcycles/s | 102.09 | 103.27 |
| FPU Mcycles/s | 87.68 | 91.87 |
| MMIO/IRQ Mcycles/s | 84.62 | 93.41 |
| External memory Mcycles/s | 95.48 | 97.91 |

The machine-backed Cortex-M allocation uses a 112400-byte state header
plus shared mapped memory on the tested 64-bit host. Legacy instances retain
their flat memory allocation. Throughput figures are single benchmark runs
and do not establish a performance improvement.

The sanitizer run completed both tests. UBSan reported three negative
left shifts in `src/cpu_thumb16.c` at lines 356, 702 and 712. The same
reports occur on the unmodified baseline. They remain open independently
of this change. Machine-specific performance qualification and full
hardware-profile migration remain open.

## Handover

The generic machine is an additional execution path. Its mixed-backend
tests exercise the contract, while existing device profiles continue using
their established paths. Completing the milestone requires migrating shared
device ownership and the RP2350 scheduler to this boundary, qualifying
cross-core peripheral behavior, and extending neutral events into the
existing profiling pipeline. The backend integration guide describes the
current supported boundary.
