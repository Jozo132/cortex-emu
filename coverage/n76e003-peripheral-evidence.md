# N76E003AT20 peripheral comparison

The RP2350 ran the existing `n76e003-at20-gpio` fixture with GP2 on P0.5. The probe verified each new APROM test image after programming and read test results from XDATA through native OCD. Passive capture used the existing wiring and the Nu-Link was disconnected. Timing below is conditional on the tested clock, configurations, and event sequences. The prior [opcode and Timer 0/1 calibration](n76e003-timing.json) supplies the recorded WCET and annotated response-time comparison.

| Campaign | Seed | Silicon and Cortex-emu comparison |
| --- | --- | --- |
| Timer 0/1 split operation and Timer 1 gate/count | `0x760018` | All 48 gate/count cases matched. 55/64 split cases matched all recorded registers. In nine cases the standalone Timer 1 TL1 value differed by one count at SYSCLK/12. Both split Timer 0 values and overflow flags matched. |
| Timer 0/1 overflow output | `0x76000c` | RP2350 capture at 8 MHz measured 31–32 samples between transitions on GP2 and 63–64 on GP4. The model intervals are 64 and 128 SYSCLK cycles, respectively. All five setup/readback bytes matched. |
| Timer 2 compare, clear, overflow and reload | `0x2a76003` | 96/96 cases matched the reference timer count, status and terminal count. |
| Timer 3 first overflow, reload and IRQ | `0x760083` | 71/72 cases matched. All 24 reload and 24 vector cases matched across all eight dividers. One first-overflow case differed by one 12-cycle poll interval. |
| Pin interrupts and external INT0/INT1 | `0x76003b`, `0x76000b` | 100/100 flag cases and 36/36 actual ISR cases matched. All handlers stopped the SYSCLK reference timer at 20 cycles under the tested instruction sequence. |
| SPI master with idle MISO | `0x5176003` | 96/96 cases matched status and received data. Completion polling matched in 78 cases. Silicon took one additional 12-cycle poll in the other 18. Slave transfers and simultaneous traffic remain unqualified. |
| Software ADC, P0.5 and bandgap | `0x7600ac` | 72/72 comparator flags matched. P0.5 completion polling matched in 48/48 cases and the conversion value was within one code. Bandgap completion was within one 9-cycle poll in all 24 cases. Bandgap readings on this board ranged from 1492 to 1589 versus the model's nominal 1514. |
| Run-mode wake-up timer | `0x76008b` | 24/24 polled overflows and 24/24 ISR entries returned the expected flag and reload data. At dividers 1, 4, 16 and 64 the measured duration ranged from 1.50% shorter to 3.11% longer than the nominal 10 kHz model. Sleep and wake remain unqualified. |
| Asynchronous UART0 and UART1 transmit | `0x7600a5`, `0x7600b5` | 72/72 status and data records matched. Completion polling matched in 52/72 cases. Silicon minus model ranged from −72 to +9 SYSCLK cycles on the UART0 Timer 1 /12 clock and −18 to +9 cycles on the other paths. On GP14 the 8 MHz capture measured 31–32 samples per alternating UART0 bit, compared with 64 SYSCLK cycles per model bit. |
| UART transmit interrupt | `0x76007b` | 24/24 expected ISR markers, flags and data matched. ISR-measured time on silicon was 5 cycles shorter to 9 cycles longer than the model. UART receive has a native simulation test and has yet to be qualified on silicon. |
| General-purpose watchdog | `0x760053` | 24/24 flag and control records matched for polling, interrupt dispatch, and feeding at dividers 1 and 4. Silicon intervals were 2.85–4.34% longer than the nominal 10 kHz model on this fixture. Reset-mode operation and low-power timing remain unqualified. |
| I²C master on an unaddressed bus | `0x760033`, `0x7600c0` | 24/24 records matched START status, address-read or address-write NACK, and STOP completion. Poll timing matched 12/24 cases. At the two slower rates, silicon finished one 9-cycle poll earlier. Six complete frames captured on GP8/GP9 at 8 MHz had START, nine clocks, and STOP. Bit intervals were 79–80 samples with I2CLK set to 39, consistent with the model's 160 SYSCLK cycles. An injected ACK also passed the native simulation. |
| Brown-out comparator with fixed supply | `0x760043`, `0x7600b0` | At nominal 3.3 V the firmware crossed the supply by selecting thresholds above and below it. All 24 polling cases matched, including timings of 34 or 70 SYSCLK cycles with the tested instruction sequence. All 12 ISR status records matched. Silicon ISR timing ranged from four cycles earlier to five cycles later. Actual VDD ramps, detector accuracy, hysteresis and reset release are unqualified on this fixture. |

