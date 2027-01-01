/* SPDX-License-Identifier: MIT */
#include "emu_machine.h"
#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static void write(emu_machine_t *m, uint32_t addr, uint32_t word) {
    uint64_t value = word;
    assert(emu_machine_access(m, 0, EMU_WRITE, addr, 4, &value) == EMU_OK);
}

static void wake_radio_domains(emu_machine_t *m) {
    write(m, 0x80010c, 0x00010001u); // Wake Wi-Fi MAC and Modem/AGC/MPB power domains
    write(m, 0x800114, 0x00010000u); // Wake BLE power domain
    write(m, 0x802010, 0u);          // Ungate BLE clock
}

static uint32_t reg(emu_machine_t *m, unsigned index) {
    uint64_t value;
    assert(emu_machine_register_read(m, 0, index, &value) == EMU_OK);
    return (uint32_t)value;
}

static emu_execution_event_t next(emu_machine_t *m) {
    emu_execution_event_t event;
    assert(emu_machine_step(m, &event) == EMU_OK && event.outcome == EMU_INSN);
    return event;
}

static void thumb_pc_write(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    write(m, 0, 0xe12fff10); // BX r0
    write(m, 4, 0x449f46c0); // ADD pc,r3 at 6, PC operand is 10
    write(m, 12, 0x46f746c0); // MOV pc,lr at 14
    assert(emu_machine_register_write(m, 0, 0, 7) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 3, 5) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 14, 20) == EMU_OK);
    assert(next(m).next_address == 6);
    uint32_t flags = reg(m, 16);
    assert(next(m).next_address == 14 && reg(m, 16) == flags);
    assert(next(m).next_address == 20 && reg(m, 16) == flags && (flags & 32));
    emu_machine_destroy(m);
}

static void interwork(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    write(m, 0, 0xe3a00011);  // MOV r0,#17
    write(m, 4, 0xe12fff10);  // BX r0
    write(m, 16, 0x300120ff); // MOVS r0,#255, ADDS r0,#1
    write(m, 20, 0x47702800); // CMP r0,#0, BX lr
    assert(emu_machine_add_armv5(m, 1, 0) == 0);
    assert(emu_machine_register_write(m, 0, 14, 32) == EMU_OK);
    next(m);
    assert(next(m).next_address == 16 && (reg(m, 16) & 32));
    assert(next(m).length == 2);
    next(m);
    assert(reg(m, 0) == 256);
    next(m);
    assert(next(m).next_address == 32 && !(reg(m, 16) & 32));
    emu_execution_event_t trap;
    write(m, 32, 0xe7f000f0);
    assert(emu_machine_step(m, &trap) == EMU_OK && trap.outcome == EMU_TRAP);
    assert(emu_machine_step(m, &trap) == EMU_BUSY);
    emu_machine_destroy(m);
}

static uint32_t read_word(emu_machine_t *m, uint32_t address) {
    uint64_t value;
    assert(emu_machine_access(m, 0, EMU_READ, address, 4, &value) == EMU_OK);
    return (uint32_t)value;
}

static void timer_clock_profile(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    assert(emu_bl2028n_timer_profile(m, 2) == EMU_INVALID);
    assert(emu_bl2028n_timer_profile(m, EMU_BL2028N_TIMERS_CUCO_Z6_N) == EMU_OK);
    write(m, 0, 0xeafffffe);
    write(m, 0x802008, 1u << 21);
    write(m, 0x802a00, 100);
    write(m, 0x802a0c, 1);
    write(m, 0x802a10, 1);
    assert(read_word(m, 0x802a10) == 1 && read_word(m, 0x802a14) == 0);
    assert(emu_machine_run(m, 20) == EMU_OK);
    assert(read_word(m, 0x802a10) == 0 && read_word(m, 0x802a14) == 2);
    write(m, 0x802a40, 100);
    write(m, 0x802a4c, 9); // channel 3, divide by two
    write(m, 0x802a50, 1);
    assert(emu_bl2028n_timer_accesses(m) == 3);
    assert(emu_bl2028n_timer_profile(m, EMU_BL2028N_TIMERS_NOMINAL) == EMU_BUSY);
    assert(emu_machine_run(m, 10000) == EMU_OK);
    assert(read_word(m, 0x802a50) == 1 && read_word(m, 0x802a54) == 0);
    write(m, 0x802a50, 5); // a busy request retains the original channel
    assert(emu_machine_run(m, 20000) == EMU_OK && read_word(m, 0x802a50) == 1);
    write(m, 0x802008, 0);
    assert(emu_machine_run(m, 30000) == EMU_OK && read_word(m, 0x802a50) == 1);
    assert(emu_machine_run(m, 40000) == EMU_OK);
    assert(read_word(m, 0x802a50) == 0 && read_word(m, 0x802a54) == 2);
    assert(emu_machine_reset(m) == EMU_OK && emu_bl2028n_timer_accesses(m) == 0);
    write(m, 0x802a50, 1);
    assert(read_word(m, 0x802a50) == 1);
    emu_machine_destroy(m);
}

static void dma_partial_word(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    write(m, 0, 0xeafffffe);
    write(m, 0x802008, 1u << 15); // Audio power-down is independent of GDMA.
    write(m, 0x3facc4, 0x44332211);
    write(m, 0x3facc8, 0x88776655);
    write(m, 0x41ed78, 0xaaaaaaaa);
    write(m, 0x809004, 0x41ed74);
    write(m, 0x809008, 0x3facc6);
    write(m, 0x809000, 0x513a1);
    for (unsigned i = 0; i < 4; i++) next(m);
    assert(!read_word(m, 0x8090c0));
    assert(read_word(m, 0x41ed74) == 0x66554433 && read_word(m, 0x41ed78) == 0xaaaa8877);
    write(m, 0x809004, 0x42fffc);
    uint64_t ctrl = 0x513a1;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x809000, 4, &ctrl) == EMU_FAULT);
    emu_machine_destroy(m);
}

static void dma_concurrent(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    write(m, 0, 0xeafffffe);
    // Replay the 18 isolated DTCM transfers from the JTAG campaign.
    for (unsigned mode = 0; mode < 18; ++mode) {
        unsigned ch = mode % 6, width = mode / 6, state = 0x7231c + mode;
        unsigned base = 0x809000 + 32 * ch;
        for (unsigned i = 0; i < 16; ++i) {
            state = state * 1664525u + 1013904223u;
            write(m, 0x401900 + i * 4, state & 0x7fffffffu);
        }
        for (unsigned i = 0; i < 32; ++i) write(m, 0x401980 + i * 4, 0xeeeeeeee);
        unsigned beats = 1 + ((state >> 24) % 16);
        unsigned ctrl = (((beats << width) - 1) << 16) | (width * 0x50) | 0x301;
        write(m, 0x802008, 0);
        write(m, base + 4, 0x401980);
        write(m, base + 8, 0x401900);
        write(m, base, ctrl);
        for (unsigned i = 0; i < 16; ++i) next(m);
        assert(read_word(m, base) == ctrl - 1 && read_word(m, 0x8090e0) == ch << 16);
        for (unsigned i = 0; i < 32; ++i) {
            unsigned mask = width == 0 ? 255 : width == 1 ? 65535 : 0xffffffffu;
            if (i >= beats) mask = 0;
            unsigned expected = 0xeeeeeeee;
            if (mask) expected = (read_word(m, 0x401900 + i * 4) & mask) | (expected & ~mask);
            assert(read_word(m, 0x401980 + i * 4) == expected);
        }
    }
    // Alternate CPU MMIO and DTCM reads during the concurrent sweep.
    write(m, 0, 0xe5901000);
    write(m, 4, 0xe5923000);
    write(m, 8, 0xeafffffc);
    assert(emu_machine_register_write(m, 0, 0, 0x800000) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 2, 0x400000) == EMU_OK);
    unsigned seed = 0x7231c;
    for (unsigned trial = 0; trial < 64; ++trial) {
        // All channels are armed before the next simulated tick.
        write(m, 0x8090dc, trial & 1);
        unsigned sizes[6];
        for (unsigned ch = 0; ch < 6; ++ch) {
            unsigned base = 0x809000 + 32 * ch;
            unsigned src = 0x400000 + ch * 256;
            seed = seed * 1664525u + 1013904223u;
            sizes[ch] = 4 * (2 + ((seed >> 16) % 63));
            for (unsigned i = 0; i < sizes[ch]; i += 4) {
                seed = seed * 1664525u + 1013904223u;
                write(m, src + i, seed);
                write(m, src + 0x1000 + i, ~seed);
            }
            unsigned width = ch < 4 ? (trial + ch) % 3 : 0;
            write(m, base + 4, ch < 4 ? src + 0x1000 : 0x80210c + (ch - 4) * 256);
            write(m, base + 8, src);
            write(m, base + 28, ch < 4 ? 0 : ch << 4);
            unsigned length = (sizes[ch] / 4) << width;
            write(m, base, ((length - 1) << 16) | (seed & 0x3000) | (width * 0x50) | (ch < 4 ? 0x307 : 0x107));
        }
        assert(read_word(m, 0x8090c0) == ((sizes[0] / 4) << (trial % 3)));
        write(m, 0x802008, 0);
        emu_bus_timing_t waits = {.mmio_wait_states = seed & 15, .sram_wait_states = (seed >> 4) & 7,
            .flash_wait_states = (seed >> 7) & 7, .dma_contention_cycles = (seed >> 10) & 31};
        assert(emu_machine_set_bus_timing(m, &waits) == EMU_OK);
        for (unsigned i = 0; i < 512; i++) next(m);
        assert(reg(m, 1) == 0x7231c && reg(m, 3) == read_word(m, 0x400000));
        assert((read_word(m, 0x8090e0) & 0x3f3f) == 0x3f3f && read_word(m, 0x802048) == 0x8000);
        for (unsigned ch = 0; ch < 6; ++ch) {
            unsigned src = 0x400000 + ch * 256;
            assert(read_word(m, 0x8090c0 + 4 * ch) == 0);
            if (ch < 4) {
                unsigned masks[] = {255, 65535, 0xffffffffu};
                unsigned mask = masks[(trial + ch) % 3];
                for (unsigned i = 0; i < sizes[ch]; i += 4)
                    assert((read_word(m, src + i) ^ ~mask) == read_word(m, src + 0x1000 + i));
            } else {
                assert((emu_bl2028n_tx(m, ch - 4) & 255) == (read_word(m, src + sizes[ch] - 4) & 255));
            }
        }
        write(m, 0x8090e0, 0x3f3f);
        assert(read_word(m, 0x802048) == 0);
    }
    emu_machine_destroy(m);
}

