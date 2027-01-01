# Cortex-emu

Cortex-emu is a portable C99 microcontroller emulator (native C library + WebAssembly build for Node.js and browsers) supporting **ARM Cortex-M**, **RISC-V (RV32)**, **Xtensa**, and **MCS-51 (1T 8051)** firmware. Load baseline and candidate binaries into separate instances with identical inputs to catch functional and timing regressions before flashing hardware.

The companion [Cortex-probe](https://github.com/Jozo132/cortex-probe) project measures physical MCUs and supplies recorded silicon fixtures for calibrating and validating these models.

## What can it catch?

In an STM32F103 DMA test (256-byte copy against a 1,000-cycle deadline, SRAM at 8 MHz), Cortex-emu predicted the deadline miss before either image ran on hardware:

| Firmware | Predicted cycles | Measured cycles | Deadline |
| --- | ---: | ---: | --- |
| Baseline: 256 byte transfers | 1,610 | 1,635 | Missed |
| Candidate: 64 word transfers | 410 | 419 | Met |

[Experiment and silicon results](https://github.com/Jozo132/cortex-probe/blob/master/docs/profile-a-downstream-prediction-20261205.md)

## Architectures, features, and limitations

| Architecture | Cores / targets | Key features | Known limitations |
| --- | --- | --- | --- |
| **ARM Cortex-M** | M0, M0+, M3, M4, M7, M33, M55, M85 (STM32C0/F1/F4/G4/H7/WB/N6, MM32F0010, RP2350A, Air105, RA8M1) | Thumb/Thumb-2 execution, NVIC, SysTick, runtime family/device profiles, optional single-precision FPU (`configureFpu`), hybrid WCET/RTA | M7 cache, TCM, double-precision FPU and M7-specific timing are unmodeled; peripheral depth varies by target (see matrix below). |
| **RISC-V (RV32)** | QingKe V2A/V4F (CH32V003, CH32V307), RV32IMC (ESP32-C3), Hazard3 (RP2350) | RV32I/M/C + vendor extensions, PFIC/PLIC interrupts, DMA/timers/serial peripherals, WCET/RTA | Compressed and concurrent CH32V003 timing remain partially calibrated; CH32V307/ESP32-C3/Hazard3 timing is datasheet-estimated. |
| **MCS-51 (1T)** | Nuvoton N76E003AT20 (255 opcodes) | Timers 0–3, input capture, 6-ch PWM + `PWMINTC`/brake, ADC + PWM/pin triggers, SPI, I²C master/slave/`I2TOC`, UART0/1 (incl. Mode 0), WKT/WDT, BOD, `CLO`/`CKEN`, IAP, Idle/PD wake, WCET/RTA | Analog voltage accuracy, bandgap settling, VDD ramps, and PVT corners are unqualified; WCET/RTA bounds assume fixed clock and annotated tasks. [N76E003 evidence](coverage/n76e003-peripheral-evidence.md) |
| **Xtensa** | LX106 (ESP8266EX), LX6 (ESP32) | Core instruction groups, timers, serial/peripheral subsets, static CFG/WCET | Partial peripheral models and datasheet-estimated timing. |

For detailed instruction auditing, runtime profiles, and WCET/RTA analysis options, see the [instruction inventory](coverage/instructions.json), [public C API](include/cortex_emu.h), [JavaScript wrapper](wasm/cortex_emu.js), and [WCET analyzer](scripts/wcet.cjs).

## Quick start

Build WASM and replay the recorded STM32C011 silicon fixtures (Node.js 22+, Clang, `wasm-ld`):

```sh
npm run build
npm run test:hardware
```

Build and test the native C library (CMake + C99 compiler):

```sh
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release --output-on-failure
```

## Device and calibration coverage

<!-- unified-support:start -->

[Unified support matrix](coverage/unified-support-matrix.json) · 5 architectures and 23 device profiles

Fractions count applicable inventory entries marked `implemented` or `verified`. Peripheral gaps count partial or unimplemented entries, including virtual interfaces with limited coverage. RISC-V CPU features count configured extensions. Xtensa CPU features count applicable instruction groups. ARMv5TE counts capability groups and package signal routes, including virtual UART links.

**Native C** and **WASM** link to offline scope. **Core cases** exercise the processor model. **Profile checks** exercise device selection and inventory. **Device cases** exercise target behavior. **Silicon agreement** links to physical observations. A dash marks an unlisted inventory or evidence link.

| Target | Architecture | Core | CPU features | Peripherals | AF routes | Peripheral gaps | Native C | WASM | Silicon agreement | Model timing |
| --- | --- | --- | ---: | ---: | ---: | ---: | --- | --- | --- | --- |
| [STM32C011F6](coverage/mcu-matrix.json) | cortex-m | M0+ | 7/7 | 20/24 | 9/19 | 4 | [Device cases](coverage/offline-test-report.md#stm32c011-native-c) | [Device cases](coverage/offline-test-report.md#stm32c011-wasm) | [Recorded cases](README.md#recorded-cortex-m-calibration) | silicon-calibrated-recorded |
| [STM32F103C8](coverage/mcu-matrix.json) | cortex-m | M3 | 6/7 | 25/30 | 20/24 | 5 | [Device cases](coverage/offline-test-report.md#stm32f103c8-native-c) | [Device cases](coverage/offline-test-report.md#stm32f103c8-wasm) | [Recorded cases](docs/stm32f103-timing.md) | silicon-calibrated-recorded |
| [STM32F401RC](coverage/mcu-matrix.json) | cortex-m | M4 | 4/7 | 5/37 | 1/14 | 32 | [Device cases](coverage/offline-test-report.md#stm32f401rc-native-c) | [Device cases](coverage/offline-test-report.md#stm32f401rc-wasm) | [Recorded cases](docs/stm32f401-timing.md) | partial-silicon-calibration |
| [MM32F0010](coverage/mcu-matrix.json) | cortex-m | M0 | 4/5 | 12/17 | 24/27 | 5 | [Device cases](coverage/offline-test-report.md#mm32f0010-native-c) | [Device cases](coverage/offline-test-report.md#mm32f0010-wasm) | [Recorded cases](README.md#recorded-cortex-m-calibration) | silicon-calibrated-recorded |
| [RP2350A](coverage/mcu-matrix.json) | cortex-m | M33 | 7/7 | 27/27 | 12/12 | 0 | [Device cases](coverage/offline-test-report.md#rp2350a-native-c) | [Device cases](coverage/offline-test-report.md#rp2350a-wasm) | [Recorded cases](README.md#recorded-cortex-m-calibration) | silicon-calibrated-recorded |
| [STM32H743VIT6](coverage/mcu-matrix.json) | cortex-m | M7 | 4/7 | 8/34 | 0/12 | 26 | [Device cases](coverage/offline-test-report.md#stm32h743vit6-native-c) | — | — | datasheet-estimated |
| [STM32H723VGT6](coverage/mcu-matrix.json) | cortex-m | M7 | 4/7 | 8/31 | 0/10 | 23 | [Device cases](coverage/offline-test-report.md#stm32h723vgt6-native-c) | — | — | datasheet-estimated |
| [STM32G431CB](coverage/mcu-matrix.json) | cortex-m | M4 | 4/6 | 7/35 | 0/12 | 28 | [Profile checks](coverage/offline-test-report.md#stm32g431cb-native-c) | — | — | datasheet-estimated |
| [STM32WB55CG](coverage/mcu-matrix.json) | cortex-m | M4 | 4/7 | 8/29 | 0/10 | 21 | [Device cases](coverage/offline-test-report.md#stm32wb55cg-native-c) | — | — | datasheet-estimated |
| [Air105 (MH1903S)](coverage/mcu-matrix.json) | cortex-m | M4 | 5/7 | 4/31 | 0/22 | 27 | [Device cases](coverage/offline-test-report.md#air105-native-c) | — | — | datasheet-estimated |
| [STM32N657X0](coverage/mcu-matrix.json) | cortex-m | M55 | 4/8 | 8/28 | 0/10 | 20 | [Device cases](coverage/offline-test-report.md#stm32n657x0-native-c) | — | — | datasheet-estimated |
| [Renesas RA8M1 (R7FA8M1AF)](coverage/mcu-matrix.json) | cortex-m | M85 | 4/9 | 4/29 | 0/11 | 25 | [Device cases](coverage/offline-test-report.md#ra8m1-native-c) | — | — | datasheet-estimated |
| [Nordic nRF52840 (QIAA)](coverage/mcu-matrix.json) | cortex-m | M4 | 6/6 | 15/18 | 12/12 | 3 | [Device cases](coverage/offline-test-report.md#nrf52840-native-c) | [Device cases](coverage/offline-test-report.md#nrf52840-wasm) | [Recorded cases](docs/nrf52840-timing.md) | partial-silicon-calibration |
| [WinnerMicro W600 (W600-PICO)](coverage/mcu-matrix.json) | cortex-m | M3 | 6/6 | 15/15 | 8/8 | 0 | [Device cases](coverage/offline-test-report.md#w600-native-c) | [Device cases](coverage/offline-test-report.md#w600-wasm) | [Recorded cases](docs/w600-timing.md) | partial-silicon-calibration |
| [Beken BL2028N](coverage/bl2028n.json) | armv5te | ARM968E-S (family reference) | [12/16 capability groups](coverage/bl2028n.json) | 10/24 · 13 partial | 4/44 | 14 | [37/40 groups](coverage/offline-test-report.md#bl2028n-native-c) | [Device cases](coverage/offline-test-report.md#bl2028n-wasm) | [Recorded cases](coverage/bl2028n-timing.json) · [30 groups](#bl2028n-checks) | partial-silicon-calibration |
| [N76E003AT20](coverage/n76e003-matrix.json) | mcs51 | 8051 (1T) | [255 opcode encodings](coverage/n76e003-matrix.json) | 10/18 · 8 partial | 52/57 | 8 | [Device cases](coverage/offline-test-report.md#n76e003-native-c) | [Device cases](coverage/offline-test-report.md#n76e003-wasm) | [Recorded cases](coverage/n76e003-peripheral-evidence.md) | partial-silicon-calibration |
| [RP2350 (Hazard3)](coverage/riscv-instructions.json) | riscv32 | Hazard3 | [18 configured extensions](coverage/riscv-instructions.json) | 27/27 | 12/12 | 0 | [Core cases](coverage/offline-test-report.md#rp2350-rv-native-c) | [Device cases](coverage/offline-test-report.md#rp2350-rv-wasm) | [Recorded cases](tests/hardware/rp2350-rv-timing-qualification.json) | silicon-calibrated-recorded |
| [WCH CH32V003](coverage/ch32v003-matrix.json) | riscv32 | QingKe V2A | [5 configured extensions](coverage/riscv-instructions.json) | 21/21 | 44/97 | 0 | [Device cases](coverage/offline-test-report.md#ch32v003-native-c) | [Device cases](coverage/offline-test-report.md#ch32v003-wasm) | [Partial comparison](https://github.com/Jozo132/cortex-probe/blob/master/evidence/ch32v003/probe-calibration.md) | partial-silicon-calibration |
| [WCH CH32V307VCT6](coverage/ch32v307-matrix.json) | riscv32 | QingKe V4F | [9 configured extensions](coverage/riscv-instructions.json) | 17/25 | — | 8 | [Device cases](coverage/offline-test-report.md#ch32v307vct6-native-c) | [Device cases](coverage/offline-test-report.md#ch32v307vct6-wasm) | — | datasheet-estimated |
| [WCH CH32V208WBU6](coverage/ch32v208-matrix.json) | riscv32 | QingKe V4C | [8 configured extensions](coverage/riscv-instructions.json) | 14/17 | 14/18 | 3 | [Device cases](coverage/offline-test-report.md#ch32v208wbu6-native-c) | [Device cases](coverage/offline-test-report.md#ch32v208wbu6-wasm) | — | partial-silicon-calibration |
| [Espressif ESP32-C3](coverage/esp32c3-matrix.json) | riscv32 | RV32IMC | [7 configured extensions](coverage/riscv-instructions.json) | 20/29 | — | 9 | [Device cases](coverage/offline-test-report.md#esp32c3-native-c) | [Device cases](coverage/offline-test-report.md#esp32c3-wasm) | — | datasheet-estimated |
| [Espressif ESP8266EX](coverage/esp8266-matrix.json) | xtensa | LX106 | [5/8 instruction groups](coverage/xtensa-instructions.json) | 4/10 | — | 6 | [Core cases](coverage/offline-test-report.md#esp8266-native-c) | [Device cases](coverage/offline-test-report.md#esp8266-wasm) | [Recorded cases](docs/esp8266-iq-estimator.md#silicon-evidence) | datasheet-estimated |
| [Espressif ESP32 (Original)](coverage/esp32-matrix.json) | xtensa | LX6 | [13/13 instruction groups](coverage/xtensa-instructions.json) | 9/11 | — | 2 | [Core cases](coverage/offline-test-report.md#esp32-native-c) | [Device cases](coverage/offline-test-report.md#esp32-wasm) | — | datasheet-estimated |

<a id="bl2028n-checks"></a>
<details>
<summary>Beken BL2028N capability checks</summary>

Each group counts once when at least one case is recorded. The native cases exercise the model. Silicon observations apply only to the listed behavior at the recorded revision. Campaigns overlap.

- GPIO and timer/PWM matched 14/14 checks at `f85bbd7`.
- Seven peripheral suites matched 38/38 checks at `a5168b8`.

| Capability | Model | Native case | Silicon observation |
| --- | --- | --- | --- |
| ARM data processing | partial | `register_shifts` | f85bbd7 Bare-metal ARM suites |
| Thumb-1 data processing | implemented | `thumb_alu` | ea1d521 Thumb-1 ITCM routines |
| Branch and exchange | implemented | `linked_exchange` | f99b54d ARM and Thumb interworking |
| Single transfers | implemented | `halfword_transfers` | f85bbd7 Bare-metal ARM/Thumb loads and stores |
| Multiple transfers | implemented | `thumb_ldm_base` | — |
| Doubleword transfers | implemented | `dsp_and_wait` | f99b54d LDRD and STRD at addresses 4 modulo 8 |
| Swap | implemented | `swap_memory` | — |
| Integer multiply | implemented | `multiply` | — |
| DSP arithmetic | implemented | `dsp_and_wait` | — |
| Leading zero count | implemented | `saved_status` | — |
| Status registers | implemented | `modern_pwm_groups` | f85bbd7 Immediate MSR |
| Exception delivery | implemented | `exceptions` | — |
| Wait for interrupt | implemented | `dsp_and_wait` | — |
| System control | partial | `irda_and_cp15` | 777ac45 MIDR and TCMTR |
| Aborts | unimplemented | — | — |
| Cache control | unimplemented | — | — |
| Clock and power | partial | `silicon_bus_halt_negative_cases` | ea1d521 Powered-down and clock-gated bus stalls |
| Interrupt controller | implemented | `seeded_pad_interrupts` | 95078a2 IRQ suite |
| GPIO | implemented | `downloader_sweep` | f85bbd7 Mux mask and GPIO readback |
| Timers | implemented | `timer_clock_profile` | f85bbd7 Timer and PWM checks |
| Calendar | implemented | `calendar_mpb_phy_xvr_blocks` | ea1d521 Reload dwell and watchdog retention |
| Watchdog | implemented | `watchdog_and_gpio_outputs` | a5168b8 Key and period readback |
| PWM | partial | `modern_pwm_groups` | 4a8f117 Independent group gates and latch requests |
| Flash | implemented | `flash_program` | 4a8f117 Protected commands and XIP stores |
| DMA | implemented | `dma_concurrent` | a5168b8 DMA suite |
| UART1 | implemented | `meter_uart` | 95078a2 UART suite |
| UART2 | implemented | `uart_routes` | 95078a2 UART suite |
| I2C1 | partial | `i2c_empty_bus` | 95078a2 I²C1 suite |
| I2C2 | partial | `irda_and_cp15` | 95078a2 Control, status and data registers |
| SPI | partial | `irda_and_cp15` | 95078a2 Configuration and idle status |
| SDIO | partial | `irda_and_cp15` | 1b60548 Reset values, command completion and status clearing |
| IrDA | partial | `irda_and_cp15` | 777ac45 Reset values and write masks |
| SARADC | partial | `adc_wakeup` | a5168b8 Mode and calibration gates |
| eFuse | partial | `startup_registers` | 777ac45 Blank read completion |
| Logic analyzer | partial | `irda_and_cp15` | 1b60548 Configuration and sample status |
| Random source | implemented | `radio_control` | a5168b8 Control mask, enable bit and 4a8f117 disabled reads |
| Wi-Fi MAC | partial | `mac_airtime` | f917534 Airtime and station slot lookup |
| BLE controller | partial | `radio_control` | f917534 Interrupt status masking |
| Radio control | partial | `calendar_mpb_phy_xvr_blocks` | ea1d521 Clock gates and register access |
| RF | unimplemented | — | — |

</details>

**WCH CH32V003 silicon comparison.** Same-image GPIO readback, software EXTI/PFIC, SRAM DMA and I²C configuration. Equivalent 32-bit SysTick kernels match 17 of 18 recorded windows. The halfword-offset Flash 0 WS load loop takes 895 vs. 897 silicon ticks. Compressed and concurrent timing remain unqualified. [Report](https://github.com/Jozo132/cortex-probe/blob/master/evidence/ch32v003/probe-calibration.md) [Timing](https://github.com/Jozo132/cortex-probe/blob/master/evidence/ch32v003/af-calibration.md)

Regenerate with `node scripts/unified-matrix.cjs --generate`.

<!-- unified-support:end -->

### Recorded Cortex-M calibration

| Target | Calibrated scope | Open limits |
| --- | --- | --- |
| **STM32C011** | CPU, exceptions, GPIO, timers, ADC, USART, CRC, EXTI, DMA; 261 silicon observations + 16 SRAM/APB timing assertions. | Flash fetch timing and general bus contention. [Fixtures](tests/hardware/README.md) |
| **STM32F103C8** | GPIO/EXTI, TIM1/TIM2 PWM & capture, USART/SPI, ADC scan, DMA; 37/43 Profile A routes matched on silicon. | Mixed contention, peripheral DMA timing, analog accuracy. [Timing](docs/stm32f103-timing.md) |
| **STM32F401** | Startup/clock registers, GPIO, TIM2, USART2 TX, CRC, DMA2 SRAM copy. | Register/mode-specific subset; USB and peripheral DMA unmodeled. [Timing](docs/stm32f401-timing.md) |
| **MM32F0010** | CPU/IRQ, SysTick, GPIO, timers, capture/break, EXTI, ADC, scratch-page flash program/erase at 8/24/48 MHz. | Untested flash modes, alternate functions, absolute timing. [Sweep](https://github.com/Jozo132/cortex-probe/blob/master/docs/mm32-sweep.md) |
| **RP2350A** | Dual-core startup, virtual USB, PIO/DMA capture/streaming, watchdog recovery for Cortex-probe firmware. | Full boot, TrustZone, partial resets, silicon timing. |

### BL2028N timer replay

Select the CUCO-Z6-N timer profile before executing code or accessing timer
registers. In WASM use `machine.setBl2028nTimerProfile('cuco-z6-n')`. In C
use `emu_bl2028n_timer_profile(machine, EMU_BL2028N_TIMERS_CUCO_Z6_N)`.
For WCET analysis set `timingModel.bl2028nTimerProfile` to `cuco-z6-n`.
The selection persists across resets and is independent of the instruction
RAM timing scenario.

The default `nominal` profile retains 26 MHz and 32 kHz timer banks with
immediate capture. The board profile uses a measured 29,012 Hz slow bank,
models the ICU clock gates and approximates capture completion after two
bank ticks. See the [clock comparison and holdout](coverage/bl2028n-timing.json).
The analyzer retains observed cycles but marks WCET and RTA unresolved when
execution accesses either timer bank. The measurements do not bound oscillator
drift or the maximum time a capture can remain busy. An unexecuted path can
still access a timer. Inspect task release assumptions separately.

## Development and validation

| Task | Command / link |
| --- | --- |
| Build WASM & run full JS/WASM test suite | `npm test` (or `npm run test:skip-build`) |
| Run native C + offline regression suite | `npm run test:native` |
| Run WCET / RTA suite | `npm run test:wcet` |
| Regenerate & check support matrices | `npm run matrix:generate && npm run test:matrix` |
| Strict formatting check (requires `clang-format` 21.1.7) | `npm run format:check` |
| Install local Git hooks | `node scripts/git-checks.cjs install` |
| Hardware fixtures & companion bench | [Hardware fixtures](tests/hardware/README.md) · [Cortex-probe](https://github.com/Jozo132/cortex-probe) |

## License

MIT. Included Berkeley SoftFloat sources carry their own [license](third_party/softfloat/COPYING.txt).
