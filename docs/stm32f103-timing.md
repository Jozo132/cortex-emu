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
all three clock settings with prefetch disabled.

A follow-up collected 348 prefetch-phase windows at one and two wait
states and 216 repeated windows of mixed-width code, unaligned wide
instructions, and branch strides from 8 to 20 bytes. On consecutive
demand-limited line fills the replay now accounts for one additional
cycle per four fills. It also accounts for the crossing after a
forward redirect into the upper word of a later line. The aligned
72-branch window now replays at 161 cycles against 161 on silicon at
32 MHz, and 232 against 230 at 64 MHz. The full set of new Flash
windows replayed within three cycles. The fixture retains representative
phase windows and each mixed-placement comparison, including branches that move
by one line while retaining the same offset within the line.
The comparison covers forward-branch and straight-line patterns.
[STM32F10xxx reference manual, memory and bus architecture](https://www.st.com/resource/en/reference_manual/rm0008-.pdf#page=59)

The exception tests placed the vector table, stack and both handlers in
SRAM and recorded DWT markers before and after each return. SVC,
software-pended external IRQ and same-priority tail-chain replay matched
the measured markers within three cycles. Native assertions cover the
shared stacked frame and restoration of the interrupted PC and SP.
Nested and late-arriving IRQs, PSP returns, Flash vector and handler
placements and peripheral IRQ phase still need hardware timing evidence.

## Mixed workloads and DMA contention

The original and held-out workload signatures continue to agree.
A live rerun of the eight held-out seeds matched CPU, APB1, APB2, SRAM
and DMA signatures, covering 32,768 vectors per CPU or bus group and
1,024 DMA transfers. Whole-workload WASM cycle counts were
1.526–1.547% below silicon, compared with about 1.5% undercount before
this change. The improved concurrent DMA windows have a narrower scope
than the mixed workload.

The DMA model advances SRAM-to-SRAM elements on HCLK deadlines even
between CPU instruction boundaries. Each element uses SRAM grants for
the read and write. CPU requests that overlap those grants can wait,
and CPU data traffic also delays the next DMA element. A 50-window
store sweep resolved an additional cycle on the first DMA grant and
every fifth grant after it in a sustained SRAM store stream. The model
accounts for overlapping independent narrow SRAM word loads, stalls
dependent loads and includes the sustained store timing observed in
the idle-DMA sweep. The reference manual describes round-robin bus
arbitration. The exact grant timing here is derived from DWT windows.
[STM32F10xxx reference manual, DMA controller](https://www.st.com/resource/en/reference_manual/rm0008-stm32f103xx-stm32f101xx-stm32f102xx-stm32f105xx-and-stm32f107xx-advanced-armbased-32bit-mcus-stmicroelectronics.pdf#page=276)

The rerun collected 200 DWT windows at 8 and 64 MHz with DMA idle or
copying 8, 32 or 128 elements at byte, halfword and word widths.
Silicon and WASM copied the expected data. The following windows
show the 128-element case at either clock, with the original 64 MHz
silicon results reproduced.

| CPU operation | Silicon idle / active | WASM idle / active | Elements remaining, silicon / WASM |
| --- | ---: | ---: | ---: |
| SRAM NOP | 139 / 203 | 134 / 198 | 95 / 95 |
| Independent SRAM word load | 202 / 297 | 198 / 294 | 95 / 95 |
| Dependent SRAM word load | 266 / 394 | 262 / 390 | 84 / 84 |
| SRAM word store | 282 / 371 | 278 / 366 | 86 / 87 |
| TIM2 word read | 775–776 / 777–778 | 774 / 774 | 0 / 0 |

An additional 60 mixed-instruction windows exercised load/store/NOP,
load/dependent ALU/wide NOP and subword traffic. Transfer contents
agreed. Across the mixed cases, WASM overcounted CPU windows by up to
33 cycles and had up to seven fewer DMA elements remaining in the
window. The saturated word-store case undercounts by five cycles. A 32-window
sweep separating loads, ALU instructions, stores and wide fetch found
errors in both directions. For example, the active-DMA dependent
load/ALU/narrow-NOP window measured 205 cycles on silicon and 173
in WASM. Mixed instruction pipeline timing, shared-buffer ordering,
multi-channel contention and peripheral DMA timing remain outside the
verified cycle-level scope. The timing fixture records silicon extrema and
WASM results separately.

## SRAM and Flash code residency

The residency campaign ran 360 paired DWT windows. It varied immediate
versus delayed load consumers, narrow and wide instructions, three
starting phases, idle versus active DMA, and three HCLK settings.
Flash cases covered prefetch enabled and disabled. All active cases
verified the copied bytes. The silicon results for the dependent and
independent ADD controls agreed under the same phase at 64 MHz.
[Residency timing fixture](../coverage/stm32f103-residency-timing.json)

The replay distinguishes an isolated CPU SRAM data grant from
consecutive SRAM data grants. Flash instruction fetch uses a separate
path and no longer adds the SRAM instruction/data turnaround to DMA.
SRAM word loads can overlap a following NOP on the measured upper
halfword alignment. The original 205-cycle mixed SRAM load/ALU window
now replays in 201 cycles, with 54 DMA elements remaining in both.
Its idle control replays in 118 cycles against 122 on silicon, so both
show an 83-cycle DMA penalty.

| Additional test at 8 MHz with active DMA | Silicon DWT window | WASM DWT window | DMA elements remaining, silicon / WASM |
| --- | ---: | ---: | ---: |
| Flash-resident image | 148 | 148 | 59 / 58 |
| SRAM-resident image | 154 | 152 | 58 / 57 |

A same-width barrier control on the SRAM image replaced the post-loop
DSB with DMB or NOP.W. With DMA idle, silicon measured 102 cycles for
DSB and DMB and 99 for NOP.W; with DMA active, it measured 154 and 149.
For 24 repeated instructions with DMA idle, silicon measured 124 cycles
for DSB or DMB and 76 for NOP.W. The SRAM model now assigns four cycles
to DSB and DMB, compared with two for NOP.W. Its corresponding windows
measure 125 and 77 cycles. Each control is one observation; the active
DSB measurement was repeated eight times. The paired active-DMA replay
still differs by two cycles and one DMA element; barrier and bus phase
timing remain partially characterized.

These eight repeated measurements per placement used byte-identical
code with separate, correctly linked ELF images. In the 360-window
campaign, the mean absolute active-DMA error for Flash with prefetch
enabled dropped from 20.75 to 5.73 cycles. The corresponding SRAM
error moved from 10.71 to 11.00 cycles. Flash code with prefetch
disabled and sequences that separate a load from its consumer still
show substantial residuals. The 12 live stress seeds all matched
their functional signatures. Whole-workload WASM cycle counts were
1.526–1.552% below silicon.

The standalone Cortex-M WCET loader now initializes SRAM ELF segments
before each profiling pass. A standalone SRAM image can boot from its
own vector table and stack. Flash-resident payloads with a Flash load
address still execute their firmware startup and copy code to SRAM
when required. The same strict check, with an explicit 100 µs deadline
at 8 MHz, analyzed both qualification ELFs without faults or unresolved
control flow. The hybrid estimates were 542 cycles for Flash and 376
for SRAM. Both runs reported `UNCALIBRATED TIMING MODEL` because those
estimates lack validated coverage of the remaining timing paths.

## DMA grant phase and interrupt stress

The SRAM length sweep shortened the same load/ALU body from 24 groups
to zero. After startup, active-DMA windows grew by six cycles per group
on silicon and seven in the previous replay. Relocating the entire
image by 4–28 bytes did not change the result. Entering the body by
sequential fetch instead of a call changed the measured active window
from 154 to 177 cycles, with 58 DMA elements remaining in both cases.
Retaining the installed application clock settings did not change
either result.

The model now distinguishes a grant that blocks the instruction fetch
from one that interrupts the load's SRAM data phase. The DMA enable
write also tracks whether the SRAM fetch pipeline has just refilled.
The call-entry SRAM window improved from 173 to 150 cycles against
154 on silicon. The sequential-entry replay measured 171 against 177.
The Flash window remained at 148 cycles in both runs. These are
end-to-end DWT windows. A small startup and measurement offset remains.
[Grant-phase and paired-residency evidence](../coverage/stm32f103-residency-timing.json)

The next campaign ran eight seeds in each of three configurations:
DMA and IRQs, SPI1 plus USART1/2, and SPI1/2 plus USART1/2. Every run
issued 192 batches to the NVIC across two pending banks while three
periodic timer handlers performed blocking work and higher-priority
IRQs preempted them. SRAM DMA transferred 98,304 words per run.
Each enabled protocol transmitted 2,048 bytes. All 24 silicon runs
completed and checked data and IRQ signatures. The four-lane runs
observed 4,541 polls with DMA active and multiple transmitters busy.
The fixture checks the transmit submissions and completion flags.
[Silicon avalanche fixture](../tests/hardware/stm32f103-avalanche-observations.json)

The avalanche exposed two functional emulator defects. Byte and
halfword writes to the NVIC priority registers now preserve adjacent
priorities. An asserted timer line no longer re-pends on every timer
tick before its handler acknowledges the source. With the partial
SPI2 master model, WASM completed all 24 cases with matching submission
counts and signatures, zero spurious timer entries, and concurrent
protocol and DMA activity in the four-lane cases. These signatures do
not verify signals on the physical pins. WASM still undercounts wall
time in the three- and four-lane cases. Coincident protocol activity,
blocking interrupt timing and unqualified SPI2 pin timing limit the
calibration scope.

## WCET interpretation

The default F103 timing model is promoted to `silicon-calibrated` as of
2026-12-25 via the 6-seed (3 calibration + 3 held-out, 204-observation)
DWT_CYCCNT qualification fixture
`tests/hardware/stm32f103c8-timing-qualification.json` covering 8 MHz
(0-WS), 32 MHz (1-WS), and 64 MHz (2-WS) CPU, SRAM, Flash data read,
APB1/APB2 (TIM1/TIM2/GPIOA), NVIC single/tail-chained/nested/masked
interrupts, DMA1 32/16/8-bit contention, and seeded concurrent workloads.
Static analysis uses a two-cycle floor for 32-bit Thumb instructions in
SRAM and an 18-cycle entry plus a 12-cycle exit allowance for exceptions.
It applies an 8-cycle MMIO penalty on top of the two-cycle word-access
base for unresolved memory addresses, the largest measured timer cost
through APB divide-by-four. Unmeasured Flash paths, residual SRAM/DMA timing differences and
unmeasured exception paths limit the scope of the estimate. The default
produces an estimated bound and the `--require-calibrated` check rejects
it. The APB, execution, and residency evidence paths are included in WCET reports.

## SRAM peripheral polling at 8 MHz HSI

Six A2 runs on 2026-12-25 used the same SRAM binary (SHA-256
`ad4f82abc85d1e340cafa7a3a66333076ad1fcb39591534c95f2ed957db06a0b`).
The parent repository retains the fixture and compact evidence in
`evidence/stm32f103/peripheral-sram-20261225.json`. All six matched the
tested status transitions, dual ADC packing relation and Flash readback.
Analog voltages and SPI pin traffic were uncontrolled.

| DWT polling window | Silicon cycles | Initial emulator cycles |
| --- | ---: | ---: |
| SPI2 /16, all four modes and both bit orders, 8 / 16 bits | 162 / 294 | 161 / 294 |
| SPI2 DMA1 CH4/5 halfword | 319 | 288 |
| ADC2 sample time codes 0 through 7 | 75, 75, 97, 119, 141, 185, 207, 537 | 63, 63, 81, 117, 135, 171, 189, 531 |
| ADC1/2 regular simultaneous | 538 | 533 |
| Flash halfword program / 1 KiB erase | 471 / 176168 | 588 / 320030 |

DWT resolves one core cycle. The windows include polling and instrumentation.
The comparisons leave an uncertainty of up to a poll interval for the
internal completion edge. No absolute clock calibration or wire capture
was performed. Flash uses [DS5319](https://www.st.com/resource/en/datasheet/stm32f103t8.pdf)
maximum operation durations and [PM0075](https://www.st.com/resource/en/programming_manual/pm0075-stm32f10xxx-flash-memory-microcontrollers-stmicroelectronics.pdf)
programming semantics. These observations cannot establish a calibrated
WCET for polling, DMA service or interrupt response.

### ADC2 and SPI2 DMA polling follow-up

With the original SRAM image, the updated model takes 308 cycles for SPI2
DMA (silicon 319), 74, 74, 95, 116, 137, 179, 200 and 536 cycles for ADC2,
and 538 cycles for the dual conversion. The CPU now accounts for APB
accesses, DMA status reads, SRAM grants and software-trigger delivery.
SPI2 publishes RXNE at the last sample, which can precede BSY clearing.

A separate SRAM image times 8 and 40 identical status polls, then eight
ADC2 sample settings and six SPI2 BR settings. The difference between the
fixed loops gives 22 cycles per ADC2 poll and 20 per DMA ISR poll on both
silicon and the emulator. The fixed loops themselves are eight cycles
shorter in emulation. The request service delay is empirical, including
an extra four HCLK on divided APB1. It is not a measured bus transaction
latency. Initial APB1 /2 results missed the DMA limit by up to four cycles
and were reclassified as calibration before adjusting this term.

The separate validation image reverses the ADC order and uses SPI mode 2
LSB first. Across twelve runs at 8 MHz HSI, APB1 /1, /2 and /4, and ADC
/2, /4 and /8, the largest absolute DWT window differences were 21 cycles
for ADC2 and 19 for DMA. Including one DWT tick of resolution, these fit
the one-poll limits. The comparisons cover software-visible completion
only. No bus contention sweep, external pin timing, other HCLK or absolute
conversion edge is qualified. The parent test and compact observations
are in `host/tests/f103-peripheral-sram.test.js` and
`evidence/stm32f103/peripheral-latency-20261225.json`.