static void startup_registers(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m && read_word(m, 0x800040) == 0x3c000000);
    write(m, 0x80012c, 42);
    assert(read_word(m, 0x80012c) == 0x14f);
    write(m, 0x80012c, 0xa5c0002a);
    assert(read_word(m, 0x80012c) == 42);
    write(m, 0x800074, 0x301);
    assert(read_word(m, 0x800074) == 0x300 && read_word(m, 0x800078) == 0x100);
    uint64_t program = 3;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x800074, 4, &program) == EMU_FAULT);
    write(m, 0x1050000, 9);
    assert(read_word(m, 0x1050000) == 0x40009);
    write(m, 0x802830, 0x78);
    assert(read_word(m, 0x802830) == 0);
    write(m, 0x802214, 0xffffffff);
    assert(read_word(m, 0x802214) == 0);
    assert(emu_machine_reset(m) == EMU_OK && read_word(m, 0x80012c) == 0x14f);
    emu_machine_destroy(m);
}

static void downloader_sweep(void) {
    // Replay the register order and input modes against the downloader profile.
    static const struct { uint32_t base, words[29]; unsigned count; } ranges[] = {
        {0x800000, {0x7231c, 0x20521029, 0x1400001, 0x1ff}, 4},
        {0x802000, {0x41, 0, 0xfffebe, 0x1ffff, 2}, 7},
        {0x802040, {1, 1}, 2},
        {0x802800, {0x28, 0x28, 0, 0, 0, 0, 0x28, 0x28, 0x28, 0x28, 0x7c, 0x78, 0, 0,
                    0x28, 0x28, 0x28, 0x28, 0, 0, 0x68, 0x78, 0x68, 0x68, 0x28, 0, 0x28, 0, 0x28}, 29},
        {0x802880, {0}, 2}, {0x8028b8, {0x5500}, 2},
        {0x802100, {0xe01b, 0x5540}, 2}, {0x802200, {0}, 2},
        {0x802a00, {0}, 4}, {0x802a40, {0}, 4},
    };
    static const uint32_t seeds[] = {0x7231c, 0x20521029, 0x15968001};
    static const unsigned pins[] = {20, 21, 22, 23, 24, 26, 6, 7, 8, 9, 14, 15, 16, 17, 28};
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    for (unsigned s = 0; s < 3; ++s) {
        struct { uint32_t address, value; } reads[58];
        unsigned count = 0;
        for (unsigned r = 0; r < sizeof ranges / sizeof ranges[0]; ++r) {
            for (unsigned i = 0; i < ranges[r].count; ++i) {
                assert(count < 58);
                reads[count].address = ranges[r].base + 4 * i;
                reads[count++].value = ranges[r].words[i];
            }
        }
        assert(count == 58);
        uint32_t seed = seeds[s];
        while (count) {
            seed = seed * 1664525u + 1013904223u;
            unsigned i = seed % count;
            assert(read_word(m, reads[i].address) == reads[i].value);
            --count;
            memmove(&reads[i], &reads[i + 1], (count - i) * sizeof reads[0]);
        }
        for (unsigned p = 0; p < sizeof pins / sizeof pins[0]; ++p) {
            uint32_t address = 0x802800 + 4 * pins[p];
            uint32_t original = read_word(m, address);
            for (unsigned i = 0; i < 8; ++i) {
                seed = seed * 1664525u + 1013904223u;
                uint32_t mode = seed >> 31 ? 0x3c : 0x2c;
                write(m, address, mode);
                assert((read_word(m, address) & 0x7e) == mode);
            }
            write(m, address, original);
            assert(read_word(m, address) == original);
        }
    }
    emu_machine_destroy(m);
}

static void downloader(void) {
    emu_machine_t *m = emu_bl2028n_create(120000000, 0x10000);
    assert(m);
    uint64_t value;
    assert(emu_machine_access(m, 0, EMU_READ, 0x800000, 4, &value) == EMU_OK && value == 0x7231c);
    assert(emu_machine_access(m, 0, EMU_READ, 0x8028b8, 4, &value) == EMU_OK && value == 0x5500);
    assert(emu_machine_access(m, 0, EMU_READ, 0x8028bc, 4, &value) == EMU_OK && value == 0);
    assert(emu_machine_access(m, 0, EMU_READ, 0x80285c, 4, &value) == EMU_OK && value == 0x68);
    assert(emu_bl2028n_inputs(m, 1u << 23) == EMU_OK);
    assert(emu_bl2028n_inputs(m, 1u << 2) == EMU_INVALID);
    write(m, 0x10000, 0xe5901000); // LDR r1,[r0]
    write(m, 0x10004, 0xe2111001); // ANDS r1,r1,#1
    write(m, 0x10008, 0x15821000); // STRNE r1,[r2]
    write(m, 0x1000c, 0xe5934000); // LDR r4,[r3]
    assert(emu_machine_register_write(m, 0, 0, 0x80285c) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 2, 0x80220c) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 3, 0x400000) == EMU_OK);
    emu_bus_timing_t timing = {.flash_wait_states = 1, .sram_wait_states = 2, .mmio_wait_states = 5, .dma_contention_cycles = 3};
    assert(emu_machine_set_bus_timing(m, &timing) == EMU_OK);
    assert(next(m).cycles == 12 && reg(m, 1) == 0x69);
    assert(next(m).cycles == 2);
    assert(next(m).cycles == 11 && emu_bl2028n_tx(m, 1) == 0x101);
    assert(next(m).cycles == 9);
    assert(emu_machine_reset(m) == EMU_OK && emu_bl2028n_tx(m, 1) == 0);
    emu_machine_destroy(m);
}

static void thumb_alu(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    write(m, 0, 0x41981e43); // SUBS r3,r0,#1, SBCS r0,r3
    write(m, 4, 0x2b0056d3); // LDRSB r3,[r2,r3], CMP r3,#0
    write(m, 8, 0x4090); // LSLS r0,r2
    write(m, 32, 0x80);
    assert(emu_machine_add_armv5(m, 1, 1) == 0);
    assert(emu_machine_register_write(m, 0, 0, 1) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 2, 32) == EMU_OK);
    next(m);
    next(m);
    assert(reg(m, 0) == 1 && reg(m, 3) == 0);
    next(m);
    assert(reg(m, 3) == 0xffffff80);
    next(m);
    next(m);
    assert(reg(m, 0) == 0 && (reg(m, 16) >> 29) == 3);
    emu_machine_destroy(m);
}

static void startup(void) {
    emu_machine_t *m = emu_bl2028n_create(26000000, 0x10000);
    assert(m);
    const uint32_t program[] = {
        0xe10f0000, 0xe3c0001f, 0xe380001f, 0xe121f000, // select System bank
        0xe92d4001, 0xe8bd8001,                         // push r0,lr and pop r0,pc
        0xeafffffe,
    };
    for (unsigned i = 0; i < 7; ++i) write(m, 0x10000 + 4 * i, program[i]);
    assert(emu_machine_register_write(m, 0, 13, 0x401000) == EMU_OK);
    for (unsigned i = 0; i < 4; ++i) next(m);
    assert(reg(m, 16) == 0xdf && reg(m, 13) == 0);
    assert(emu_machine_register_write(m, 0, 13, 0x402000) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 14, 0x10018) == EMU_OK);
    assert(next(m).mem_ops == 2 && reg(m, 13) == 0x401ff8);
    assert(next(m).next_address == 0x10018 && reg(m, 13) == 0x402000);
    write(m, 0x802a08, 7);
    write(m, 0x802a0c, 4);
    for (unsigned i = 0; i < 3; ++i) next(m);
    write(m, 0x802a10, 9);
    uint64_t value;
    assert(emu_machine_access(m, 0, EMU_READ, 0x802a14, 4, &value) == EMU_OK && value == 2);
    assert(emu_machine_access(m, 0, EMU_READ, 0x802a0c, 4, &value) == EMU_OK && value == 0x204);
    write(m, 0x802a0c, 0x204);
    assert(emu_machine_access(m, 0, EMU_READ, 0x802a0c, 4, &value) == EMU_OK && value == 4);
    emu_machine_destroy(m);
}

static void calibrated_reads(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0x3fe000);
    assert(m);
    write(m, 0x3fe000, 0xe5902000);
    write(m, 0x3fe004, 0xe5913000);
    assert(emu_machine_register_write(m, 0, 0, 0x10000) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 1, 0x802800) == EMU_OK);
    assert(emu_bl2028n_timing(m, EMU_BL2028N_FIRST_PASS) == EMU_OK);
    assert(next(m).cycles == 268);
    assert(next(m).cycles == 6);
    assert(emu_machine_reset(m) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 0, 0x401900) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 1, 0x802800) == EMU_OK);
    assert(next(m).cycles == 1);
    assert(next(m).cycles == 7);
    assert(emu_bl2028n_timing(m, 3) == EMU_INVALID);
    emu_machine_destroy(m);
}

static void multiply(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    assert(emu_machine_add_armv5(m, 1, 0) == 0);
    write(m, 0, 0xe0130190);  // MULS r3,r0,r1
    write(m, 4, 0xe0332190);  // MLAS r3,r0,r1,r2
    write(m, 8, 0xe0932190);  // UMULLS r2,r3,r0,r1
    write(m, 12, 0xe0b32190); // UMLALS r2,r3,r0,r1
    write(m, 16, 0xe0d32190); // SMULLS r2,r3,r0,r1
    write(m, 20, 0xe0f32190); // SMLALS r2,r3,r0,r1
    assert(emu_machine_register_write(m, 0, 0, 0xffffffffu) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 1, 2) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 2, 2) == EMU_OK);
    assert(next(m).insn_class == EMU_INSN_MUL_DIV && reg(m, 3) == 0xfffffffeu);
    next(m);
    assert(reg(m, 3) == 0 && (reg(m, 16) >> 30) == 1);
    next(m);
    assert(reg(m, 2) == 0xfffffffeu && reg(m, 3) == 1);
    next(m);
    assert(reg(m, 2) == 0xfffffffcu && reg(m, 3) == 3);
    next(m);
    assert(reg(m, 2) == 0xfffffffeu && reg(m, 3) == 0xffffffffu);
    next(m);
    assert(reg(m, 2) == 0xfffffffcu && reg(m, 3) == 0xffffffffu && (reg(m, 16) >> 30) == 2);
    emu_machine_destroy(m);
}

