/* SPDX-License-Identifier: MIT */
#include "emu_machine.h"
#include "emu_wcet.h"
#undef NDEBUG
#include <assert.h>
#include <string.h>

static uint64_t reg(emu_machine_t *m, unsigned i) {
    uint64_t value;
    assert(emu_machine_register_read(m, 0, i, &value) == EMU_OK);
    return value;
}

static emu_execution_event_t step(emu_machine_t *m) {
    emu_execution_event_t event;
    assert(emu_machine_step(m, &event) == EMU_OK);
    return event;
}

static void core_and_bus(void) {
    // Execute a banked RAM write, upper IDATA and XRAM transfers, and a call/return.
    const uint8_t image[] = {
        0x75, 0xd0, 0x10, // MOV PSW,#10h
        0x78, 0x91,       // MOV R0,#91h
        0x76, 0x35,       // MOV @R0,#35h
        0xe6,             // MOV A,@R0
        0x24, 0x4b,       // ADD A,#4Bh
        0x90, 0x02, 0xff, // MOV DPTR,#02FFh
        0xf0,             // MOVX @DPTR,A
        0xe4,             // CLR A
        0xe0,             // MOVX A,@DPTR
        0x12, 0x00, 0x15, // LCALL 0015h
        0x80, 0xfe,       // SJMP self
        0x14,             // DEC A
        0x22,             // RET
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m && emu_machine_register_count(m, 0) == 15);
    assert(step(m).cycles == 3 && reg(m, 1) == 0x10);
    assert(step(m).cycles == 2 && reg(m, 7) == 0x91);
    assert(step(m).cycles == 3);
    assert(step(m).cycles == 4 && reg(m, 4) == 0x35);
    assert(step(m).cycles == 2 && reg(m, 4) == 0x80 && reg(m, 1) == 0x55);
    assert(step(m).cycles == 3 && reg(m, 5) == 0xff && reg(m, 6) == 2);
    assert(step(m).cycles == 5);
    assert(step(m).cycles == 1 && reg(m, 4) == 0);
    assert(step(m).cycles == 4 && reg(m, 4) == 0x80);

    emu_snapshot_t *snapshot;
    assert(emu_machine_snapshot(m, &snapshot) == EMU_OK);
    emu_insn_meta_t meta;
    assert(emu_machine_decode_meta(m, 0, 16, &meta) == EMU_OK && meta.kind == EMU_INSN_CALL && meta.target == 21 && meta.base_cycles == 4);
    assert(step(m).cycles == 4 && reg(m, 0) == 21 && reg(m, 2) == 9);
    assert(step(m).cycles == 1 && reg(m, 4) == 0x7f);
    assert(step(m).cycles == 5 && reg(m, 0) == 19 && reg(m, 2) == 7);
    assert(emu_machine_restore(m, snapshot) == EMU_OK && reg(m, 0) == 16 && reg(m, 4) == 0x80);
    emu_snapshot_destroy(snapshot);
    emu_machine_destroy(m);
}

static void gpio_latch_and_unmodeled_peripheral(void) {
    const uint8_t image[] = {0x75, 0xb1, 0xfe, 0x53, 0x80, 0xfe, 0xe5, 0x80, 0x75, 0xfb, 0x01};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    // Pin 1 is externally low. ANL P0,#FEh reads the latch and leaves bit 1 set.
    assert(emu_n76e003_set_gpio_input(m, 0, 2, 0) == EMU_OK);
    step(m);
    step(m);
    uint64_t latch;
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_PORT_LATCH_OFFSET, 1, &latch) == EMU_OK && latch == 0xfe);
    step(m);
    assert(reg(m, 4) == 0xfc);
    emu_execution_event_t event;
    assert(emu_machine_step(m, &event) == EMU_UNSUPPORTED);
    emu_machine_destroy(m);
}

static void timer0_interrupt(void) {
    const uint8_t image[] = {
        0x02,          0x00, 0x20, // reset jumps to main
        [0x0b] = 0x05, 0x23,       // INC 23h
        0xc2,          0x8c,       // CLR TR0
        0x32,                      // RETI
        [0x20] = 0x75, 0x8e, 0x08, // Timer 0 uses system clock
        0x75,          0x89, 0x01, // Mode 1
        0x75,          0x8c, 0xff, // TH0
        0x75,          0x8a, 0xfc, // TL0
        0x75,          0xa8, 0x82, // EA and ET0
        0xd2,          0x8c,       // SETB TR0
        0x80,          0xfe,       // SJMP self
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    emu_wcet_profiler_t *profiler = emu_wcet_create();
    assert(profiler);
    emu_wcet_attach(m, profiler);
    for (unsigned i = 0; i < 9; ++i) assert(step(m).outcome == EMU_INSN);
    uint64_t value;
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 8, 1, &value) == EMU_OK);
    assert((value & 0x20) != 0); // TF0 is visible before the interrupt request reaches the core.
    assert(step(m).outcome == EMU_INSN);
    assert(step(m).outcome == EMU_INSN);
    emu_execution_event_t event = step(m);
    assert(event.outcome == EMU_INTERRUPT && event.cycles == 4 && event.exception == 2 && event.next_address == 0x0b && reg(m, 2) == 9);
    step(m);
    step(m);
    event = step(m);
    assert(event.insn_class == EMU_INSN_EXCEPTION_RETURN && event.cycles == 5 && event.next_address == 0x31 && reg(m, 2) == 7);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + 0x23, 1, &value) == EMU_OK && value == 1);
    assert(emu_wcet_routine_count(profiler) == 1);
    emu_wcet_attach(m, NULL);
    emu_wcet_destroy(profiler);
    emu_machine_destroy(m);
}

