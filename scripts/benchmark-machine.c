/* SPDX-License-Identifier: MIT
   Build benchmark_machine with CMake in Release mode. */
#include "cortex_emu_internal.h"
#include <stdio.h>
#include <time.h>

int main(void) {
    static const uint8_t rom[0x8000] = {[0x10] = 0xfe, [0x11] = 0xe7};
    for (unsigned run = 0; run < 6; ++run) {
        cortex_emu_t *emu = cortex_emu_create();
        if (!emu || cortex_emu_configure_rp2350(emu, 4u << 20) || cortex_emu_load_rp2350_rom(emu, rom, sizeof(rom))) return 1;
        cortex_emu_load_flash(emu, 0, 0x20001000u);
        cortex_emu_load_flash(emu, 4, 0x10000009u);
        cortex_emu_load_flash(emu, 8, 0xe7fee7feu);
        cortex_emu_reset(emu);
        if (cortex_emu_start_rp2350_core1(emu, 0x11)) return 1;
        clock_t start = clock();
        unsigned steps = 0;
        for (; steps < 1000000 && cortex_emu_step(emu); ++steps) {
        }
        double seconds = (double)(clock() - start) / CLOCKS_PER_SEC;
        if (steps != 1000000 || !cortex_emu_get_rp2350_instructions(emu, 1)) return 1;
        if (run)
            printf("run=%u steps=%u seconds=%.6f Msteps/s=%.3f owner_bytes=%zu core1_bytes=%zu shared_extra_bytes=%zu\n", run, steps,
                   seconds, steps / seconds / 1e6, sizeof(*emu) + CORTEX_EMU_MEM_SIZE, sizeof(*emu) + CORTEX_EMU_MEM_SIZE,
                   (size_t)emu->flash_size + emu->sram_size + sizeof(rp2350_device_t));
        cortex_emu_destroy(emu);
    }
    return 0;
}