static void register_shifts(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    assert(emu_machine_add_armv5(m, 1, 0) == 0);
    assert(emu_machine_register_write(m, 0, 0, 0x80000001u) == EMU_OK);
    const uint32_t counts[] = {32, 33, 256};
    const uint32_t results[][4] = {
        {0, 0, 0xffffffffu, 0x80000001u},
        {0, 0, 0xffffffffu, 0xc0000000u},
        {0x80000001u, 0x80000001u, 0x80000001u, 0x80000001u},
    };
    for (unsigned i = 0; i < 3; ++i) {
        assert(emu_machine_register_write(m, 0, 1, counts[i]) == EMU_OK);
        for (unsigned kind = 0; kind < 4; ++kind) {
            write(m, reg(m, 15), 0xe1b02110u | (kind << 5)); // MOVS r2,r0,shift r1
            next(m);
            assert(reg(m, 2) == results[i][kind]);
            assert(((reg(m, 16) >> 29) & 1) == (i != 1 || kind >= 2));
        }
    }
    emu_machine_destroy(m);
}

static void halfword_transfers(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    assert(emu_machine_add_armv5(m, 1, 0) == 0);
    write(m, 0, 0xe1e011b2);  // STRH r1,[r0,#18]!
    write(m, 4, 0xe0d020f2);  // LDRSH r2,[r0],#2
    write(m, 8, 0xe11030b4);  // LDRH r3,[r0,-r4]
    write(m, 12, 0xe15050d1); // LDRSB r5,[r0,#-1]
    assert(emu_machine_register_write(m, 0, 0, 32) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 1, 0x12348001) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 4, 2) == EMU_OK);
    assert(next(m).insn_class == EMU_INSN_STORE && reg(m, 0) == 50);
    assert(next(m).insn_class == EMU_INSN_LOAD && reg(m, 0) == 52 && reg(m, 2) == 0xffff8001u);
    next(m);
    next(m);
    assert(reg(m, 3) == 0x8001 && reg(m, 5) == 0xffffff80u);
    emu_machine_destroy(m);
}

static void saved_status(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    assert(emu_machine_add_armv5(m, 1, 0) == 0);
    write(m, 20, 0xe16f5f13); // CLZ r5,r3
    write(m, 24, 0xe16f4f14); // CLZ r4,r4
    write(m, 0, 0xe16ff000);  // MSR SPSR_fsxc,r0
    write(m, 4, 0xe121f001);  // MSR CPSR_c,r1 (IRQ)
    write(m, 8, 0xe14f3000);  // MRS r3,SPSR
    write(m, 12, 0xe121f002); // MSR CPSR_c,r2 (SVC)
    write(m, 16, 0xe14f4000); // MRS r4,SPSR
    assert(emu_machine_register_write(m, 0, 0, 0x88000030) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 1, 0xd2) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 2, 0xd3) == EMU_OK);
    for (unsigned i = 0; i < 5; i++) next(m);
    assert(reg(m, 3) == 0 && reg(m, 4) == 0x88000030);
    next(m);
    next(m);
    assert(reg(m, 5) == 32 && reg(m, 4) == 0);
    emu_machine_destroy(m);
}

static void linked_exchange(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    assert(emu_machine_add_armv5(m, 1, 0) == 0);
    write(m, 0, 0xfb000000);  // BLX 10
    write(m, 8, 0x47980000);  // BLX r3
    write(m, 12, 0xe804f000); // BLX 24
    write(m, 20, 0xe12fff1e); // BX lr
    write(m, 16, 0x4700);     // BX r0
    write(m, 32, 0xe51ff004); // LDR pc,[pc,#-4]
    write(m, 36, 43);
    write(m, 24, 0xe12fff3e); // BLX lr
    assert(emu_machine_register_write(m, 0, 3, 20) == EMU_OK);
    assert(next(m).next_address == 10 && reg(m, 14) == 4 && (reg(m, 16) & 32));
    assert(next(m).next_address == 20 && reg(m, 14) == 13 && !(reg(m, 16) & 32));
    assert(next(m).next_address == 12);
    next(m);
    assert(next(m).next_address == 24 && reg(m, 14) == 17 && !(reg(m, 16) & 32));
    assert(next(m).next_address == 16 && reg(m, 14) == 28 && (reg(m, 16) & 32));
    assert(emu_machine_register_write(m, 0, 0, 32) == EMU_OK);
    assert(next(m).next_address == 32);
    emu_execution_event_t jump = next(m);
    assert(jump.next_address == 42 && jump.insn_class == EMU_INSN_INDIRECT_BRANCH);
    assert(jump.mem_ops == 1 && (reg(m, 16) & 32));
    emu_machine_destroy(m);
}

static void exceptions(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 128, 1) == EMU_OK);
    assert(emu_machine_add_armv5(m, 1, 0) == 0);
    write(m, 0, 0xe8d06000);  // LDM r0,{sp,lr}^
    write(m, 4, 0xe121f001);  // MSR CPSR_c,r1
    write(m, 8, 0xe1b0f00e);  // MOVS pc,lr
    write(m, 24, 0xe25ef004); // SUBS pc,lr,#4
    write(m, 28, 0xe25ef004);
    write(m, 32, 0xdf00);     // Thumb SVC
    write(m, 64, 112);
    write(m, 68, 0x55);
    assert(emu_machine_register_write(m, 0, 0, 64) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 1, 0x1f) == EMU_OK);
    next(m);
    assert(reg(m, 13) == 0);
    next(m);
    assert(reg(m, 13) == 112 && reg(m, 14) == 0x55);
    assert(emu_machine_interrupt(m, 0, EMU_ARMV5_IRQ, 1) == EMU_OK);
    assert(emu_machine_interrupt(m, 0, EMU_ARMV5_FIQ, 1) == EMU_OK);
    emu_execution_event_t event;
    assert(emu_machine_step(m, &event) == EMU_OK && event.outcome == EMU_INTERRUPT && event.next_address == 28);
    assert(emu_machine_interrupt(m, 0, EMU_ARMV5_FIQ, 0) == EMU_OK);
    assert(next(m).next_address == 8);
    assert(emu_machine_step(m, &event) == EMU_OK && event.outcome == EMU_INTERRUPT && event.next_address == 24);
    assert(emu_machine_interrupt(m, 0, EMU_ARMV5_IRQ, 0) == EMU_OK);
    assert(next(m).next_address == 8 && reg(m, 14) == 0x55);
    write(m, 12, 0xe12fff12);
    assert(emu_machine_register_write(m, 0, 15, 12) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 2, 33) == EMU_OK);
    next(m);
    assert(emu_machine_step(m, &event) == EMU_OK && event.outcome == EMU_EXCEPTION && reg(m, 14) == 34);
    assert(next(m).next_address == 34 && reg(m, 16) == 0x3f && reg(m, 13) == 112);
    emu_machine_destroy(m);
}

static void dsp_and_wait(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    assert(emu_machine_add_armv5(m, 1, 0) == 0);
    write(m, 0, 0xe1c400f0); // STRD r0,r1,[r4]
    write(m, 4, 0xe1c420d0); // LDRD r2,r3,[r4]
    write(m, 8, 0xe1015050); // QADD r5,r0,r1
    write(m, 12, 0xe1660180); // SMULBB r6,r0,r1
    write(m, 16, 0xe1432180); // SMLALBB r2,r3,r0,r1
    write(m, 20, 0xee070f90); // WFI
    write(m, 24, 0xe3a00007);
    assert(emu_machine_register_write(m, 0, 0, 0x7fffffff) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 1, 2) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 4, 48) == EMU_OK);
    assert(next(m).mem_ops == 2 && read_word(m, 52) == 2);
    assert(next(m).mem_ops == 2 && reg(m, 2) == 0x7fffffff && reg(m, 3) == 2);
    // Word-aligned (4 mod 8) STRD/LDRD succeeds on ARM968E-S.
    assert(emu_machine_register_write(m, 0, 4, 52) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 15, 0) == EMU_OK);
    assert(next(m).mem_ops == 2 && read_word(m, 52) == 0x7fffffff && read_word(m, 56) == 2);
    assert(next(m).mem_ops == 2 && reg(m, 2) == 0x7fffffff && reg(m, 3) == 2);
    next(m);
    assert(reg(m, 5) == 0x7fffffff && (reg(m, 16) & (1u << 27)));
    next(m);
    assert(reg(m, 6) == 0xfffffffe);
    next(m);
    assert(reg(m, 2) == 0x7ffffffd && reg(m, 3) == 2);
    next(m);
    emu_execution_event_t event;
    assert(emu_machine_step(m, &event) == EMU_OK && event.outcome == EMU_IDLE && reg(m, 15) == 24);
    assert(emu_machine_interrupt(m, 0, EMU_ARMV5_IRQ, 1) == EMU_OK);
    assert(next(m).next_address == 28 && reg(m, 0) == 7);
    emu_machine_destroy(m);
}

static void thumb_ldm_base(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    assert(emu_machine_add_armv5(m, 1, 1) == 0);
    write(m, 0, 0xc904c803); // LDM r0,{r0,r1} followed by LDM r1!,{r2}
    write(m, 32, 7);
    write(m, 36, 48);
    write(m, 48, 9);
    assert(emu_machine_register_write(m, 0, 0, 32) == EMU_OK);
    assert(next(m).mem_ops == 2 && reg(m, 0) == 7 && reg(m, 1) == 48);
    assert(next(m).mem_ops == 1 && reg(m, 2) == 9 && reg(m, 1) == 52);
    emu_machine_destroy(m);
}

