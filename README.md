# cortex-emu — Portable ARM Cortex-M Emulator (C/C++ / WASM)

A standalone, dependency-free C99 library that emulates ARM Cortex-M0, M0+, M3, and M4 microcontrollers. Compiled either as a native static library or as a WebAssembly module via bare-metal LLVM (clang + wasm-ld).

## Formatting

C and headers use clang-format **21.1.7**, pinned in the formatting command
and GitHub Actions workflow. The repository's `.clang-format` uses four-space
indentation, a 140-column limit and permits short functions, conditionals and
loops on one line. JavaScript is not reformatted by these commands.

Install that LLVM version, or run `python -m pip install clang-format==21.1.7`,
and put `clang-format` on PATH. With the Microsoft C/C++ extension installed,
the committed VS Code settings format C/headers on save using that executable.
They disable fallback formatting outside a configured source tree.

Run `npm run format` to format repository C/headers, or `npm run format:check`
for a read-only check. The CLI also accepts `CLANG_FORMAT` as an executable
override; configure `C_Cpp.clang_format_path` separately when using an override
in VS Code. CI checks every push and pull request without rewriting files.
No commit hook automatically rewrites or stages source.

Peripheral byte-offset selectors use the internal `emu_reg_offset_t` typedef.
Write their literal offsets and alignment masks in hexadecimal with at least
two digits, for example `reg == 0x04`, not `reg == 4` or `reg == 0x4`.
`npm run lint:registers` runs a Node.js checker using clang's typed syntax tree;
violations emit file/line warnings and fail the command. Ordinary payloads,
counters and channel-index arithmetic are not subject to this rule. The check
covers typed initializers, assignments, comparisons, switch cases and masks;
untyped integers are deliberately not inferred from their names.
Run the VS Code task `Cortex emu: Check Register Style` to populate Problems.
This is a task/test check, not a live C compiler diagnostic or an auto-fix.
`npm run test:style` runs its Node tests. Both commands also run in CI and the
normal npm test commands. Clang must be on PATH, or selected with `CLANG`.

## STM32C011 Hardware Validation

`npm run test:hardware` replays **four exact SRAM probes** against
**261 observations captured on STM32C011 silicon** (Cortex-M0+, 32 KiB flash,
6 KiB SRAM, 12 MHz). Build WASM first with `npm run build`; normal npm test
commands build and replay it automatically. Replay needs neither a connected
target nor an Arm cross-compiler. It verifies source, linker and image SHA-256
hashes, then compares every observation ID and value in order.
Source/linker text hashes normalize CRLF to LF; the captured image is hashed byte-for-byte.

The generic source, RAM linker and captured fixtures are in `tests/hardware/`.
Each fixture embeds only the independently built test image, compiler identity
and generic observations. It contains no application firmware or target identity.
`node scripts/test_hardware.js` rebuilds and runs the probe in WASM using
`ARM_GCC`/`ARM_OBJCOPY` or `arm-none-eabi-gcc` on PATH. It is not a hardware
upload command. Hardware transport and recovery backups are kept outside this
repository. Source changes require a fresh hardware capture, not regenerated
expectations from emulator output.
Text-only provenance updates may retain an existing capture only after rebuilding
and proving its image byte-identical; changed images require a new silicon run.
The core variant has 112 observations. The `PROBE_IO` build adds 69 observations
using runtime-selected GPIO pins; its recorded input words are replayed from the
I/O fixture. Hardware pin selection must be reviewed against the attached
circuit before use. The probe's debug-pin exclusion is not a board safety map.

The `PROBE_EXTENDED` build adds 64 exact CRC, EXTI and DMA observations. Two
final silicon captures were identical. It uses no external pin stimulus. The
C0 CRC model covers the measured polynomial widths, reversal modes and narrow
feeds; combinations of narrow polynomial widths with reversal are not validated.
EXTI coverage is software-triggered rising-pending and IRQ5 delivery/return, not
external GPIO edge detection, falling pending or EXTICR routing. DMA normal
completion retains EN with zero CNDTR; transfer timing/arbitration is unmeasured.

The `PROBE_ARBITRATION` build adds 16 exact observations across three competing
M2M channels, equal priorities and each channel selected as highest priority.
Each scenario performs 12,288 word transfers into a shared destination, checking
final write ordering, half/complete flags, remaining counts and bounded completion.
Two final silicon captures were identical. Startup-biased first-completion counts
are not used as calibration. C0 now grants one ready channel per modeled service
opportunity, using priority then lower channel number; blocked/completed channels
cannot starve ready ones. Synthetic checks additionally cover UART RX preemption
of memory DMA. These are selection/order checks, not measured bus-cycle cost,
CPU stalls, throughput guarantees or shared-peripheral DMAMUX request fan-out.

The separate `PROBE_TIMING` variant retains four silicon captures of 48 raw
measurements, using paired 16/64-instruction windows executed from SRAM.
`node scripts/test_hardware.js --timing` runs its 12 calibration assertions;
normal hardware replay includes them without counting them as exact observations.
The SRAM NOP/load/store deltas are 48/96/96 HCLK cycles. At PPRE divisors
1/2/4/8, APB word-read deltas are 192/288/577/1147 cycles and TIM3 NOP-window
deltas are 48/48/24/12 ticks. Alternate-clock SysTick deltas are 6-7 ticks,
confirming HCLK/8. Read acceptance allows at most one PCLK phase interval
(divider minus one HCLK cycles), timer acceptance allows one timer tick,
and SysTick uses its observed phase interval. These are bounded calibrations,
not exact raw-window replay or proof of arbitrary bus timing.

