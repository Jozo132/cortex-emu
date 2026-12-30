# Cross-SoC SDR I/Q Exploration (BL2028N, W600, ESP8266, ESP32 ESP-SDR)

This document consolidates silicon measurements, register-level discoveries,
and SDR feasibility comparisons across four 2.4 GHz Wi-Fi/BLE SoC families
investigated in `cortex-emu`:

- **BL2028N (BK7231N-compatible ARM968E-S)** — chip ID `0x7231c`, device ID
  `0x20521029`, JTAG IDCODE `0x15968001`, measured live via the RP2350
  Cortex-probe (`cuco-z6-n` / `cuco-jtag` fixture, OpenOCD 0.12.0 CMSIS-DAP).
- **WinnerMicro W600 (Cortex-M3)** — measured live via CH340 RAM diagnostics
  on W600-PICO ([w600-timing.md](w600-timing.md)).
- **Espressif ESP8266EX (Xtensa LX106)** — measured live via ESP-01 RAM probe
  ([esp8266-iq-estimator.md](esp8266-iq-estimator.md)).
- **Espressif ESP32 family (ESP-SDR)** — public reference baseline
  ([ESPARGOS/esp-sdr](https://github.com/ESPARGOS/esp-sdr)).

---

## Cross-SoC SDR I/Q Comparison Table

| Dimension | BL2028N (BK7231N) | WinnerMicro W600 ([w600-timing.md](w600-timing.md)) | ESP8266 I/Q estimator ([esp8266-iq-estimator.md](esp8266-iq-estimator.md)) | ESP32-family ESP-SDR ([ESPARGOS/esp-sdr](https://github.com/ESPARGOS/esp-sdr)) |
| --- | --- | --- | --- | --- |
| **Capture mechanism** | **Raw 2×12-bit ADC I/Q GDMA burst** via `SCTRL_DEBUG14_MODEM_BANK` (`0x00800038`, `SMPSOURCE=5` or `BANK 21`) → SRAM at **12.6–25.2 MS/s**; plus fixed 4,096-sample hardware RC decimator (`0x010500f0`) + 512-sample ADC RSSI (`0x0105015c`); optional BLE CTE burst (`0x00900980`) & BLE XVR live demod (`0x0080b448..5c`) | BBP factory receive aperture (`0x4001c000`, 4 KiB = 1,024 × 20-bit words) controlled by `0x40000b08` (`HOLD 0x15ffe000` / `ON 0x11ffe000`); paired `DMA0`+`DMA1` auto-rearm | **Estimator mode:** 1..32,768-sample PHY accumulator (`0x6000057c`, `0x600005dc/e0`) + 2nd-order (`0x60000580..8c`, `0x600005e4`). **Public `ESPBoOm8266`:** internal PHY `BANK0` raw I/Q burst buffer | Undocumented raw ADC-to-SRAM DMA dump engine (`adctrig` in `librftest.a`) |
| **Bands / tuning** | **2400–2527 MHz** stock (`chspi`); **2197–2639 MHz** (**442 MHz** continuous span, `Nint=169..203`) with manual VCO cap-bank (`TRX REG0x2 manual_band=1`, `bandcal_spi=255..0`) | 2.4 GHz ISM (verified at 2437 MHz via RF SPI `0x40011400`) | 2.4 GHz ISM nominal; **~1.8–2.875 GHz** experimental PLL/mixer-ratio tuning reported in `ESPBoOm8266` (board-dependent; unverified on our ESP-01) | 2.4 GHz ISM across ESP32/C2/C3/C6/H2/S2/S3; **5 GHz** on ESP32-C5 |
| **RX sample rate / instantaneous BW** | **18.906–25.637 MS/s** (spec 120 MHz, 1ch/2ch GDMA), **25.200–34.166 MS/s** (160 MHz DPLL), up to **45.844 MS/s** (1ch) / **62.169 MS/s** (2ch concurrent GDMA) on **DCO overdrive (`~290 MHz`)** — achieving **100% loss-free 40.000 MS/s** raw 2×12-bit I/Q capture (**~20 MHz** analog RX BW, stitched **442 MHz** S-band panorama); **44.26 MS/s** on-chip ARM968E-S decimation; **9.766 kSps** continuous RC I/Q; **78.125 kSps** RSSI | Burst: **1 sample / (4 × WLAN_DIV) ticks** into 1,024-word aperture; fixed-source `DMA0` skips ADC indices (group stride 9–15) and plateaus without anti-alias decimation | **Estimator:** 40 MHz ADC clock (2.000 cycles/sample @ 80 MHz), ~1.6 MS/s 8-bit polled down to ~1.2 kSps. **`ESPBoOm8266` `BANK0`:** **40 MS/s** 8/10-bit burst (stitched 90 MHz panorama) | **4–80 MSa/s** raw I/Q (**13–54 MHz** analog RX bandwidth) |
| **Resolution & noise floor** | **12-bit** raw ADC I/Q (`SMPSRC 5` / `BANK 21`, −56.9 dBFS FFT median, 12 dB analog 20 MHz LPF skirt at ±12.6 MHz); decimated I/Q: **−72.4 dBFS / 11.7 ENOB** at min gain, **−42.6 dBFS / 6.8 ENOB** at max gain (~30 dB front-end gain headroom) | **2 × 10-bit** I/Q lanes packed in 20-bit words (analog noise/alias rejection unqualified) | **10-bit** ADC accumulated into signed 32-bit sums (scaled by 64) in estimator mode; **8-bit or 10-bit** raw I/Q in `ESPBoOm8266` `BANK0` mode | 10–12 bit raw ADC words dumped to SRAM; uncalibrated amplitude, software noise-floor calibration |
| **Streaming & duty cycle** | **Burst up to 16,384 complex samples/GDMA shot** (650 µs @ 25.2 MS/s, ~32k samples in SRAM); **100% continuous** at 9.766 kSps over UART1 → RP2350 tunnel at **460.8 / 921.6 kbps** (zero drops) | **Burst / snapshot** (1,024-word aperture); paired `DMA0`+`DMA1` auto-rearms into ring, but source-wrapped reload fails at 16-bit byte-count rollover | Continuous narrowband (estimator) or **burst** (`BANK0` @ 40 MS/s), streamed over **1.5M baud WebSerial** or Wi-Fi TCP WebSockets (`ESPBoOm8266`) | **Burst / low-duty-cycle** on most ESP32s (SRAM-limited); continuous USB/Ethernet on ESP32-S3/S31 (`SoapyESPSDR`) |
| **TX SDR capability** | **Direct 12-bit baseband I/Q DAC** (`0x01050130`, up to ~2.66 Msps CPU-paced) + 10-bit hardware complex NCO (`0x01050134`) | 802.11 MAC TX DMA (`0x40001ED8`); raw arbitrary I/Q TX unverified | Polar TX via PHY test-tone + attenuator + frequency offset (public `SP8ESA` / `ESP-AnalogRadio`) | Primarily RX-only in `esp-sdr`; continuous IQ TX + beamforming on ESPARGOS One arrays |
| **Usability & scale** | Best all-rounder: **18.9–25.2 MS/s raw 2×12-bit wideband I/Q bursts** (captures live 20 MHz 802.11 OFDM packets & **442 MHz S-band panoramas**), **continuous narrowband 9.766 kSps RX**, and **arbitrary half-duplex 12-bit I/Q TX** | Best for **short 1,024-sample wideband 2×10-bit snapshots**; continuous decimated streaming is blocked by lack of hardware decimation filter and DMA index skipping | Best for **flexible narrowband-to-mediumband 2.4 GHz SSB/AM/FM** (programmable hardware window 1..32,768) | Far superior for **wideband 2.4/5 GHz spectrum, waterfall, and wideband protocol capture** (13–54 MHz instantaneous BW) |

---

## ESP8266 I/Q Estimator: Our Silicon Findings vs. Public Documentation & Timestamps

### Timeline & provenance

| Date (UTC+01:00) | Source / Commit | Milestone |
| --- | --- | --- |
| **2026-09** | Public: [SP8ESA/ESP8266_2.4GHz_SSB_TRX](https://github.com/SP8ESA/ESP8266_2.4GHz_SSB_TRX/blob/main/ODBIORNIK_IQ.md) | Pioneered 2.4 GHz SSB polar TX on stock ESP8266 and documented the PHY receive I/Q estimator (`0x6000057c`, `0x600005dc`, `0x600005e0`). |
| **2026-11 – 2026-12** | Public: [kaboom748/ESP-AnalogRadio](https://github.com/kaboom748/ESP-AnalogRadio/blob/main/SSB-RX-YEAHHHHHv1/SSBReceiverHQ.ino) | Built Arduino + WebSerial AM/FM/SSB transceiver sketches across ESP8266, ESP32, ESP32-C5, and ESP32-C6 using the same estimator registers. |
| **2026-12-17 13:02** | `cortex-emu` `f8968ff` | Added ESP8266EX and dual-core ESP32 LX6 device models and WASM facades. |
| **2026-12-18 00:29** | `cortex-emu` `858f0d6` | Modeled ESP8266 receive I/Q estimator windows and published silicon-measured 5-window `CCOUNT` timing in [esp8266-iq-estimator.md](esp8266-iq-estimator.md). |
| **2026-12-18 23:37** | `cortex-emu` `d9e086d` | Booted ESP8266 AT firmware through SPI0/UART and exercised second-order estimator registers (`0x60000580..8c`, `0x600005e4`) during AT initialization. |
| **2026-12-26 – 2026-12-27** | `cortex-emu` `d95c347` → `ef78240` | Characterized and modeled WinnerMicro W600 BBP 1,024-word 2×10-bit receive aperture, paired `DMA0`+`DMA1` auto-rearm, and WLAN-divisor sampling ([w600-timing.md](w600-timing.md)). |
| **2026-12-29 – 2026-12-30** | Public: [kaboom748/ESPBoOm8266](https://github.com/kaboom748/ESPBoOm8266) | Ported ESP-WebSDR to stock ESP8266EX with two modes: **40 MS/s 8/10-bit `BANK0` raw I/Q burst capture** and **1.6 MS/s 8-bit I/Q estimator**, experimental **~1.8–2.875 GHz** PLL/mixer-ratio tuning, 90 MHz stitched panorama, and 1.5M baud WebSerial / TCP WebSocket browser UI. |
| **2026-12-29 – 2026-12-30** | `cortex-emu` (this note) | Full BL2028N radio exploration, undocumented register scans, manual VCO band extension (~2275–2600 MHz), BLE CTE/XVR unlock, and continuous 921.6 kbps RP2350 SDR streaming. |

### What we found on ESP8266 silicon vs. what public internet docs report

- **Exact cycle-level acquisition timing (unique to our ESP-01 probe):** Public sketches (`SP8ESA`, `ESP-AnalogRadio`) poll `READY` (bit 31 of `0x6000057c`) without characterizing exact hardware latency. Our bounded Xtensa RAM probe on an 80 MHz ESP-01 measured identical `CCOUNT` across 5/5 trials per window: `1 → 28`, `32 → 88`, `256 → 548`, `1024 → 2088`, `32768 → 65568` cycles—proving an exact **2.000 CPU cycles/sample slope (40 MHz ADC clock)** plus ~26 cycles of fixed MMIO/polling overhead.
- **Exact `START` / `ENABLE` / `READY` state machine quirks (not documented in public sketches):**
  - A rising `START` (bit 1) triggers acquisition even when `ENABLE` (bit 0) is `0`.
  - Writing `READY` (bit 31) without `START` has no effect; rewriting a completed `START` word leaves `READY` asserted; clearing `START` clears `READY` and cancels an in-flight window.
  - Both mode settings (bit 18 = `0` and `1`) completed with identical cycle counts on all five tested windows.
- **Second-order product & power registers (`0x60000580..0x6000058c`, `0x600005e4`):** Public SSB/AM/FM receiver sketches only consume the linear sums `0x600005dc` (I) and `0x600005e0` (Q). Our AT boot trace and emulator model additionally cover `I²`, `I×Q`, `Q×I`, `Q²`, and `I²+Q²` window accumulators (unit-tested and exercised during AT init; absolute gain/phase scaling still requires a calibrated RF tone).
- **What public projects proved beyond our bench:** `SP8ESA` and `ESP-AnalogRadio` demonstrated over-the-air 2.4 GHz SSB/AM/FM reception and polar TX audio modulation. Most recently, **`kaboom748/ESPBoOm8266`** showed that ESP8266EX is **not** limited to the `0x6000057c` calibration accumulator—its internal PHY `BANK0` memory can capture **40 MS/s 8/10-bit raw I/Q bursts** (analogous to W600's BBP aperture and ESP32's `adctrig` dump), and manipulating PLL/mixer ratios extends experimental tuning to **~1.8–2.875 GHz**. Both `BANK0` burst capture and extended PLL/mixer tuning remain unverified on our ESP-01 bench and unmodeled in `cortex-emu`.

---

## BL2028N Radio Paths & Silicon Measurements

### 1. Discovered BL2028N radio paths

| Subsystem / Register | Direction | Format & measured rate | Silicon status |
| --- | --- | --- | --- |
| `SCTRL_DEBUG14_MODEM_BANK` (`0x00800038`) via `SCTRL_DEBUG13` (`0x00800034`) `SMPSOURCE=5` | **RX Raw ADC I/Q (burst)** | Packed signed 2×12-bit raw RF ADC I/Q (`I = s12(word >> 12)`, `Q = s12(word)`, `bits[31:24] = 0x2c`) via GDMA (`0x00809000`) at **12.605 / 15.125 / 18.906 MS/s** (80/96/120 MHz) up to **25.200 MS/s** (160 MHz), zero duplicates | **Confirmed live on silicon:** captured live 20 MHz 802.11 OFDM packet (+21 dB SNR), 12 dB analog LPF skirt at ±12.6 MHz, and 364 MHz stitched complex panorama. Taps before digital `RXCOMPEN`. |
| `SCTRL_DEBUG14_MODEM_BANK` (`0x00800038`) `SMPSOURCE=0`, `BANK0=21, BANK1=21` | **RX Raw FE I/Q (burst)** | Signed 2×12-bit modem front-end I/Q (`bits[12:1]` and `[28:17]`) + 20 MHz strobe on bits 13 & 29; GDMA-readable at **12.6–25.2 MS/s** | **Confirmed live on silicon;** exact 19/3 = 6.333 cycles/word GDMA cadence verified via 20 MHz beat against bit 13. |
| Wi-Fi RC `REG0x3C` (`0x010500f0`) `RXAVGIRD/RXAVGQRD` | RX I/Q (decimated) | Signed 12-bit I + signed 12-bit Q (`RXAVGMODE=0`) or rectified `|I|, |Q|` (`RXAVGMODE=1`) at **9.766 kSps** (`102.4 µs` nominal) | Confirmed live on silicon; GDMA-readable (`0x00809000` → SRAM). |
| Wi-Fi RC `REG0x57` (`0x0105015c`) `adc_rssi` | RX envelope | 12-bit ADC RSSI at **78.125 kSps** (`12.8 µs` nominal) | Confirmed live on silicon. |
| Wi-Fi RC `REG0x4C` (`0x01050130`) `ICONSTANT/QCONSTANT` | TX I/Q | 12-bit I + 12-bit Q (`TESTPATTERN=1`), CPU-paced up to **2.66 Msps** AHB write rate | Confirmed in silicon registers; half-duplex with RX. |
| Wi-Fi RC `REG0x4D` (`0x01050134`) `TXSINF/TXSINAMP/TXSINMODE` | TX tone/DDS | 10-bit hardware NCO complex tone (`TESTPATTERN=2`) | Confirmed in silicon registers. |
| Wi-Fi TRX `REG0x1C` (`dac_out_ispi/qspi`) | TX I/Q | 10-bit I + 10-bit Q direct RF-SPI DAC override | Present in TRX map; slower than `REG0x4C`. |
| BLE 5.x Core CTE (`0x00900980..0x00900988`) `DFCURRENTPTR/DFCNTL/DFIFCNTL` | RX I/Q (burst) | Up to 82 × 8-bit I/Q pairs per BLE CTE packet into Exchange RAM (`0x00910000`) at 0.5–1.0 Msps | Registers present and writable when BLE power (`0x00800114 = 0x00010000`) and BLE clock (`0x00802010 &= ~0x3`) are enabled; over-the-air CTE capture unverified. |
| BLE XVR (`0x0080b400..0x0080b53c`) | BLE RF/GFSK | Chip ID `0x7231` (`0x0080b440`), GFSK LUT (`0x0080b500..0x0080b53c`), CW/channel control (`0x0080b490/94`); live demod/RSSI (`0x0080b448/4c/50/5c`) | Present and readable when BLE domain is powered; setting `BLE_RF_EN` (`0x00800008` bit 15) + `XVR_REG25` (`0x0080b494 = 0x2800/0x3800`) activates live changing BLE RSSI/AGC/GFSK registers at `0x0080b448`, `0x0080b44c`, `0x0080b450`, and `0x0080b45c` (and freezes Wi-Fi `SMPSRC 5`). |
| `SCTRL_LA_SAMPLE` (`0x00800048..0x00800054`) | Dedicated LA DMA | — | Read-only `0` on BK7231N/BL2028N silicon (matches SDK `#if (CFG_SOC_NAME != SOC_BK7231N)`); superseded by GDMA reading `0x00800038` directly. |
| MPB (`0x01060000`) | PHY bypass | Arbitrary 802.11 PHY TX/RX frames | Present; symbol/frame level only. |
| MAC/SCTRL diag bus (`0xc0000510` → `0xc000050c` / `0x0080003c`) | Digital debug | 32-bit MAC/PHY state mux | Confirmed live (`0xc000050c` mirrors to `0x0080003c`); digital control signals only. |
| Analog LPF test buffer (`TRX REG0x12`) + SARADC (`0x00802c00`) | Analog IF | `lpfouttsten/lpfintsten/buftstselection` | Internal ATE/wafer mux only; not bonded to RP2350-wired pads. |

### 2. Hardware update cadence, GDMA, and `RXAVGMODE`

An on-chip ARM968E-S burst loop in instruction RAM (`0x3fe000`) timed
against 26 MHz Timer 0 (`0x00802a14`) measured:

- **RC AHB read rate:** 512 reads in `192.38 µs` (`0.376 µs/read`, **2.66 Msps**).
- **`0x010500f0` (`RXAVGIRD/RXAVGQRD`, `RXDCCALEN=1`):** updates every `273`
  reads = **`102.57 µs`** (`102.4 µs` nominal = 4,096 samples at 40 MHz →
  **9.765625 kSps**).
  - `RXAVGMODE=0` (`0x90000000`) outputs **signed complex I/Q averages**.
  - `RXAVGMODE=1` (`0xd0000000`) outputs **rectified `|I|, |Q|` magnitude averages**
    (verified by exact sign flips on negative DC offsets: `-214.6 → +213.7`,
    `-181.4 → +180.4`, `-144.2 → +143.0`) at the same `102.4 µs` cadence.
  - `RXHPFBYPASS=0` enables the hardware DC high-pass filter (`MeanI ≈ -3.7`,
    `MeanQ ≈ -1.3`).
- **`0x0105015c` (`adc_rssi`):** 15 transitions across 512 reads, every
  `34.13` reads = **`12.82 µs`** (`12.8 µs` nominal = 512 samples at 40 MHz →
  **78.125 kSps**).
- **GDMA (`0x00809000`):** channel 0 completed a 32-bit peripheral-to-memory
  transfer from `0x010500f0` to SRAM `0x00414000` (`ctrl 0x000f02a1 → 0x000f02a0`).

### 3. Quiet-band noise floor, ENOB, and SFDR (`2510 MHz`, `N = 128` unique samples)

Manual SPI gain sweep (`agcrxfeEn=0` in `TRX REG0x9`, `autorxifgen=0` in
`TRX REG0x7`, `RXAVGMODE=0`, `RXHPFBYPASS=1`), referenced to 12-bit signed
full-scale sine RMS (`2048 / √2 = 1448.15`):

| Setting (`LNA/I2V/LPF`, BW) | `RmsI` (LSB) | `RmsQ` (LSB) | Noise floor (dBFS) | ENOB | I/Q ratio | Worst non-DC spur (dBFS) |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| `MIN` (`0/0/0`, 20 MHz) | 0.00 | 0.49 | −72.38 | 11.73 | — | −82.67 |
| `LOW` (`1/1/4`, 20 MHz) | 0.47 | 0.54 | −69.09 | 11.18 | 0.862 | −79.02 |
| `MID` (`2/2/8`, 20 MHz) | 0.53 | 0.55 | −68.60 | 11.10 | 0.968 | −80.25 |
| `HIGH` (`3/3/12`, 20 MHz) | 5.31 | 3.17 | −50.40 | 8.08 | 1.678 | −60.30 |
| `MAX20` (`3/3/15`, 20 MHz) | 7.30 | 13.42 | −42.55 | 6.77 | 0.544 | −47.70 |
| `MAX40` (`3/3/15`, 40 MHz) | 6.26 | 13.67 | −42.69 | 6.80 | 0.458 | −48.57 |

### 4. Frequency tuning range and half-duplex limits

- **Stock synthesizer lock (`TRX REG0x5 chspi`, bits `[31:25]`):** sweeping
  `chspi = 0..127` (**2400–2527 MHz** in 1 MHz steps) held PLL lock
  (`RC_CNTL_STAT` bit 8 = `0`) across all 128 MHz (live ISM burst detected
  at `2456 MHz`, `adc_rssi = 1654` vs. 136 median floor).
- **Extended manual VCO cap-bank lock (`TRX REG0x2 manual_band=1`,
  `bandcal_spi` bits `[11:4]` + `TRX REG0x4 int_mode=1, Nint`):** extends
  physical VCO lock to **~325 MHz (`~2275–2600 MHz`)**:

  | `Nint` | Nominal RF (`Nint × 13 MHz`) | Locked `bandcal_spi` | Band context |
  | ---: | ---: | --- | --- |
  | 175 | ~2275 MHz | `208` | 13 cm amateur / S-band |
  | 184 | ~2392 MHz | `128`, `176` | Below 2.4 GHz ISM |
  | 187 | ~2431 MHz | `112` | 2.4 GHz ISM |
  | 195 | ~2535 MHz | `48`, `96` | Above `chspi` limit |
  | 200 | ~2600 MHz | `16` | 2.6 GHz (LTE Band 7) |

  No lock was observed at `Nint ≤ 170` (~2210 MHz) or `Nint ≥ 205` (~2665 MHz).
- **Half-duplex TDD:** forcing `FCH0TXEN=1` and `FCH0RXEN=1` with `lpen=1`
  and PA/switches disabled (`enpa=0, entxsw=0, enrxsw=0`) railed
  `RXAVGIRD/QRD` to `−2048, −2048` (`adc_rssi = 2872`), confirming that the
  shared analog LPF (`lpftrxsw`) and TRX power masks (`REG0xD` vs. `REG0xE`)
  preclude simultaneous TX-to-RX baseband loopback.

### 5. Undocumented register & SDR optimization probes

- **`TRX REG0x12 adc_cksel` (`0x010500c8` bits `[19:18]`) & `REG0x0F clkadc_sel`
  (`0x010500bc` bit 2):** all 8 combinations remained locked at **~9.766 kSps**,
  proving the `0x010500f0` decimator is clocked by the fixed 40 MHz digital
  RC/PHY clock rather than the analog ADC trim mux (`clk1_cksel1` exhibited
  the lowest sample-to-sample jitter).
- **`RC_BEKEN_REG0x3C` (`0x010500f0`) reserved bits `[27:24]`:** bits
  `[26:24]` are hardwired read-only `0` (no shorter decimation window). Bit
  27 (`RX_ATTEN_SWITCH_COEX`) is writable and engages an additional hardware
  RF front-end coex attenuator stage.
- **Hardware RX DC/IQ compensation tap point (`0x010500f8 RXCOMPEN`,
  `0x01050100 RXDCWR`):** enabling `RXCOMPEN=1` and writing large offsets to
  `0x01050100` did **not** alter `0x010500f0`, proving `RXAVGIRD/QRD` taps
  **before** digital `RXCOMPEN`. Therefore, **analog DCOC (`TRX REG0x6
  dcoci/dcocq` and `REG0x14..0x1B`)** is the correct hardware lever for
  pre-ADC DC nulling, while I/Q gain/phase imbalance is corrected in host DSP.
- **Analog LPF bandwidth narrowing (`TRX REG0x6 lpfcapcali/q`, `capcal_sel=1`):**
  sweeping `lpfcap` from `0 → 63` reduced wideband `adc_rssi` on a quiet
  channel from `187 → 179`, reducing out-of-band thermal noise entering the
  12-bit ADC.
- **Undocumented `MDM_STAT` (`0x0100006c..0x01000078`):** `0x0100006c`,
  `0x01000070`, and `0x01000074` latch per-packet RX metadata; `0x01000078`
  exposes a live signed 8-bit dBm AGC RSSI byte.
- **Undocumented `MDM_CFG` (`0x010008c0..0x010008fc`):** 16-word symmetric
  64-tap digital channel FIR filter / equalizer coefficient bank.
- **`AGC_RAM` (`0x0100a000`) & `PHY_ADC12B` (`0x01050190..0x010501a8`):**
  read back `0` while active (write-only / AGC-gated).
- **BLE power/clock & CTE (`0x00800114`, `0x00802010`, `0x00900980`):**
  clearing `0x00800114 = 0x00010000` and `0x00802010 &= ~0x3` unlocks
  `BLE_IP` (`0x0a000800`), `BLE_CORE` (`0x0a000f00`), writable CTE registers
  (`DFCURRENTPTR` `0x00900980`, `DFIFCNTL` `0x00900988 = 0x0c`), 16 KB
  Exchange RAM (`0x00910000`), and `BLE_XVR` (`0x0080b400`, chip ID `0x7231`).
  Reading `0x00900000` while `0x00802010` bit 1 is set stalls AHB until `CEN`
  reset.

### 6. Verified continuous bare-metal SDR streaming over RP2350 UART tunnel

A 192-byte bare-metal ARM968E-S streamer in ITCM (`0x003fe000`) configured
`UART1` (`P11` TX1 → RP2350 `GP10` → USB-CDC `/dev/ttyACM1`), forced Wi-Fi
RX on, and emitted 4-byte framed binary packets (`0xA5`, `I[11:4]`,
`I[3:0]|Q[11:8]`, `Q[7:0]`) on every `0x010500f0` update:

| Baud (`UART1_CONF`) | Duration | Bytes captured | Valid I/Q frames | Measured rate | Sync errors | Median FFT bin |
| --- | ---: | ---: | ---: | ---: | ---: | ---: |
| **460,800** (`0x0000371b`) | 1.500 s | 58,591 | 14,647 | **9.764 kSps** | 0 (`100.00%`) | −76.1 dBFS |
| **921,600** (`0x00001b1b`) | 1.000 s | 39,057 | 9,764 | **9.764 kSps** | 0 (`100.00%`) | −72.4 dBFS |

At **921,600 baud** (`92.1 kB/s` link capacity vs. `39.1 kB/s` I/Q payload),
the RP2350 PIO UART tunnel has >2.3× headroom for simultaneous 9.766 kSps
complex I/Q plus auxiliary RSSI/timestamp telemetry with zero dropped frames.

### 7. Breakthrough: Raw 2×12-bit ADC I/Q GDMA Burst Capture (12.6–25.2 MS/s) & 442 MHz S-Band Panorama

Deeper silicon probing of `SCTRL_DEBUG13` (`0x00800034`) and `SCTRL_DEBUG14_MODEM_BANK` (`0x00800038`) uncovered a **direct, undecimated raw RF ADC I/Q bus** that is readable by **GDMA (`0x00809000`)** into SRAM at full AHB burst speed:

- **Register setup:**
  - Force Wi-Fi RX ON (`0x01050000 |= 0x10`, `0x01050070 |= 0x2`) and enable GDMA clock (`0x00802008 &= ~(1 << 15)`).
  - Write `SCTRL_DEBUG13` (`0x00800034`):
    - **`SMPSOURCE = 5` (`0x00050000`)**: exposes packed signed 2×12-bit raw ADC I/Q on `0x00800038` (`I = s12(word >> 12)`, `Q = s12(word)`, `bits[31:24] = 0x2c`), tapping **before** digital `RXCOMPEN`/`RXDCWR`.
    - **`SMPSOURCE = 0`, `DBGMDMBANK0MUX = 21`, `DBGMDMBANK1MUX = 21` (`0x00001554`)**: exposes 2×12-bit modem front-end I/Q on `bits[12:1]` and `bits[28:17]` plus a 20 MHz strobe on bits 13 & 29 (`BANK0` is a 3-bit mux repeating mod 8; `BANK1` is a 5-bit mux).
    - **`SMPSOURCE = 4` (`0x00040000`)**: exposes a live 18-bit changing internal PHY/AGC bus (`bits[17:0]`).
  - Configure GDMA channel 0 (`0x00809000`) for fixed 32-bit source `0x00800038` → incrementing SRAM destination (`ctrl = ((bytes - 1) << 16) | 0x02a1`, up to 16,384 complex samples per transfer).
- **Measured GDMA, Dual-Channel Concurrent GDMA, DCO Overdrive & On-Chip DSP Rates (4,096 words timed against 26 MHz Timer 0):**

  | Clock Source & State Sequence | Nominal / Inferred MCLK | 1-Ch GDMA | 2-Ch Concurrent GDMA (`ch0+ch1`) | On-Chip ARM968E-S 16× I/Q Decimator | Duplicate Rate (Implied ADC Clock) |
  | --- | ---: | ---: | ---: | ---: | --- |
  | DPLL `MCLK_DIV = 5` (`0x1052`, default) | 80.0 MHz | **12.605 MS/s** | — | — | `0.00%` |
  | DPLL `MCLK_DIV = 4` (`0x1042`) | 96.0 MHz | **15.125 MS/s** | — | — | `0.00%` |
  | DPLL `MCLK_DIV = 3` (`0x1032`, spec max) | 120.0 MHz | **18.906 MS/s** | **25.637 MS/s** (+35.6%) | **18.258 MS/s** (`224.3 µs`) | `0.00%` |
  | DPLL `MCLK_DIV = 2` (`0x1022`; `DIV=1` clamps here) | 160.0 MHz | **25.200 MS/s** | **34.166 MS/s** (+35.6%) | **24.336 MS/s** (`168.3 µs`) | `0.00%` |
  | DCO Auto (`MCLK_MUX = 0`, `DCO_CNTI = 0x1FF`, `ICTRL = 3`) | ~235.6 MHz | **37.184 MS/s** | **50.448 MS/s** (+35.6%) | **35.906 MS/s** (`114.1 µs`) | `0.00%` (1-ch) |
  | **DCO Overdrive (`DCO_CNTI = 0x1FF`, `DCO_ICTRL = 5`)** | **~290 MHz** | **45.844 MS/s** | **62.169 MS/s** (+35.6%) | **44.263 MS/s** (`92.5 µs`) | `10.43%` (1-ch) / `34.02%` (2-ch) → **40.0–41.0 MHz ADC** |

  Key architectural findings from these state-sequences:
  - **DPLL divider clamp bypass:** `SCTRL_CONTROL` clamps `MCLK_DIV = 1` to `160 MHz` (`25.194 MS/s`). Switching `MCLK_MUX = 0` (internal DCO) and executing `sctrl_dco_cali` (`SCTRL_ANALOG_CTRL1` `0x0080005c`, `DCO_CNTI = 0x1FF`, `DCO_ICTRL = 3..5`) bypasses the 160 MHz clamp cleanly up to **~290 MHz** (`DCO_ICTRL = 7` exceeds the silicon ceiling and requires a CEN reset).
  - **Dual-channel round-robin GDMA pipelining:** launching `ch0` and `ch1` concurrently in round-robin (`0x008090dc = 0`) reading fixed `0x00800038` cuts effective latency from `19/3 = 6.333` cycles/word to **`4.68` cycles/word (+35.6% throughput across every clock)**, interleaving samples cleanly word-for-word (`ch0[k], ch1[k]`).
  - **Loss-free 40.000 MS/s ADC capture & real-time on-chip DSP:** at `DCO_ICTRL = 5`, 1-ch GDMA (`45.844 MS/s`, `10.43%` duplicates) and 2-ch GDMA (`62.169 MS/s`, `34.02%` duplicates) both oversample the **40.000 MHz** hardware RF ADC with zero missed ADC clock cycles. A 4-instruction/sample unrolled ARM968E-S `LDMIA` unpack+accumulate loop (`lsl #8`, `add asr #20`, `lsl #12`, `add asr #20`) processes **44.263 MS/s** (`92.5 µs` per 4,096 complex samples) — faster than the 40 MHz ADC itself, enabling programmable real-time on-chip CIC/boxcar decimation to arbitrary output rates.
- **Live RF verification:**
  - At `25.200–45.844 MS/s`, quiet-band noise exhibits a crisp **10–13.5 dB** analog 20 MHz LPF skirt (`−65.1 dBFS` stopband vs. `−51.6 dBFS` in-band); single-bit `TRX REG0x6/7/12` and `MDM_CFG0` flips did not widen the analog LPF beyond 20 MHz.
  - A single-sided RF tone scaled cleanly across all four capture regimes: `+6.984 MHz` (`bin +1513` @ `18.906 MS/s`) → `+6.983 MHz` (`bin +1135` @ `25.200 MS/s`) → `+6.985 MHz` (`bin +770` @ `37.158 MS/s`) → `+6.984 MHz` (`bin +624` @ `45.844 MS/s`), zero I/Q image.
  - Live Channel 6 (`2437 MHz`) capture recorded an over-the-air 20 MHz 802.11 OFDM packet (`−46 dBFS` flat-top across the middle 6/8 bands vs. `−67.5 dBFS` edges, **+21 dB SNR**).
- **Extended 442 MHz VCO Lock Range & Stitched S-Band Panorama:**
  - Single-bit and field fuzzing of `TRX REG0x0..REG0x4` identified exact control bits: `TRX REG0x2` (`0x01050088`) bit 3 = `manual_band`, bits `[11:4]` = `bandcal_spi`; `TRX REG0x4` (`0x01050090`) bit 14 = `int_mode`, bits `[26:19]` = `Nint` (`f_LO = Nint × 13 MHz`).
  - Fine `bandcal_spi = 255 → 0` sweeping extended continuous VCO lock from `325 MHz` (`2275–2600 MHz`) to **442 MHz (`2197–2639 MHz`, `Nint = 169..203`)**.
  - A live stitched complex FFT panorama using `SMPSOURCE = 5` + GDMA at `18.906 MS/s` (`1,024` samples/step, `18.46 kHz` RBW, overlapping `13 MHz` LO steps) independently certified true RF LO lock at **both** band edges via 40 MHz digital clock harmonics landing at **`2199.99 MHz`** (`55 × 40 MHz` at `Nint = 169, bc = 255`), `2239.93`, `2279.98`, `2360.00`, `2399.94`, and **`2640.00 MHz`** (`66 × 40 MHz` at `Nint = 203, bc = 0`) — confirming `±0.01–0.08 MHz` frequency accuracy across the full 442 MHz span.
  - **RX-only physical LC VCO tank bounds & lock-detector caveat:**
    - Pulling `TRX REG0x4[11:8] = 0xf` (`0x6 → 0xf`) shifts the VCO slightly lower, achieving closed-loop lock down to `Nint = 168` (`2184 MHz`, `bc = 255`, **455 MHz** total closed-loop span).
    - Direct harmonic tracking on open-loop railed VCO captures proved the true physical LC-tank limits of this BL2028N die: **floor `~2194.9 MHz`** (`2200.00 MHz` harmonic at `+5.12 MHz` when railed at `bc = 255`) and **ceiling `~2642.7 MHz`** (`2640.00 MHz` harmonic at `−2.68 MHz` when railed at `bc = 0`).
    - Setting `TRX REG0x1[7:4] = 0xc..0xf` (or `REG0x1[3:0] = 0xf`) widens/disables the `RC0` bit-8 lock-detector threshold so `Nint = 205..254` falsely reports `locked = 1` while the VCO actually remains railed at `~2642.7 MHz` — demonstrating that physical harmonic tracking is essential when fuzzing out-of-band PLL registers.
    - No alternate PFD (`26/52 MHz`) or LO divider (`÷4`) locked at `Nint = 45..122` across `TRX REG0x2`/`REG0x4` candidate bits (`T4` bits `3, 4, 9, 16, 17, 27, 28`; `T2` bit `31`), confirming that fundamental RX tuning is bounded by the LC VCO tank (`~2184–2643 MHz`). Strict RX-only `BLE_XVR` channel sweeps (`0x0080b494 = 0x2800`, `0x0080b490` ch `0..127`) remain active across `2400–2527 MHz`.
  - **DPLL detuning check (`SCTRL_ANALOG_CTRL5` `0x0080006c = 0x3b13b13b`):** toggling `SPI_TRIG_BIT` (`0x00800058` bit 19) with `0x30000000..0x48000000` left the DPLL locked at `480.00 MHz`, indicating that manual DPLL SDM override is gated by additional analog control bits.
