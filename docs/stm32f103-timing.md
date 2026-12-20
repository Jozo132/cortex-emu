# STM32F103C8 silicon timing and WCET

The Profile A2 bench used Cortex-M3 CPUID `0x411fc231` and device ID
`0x20036410`. Four seeded runs matched silicon and an independent
integer and byte-array reference on 16,384 CPU vectors, 16,384
register iterations per APB bus, 16,384 SRAM byte/halfword/word
iterations and 512 DMA1 SRAM transfers. The timing fixture records the
per-seed signatures and DWT cycle counts.
[Profile A2 stress report](https://github.com/Jozo132/cortex-probe/blob/64a0925/evidence/stm32f103/profile-a2-native-debug-stress.md)

## Timed timer accesses

The isolated experiment executed straight-line Thumb code from SRAM
with HCLK at 64 MHz, interrupts masked and DMA idle. Each case repeated
32, 65 and 128 copies of one aligned word load or store to TIM1 or
TIM2 PSC. DWT measured three windows at each length. The instruction
sequence ended with DSB before reading DWT again. Differences between
window lengths remove the fixed measurement framing. The timing fixture
preserves the observed minimum and maximum for each window.
[DWT observations and replay signatures](../coverage/stm32f103-timing.json)

| Timer / APB divider | Silicon cycles per read / write, approximate | Emulator cost per read / write |
| --- | ---: | ---: |
| TIM1 / 1 | 4.50 / 3.38 | 5 / 4 |
| TIM2 / 2 | 6.00 / 5.01 | 6 / 5 |
| TIM1 / 4 | 10.01 / 8.50 | 10 / 9 |
| TIM2 / 4 | 10.00 / 8.51 | 10 / 9 |

The timer model uses integer core cycles, rounding fractional
throughput upward and allowing the measured phase spread when
comparing windows. It uses each timer's own APB divider. Larger
dividers use an extrapolation. Subword access, short bursts, posted
write overlap, mixed traffic and DMA arbitration still need timing
evidence. The SRAM data-access model is unchanged. The DWT sweep
found about 1.50 cycles per consecutive word read and 2.13 per word
write at this SRAM code placement, with the current emulator charging
2 cycles for either. Those throughput samples alone cannot identify
the costs of isolated accesses or code running from flash.

On the original four-seed payload the functional signatures still
match. The model now reports 887,411–891,939 cycles, versus
739,955–744,483 before and 1,077,626–1,082,372 on silicon.
The aggregate undercount shrank from about 31% to about 18%.

## WCET interpretation

The default F103 timing model is marked `partial-silicon-calibration`.
It applies zero extra instruction-fetch wait states for code in SRAM.
Static analysis uses an 8-cycle MMIO penalty on top of the two-cycle
word-access base, the largest measured timer cost through APB ÷4.
The CFG model applies that penalty when memory operations have unresolved
data addresses. Firmware using slower APB clocks, unmeasured peripherals,
or additional bus contention needs its own timing assumptions.
The default yields an estimated bound. The `--require-calibrated`
check rejects this classification. Cortex-emu reports cycle estimates
alongside the timing scope and fixture link. The four-seed workload
timings are validation observations for the model.
