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
dividers use an extrapolation. For code in Flash, sustained TIM2 word
accesses at APB divide-by-two measured about 4 cycles each. Subword
access, short bursts and posted-write overlap still need timing evidence.

## Instruction fetch, data access and exceptions

The Profile A2 bench recorded 1,220 DWT windows. Instruction and
data-access windows ran at 8, 32 and 64 MHz, with the corresponding
Flash wait states 0, 1 and 2, prefetch off and on, and code in SRAM
and Flash. Each throughput case used 24, 57 and 96 instructions with
three repeats. The fixture retains the observed 24- and 96-instruction
extrema and the WASM replay. Reported slopes use the difference between
these lengths to cancel most of the fixed DWT framing.
[Execution timing fixture](../coverage/stm32f103-execution-timing.json)

SRAM fetch costs one cycle for a narrow NOP and two for a wide NOP.
The timed direct taken branches cost four and UMULL costs three.
For aligned SRAM transfers from SRAM code, wide LDM costs the register
count plus two cycles and wide STM the count plus three. The model
rounds narrow LDM throughput up to an integer. The separate SRAM data
windows show about 1.50 cycles per consecutive word load, 2.13 per
word store and 2 for the dependent word load. Individual SRAM
accesses still use an integer instruction cost.

The Flash model distinguishes sequential fetch, branch refill, and
aligned data reads. The STM32F103 Flash interface uses 64-bit prefetch
blocks, with instruction and data reads sharing the Flash interface.
Aligned NOP and forward-branch replay matched the measured slopes at
all three clock settings with prefetch disabled. Prefetch-enabled wide
instructions and branches that cross a line still show undercounts.
For 72 additional stride-eight branches, the emulator reported
143 cycles against 161 at 32 MHz and 214 against 230 at 64 MHz.
[STM32F10xxx reference manual, memory and bus architecture](https://www.st.com/resource/en/reference_manual/rm0008-.pdf#page=59)

The exception tests placed the vector table, stack and both handlers in
SRAM and recorded DWT markers before and after each return. SVC,
software-pended external IRQ and same-priority tail-chain replay matched
the measured markers within three cycles. Native assertions cover the
shared stacked frame and restoration of the interrupted PC and SP.
Nested and late-arriving IRQs, PSP returns, Flash vector and handler
placements and peripheral IRQ phase still need hardware timing evidence.

## Mixed workloads and DMA contention

Four original and eight held-out seeds matched CPU, APB1, APB2, SRAM and
DMA signatures on silicon and in WASM. Across the 12 seeds the payload
ran 49,152 vectors per CPU or bus group and 1,536 DMA transfers. The
original four previously undercounted by about 18% after the APB-only
calibration. The updated emulator undercounted by 1.461–1.475% across
all 12 runs.

The concurrent DMA case copied 512 words between distinct SRAM ranges
while SRAM code executed NOPs, read SRAM or read TIM2. Five repetitions
per case checked the copied contents and observed the following DWT
windows:

| CPU operation | Silicon idle DMA | Silicon active DMA | WASM idle / active |
| --- | ---: | ---: | ---: |
| SRAM NOP | 139 | 203 | 134 / 134 |
| SRAM word read | 202 | 297 | 262 / 262 |
| TIM2 word read | 775–776 | 777–778 | 774 / 774 |

DMA made progress in all active cases. The emulator does not yet charge
the CPU for DMA contention on SRAM. A follow-up recorded 100 more
windows at 64 MHz. It ran 128 CPU instructions with DMA idle or copying
8, 32 or 128 elements at byte, halfword and word widths. The SRAM
results repeated exactly at all three DMA widths.

| CPU operation | Silicon idle DMA | Extra cycles for 8 / 32 / 128 elements |
| --- | ---: | ---: |
| SRAM NOP | 139 | 16 / 64 / 64 |
| Independent SRAM word load | 202 | 24 / 95 / 95 |
| Dependent SRAM word load | 266 | 24 / 96 / 128 |
| SRAM word store | 282 | 18 / 71 / 89 |
| TIM2 word read | 776 | −1 to 0 / −1 to 0 / 1 to 2 |

With 128 elements configured, the DWT window ended after 33 DMA beats
for the NOP and independent load, 44 for the dependent load, and 42
for the store. A model needs to account for DMA progress during the
window as well as which CPU operations lose cycles. The fixture
includes the remaining count at the end of each window for validating
both effects.

## WCET interpretation

The default F103 timing model is marked `partial-silicon-calibration`.
Static analysis uses a two-cycle floor for 32-bit Thumb instructions in
SRAM and an 18-cycle entry plus a 12-cycle exit allowance for exceptions.
It applies an 8-cycle MMIO penalty on top of the two-cycle word-access
base for unresolved memory addresses, the largest measured timer cost
through APB divide-by-four. Flash timings, concurrent bus traffic and
unmeasured exception paths limit the scope of the estimate. The default
produces an estimated bound and the `--require-calibrated` check rejects
it. Both timing fixture paths are included in WCET reports.
