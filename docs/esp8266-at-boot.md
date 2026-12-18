# ESP8266 AT firmware boot qualification

The original 1 MiB ESP-01 flash dump starts with a legacy `E9` first-stage
image. Its second-stage image begins with an `EA` header at flash offset
`0x1000`. Keep the flash and mask ROM dumps local. The WCET tool can
load both directly and start at the hardware reset vector.

```sh
node scripts/wcet.cjs flash-dump.bin --mcu esp8266 \
  --esp8266-rom mask-rom.bin --cycles 200000 --json
```

In this mode, the positional image is raw SPI flash data. The report
records the reset entry and stops at the first CPU exception or backend
fault. The 64 KiB mask ROM used for qualification came from the ESP-01.
The installed Wi-Fi monitor supplied the ROM over UART with a verified
checksum for each 4 KiB block.

## Observed gaps

| Path | Observed behavior |
| --- | --- |
| LX106 ROM reset | The reset vector at `0x40000080` reaches `WITLB` (`40 63 50`) at `0x400000f9` and takes an illegal instruction exception after 28 modeled ticks. The ROM also contains `WDTLB` in the same reset setup. |
| RTC reset and boot straps | A diagnostic replay that bypassed the TLB writes read reset cause and boot state from `0x60000714` and `0x60000718`. The current model gives a zero-state boot banner. With captured hardware state the ROM printed `rst cause:2, boot mode:(3,6)`. |
| ROM SPI pin setup | After the flash-boot banner, `SelectSpiFunction` at `0x40004079` writes to the unmapped word `0x60000d48`. Its write semantics remain unverified. |
| SPI0 flash commands | At the first-stage entry, a diagnostic replay seeded the ROM flash descriptor and reached `SPI_read_status`. The command bit at `0x60000200` remained asserted and the ROM looped at `0x400043e4`. Boot needs command completion, status, and flash data delivery through the data words. |
| Chip identity | The application tests bit 15 of `0x3ff00058`. The connected unit returns it set. The emulator returns zero and the application reports `Firmware ONLY supports ESP8266!!!` when the flash read alone is supplied. The application also reads the adjacent identity words at `0x3ff00050`, `0x3ff00054`, and `0x3ff0005c`. |
| XIP cache control | With flash data and identity supplied, `Cache_Read_Enable` polls bit 1 and later bit 8 of DPORT `0x3ff0000c`. The current DPORT fallback discards the writes and reads zero. |
| Application RTC poll | With diagnostic cache acknowledgements, code executed from XIP and polled bits 0–1 of `0x60000728` at `0x40218be3`. The application stalled before the AT startup banner. |

The diagnostic substitutions locate further dependencies and supply no
timing evidence. This replay produced no AT command response or
calibrated WCET. First qualify ROM reset and flash boot, then reproduce
the application startup and UART command results before assigning
timing bounds to local commands or Wi-Fi activity.