C0 CPU word reads on APB charge measured wait budgets in addition to the base
load cost: two extra HCLK cycles at divide-by-one, otherwise `3*PPRE-2`.
The model advances peripherals by that budget after the instruction; it does
not model the sampling instant inside a bus transaction. Absolute instruction
and register-sampling offsets remain diagnostic. Buffered APB write deltas
of 120/192/384/768 cycles remain recorded gaps, not passing timing assertions.
Narrow accesses, DMA arbitration, flash-fetch timing and other bus masters
have not been calibrated by this probe.

Observation IDs describe these finite checks:

| IDs | Hardware observations |
| --- | --- |
| `0x7000`-`0x7041` | 23 CRC observations: reset state, full-width independent data, 32/16/8/7-bit polynomials, reversal and byte/halfword data writes |
| `0x7100`-`0x7112` | 14 C0 EXTI software-trigger/mask/pending/clear observations, including IRQ5 handler entry and return |
| `0x7200`-`0x7228` | 27 DMA memory-to-memory observations: byte/halfword/word copies, flags, count, retained base addresses and EN retention at completion |
| `0x7300`-`0x730F` | 16 three-channel DMA contention observations: final shared-destination ordering, status, completion and remaining counts |
| `0x1000`-`0x1008` | SRAM byte/halfword access, byte reversal, multiply, signed-overflow flags and PRIMASK |
| `0x1100`-`0x110E`, `0x1120`-`0x1121` | Logical/arithmetic shifts by 0/1/7/16/31 and signed byte/halfword extension |
| `0x2000`-`0x2004`, `0x2100`-`0x2102` | RCC and read-only flash-controller snapshots |
| `0x3000`-`0x3004` | Two implemented NVIC priority bits, interrupt enable and pending set/clear |
| `0x3010`-`0x3017` | SVC and software-pended PendSV, SysTick and IRQ0 entry/return, counts and IPSR |
| `0x4000`-`0x404C` | Five groups of 13 stopped-timer observations: TIM3, TIM1, TIM14, TIM16 and TIM17 |
| `0x5000`-`0x500F` | GPIO mode/type/speed/pull, ODR replacement, pad readback, BSRR set priority, BRR, write-only reads, analog IDR and clock-gated retention |
| `0x5100`-`0x5108` | USART1 AF0 configuration, baud divider, transmit-complete clearing/completion, and TX/RX enable acknowledgements |
| `0x5200`-`0x5202`, `0x5210`-`0x5223`, `0x5230` | ADC calibration completion, ready state, two single-channel conversions, EOC/EOS, DR read-to-clear, 12-bit range predicates and disable |
| `0x5300`-`0x530A` | ADC command-write enable retention, configurable scan with 16x oversampling, repeated circular DMA, programmed-address retention, stop/disable and DMA global-flag clearing |
| `0x5400`-`0x5407` | USART FIFO idle flags, threshold IRQ assertion/deassertion, TX completion, flush and UE-protected threshold configuration |
| `0x5500`-`0x5506` | Settled timer update/UDIS/URS status, downcount UG reload, one-pulse stopping and software-update IRQ |
| `0x5600`-`0x5605` | Runtime-authorized PA2 TIM1_CH3 AF5 pad output, compare preload, polarity and idle state |

Each timer group checks ARR reset, PSC/ARR/CNT readback, software update/UIF,
UIF clearing, RCC reset propagation, 16-bit widths and APB clock gating.
Neither variant enables timer outputs. The I/O variant drives only its selected
GPIOs, configures USART1 AF0 and transmits one test byte, then samples two ADC
inputs in analog mode. It leaves tested GPIOs in analog mode. ADC observations
contain status and range predicates, not captured analog levels.
Flash ACR is masked to documented latency/prefetch/cache bits (`0x00000307`),
excluding debugger-controlled and undocumented bits; the flash control snapshot
also excludes environment-dependent lock state. No flash erase/program or
option-byte writes are performed.

These observations do **not** validate timer frequency, timer-generated IRQs,
SysTick counting, all DMA modes, UART wire-level reception/framing, analog accuracy, watchdogs,
flash programming or complete CPU/exception conformance. Software-pending a
SysTick exception does not validate its clock source. The C0 subset is measured
on STM32C011 only, not every STM32C0 device. Native/WASM parity elsewhere in the
suite is separate from this silicon-to-WASM replay. The I/O checks do not prove
all alternate functions, input pulls/open-drain networks, GPIO lock sequencing,
UART/DMA arbitration timing, all ADC scan/oversampling modes or exact conversion
timing. C0 ADC conversion and UART frame completion are now clock-derived
schedules rather than immediate register-write effects. The ADC sampling and
oversampling configuration determines its completion budget; DMA waits for
the selected ADC/UART DMAMUX request and supports circular reload. This is not
silicon-cycle certification: bus contention, oscillator settling, flash fetch
and instruction timing still require separate measured validation.

C0 USART FIFO mode has eight-entry RX/TX queues, threshold/full/empty status,
overrun reporting and level-sensitive interrupt requests. External GPIO/ADC
stimuli and already-transmitted host-observation bytes survive chip resets;
the USART registers, active transmission and hardware FIFOs reset normally.
`cortex_emu_uart_schedule_pin` also accepts C0 PB7 AF0 (pin ID `23`, port times
16 plus pin) for scheduled 8N1 receive frames, including a low-stop-bit framing
error. This is a basic digital frame model, not an analog receiver or a complete
baud-mismatch/noise/oversampling/parity model; direct RDR injection remains a
separate API. These RX scheduling tests are synthetic, not silicon wire traces.

