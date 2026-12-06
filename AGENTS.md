# Repository Guidelines

Read and follow this file before changing emulator code or history. Organize the roadmap around Cortex-M capabilities, not downstream applications. The STM32F103 is one silicon reference; CNC is one external qualification workload.

## Architecture and ownership

| Layer | Owns |
| --- | --- |
| Core | Instruction semantics, exceptions, interrupts, memory access, and execution timing. Gate behavior by the architecture that defines it, not by whichever device first exposed a gap. |
| Peripherals | Reusable state machines for behavior such as output compare and encoder counting. Name shared state, parameters, and helpers by function, such as `tim_oc_ref_latch`. |
| Device profiles | Register maps, pin routing, clock gates, and device quirks. Keep device-specific names and decisions at this boundary. Qualify each device before enabling shared behavior on it. |
| External qualification | Probe operations belong in Cortex-probe; G-code, motor models, and stress scenarios belong outside the emulator core and peripheral models. Use them as evidence, not as owners of emulator abstractions. |

## Coverage and evidence

- Track support by core, device, and capability. For each mode, distinguish unit coverage, agreement with silicon, and measured timing bounds. A unit test or a match on one device does not qualify timing or support on another.
- Add the smallest regression that exposes the behavior in the existing unit suite. Prefer a minimal instruction sequence for core behavior and a minimal register or pin setup for peripheral behavior. Keep demo runners, application images, raw captures, and temporary reproducers outside Git by default. Retain compact physical evidence only where it supports a qualification claim.

## Commits and history

- Use repository-relative paths in commit subjects, bodies, and newly added text. Do not record Linux, macOS, Windows, or UNC workstation checkout paths. URLs and legitimate system tool paths are allowed.
- Commit at major verified checkpoints, one independently testable capability or fix per commit. Separate independent CPU, peripheral, and policy changes. Name the subject for the instruction, peripheral behavior, or defect, not the downstream workload.
- Document the evidence, design boundary, exact verification commands and results, and remaining limits in the commit body. Verify each commit on the intended local branch. When used as a submodule, commit and verify emulator changes before updating the parent pin. Do not rewrite upstream history or push without authorization.