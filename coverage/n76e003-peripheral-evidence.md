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

The old 72 internal Timer 0/1 cases matched again. The GP2 training and held-out campaigns retained 144/144 external-counter and capture-flag matches, 126/126 exact intervals for captured edges, and 128/128 PWM2 pairs within the existing 20-cycle limit.

Release bounds for unqualified modes and simultaneous peripheral activity remain open. The [peripheral inventory](n76e003-matrix.json) lists the exceptions and unimplemented blocks. [Nuvoton N76E003 datasheet, rev. 1.10](https://www.nuvoton.com.cn/export/resource-files/DS_N76E003_EN_Rev1.10.pdf)
