# Machine and CPU backends

The architecture-neutral API is in `include/emu_machine.h`. The original
`cortex_emu.h` API and its numeric identifiers remain available. Existing
Cortex-M device profiles and their calibrated execution paths retain their
legacy implementation.

## Ownership

| Component | Responsibility |
| --- | --- |
| Backend | CPU-local state, instruction execution, interrupt acceptance, register descriptions, CPU snapshots and execution events |
| Machine | CPU lifetimes, shared memory, mapped devices, deterministic scheduling, debug stops and trace delivery |
| Device | Address decoding, peripheral state, reset and elapsed-time advancement |
| Board | External connections and electrical policy, supplied by the embedding application |
| Analysis | Consumers of execution events and existing Cortex-M WCET instrumentation |

A backend has an ABI version, architecture identifier, capabilities and
lifecycle functions. Its configuration identifies the processor model,
features and clock independently of the mapped device. The backend owns its
state and must release it on destruction. Optional operations return
`EMU_UNSUPPORTED` through the machine API when absent. A successful step
must report positive CPU cycles, including interrupt and idle transitions.

## Integrating a backend

1. Allocate CPU-local state in `create` and retain the supplied bus pointer
   and core ID. The bus and backend descriptor must outlive the machine.
2. Implement reset with an explicit entry point. Perform architecture-specific
   reset, exception and register handling inside the backend.
3. Fetch and access memory through the bus, preserving width and access type.
   Handle bus failures explicitly. The bus returns little-endian numeric
   values. A big-endian backend must convert values for its accesses.
4. Execute one instruction or bounded idle/interrupt transition per step.
   Populate address, next address, instruction length, cycles and outcome.
5. Supply register descriptors and interrupt signaling when supported.
   Implement versioned CPU snapshot operations for architectural state.
6. Advertise bus watchpoints only when every data access goes through the
   bus. Use `watch_enable` to disable any direct data fast path while
   watchpoints are active.
7. Add native tests and a WASM build test. The synthetic backend in
   `tests/test_machine.c` exercises variable instruction lengths, faults,
   shared memory, MMIO, interrupts, snapshots and mixed scheduling.

The Cortex-M adapter accepts a code and a data mapping, and uses the existing
Thumb decoder. Its entry is an even instruction address. The initial stack
pointer is read from the code mapping's first word. The adapter exposes the
legacy Cortex-M system registers and NVIC. Its CPU snapshot excludes shared
memory, device state and analysis history. Snapshot restoration requires the
same CPU model and features.

## Time and debugging

Machine time uses integer ticks. The selected time frequency must be divisible
by each CPU clock. Each CPU has its own cycle counter and next deadline.
The earliest deadline executes next, with core ID breaking ties. Instructions
are atomic at their start; peripherals advance only as the minimum CPU deadline
advances. A run can overshoot its requested tick by an instruction boundary.
Bus contention, cache coherence and sub-instruction ordering require additional
models. A stopped or faulted CPU currently stops the machine.

Breakpoints stop before execution. Watchpoints stop after the instruction's
data access completes. Resume permits the stopped instruction to execute.
Device callbacks receive elapsed machine ticks and can signal a CPU through
`emu_machine_interrupt`. Reset resets devices before CPUs and preserves
mapped RAM.

The ELF loader validates architecture metadata and all loadable segments before
writing mapped RAM. It recognizes ARM, RISC-V and Xtensa ELF machine IDs,
including 32- and 64-bit metadata. ESP application images for ESP32 and ESP32-C3
are validated for segment bounds and checksum before loading. Hash-appended
images and other chip IDs return an unsupported error. Loading does not reset
a CPU. The existing ARM ELF and UF2 loaders remain available.

## Production integration

Compatibility entry points bind existing Cortex-M state to the shared machine
scheduler. RP2350 maps its shared flash, SRAM, ROM and physical device through
the machine. The device owns GPIO, SIO, PIO, DMA, clocks, resets, timer,
watchdog and USB register state. Its bus-aware advancement runs once per
elapsed machine interval, including when the same device has multiple address
aliases. DMA uses the shared bus and interrupt lines are exposed through the
machine interface. CPU-local system registers, core startup and watchdog
reset orchestration remain in the compatibility adapter.

The synthetic backend tests the physical device through the same mapping and
bus operations used by production. A future backend must provide its own
interrupt controller and reset behavior. Full bus arbitration and contention
models remain open.

Production snapshots include the CPU, mapped memory, physical device and
scheduler state. They are bound to the creating instance and build. Reset or
topology changes invalidate them. Host callbacks and active custom profiles
cannot be snapshotted. Runtime WCET consumes execution events from actual
execution while retaining the existing Thumb analysis and report format.
Static architecture-independent WCET remains Milestone 2 work.

The WASM facade is `wasm/emu_machine.mjs`. Its allocator coalesces freed blocks
and reuses them across machines. The fixed heap bounds live allocations.
Image scratch storage is temporary and must not survive another allocation.

## Scheduling measurements

The native `benchmark_machine` executable runs the production RP2350 dual-core
step path. Compare Release builds with identical compiler settings and
interleave repeated runs against commit `55d5196`. The benchmark reports
process CPU time, and its memory figures include CPU objects and shared
storage. See the qualification report for measured results. Performance
depends on the host and compiler.