C0 timers honor clock gates and APB timer-clock scaling, buffered PSC/ARR/CCR
updates, UDIS/URS, one-pulse stopping and downcounting. The verified TIM1_CH3 AF5
route appears on PA2 pad readback. Other alternate-function timer routes and
cycle-exact bus/write propagation are not covered. The settled hardware checks
deliberately synchronize UG propagation; they do not prove immediate write
visibility or exact PWM edge placement.

C0 exception entry and return advance peripherals using nominal stacking and
unstacking budgets. These synthetic checks do not certify tail-chaining,
late-arrival, bus-contention or flash-wait-state timing on silicon.

## MM32F0010 Profile

Configure Cortex-M0 with flash `0x08000000`/16384 bytes and SRAM
`0x20000000`/2048 bytes, then call
`cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_MM32F0010)` before loading the
image and resetting. It returns 0 on success and -1 for incompatible geometry.
The compatibility wrapper `cortex_emu_set_mm32f0010(emu, 1)` still returns
1 on success and 0 on failure. Reconfiguration clears MM32F0010 selection;
reset keeps the selected profile.
Selection preserves the shared memory buffer. Reset after changing profiles;
running CPU/peripheral state is not translated between devices.

The reset SYSCLK is 8 MHz (HSI/6). The model also implements the
48 MHz undivided HSI selection.
GPIOA/B use CRL/CRH at `0x48000000`/`0x48000400`; TIM1, TIM3 and TIM14
are at `0x40012c00`, `0x40000400` and `0x40014000`. UART1/2 use the MM32F0010
register layout, not STM32 USART registers. APB gates and IRQ numbers follow
the MM32F0010 memory and interrupt map. Old TIM2/TIM4/TIM14 addresses,
GPIOF and M0 bit-band aliases are not exposed by this profile.

MM32F0010 and C0 are paths inside the existing shared API, CPU and peripheral
functions, selected solely by `device_type`. All profiles use the same
`cortex_emu` state and memory buffer; there is no second VM, device-specific
header, forwarding source or separate device source tree. Device-specific
scheduling and IRQ behavior remain guarded within the shared functions.
MM32F0010-only extension APIs return zero/do nothing for other profiles.

Run `npm run test:native` for shared device checks and native/WASM trace parity.
The MM32F0010 tests are self-contained and use no external firmware or project files.
Flash-controller erase/program semantics remain unimplemented for MM32F0010 (ACR only);
the tests do not establish firmware-programming fidelity. Regression coverage is
finite and is not complete ISA, peripheral, or silicon-cycle certification.

## Features

- **CPU selectors**: Cortex-M0, M0+, M3, M4 (implemented ARMv6-M / ARMv7-M Thumb and Thumb-2 paths; not a complete ISA-conformance claim)
- **Interrupts**: NVIC with priority levels and preemption, SysTick, exception entry/exit
- **Peripherals**: GPIO (legacy Cortex-M0 and STM32F0/F1 layouts), TIM1/2/3/4/14/15, DMA (5 ch), UART ×2, SPI, I2C, ADC, RCC, IWDG, WWDG, EXTI, SYSCFG, CRC-32, PWR
- **Debugger**: breakpoints, watchpoints, PC/register trace, shadow stack
- **WASM-ready**: clean C99, no POSIX dependencies beyond `<stdlib.h>`/`<string.h>`

## Compatibility Contract

Core selection and device peripheral selection are independent. The default
generic profile retains the existing legacy register paths; the neutral
`CORTEX_EMU_DEVICE_LEGACY_M0` alias names that profile without implying a
specific vendor device. The dedicated MM32F0010 profile above is separate.
The existing generic and STM32F401 IDs remain 0 and 1; STM32C0 and MM32F0010
are 2 and 3; experimental STM32F103 is 4. Use `cortex_emu_set_device` (0 success, -1 failure) and
`cortex_emu_get_device`, or `setDevice`/`getDevice` and `DEVICE_*` constants
in the JavaScript wrapper. Unknown or incompatible selections leave the old
profile intact; changing devices replaces the old profile rather than combining
maps. Select a device before image loading/reset, not during firmware execution.

The experimental STM32F103 profile requires Cortex-M3 and currently models only
the measured ADC1 single-channel software-trigger/status sequence separately
from generic behavior. Other peripherals still use generic models and have not
been certified as an F103 map. Conversion timing, ADC2, scan, injected and DMA
behavior are not modeled as F103-specific features. ADC input values are supplied
by the caller; the model does not predict analog voltages.

Select the STM32C0 subset with `CORTEX_EMU_DEVICE_STM32C0`; the compatibility
wrapper `cortex_emu_set_stm32c0(emu, 1)` remains available. Do not infer a
vendor peripheral map from the CPU core alone. Real STM32C011 uses M0+; testing
the C0 flag with other core selectors checks software isolation, not the
existence or accuracy of those hardware combinations.

New device behavior must be gated by its profile, including address decoding,
reset values, IRQ routing and side effects. It must not replace a legacy map
at the same address. Shared instruction fixes must use architectural encodings
and have positive/negative core-appropriate regression checks. No application
PC address or firmware symbol may select CPU/peripheral behavior.

