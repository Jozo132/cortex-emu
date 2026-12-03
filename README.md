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
are 2 and 3. Use `cortex_emu_set_device` (0 success, -1 failure) and
`cortex_emu_get_device`, or `setDevice`/`getDevice` and `DEVICE_*` constants
in the JavaScript wrapper. Unknown or incompatible selections leave the old
profile intact; changing devices replaces the old profile rather than combining
maps. Select a device before image loading/reset, not during firmware execution.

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
npm run build                 # → wasm/dist/cortex_emu.wasm (~58 KB)
npm test                      # build + run smoke and regression tests
npm run test:skip-build       # run tests against the existing WASM binary

# Linux/macOS shortcut (bash)
bash wasm/build.sh            # same output
```

Compile command: `clang++ --target=wasm32-undefined-undefined-wasm -std=c++11 -nostdlib -O3 -flto`  
Link command: `wasm-ld --no-entry --export-dynamic --allow-undefined --lto-O3`

No OS, no libc, no Emscripten runtime — the resulting `.wasm` loads in any
WebAssembly host.

### Regression classifications

`tests/regression.test.cjs` runs without connected hardware. Its `behavior`
groups specify portable CPU rules and current peripheral contracts, including
approximations and deliberate unsupported-mode failures. These expectations can
change when the intended behavior is improved, but must not contradict a
hardware-exact rule for the same setup.

The `hardware-exact` groups retain exact results observed on physical hardware.
Each group must identify the target and observation date, and its test must
include the register setup needed to reproduce the observation. The current
STM32F401RC snapshots were observed via SWD on 2 December 2026 using the Wicro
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
