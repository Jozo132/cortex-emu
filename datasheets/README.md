# Local MCU Datasheets and Reference Manuals

This directory stores local copies of vendor datasheets and reference manuals used to author and audit the MCU support matrix in [coverage/mcu-matrix.json](../coverage/mcu-matrix.json).

All `.pdf`, `.zip`, `.txt`, and `.bin` files in this folder are gitignored.

## Populating local datasheets

Run from the repository root:

```sh
node scripts/fetch-datasheets.cjs
```

Or place vendor PDFs manually using the filenames listed in [coverage/mcu-matrix.json](../coverage/mcu-matrix.json):

- `stm32c011-ds13866.pdf`, `stm32c0-rm0490.pdf`
- `stm32f103c8-ds5319.pdf`, `stm32f103-rm0008.pdf`
- `stm32f401rc-ds9716.pdf`, `stm32f401-rm0368.pdf`
- `mm32f0010-ds.pdf`, `mm32f0010-um.pdf`
- `rp2350-datasheet.pdf`