static void timer_control_preserves_concurrent_overflow(void) {
    const uint8_t image[] = {
        0x75, 0x89, 0x00,                   // Both timers in mode 0
        0x75, 0x8e, 0x18,                   // Both timers use SYSCLK
        0x75, 0x8a, 0x1d, 0x75, 0x8c, 0xff, // Timer 0 overflows after three clocks
        0x75, 0x8b, 0x1d, 0x75, 0x8d, 0xff, // Timer 1 overflows at the same time
        0x43, 0x88, 0x50,                   // Start both timers
        0xc2, 0x8c,                         // Stop Timer 0 on the overflow boundary
        0x53, 0x88, 0xbf,                   // Stop Timer 1 without altering either overflow flag
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 9; ++i) step(m);
    const uint64_t sfr = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET;
    uint64_t value;
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x08, 1, &value) == EMU_OK && value == 0xa0);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x0a, 1, &value) == EMU_OK && value == 0x20);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x0b, 1, &value) == EMU_OK && value == 0x24);
    emu_machine_destroy(m);
}

static void timed_access_page_window(void) {
    const uint8_t image[] = {
        0x75, 0x91, 1, // Write with no key
        0xe5, 0x91, 0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55,
        0x00, // One cycle plus the three-cycle write fits
        0x75, 0x91, 1,    0xe5, 0x91, 0x75, 0xc7, 0xaa,
        0x00, // A cycle between keys makes the second key late
        0x75, 0xc7, 0x55, 0x75, 0x91, 0,    0xe5, 0x91, 0x75,
        0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x53, 0x91, 0xfe, // A four-cycle write fits without a gap
        0xe5, 0x91,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    step(m);
    step(m);
    assert(reg(m, 4) == 0);
    for (unsigned i = 0; i < 5; ++i) step(m);
    assert(reg(m, 4) == 1);
    for (unsigned i = 0; i < 5; ++i) step(m);
    assert(reg(m, 4) == 1);
    for (unsigned i = 0; i < 4; ++i) step(m);
    assert(reg(m, 4) == 0);
    assert(reg(m, 0) == sizeof(image));
    emu_machine_destroy(m);
}

static void timer0_external_count(void) {
    const uint8_t image[] = {
        0x75, 0x89, 0x0d,                               // Timer 0 mode 1, external count with INT0 gate
        0x75, 0x8a, 0xfe, 0x75, 0x8c, 0xff, 0xd2, 0x8c, // Start Timer 0
        0x80, 0xfe,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 4; ++i) step(m);
    const uint64_t sfr = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET;
    uint64_t value;
    for (unsigned gate = 0; gate < 2; ++gate) {
        assert(emu_n76e003_set_gpio_input(m, 3, 1, (uint8_t)gate) == EMU_OK);
        for (unsigned i = 0; i < 2; ++i) {
            assert(emu_n76e003_set_gpio_input(m, 0, 0x20, 0) == EMU_OK);
            step(m);
            step(m); // Holding T0 low must not count twice.
            assert(emu_n76e003_set_gpio_input(m, 0, 0x20, 0x20) == EMU_OK);
            step(m);
        }
        assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x0a, 1, &value) == EMU_OK && value == (gate ? 0 : 0xfe));
        assert(emu_machine_access(m, 0, EMU_READ, sfr + 8, 1, &value) == EMU_OK && (value & 0x30) == (gate ? 0x30 : 0x10));
    }
    emu_machine_destroy(m);
}

static void capture_ic6_filter(void) {
    const uint8_t image[] = {
        0x75, 0xf1, 0x77, // CAP0 and CAP1 both select IC6
        0x75, 0x93, 0x02, // CAP0 either edge, CAP1 falling
        0x75, 0x94, 0x10, // Filter CAP0 only
        0x75, 0x92, 0x30, // Enable both capture channels
        0xd2, 0xca,       // Run Timer 2
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0xfe,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 5; ++i) step(m);
    assert(emu_n76e003_set_gpio_input(m, 0, 0x20, 0) == EMU_OK);
    step(m);
    const uint64_t sfr = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET;
    uint64_t value;
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x12, 1, &value) == EMU_OK && value == 0x32);
    for (unsigned i = 0; i < 4; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x12, 1, &value) == EMU_OK && value == 0x33);
    uint64_t cap0, cap1;
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x64, 1, &cap0) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x66, 1, &cap1) == EMU_OK);
    assert(cap0 == cap1 + 4);
    emu_machine_destroy(m);
}

