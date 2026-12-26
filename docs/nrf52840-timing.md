# Nordic nRF52840 (QIAA) timing and silicon qualification scope

Recorded 2026-12-26 against live Nordic nRF52840 QIAA Rev 2 silicon
(`CPUID = 0x410fc241`, `FICR.INFO.PART = 0x52840`, `VARIANT = 0x41414430`,
`PACKAGE = 0x2004`, `RAM = 256 KiB`, `FLASH = 1024 KiB`, `Vdd = 3.3 V`)
using RP2350A Blackpill SWD + 1 MHz PIO capture + receiver-policy guarded HIL.
Run `node --test tests/nrf52840.test.cjs` after `npm run build`.

## Direct `DWT->CYCCNT` benchmarks (64 MHz HFCLK, SRAM `0x20000000`)

The same ARMv7E-M binary (`suite_cpu_periph.bin`, 16/16 suites passing) ran
uninterrupted from SRAM to `BKPT #0` on both live silicon and `cortex-emu`
(`CORTEX_EMU_DEVICE_NRF52840 = 14`).

| Kernel | Live silicon | `cortex-emu` | Error |
| --- | ---: | ---: | ---: |
| Empty `DWT->CYCCNT` read | 1 | 1 | 0.00% |
| `ADD.W ×128` | 258 | 258 | 0.00% |
| `MUL.W ×128` | 257 | 258 | +0.39% |
| `SDIV ×16` (`123456789/7` iter) | 93 | 91 | -2.15% |
| `VMUL.F32 ×128` | 257 | 256 | -0.39% |
| `VSQRT.F32 ×16` | 229 | 226 | -1.31% |
| Branch loop (`SUBS`/`BNE`) ×128 | 766 | 766 | 0.00% |
| `LDR` SRAM ×128 | 1024 | 1023 | -0.10% |
| `LDR` Flash ×128 | 1024 | 1021 | -0.29% |

## Bus-region and instruction micro-benchmarks (64 MHz HFCLK)

SRAM at `0x20000000` sits on the Cortex-M4 System AHB bus (2-cycle 32-bit
instruction fetch floor and +2-cycle taken-branch refill). Code RAM
(`0x00800000`) and Flash (`0x00000000`, `ICACHECNF = 1`) execute on the ICode
bus at 0 wait states; Flash with `ICACHECNF = 0` fetches 32-bit sequential
instructions at 1.5 cycles/instruction.

| Kernel / Region | Live silicon | `cortex-emu` | Error |
| --- | ---: | ---: | ---: |
| SRAM (`0x20000000`) `ADDS` 16-bit ×128 | 130 | 129 | -0.77% |
| SRAM (`0x20000000`) `ADD.W` 32-bit ×128 | 257 | 257 | 0.00% |
| SRAM (`0x20000000`) Branch ×128 | 765 | 765 | 0.00% |
| Code RAM (`0x00800000`) `ADD.W` 32-bit ×128 | 131 | 129 | -1.53% |
| Code RAM (`0x00800000`) Branch ×128 | 385 | 384 | -0.26% |
| Flash (`0x00080000`, `ICACHE=0`) `ADDS` 16-bit ×128 | 130 | 129 | -0.77% |
| Flash (`0x00080000`, `ICACHE=0`) `ADD.W` 32-bit ×128 | 195 | 193 | -1.03% |
| Flash (`0x00080000`, `ICACHE=0`) Branch ×128 | 385 | 384 | -0.26% |
| Flash (`0x00080000`, `ICACHE=1`) `ADD.W` 32-bit ×128 | 131 | 129 | -1.53% |
| Flash (`0x00080000`, `ICACHE=1`) Branch ×128 | 385 | 384 | -0.26% |
| `VDIV.F32 ×16` | 228 | 225 | -1.32% |
| `SDIV ×16` (`0x7fffffff/3` iter) | 147 | 150 | +2.04% |
| `SDIV ×16` (`7/7` fixed) | 82 | 81 | -1.22% |
| `SDIV ×16` (`0/7` fixed) | 34 | 33 | -2.94% |

## 2.4 GHz Multiprotocol `RADIO` timing (64 MHz HFCLK, 9/9 PASS)

