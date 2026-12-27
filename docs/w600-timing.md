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
For the incrementing source a DMA burst advances the head locally by 15 source ticks per word with
a fitted 44-tick start offset. These reproduce the observed transition,
not independently measured bus timing. DMA completion remains synchronous.
Synthetic samples exercise the two 10-bit lanes. Other routes, analog behavior, alias rejection and ADC timing jitter
remain unqualified. The W600 WASM regression checks both DMA addressing
modes, held and frozen reads, rearm, clock progression and SRAM isolation.

## Paired DMA and partial capture

Subsequent CH340-only measurements refine the single DMA observations
above. Early freeze preserves the unwritten suffix of the previous
buffer. In three passes a 40, 568, 1092, 1618 or 2142 CPU-tick arm-to-stop
sequence last changed index 10, 273, 535, 798 or 1023, respectively.
These times include instruction overhead. Clearing each of bits 13–24
individually in the factory RX pattern gave the same live transfer plateau
and terminal word as that sweep's baseline. This does not assign meanings
to those bits or qualify other combinations.

At 2437 MHz, DMA0 copied 8192 bytes from the fixed live aperture to a
2048-byte destination ring. DMA1 wrote a repeating 64- or 128-word
pattern of HOLD (0x15ffe000) followed by ON (0x11ffe000) to 0x40000b08.
Each finite block was polled to completion. The final ring was compared
directly with the frozen aperture from that acquisition.

| DMA0 / DMA1 words per burst | CPU ticks per block | Frozen indices after last rearm |
|---|---:|---|
| 1 / 1 | 53284 | 1, 14, 27, 40, then stride 13 |
| 4 / 4 | 30747 | 7, 9, 11, 13, then groups 30 apart |
| 1 / 4 | 92888 | near 7, 29, 52, 75, with steps of 22 or 23 |

The mixed transfer writes 32768 bytes per 8192 bytes read. Tick counts
include CPU overhead. An all-ON control yielded 512 copies of word 1023.
Ending each pattern with two HOLD writes returned frozen word zero on
the final read at both periods. A 128-word single-beat pattern left
a plateau before rearm. Timing depends on CPU traffic. The model fits
these wrapped transfers, without claiming general arbitration, analog
filtering or phase continuity. Normal unwrapped one-shot DMA remains
synchronous. Wrapped word transfers and reload progress on emulator ticks.

SRAM-only tests found source wrap with control bits 1 and 2, destination
wrap with bits 3 and 4, and byte spans in the low and high halves of
WRAP_SIZE respectively. Reload alone advanced past the programmed length.
With source wrap and reload active, the source pattern failed just after
the 16-bit byte count rolled over for eight tested span/length combinations.
A long paired reload test lost the serial response. The emulator stops
source-wrapped reload at rollover instead of guessing the subsequent bus
address. IRQ timing and post-rollover behavior remain unqualified.

## Fixed-source DMA0 with the shared WLAN and APB divider

A CH340 RAM diagnostic at 2437 MHz, CPU divisor 2, started one 4096-byte
DMA0 transfer (control 0x1000c8) immediately after arming the BBP.
Each trial began with a fresh boot. The diagnostic restored the clock
before sending the live DMA words and the same frozen acquisition.
The first position and group stride refer to zero-based ADC indices.
The plateau is the first DMA index holding the final word.

| WLAN divisor | APB divisor | First | Group stride | Plateau | CPU ticks |
|---:|---:|---:|---:|---:|---:|
| 1 | 2 | 9 | 15 | 272 | 7729 |
| 2 | 4 | 5 | 12 | 340 | 12341 |
| 3 | 6 | 4 | 11 | 372 | 16953 |
| 4 | 8 | 3 | 10 | 408 | 20545 |
| 5 | 10 | 3 | 10 | 408 | 25663 |
| 6 | 12 | 3 | 10 | 408 | 30789 |
| 7 | 14 | 3 | 9 | 454 | 32345 |

Each group reads four positions at offsets 0, 2, 4 and 6. The model
clamps at index 1023. This fit applies to the fixed-source transfer
above. CPU ticks include polling and are reference observations only.
The SDK special mode sets bit 31 at 0x400014e0 and 0x40000b08. It
preserved the observed pattern at divisors 1, 2, 4 and 7. At divisors
above one the live BBP control read back zero before clock restoration.
The model retains the programmed control word. The shared clock slows
both acquisition and DMA. The observed selection skips ADC positions
and ends in a plateau, leaving filtered decimation unverified.