static void capture_reload_hold(void) {
    const uint8_t image[] = {
        0x75, 0xf1, 0x77, 0x75, 0x93, 2,    0x75, 0x92, 0x10, // CAP0 either edge on IC6
        0x75, 0xca, 0x30, 0x75, 0xc9, 0x81, 0xd2, 0xca,       // Reload on CAP0 at SYSCLK
        0,    0,    0,    0,    0,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 6; ++i) step(m);
    assert(emu_n76e003_set_gpio_input(m, 0, 0x20, 0) == EMU_OK);
    for (unsigned i = 0; i < 4; ++i) step(m);
    assert(emu_n76e003_set_gpio_input(m, 0, 0x20, 0x20) == EMU_OK);
    step(m);
    uint64_t value;
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x64, 1, &value) == EMU_OK);
    assert(value == 0x33);
    emu_machine_destroy(m);
}

static void pwm2_alternate_output(void) {
    const uint8_t image[72] = {
        0x75, 0xb1, 0xdf, 0x75, 0xb2, 0x20,                               // Push-pull P0.5
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x91, 1, 0x75, 0xc6, 4, // Page 1 PIOCON1 selects PWM2 on P0.5
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x91, 0,
        0x75, 0xd9, 31, 0x75, 0xdc, 3, 0x75, 0xd8, 0xc0, 0, // A prior period with different duty
        0x75, 0xd8, 0x10, 0x75, 0xd9, 15, 0x75, 0xdc, 8, 0x75, 0xda, 8, 0x75, 0xd8, 0xc0,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 19; ++i) step(m);
    const uint64_t pwmcon = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x58;
    for (unsigned i = 0; i < 16; ++i) {
        uint8_t level, strong;
        assert(emu_n76e003_get_gpio(m, 0, &level, &strong) == EMU_OK && (strong & 0x20));
        assert(((level & 0x20) != 0) == (i < 8));
        uint64_t control;
        assert(emu_machine_access(m, 0, EMU_READ, pwmcon, 1, &control) == EMU_OK);
        assert(control == (i < 9 ? 0xc0 : i < 15 ? 0xe0 : 0xa0));
        step(m);
    }
    emu_machine_destroy(m);
}

static void pwm_latch_brake(void) {
    const uint8_t image[40] = {0x75, 0xb3, 0xef, 0x75, 0xb4, 0x10, 0x75, 0xdf, 8, 0x75, 0xd9, 127,
                               0x75, 0xd8, 0xc0, 0xc2, 0x94};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 6; ++i) step(m);
    const uint64_t fbd = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x57;
    for (unsigned i = 1; i <= 10; ++i) {
        step(m);
        uint64_t value;
        assert(emu_machine_access(m, 0, EMU_READ, fbd, 1, &value) == EMU_OK && value == (i >= 9 ? 0x80 : 0));
        assert(emu_machine_access(m, 0, EMU_READ, fbd + 1, 1, &value) == EMU_OK && value == (i < 10 ? 0xa0 : 0x20));
    }
    emu_machine_destroy(m);
}

static void pwm_pair_and_brake(void) {
    const uint8_t image[128] = {
        0x75, 0xb1, 0xf5, 0x75, 0xb2, 0x0a,                                                    // PWM4/5 push-pull
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x91, 1,    0x75, 0xcc, 8,    0x75, 0xcd, 3, // Page 1 duty registers
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x91, 0,    0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55,
        0x75, 0xf9, 4,    0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0xfa, 1, // Two clocks dead time
        0x75, 0xd9, 15,   0x75, 0xde, 0x30, 0x75, 0xdf, 0x48, 0x75, 0xd7, 0x10, 0x75, 0xd8, 0xc0,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 22; ++i) step(m);
    unsigned first = 0, second = 0;
    uint8_t level, strong;
    for (unsigned i = 0; i < 16; ++i) {
        assert(emu_n76e003_get_gpio(m, 0, &level, &strong) == EMU_OK);
        assert((level & 10) != 10);
        first += (level & 2) != 0;
        second += (level & 8) != 0;
        step(m);
    }
    assert(first == 6 && second == 6);
    assert(emu_n76e003_set_gpio_input(m, 1, 0x10, 0) == EMU_OK);
    const uint64_t fbd = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x57;
    uint64_t value;
    for (unsigned i = 0; i < 7; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, fbd, 1, &value) == EMU_OK && value == 0x10);
    step(m);
    assert(emu_machine_access(m, 0, EMU_READ, fbd, 1, &value) == EMU_OK && value == 0x90);
    assert(emu_n76e003_get_gpio(m, 0, &level, &strong) == EMU_OK && (level & 10) == 2);
    emu_machine_destroy(m);
}

static void spi_master_completion(void) {
    const uint8_t image[128] = {0x75, 0xd7, 0}; // Clear brake data before enabling peripherals.
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    step(m);
    const uint64_t sfr = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET - 0x80;
    uint64_t value = 0x56; // CPHA, SYSCLK/8, zero interval
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xf3, 1, &value) == EMU_OK);
    value = 8;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xf4, 1, &value) == EMU_OK);
    value = 0x55;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xf5, 1, &value) == EMU_OK);
    for (unsigned i = 0; i < 77; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xf4, 1, &value) == EMU_OK && value == 8);
    step(m);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xf4, 1, &value) == EMU_OK && value == 0x88);
    emu_machine_destroy(m);
}