static void flash_program(void) {
    static uint8_t image[0x400000];
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m && emu_bl2028n_load_flash(m, image, sizeof image) == EMU_OK);
    write(m, 0x803008, 0xc0201001);
    uint64_t empty = 0;
    assert(emu_machine_access(m, 0, EMU_READ, 0x803008, 4, &empty) == EMU_FAULT);
    // Execute STRH r0,[r1] from RAM against the read-only instruction window.
    write(m, 0x401900, 0xe1c100b0);
    assert(emu_machine_register_write(m, 0, 15, 0x401900) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 0, 0xa55a) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 1, 0x200000) == EMU_OK);
    assert(next(m).mem_ops == 1 && read_word(m, 0x200000) == 0);
    uint64_t erase = 0x2d000000;
    write(m, 0x803000, 0x61000000);
    write(m, 0x803000, 0x23000000);
    assert(read_word(m, 0x803014) & 2);
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x803000, 4, &erase) == EMU_OK);
    assert(read_word(m, 32) == 0);
    write(m, 0x803000, 0x62000000);
    write(m, 0x803000, 0x23000000);
    assert(!(read_word(m, 0x803014) & 2));
    write(m, 0x80301c, 0);
    write(m, 0x803000, 0x24000000);
    write(m, 0x803000, 0x61000000);
    write(m, 0x803000, 0x2f020123);
    write(m, 0x803000, 0x23000000);
    assert(!(read_word(m, 0x803014) & 2));
    static uint8_t snapshot[sizeof image];
    assert(emu_bl2028n_copy_flash(m, snapshot, sizeof image - 1) == EMU_INVALID);
    assert(emu_bl2028n_copy_flash(m, snapshot, sizeof image) == EMU_OK);
    assert(!snapshot[0x1ffff] && !snapshot[0x30000] && !image[0x20000]);
    for (unsigned i = 0x20000; i < 0x30000; ++i) assert(snapshot[i] == 255);
    write(m, 0x803000, 0x2d000000);
    assert(read_word(m, 32) == 0xffffffff && image[34] == 0);
    for (unsigned pass = 0; pass < 2; ++pass) {
        for (unsigned i = 0; i < 8; ++i) write(m, 0x803004, pass ? 0xffffffff : 0x12345678);
        write(m, 0x803000, 0x6c000020);
        write(m, 0x803000, 0x25000020);
        for (unsigned i = 0; i < 8; ++i) assert(read_word(m, 0x803008) == 0x12345678);
        assert(read_word(m, 32) == 0x56781234 && image[34] == 0);
    }
    uint32_t seed = 0x7231c;
    for (unsigned sector = 0; sector < sizeof image; sector += 4096) {
        seed = seed * 1664525u + 1013904223u;
        uint32_t addr = sector | (seed & 0xfe0), words[8];
        write(m, 0x803000, 0x2d000000 | sector);
        for (unsigned i = 0; i < 8; ++i) {
            seed = seed * 1664525u + 1013904223u;
            words[i] = seed;
            write(m, 0x803004, seed);
        }
        write(m, 0x803000, 0x2c000000 | addr);
        write(m, 0x803000, 0x25000000 | addr);
        for (unsigned i = 0; i < 8; ++i) assert(read_word(m, 0x803008) == words[i]);
        write(m, 0x803000, 0x25000000 | (addr ^ 32));
        for (unsigned i = 0; i < 8; ++i) assert(read_word(m, 0x803008) == 0xffffffff);
    }
    emu_machine_destroy(m);
}

static void radio_control(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    wake_radio_domains(m);
    assert(read_word(m, 0x900804) == 0xa000f00 && read_word(m, 0x900808) == 0x8522da90);
    write(m, 0x802900, 0xa57530);
    assert(read_word(m, 0x802900) == 0xa57530);
    write(m, 0x802900, 0x5a7530);
    write(m, 0x802900, 0xa57530);
    assert(read_word(m, 0x802900) == 0xa57530);
    // Calibration bit 8 stays set while SARADC is disabled, and clears once enabled+clocked.
    write(m, 0x802c08, 0x5e0);
    assert(read_word(m, 0x802c08) == 0x5e0);
    write(m, 0x802008, read_word(m, 0x802008) & ~(1u << 7));
    write(m, 0x802c00, 0x05u);
    write(m, 0x802c08, 0x5e0);
    assert(read_word(m, 0x802c08) == 0x4e0);
    write(m, 0x802480, 0xffffffffu);
    assert(read_word(m, 0x802480) == 0xffu);
    write(m, 0x802480, 1);
    assert(emu_bl2028n_supply_random(m, 42) == EMU_OK);
    assert(emu_bl2028n_supply_random(m, 43) == EMU_BUSY);
    write(m, 0x802480, 0xfe);
    assert(read_word(m, 0x802484) == 42 && read_word(m, 0x802484) == 42);
    write(m, 0x802480, 1);
    assert(read_word(m, 0x802484) == 42);
    uint64_t value = 0;
    assert(emu_machine_access(m, 0, EMU_READ, 0x802484, 4, &value) == EMU_FAULT);
    // AES-128 zero key and zero block in the exchange RAM, least significant word first.
    // BLE_IP_INTSTAT1 (0x90001c) is masked by BLE_IP_INTCNTL1 (0x900018).
    write(m, 0x900018, 0);
    write(m, 0x9000c4, 8);
    write(m, 0x9000b0, 1);
    assert(read_word(m, 0x910030) == 0xca342b2e && read_word(m, 0x91003c) == 0x66e94bd4);
    assert((read_word(m, 0x90001c) & 4u) == 0u);
    write(m, 0x900018, 4);
    assert((read_word(m, 0x90001c) & 4u) == 4u);
    assert(read_word(m, 0x802048) & (1u << 29));
    write(m, 0x900020, 4);
    assert(!(read_word(m, 0x802048) & (1u << 29)));
    emu_machine_destroy(m);
}

static void mac_airtime(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    wake_radio_domains(m);
    uint64_t start = 0x80000000;
    assert(!read_word(m, 0xc0008168));
    write(m, 0xc0008160, 0x01000064);
    write(m, 0xc0008168, start);
    assert(read_word(m, 0xc0008168) == (0x40000000u | 992));
    write(m, 0xc0008160, 100);
    write(m, 0xc0008164, 3);
    write(m, 0xc0008168, start);
    assert(read_word(m, 0xc0008168) == (0x40000000u | 169));
    write(m, 0xc0008164, 12);
    assert(emu_machine_access(m, 0, EMU_WRITE, 0xc0008168, 4, &start) == EMU_UNSUPPORTED);
    assert(!read_word(m, 0xc0008168));
    // Station key RAM lookup excludes default-key slots 0..23 and matches station slots >= 24.
    write(m, 0xc00000bc, 0x44332211u);
    write(m, 0xc00000c0, 0x6655u);
    write(m, 0xc00000c4, (2u << 29) | (3u << 16)); // write default-key slot 3
    write(m, 0xc00000c4, (1u << 29));      // search -> not found
    assert(read_word(m, 0xc00000c4) & (1u << 28));
    write(m, 0xc00000c4, (2u << 29) | (24u << 16)); // write station slot 24
    write(m, 0xc00000c4, (1u << 29));       // search -> found at slot 24
    uint32_t result = read_word(m, 0xc00000c4);
    assert((result & (1u << 28)) == 0u && ((result >> 16) & 0x3ffu) == 24u);
    emu_machine_destroy(m);
}

static void mac_packets(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    const uint32_t tx = 0x401000, rx = 0x401100, buf = 0x401200, p = 0x401300;
    uint8_t bytes[24];
    assert(m);
    wake_radio_domains(m);
    uint64_t value = 0;
    for (unsigned i = 0; i < 27; i++) {
        uint32_t addr = 0x1000000 + 4 * i;
        assert(read_word(m, addr) == (i == 0 ? 0x28802111u : i == 26 ? 1u : 0u));
        assert(emu_machine_access(m, 0, EMU_WRITE, addr, 4, &value) == EMU_FAULT);
    }
    assert(emu_machine_access(m, 0, EMU_READ, 0x100006c, 4, &value) == EMU_FAULT);
    write(m, 0xc0008080, 0x800207c0);
    write(m, tx, 0xcafebabe);
    write(m, tx + 12, p);
    write(m, tx + 16, buf);
    write(m, tx + 20, buf + 15);
    write(m, tx + 24, 28);
    write(m, buf, 0x00000108);
    write(m, buf + 8, 0x00020000);
    write(m, buf + 12, 0x07000000);
    write(m, p, 0xcafefade);
    write(m, p + 8, buf + 64);
    write(m, p + 12, buf + 71);
    write(m, buf + 68, 0xabcdeffe);
    write(m, 0xc00081a4, tx);
    write(m, 0xc0008180, 0x800);
    write(m, p + 4, p);
    assert(emu_bl2028n_wifi_tx(m, 3, bytes, 24) < 0);
    assert(!read_word(m, 0x1000048));
    assert(!read_word(m, tx + 60) && !read_word(m, 0xc0008078));
    write(m, p + 4, 0);
    assert(emu_bl2028n_wifi_tx(m, 3, bytes, 24) == 24);
    assert(read_word(m, 0x1000048) == 28);
    assert(bytes[0] == 8 && bytes[20] == 0xfe && bytes[23] == 0xab);
    assert(read_word(m, 0x802048) == 1u << 20 && read_word(m, 0xc0008078) == 0x100);
    write(m, 0xc000807c, 0x100);
    assert(!read_word(m, 0x802048));

    write(m, 0xc00000bc, 2);
    write(m, 0xc00000c0, 0x700);
    write(m, 0xc00000c4, 0x40180002);
    assert(read_word(m, 0xc00000c4) == 0x180002);
    write(m, 0xc00000bc, 3);
    write(m, 0xc00000c4, 0x20000000);
    assert(read_word(m, 0xc00000c4) == 0x10000000);
    write(m, 0xc0008050, 1);
    assert(!read_word(m, 0xc00000bc));
    write(m, 0xc0008080, 0x800207c0);
    write(m, 0xc00000c4, 0x80180000);
    assert(read_word(m, 0xc00000bc) == 2 && read_word(m, 0xc00000c0) == 0x700);
    write(m, 0xc00000c4, 0x20000000);
    assert(read_word(m, 0xc00000c4) == 0x180000);
    write(m, rx, 0xbaadf00d);
    write(m, rx + 4, rx + 80);
    write(m, p, 0xc0dedbad);
    write(m, p + 4, p + 32);
    write(m, p + 8, buf);
    write(m, p + 12, buf + 22);
    write(m, 0xc00081b8, rx);
    write(m, 0xc00081bc, p);
    write(m, 0xc0008180, 0xc000000);
    assert(emu_bl2028n_wifi_rx(m, bytes, 24) == EMU_FAULT);
    assert(!read_word(m, p + 16) && !read_word(m, rx + 8));
    assert(!read_word(m, 0x1000028) && !read_word(m, 0x1000034));
    write(m, p + 12, buf + 63);
    assert(emu_bl2028n_wifi_rx(m, bytes, 24) == EMU_OK);
    assert(read_word(m, rx + 8) == p && read_word(m, rx + 28) == 24);
    assert(read_word(m, rx + 40) == 28 && read_word(m, 0x1000028) == 28);
    assert(read_word(m, rx + 48) == 0xdc && read_word(m, 0x1000034) == 0xdc);
    assert(read_word(m, 0x1000060) == 0x3b && read_word(m, 0x1000064) == 0x6b);
    assert(read_word(m, rx + 64) == 0x20c6000 && read_word(m, buf + 20) == 0xabcdeffe);
    assert(read_word(m, p + 12) == buf + 23 && read_word(m, p + 16) == 3);
    assert(read_word(m, 0xc0008548) == rx + 80 && read_word(m, 0xc000854c) == p + 32);
    // The second frame spans two buffers. Reject a cycle and overlap before
    // touching either payload, then retry with a valid chain.
    write(m, rx + 80, 0xbaadf00d);
    write(m, p + 32, 0xc0dedbad);
    write(m, p + 36, p + 32);
    write(m, p + 40, buf + 80);
    write(m, p + 44, buf + 95);
    write(m, buf + 80, 0xfeedface);
    assert(emu_bl2028n_wifi_rx(m, bytes, 24) == EMU_FAULT);
    write(m, p + 36, p + 64);
    write(m, p + 64, 0xc0dedbad);
    write(m, p + 72, p + 32);
    write(m, p + 76, p + 127);
    assert(emu_bl2028n_wifi_rx(m, bytes, 24) == EMU_FAULT);
    assert(read_word(m, buf + 80) == 0xfeedface && !read_word(m, p + 48));
    write(m, p + 72, buf + 128);
    write(m, p + 76, buf + 160);
    // A recycled group can retain DONE on a non-final payload. It must
    // have been reposted and must not still contain a completed final.
    write(m, p + 48, 2);
    assert(emu_bl2028n_wifi_rx(m, bytes, 24) == EMU_BUSY);
    write(m, 0xc0008180, 0x02000000);
    write(m, p + 80, 3);
    assert(emu_bl2028n_wifi_rx(m, bytes, 24) == EMU_BUSY);
    assert(read_word(m, buf + 80) == 0xfeedface);
    write(m, p + 80, 0);
    assert(emu_bl2028n_wifi_rx(m, bytes, 24) == EMU_OK);
    assert(read_word(m, buf + 80) == 0x108 && read_word(m, buf + 132) == 0xabcdeffe);
    assert(read_word(m, p + 48) == 2 && read_word(m, p + 80) == 3);
    assert(read_word(m, p + 76) == buf + 135 && read_word(m, 0xc0008180) == 0x02000000);
    assert(read_word(m, 0x802048) == 1u << 17);
    write(m, 0xc000807c, 0x30000);
    assert(!read_word(m, 0x802048));
    assert(emu_machine_reset(m) == EMU_OK);
    wake_radio_domains(m);
    write(m, 0xc00000c4, 0x80180000);
    assert(!read_word(m, 0xc00000bc) && !read_word(m, 0xc00000c0));
    emu_machine_destroy(m);
}