The compatibility gate is portable Node.js plus LLVM/GCC native tooling:

```sh
npm run test:native
```

It builds the C emulator to WASM, checks legacy RCC/ADC/UART/timer paths on all
four core selectors, exercises STM32C0 extensions, checks PRIMASK and VTOR/IRQ
behavior, and compares native/WASM cycles, PC, all 21 exposed register values,
fault counts and active exceptions after each instruction in the test sequence.
The gate also runs upstream STM32F401/FreeRTOS regressions and MM32F0010 map/vector
and native/WASM parity tests. Upstream TODO cases remain visible and are not
counted as passes. Each independent WASM sanity case resets the bump allocator;
`destroy` alone does not reclaim its storage. The native test compiles into a temporary directory and leaves no build output
in the source tree. Run the gate on Windows, Linux and macOS before claiming
cross-platform validation; one successful host run does not cover the others.
CMake also registers the native sanity test with CTest and selects MSVC or
GNU/Clang warning flags as appropriate.

This gate is a finite regression suite, not a proof of every opcode,
interrupt interleaving, peripheral mode or alternate-function combination.
Matching native/WASM traces establish implementation parity, not that both
match physical silicon. Cycle counts and peripheral timing remain models.
Other Cortex-M variants, Cortex-A/R, TrustZone and FPU/DSP completeness are not
validated by this extension. Add explicit capabilities, reference traces and
configuration-specific tests before claiming any such support.

## Directory layout

```
cortex-emu/
├── include/
│   └── cortex_emu.h          ← Public API (single header)
├── src/
│   ├── cortex_emu_internal.h ← Internal struct + helpers (not public)
│   ├── cortex_emu.c          ← Lifecycle, memory, step/run, registers
│   ├── cpu_thumb16.c         ← ARMv6-M Thumb-16 instruction decoder
│   ├── cpu_thumb32.c         ← ARMv7-M Thumb-2 (32-bit) instruction decoder
│   ├── cpu_exceptions.c      ← Exception entry/exit, NVIC priority, condition eval
│   ├── periph_dispatch.c     ← Peripheral address router (read/write)
│   ├── periph_nvic_systick.c ← NVIC + SysTick + SCB
│   ├── periph_gpio.c         ← GPIO (legacy Cortex-M0 / STM32F0/F1 layouts)
│   ├── periph_rcc.c          ← RCC with auto-ready flags
│   ├── periph_adc.c          ← ADC (legacy Cortex-M0 + STM32F103 layouts)
│   ├── periph_flash.c        ← Flash interface ACR stub
│   ├── periph_timers.c       ← TIM1/2/3/4/14/15 with edge/center modes
│   ├── periph_dma.c          ← 5-channel DMA controller
│   ├── periph_uart.c         ← UART ×2 with TX ring buffer
│   ├── periph_spi_i2c.c      ← SPI1 + I2C1
│   └── periph_misc.c         ← IWDG, WWDG, EXTI, SYSCFG, PWR, CRC-32
├── tests/
│   ├── test_basic.c          ← Native sanity test
│   └── regression.test.cjs   ← Classified WASM regression tests
└── CMakeLists.txt            ← CMake build (static lib + test executable)
```

## Building (native)

```bash
mkdir build && cd build
cmake ..
make
./cortex_emu_test      # → PASS
```

Or compile directly with GCC:

```bash
gcc -std=c99 -O2 -Wall -Iinclude -Isrc \
    src/cortex_emu.c src/cpu_thumb16.c src/cpu_thumb32.c src/cpu_exceptions.c \
    src/periph_dispatch.c src/periph_nvic_systick.c src/periph_gpio.c \
    src/periph_rcc.c src/periph_adc.c src/periph_flash.c \
    src/periph_timers.c src/periph_dma.c src/periph_uart.c \
    src/periph_spi_i2c.c src/periph_misc.c \
    tests/test_basic.c -o cortex_emu_test
```

## Building (WebAssembly — bare-metal LLVM)

The WASM target uses a self-contained LLVM toolchain (**no Emscripten**).  
Required packages: `clang` + `lld` (ships with LLVM ≥ 16).

```bash
# Cross-platform (Windows + Linux + macOS) — recommended
cd cortex-emu
npm run build                 # → wasm/dist/cortex_emu.wasm
npm test                      # build + run smoke and regression tests
npm run test:skip-build       # run tests against the existing WASM binary

# Linux/macOS shortcut (bash)
bash wasm/build.sh            # same output
```

- Compile: `clang --target=wasm32-undefined-undefined-wasm -std=c11 -nostdlib -O3 -flto`
- Link: `wasm-ld --no-entry --export-dynamic --allow-undefined --lto-O3`

No OS, no libc, no Emscripten runtime. The JS wrapper supplies the WASM imports.
Direct WASM hosts using only built-ins can supply
`{ env: { cortex_emu_custom_v1: () => 0 } }` at instantiation.

### Portability rule

Ship **one `cortex_emu.wasm`** with every supported core and built-in device.
Do not add per-core or per-chip WASM targets, feature gates, or loader paths.
Choose the core and memory map with `configure`, and the built-in peripherals
with `setDevice`, per machine at runtime. Built-in devices must work without
plugins. Test new built-in profiles against the same artifact as existing ones.