static void adc_brake_before_conversion(void) {
    const uint8_t image[] = {0x75, 0xe1, 1, 0x75, 0xe2, 0xa0, 0xe5, 0xd7, 0x75, 0xd7, 0, 0xe5, 0xd7,
                             0x75, 0xce, 1, 0x75, 0xd7, 0, 0xe5, 0xd7};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 1; i <= 8; ++i) {
        step(m);
        if (i == 3 || i == 5) assert(reg(m, 4) == 0x80);
    }
    assert(reg(m, 4) == 0);
    emu_machine_destroy(m);
}

static void adc_start_boundary(void) {
    const unsigned clocks[] = {29, 30, 32, 32};
    for (unsigned input = 0; input < 4; ++input) {
        unsigned ch = input == 3 ? 8 : 4;
        const uint8_t image[288] = {[240] = 0x75, 0xe8, (uint8_t)ch, 0xd2, 0xee};
        emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
        const uint64_t sfr = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET - 0x80;
        assert(m);
        uint64_t value = 1;
        assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xe1, 1, &value) == EMU_OK);
        if (input < 2) assert(emu_n76e003_set_gpio_input(m, 0, 0x20, input ? 0 : 0x20) == EMU_OK);
        for (unsigned i = 0; i < 240; ++i) step(m);
        step(m);
        step(m);
        for (unsigned i = 0; i + 1 < clocks[input]; ++i) step(m);
        assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xe8, 1, &value) == EMU_OK && value == (0x40 | ch));
        step(m);
        assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xe8, 1, &value) == EMU_OK && value == (0x80 | ch));
        emu_machine_destroy(m);
    }
}

static void spi_master_and_adc(void) {
    const uint8_t image[] = {0x80, 0xfe};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    const uint64_t sfr = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET - 0x80;
    uint64_t value = 0x51;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xf3, 1, &value) == EMU_OK);
    value = 8; // No mode fault while selecting no peer.
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xf4, 1, &value) == EMU_OK);
    value = 0x55;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xf5, 1, &value) == EMU_OK);
    for (unsigned i = 0; i < 16; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xf4, 1, &value) == EMU_OK && value == 0x88);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xf5, 1, &value) == EMU_OK && value == 0xff);

    assert(emu_n76e003_set_analog_input(m, 4, 1650) == EMU_OK);
    value = 1;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xe1, 1, &value) == EMU_OK);
    for (unsigned i = 0; i < 80; ++i) step(m);
    value = 0x44;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xe8, 1, &value) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xe8, 1, &value) == EMU_OK && value == 0x44);
    for (unsigned i = 0; i < 11; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xe8, 1, &value) == EMU_OK && value == 0x84);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xc3, 1, &value) == EMU_OK && value == 0x80);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xc2, 1, &value) == EMU_OK && value == 0);
    emu_machine_destroy(m);
}

static void timer_arbitration(void) {
    for (unsigned gap = 2; gap <= 3; ++gap) {
        const uint8_t image[128] = {
            0x75, 0x89, 0x22, 0x75, 0x8e, 0x18, 0x75, 0x8a, (uint8_t)(0xf0 - gap), 0x75, 0x8b, 0xf0, 0x75, 0xa8, 0x8a, 0x75, 0x88, 0x50,
        };
        emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
        assert(m);
        for (unsigned i = 0; i < 28; ++i) assert(step(m).outcome == EMU_INSN);
        emu_execution_event_t event = step(m);
        assert(event.outcome == EMU_INTERRUPT);
        // Timer 0 wins equal priority only in the last two arbitration clocks.
        assert(event.exception == (gap == 2 ? 2 : 4));
        emu_machine_destroy(m);
    }
}

static void timer3_stop_overflow(void) {
    for (unsigned gap = 0; gap <= 3; ++gap) {
        uint8_t image[28] = {0x75, 0xc5, 0xf6, 0x75, 0xc6, 0xff, 0x75, 0xc4, 8};
        image[17 + gap] = 0x75;
        image[18 + gap] = 0xc4;
        image[20 + gap] = 0xe5;
        image[21 + gap] = 0xc4;
        emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
        assert(m);
        for (unsigned i = 0; i < 13 + gap; ++i) step(m);
        assert(reg(m, 4) == (gap <= 2 ? 0x10 : 0));
        emu_machine_destroy(m);
    }
}

static void timer3_flag_visibility(void) {
    for (unsigned divider = 0; divider < 4; ++divider) {
        const uint8_t image[40] = {0x75, 0xc5, 0xfd, 0x75, 0xc6, 0xff, 0x75, 0xc4, (uint8_t)(8 | divider)};
        emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
        const uint64_t control = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x44;
        assert(m);
        for (unsigned i = 0; i < 2 + (3u << divider); ++i) step(m);
        uint64_t value;
        assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == (8 | divider));
        step(m);
        assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == (0x18 | divider));
        emu_machine_destroy(m);
    }
}