static void mac_control(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    wake_radio_domains(m);
    assert(read_word(m, 0xc0000004) == 0x17dfb);
    write(m, 0xc0008074, 12);
    write(m, 0xc0000038, 0x30);
    assert(read_word(m, 0xc0000038) == 0x33);
    write(m, 0xc0000038, 0);
    assert(read_word(m, 0xc000806c) == 4);
    write(m, 0xc0008070, 4);
    write(m, 0xc000808c, 128);
    write(m, 0xc0008084, 128);
    assert(read_word(m, 0xc000806c) == 8);
    assert(read_word(m, 0x802048) == (1u << 22));
    write(m, 0xc0008088, 128);
    assert(read_word(m, 0x802048) == 0);
    write(m, 0, 0xeafffffe);
    write(m, 0xc0000038, 0x30);
    write(m, 0xc0000064, 1);
    write(m, 0xc0008074, 1);
    assert(read_word(m, 0xc0008040) == 32);
    for (unsigned i = 0; i < 81920 && !read_word(m, 0xc000806c); i++) next(m);
    assert(read_word(m, 0x802048) == 1u << 22 && read_word(m, 0xc000806c) == 1);
    write(m, 0xc0008070, 1);
    write(m, 0xc00080a4, 1234);
    write(m, 0xc00080a8, 56);
    assert(read_word(m, 0xc00080a4) == 1234 && read_word(m, 0xc00080a8) == 56);
    emu_machine_destroy(m);
}

static void seeded_pad_interrupts(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    uint32_t seed = 0x7231c;
    assert(m);
    for (unsigned pin = 0; pin < 29; ++pin) {
        uint32_t bit = 1u << pin;
        if (!(0x15f3cfc3 & bit)) continue;
        for (unsigned cfg = 0; cfg < 64; ++cfg) {
            unsigned mode = cfg % 4;
            seed = seed * 1664525u + 1013904223u;
            write(m, 0x802880, seed);
            write(m, 0x8028b8, ~seed);
            write(m, 0x8028bc, seed ^ bit);
            write(m, 0x802800 + 4 * pin, cfg << 1);
            write(m, 0x802888 + (pin / 16) * 4, mode << (2 * (pin % 16)));
            uint32_t active = mode == 1 || mode == 2 ? bit : 0;
            assert(emu_bl2028n_inputs(m, active ^ bit) == EMU_OK);
            write(m, 0x802884, bit);
            assert(!(read_word(m, 0x802048) & 128));
            assert(emu_bl2028n_inputs(m, active) == EMU_OK);
            assert(read_word(m, 0x802800 + 4 * pin) == ((cfg << 1) | !!active));
            assert(read_word(m, 0x802890) == bit && (read_word(m, 0x802048) & 128));
            write(m, 0x802890, bit);
            assert(read_word(m, 0x802890) == (mode < 2 ? bit : 0));
            write(m, 0x802884, 0);
            write(m, 0x802890, bit);
        }
    }
    emu_machine_destroy(m);
}

static void swap_memory(void) {
    emu_machine_t *m = emu_machine_create(1);
    assert(m && emu_machine_map_ram(m, 0, 64, 1) == EMU_OK);
    write(m, 0, 0xe1012092); // SWP r2,r2,[r1]
    write(m, 4, 0xe1413092); // SWPB r3,r2,[r1]
    write(m, 32, 0x12345678);
    assert(emu_machine_add_armv5(m, 1, 0) == 0);
    assert(emu_machine_register_write(m, 0, 1, 32) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 2, 0xffaa) == EMU_OK);
    assert(next(m).mem_ops == 2 && reg(m, 2) == 0x12345678 && read_word(m, 32) == 0xffaa);
    assert(next(m).mem_ops == 2 && reg(m, 3) == 0xaa && read_word(m, 32) == 0xff78);
    emu_machine_destroy(m);
}

static void uart_routes(void) {
    uint8_t sample[21] = {0};
    for (unsigned uart = 0; uart < 2; ++uart) {
        emu_machine_t *m = emu_bl2028n_create(80000000, 0);
        assert(m);
        assert(emu_bl2028n_bl0942(m, uart, 0, sample) == EMU_OK);
        unsigned pin = uart ? 0 : 10;
        uint32_t base = 0x802100 + uart * 0x100;
        write(m, base, 3);
        write(m, 0x802800 + 4 * pin, 0x78);
        write(m, 0x802804 + 4 * pin, 0x78);
        for (unsigned i = 0; i < 2; ++i) {
            uint32_t pad = 0x802800 + 4 * (pin + i);
            write(m, pad, 0x38);
            write(m, base + 12, 0x58);
            write(m, base + 12, 0xaa);
            assert(read_word(m, base + 8) == 0x1a0000);
            write(m, pad, 0x78);
            write(m, 0x802880, 1u << (2 * (pin + i)));
            write(m, base + 12, 0x58);
            write(m, base + 12, 0xaa);
            assert(read_word(m, base + 8) == 0x1a0000);
            write(m, 0x802880, 0);
        }
        write(m, base + 12, 0x58);
        write(m, base + 12, 0xaa);
        assert(read_word(m, base + 12) == 0x5500);
        emu_machine_destroy(m);
    }
}

static void meter_uart(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    uint8_t sample[21] = {1};
    assert(emu_bl2028n_bl0942(m, 0, 0, sample) == EMU_OK);
    write(m, 0x802110, 0x40);
    for (unsigned i = 0; i < 3; ++i) {
        write(m, 0x80210c, 0x58);
        write(m, 0x80210c, 0xaa);
    }
    assert(read_word(m, 0x802108) == 0x322e00);
    assert(read_word(m, 0x802114) == 0x44 && (read_word(m, 0x802048) & 1));
    write(m, 0x802114, 0x40);
    assert(!(read_word(m, 0x802048) & 1));
    for (unsigned i = 0; i < 2; ++i) {
        assert(read_word(m, 0x80210c) == 0x5500);
        for (unsigned j = 0; j < 21; ++j) assert(read_word(m, 0x80210c) == (unsigned)sample[j] << 8);
        assert(read_word(m, 0x80210c) == 0x5100);
    }
    assert(read_word(m, 0x802108) == 0x1a0000);
    emu_machine_destroy(m);
}

static void ble_cte(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    uint8_t iq[164] = {0x80, 0x7f, 0xff, 1, [163] = 0x55};
    assert(m);
    wake_radio_domains(m);
    assert(read_word(m, 0x900988) == 12);
    assert(emu_bl2028n_ble_cte(m, iq, 2) == EMU_BUSY);
    write(m, 0x900980, 0x3f5c);
    assert(emu_bl2028n_ble_cte(m, iq, 1) == EMU_FAULT);
    write(m, 0x900980, 0xffffbf58);
    assert(read_word(m, 0x900980) == 0x3f58);
    write(m, 0x913f58, 0x12343f58);
    assert(emu_bl2028n_ble_cte(m, iq, 83) == EMU_INVALID);
    assert(read_word(m, 0x913f58) == 0x12343f58);
    assert(emu_bl2028n_ble_cte(m, iq, 82) == EMU_OK);
    assert(read_word(m, 0x913f58) == 0x1234bf58);
    assert(read_word(m, 0x913f5c) == 0x01ff7f80 && read_word(m, 0x913ffc) == 0x55000000);
    assert(emu_bl2028n_ble_cte(m, iq, 2) == EMU_BUSY);
    write(m, 0x900988, 0);
    write(m, 0x900800, 0x80000000);
    assert(read_word(m, 0x900988) == 12 && !read_word(m, 0x900980));
    emu_machine_destroy(m);
}