Name internal handlers and state after the hardware behavior they implement,
not the first chip that uses them. Keep device names on profile data and
selectors. Select register layouts, clock gates, pin routes, and state-machine
behavior from the runtime device profile; share handlers for shared behavior.
Keep distinct hardware semantics distinct rather than forcing them into one
state machine.

### Extended generic memory

`cortex_emu_configure_memory` (WASM: `configureMemory`) configures non-overlapping, independently bounded flash and SRAM for the Generic device. It has no implicit flash alias at address zero. Use the address-based read/write APIs and `load_flash`; the legacy raw memory view and offset constants are unchanged and do not expose the extended backing. An invalid configuration or allocation failure leaves the previous configuration intact. In WASM, initializing the module again clears the bump heap and invalidates all existing handles.

`cortex_emu_load_elf_flash` and `cortex_emu_load_uf2_flash` (WASM: `loadElfFlash` and `loadUf2Flash`) import into that checked flash backing. ELF input must be a little-endian ARM ELF32 executable with nonempty `PT_LOAD` segments in ascending, nonoverlapping physical flash order. The loader uses physical addresses, so initializers for sections that run from SRAM are staged in flash. UF2 input must be a complete flash-only image with one matching family ID and blocks in block-number and ascending flash address order. Validation failures leave flash unchanged. Both formats leave holes, SRAM, and CPU state untouched. WASM stages input in available heap space without reserving it permanently.

### RP2350A Readiness

| Capability | Status |
| --- | --- |
| 4 MiB flash and 520 KiB SRAM at Black Pill addresses | Checked Generic backing, native and WASM |
| Original Cortex-probe application ELF and UF2 | Imports validated; 56,336 flash bytes and reset vectors agree |
| 52 external interrupts | Checked Generic single-core enable, pending and priority arbitration; not ARMv8-M NVIC |
| Cortex-M33 | Startup instruction subset; unsupported faults and exceptions stop execution |
| RP2350A startup | Unmodified Cortex-probe ELF reaches `main`; the A2 core 1 ROM launches `core_worker` through SIO FIFO |
| Virtual USB and Master SDK | TinyUSB enumerates and answers INFO, capabilities and diagnostics |
| RP2350 PIO and DMA | Finite packed countdown and passive pin capture transfer RX FIFO words to SRAM |
| Asynchronous stimulus and virtual SWD | Not verified; the stimulus path requires a locked external receiver and DMA to PIO TX |
| RP2350 continuous streaming | Archived firmware reproduces its undersized reply-buffer fault; corrected firmware passes virtual USB streaming and host stalls. Physical lockup not attributed. |

