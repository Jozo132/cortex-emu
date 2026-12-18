# ESP8266 AT firmware boot qualification

The original 1 MiB ESP-01 flash dump starts with a legacy `E9` first-stage
image. Its second-stage image begins with an `EA` header at flash offset
`0x1000`. Keep the flash, mask ROM, and device identity local.

```sh
node scripts/wcet.cjs flash-dump.bin --mcu esp8266 \
  --esp8266-rom mask-rom.bin --esp8266-identity identity.json \
  --cycles 7000000 --json > boot-report.json
```

The positional file supplies raw SPI flash data. The optional identity JSON
contains `otp`, an array of four unsigned 32-bit words from addresses
`0x3ff00050` through `0x3ff0005c`, and `flashJedecId`, an unsigned
24-bit integer. Use the values from the board that supplied the image.
The tool starts at the CPU reset vector, drains UART, and records the
UART0 transcript in `boot.uart0`. On a CPU fault it reports the PC,
instruction bytes, and exception address in `boot.firstFault`.

## Verified boot

The stock image and mask ROM ran through the real reset and SPI0 boot
paths. The second-stage bootloader verified the loaded image and jumped to
`user1`. The app detected the 1 MiB flash by observing SPI address wrap,
read its existing factory data, and emitted `ready` on UART0 at
6,288,461 modeled ticks. Sending one `AT\r\n` request returned `OK`
at tick 6,306,084. The WCET CLI captured `ready` and no CPU faults within
a 7 million-tick budget. The profiler dropped events after reaching its
capacity, so the report remains inconclusive for WCET.

A RAM payload on the wired ESP-01 verified WITLB and WDTLB readback and
restored the selected region. The custom UART monitor also supplied the
64 KiB mask ROM, OTP words, JEDEC flash ID, and selected RTC and PHY
register samples. The AT image ran only in the emulator.

## Model limits

- The SPI0 model covers boot reads, ID and status commands, page program,
  sector erase, and NOR address aliasing. SPI latency is estimated.
- The RTC, baseband, and WDev boot paths combine register state with
  limited side effects. PLL calibration can still report timeouts.
  RF response, packet timing, and analog calibration remain unqualified.
- UART thresholds, interrupt delivery, and receive timeout support the
  AT exchange. The recorded ticks are emulator observations.
