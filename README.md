# cortex-emu — Portable ARM Cortex-M Emulator (C/C++ / WASM)

A standalone, dependency-free C99 library that emulates ARM Cortex-M0, M0+, M3, and M4 microcontrollers. Compiled either as a native static library or as a WebAssembly module via bare-metal LLVM (clang + wasm-ld).

## Features

- **CPU cores**: Cortex-M0, M0+, M3, M4 (full ARMv6-M / ARMv7-M Thumb + Thumb-2 ISA)
- **Interrupts**: NVIC with priority levels and preemption, SysTick, exception entry/exit
- **Peripherals**: GPIO (legacy Cortex-M0 and STM32F0/F1 layouts), TIM1/2/3/4/14/15, DMA (5 ch), UART ×2, SPI, I2C, ADC, RCC, IWDG, WWDG, EXTI, SYSCFG, CRC-32, PWR
- **Debugger**: breakpoints, watchpoints, PC/register trace, shadow stack
- **WASM-ready**: clean C99, no POSIX dependencies beyond `<stdlib.h>`/`<string.h>`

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