static void ble_exchange(void) {
    emu_machine_t *a = emu_bl2028n_create(80000000, 0);
    emu_machine_t *b = emu_bl2028n_create(80000000, 0);
    const unsigned base = 0x910000;
    write(a, base, 0x03020010);
    write(a, base + 4, 0x100);
    write(a, base + 0x100, 0xddccbbaa);
    write(b, base + 32, 0xffff0040);
    write(b, base + 52, 0x3ffe);
    assert(emu_bl2028n_ble_exchange(a, 0, b, 32, 3) == EMU_FAULT);
    write(b, base + 52, 0x200);
    write(b, base + 0x200, 0xffffffff);
    assert(emu_bl2028n_ble_exchange(a, 0, b, 32, 2) == EMU_FAULT);
    assert(read_word(b, base + 32) == 0xffff0040 && read_word(b, base + 0x200) == 0xffffffff);
    assert(emu_bl2028n_ble_exchange(a, 0, b, 32, 3) == EMU_OK);
    assert(read_word(a, base) == 0x03028010 && read_word(b, base + 32) == 0x8040);
    assert(read_word(b, base + 36) == 0x0302 && read_word(b, base + 0x200) == 0xffccbbaa);
    assert(emu_bl2028n_ble_exchange(a, 0, b, 32, 3) == EMU_BUSY);
    emu_machine_destroy(a);
    emu_machine_destroy(b);
}

static void i2c_empty_bus(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    // Silicon-verified I2C2/SMBus (0x802600..0x80260b) reset values and RW control.
    assert(read_word(m, 0x802600) == 0x3b && read_word(m, 0x802604) == 0x10 && read_word(m, 0x802608) == 0x89);
    write(m, 0x802600, 0x80250000u);
    assert(read_word(m, 0x802600) == 0x80250000u);
    write(m, 0x802600, 0);
    assert(!read_word(m, 0x802600));
    // Silicon-verified Enhanced SPI (0x802700..0x80270f) reset status and CTRL/CONFIG/DAT.
    assert(read_word(m, 0x802708) == 0x3);
    write(m, 0x802700, 0x00c00500u);
    write(m, 0x802704, 0x00040001u);
    write(m, 0x80270c, 0x5au);
    assert(read_word(m, 0x802700) == 0x00c00500u && read_word(m, 0x802704) == 0x00040001u && read_word(m, 0x802708) == 0x3);
    const uint32_t cfg = 0x802300;
    write(m, cfg + 4, 0x1a0);
    assert(read_word(m, cfg + 4) == 0xa0);
    write(m, cfg, 0xf0033);
    assert(read_word(m, cfg) == 0x13); // gated, status cannot be set by software
    write(m, 0x802008, read_word(m, 0x802008) & ~4u);
    write(m, cfg, 0x413);
    assert(read_word(m, cfg) == 0x90413);
    assert((read_word(m, 0x802048) & 4) && !(read_word(m, 0x80204c) & 4));
    write(m, 0x802040, 4);
    assert(read_word(m, 0x80204c) & 4);
    write(m, cfg, read_word(m, cfg) & ~2u);
    write(m, cfg, read_word(m, cfg) | 4);
    assert(read_word(m, cfg) == 0x10411);
    write(m, cfg, 0x411);
    assert(!(read_word(m, 0x802048) & 4));
    write(m, cfg, 0x413);
    write(m, cfg, 0);
    assert(!read_word(m, cfg) && !(read_word(m, 0x802048) & 4));
    emu_machine_destroy(m);
}

static void adc_wakeup(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    const uint32_t cfg = 0x802c00, irq = 1u << 11, empty = 1u << 30;
    assert(m && emu_bl2028n_adc_input(m, 16, 1) == EMU_INVALID);
    assert(emu_bl2028n_adc_input(m, 7, 65536) == EMU_INVALID);
    write(m, 0, 0xee070f90); // WFI, masked CPU IRQ still wakes
    write(m, 4, 0xeafffffe);
    write(m, 0x802040, irq);
    write(m, 0x802044, 1);
    write(m, cfg, 0x13f);
    next(m);
    emu_execution_event_t event;
    for (unsigned i = 0; i < 1100; i++)
        assert(emu_machine_step(m, &event) == EMU_OK && event.outcome == EMU_IDLE);
    assert(emu_bl2028n_adc_input(m, 7, 345) == EMU_OK);
    for (unsigned i = 0; i < 1100; i++)
        assert(emu_machine_step(m, &event) == EMU_OK && event.outcome == EMU_IDLE);
    write(m, 0x802008, read_word(m, 0x802008) & ~128u);
    for (unsigned i = 0; i < 1024; i++)
        assert(emu_machine_step(m, &event) == EMU_OK && event.outcome == EMU_IDLE);
    assert(next(m).address == 4 && (read_word(m, 0x80204c) & irq));
    assert(!(read_word(m, cfg) & empty));
    assert(read_word(m, cfg + 16) == 345 && (read_word(m, cfg) & empty));
    assert(read_word(m, 0x802048) & irq);
    write(m, cfg, 0x13f);
    assert(!(read_word(m, 0x802048) & irq));
    for (unsigned i = 0; i < 1100; i++) next(m);
    assert(read_word(m, cfg + 4) == 345);
    assert(emu_bl2028n_adc_input(m, 7, -1) == EMU_OK);
    write(m, cfg, 0x13f);
    for (unsigned i = 0; i < 1100; i++) next(m);
    assert(read_word(m, cfg) & empty);
    emu_machine_destroy(m);
}

static void sdr_iq_capture(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0);
    assert(m);
    wake_radio_domains(m);
    assert(read_word(m, 0x80b440) == 0x7231);
    const int16_t bad[] = {2048, 0};
    assert(emu_bl2028n_set_iq_source(m, bad, 1) == EMU_INVALID);
    const int16_t iq[] = {-100, 200, 300, -400, -50, 50, 150, -150};
    assert(emu_bl2028n_set_iq_source(m, iq, 4) == EMU_OK);
    // SCTRL_LA_SAMPLE registers read zero and ignore writes on BL2028N.
    write(m, 0x80004c, 0x12345678);
    write(m, 0x800054, 0x00414000);
    assert(read_word(m, 0x800048) == 0 && read_word(m, 0x80004c) == 0 && read_word(m, 0x800054) == 0);
    // Enable Wi-Fi RX and select SMPSOURCE=5 on SCTRL_DEBUG13.
    write(m, 0x01050000, 0x00040019);
    write(m, 0x01050070, 2);
    write(m, 0x800034, 5u << 16);
    uint32_t w0 = read_word(m, 0x800038);
    assert(w0 == (0x2c000000u | (((uint32_t)-100 & 0xfffu) << 12) | (200u & 0xfffu)));
    // BANK0=21, BANK1=21 (SMPSOURCE=0) packs shifted 12-bit I/Q with 20 MHz strobe.
    write(m, 0x800034, (21u << 2) | (21u << 8));
    uint32_t b21 = read_word(m, 0x800038);
    assert((b21 & 0x1ffeu) == (((uint32_t)-100 & 0xfffu) << 1));
    assert(((b21 >> 16) & 0x1ffeu) == ((200u & 0xfffu) << 1));
    // Fixed-source 32-bit GDMA capture from 0x800038 (2 concurrent round-robin channels).
    write(m, 0x800034, 5u << 16);
    write(m, 0, 0xeafffffe); // branch-to-self so stepping advances ticks cleanly
    write(m, 0x809004, 0x414000);
    write(m, 0x809008, 0x800038);
    write(m, 0x809024, 0x414100);
    write(m, 0x809028, 0x800038);
    write(m, 0x809000, ((16u - 1u) << 16) | 0x02a1u);
    write(m, 0x809020, ((16u - 1u) << 16) | 0x02a1u);
    for (unsigned i = 0; i < 16; ++i) next(m);
    assert(!(read_word(m, 0x809000) & 1) && !(read_word(m, 0x809020) & 1));
    assert((read_word(m, 0x414000) >> 24) == 0x2c && (read_word(m, 0x414100) >> 24) == 0x2c);
    // RC REG0x3C signed vs rectified average, bit 27 writable, bits [26:24] hardwired 0, and adc_rssi.
    write(m, 0x010500f0, 0x9f000000u);
    uint32_t avg_s = read_word(m, 0x010500f0);
    assert((avg_s & 0xff000000u) == 0x98000000u);
    assert(((avg_s >> 12) & 0xfffu) == 75u && (avg_s & 0xfffu) == ((uint32_t)-75 & 0xfffu));
    write(m, 0x010500f0, 0xd0000000u);
    uint32_t avg_r = read_word(m, 0x010500f0);
    assert(((avg_r >> 12) & 0xfffu) == 150u && (avg_r & 0xfffu) == 200u);
    assert(read_word(m, 0x0105015c) == 175u);
    // RF PLL lock across manual VCO band (2184..2639 MHz) and lock-detector bypass quirk.
    write(m, 0x01050084, 0xfe09c189u);
    write(m, 0x01050088, 0xcfa28008u | (112u << 4));
    write(m, 0x01050090, (187u << 19) | (1u << 14));
    assert(!(read_word(m, 0x01050000) & 0x100u));
    write(m, 0x01050088, 0xcfa28008u | (0u << 4));
    assert(read_word(m, 0x01050000) & 0x100u);
    write(m, 0x01050090, (203u << 19) | (1u << 14));
    assert(!(read_word(m, 0x01050000) & 0x100u));
    write(m, 0x01050088, 0xcfa28008u | (255u << 4));
    write(m, 0x01050090, (168u << 19) | (1u << 14));
    assert(read_word(m, 0x01050000) & 0x100u);
    write(m, 0x01050090, (168u << 19) | (1u << 14) | 0xf00u);
    assert(!(read_word(m, 0x01050000) & 0x100u));
    write(m, 0x01050090, (230u << 19) | (1u << 14));
    assert(read_word(m, 0x01050000) & 0x100u);
    write(m, 0x01050084, 0xfe09c1f9u); // TRX REG0x1[7:4]=0xf bypasses lock detector
    assert(!(read_word(m, 0x01050000) & 0x100u));
    // BLE_RF_EN freezes SMPSRC=5 and activates live BLE XVR RX demod registers.
    uint32_t frozen = read_word(m, 0x800038);
    write(m, 0x800008, read_word(m, 0x800008) | (1u << 15));
    write(m, 0x80b494, 0x2800u);
    assert(read_word(m, 0x800038) == frozen);
    assert((read_word(m, 0x80b448) & 0x150u) == 0x150u && (read_word(m, 0x80b450) & 0x80000u) != 0);
    assert(emu_bl2028n_set_iq_source(m, NULL, 0) == EMU_OK);
    emu_machine_destroy(m);
}

