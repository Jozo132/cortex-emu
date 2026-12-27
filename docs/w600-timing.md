# WinnerMicro W600 Silicon Timing & WCET/RTA Calibration

Recorded on live **WinnerMicro W600 (W600-PICO)** silicon (`CPUID = 0x412fc231`,
Arm Cortex-M3 r2p1, 288 KiB SRAM `0x20000000..0x20047FFF`, 1 MiB internal Puya
`P25Q80H` QSPI Flash `0x08000000..0x080FFFFF`, JEDEC `0x146085`) vs
`cortex-emu` (`CORTEX_EMU_DEVICE_W600`).

Because W600's Cortex-M3 r2p1 reports `DWT_CTRL = 0x4f000000` (`NOCYCCNT = 1`),
all cycle-accurate WCET/RTA measurements use the 24-bit CPU-clock `SysTick->VAL`
(`0xE000E018`, `CLKSOURCE = 1`) down-counter at both **40 MHz** (`CPU_DIV = 4`)
and **80 MHz** (`CPU_DIV = 2`, APB fixed at 40 MHz).

## Microarchitectural Timing Model (Cortex-M3 r2p1 on W600)

- **SRAM instruction fetch (`0x20000000`, System AHB bus)**: 3 cycles per 32-bit
  word (1.5 cycles per 16-bit Thumb instruction, 3 cycles per 32-bit Thumb-2
  instruction), `+4` cycles taken-branch refill (9 cycles per `SUBS; BNE`
  iteration).
- **Integer multiply / divide**: 1-cycle `MUL.W` (hidden behind 3-cycle SRAM
  fetch), 3-cycle `SMULL`/`UMULL`, radix-4 early-out `SDIV`/`UDIV`.
- **Memory hierarchy**:
  - `LDR` from SRAM / Boot ROM (`0x00000000`): pipelines into 3-cycle/2-instr fetch.
  - `LDR` from QSPI Flash (`0x08000000`): `+74` cycles uncached word read (~77 cyc/word).
  - `LDR` from APB MMIO (`0x40010000`): 7 cycles @ 40 MHz (1:1), 10 cycles @ 80 MHz (2:1).
  - `LDMIA` 4-word burst from SRAM: `3 + 4 = 7` cycles/instruction.
- **RTA Interrupt Latency (`NVIC_STIR` -> ISR -> Return)**: 28 cycles entry,
  50 cycles round-trip.

## Silicon vs `cortex-emu` Calibration Table (`SysTick->VAL`)

| Kernel | Clock | Live W600 silicon (cyc) | `cortex-emu` (cyc) | Error |
| --- | ---: | ---: | ---: | ---: |
| Empty `SysTick->VAL` read | 40 / 80 MHz | 1 | 1 | 0.00% |
| `ADDS` (16-bit Thumb) ×128 | 40 / 80 MHz | 195 | 195 | 0.00% |
| `ADD.W` (32-bit Thumb-2) ×128 | 40 / 80 MHz | 387 | 387 | 0.00% |
| `MUL.W` ×128 | 40 / 80 MHz | 390 | 388 | -0.51% |
| `SDIV` ×16 (`0 / 7`) | 40 / 80 MHz | 51 | 50 | -1.96% |
| `SDIV` ×16 (`7 / 7`) | 40 / 80 MHz | 83 | 82 | -1.20% |
| `SDIV` ×16 (`123456789 / 7` iter) | 40 / 80 MHz | 92 | 98 | +6.52% |
| `SDIV` ×16 (`0x7fffffff / 3` iter) | 40 / 80 MHz | 150 | 149 | -0.67% |
| `UDIV` ×16 (`0x80000001 / 3` iter) | 40 / 80 MHz | 147 | 150 | +2.04% |
| `SMULL` ×64 | 40 / 80 MHz | 198 | 196 | -1.01% |
| Branch loop (`SUBS; BNE`) ×128 | 40 / 80 MHz | 1,147 | 1,147 | 0.00% |
| `LDR` SRAM ×128 | 40 / 80 MHz | 197 | 194 | -1.52% |
| `STR` SRAM ×128 | 40 / 80 MHz | 307 | 324 | +5.54% |
| `LDR` Boot ROM (`0x00000000`) ×128 | 40 / 80 MHz | 195 | 193 | -1.03% |
| `LDR` QSPI Flash (`0x080ff000`) ×128 | 40 / 80 MHz | 9,863 | 9,857 | -0.06% |
| `LDR` APB (`GPIOA_DATA`) ×64 | 40 MHz | 452 | 449 | -0.66% |
| `LDR` APB (`GPIOA_DATA`) ×64 | 80 MHz | 646 | 641 | -0.77% |
| `LDMIA` 4-reg burst ×64 | 40 / 80 MHz | 452 | 452 | 0.00% |
| `NVIC_STIR` ISR entry latency | 40 / 80 MHz | 28 | 28 | 0.00% |
| `NVIC_STIR` ISR round-trip | 40 / 80 MHz | 50 | 50 | 0.00% |
| `TIMER0` 100 µs (40 MHz CPU) | 40 MHz | 4,029 | 4,019 | -0.25% |
| `TIMER0` 100 µs (80 MHz CPU) | 80 MHz | 8,051 | 8,029 | -0.27% |