static void timer3_restart(void) {
    for (unsigned gap = 6; gap <= 8; ++gap) {
        uint8_t image[40] = {0x75, 0xc5, 0xf6, 0x75, 0xc6, 0xff, 0x75, 0xc4, 8};
        const uint8_t restart[] = {0x75, 0xc4, 0, 0x75, 0xc4, 0, 0x75, 0xc5, 0x9c, 0x75, 0xc4, 8, 0xe5, 0xc4};
        memcpy(image + 9 + gap, restart, sizeof(restart));
        emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
        assert(m);
        for (unsigned i = 0; i < 8 + gap; ++i) step(m);
        assert(reg(m, 4) == (gap == 7 ? 0x18 : 8));
        emu_machine_destroy(m);
    }
}

static void timer3_extended_interrupt(void) {
    const uint8_t image[] = {
        0x75, 0xc5, 0xfc,
        0x75, 0xc6, 0xff, // Timer 3 reload interval of four clocks
        0x75, 0x9c, 2,
        0x75, 0xa8, 0x80, // ET3 and EA
        0x75, 0xc4, 8,    // Start Timer 3
        0x80, 0xfe, [0x83] = 0x32,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 8; ++i) assert(step(m).outcome == EMU_INSN);
    emu_execution_event_t event = step(m);
    assert(event.outcome == EMU_INTERRUPT && event.exception == 17 && event.next_address == 0x83);
    assert(step(m).next_address == 15);
    emu_machine_destroy(m);
}

static void wake_timer_reload(void) {
    const uint8_t image[] = {0x80, 0xfe};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 30000);
    assert(m);
    const uint64_t sfr = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET - 0x80;
    uint64_t value = 0xfe;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0x86, 1, &value) == EMU_OK);
    value = 0x09;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0x8f, 1, &value) == EMU_OK);
    for (unsigned period = 0; period < 2; ++period) {
        for (unsigned i = 0; i < 7; ++i) step(m);
        assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x8f, 1, &value) == EMU_OK && value == 0x09);
        step(m);
        assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x8f, 1, &value) == EMU_OK && value == 0x19);
        value = 0x09;
        assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0x8f, 1, &value) == EMU_OK);
    }
    emu_machine_destroy(m);
}

static void decode_opcode_map(void) {
    uint8_t image[1024] = {0};
    for (unsigned op = 0; op < 256; ++op) image[op * 4] = (uint8_t)op;
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned op = 0; op < 256; ++op) {
        emu_insn_meta_t meta;
        emu_result_t status = emu_machine_decode_meta(m, 0, op * 4, &meta);
        if (op == 0xa5)
            assert(status == EMU_UNSUPPORTED);
        else
            assert(status == EMU_OK && meta.length >= 1 && meta.length <= 3 && meta.base_cycles > 0);
    }
    emu_machine_destroy(m);
}

static void uart_asynchronous(void) {
    const uint8_t image[1024] = {0};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    const uint64_t sfr = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET - 0x80;
    uint64_t value = 0xbf;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xb1, 1, &value) == EMU_OK);
    value = 0x40;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xb2, 1, &value) == EMU_OK);
    value = 0x98; // Mode 2, REN and TB8
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0x98, 1, &value) == EMU_OK);
    value = 0x69;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0x99, 1, &value) == EMU_OK);
    unsigned tx = (1u << 10) | (1u << 9) | (0x69u << 1);
    unsigned rx = (1u << 10) | (1u << 9) | (0x96u << 1);
    for (unsigned bit = 0; bit < 11; ++bit) {
        uint8_t levels, outputs;
        assert(emu_n76e003_get_gpio(m, 0, &levels, &outputs) == EMU_OK);
        assert(((levels >> 6) & 1u) == ((tx >> bit) & 1u));
        assert(emu_n76e003_set_gpio_input(m, 0, 0x80, (uint8_t)(((rx >> bit) & 1u) << 7)) == EMU_OK);
        for (unsigned cycle = 0; cycle < 64; ++cycle) step(m);
    }
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x98, 1, &value) == EMU_OK && value == 0x9f);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0x99, 1, &value) == EMU_OK && value == 0x96);
    emu_machine_destroy(m);
}

static void watchdog_timed_access(void) {
    const uint8_t image[160] = {
        0x75, 0xaa, 0x80, // Unauthorized WDCON write.
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0xaa, 0xc0,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 20000);
    uint64_t value;
    const uint64_t control = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x2a;
    assert(m);
    step(m);
    assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == 7);
    for (unsigned i = 0; i < 3; ++i) step(m);
    for (unsigned i = 0; i < 120; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == 0x80);
    for (unsigned i = 0; i < 8; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == 0xa0);
    emu_machine_destroy(m);
}