static void watchdog_and_gpio_outputs(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0x10000);
    assert(m);
    uint8_t *image = malloc(0x400000);
    assert(image);
    memset(image, 0xff, 0x400000);
    // Program a simple ARM loop at logical 0x10000 (physical 0x11000, 32-byte payload + 2-byte trailer):
    //   0x10000: ADD r0, r0, #1   (0xe2800001)
    //   0x10004: B   0x10000      (0xeafffffd)
    uint32_t insns[2] = {0xe2800001u, 0xeafffffdu};
    memcpy(image + 0x11000, insns, sizeof insns);
    assert(emu_bl2028n_load_flash(m, image, 0x400000) == EMU_OK);

    // 1. GPIO output mask: only actively driven high GPIO outputs (not output-disabled or AF) appear.
    assert(emu_bl2028n_outputs(m) == 0);
    write(m, 0x802818, 0x02); // P6 output high
    write(m, 0x802820, 0x02); // P8 output high
    write(m, 0x802824, 0x00); // P9 output low
    write(m, 0x80281c, 0x3d); // P7 input with pull-up (output disabled)
    write(m, 0x802828, 0x42); // P10 alternate function high (not GPIO output)
    assert(emu_bl2028n_outputs(m) == ((1u << 6) | (1u << 8)));
    write(m, 0x802818, 0x00); // P6 output low
    assert(emu_bl2028n_outputs(m) == (1u << 8));

    // Preserve external input level across WDT reset.
    assert(emu_bl2028n_inputs(m, 1u << 7) == EMU_OK);
    assert(emu_bl2028n_watchdog_resets(m) == 0);

    // 2. Clock-gated WDT (ICU 0x802008 bit 8 set) must not expire even with a short 2 ms period.
    write(m, 0x802008, read_word(m, 0x802008) | 0x100u);
    write(m, 0x802900, 0x5a0002u);
    write(m, 0x802900, 0xa50002u);
    assert(read_word(m, 0x802900) == 0xa50002u);
    assert(emu_machine_run(m, emu_machine_time(m) + 250000u) == EMU_OK); // 3.125 ms at 80 MHz
    assert(emu_bl2028n_watchdog_resets(m) == 0);
    assert(reg(m, 0) > 0);

    // 3. Program a 32-byte NOR flash record before WDT reset.
    write(m, 0x80301c, 0x04000000u); // Clear status protect bits
    write(m, 0x803000, (1u << 29) | (4u << 24)); // WRSR unlock
    write(m, 0x803000, (1u << 29) | (1u << 24)); // WREN
    for (uint32_t i = 0; i < 8; ++i) write(m, 0x803004, 0x52535400u | i);
    write(m, 0x803000, (1u << 29) | (12u << 24) | 0x1f7000u); // 32-byte program

    // 4. Enable WDT clock (clear bit 8), verify reload prevents expiry, then let 2 ms expire.
    write(m, 0x802008, read_word(m, 0x802008) & ~0x100u);
    assert(emu_machine_run(m, emu_machine_time(m) + 120000u) == EMU_OK); // 1.5 ms < 2 ms
    assert(emu_bl2028n_watchdog_resets(m) == 0);
    // Feed/reload for another 2 ms
    write(m, 0x802900, 0x5a0002u);
    write(m, 0x802900, 0xa50002u);
    assert(emu_machine_run(m, emu_machine_time(m) + 120000u) == EMU_OK); // 1.5 ms < 2 ms
    assert(emu_bl2028n_watchdog_resets(m) == 0);
    uint64_t r0_before = reg(m, 0);
    assert(r0_before > 1000);

    // Bad-key write updates register readback (matching silicon) but must NOT reload countdown.
    write(m, 0x800150, 0x1234abcd);
    write(m, 0x802900, 0x5a0050u);
    write(m, 0x802900, 0xa50051u);
    assert(read_word(m, 0x802900) == 0xa50051u);
    write(m, 0x802900, 0x5a0050u);
    write(m, 0x802900, 0xaa0050u);
    assert(read_word(m, 0x802900) == 0xaa0050u);
    // Let remaining ~0.5 ms expire -> triggers WDT reset to entry 0x10000.
    assert(emu_machine_run(m, emu_machine_time(m) + 60000u) == EMU_OK);
    assert(emu_bl2028n_watchdog_resets(m) == 1);
    assert(read_word(m, 0x800150) == 0xabcd);
    assert(read_word(m, 0x800160) > 0);
    assert(reg(m, 0) < r0_before); // CPU reset cleared r0 and restarted loop at 0x10000
    assert(emu_bl2028n_outputs(m) == 0); // GPIO registers reset to power-on default (0x28)
    assert(read_word(m, 0x802900) == 0xa5a000u); // WDT register reset to default
    assert((read_word(m, 0x80281c) & 1u) == 1u); // External P7 input preserved across WDT reset

    // Flash mutation survived the WDT reboot.
    uint8_t *after = malloc(0x400000);
    assert(after);
    assert(emu_bl2028n_copy_flash(m, after, 0x400000) == EMU_OK);
    assert(after[0x1f7000] == 0x00 && after[0x1f7001] == 0x54 && after[0x1f7002] == 0x53 && after[0x1f7003] == 0x52);
    free(after);
    free(image);

    // Explicit machine reset clears watchdog_resets counter.
    assert(emu_machine_reset(m) == EMU_OK);
    assert(emu_bl2028n_watchdog_resets(m) == 0);
    emu_machine_destroy(m);
}

static void modern_pwm_groups(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0x10000);
    assert(m);
    // Verify immediate-form MSR CPSR_c / CPSR_f instructions.
    write(m, 0x10000, 0xe321f0d3u); // MSR CPSR_c, #0xd3 (SVC, IRQ+FIQ masked)
    write(m, 0x10004, 0xe328f20au); // MSR CPSR_f, #0xa0000000 (N=1, C=1)
    write(m, 0x10008, 0xeafffffeu); // B .
    assert(next(m).fault == 0 && (reg(m, 16) & 0xffu) == 0xd3u);
    assert(next(m).fault == 0 && (reg(m, 16) & 0xf0000000u) == 0xa0000000u);
    // Legacy PWM window (0x802a80) reads zero on BL2028N.
    write(m, 0x802a80, 0x03u);
    assert(read_word(m, 0x802a80) == 0u);

    // A gated group retains its latch request independently of the other groups.
    for (unsigned gated = 0; gated < 3; ++gated) {
        write(m, 0x802008, 1u << (9 + 2 * gated));
        for (unsigned group = 0; group < 3; ++group) {
            uint32_t latch = 0x802b24 + 0x40 * group;
            write(m, latch, 3);
            assert(read_word(m, latch) == (group == gated ? 3u : 0u));
        }
    }
    // Un-gate PWM clock (ICU 0x802008 bit 9 = 0).
    write(m, 0x802008, read_word(m, 0x802008) & ~(1u << 9));
    // Group 0 ch0: T1=13000, T4(period)=26000 (1 ms at 26 MHz); ch1: T4=13000 (0.5 ms).
    write(m, 0x802b04, 13000u);
    write(m, 0x802b10, 26000u);
    write(m, 0x802b20, 13000u);
    // GPIO_MUX0 masks unbonded pins (P2-P5, P12-P13).
    write(m, 0x802880, 0x12345678u);
    assert(read_word(m, 0x802880) == 0x10345008u);
    // Enable ch0 (0x99: mode=1, EN=bit3, INT_EN=bit4, UPDATE=bit7) and ch1 (0x99 << 8).
    write(m, 0x802b00, 0x00009999u);
    assert(read_word(m, 0x802b00) == 0x00009999u); // Update strobe bits remain set until rollover.

    // Run 0.6 ms (48,000 cycles at 80 MHz): ch1 wraps (>=13000), ch0 has not wrapped (<26000).
    assert(emu_machine_run(m, 48000u) == EMU_OK);
    write(m, 0x802b24, 0x03u); // Latch both counters; strobe auto-clears.
    assert(read_word(m, 0x802b24) == 0u);
    uint32_t cnt0 = read_word(m, 0x802b28), cnt1 = read_word(m, 0x802b2c);
    assert(cnt0 >= 15000u && cnt0 < 26000u);
    assert(cnt1 < 13000u);
    assert(read_word(m, 0x802b00) == 0x80001999u); // ch1 bit 15 cleared on wrap; ch0 bit 7 still set.
    assert((read_word(m, 0x802048) & (1u << 9)) == (1u << 9));

    // Run another 0.5 ms (total 1.1 ms): ch0 also wraps -> both bits 30 and 31 set, bit 7 cleared.
    assert(emu_machine_run(m, 88000u) == EMU_OK);
    assert(read_word(m, 0x802b00) == 0xc0001919u);
    // W1C clears bit 30 while bit 31 keeps ICU bit 9 asserted; clearing bit 31 drops ICU bit 9.
    write(m, 0x802b00, 0x40001919u);
    assert((read_word(m, 0x802b00) & 0xc0000000u) == 0x80000000u);
    assert((read_word(m, 0x802048) & (1u << 9)) == (1u << 9));
    write(m, 0x802b00, 0x80000000u);
    assert((read_word(m, 0x802b00) & 0xc0000000u) == 0u);
    assert((read_word(m, 0x802048) & (1u << 9)) == 0u);
    emu_machine_destroy(m);
}