The RP2350 RX DMA model and its native register tests use the public
[RP2350 datasheet](https://datasheets.raspberrypi.com/rp2350/rp2350-datasheet.pdf)
DMA, PIO and GPIO descriptions: channel aliases, `MULTI_CHAN_TRIGGER`,
`CHAIN_TO`, `RING_SIZE`, `INTR`, `CHAN_ABORT`, RX DREQ, `FLEVEL`, `IN PINS`,
pin selection, pad pulls and GPIO overrides. The GPIO model is digital; it does
not model electrical contention or arbitrary external drive.
Out-of-range DMA destinations stop the emulator at the attempted write; this
diagnostic does not model the RP2350 bus-error recovery sequence.

The archive check is specific to build `128b8bd9ebc37234b083d41e`. Run `cortex_emu_test <original.elf> <original.uf2>` from a native build to compare the preserved applications without executing either one. This is image ingestion only; the Generic core is not an RP2350 CPU or peripheral substitute.

To execute that image, build the WASM core with `npm run build`, then run:

```sh
RP2350_EXPECT_MAIN_SP=0x20082000 node scripts/run-rp2350.js "$ELF" 250000 "$ROM" "$ROM_ELF"
RP2350_USB_HOST=1 RP2350_MASTER_SDK=/path/to/cortex-probe/host/src \
    node scripts/run-rp2350.js "$ELF" 2000000 "$ROM" "$ROM_ELF"
```

Set `ELF` to the archived Cortex-probe ELF (SHA-256 `eed9dd1fdab0a02ce49384b5c7a837c5a970eede19887ce9af6c3a0ffb9c02ee`). Set `ROM` to Raspberry Pi's [A2 combined boot ROM](https://github.com/raspberrypi/pico-bootrom-rp2350/releases/tag/A2) (SHA-256 `196c503fbb17b2ad21a1f496574786af698f9376af9a5f79e5e75293c9e12191`). `ROM_ELF` is the optional `arm-bootrom.elf` symbol file. The runner uses `arm-none-eabi-nm` or `ARM_NM`.

The runner starts at the application reset vector on Secure privileged core 0, with XIP already available. With a matching `ROM_ELF`, it starts core 1 at the A2 ROM's `core1_boot_path`. The emulator schedules independent CPU states against common virtual time. The firmware and ROM perform the FIFO launch themselves; the emulator does not synthesize handshake replies. This is not a full power-on ROM boot. Boot RAM contains a deterministic virtual board ID, and the RCP uses an emulator-owned canary salt. Timer, GPIO, USB and Secure interrupt behavior are partial, and TrustZone transitions and silicon timing are not modeled.

`RP2350_EXPECT_SERVICE=1` verifies sustained TinyUSB task entry after core 1 launch. The virtual USB host enumerates through EP0 and discovers the Master CDC endpoints from the firmware descriptors. With the SDK configured, it sends real Master requests over those endpoints. `RP2350_USB_TRACE=1` logs virtual USB payloads. `RP2350_TRACE_PC=0xADDRESS,...` retains symbolized register snapshots on either core at selected PCs during USB traffic and dumps them on an emulator stop. `RP2350_TRACE_LIMIT` bounds the tail (default 32, maximum 1024).

Add `RP2350_CAPTURE_CHECK=1` to the USB host command to verify a 17-sample packed countdown at 1 MHz. Use `RP2350_STREAM_CHECK=1` with a 10,000,000-instruction budget for the first 10 kHz passive block, or `RP2350_STREAM_CHECK=stress` with a 120,000,000-instruction budget for the corrected image. The stress check spans DMA rollover, paced CDC IN, an 80 ms IN stall during a response, overflow, cancellation, restart, and a fresh INFO request. The archived image is expected to stop in `probe_put32` at `0x20082000` during its first block. These checks do not flash any hardware or establish timing parity with silicon.

On checked Generic backing, `cortex_emu_configure_irq_count` (WASM: `configureIrqCount`) opts into 1 to 64 external interrupt lines on M3/M4, or 1 to 32 on M0/M0+. Set it after `configure_memory` and before reset. This configures the modeled enable, pending and priority banks; it does not add security targeting, IRQ sources, cores or active-bank behavior. Legacy profile defaults are unchanged.

Native tests execute a synthetic Thumb image from `0x10000000` with 4 MiB flash and 520 KiB SRAM; WASM tests verify that the regions do not alias. These tests do not model RP2350A, ARMv8-M, boot ROM, or multicore execution.

### Custom devices at runtime

For a custom chip on an implemented core, configure its memory map as usual,
then register a model on an existing machine, even after WASM is instantiated:

```js
let data = 0
const status = lib.setCustomDevice(handle, {
    version: CortexEmu.CUSTOM_ABI_VERSION,
    read(address, width) { return address === 0x40008000 ? data : 0 },
    write(address, width, value) { if (address === 0x40008000) data = value },
    reset() { data = 0 },
})
if (status !== 0) throw new Error('Custom device registration failed')
lib.reset(handle)
```

Use a separate model and state per machine. `read` and `write` receive the
original address and access width in bytes for `0x40000000` through `0x5fffffff`,
including peripheral bit-band aliases. The model defines register semantics;
the core still handles normal memory and CPU system registers. Optional
`reset()` runs on full reset, and `tick(cycles)` receives emulated cycles after
execution and during sleep. A model can call `triggerIrq` for an implemented
external IRQ. Callbacks are synchronous; do not reenter execution, reset, or
device selection from a callback. Selecting a built-in or destroying the
machine detaches the model.

Native hosts can use `cortex_emu_set_custom_device` with a C callback and context.
Direct WASM hosts can dispatch `env.cortex_emu_custom_v1(handle, operation,
address, width, value)` through their own per-handle registry; operation IDs
are `CORTEX_EMU_CUSTOM_*` in the public header. The import is bound at
instantiation, but its registry can be populated or changed afterward. Weak C
symbols are resolved at link time and are not a runtime extension API. Device
headers can supply addresses and bit definitions for a model, but cannot supply
peripheral behavior or add an unimplemented CPU instruction set.

### Runtime family and device profiles

Configure the core and memory independently, then install profile data on a
Generic machine. Profiles do not describe board wiring. Both version-1 tables
can be supplied after instantiating the same WASM module:

```js
const base = 0x40008000
const family = { version: 1, instances: [{ base, size: 4, bindings: {
    read: state => state.data ?? 0,
    write: (state, offset, width, value) => { state.data = value },
    reset: state => { state.data = 0 },
} }] }
const inherited = { version: 1, instances: [] }
const readOverride = { version: 1, instances: [{ base, size: 4, bindings: {
    read: state => (state.data ?? 0) ^ 1,
} }] }
if (lib.loadRuntimeProfile(first, family, inherited) ||
    lib.loadRuntimeProfile(second, family, readOverride)) throw new Error('Invalid profile')
lib.reset(first)
lib.reset(second)
```

The instance key is its base and size. A device can name a new range or change
operations on an inherited range; other operations are inherited. Use `null`
for one disabled operation, `disabled: true` for a disabled instance, or
`replace: true` to drop all inherited bindings for that instance before
installing the supplied ones. Ranges may not overlap, and each machine supports
up to 32 instances. `profileBinding(handle, address, width, operation)` reports
`-1` for an unmapped access, `0` for a disabled or absent binding, and a positive
binding ID for an owned operation, even when a read returns zero. An unowned
peripheral read returns zero and an unowned write does nothing; neither
falls through to the legacy decoder. M3/M4 bit-band aliases use the underlying
register binding. Query the canonical address for ownership.

Host callbacks take `(state, offset, width, value, raiseIrq)`. The default state
is a new object for each machine and instance; `createState` may supply another
fresh object. Reset and tick use offset and width zero; the tick value is elapsed
core cycles. IRQ routing is explicit: `irq` is the external IRQ number or `null`;
calling `raiseIrq()` requests only the resolved line. Callbacks are synchronous
and must not reenter execution, reset, or profile configuration.

Native callers use `cortex_emu_load_profile` with two `cortex_emu_profile_t`
tables and `cortex_emu_profile_set_callback` with per-machine context. Native
bindings are indexed by `CORTEX_EMU_CUSTOM_*`, followed by
`CORTEX_EMU_PROFILE_IRQ`; `-1` inherits, `0` disables, and IRQ values encode line
plus one. WASM uses the same resolver and the existing `cortex_emu_custom_v1`
import; the v1 custom-device API and existing device IDs still work unchanged.

This version supports the Generic host-backed path and the F103 ADC1 registered
handler. `loadDeviceProfile` opts an existing F103 selection into its runtime
map. Other F103 windows used by replay explicitly forward to the compatibility
decoder; their legacy timing and shared reset/IRQ machinery are not independently
replaceable. The ADC1 handler owns MMIO and clock advancement and handles the
modeled chip and RCC reset events; new ADC trigger sources and ADC IRQ fidelity
are not part of this extension. Profiles cannot install a CPU, arbitrary new
native handlers, clock domains, DMA links, or board connections. New host-backed
behavior expressible as callbacks and bindings does not require rebuilding WASM.

### Regression classifications

`tests/regression.test.cjs` runs without connected hardware. Its `behavior`
groups specify portable CPU rules and current peripheral contracts, including
approximations and deliberate unsupported-mode failures. These expectations can
change when the intended behavior is improved, but must not contradict a
hardware-exact rule for the same setup.

The `hardware-exact` groups retain exact results observed on physical hardware.
Each group must identify the target and observation date, and its test must
include the register setup needed to reproduce the observation. The current
STM32F401RC snapshots were observed via SWD on 2 and 3 December 2026 using the Wicro
register-comparison harness. That harness compares actual hardware and emulator
operations; running these snapshot tests alone does not revalidate a device.
Add new exact assertions only after recording reproducible physical evidence,
and retain that provenance when changing them. Model timing and unmeasured
waveforms belong in behavioral tests, not in hardware-exact groups.

### JS interface (hand-written)

`wasm/cortex_emu.js` is a hand-written ES-module wrapper that works in both
**Node.js** and the **browser** (no bundler required):

```js
import CortexEmu from './wasm/cortex_emu.js'

const lib = await new CortexEmu('./wasm/dist/cortex_emu.wasm').initialize()
const h   = lib.create()
lib.configure(h, CortexEmu.CORE_M0,
              0x08000000, 32768,   // flash
              0x20000000, 2048,    // SRAM
              48000000)            // 48 MHz
lib.loadFirmware(h, firmwareBytes) // Uint8Array / Buffer
lib.reset(h)
lib.run(h, 100000)
console.log('PC =', lib.getReg(h, 15).toString(16))
lib.destroy(h)
```

The JS wrapper exposes the full `cortex_emu.h` API as methods of the `CortexEmu`
class.  WASM linear memory is accessible via `lib.memory` (`Uint8Array`) and
`lib.view` (`DataView`) for direct inspection.

The default device includes a legacy Cortex-M0 peripheral model developed from
an unidentified target. It returns `0xCC4350D1` at `0x40013400`; this is an
emulated register value, not a verified manufacturer or chip identity. The
default also combines parts of other peripheral layouts, so it is not a generic
model of every Cortex-M0 microcontroller.

### Experimental STM32F401

Select `CORTEX_EMU_DEVICE_STM32F401` with `cortex_emu_set_device` before
reset, or `lib.setDevice(h, CortexEmu.DEVICE_STM32F401)` in JavaScript. The
default device retains the existing peripheral model. The F401 model currently
implements GPIOA/B/C register storage, push-pull outputs, selected RCC startup
and clock-enable bits, the initial power scaling state, flash cache and latency
control, and selected OTG FS registers including PHY power and core reset.
F401 TIM2 implements the clock-gated up-counter and update-interrupt subset
(PSC, ARR, CNT, CEN, EGR.UG, SR.UIF and DIER.UIE), with approximate clock
timing. It also reproduces default compare-status flags on transitions to zero;
configuring capture/compare channels is not supported. Other F401 timer modes,
timer-triggered DMA and timers are not implemented.
Timer and UART access and ticking select per-instance target bindings; the
existing generic timer state machine and UART register layout remain intact.
Profiles describe only the devices and clock domains actually implemented.
It also models transmit-only USART2 on PA2 (AF7), with the F4 SR/DR layout,
8N1, a holding register, and approximate baud/APB1 prescaler timing. Read
completed bytes from UART index 1 using `cortex_emu_uart_read_tx` and
`cortex_emu_uart_tx_pending` (or `lib.uartReadTx` and `lib.uartTxPending`).
The 16-byte capture buffer must be drained during execution; overflow halts at
the USART data register. This is byte-level capture, not an electrical waveform;
RX, UART interrupts, DMA, other TX pins and other frame formats are unsupported.
PLL lock, system-clock switching and USB core reset complete immediately, not
with hardware-accurate timing. Selected HSI PLL configurations within the modeled
divider and frequency limits are supported; HSE and other clock sources are not.
The F401 flash controller supports only the lock and key sequence; programming,
erasure, option bytes and RDP are not modeled. RCC_CR omits device-specific HSI
calibration and flash timing is not modeled. USB bus events and status, interrupts, endpoints, FIFOs, packets,
enumeration and CDC transfers are not implemented. Unsupported registers,
configuration bits, and subword peripheral accesses other than the FLASH_ACR
byte write and SPI1 data-register byte accesses halt execution; inspect the address with
`cortex_emu_get_unhandled_peripheral` or `lib.getUnhandledPeripheral(h)`.
Clock-disabled reads, GPIO lock, other alternate functions, external electrical
behavior, USB clock-disabled reads, peripherals, oscillators and timing are not validated. Do not use
this model for WCET estimates or as evidence that firmware works on hardware.

F401 CRC supports 32-bit data feeds with the fixed CRC-32 polynomial, the
8-bit independent-data register and accumulator reset. Reset state, independent
data, two accumulated words and clock-gate behavior were observed on
STM32F401RC over SWD on 3 December 2026. Subword accesses, other CRC registers
and CRC timing are unsupported.

The shared interrupt model supports 32 external IRQs. SysTick has independent
pending state and competes with enabled external IRQs by priority. Priority
grouping, BASEPRI masking, tail-chaining and precise exception timing are not
fully modeled. Cross-core synthetic tests exercise M0, M0+, M3 and M4; passing
them does not establish hardware equivalence for every device or interrupt.
F401 DMA2 stream 0 supports non-overlapping, aligned SRAM-to-SRAM copies with
matching byte, halfword or word widths, incrementing addresses and FIFO mode,
with half and completion flags.
It advances once per CPU step, not at hardware bus timing. Other streams, mixed widths,
peripheral requests, interrupts, overlapping copies and DMA errors are not
implemented. Register and data comparisons cover lengths 1, 2, 3, 4, 5 and
16 for words and odd counts for byte and halfword transfers; repeated firmware
also exercises DMA while TIM2 interrupts are active.
F401 SPI1 supports software-selected 8-bit master transfers only while its SPI
pins are not in alternate-function mode; received bytes are zero. Transfer timing
is approximate. The shared firmware repeats 32 such transfers while TIM2
interrupts run. Pin-level SPI, overrun, interrupts and DMA are unsupported.
F401 I2C and watchdog registers are unsupported. The F401 Cortex-M4 profile
supports CPACR-controlled single-precision immediate and core-register moves,
and exact add, subtract, multiply and divide on normal finite operands. Add and
subtract additionally restrict the operand exponent difference to 20. Unsupported
numeric cases take a diagnostic modeled HardFault, not the hardware IEEE result.
FPSCR, rounding modes, floating-point exception flags, precise NOCP fault status,
FP exception frames and lazy stacking are not implemented. Direct register probes
compare selected exact arithmetic vectors with hardware. The shared firmware also
executes 128 additions in thread mode while TIM2 interrupts continue, without
floating-point instructions in the interrupt handler. This does not establish FP
interrupt-context or timing parity. Precise bus-fault behavior for invalid memory
accesses is not implemented. Out-of-range F401 SRAM accesses and writes to F401
flash stop with the offending address rather than silently succeeding. Full fault
and FPU parity remain TODO.
Eight consecutive SRAM NOPs matched eight hardware cycles. Further F401RC
hardware probes found mismatches in SRAM and peripheral accesses, instruction
fetch and aligned versus halfword-offset loops, interrupt entry and DMA timing.
The Wicro integration tests also compare the real Arduino `micros()` function
against DWT for selected instructions, IRQs and TIM2, USART2, SPI1 and DMA2
operations; short measurements include clock-call overhead and UART results
vary by run. These snapshots are not general timing or WCET validation.

## Quick start

```c
#include "cortex_emu.h"

cortex_emu_t *emu = cortex_emu_create();

// Configure the legacy Cortex-M0 model (32 KB flash, 2 KB SRAM, 48 MHz)
cortex_emu_configure(emu, CORTEX_EMU_CORE_M0,
                     0x08000000, 32768,
                     0x20000000, 2048,
                     48000000);

// Load firmware (word by word)
for (uint32_t i = 0; i + 3 < fw_size; i += 4)
    cortex_emu_load_flash(emu, i, *(uint32_t *)(fw_bytes + i));

// Reset (loads SP/PC from vector table)
cortex_emu_reset(emu);

// Run 100 000 cycles
cortex_emu_run(emu, 100000);

// Inspect state
printf("PC=0x%08X  faults=%u\n",
       cortex_emu_get_reg(emu, 15),
       cortex_emu_get_fault_count(emu));

// Set GPIO input (e.g. hall sensor)
cortex_emu_set_gpio_input(emu, 0 /*GPIOA*/, 1 << 3);

// Inject an ADC value
cortex_emu_set_adc_channel_value(emu, 1, 2048);

cortex_emu_destroy(emu);
```

## API overview

See `include/cortex_emu.h` for the full documented API. Key functions:

| Function | Description |
|---|---|
| `cortex_emu_create()` | Allocate emulator instance |
| `cortex_emu_configure(emu, core, ...)` | Set core type, memory map, clock |
| `cortex_emu_load_flash(emu, offset, word)` | Write 32-bit word to flash region |
| `cortex_emu_reset(emu)` | Reset CPU, load SP/PC from vector table |
| `cortex_emu_step(emu)` | Execute one instruction, return cycle count |
| `cortex_emu_run(emu, max_cycles)` | Execute up to N cycles |
| `cortex_emu_get_reg(emu, idx)` | Read register (0-15=R0-R15, 16=xPSR, ...) |
| `cortex_emu_set_gpio_input(emu, port, val)` | Drive GPIO input pins |
| `cortex_emu_get_gpio_output(emu, port)` | Read GPIO output state |
| `cortex_emu_set_adc_channel_value(emu, ch, val)` | Set per-channel ADC value |
| `cortex_emu_add_breakpoint(emu, addr)` | Set a code breakpoint |
| `cortex_emu_get_fault_count(emu)` | Number of hard faults |

## License

MIT