static void i2c_master_address_ack(void) {
    const uint8_t image[256] = {0};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    uint64_t value = 2;
    const uint64_t sfr = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET - 0x80;
    assert(m);
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xbe, 1, &value) == EMU_OK);
    value = 0x60;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xc0, 1, &value) == EMU_OK);
    for (unsigned i = 0; i < 12; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xbd, 1, &value) == EMU_OK && value == 0x08);
    value = 0xa0;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xbc, 1, &value) == EMU_OK);
    value = 0x40;
    assert(emu_machine_access(m, 0, EMU_WRITE, sfr + 0xc0, 1, &value) == EMU_OK);
    for (unsigned i = 0; i < 96; ++i) step(m);
    assert(emu_n76e003_set_gpio_input(m, 1, 0x10, 0) == EMU_OK);
    for (unsigned i = 0; i < 20; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xbd, 1, &value) == EMU_OK && value == 8);
    step(m);
    assert(emu_machine_access(m, 0, EMU_READ, sfr + 0xbd, 1, &value) == EMU_OK && value == 0x18);
    emu_machine_destroy(m);
}

static void aprom_program_and_restore(void) {
    const uint8_t image[] = {
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x9f, 1,    0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0xa5,
        1,    0x75, 0xa7, 0x43, 0x75, 0xa6, 0x7f, 0x75, 0xae, 0x55, 0x75, 0xaf, 0x21, 0x75, 0xa4, 1, // Unprotected trigger ignored
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0xa4, 1,    0x75, 0xae, 0xff, 0x75, 0xaf, 0x22, 0x75, 0xc7,
        0xaa, 0x75, 0xc7, 0x55, 0x75, 0xa4, 1,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 13; ++i) step(m);
    uint64_t value;
    assert(emu_machine_access(m, 0, EMU_READ, 0x437f, 1, &value) == EMU_OK && value == 0xff);
    assert(step(m).cycles == 337);
    assert(emu_machine_access(m, 0, EMU_READ, 0x437f, 1, &value) == EMU_OK && value == 0x55);
    emu_snapshot_t *snapshot;
    assert(emu_machine_snapshot(m, &snapshot) == EMU_OK);
    for (unsigned i = 0; i < 4; ++i) step(m);
    assert(step(m).cycles == 80932);
    assert(emu_machine_access(m, 0, EMU_READ, 0x437f, 1, &value) == EMU_OK && value == 0xff);
    assert(emu_machine_restore(m, snapshot) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, 0x437f, 1, &value) == EMU_OK && value == 0x55);
    emu_snapshot_destroy(snapshot);
    emu_machine_destroy(m);
}

static void protected_clock_switch(void) {
    const uint8_t image[] = {
        0x75, 0x96, 4,    0xe5, 0x96, // Unprotected write ignored
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x96, 4, 0xe5, 0x96,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    step(m);
    step(m);
    assert(reg(m, 4) == 0x30);
    for (unsigned i = 0; i < 4; ++i) step(m);
    assert(reg(m, 4) == 0x34);
    emu_machine_destroy(m);
}

static void brownout_sampling(void) {
    const uint8_t image[] = {0x80, 0xfe};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    const uint64_t control = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x23;
    uint64_t value = 2;
    assert(emu_machine_access(m, 0, EMU_WRITE, control + 8, 1, &value) == EMU_OK);
    value = 0x80;
    assert(emu_machine_access(m, 0, EMU_WRITE, control, 1, &value) == EMU_OK);
    for (unsigned i = 0; i < 9600; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == 0x80);
    for (unsigned i = 0; i < 6; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == 0x89);
    emu_machine_destroy(m);
}

static void brownout_hysteresis(void) {
    const uint8_t image[4096] = {0};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    uint64_t value = 0xa0;
    const uint64_t control = EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x23;
    assert(m);
    assert(emu_machine_access(m, 0, EMU_WRITE, control, 1, &value) == EMU_OK);
    for (unsigned i = 0; i < 3200; ++i) step(m);
    assert(emu_n76e003_set_supply(m, 2600) == EMU_OK);
    for (unsigned i = 0; i < 47; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == 0xa0);
    step(m);
    assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == 0xa9);
    assert(emu_n76e003_set_supply(m, 2725) == EMU_OK);
    for (unsigned i = 0; i < 48; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == 0xa9);
    assert(emu_n76e003_set_supply(m, 2800) == EMU_OK);
    for (unsigned i = 0; i < 16; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, control, 1, &value) == EMU_OK && value == 0xa8);
    emu_machine_destroy(m);
}

static void clock_output_and_timer1_split_prescale(void) {
    // Enable CLO on P1.1 and verify Timer 1 split-mode SYSCLK/12 phase is not reset by TR1.
    const uint8_t image[64] = {
        0x75, 0xb3, 0x00, 0x75, 0xb4, 0x02, // P1.1 push-pull
        0x75, 0x8e, 0x02,                   // CKCON = CLOEN
        0x75, 0x89, 0x13,                   // TMOD = T0 split + T1 mode 1
        0x75, 0x8a, 0x00, 0x75, 0x8c, 0x00, // TL0 = TH0 = 0
        0x75, 0x8b, 0x00, 0x75, 0x8d, 0x00, // TL1 = TH1 = 0
        0x75, 0x88, 0x50,                   // TR0 | TR1
        0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, // 20 NOPs
        0x75, 0x88, 0x00, 0x75, 0x89, 0x00, // stop
        0x80, 0xfe,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 3; ++i) step(m);
    uint8_t l0 = 0, l1 = 0, strong = 0;
    assert(emu_n76e003_get_gpio(m, 1, &l0, &strong) == EMU_OK && (strong & 2));
    step(m);
    assert(emu_n76e003_get_gpio(m, 1, &l1, &strong) == EMU_OK && ((l1 ^ l0) & 2));
    for (unsigned i = 0; i < 30; ++i) step(m);
    uint64_t tl0 = 0, th0 = 0, tl1 = 0;
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x0a, 1, &tl0) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x0c, 1, &th0) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x0b, 1, &tl1) == EMU_OK);
    assert(tl0 == 1 && th0 == 1 && tl1 == 3);
    emu_machine_destroy(m);
}