The same `suite_radio.bin` image passed 9/9 suites on both live nRF52840 QIAA
Rev 2 silicon (`-40 dBm` bench TX) and `cortex-emu`, covering all 7 PHYs,
`SHORTS`, `BCC`, `ED`, `CCA`, `RSSI`, `PPI`, `IRQ #1`, `TXPOWER`, and `DAB/DAP`.

| RADIO operation | Live silicon (cyc) | `cortex-emu` (cyc) | Error |
| --- | ---: | ---: | ---: |
| TX ramp-up default (`MODECNF0.RU=0`, 130 µs) | 8,324 | 8,329 | +0.06% |
| TX ramp-up fast (`MODECNF0.RU=1`, 41 µs) | 2,624 | 2,641 | +0.65% |
| RX ramp-up default (`MODECNF0.RU=0`, 125 µs) | 8,002 | 8,015 | +0.16% |
| RX ramp-up fast (`MODECNF0.RU=1`, 41 µs) | 2,624 | 2,644 | +0.76% |
| BLE 1M air time (20 B payload + 3 B CRC) | 15,306 | 15,379 | +0.48% |
| BLE 2M air time (20 B payload + 3 B CRC) | 7,946 | 7,954 | +0.10% |
| BLE LR 125 kbps air time (20 B payload, S=8) | 127,818 | 128,023 | +0.16% |
| BLE LR 500 kbps air time (20 B payload, S=2) | 51,018 | 51,028 | +0.02% |
| Nordic 1M air time (16 B payload + disable) | 13,228 | 13,177 | -0.39% |
| Nordic 2M air time (16 B payload + disable) | 6,690 | 6,782 | +1.38% |
| `BCC = 32` (`EVENTS_BCMATCH` @ 1M) | 5,074 | 5,117 | +0.85% |
| IEEE 802.15.4 250 kbps TX air time (16 B PSDU) | 45,214 | 45,050 | -0.36% |
| IEEE 802.15.4 Energy Detection (`EDCNT=1`, 256 µs) | 16,446 | 16,397 | -0.30% |
| IEEE 802.15.4 CCA (8 symbols, 128 µs, `CCAIDLE`) | 8,284 | 8,218 | -0.80% |

## Peripheral, physical AF capture, and active HIL scope

- **Same-image differential replay (16/16 CPU/periph + 9/9 RADIO PASS)**: `FICR`/`UICR`, ARMv7E-M DSP + `LDREX`/`STREX`, FPv4-SP FPU, `SVC`/`SysTick`/`NVIC STIR`, `CLOCK` HFXO 32 MHz + LFCLK, `GPIO` P0/P1, `TIMER0–4` + `GPIOTE` + 20-ch `PPI`, `RTC0–2`, `TEMP`, `RNG`, `ECB` NIST FIPS-197 AES-128 (`3925841d 02dc09fb dc118597 196a0b32`), `SAADC` calibration + `VDD`/`VDDHDIV5`, `PWM0–3`, `UARTE0–1`, `SPIM0–3`, `NVMC` page erase/write/readback (`0x52840ace`), `RADIO` (all 7 PHYs, `BCC`, `ED`, `CCA`, `RSSI`, `PPI`, `IRQ #1`, 24-bit CRC, `DAB`/`DAP`, virtual-air RX injection).
- **1 MHz PIO captures (6/6 PASS)**: 8-pin GPIO walk-1 (`2020.5 µs`), 4-ch `PWM0` @ 1 kHz (`999.86 µs`, `24.99%/49.99%/75.01%/9.99%`), zero-CPU `GPIOTE+PPI` @ 2 kHz (`500.00 µs / 50.00%`), `UARTE0` TX on `P0.31` (27/27 B), `UARTE1` TX on `P1.11` (27/27 B), `SPIM0` 250 kHz (`P1.15/13/11`).
- **Active HIL inputs (5/6 PASS)**: `GPIO` all 8 pins, `GPIOTE+PPI→TIMER1` (19/19 pulses), `UARTE0` RX @ 115200 (11/11 B exact), `SAADC` external `AIN0/5/7`, `COMP` `AIN0` (`UP=4`, `DOWN=5`).
- **Remaining open limits**: `QDEC` quadrature ACC sampling, two-board over-the-air RF packet exchange, `USBD` endpoint transactions, and full EasyDMA bus-contention timing remain open.
