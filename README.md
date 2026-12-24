# Cortex-emu

Cortex-emu runs compiled ARM Cortex-M, RISC-V, Xtensa, and MCS-51 firmware on a development machine or in a browser. Use it to test a firmware patch before flashing a board. Load the baseline and candidate images into separate emulator instances, apply the same inputs, and compare the results your application cares about.

The emulator is a portable C99 library with a native C API and a WebAssembly build for Node.js and the browser. Device profiles supply the memory map and peripheral behavior. The companion [Cortex-probe](https://github.com/Jozo132/cortex-probe) project measures real MCUs and supplies hardware fixtures for checking those models.

The N76E003AT20 profile supports 8051 execution, on-chip memory, GPIO, and Timer 0–3. It also models pin interrupts, input capture, six PWM channels, software and triggered ADC conversions, SPI, I²C master, asynchronous UART0/UART1, run-mode wake-up and watchdog timers, sampled brown-out detection, internal clock switching and APROM programming. The WCET tool accepts APROM binaries through `--mcu n76e003` and uses annotated tasks for conditional response-time analysis. The peripheral record lists the modes compared with silicon and their observed timing differences. [N76E003AT20 peripheral evidence](coverage/n76e003-peripheral-evidence.md)

The N76E003AT20 AF inventory counts each peripheral signal and physical TSSOP-20 pad once. Remapped pins count individually. The capture entries follow the CAPCON3/CAPCON4 selection tables, where IC0 selects P1.2. The pin-description table also mentions IC0 on P1.3, which has no capture mux selection. AF status describes the emulator route. Debug transport evidence is recorded separately in Cortex-probe. [AF inventory](coverage/n76e003-matrix.json) · [Nuvoton datasheet, rev. 1.10](https://www.nuvoton.com.cn/export/resource-files/DS_N76E003_EN_Rev1.10.pdf)

## What can it catch?

Consider a firmware change that copies 256 bytes using DMA and must finish within 1,000 cycles. In an STM32F103 test, the emulator predicted that the byte-wide implementation would miss the deadline and the word-wide implementation would meet it. Both predictions were recorded before either firmware image ran on the board.

| Firmware | Predicted cycles | Measured cycles | Deadline |
| --- | ---: | ---: | --- |
| Baseline: 256 byte transfers | 1,610 | 1,635 | Missed |
| Candidate: 64 word transfers | 410 | 419 | Met |

Both versions copied the data correctly. A test that checked only the destination buffer would have missed the regression. These were synthetic firmware examples running from SRAM at 8 MHz. [Experiment, firmware conditions, and silicon results](https://github.com/Jozo132/cortex-probe/blob/5bafeba01ce921b9203fbfad412b80c0afea1d0e/docs/profile-a-downstream-prediction-20261205.md)

## Quick start: replay a hardware fixture

From the repository root, with Node.js, npm, LLVM Clang, and `wasm-ld` installed:

```sh
npm run build
npm run test:hardware
```

The build produces `wasm/dist/cortex_emu.wasm`. The replay runs four recorded STM32C011 SRAM probe images and compares **261 observations** with results captured on silicon. It also checks **16 timing assertions** against measured tolerances (including buffered APB writes). The fixtures include the probe images, so replay needs neither a connected board nor an Arm cross-compiler. [Hardware fixtures & HIL calibration guide](tests/hardware/README.md) · [Replay runner](scripts/test_hardware.js)

For a native build, use CMake and a C compiler:

```sh
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

Link the `cortex_emu` static library and include [`cortex_emu.h`](include/cortex_emu.h) to embed it in a native test runner or application.

## Running your own firmware

Choose the CPU core and device profile explicitly. The core controls instruction execution. The device profile determines what firmware sees when it accesses clocks, GPIO, timers, DMA, and other peripherals. Choose flash and SRAM sizes, addresses, and clock settings that match your target.

This Node.js example loads a raw STM32F103C8 firmware image linked at `0x08000000`, resets the machine, and runs it with a cycle budget:

```js
import { readFile } from 'node:fs/promises'
import CortexEmu from './wasm/cortex_emu.js'

const firmware = await readFile('./firmware.bin')
const emu = await new CortexEmu('./wasm/dist/cortex_emu.wasm').initialize()
const target = emu.create()

try {
    emu.configure(target, CortexEmu.CORE_M3,
        0x08000000, 64 * 1024,  // Flash base and size
        0x20000000, 20 * 1024,  // SRAM base and size
        8_000_000)              // Initial clock in Hz

    if (emu.setDevice(target, CortexEmu.DEVICE_STM32F103) !== 0 ||
        emu.loadDeviceProfile(target) !== 0) {
        throw new Error('Could not configure the STM32F103 profile')
    }

    emu.loadFirmware(target, firmware)
    emu.reset(target)
    emu.run(target, 100_000)
    console.log(`PC = 0x${emu.getReg(target, 15).toString(16)}`)
} finally {
    emu.destroy(target)
}
```

For a regression test, give the firmware an observable result: a completion word in SRAM, a transmitted byte, or a GPIO transition. Define the expected value and a completion budget before running either image. Cortex-probe includes a [baseline-versus-candidate ELF walkthrough](https://github.com/Jozo132/cortex-probe/blob/5bafeba01ce921b9203fbfad412b80c0afea1d0e/docs/characterization.md#offline-baseline-versus-candidate-elf) with a standalone CLI and CI exit codes.

## Device and calibration coverage

<!-- unified-support:start -->

[Unified support matrix](coverage/unified-support-matrix.json) · 4 architectures and 19 device profiles

Fractions count applicable inventory entries marked `implemented` or `verified`. Peripheral gaps count partial or unimplemented entries, including virtual interfaces with limited coverage. RISC-V CPU features count configured extensions. Xtensa CPU features count applicable instruction groups.

**Native C** and **WASM** link to offline scope. **Core cases** exercise the processor model. **Profile checks** exercise device selection and inventory. **Device cases** exercise target behavior. **Silicon agreement** links to physical observations. A dash marks an unlisted inventory or evidence link.

| Target | Architecture | Core | CPU features | Peripherals | AF routes | Peripheral gaps | Native C | WASM | Silicon agreement | Model timing |
| --- | --- | --- | ---: | ---: | ---: | ---: | --- | --- | --- | --- |
| [STM32C011F6](coverage/mcu-matrix.json) | cortex-m | M0+ | 7/7 | 20/24 | 9/19 | 4 | [Device cases](coverage/offline-test-report.md#stm32c011-native-c) | [Device cases](coverage/offline-test-report.md#stm32c011-wasm) | [Recorded cases](README.md#recorded-cortex-m-calibration) | silicon-calibrated-recorded |
| [STM32F103C8](coverage/mcu-matrix.json) | cortex-m | M3 | 6/7 | 18/30 | 18/24 | 12 | [Device cases](coverage/offline-test-report.md#stm32f103c8-native-c) | [Device cases](coverage/offline-test-report.md#stm32f103c8-wasm) | [Recorded cases](docs/stm32f103-timing.md) | partial-silicon-calibration |
| [STM32F401RC](coverage/mcu-matrix.json) | cortex-m | M4 | 4/7 | 5/37 | 1/14 | 32 | [Device cases](coverage/offline-test-report.md#stm32f401rc-native-c) | [Device cases](coverage/offline-test-report.md#stm32f401rc-wasm) | [Recorded cases](docs/stm32f401-timing.md) | partial-silicon-calibration |
| [MM32F0010](coverage/mcu-matrix.json) | cortex-m | M0 | 4/5 | 12/17 | 24/27 | 5 | [Device cases](coverage/offline-test-report.md#mm32f0010-native-c) | [Device cases](coverage/offline-test-report.md#mm32f0010-wasm) | [Recorded cases](README.md#recorded-cortex-m-calibration) | silicon-calibrated-recorded |
| [RP2350A](coverage/mcu-matrix.json) | cortex-m | M33 | 1/7 | 14/27 | 4/12 | 13 | [Device cases](coverage/offline-test-report.md#rp2350a-native-c) | — | — | datasheet-estimated |
| [STM32H743VIT6](coverage/mcu-matrix.json) | cortex-m | M7 | 4/7 | 8/34 | 0/12 | 26 | [Device cases](coverage/offline-test-report.md#stm32h743vit6-native-c) | — | — | datasheet-estimated |
| [STM32H723VGT6](coverage/mcu-matrix.json) | cortex-m | M7 | 4/7 | 8/31 | 0/10 | 23 | [Device cases](coverage/offline-test-report.md#stm32h723vgt6-native-c) | — | — | datasheet-estimated |
| [STM32G431CB](coverage/mcu-matrix.json) | cortex-m | M4 | 4/6 | 7/35 | 0/12 | 28 | [Profile checks](coverage/offline-test-report.md#stm32g431cb-native-c) | — | — | datasheet-estimated |
| [STM32WB55CG](coverage/mcu-matrix.json) | cortex-m | M4 | 4/7 | 8/29 | 0/10 | 21 | [Device cases](coverage/offline-test-report.md#stm32wb55cg-native-c) | — | — | datasheet-estimated |
| [Air105 (MH1903S)](coverage/mcu-matrix.json) | cortex-m | M4 | 5/7 | 4/31 | 0/22 | 27 | [Device cases](coverage/offline-test-report.md#air105-native-c) | — | — | datasheet-estimated |
| [STM32N657X0](coverage/mcu-matrix.json) | cortex-m | M55 | 4/8 | 8/28 | 0/10 | 20 | [Device cases](coverage/offline-test-report.md#stm32n657x0-native-c) | — | — | datasheet-estimated |
| [Renesas RA8M1 (R7FA8M1AF)](coverage/mcu-matrix.json) | cortex-m | M85 | 4/9 | 4/29 | 0/11 | 25 | [Device cases](coverage/offline-test-report.md#ra8m1-native-c) | — | — | datasheet-estimated |
| [N76E003AT20](coverage/n76e003-matrix.json) | mcs51 | 8051 (1T) | [255 opcode encodings](coverage/n76e003-matrix.json) | 5/18 · 13 partial | 50/57 | 13 | [Device cases](coverage/offline-test-report.md#n76e003-native-c) | [Device cases](coverage/offline-test-report.md#n76e003-wasm) | [Recorded cases](coverage/n76e003-peripheral-evidence.md) | partial-silicon-calibration |
| [RP2350 (Hazard3)](coverage/riscv-instructions.json) | riscv32 | Hazard3 | [18 configured extensions](coverage/riscv-instructions.json) | — | — | — | [Core cases](coverage/offline-test-report.md#rp2350-rv-native-c) | [Device cases](coverage/offline-test-report.md#rp2350-rv-wasm) | — | datasheet-estimated |
| [WCH CH32V003](coverage/ch32v003-matrix.json) | riscv32 | QingKe V2A | [5 configured extensions](coverage/riscv-instructions.json) | 21/21 | 44/97 | 0 | [Device cases](coverage/offline-test-report.md#ch32v003-native-c) | [Device cases](coverage/offline-test-report.md#ch32v003-wasm) | [Partial comparison](https://github.com/Jozo132/cortex-probe/blob/master/evidence/ch32v003/probe-calibration.md) | partial-silicon-calibration |
| [WCH CH32V307VCT6](coverage/ch32v307-matrix.json) | riscv32 | QingKe V4F | [9 configured extensions](coverage/riscv-instructions.json) | 15/25 | — | 10 | [Device cases](coverage/offline-test-report.md#ch32v307vct6-native-c) | [Device cases](coverage/offline-test-report.md#ch32v307vct6-wasm) | — | datasheet-estimated |
| [Espressif ESP32-C3](coverage/esp32c3-matrix.json) | riscv32 | RV32IMC | [7 configured extensions](coverage/riscv-instructions.json) | 20/29 | — | 9 | [Device cases](coverage/offline-test-report.md#esp32c3-native-c) | [Device cases](coverage/offline-test-report.md#esp32c3-wasm) | — | datasheet-estimated |
| [Espressif ESP8266EX](coverage/esp8266-matrix.json) | xtensa | LX106 | [5/8 instruction groups](coverage/xtensa-instructions.json) | 4/10 | — | 6 | [Core cases](coverage/offline-test-report.md#esp8266-native-c) | [Device cases](coverage/offline-test-report.md#esp8266-wasm) | [Recorded cases](docs/esp8266-iq-estimator.md#silicon-evidence) | datasheet-estimated |
| [Espressif ESP32 (Original)](coverage/esp32-matrix.json) | xtensa | LX6 | [13/13 instruction groups](coverage/xtensa-instructions.json) | 9/11 | — | 2 | [Core cases](coverage/offline-test-report.md#esp32-native-c) | [Device cases](coverage/offline-test-report.md#esp32-wasm) | — | datasheet-estimated |

**WCH CH32V003 silicon comparison.** Same-image GPIO readback, software EXTI/PFIC, SRAM DMA and I²C configuration. Equivalent 32-bit SysTick kernels match 17 of 18 recorded windows. The halfword-offset Flash 0 WS load loop takes 895 vs. 897 silicon ticks. Compressed and concurrent timing remain unqualified. [Report](https://github.com/Jozo132/cortex-probe/blob/master/evidence/ch32v003/probe-calibration.md) [Timing](https://github.com/Jozo132/cortex-probe/blob/master/evidence/ch32v003/af-calibration.md)

Regenerate with `node scripts/unified-matrix.cjs --generate`.

<!-- unified-support:end -->

Cortex-emu has Cortex-M0, M0+, M3, M4, M7 and M33 core selectors, plus an experimental RP2350A execution path. Support depends on the selected device and the operations the firmware uses. M7 execution is partial; cache, TCM, optional double-precision FPU and M7-specific timing are not modeled.

CPU instruction and architecture coverage is incomplete. The [machine-readable inventory](coverage/instructions.json) records the first audited encoding variants and separates implementation, conformance, differential and silicon evidence. Run `node scripts/cpu-coverage.cjs` to generate its tables. No architecture-wide percentage is available until the specification inventory is complete. The current M33 selector retains a legacy DSP-enabled default; optional feature configuration and discovery are not complete.

Generic M4, M7 and M33 instances can opt into the experimental single-precision FPU with `cortex_emu_configure_fpu` or the JavaScript wrapper's `configureFpu`, after configuration and before reset. STM32F401 M4 retains its enabled capability by default. Firmware must still grant access through CPACR. Single-precision add, subtract, multiply, divide, square root, fused and non-fused multiply-add variants, integer conversions, and 16/32-bit fixed-point conversions use deterministic software arithmetic and cumulative exception flags. Arithmetic and integer conversions support FPSCR rounding; fixed-point conversions use their instruction-defined rounding modes. Comparisons, default NaN and flush-to-zero are also modeled. This remains partial FPU support: many operations, exception handling and complete context stacking are not implemented. Native compilers and runtimes must support thread-local storage.

With that FPU enabled, immediate `VLDR` and `VSTR`, core-register pair `VMOV`, and writeback `VLDMIA`/`VSTMDB` (including stack aliases) also transfer D0-D15 as pairs of single-precision registers. These register transfers do not enable double-precision arithmetic; other multiple-transfer forms and fault behavior remain incomplete.

Hosts can enable `cortex_emu_configure_unimplemented_stop` (JavaScript: `configureUnimplementedStop`) after selecting a core and device. Unclassified Thumb-32 execution then halts outside the guest, with `getExecutionStop` and `getExecutionStopAddress` identifying the stop. This category includes both unimplemented and undecoded instructions; it does not assert that every encoding is architecturally valid. Reset after a stop, since instruction state may have changed before the fallback. The RP2350 multicore profile does not support this option. Without it, the legacy HardFault fallback remains. Recognized FPU operations with disabled or denied coprocessor access report `CORTEX_EMU_FAULT_NO_COPROCESSOR` as a guest fault.

For an offline target inventory, `node scripts/wicro-targets.cjs` reads Wicro board manifests from a neighboring `wicro` checkout and, when available, the parent project's pinned `tools/mcu_data_generated/data` catalog. Set `WICRO_DIR` or `MCU_CATALOGUE` to override those locations. Core identities missing from the catalog remain unknown. With Wicro's cached LLVM WASM toolchain and a built emulator WASM module, `node scripts/wicro-targets.cjs --build` compiles one freestanding arithmetic workload for each distinct known core and executes it on the corresponding generic emulator core when supported. Set `WICRO_LLVM` to override the cached compiler path. Results are shared by core, not individual device builds; they do not exercise board SDKs, peripheral profiles, optional-feature combinations, silicon or timing. Unavailable cores and failed builds are reported separately.

### Recorded Cortex-M calibration

| Target | What is exercised | Calibration limits |
| --- | --- | --- |
| **STM32C011** | Exact silicon observations for CPU operations, exceptions, GPIO, timers, ADC, USART, CRC, EXTI, and DMA. Timing fixtures cover selected SRAM instruction windows, APB reads, buffered APB writes, timer scaling, and SysTick. | Timing tolerances apply to the measured configurations. Flash fetch timing and general bus contention remain open. |
| **STM32F103C8** | GPIO and EXTI, timer output and input capture, selected USART and SPI routes, ADC scan, and DMA. Profile A2 adds seeded CPU, TIM1/TIM2 register, SRAM, and DMA agreement. Profile A has **37 of 43 defined routes** with matching silicon observations. | Sustained aligned TIM1/TIM2 word access from SRAM is partially calibrated. SRAM DMA timing was previously calibrated at 8 MHz. Mixed contention, peripheral DMA timing, and analog accuracy remain open. [STM32F103 timing evidence](docs/stm32f103-timing.md) |
| **STM32F401** | An experimental profile covers selected startup and clock registers, GPIO, TIM2 update interrupts, USART2 TX, CRC, and a DMA2 SRAM-copy subset. Selected CRC behavior was measured on STM32F401RC. | Coverage is register- and mode-specific. USB enumeration, general timer capture/compare, and peripheral DMA requests remain outside the modeled subset. |
| **MM32F0010** | A Cortex-M0 profile with its own memory geometry, clock selection, GPIO, timer and UART mappings, interrupt routing, and native/WASM regression tests. | Selected CPU, IRQ, SysTick, GPIO, ADC and timer behaviors match [archived SRAM probe results](https://github.com/Jozo132/cortex-probe/blob/2086704/docs/mm32-sweep.md). The inventory also records pin-level timer capture and break, EXTI, and scratch-page flash program and erase agreement. Scratch-page program and erase timing, word loads and two instruction fetch patterns are calibrated at 8, 24 and 48 MHz. Absolute timing and untested flash modes and alternate functions remain open. |
| **RP2350A** | The Cortex-probe firmware exercises dual-core startup, virtual USB enumeration, PIO/DMA capture, streaming, and modeled watchdog recovery. | The Cortex-M33 path supports the exercised firmware subset. Full power-on boot, TrustZone transitions, arbitrary partial resets, and silicon timing remain open. |
| **Generic / legacy** | A starting point for custom devices and compatibility with existing users of the original peripheral map. | Select an explicit device profile when a test depends on vendor-specific behavior. |

The **43-route count** refers to routes wired on one STM32F103 bench. The **261 observations** refer to a separate STM32C011 fixture set. For either device, use the underlying cases to decide whether your firmware’s particular mode, interrupt path, or deadline has been measured. [STM32F103 route matrix](https://github.com/Jozo132/cortex-probe/blob/5bafeba01ce921b9203fbfad412b80c0afea1d0e/host/targets/profile-a-gpio-af-matrix.json) · [STM32C011 fixtures](tests/hardware/)

## Runtime family and device profiles

A **family profile** defines peripheral address ranges and their default handlers. A **device profile** inherits those handlers and can add an instance, replace it, disable it, or override an individual operation. This lets two related devices share a timer implementation while differing in one register operation or IRQ route.

JavaScript hosts install these profiles with `loadRuntimeProfile(handle, family, device)` on a configured Generic machine. Native hosts use `cortex_emu_load_profile`. Each emulator instance has its own peripheral state. Board wiring and external stimuli belong to the test fixture.

**Behavior expressible through the runtime callbacks can change without rebuilding WASM.** The current interface supports register reads and writes, reset, clock advancement, and explicit IRQ routing. New CPU instructions or internal DMA connections require emulator support. On STM32F103, ADC1 has a registered runtime handler; several other peripheral ranges still use the built-in compatibility implementation. [Public C API](include/cortex_emu.h) · [JavaScript profile API](wasm/cortex_emu.js)

## Developing and validating changes

| Task | Entry point |
| --- | --- |
| Embed the emulator in C or C++ | [Public header](include/cortex_emu.h) |
| Use it from Node.js or a browser | [JavaScript wrapper](wasm/cortex_emu.js) |
| Inspect CPU and peripheral implementations | [Emulator source](src/) |
| Run native and WASM regression checks | `npm run test:native` |
| Build WASM and run the JavaScript regression suite | `npm test` |
| Compare packed DSP and selected floating-point operations with QEMU | `npm run test:differential` (requires QEMU system Arm and Wicro cached LLVM WASM) |
| Compile and execute DSP and hardware-FPU workloads | `npm run test:wicro-extensions` (requires Wicro cached LLVM WASM and GNU Arm objdump) |
| Replay collected STM32C011 silicon observations | `npm run test:hardware` after `npm run build` |
| Collect physical evidence or compare two firmware images | [Cortex-probe](https://github.com/Jozo132/cortex-probe) |

The differential reference images and hard-float workload are built with Wicro's LLVM WASM toolchain. With an existing emulator WASM module, use `npm run test:differential:skip-build` and `npm run test:wicro-extensions:skip-build` to avoid rebuilding it. Wicro's currently cached LLVM does not include the WebAssembly code-generation backend needed to build the emulator module itself.

For a peripheral change, keep device-specific behavior in the appropriate profile and retain a regression for existing callers. For a calibration change, preserve the physical measurements and validate the model on separate cases. Native/WASM agreement checks that the two builds behave consistently. Silicon replay checks whether that behavior matches the measured device.

## Local Git checks

With Node 22 and clang-format 21.1.7 installed, run `node scripts/git-checks.cjs install`
once in each clone, including a clone used as a submodule. Set `CLANG_FORMAT` before
setup if that formatter is not on the normal Git client's `PATH`; use an executable
path that works from any directory. Setup keeps and chains existing `commit-msg`
and `pre-push` hooks in the active hooks directory. Rerun setup after moving the
clone or changing the Node or formatter installation.

An ordinary push lists outgoing commit SHAs and scans each message and added text.
It then runs `node scripts/ci.cjs` in a clean checkout of each outgoing tip. New
refs use advertised remote refs to distinguish published history. Formatting
violations are warnings in local CI; formatter failures and other checks still
block a push. Run `npm run format:check` for a strict formatting check. GitHub
branch protection and checks are configured separately from local hooks.

## License

MIT. The included Berkeley SoftFloat sources have a separate [license](third_party/softfloat/COPYING.txt), which also applies to binary distributions.

### WCH firmware tests

Use Clang and LLD with Xwchc support (tested with LLVM 22.1.8).
Set `WCH_LLVM_BIN` to their binary directory or put the pair in
`build/llvm22/bin`. Otherwise the suites search PATH. Run
`node --test tests/ch32v003.test.cjs tests/ch32v307.test.cjs` and check
that both suites run without skips. These tests compile firmware for the
emulator. They do not measure silicon timing.

### Annotated RISC-V and Xtensa response times

Pass `tasks` in the WCET model for a fixed-priority task set. For example,
`{"tasks":[{"id":"sample","core":0,"entryPc":8,"priority":0,"periodCycles":1000}]}`
binds a task to the analyzed routine at address 8 on CPU 0. Use a numeric
entry address. Add `exception` to distinguish contexts sharing an address.
Smaller priorities run first. Supply minimum interarrival times, all
interfering tasks, and any `blockingCycles`, `jitterCycles` or
`deadlineCycles` in CPU cycles. A missing deadline defaults to the period.

Analysis uses the hybrid WCET for each matching routine. Missing or
ambiguous routines, execution faults and invalid annotations leave bounds
unresolved. Each core has its own queue. Results are conditional on the
supplied workload, priority order and timing model, including cross-core
contention. There is no automatic RTOS task discovery or migration analysis.