static void pwm_intc_and_adc_pwm_triggers(void) {
    // Center-aligned PWMINTC central point (INTTYP=2) on ch 2 + ADC trigger on PWM4 central point.
    const uint8_t image[96] = {
        0x75, 0xdf, 0x10,                                                 // center-aligned PWM
        0x75, 0xd9, 31, 0x75, 0xd1, 0,                                    // period = 31
        0x75, 0xdc, 20, 0x75, 0xd4, 0,                                    // ch2 duty = 20
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x91, 1,                // page 1
        0x75, 0xb7, 0x22,                                                 // PWMINTC: central point, ch 2
        0x75, 0xcc, 24, 0x75, 0xc4, 0,                                    // PWM4 duty = 24
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x91, 0,                // page 0
        0x75, 0xe8, 0x24,                                                 // ADCCON0: ETGP=2 (PWM4), AIN4
        0x75, 0xe1, 0x0b,                                                 // ADCCON1: ADCEN | ADCEX | ETGTYP=2 (central)
        0x75, 0xd8, 0xc0,                                                 // PWMRUN | LOAD
        0x80, 0xfe,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 60; ++i) step(m);
    uint64_t pwmcon = 0, adccon0 = 0;
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x58, 1, &pwmcon) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x68, 1, &adccon0) == EMU_OK);
    assert((pwmcon & 0x20) != 0);
    assert((adccon0 & 0xc0) != 0); // triggered (busy or complete)
    emu_machine_destroy(m);
}

static void i2c_timeout_and_slave_mode(void) {
    // 1. I2TOC 14-bit timeout counter (DIV=0 -> 16384 clocks).
    const uint8_t image[32] = {0x75, 0xc0, 0x44, 0x75, 0xc1, 0x50, 0x75, 0xbf, 0x04, 0x80, 0xfe};
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 4; ++i) step(m);
    uint64_t i2toc = 0;
    for (unsigned i = 0; i < 5500; ++i) step(m);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x3f, 1, &i2toc) == EMU_OK);
    assert(i2toc == 0x05);
    // 2. I2C slave receives START + SLA+W (0x50) -> status 0x60.
    // P1.3 = SCL (bit 3 = 0x08), P1.4 = SDA (bit 4 = 0x10).
    assert(emu_n76e003_set_gpio_input(m, 1, 0x18, 0x18) == EMU_OK);
    step(m);
    assert(emu_n76e003_set_gpio_input(m, 1, 0x18, 0x08) == EMU_OK); // START (SDA falls while SCL high)
    step(m);
    assert(emu_n76e003_set_gpio_input(m, 1, 0x18, 0x00) == EMU_OK);
    step(m);
    for (int bit = 7; bit >= 0; --bit) {
        uint8_t sda = ((0x50 >> bit) & 1) ? 0x10 : 0x00;
        assert(emu_n76e003_set_gpio_input(m, 1, 0x18, sda) == EMU_OK);
        step(m);
        assert(emu_n76e003_set_gpio_input(m, 1, 0x18, sda | 0x08) == EMU_OK);
        step(m);
        assert(emu_n76e003_set_gpio_input(m, 1, 0x18, sda) == EMU_OK);
        step(m);
    }
    assert(emu_n76e003_set_gpio_input(m, 1, 0x18, 0x10) == EMU_OK); // release SDA for ACK
    step(m);
    assert(emu_n76e003_set_gpio_input(m, 1, 0x18, 0x18) == EMU_OK);
    step(m);
    assert(emu_n76e003_set_gpio_input(m, 1, 0x18, 0x10) == EMU_OK);
    step(m);
    uint64_t status = 0;
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x3d, 1, &status) == EMU_OK);
    assert(status == 0x60);
    emu_machine_destroy(m);
}

static void uart0_mode0_and_iap_reads(void) {
    // UART0 Mode 0 TX (SM2=1) + IAP read CID (0x0b -> 0xda) and DID (0x0c -> 0x50/0x36).
    const uint8_t image[96] = {
        0x75, 0x98, 0x20, 0x75, 0x99, 0xa5,                               // UART0 Mode 0 SM2=1, SBUF=0xA5
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x9f, 0x01,             // CHPCON.IAPEN = 1
        0x75, 0xaf, 0x0b, 0x75, 0xa6, 0x00, 0x75, 0xa7, 0x00,             // Read CID
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0xa4, 0x01,             // IAPTRG = 1
        0x85, 0xae, 0x30,                                                 // save CID -> 0x30
        0x75, 0xaf, 0x0c, 0x75, 0xa6, 0x01,                               // Read DID high
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0xa4, 0x01,             // IAPTRG = 1
        0x85, 0xae, 0x31,                                                 // save DIDH -> 0x31
        0x80, 0xfe,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 40; ++i) step(m);
    uint64_t scon = 0, cid = 0, didh = 0, mod = 0;
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x18, 1, &scon) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + 0x30, 1, &cid) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + 0x31, 1, &didh) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_N76E003_IAP_CYCLES_OFFSET, 1, &mod) == EMU_OK);
    assert((scon & 2) != 0 && cid == 0xda && didh == 0x36 && mod == 0);
    emu_machine_destroy(m);
}