## 2.4 GHz 802.11 b/g/n Wi-Fi MAC / BBP / RF Timing (8/8 PASS)

| Wi-Fi Radio operation | Clock | Live W600 silicon (cyc) | `cortex-emu` (cyc) | Error |
| --- | ---: | ---: | ---: | ---: |
| 2.4 GHz RF SPI write (`0x40011400`) | 40 MHz | 523 | 533 | +1.91% |
| 2.4 GHz RF SPI read (`0x40011400`) | 40 MHz | 519 | 540 | +4.05% |
| 802.11 MAC 64-bit TSF 100 µs (`0x40001498`) | 40 MHz | 3,986 | 3,990 | +0.10% |
| 802.11 TX DMA descriptor completion (`0x40001ED8`, 1M/54M) | 40 MHz | 51 / 30 | 25 / 24 | status `0x0000f000` exact |

## BBP factory receive aperture

A W600-PICO running a RAM-only Cortex-M3 diagnostic via the CH340 used
CPU divisor 2 (nominal 80 MHz), WLAN divisor 1, SysTick reload 159999
and DMA0 from 0x4001c000 to a dedicated 4 KiB aligned-word buffer.
No SWD transport, packet transmit or flash writes were used.

Write 0x01ffe000 then 0x11ffe000 to 0x40000b08. After settling, all
addresses returned a single held word. Setting bit 26 (0x15ffe000)
exposed 1024 stable 20-bit words. The held word matched offset 4092
on all 12 stop/rearm checks. Clearing bit 26 alone started a fresh
capture. In three passes, fixed-address reads at the first and last
word did not pop a FIFO. DMA from 0x20008000 remained unchanged across
all seven phases with this selector. No SRAM remap is modeled.

Immediate 4096-byte DMA0 copies, fixed source (0x1000c8) and incrementing
source (0x1000ca), showed a changing prefix before settling. Both modes
gave the following single-run measurements. Count is the last index
that differed from its predecessor. Ticks include arm, delay and polling.

| Extra delay iterations | SysTick ticks | Count |
|---:|---:|---:|
| 0 | 7734 | 270 |
| 45 | 8410 | 180 |
| 90 | 9084 | 90 |
| 135 | 9760 | 0 |

The model uses a nominal sample every 4 × WLAN divisor source ticks.
A DMA burst advances the head locally by 15 source ticks per word with
a fitted 44-tick start offset. These reproduce the observed transition,
not independently measured bus timing. DMA completion remains synchronous.
Synthetic samples exercise the two 10-bit lanes. Partial early freezes,
other routes, analog behavior, alias rejection and ADC timing jitter
remain unqualified. The W600 WASM regression checks both DMA addressing
modes, held and frozen reads, rearm, clock progression and SRAM isolation.
