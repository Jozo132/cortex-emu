#!/usr/bin/env bash
# build.sh — Bare-metal WASM build for cortex-emu (Linux/macOS shortcut)
#
# Toolchain requirements:
#   apt install clang lld   (Debian/Ubuntu)
#   brew install llvm        (macOS)
#
# Usage:
#   ./wasm/build.sh                       # build → wasm/dist/cortex_emu.wasm
#   ./wasm/build.sh --clean               # clean then build
#   WASM_LD=wasm-ld-18 ./wasm/build.sh   # override linker binary
#
# Cross-platform alternative: npm run build  (uses scripts/build.js)

set -e

SCRIPT_DIR="$(cd "$(dirname "$0")" && pwd)"
REPO_DIR="$(cd "$SCRIPT_DIR/.." && pwd)"
OUT_DIR="$SCRIPT_DIR/dist"

# ── Tool selection ─────────────────────────────────────────────────────────
CLANG="${CLANG:-clang++}"
if [ -z "$WASM_LD" ]; then
    if command -v wasm-ld >/dev/null 2>&1; then
        WASM_LD=wasm-ld
    elif command -v wasm-ld-18 >/dev/null 2>&1; then
        WASM_LD=wasm-ld-18
    elif command -v wasm-ld-17 >/dev/null 2>&1; then
        WASM_LD=wasm-ld-17
    else
        echo "error: wasm-ld not found. Install llvm/lld." >&2
        exit 1
    fi
fi

# ── Parse arguments ────────────────────────────────────────────────────────
if [ "$1" = "--clean" ]; then
    rm -rf "$OUT_DIR"
fi
mkdir -p "$OUT_DIR"

# ── Source file list ───────────────────────────────────────────────────────
SOURCES=(
    "$REPO_DIR/src/emu_machine.c"
    "$REPO_DIR/src/emu_wcet.c"
    "$REPO_DIR/src/rp2350_device.c"
    "$REPO_DIR/src/rp2350_periph.c"
    "$REPO_DIR/src/rp2350_rv.c"
    "$REPO_DIR/src/ch32v003_device.c"
    "$REPO_DIR/src/ch32v003.c"
    "$REPO_DIR/src/esp32c3_device.c"
    "$REPO_DIR/src/esp32c3.c"
    "$REPO_DIR/src/ch32v307_device.c"
    "$REPO_DIR/src/ch32v307.c"
    "$REPO_DIR/src/esp8266_device.c"
    "$REPO_DIR/src/esp8266.c"
    "$REPO_DIR/src/esp32_device.c"
    "$REPO_DIR/src/esp32.c"
    "$REPO_DIR/src/backend_cortex_m.c"
    "$REPO_DIR/src/backend_riscv.c"
    "$REPO_DIR/src/cpu_riscv.c"
    "$REPO_DIR/src/backend_xtensa.c"
    "$REPO_DIR/src/backend_mcs51.c"
    "$REPO_DIR/src/backend_armv5.c"
    "$REPO_DIR/src/bl2028n.c"
    "$REPO_DIR/src/n76e003.c"
    "$REPO_DIR/src/n76e003_spi.c"
    "$REPO_DIR/src/n76e003_i2c.c"
    "$REPO_DIR/src/n76e003_uart.c"
    "$REPO_DIR/src/cpu_xtensa.c"
    "$REPO_DIR/src/cortex_emu.c"
    "$REPO_DIR/src/cpu_thumb16.c"
    "$REPO_DIR/src/cpu_thumb32.c"
    "$REPO_DIR/src/cpu_exceptions.c"
    "$REPO_DIR/src/periph_dispatch.c"
    "$REPO_DIR/src/periph_nvic_systick.c"
    "$REPO_DIR/src/periph_gpio.c"
    "$REPO_DIR/src/periph_rcc.c"
    "$REPO_DIR/src/periph_adc.c"
    "$REPO_DIR/src/periph_flash.c"
    "$REPO_DIR/src/periph_timers.c"
    "$REPO_DIR/src/periph_dma.c"
    "$REPO_DIR/src/periph_uart.c"
    "$REPO_DIR/src/periph_spi_i2c.c"
    "$REPO_DIR/src/periph_can.c"
    "$REPO_DIR/src/periph_misc.c"
    "$REPO_DIR"/third_party/softfloat/source/*.c
    "$SCRIPT_DIR/wasm_glue.c"
)

# ── Compile ────────────────────────────────────────────────────────────────
echo "Compiling with $CLANG --target=wasm32-undefined-undefined-wasm ..."
OBJECTS=()
for src in "${SOURCES[@]}"; do
    relative="${src#"$REPO_DIR/"}"
    obj="$OUT_DIR/${relative//\//_}.o"
    "$CLANG" \
        --target=wasm32-undefined-undefined-wasm \
        -x c -Wall -std=c11 -nostdlib -O3 -flto \
        -mbulk-memory -fvisibility=hidden \
        -I"$SCRIPT_DIR/include" \
        -I"$REPO_DIR/include" \
        -I"$REPO_DIR/src" \
        -I"$REPO_DIR/third_party/softfloat/include" \
        -c "$src" -o "$obj"
    OBJECTS+=("$obj")
done

# ── Link ───────────────────────────────────────────────────────────────────
echo "Linking with $WASM_LD ..."
"$WASM_LD" \
    --no-entry \
    --export-dynamic \
    --lto-O3 \
    "${OBJECTS[@]}" \
    -o "$OUT_DIR/cortex_emu.wasm"

# ── Clean up object files ─────────────────────────────────────────────────
rm -f "${OBJECTS[@]}"

SIZE=$(ls -lh "$OUT_DIR/cortex_emu.wasm" | awk '{print $5}')
echo "Built: $OUT_DIR/cortex_emu.wasm ($SIZE)"