static void power_modes_idle_and_pd(void) {
    // Enter Idle woken by Timer 0, then Power-Down woken by WKT.
    uint8_t image[256] = {0};
    image[0] = 0x02;
    image[1] = 0x00;
    image[2] = 0xa0;
    // Timer 0 ISR at 0x0b: CLR TR0; INC 0x30; RETI
    const uint8_t h0[] = {0xc2, 0x8c, 0x05, 0x30, 0x32};
    memcpy(image + 0x0b, h0, sizeof(h0));
    // WKT ISR at 0x8b: MOV WKCON, #0; INC 0x31; RETI
    const uint8_t hw[] = {0x75, 0x8f, 0x00, 0x05, 0x31, 0x32};
    memcpy(image + 0x8b, hw, sizeof(hw));
    const uint8_t main_code[] = {
        0x75, 0x89, 0x11, 0x75, 0x8e, 0x18, 0x75, 0x8a, 0xe0, 0x75, 0x8c, 0xff, // T0 = -32 @ SYSCLK
        0x75, 0xa8, 0x82, 0xd2, 0x8c, 0x75, 0x87, 0x01,                         // EA|ET0, SETB TR0, PCON.IDL=1
        0x75, 0x86, 0xfe, 0x75, 0x9c, 0x04, 0x75, 0xa8, 0x80, 0x75, 0x8f, 0x08, // WKT RWK=0xFE, EWKT, WKTR
        0x75, 0x87, 0x02,                                                       // PCON.PD=1
        0x80, 0xfe,
    };
    memcpy(image + 0xa0, main_code, sizeof(main_code));
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 400; ++i) step(m);
    uint64_t r0 = 0, r1 = 0, pcon = 0;
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + 0x30, 1, &r0) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + 0x31, 1, &r1) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 0x07, 1, &pcon) == EMU_OK);
    assert(r0 == 1 && r1 == 1 && (pcon & 3) == 0);
    emu_machine_destroy(m);
}

static void external_clock_cken_and_ckswt(void) {
    // TA-protected CKEN.EXTEN enable and CKSWT external clock request sets CKSWTF and clock_changed.
    const uint8_t image[64] = {
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x97, 0xf0, // CKEN = 0xF0
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x96, 0x02, // CKSWT = 0x02 (EXTCLK)
        0x85, 0x97, 0x30, 0x85, 0x96, 0x31,                   // save CKEN, CKSWT
        0x75, 0xc7, 0xaa, 0x75, 0xc7, 0x55, 0x75, 0x96, 0x00, // back to HIRC
        0x80, 0xfe,
    };
    emu_machine_t *m = emu_n76e003_create(image, sizeof(image), 16000000);
    assert(m);
    for (unsigned i = 0; i < 16; ++i) step(m);
    uint64_t cken = 0, ckswt = 0, changed = 0;
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + 0x30, 1, &cken) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + 0x31, 1, &ckswt) == EMU_OK);
    assert(emu_machine_access(m, 0, EMU_READ, EMU_N76E003_DATA_BASE + EMU_N76E003_CLOCK_CHANGED_OFFSET, 1, &changed) == EMU_OK);
    assert(cken == 0xf1 && ckswt == 0x32 && changed == 1);
    emu_machine_destroy(m);
}

int main(void) {
    core_and_bus();
    gpio_latch_and_unmodeled_peripheral();
    timer0_interrupt();
    timer_control_preserves_concurrent_overflow();
    timed_access_page_window();
    timer0_external_count();
    capture_ic6_filter();
    capture_reload_hold();
    pwm2_alternate_output();
    pwm_latch_brake();
    pwm_pair_and_brake();
    spi_master_completion();
    adc_brake_before_conversion();
    adc_start_boundary();
    spi_master_and_adc();
    timer_arbitration();
    timer3_stop_overflow();
    timer3_flag_visibility();
    timer3_restart();
    timer3_extended_interrupt();
    wake_timer_reload();
    uart_asynchronous();
    watchdog_timed_access();
    i2c_master_address_ack();
    aprom_program_and_restore();
    protected_clock_switch();
    brownout_sampling();
    brownout_hysteresis();
    clock_output_and_timer1_split_prescale();
    pwm_intc_and_adc_pwm_triggers();
    i2c_timeout_and_slave_mode();
    uart0_mode0_and_iap_reads();
    power_modes_idle_and_pd();
    external_clock_cken_and_ckswt();
    decode_opcode_map();
    return 0;
}
