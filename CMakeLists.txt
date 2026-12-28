cmake_minimum_required(VERSION 3.10)
project(cortex_emu C)

set(CMAKE_C_STANDARD 99)
set(CMAKE_C_STANDARD_REQUIRED ON)

set(SOURCES
    src/emu_machine.c
    src/emu_wcet.c
    src/rp2350_device.c
    src/rp2350_periph.c
    src/rp2350_rv.c
    src/ch32v003_device.c
    src/ch32v003.c
    src/esp32c3_device.c
    src/esp32c3.c
    src/ch32v_v4_device.c
    src/ch32v_v4.c
    src/esp8266_device.c
    src/esp8266.c
    src/esp32_device.c
    src/esp32.c
    src/backend_cortex_m.c
    src/backend_riscv.c
    src/cpu_riscv.c
    src/backend_xtensa.c
    src/backend_mcs51.c
    src/backend_armv5.c
    src/bl2028n.c
    src/n76e003.c
    src/n76e003_spi.c
    src/n76e003_i2c.c
    src/n76e003_uart.c
    src/cpu_xtensa.c
    src/cortex_emu.c
    src/cpu_thumb16.c
    src/cpu_thumb32.c
    src/cpu_exceptions.c
    src/periph_dispatch.c
    src/periph_nvic_systick.c
    src/periph_gpio.c
    src/periph_rcc.c
    src/periph_adc.c
    src/periph_flash.c
    src/periph_timers.c
    src/periph_dma.c
    src/periph_uart.c
    src/periph_spi_i2c.c
    src/periph_can.c
    src/periph_misc.c
    src/periph_nrf52840.c
    src/periph_w600.c
)


set(SOFTFLOAT_SOURCES
    third_party/softfloat/source/f32_add.c
    third_party/softfloat/source/f32_div.c
    third_party/softfloat/source/f32_mul.c
    third_party/softfloat/source/f32_mulAdd.c
    third_party/softfloat/source/f32_sqrt.c
    third_party/softfloat/source/f32_sub.c
    third_party/softfloat/source/f32_to_i32.c
    third_party/softfloat/source/f32_to_ui32.c
    third_party/softfloat/source/i32_to_f32.c
    third_party/softfloat/source/s_addMagsF32.c
    third_party/softfloat/source/s_approxRecipSqrt32_1.c
    third_party/softfloat/source/s_approxRecipSqrt_1Ks.c
    third_party/softfloat/source/s_countLeadingZeros8.c
    third_party/softfloat/source/s_countLeadingZeros32.c
    third_party/softfloat/source/s_countLeadingZeros64.c
    third_party/softfloat/source/s_normRoundPackToF32.c
    third_party/softfloat/source/s_mulAddF32.c
    third_party/softfloat/source/s_normSubnormalF32Sig.c
    third_party/softfloat/source/s_propagateNaNF32UI.c
    third_party/softfloat/source/s_roundPackToF32.c
    third_party/softfloat/source/s_roundToI32.c
    third_party/softfloat/source/s_roundToUI32.c
    third_party/softfloat/source/s_shiftRightJam32.c
    third_party/softfloat/source/s_shiftRightJam64.c
    third_party/softfloat/source/s_shortShiftRightJam64.c
    third_party/softfloat/source/s_subMagsF32.c
    third_party/softfloat/source/softfloat_raiseFlags.c
    third_party/softfloat/source/softfloat_state.c
    third_party/softfloat/source/ui32_to_f32.c
)
add_library(cortex_emu STATIC ${SOURCES} ${SOFTFLOAT_SOURCES})
option(CORTEX_EMU_RELEASE_IPO "Enable supported interprocedural optimization for native Release builds" ON)
if(CORTEX_EMU_RELEASE_IPO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT CORTEX_EMU_IPO_SUPPORTED OUTPUT CORTEX_EMU_IPO_ERROR)
    if(CORTEX_EMU_IPO_SUPPORTED)
        set_property(TARGET cortex_emu PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    endif()
endif()
target_include_directories(cortex_emu PUBLIC include PRIVATE src third_party/softfloat/include)

add_executable(cortex_emu_test tests/test_basic.c)
target_link_libraries(cortex_emu_test cortex_emu)
target_include_directories(cortex_emu_test PRIVATE include src)
if(MSVC)
    target_compile_options(cortex_emu PRIVATE /W4)
    target_compile_options(cortex_emu_test PRIVATE /W4)
else()
    target_compile_options(cortex_emu PRIVATE -Wall -Wextra -Wno-unused-parameter)
    target_compile_options(cortex_emu_test PRIVATE -Wall -Wextra -Wno-unused-parameter)
endif()

add_executable(emu_machine_test tests/test_machine.c)
target_link_libraries(emu_machine_test PRIVATE cortex_emu)
add_executable(riscv_test tests/test_riscv.c)
target_link_libraries(riscv_test PRIVATE cortex_emu)
add_executable(mcs51_test tests/test_mcs51.c)
add_executable(armv5_test tests/test_armv5.c)
target_link_libraries(armv5_test PRIVATE cortex_emu)
target_link_libraries(mcs51_test PRIVATE cortex_emu)
add_executable(xtensa_test tests/test_xtensa.c)
target_link_libraries(xtensa_test PRIVATE cortex_emu)
add_executable(benchmark_machine EXCLUDE_FROM_ALL scripts/benchmark-machine.c)
target_link_libraries(benchmark_machine PRIVATE cortex_emu)
if(CORTEX_EMU_RELEASE_IPO AND CORTEX_EMU_IPO_SUPPORTED)
    set_property(TARGET benchmark_machine PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif()
target_include_directories(benchmark_machine PRIVATE include src third_party/softfloat/include)

enable_testing()
add_test(NAME cortex_emu_basic COMMAND cortex_emu_test)
add_test(NAME emu_machine COMMAND emu_machine_test)
add_test(NAME riscv COMMAND riscv_test)
add_test(NAME mcs51 COMMAND mcs51_test)
add_test(NAME armv5 COMMAND armv5_test)
add_test(NAME xtensa COMMAND xtensa_test)

# ── WebAssembly build ──────────────────────────────────────────────────────
# The WASM build uses a bare-metal LLVM pipeline (clang++ + wasm-ld, not Emscripten).
# Cross-platform:  npm run build       → wasm/dist/cortex_emu.wasm
# Linux/macOS:     bash wasm/build.sh  → same output
#
# Compile: clang++ --target=wasm32-undefined-undefined-wasm -std=c++11 -nostdlib -O3 -flto
# Link:    wasm-ld --no-entry --export-dynamic --allow-undefined --lto-O3
