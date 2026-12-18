# ESP8266 receive I/Q estimator

The ESP8266 Wi-Fi PHY exposes a calibration estimator that accumulates
complex receive samples over a programmable window. These registers
provide one result per window. The ESP32-family ESP-SDR capture engine
instead transfers a series of sample words to SRAM.

| Word address | Implemented behavior |
| --- | --- |
| `0x6000057c` | Control. Bit 0 and mode bit 18 read back. A rising START on bit 1 begins a window of bits 2–16 plus one samples. READY on bit 31 is read-only. Holding START high leaves an acquisition or completed result in place. Clearing START clears READY and cancels any in-flight acquisition. |
| `0x600005dc` | Read-only signed 32-bit I sum scaled by 64. |
| `0x600005e0` | Read-only signed 32-bit Q sum scaled by 64. |
| `0x600005e4` | Modeled sum of I² and Q² for the window. |
| `0x60000580` through `0x6000058c` | Modeled I², I×Q, Q×I and Q² window sums. Both cross-products use the same sample pair. |

The result words latch together at completion. They retain the previous
completed result while another window is pending. MMIO uses aligned
32-bit accesses. The power and second-order products saturate to signed
32-bit range. Their scaling and cross-product phase have unit coverage
and were exercised during AT firmware startup. They require silicon
calibration.

## Supplying samples

Use `emu_esp8266_set_iq_source` or `EmuMachine.esp8266SetIqSource`
with interleaved I,Q pairs in signed 10-bit synthetic ADC units
(−512 through 511). The emulator copies up to 4,096 pairs and replays
them periodically at 40 MHz. The sample phase advances with machine
time even between captures. Replacing the source restarts its phase.
An empty source supplies silence. Source replacement during acquisition
returns `EMU_BUSY`. Machine snapshots include the source, phase,
pending acquisition and result. Reset clears the estimator and
restarts the external input from its first sample.

Example with the WASM facade:

```js
machine.esp8266SetIqSource(new Int16Array([6, -8, 3, 4]));
machine.write(0, 0x6000057c, 4, 0x7fn); // 32 samples
machine.run(machine.time() + 80n); // 80 MHz machine, 40 sample periods
const i = BigInt.asIntN(32, machine.read(0, 0x600005dc, 4));
const q = BigInt.asIntN(32, machine.read(0, 0x600005e0, 4));
```

The timing model uses 25 ns per sample plus an estimated 200 ns fixed
latency. Acquisition advances on machine time, independently of register
polling. This timing supports deterministic experiments. Silicon timing and
Wi-Fi WCET still require calibration. Both mode
settings use the same synthetic source. PLL, gain, RF filtering, noise,
power scaling, and raw ADC-to-SRAM capture are outside this model.

## Silicon evidence

A bounded Xtensa RAM payload on the ESP-01 running the custom Wi-Fi
monitor measured CCOUNT from the START store to the first successful
READY poll. The SDK build runs at 80 MHz. Five trials per window gave
the same cycle count within each group:

| Window samples | START-to-observed-READY cycles |
| ---: | ---: |
| 1 | 28 |
| 32 | 88 |
| 256 | 548 |
| 1024 | 2088 |
| 32768 | 65568 |

A START write without waiting for READY used 11 cycles in the probe.
The measured interval includes MMIO, barriers, the polling loop and
CCOUNT reads. Its slope is approximately two 80 MHz CPU cycles per
sample. A rising START triggered with ENABLE clear on this unit.
Writing READY without START had no effect. Rewriting the completed
START value left READY asserted. Clearing START cleared READY.
Both modes completed with the same observed timing on the tested
windows. Ambient receive measurements produced both positive and
negative I/Q sums. No calibrated tone source was available, so
absolute gain, I/Q phase and power scaling remain unverified.

The installed SDK symbol map independently names the ROM estimator
routines, and published receiver code uses the same control and result
registers.
[ESP8266 receive estimator notes](https://github.com/SP8ESA/ESP8266_2.4GHz_SSB_TRX/blob/main/ODBIORNIK_IQ.md) ·
[ESP8266 receive-only implementation](https://github.com/kaboom748/ESP-AnalogRadio/blob/main/SSB-RX-YEAHHHHHv1/SSBReceiverHQ.ino) ·
[ESP-SDR capture architecture](https://github.com/ESPARGOS/esp-sdr/blob/main/docs/how-it-works.md)