static void irda_and_cp15(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0x10000);
    assert(m);
    // Hardware IRDA (0x00802400..0x0080240f) reset defaults and writable bit masks.
    assert(read_word(m, 0x802400) == 0x02000002u);
    assert(read_word(m, 0x802404) == 0u);
    write(m, 0x802400, 0xffffffffu);
    assert(read_word(m, 0x802400) == 0x02ffffffu);
    write(m, 0x802404, 0xffffffffu);
    assert(read_word(m, 0x802404) == 0x0000003fu);
    // CP15 MIDR (c0, c0, 0) and TCMTR (c0, c0, 2).
    write(m, 0x10000, 0xee100f10u); // MRC p15, 0, r0, c0, c0, 0
    write(m, 0x10004, 0xee101f50u); // MRC p15, 0, r1, c0, c0, 2
    assert(next(m).insn_class == EMU_INSN_SYSTEM && reg(m, 0) == 0x41059681u);
    assert(next(m).insn_class == EMU_INSN_SYSTEM && reg(m, 1) == 0x00280340u);
    assert(read_word(m, 0x802600) == 0x3b);
    assert(read_word(m, 0x802604) == 0x10);
    assert(read_word(m, 0x802608) == 0x89);
    write(m, 0x802600, 0x8000003b);
    assert(read_word(m, 0x802600) == 0x8000003b);
    write(m, 0x802608, 0x55);
    assert(read_word(m, 0x802608) == 0x55);
    write(m, 0x802704, 2);
    assert(read_word(m, 0x802704) == 2);
    write(m, 0x802708, 0);
    assert(read_word(m, 0x802708) == 3);
    // SDIO (0x00802d00..0x00802d37) reset values, auto-clearing CMD_START bit 0, and W1C CMD_END status.
    assert(read_word(m, 0x802d08) == 0xffffffffu && read_word(m, 0x802d30) == 0x02ae8020u && read_word(m, 0x802d34) == 0x00fb0000u);
    write(m, 0x802d00, 0x3fu);
    assert(read_word(m, 0x802d00) == 0x3eu && (read_word(m, 0x802d24) & 1u) == 1u);
    write(m, 0x802d24, 1u);
    assert((read_word(m, 0x802d24) & 1u) == 0u);
    // Hardware Logic Analyzer (0x00808000..0x00808013) config and read-only sample status.
    assert(read_word(m, 0x80800c) == 0xfc35b036u);
    write(m, 0x808010, 0x0042a000u);
    assert(read_word(m, 0x808010) == 0x0042a000u);
    assert(emu_machine_reset(m) == EMU_OK && read_word(m, 0x802400) == 0x02000002u && read_word(m, 0x802d08) == 0xffffffffu);
    emu_machine_destroy(m);
}

static void calendar_mpb_phy_xvr_blocks(void) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0x3f8000);
    assert(m != NULL);
    wake_radio_domains(m);
    /* Self-loop so machine can advance cleanly during peripheral timing tests */
    write(m, 0x3f8000, 0xeafffffeu);

    /* 32 kHz AON calendar: reload requires >=2 32 kHz cycles while disabled */
    assert(read_word(m, 0x800158) == 1u);
    write(m, 0x800158, 0u);
    write(m, 0x800154, 1700000000u);
    /* Re-enable immediately (no 32 kHz sync delay): must NOT reload seconds */
    write(m, 0x800158, 1u);
    assert(read_word(m, 0x80015c) == 0u);
    /* Disable, wait 200 us (16000 cycles at 80 MHz > 6 32 kHz ticks), then re-enable */
    write(m, 0x800158, 0u);
    assert(emu_machine_run(m, 16000) == EMU_OK);
    write(m, 0x800154, 1700000000u);
    write(m, 0x800158, 1u);
    assert(read_word(m, 0x80015c) == 1700000000u);
    assert(read_word(m, 0x800160) == 0u);
    assert(emu_machine_run(m, 16000 + 80000) == EMU_OK); /* +1 ms = 32 subticks */
    assert(read_word(m, 0x800160) == 32u);

    /* MAC/PHY bypass (0x01060000 & 0x01060200) */
    write(m, 0x01060004, 5u);
    write(m, 0x01060000, 0x21u);
    assert(read_word(m, 0x01060000) == 0x21u);
    assert(read_word(m, 0x01060004) == 5u);
    write(m, 0x01060200, 0x34u);
    assert(read_word(m, 0x01060200) == 0x34u);

    /* AGC microcode RAM gating via MDM_MEMCLKCTRL0 (0x01000848) bit 3 */
    assert((read_word(m, 0x01000848) & 8u) == 8u);
    assert(read_word(m, 0x0100a000) == 0x06918eebu);
    write(m, 0x01000848, read_word(m, 0x01000848) & ~8u);
    write(m, 0x0100a000, 0x12345678u);
    assert(read_word(m, 0x0100a000) == 0x12345678u);
    write(m, 0x01000848, read_word(m, 0x01000848) | 8u);
    assert(read_word(m, 0x0100a000) == 0x06918eebu);

    /* MDM 11b filter regs: 0x01003030 RW, 0x01003034..0x01003044 WO/read-zero */
    write(m, 0x01003030, 1u);
    write(m, 0x01003034, 0x00160003u);
    assert(read_word(m, 0x01003030) == 1u);
    assert(read_word(m, 0x01003034) == 0u);

    /* Wi-Fi MAC MIB counters (read-only on silicon) & RX stat regs */
    write(m, 0xc0000290, 0u);
    assert(read_word(m, 0xc0000290) == 0u);
    assert(read_word(m, 0xc0000b70) == 0u);
    uint64_t dummy = 1u;
    assert(emu_machine_access(m, 0, EMU_WRITE, 0xc0000b70, 4, &dummy) == EMU_FAULT);
    /* MPB reserved hole (r5..r7) and read-only RXSTAT (r8..r11) fault on illegal access */
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x01060014, 4, &dummy) == EMU_FAULT);
    assert(emu_machine_access(m, 0, EMU_READ, 0x01060014, 4, &dummy) == EMU_FAULT);
    assert(emu_machine_access(m, 0, EMU_READ, 0x01060020, 4, &dummy) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_WRITE, 0x01060020, 4, &dummy) == EMU_FAULT);

    /* RC tail & SCTRL bias mirror & 16-bit SW retention */
    assert(read_word(m, 0x01050400) == 0x03020003u);
    assert(read_word(m, 0x010502c0) == 0xe0ab1b8fu);
    write(m, 0x00800130, 0x00001610u);
    assert(read_word(m, 0x00800130) == 0x00161610u);
    write(m, 0x00800150, 0xdeadbeefu);
    assert(read_word(m, 0x00800150) == 0x0000beefu);

    /* BLE XVR write-only analog bank (0x00..0x3c) vs RW digital bank (0x80..0xf0) & ADDREG0 */
    write(m, 0x0080b400, 0x0426684eu);
    assert(read_word(m, 0x0080b400) == 0u);
    write(m, 0x0080b480, 0x3ba7a940u);
    assert(read_word(m, 0x0080b480) == 0x3ba7a940u);
    write(m, 0x00900990, 5u);
    assert(read_word(m, 0x00900990) == 5u);

    emu_machine_destroy(m);
}

static void assert_cpu_halts_on_mmio(uint32_t addr, bool is_write, bool wake_mac_modem, bool wake_ble_pwr, bool ungate_ble_clk) {
    emu_machine_t *m = emu_bl2028n_create(80000000, 0x3f8000);
    assert(m != NULL);
    if (wake_mac_modem) write(m, 0x80010c, 0x00010001u);
    if (wake_ble_pwr) write(m, 0x800114, 0x00010000u);
    if (ungate_ble_clk) write(m, 0x802010, 0u);
    // LDR r1, [r0] (0xe5901000) or STR r1, [r0] (0xe5801000)
    write(m, 0x3f8000, is_write ? 0xe5801000u : 0xe5901000u);
    assert(emu_machine_register_write(m, 0, 0, addr) == EMU_OK);
    assert(emu_machine_register_write(m, 0, 1, 1u) == EMU_OK);
    emu_execution_event_t ev;
    assert(emu_machine_step(m, &ev) == EMU_OK);
    assert(ev.fault == 1 && ev.outcome == EMU_TRAP);
    assert(emu_machine_backend(m, 0)->state(emu_machine_cpu_state(m, 0)) == EMU_FAULTED);
    assert(emu_machine_run(m, 1000) == EMU_BUSY);
    emu_machine_destroy(m);
}

static void silicon_bus_halt_negative_cases(void) {
    // Accessing powered-down BLE, Modem/AGC/MPB, or Wi-Fi MAC domains halts the CPU (AHB stall premise).
    assert_cpu_halts_on_mmio(0x0080b440u, false, true, false, false);  // BLE XVR with BLE PD=1
    assert_cpu_halts_on_mmio(0x00900804u, false, true, true, false);   // BLE Core with BLE clock gated
    assert_cpu_halts_on_mmio(0x00900990u, true, true, true, false);    // BLE ADDREG0 with BLE clock gated
    assert_cpu_halts_on_mmio(0x01000000u, false, false, true, true);   // Modem stat with Modem PD=1
    assert_cpu_halts_on_mmio(0x01060000u, false, false, true, true);   // MPB with Modem PD=1
    assert_cpu_halts_on_mmio(0xc0000000u, false, false, true, true);   // Wi-Fi MAC with MAC PD=1
    // Writing read-only Wi-Fi MAC MIB counters or MPB reserved/RXSTAT halts the CPU even when awake.
    assert_cpu_halts_on_mmio(0xc0000b70u, true, true, true, true);     // RO MAC MIB write
    assert_cpu_halts_on_mmio(0x01060014u, true, true, true, true);     // MPB reserved hole write
    assert_cpu_halts_on_mmio(0x01060020u, true, true, true, true);     // MPB RO RXSTAT0 write
}

int main(void) {
    timer_clock_profile();
    irda_and_cp15();
    modern_pwm_groups();
    watchdog_and_gpio_outputs();
    sdr_iq_capture();
    adc_wakeup();
    i2c_empty_bus();
    ble_cte();
    ble_exchange();
    uart_routes();
    meter_uart();
    swap_memory();
    seeded_pad_interrupts();
    mac_control();
    mac_airtime();
    mac_packets();
    thumb_ldm_base();
    flash_program();
    radio_control();
    dsp_and_wait();
    exceptions();
    saved_status();
    linked_exchange();
    halfword_transfers();
    register_shifts();
    multiply();
    calibrated_reads();
    thumb_pc_write();
    interwork();
    thumb_alu();
    dma_partial_word();
    dma_concurrent();
    calendar_mpb_phy_xvr_blocks();
    silicon_bus_halt_negative_cases();
    startup_registers();
    downloader_sweep();
    downloader();
    startup();
    puts("ARMv5 execution and BL2028N downloader tests passed");
    return 0;
}
