# STM32F401RC timing scope

[Wicro measurements](https://github.com/Jozo132/wicro/blob/9b08f260a99e85d2b51379e0d92594430890788a/docs/emulator-hardware-testing.md)
and [probe assertions](https://github.com/Jozo132/wicro/blob/9b08f260a99e85d2b51379e0d92594430890788a/tests/cortex-emu.test.js)
record the December 2 SWD campaign. The retained evidence is a summary and
executable expectations. Raw samples, absolute clock uncertainty, counter
overflow diagnostics and a held-out board are unavailable. Run
`node tests/regression.test.cjs` after `npm run build`.

## Direct SRAM windows

The HSI model selects the 16 MHz configuration with default RCC dividers.
The board ran uninterrupted from SRAM to a breakpoint, using DWT cycles.
The following totals agree with replay. The load, store and ALU windows
had ten repetitions each. The loop and IRQ probes had five each.

| Window | DWT cycles |
| --- | --- |
| Eight NOPs or adds | 8 |
| 1, 2, 4, 8 repeated aligned SRAM word reads | 2, 4, 7, 13 |
| Eight SRAM stores or eight GPIOA reads | 17 or 13 |
| 1, 2, 4, 8 TIM2 reads | 4, 8, 15, 29 |
| 100 iterations of SUBS/BNE at offsets 0 and 2 | 398, 597 |
| 100 iterations of ADDS/SUBS/BNE at offsets 0 and 2 | 597, 598 |
| ISPR0 word store through IRQ28 handler entry | 17 |

The model splits the IRQ window into a two-cycle store, three cycles of
continued execution and twelve cycles of entry. The observed stacked PC
was 0x20000008. This split is a model assumption. Nested interrupts,
concurrent pend writes, other clocks and exception return remain unqualified.
Five exact FPU vectors matched register results. FPSCR flags are checked
offline. The escalated precise SRAM fault matched the handler PC, exception
number and CFSR/HFSR masks. BFAR and the faulting stacked PC have offline checks.

## Peripheral polling

The Arduino windows include two micros calls. A local replay used the Wicro
arduino-micros-timing image with SHA-256
`c967d6478c30ab9ba19187f434e2385e2a473a273f75944b2ec75d0e70447066`.
The original board image hash was unavailable. The register-count costs
for PUSH and POP follow the static decoder.

| Window | Board | Local replay |
| --- | --- | --- |
| Eight NOPs | 163 cycles, 5 µs | 152 cycles, 5 µs |
| DMA2 stream 0, 16 SRAM words | 252 cycles, 10 µs | 240 cycles, 11 µs |
| USART2 BRR 139 | 93–101 µs observed | 1549 cycles, 92 µs |

Subtracting the NOP reference gives 89 cycles on silicon and 88 in replay.
The effective service rate of 21 cycles per four words fits this polling
case to within one seven-cycle poll. It is a fitted average. Byte and
halfword timing, arbitration, contention and individual grant latency
remain open. The compact regression runs the polling body without Arduino.
USART2 passes the historical 1400–1900 cycle acceptance interval for the
full probe but falls below the observed microsecond range. Flag polling
does not measure wire timing. Neither complete window establishes a WCET.