The old 72 internal Timer 0/1 cases matched again. The GP2 training and held-out campaigns retained 144/144 external-counter and capture-flag matches, 126/126 exact intervals for captured edges, and 128/128 PWM2 pairs within the existing 20-cycle limit.

Release bounds for unqualified modes and simultaneous peripheral activity remain open. The [peripheral inventory](n76e003-matrix.json) lists the exceptions and unimplemented blocks. [Nuvoton N76E003 datasheet, rev. 1.10](https://www.nuvoton.com.cn/export/resource-files/DS_N76E003_EN_Rev1.10.pdf)

## Expanded passive fixture comparison, 2026-12-24

The [Cortex-probe record](https://github.com/Jozo132/cortex-probe/blob/master/evidence/n76e003/peripheral-calibration.md) separates earlier captures from new physical runs. Native replay completed 176 images with 7,061 exact five-byte records out of 8,280. The following comparisons supersede the corresponding earlier model results. The images used for calibration are not an independent validation set.

| Capability | Silicon agreement | Scope and residuals |
| --- | --- | --- |
| Capture | 1,458/1,458 individual and 576/576 parallel | Nine mux selections, three channels and full-rate capture reload. Asynchronous input uncertainty remains open. |
| Interrupts | 1,250/1,250 four-timer combinations, 240/240 earlier dual-timer records | Includes priority and stacked PC. Timer 2 matched 64/64 isolated cases and Timer 3 matched 61/64. All 48 Timer 3 stop cases matched. |
| Concurrent peripherals | 1,709/1,792 | TCON, Timer 3 status and ADC busy transitions still differ. |
| Serial masters | 512/512 SPI bursts, 988/988 I²C divider cases | Idle MISO and address NACK only. Earlier separate SPI and I²C sets replayed at 90/96 and 24/24. |
| PWM | 160 route and configuration comparisons | Steady normalized high time differed by at most 1.071 samples at 8 MHz. All 40 pin brake FBD reads matched, versus 24/40 ADC brake reads. LOAD timing, restart and asynchronous faults remain partial. |
| ADC | All 80 status triplets and 112 external trigger timing and status checks matched | All-input software polling matched 261/288 times. Absolute voltage, comparator thresholds and bandgap readings need independent analog calibration. |
| Clock and flash | 80/80 divider and DPTR, 32/32 internal clock register records, 32/32 scratch IAP | The emulator counts SYSCLK cycles. Switch duration and worst-case programming stalls remain unqualified. |
| Wake and brownout | 24/24 wake flags and reloads, 128/128 final brownout levels | Only 105/128 BODCON0 values matched. LIRC timing, measured VDD ramps, reset and sleep remain open. |

The native suite exercises timer arbitration, stop-clock races, capture reload, ADC launch, serial completion, PWM pairing and brake, sampled brownout, clock protection and IAP snapshot restore. The WASM WCET tests cover all four timer vectors and reject fixed bounds across clock changes or APROM updates. The extended ISR workloads yielded 16 service cycles and conditional 33-cycle response estimates. The hardware reference stops before RETI and does not measure a complete response bound. See [timing evidence](n76e003-timing.json).
