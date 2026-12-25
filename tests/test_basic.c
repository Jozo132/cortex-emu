#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include "cortex_emu.h"
#include "cortex_emu_internal.h"
#define CORTEX_EMU_MCU_MATRIX_IMPLEMENTATION
#include "mcu_support_matrix.h"

static void die(const char *msg) {
    fprintf(stderr, "FAIL: %s\n", msg);
    exit(1);
}

static void test_thumb2_uxtb(void) {
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("Thumb-2 UXTB test allocation");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M3, 0x08000000, 16384, 0x20000000, 2048, 8000000);
    cortex_emu_load_flash(machine, 0, 0x20000800u);
    cortex_emu_load_flash(machine, 4, 0x08000009u);
    cortex_emu_load_flash(machine, 8, 0xfc80fa5fu);
    cortex_emu_load_flash(machine, 12, 0xf990fa5fu);
    cortex_emu_reset(machine);
    cortex_emu_set_reg(machine, 0, 0xabcd1242u);
    if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 12) != 0x42u) die("UXTB.W r12, r0");
    if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 9) != 0x12u) die("UXTB.W r9, r0, ROR #8");
    if (cortex_emu_get_fault_count(machine)) die("UXTB.W faulted");
    cortex_emu_destroy(machine);
}

static void test_m33_smlabb_lr(void) {
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("SMLABB test allocation");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M33, 0x08000000, 16384, 0x20000000, 2048, 8000000);
    cortex_emu_load_flash(machine, 0, 0x20000800u);
    cortex_emu_load_flash(machine, 4, 0x08000009u);
    cortex_emu_load_flash(machine, 8, 0xe009fb10u);
    cortex_emu_reset(machine);
    cortex_emu_set_reg(machine, 0, 3);
    cortex_emu_set_reg(machine, 9, 0xfffeu);
    cortex_emu_set_reg(machine, 14, 5);
    if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != UINT32_MAX || cortex_emu_get_fault_count(machine))
        die("SMLABB with LR accumulator");
    cortex_emu_reset(machine);
    machine->cpu_features &= ~EMU_FEATURE_DSP;
    cortex_emu_set_reg(machine, 0, 3);
    cortex_emu_set_reg(machine, 9, 0xfffeu);
    cortex_emu_set_reg(machine, 14, 5);
    cortex_emu_step(machine);
    if (!cortex_emu_get_fault_count(machine)) die("SMLABB without DSP must not execute");
    cortex_emu_destroy(machine);
}

static void test_smla_halfwords(void) {
    const uint32_t cores[] = {CORTEX_EMU_CORE_M4, CORTEX_EMU_CORE_M33};
    const uint32_t expected[] = {(uint32_t)(-1073709056 + 5), 1073741829u, (uint32_t)(-32767 + 5), 32773u};
    for (size_t core = 0; core < sizeof cores / sizeof cores[0]; ++core) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("SMLA halfword test allocation");
        cortex_emu_configure(machine, cores[core], 0x08000000, 16384, 0x20000000, 2048, 8000000);
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        for (uint32_t variant = 0; variant < 4; ++variant) {
            cortex_emu_load_flash(machine, 8, ((0xe009u | (variant << 4)) << 16) | 0xfb10u);
            cortex_emu_reset(machine);
            cortex_emu_set_reg(machine, 0, 0xffff8000u);
            cortex_emu_set_reg(machine, 9, 0x80007fffu);
            cortex_emu_set_reg(machine, 14, 5);
            if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != expected[variant] || cortex_emu_get_fault_count(machine))
                die("SMLA halfword selection");
        }
        for (uint32_t variant = 0; variant < 4; ++variant) {
            cortex_emu_load_flash(machine, 8, ((0xf009u | (variant << 4)) << 16) | 0xfb10u);
            cortex_emu_reset(machine);
            cortex_emu_set_reg(machine, 0, 0xffff8000u);
            cortex_emu_set_reg(machine, 9, 0x80007fffu);
            cortex_emu_set_reg(machine, CORTEX_EMU_REG_XPSR, 0x09000000u);
            if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != expected[variant] - 5u ||
                !(cortex_emu_get_reg(machine, CORTEX_EMU_REG_XPSR) & (1u << 27)) || cortex_emu_get_fault_count(machine))
                die("SMUL halfword selection and preserved Q");
        }
        cortex_emu_load_flash(machine, 8, 0xfe1efb1eu);
        cortex_emu_reset(machine);
        cortex_emu_set_reg(machine, 14, 0x00020003u);
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 14) != 6 || cortex_emu_get_fault_count(machine))
            die("SMULBT LR register alias");
        cortex_emu_load_flash(machine, 8, 0xe009fb10u);
        cortex_emu_reset(machine);
        cortex_emu_set_reg(machine, 0, 0x00007fffu);
        cortex_emu_set_reg(machine, 9, 0x00007fffu);
        cortex_emu_set_reg(machine, 14, 0x7fffffffu);
        if (!cortex_emu_step(machine) || !(cortex_emu_get_reg(machine, CORTEX_EMU_REG_XPSR) & (1u << 27))) die("SMLABB sticky Q overflow");
        uint32_t random = 0x57a1c0deu;
        for (uint32_t variant = 0; variant < 4; ++variant) {
            cortex_emu_load_flash(machine, 8, ((0xe009u | (variant << 4)) << 16) | 0xfb10u);
            for (unsigned sample = 0; sample < 64; ++sample) {
                random ^= random << 13;
                random ^= random >> 17;
                random ^= random << 5;
                uint32_t left = random;
                random ^= random << 13;
                random ^= random >> 17;
                random ^= random << 5;
                uint32_t right = random;
                random ^= random << 13;
                random ^= random >> 17;
                random ^= random << 5;
                uint32_t accumulator = random;
                uint32_t left_half = (left >> ((variant & 2u) ? 16u : 0u)) & 0xffffu;
                uint32_t right_half = (right >> ((variant & 1u) ? 16u : 0u)) & 0xffffu;
                int64_t left_signed = (int64_t)(left_half & 0x7fffu) - (int64_t)(left_half & 0x8000u);
                int64_t right_signed = (int64_t)(right_half & 0x7fffu) - (int64_t)(right_half & 0x8000u);
                int64_t addend = (int64_t)(accumulator & 0x7fffffffu) - (int64_t)(accumulator & 0x80000000u);
                int64_t reference = left_signed * right_signed + addend;
                uint32_t sticky = sample & 1u;
                cortex_emu_reset(machine);
                cortex_emu_set_reg(machine, 0, left);
                cortex_emu_set_reg(machine, 9, right);
                cortex_emu_set_reg(machine, 14, accumulator);
                cortex_emu_set_reg(machine, CORTEX_EMU_REG_XPSR, 0x01000000u | (sticky << 27));
                if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != (uint32_t)reference ||
                    ((cortex_emu_get_reg(machine, CORTEX_EMU_REG_XPSR) >> 27) & 1u) !=
                        (sticky || reference > INT32_MAX || reference < INT32_MIN) ||
                    cortex_emu_get_fault_count(machine))
                    die("SMLA seeded arithmetic and sticky Q");
            }
        }
        cortex_emu_destroy(machine);
    }
}

static void test_generic_fpu(void) {
    const uint32_t cores[] = {CORTEX_EMU_CORE_M4, CORTEX_EMU_CORE_M33, CORTEX_EMU_CORE_M7};
    for (size_t core = 0; core < sizeof cores / sizeof cores[0]; ++core) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("generic FPU allocation");
        cortex_emu_configure(machine, cores[core], 0x08000000, 16384, 0x20000000, 2048, 8000000);
        if (cores[core] == CORTEX_EMU_CORE_M7 &&
            (machine->cpu_architecture != EMU_ARCH_V7EM || cortex_emu_read32(machine, 0xe000ed00u) != 0x410fc270u))
            die("M7 architecture and CPUID");
        if (cortex_emu_configure_fpu(machine, 1)) die("generic FPU configuration");
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        cortex_emu_load_flash(machine, 8, 0x0a00eeb7u);
        cortex_emu_load_flash(machine, 12, 0x0a00ee30u);
        cortex_emu_load_flash(machine, 16, 0x0a10ee10u);
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000ed88u, 0x00f00000u);
        if (cortex_emu_read32(machine, 0xe000ed88u) != 0x00f00000u) die("generic FPU CPACR");
        for (size_t instruction = 0; instruction < 3; ++instruction) cortex_emu_step(machine);
        if (cortex_emu_get_reg(machine, 0) != 0x40000000u || cortex_emu_get_fault_count(machine)) die("generic FPU addition");
        cortex_emu_load_flash(machine, 8, 0x0affed53u);
        cortex_emu_load_flash(machine, 12, 0xfaffedccu);
        cortex_emu_load_flash(machine, 16, 0x2a02ed9fu);
        cortex_emu_load_flash(machine, 28, 0x13579bdfu);
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000ed88u, 0x00f00000u);
        cortex_emu_write32(machine, 0x20000004u, 0xdeadbeefu);
        cortex_emu_set_reg(machine, 3, 0x20000400u);
        cortex_emu_set_reg(machine, 12, 0x20000000u);
        machine->fpu_registers[31] = 0xabcdef01u;
        if (!cortex_emu_step(machine) || machine->fpu_registers[1] != 0xdeadbeefu) die("VLDR negative offset and odd register");
        if (!cortex_emu_step(machine) || cortex_emu_read32(machine, 0x200003fcu) != 0xabcdef01u) die("VSTR positive offset and S31");
        if (!cortex_emu_step(machine) || machine->fpu_registers[4] != 0x13579bdfu) die("VLDR aligned PC-relative literal");
        cortex_emu_load_flash(machine, 8, 0xfb01ed93u);
        cortex_emu_load_flash(machine, 12, 0xfb01ed8cu);
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000ed88u, 0x00f00000u);
        cortex_emu_set_reg(machine, 3, 0x20000000u);
        cortex_emu_set_reg(machine, 12, 0x20000100u);
        cortex_emu_write32(machine, 0x20000004u, 0x12345678u);
        cortex_emu_write32(machine, 0x20000008u, 0x9abcdef0u);
        if (!cortex_emu_step(machine) || machine->fpu_registers[30] != 0x12345678u || machine->fpu_registers[31] != 0x9abcdef0u)
            die("VLDR D15 aliases S30 and S31");
        if (!cortex_emu_step(machine) || cortex_emu_read32(machine, 0x20000104u) != 0x12345678u ||
            cortex_emu_read32(machine, 0x20000108u) != 0x9abcdef0u)
            die("VSTR D15 preserves word order");
        cortex_emu_load_flash(machine, 8, 0x0b00edd3u);
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000ed88u, 0x00f00000u);
        uint32_t invalid_faults = cortex_emu_get_fault_count(machine);
        cortex_emu_step(machine);
        if (cortex_emu_get_fault_count(machine) != invalid_faults + 1u ||
            cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_UNDEFINED_INSN)
            die("VLDR rejects D16");
        cortex_emu_load_flash(machine, 8, 0x0a00eeb7u);
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000ed88u, 0x00f00000u);
        cortex_emu_step(machine);
        machine->fpu_registers[0] = 0x12345678u;
        emu_enter_exception(machine, 3);
        if (cortex_emu_get_reg(machine, 13) != 0x20000800u - 104u || cortex_emu_read32(machine, 0x20000800u - 72u) != 0x12345678u ||
            (cortex_emu_get_reg(machine, 14) & 0x10u))
            die("generic FPU exception frame");
        machine->fpu_registers[0] = 0;
        emu_exit_exception(machine, cortex_emu_get_reg(machine, 14));
        if (machine->fpu_registers[0] != 0x12345678u || cortex_emu_get_reg(machine, 13) != 0x20000800u) die("generic FPU exception return");
        cortex_emu_load_flash(machine, 8, 0x0a04ed6du);
        cortex_emu_load_flash(machine, 12, 0x0a04ecfdu);
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000ed88u, 0x00f00000u);
        for (uint32_t index = 0; index < 6u; ++index) machine->fpu_registers[index] = 0x12340000u + index;
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 13) != 0x200007f0u ||
            cortex_emu_read32(machine, 0x200007f0u) != 0x12340001u || cortex_emu_read32(machine, 0x200007fcu) != 0x12340004u)
            die("VPUSH odd S-register list");
        for (uint32_t index = 1; index < 5u; ++index) machine->fpu_registers[index] = 0;
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 13) != 0x20000800u || machine->fpu_registers[0] != 0x12340000u ||
            machine->fpu_registers[1] != 0x12340001u || machine->fpu_registers[4] != 0x12340004u ||
            machine->fpu_registers[5] != 0x12340005u)
            die("VPOP odd S-register list");
        cortex_emu_load_flash(machine, 8, 0x0affed53u);
        cortex_emu_reset(machine);
        uint32_t previous_faults = cortex_emu_get_fault_count(machine);
        cortex_emu_step(machine);
        if (cortex_emu_get_fault_count(machine) == previous_faults) die("VLDR requires CPACR access");
        const uint32_t unary[] = {0x0a60eeb0u, 0x1ae1eeb0u, 0x2a62eeb1u};
        for (size_t instruction = 0; instruction < sizeof unary / sizeof unary[0]; ++instruction) {
            cortex_emu_load_flash(machine, 8, unary[instruction]);
            cortex_emu_reset(machine);
            previous_faults = cortex_emu_get_fault_count(machine);
            cortex_emu_step(machine);
            if (cortex_emu_get_fault_count(machine) == previous_faults ||
                cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_NO_COPROCESSOR)
                die("FPU unary instruction requires CPACR access");
            cortex_emu_reset(machine);
            cortex_emu_write32(machine, 0xe000ed88u, 0x00f00000u);
            machine->fpu_fpscr = 0xa000009fu;
            uint32_t xpsr = machine->xpsr;
            cortex_emu_step(machine);
            if (machine->fpu_fpscr != 0xa000009fu || machine->xpsr != xpsr || cortex_emu_get_fault_count(machine) != previous_faults + 1u)
                die("FPU unary instruction preserves status");
        }
        cortex_emu_load_flash(machine, 8, 0x0a20ee30u);
        cortex_emu_load_flash(machine, 12, 0xfa10eef1u);
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000ed88u, 0x00f00000u);
        machine->fpu_registers[0] = 0x3f800000u;
        machine->fpu_registers[1] = 0x33800000u;
        machine->fpu_fpscr = 0xa0400000u;
        cortex_emu_step(machine);
        if (machine->fpu_registers[0] != 0x3f800001u || machine->fpu_fpscr != 0xa0400010u) die("FPU rounding and inexact status");
        cortex_emu_step(machine);
        if ((machine->xpsr & 0xf0000000u) != 0xa0000000u) die("VMRS copies FPSCR condition flags");
        const uint32_t additional_fpu[] = {0x1ae1eeb1u, 0x1a61eeb4u, 0x1a03eea2u, 0x1ae1eebdu, 0x1a03ee02u, 0x1a43ee22u, 0x1aefeebeu,
                                           0xfb01ed93u, 0xfb01ed8cu, 0x0b1fec41u, 0x2b1fec53u, 0x8b10ed2du, 0x8b10ecbdu};
        for (size_t instruction = 0; instruction < sizeof additional_fpu / sizeof additional_fpu[0]; ++instruction) {
            cortex_emu_load_flash(machine, 8, additional_fpu[instruction]);
            cortex_emu_reset(machine);
            previous_faults = cortex_emu_get_fault_count(machine);
            cortex_emu_step(machine);
            if (cortex_emu_get_fault_count(machine) != previous_faults + 1u ||
                cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_NO_COPROCESSOR)
                die("FPU instruction requires CPACR access");
        }
        cortex_emu_load_flash(machine, 8, 0x1a6feebeu);
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000ed88u, 0x00f00000u);
        previous_faults = cortex_emu_get_fault_count(machine);
        cortex_emu_step(machine);
        if (cortex_emu_get_fault_count(machine) != previous_faults + 1u ||
            cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_UNDEFINED_INSN)
            die("fixed conversion rejects invalid fractional width");
        cortex_emu_destroy(machine);
    }
}

static void test_dual_multiply(void) {
    const uint32_t cores[] = {CORTEX_EMU_CORE_M4, CORTEX_EMU_CORE_M7, CORTEX_EMU_CORE_M33};
    for (size_t core = 0; core < sizeof cores / sizeof cores[0]; ++core) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("dual multiply allocation");
        cortex_emu_configure(machine, cores[core], 0x08000000, 16384, 0x20000000, 2048, 8000000);
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        cortex_emu_load_flash(machine, 8, 0xf002fb21u);
        cortex_emu_reset(machine);
        cortex_emu_set_reg(machine, 1, 0xfffe0003u);
        cortex_emu_set_reg(machine, 2, 0x00040005u);
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != 7u || cortex_emu_get_fault_count(machine))
            die("SMUAD dual signed halfword multiply");
        cortex_emu_load_flash(machine, 8, 0x3002fb71u);
        cortex_emu_reset(machine);
        cortex_emu_set_reg(machine, 1, 0xfffe0003u);
        cortex_emu_set_reg(machine, 2, 0x00040005u);
        cortex_emu_set_reg(machine, 3, 10u);
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != 517u || cortex_emu_get_fault_count(machine))
            die("USADA8 byte differences and accumulator");
        cortex_emu_load_flash(machine, 8, 0x01c3fbc2u);
        cortex_emu_reset(machine);
        cortex_emu_set_reg(machine, 0, 0xffffffffu);
        cortex_emu_set_reg(machine, 1, 0xffffffffu);
        cortex_emu_set_reg(machine, 2, 0xfffe0003u);
        cortex_emu_set_reg(machine, 3, 0x00040005u);
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != 6u || cortex_emu_get_reg(machine, 1) != 0u ||
            cortex_emu_get_fault_count(machine))
            die("SMLALD dual multiply with 64-bit accumulator");
        cortex_emu_destroy(machine);
    }
    const uint32_t instructions[] = {0x3002fb21u, 0x3012fb21u, 0xf002fb21u, 0xf012fb21u, 0x3002fb41u, 0x3012fb41u, 0xf002fb41u,
                                     0xf012fb41u, 0x01c3fbc2u, 0x01d3fbc2u, 0x01c3fbd2u, 0x01d3fbd2u, 0xf002fb71u, 0x3002fb71u,
                                     0x3002fb31u, 0x3012fb31u, 0xf002fb31u, 0xf012fb31u, 0x3002fb51u, 0x3012fb51u, 0xf002fb51u,
                                     0xf012fb51u, 0x3002fb61u, 0x3012fb61u, 0x0183fbc2u, 0x0193fbc2u, 0x01a3fbc2u, 0x01b3fbc2u};
    const uint32_t disabled_cores[] = {CORTEX_EMU_CORE_M3, CORTEX_EMU_CORE_M33};
    for (size_t core = 0; core < sizeof disabled_cores / sizeof disabled_cores[0]; ++core) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("dual multiply disabled allocation");
        cortex_emu_configure(machine, disabled_cores[core], 0x08000000, 16384, 0x20000000, 2048, 8000000);
        machine->cpu_features &= ~EMU_FEATURE_DSP;
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        for (size_t index = 0; index < sizeof instructions / sizeof instructions[0]; ++index) {
            cortex_emu_load_flash(machine, 8, instructions[index]);
            cortex_emu_reset(machine);
            cortex_emu_set_reg(machine, 0, 0x12345678u);
            uint32_t previous_faults = cortex_emu_get_fault_count(machine);
            cortex_emu_step(machine);
            if (cortex_emu_get_fault_count(machine) == previous_faults || cortex_emu_get_reg(machine, 0) != 0x12345678u)
                die("dual multiply and byte differences require DSP");
        }
        cortex_emu_destroy(machine);
    }
}

static void test_parallel_arithmetic(void) {
    const uint32_t cores[] = {CORTEX_EMU_CORE_M4, CORTEX_EMU_CORE_M33, CORTEX_EMU_CORE_M7};
    for (size_t core = 0; core < sizeof cores / sizeof cores[0]; ++core) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("parallel arithmetic allocation");
        cortex_emu_configure(machine, cores[core], 0x08000000, 16384, 0x20000000, 2048, 8000000);
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        cortex_emu_load_flash(machine, 8, 0xf002fa81u);
        cortex_emu_reset(machine);
        cortex_emu_set_reg(machine, 1, 0x7f80ff01u);
        cortex_emu_set_reg(machine, 2, 0x018001ffu);
        cortex_emu_set_reg(machine, CORTEX_EMU_REG_XPSR, 0xa9000000u);
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != 0x80000000u ||
            (cortex_emu_get_reg(machine, CORTEX_EMU_REG_XPSR) & 0xf80f0000u) != 0xa80b0000u || cortex_emu_get_fault_count(machine))
            die("SADD8 lanes and GE flags");
        cortex_emu_load_flash(machine, 8, 0xfe0efa8eu);
        cortex_emu_reset(machine);
        cortex_emu_set_reg(machine, 14, 0x0180ff7fu);
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 14) != 0x0200fefeu ||
            (cortex_emu_get_reg(machine, CORTEX_EMU_REG_XPSR) & 0x000f0000u) != 0x00090000u || cortex_emu_get_fault_count(machine))
            die("SADD8 LR aliases");
        cortex_emu_load_flash(machine, 8, 0xf040faa0u);
        cortex_emu_reset(machine);
        cortex_emu_set_reg(machine, 0, 0x7fff8000u);
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != 0xffff0001u ||
            (cortex_emu_get_reg(machine, CORTEX_EMU_REG_XPSR) & 0x000f0000u) != 0x00030000u || cortex_emu_get_fault_count(machine))
            die("UASX input and destination aliases");
        cortex_emu_destroy(machine);
    }
    const uint32_t disabled_cores[] = {CORTEX_EMU_CORE_M3, CORTEX_EMU_CORE_M33};
    const uint32_t ops[] = {8u, 9u, 10u, 12u, 13u, 14u};
    const uint32_t modes[] = {0u, 1u, 2u, 4u, 5u, 6u};
    for (size_t core = 0; core < sizeof disabled_cores / sizeof disabled_cores[0]; ++core) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("parallel disabled allocation");
        cortex_emu_configure(machine, disabled_cores[core], 0x08000000, 16384, 0x20000000, 2048, 8000000);
        machine->cpu_features &= ~EMU_FEATURE_DSP;
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        for (size_t op = 0; op < sizeof ops / sizeof ops[0]; ++op) {
            for (size_t mode = 0; mode < sizeof modes / sizeof modes[0]; ++mode) {
                cortex_emu_load_flash(machine, 8, ((0xf002u | (modes[mode] << 4)) << 16) | (0xfa01u | (ops[op] << 4)));
                cortex_emu_reset(machine);
                cortex_emu_set_reg(machine, 0, 0x12345678u);
                uint32_t previous_faults = cortex_emu_get_fault_count(machine);
                cortex_emu_step(machine);
                if (cortex_emu_get_fault_count(machine) == previous_faults || cortex_emu_get_reg(machine, 0) != 0x12345678u)
                    die("parallel arithmetic without DSP must fault");
            }
        }
        cortex_emu_destroy(machine);
    }
}

static void test_packed_saturation(void) {
    const uint32_t cores[] = {CORTEX_EMU_CORE_M4, CORTEX_EMU_CORE_M33, CORTEX_EMU_CORE_M3, CORTEX_EMU_CORE_M33};
    const uint32_t instructions[] = {0x0007f321u, 0x0207f3a3u};
    const uint32_t expected[] = {0xff80007fu, 0x0000007fu};
    for (size_t core = 0; core < sizeof cores / sizeof cores[0]; ++core) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("packed saturation allocation");
        cortex_emu_configure(machine, cores[core], 0x08000000, 16384, 0x20000000, 2048, 8000000);
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        for (size_t instruction = 0; instruction < sizeof instructions / sizeof instructions[0]; ++instruction) {
            cortex_emu_load_flash(machine, 8, instructions[instruction]);
            cortex_emu_reset(machine);
            if (core >= 2) machine->cpu_features &= ~EMU_FEATURE_DSP;
            cortex_emu_set_reg(machine, instruction ? 3 : 1, 0xff800100u);
            cortex_emu_set_reg(machine, instruction ? 2 : 0, 0x12345678u);
            uint32_t previous_faults = cortex_emu_get_fault_count(machine);
            cortex_emu_step(machine);
            if (core < 2) {
                if (cortex_emu_get_reg(machine, instruction ? 2 : 0) != expected[instruction] ||
                    !(cortex_emu_get_reg(machine, CORTEX_EMU_REG_XPSR) & (1u << 27)) ||
                    cortex_emu_get_fault_count(machine) != previous_faults)
                    die("packed saturation result and Q");
            } else if (cortex_emu_get_fault_count(machine) == previous_faults ||
                       cortex_emu_get_reg(machine, instruction ? 2 : 0) != 0x12345678u)
                die("packed saturation without DSP must fault");
        }
        for (size_t instruction = 0; instruction < sizeof instructions / sizeof instructions[0]; ++instruction) {
            cortex_emu_load_flash(machine, 8, instructions[instruction] | 0x00400000u);
            cortex_emu_reset(machine);
            cortex_emu_set_reg(machine, instruction ? 3 : 1, 0x100u);
            uint32_t previous_faults = cortex_emu_get_fault_count(machine);
            uint32_t cycles = cortex_emu_step(machine);
            if (!cycles || cortex_emu_get_reg(machine, instruction ? 2 : 0) != 0x7fu ||
                !(cortex_emu_get_reg(machine, CORTEX_EMU_REG_XPSR) & (1u << 27)) || cortex_emu_get_fault_count(machine) != previous_faults)
                die("scalar saturation with ASR remains available without DSP");
        }
        if (core < 2) {
            uint32_t random = 0x51a71616u;
            for (uint32_t operation = 0; operation < 2; ++operation) {
                for (uint32_t immediate = 0; immediate < 16; ++immediate) {
                    cortex_emu_load_flash(machine, 8, ((0x0000u | immediate) << 16) | (operation ? 0xf3a1u : 0xf321u));
                    for (uint32_t sample = 0; sample < 32; ++sample) {
                        random ^= random << 13;
                        random ^= random >> 17;
                        random ^= random << 5;
                        uint32_t result = 0;
                        uint32_t sticky = sample & 1u;
                        uint32_t saturated = 0;
                        int32_t maximum = (int32_t)((1u << immediate) - 1u);
                        int32_t minimum = operation ? 0 : -maximum - 1;
                        for (uint32_t lane = 0; lane < 2; ++lane) {
                            uint32_t halfword = (random >> (16u * lane)) & 0xffffu;
                            int32_t value = (int32_t)(halfword & 0x7fffu) - (int32_t)(halfword & 0x8000u);
                            if (value > maximum) {
                                value = maximum;
                                saturated = 1;
                            } else if (value < minimum) {
                                value = minimum;
                                saturated = 1;
                            }
                            result |= ((uint32_t)value & 0xffffu) << (16u * lane);
                        }
                        cortex_emu_reset(machine);
                        cortex_emu_set_reg(machine, 1, random);
                        cortex_emu_set_reg(machine, CORTEX_EMU_REG_XPSR, 0x01000000u | (sticky << 27));
                        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != result ||
                            ((cortex_emu_get_reg(machine, CORTEX_EMU_REG_XPSR) >> 27) & 1u) != (sticky || saturated) ||
                            cortex_emu_get_fault_count(machine))
                            die("packed saturation seeded lane values and sticky Q");
                    }
                }
            }
        }
        cortex_emu_destroy(machine);
    }
}

static void test_pkh_without_dsp(void) {
    const uint32_t cores[] = {CORTEX_EMU_CORE_M3, CORTEX_EMU_CORE_M33};
    for (size_t index = 0; index < sizeof cores / sizeof cores[0]; ++index) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("PKH feature test allocation");
        cortex_emu_configure(machine, cores[index], 0x08000000, 16384, 0x20000000, 2048, 8000000);
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        cortex_emu_load_flash(machine, 8, 0x2002eac1u);
        cortex_emu_reset(machine);
        machine->cpu_features &= ~EMU_FEATURE_DSP;
        cortex_emu_step(machine);
        if (!cortex_emu_get_fault_count(machine) || cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_UNDEFINED_INSN)
            die("PKH without DSP must fault");
        cortex_emu_destroy(machine);
    }
}

static void test_unimplemented_stop(void) {
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("unimplemented stop allocation");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M4, 0x08000000, 16384, 0x20000000, 2048, 8000000);
    if (cortex_emu_configure_unimplemented_stop(machine, 1)) die("unimplemented stop configuration");
    cortex_emu_load_flash(machine, 0, 0x20000800u);
    cortex_emu_load_flash(machine, 4, 0x08000009u);
    cortex_emu_reset(machine);
    cortex_emu_step(machine);
    if (!cortex_emu_is_halted(machine) || cortex_emu_get_execution_stop(machine) != CORTEX_EMU_STOP_UNCLASSIFIED_INSN ||
        cortex_emu_get_execution_stop_address(machine) != 0x08000008u || cortex_emu_get_fault_count(machine) || machine->active_exception)
        die("unimplemented instruction must stop outside guest exception handling");
    cortex_emu_load_flash(machine, 8, 0x2002eac1u);
    cortex_emu_reset(machine);
    machine->cpu_features &= ~EMU_FEATURE_DSP;
    cortex_emu_step(machine);
    if (cortex_emu_get_execution_stop(machine) != CORTEX_EMU_STOP_NONE ||
        cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_UNDEFINED_INSN || machine->active_exception != 3)
        die("architectural DSP fault must remain a guest exception");
    if (cortex_emu_configure_fpu(machine, 1)) die("stop test FPU configuration");
    cortex_emu_load_flash(machine, 8, 0x0a00eeb7u);
    cortex_emu_reset(machine);
    cortex_emu_step(machine);
    if (cortex_emu_get_execution_stop(machine) != CORTEX_EMU_STOP_NONE ||
        cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_NO_COPROCESSOR || machine->active_exception != 3)
        die("FPU CPACR denial must remain a guest exception");
    if (cortex_emu_configure_fpu(machine, 0)) die("stop test FPU disable");
    cortex_emu_reset(machine);
    cortex_emu_step(machine);
    if (cortex_emu_get_execution_stop(machine) != CORTEX_EMU_STOP_NONE ||
        cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_NO_COPROCESSOR || machine->active_exception != 3)
        die("missing FPU must remain a guest exception");
    cortex_emu_destroy(machine);
}

static void test_erased_thumb32(void) {
    const uint32_t cores[] = {CORTEX_EMU_CORE_M3, CORTEX_EMU_CORE_M33};
    for (size_t index = 0; index < sizeof cores / sizeof cores[0]; ++index) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("erased instruction test allocation");
        cortex_emu_configure(machine, cores[index], 0x08000000, 16384, 0x20000000, 2048, 8000000);
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        cortex_emu_reset(machine);
        cortex_emu_step(machine);
        if (!cortex_emu_get_fault_count(machine) || cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_UNIMPL_32)
            die("erased Thumb-32 must report emulator limitation");
        cortex_emu_destroy(machine);
    }
}

static void test_f103_tim1_output_compare(void) {
    const uint32_t tim1 = 0x40012c00u, channels = 0x700u;
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("TIM1 output compare test allocation");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M3, 0x08000000, 16384, 0x20000000, 2048, 8000000);
    if (cortex_emu_set_device(machine, CORTEX_EMU_DEVICE_STM32F103)) die("TIM1 output compare test profile");
    cortex_emu_load_flash(machine, 0, 0x20000800u);
    cortex_emu_load_flash(machine, 4, 0x08000009u);
    for (unsigned offset = 8; offset < 20; offset += 4) cortex_emu_load_flash(machine, offset, 0xbf00bf00u);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x40021018u, 0x804u);
    cortex_emu_write32(machine, 0x40010804u, 0x44444aaau);
    cortex_emu_write32(machine, tim1 + 0x18, 0x3030u);
    cortex_emu_write32(machine, tim1 + 0x1c, 0x30u);
    cortex_emu_write32(machine, tim1 + 0x20, 0x111u);
    cortex_emu_write32(machine, tim1 + 0x24, 0xfffeu);
    for (unsigned channel = 0; channel < 3; ++channel) cortex_emu_write32(machine, tim1 + 0x34 + 4 * channel, 1);
    cortex_emu_write32(machine, tim1 + 0x44, 0x8000u);
    cortex_emu_write32(machine, tim1, 1);
    for (unsigned tick = 0; tick < 3; ++tick) {
        if (cortex_emu_get_gpio_output(machine, 0) & channels) die("TIM1 output toggled before compare");
        if (!cortex_emu_step(machine)) die("TIM1 output compare test CPU stopped");
    }
    if ((cortex_emu_get_gpio_output(machine, 0) & channels) != channels) die("TIM1 outputs did not toggle across rollover");
    cortex_emu_write32(machine, tim1 + 0x18, 0x5040u);
    cortex_emu_write32(machine, tim1 + 0x1c, 0x40u);
    if ((cortex_emu_get_gpio_output(machine, 0) & channels) != 0x200u) die("TIM1 forced output levels");
    cortex_emu_write32(machine, tim1 + 0x18, 0x3030u);
    if ((cortex_emu_get_gpio_output(machine, 0) & channels) != 0x200u) die("TIM1 toggled before the next compare");
    for (unsigned channel = 0; channel < 2; ++channel) cortex_emu_write32(machine, tim1 + 0x34 + 4 * channel, 2);
    if (!cortex_emu_step(machine)) die("TIM1 output compare test CPU stopped");
    if ((cortex_emu_get_gpio_output(machine, 0) & channels) != 0x100u) die("TIM1 did not toggle the latched levels");
    cortex_emu_destroy(machine);
}

static void test_f103_tim1_complementary_preload(int paired) {
    const uint32_t tim1 = 0x40012c00u;
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("TIM1 complementary allocation");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M3, 0x08000000u, 16384, 0x20000000u, 2048, 8000000u);
    if (cortex_emu_set_device(machine, CORTEX_EMU_DEVICE_STM32F103)) die("TIM1 complementary profile");
    cortex_emu_load_flash(machine, 0, 0x20000800u);
    cortex_emu_load_flash(machine, 4, 0x08000009u);
    for (unsigned offset = 8; offset < 160; offset += 4) cortex_emu_load_flash(machine, offset, 0xbf00bf00u);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x40021018u, 0x80du);
    cortex_emu_write32(machine, 0x40010004u, 0x40u);
    cortex_emu_write32(machine, 0x40010804u, 0x44444a44u);
    cortex_emu_write32(machine, 0x40010c00u, 0x444444a4u);
    cortex_emu_write32(machine, tim1, 0xe0u);
    cortex_emu_write32(machine, tim1 + 0x1c, 0x78u);
    cortex_emu_write32(machine, tim1 + 0x20, paired ? 0x500u : 0x100u);
    cortex_emu_write32(machine, tim1 + 0x2c, 12);
    cortex_emu_write32(machine, tim1 + 0x3c, 4);
    cortex_emu_write32(machine, tim1 + 0x14, 1);
    cortex_emu_write32(machine, tim1 + 0x44, 0x8002u);
    cortex_emu_write32(machine, tim1, 0xe1u);
    for (unsigned tick = 1; tick <= 46; ++tick) {
        if (!cortex_emu_step(machine)) die("TIM1 complementary test CPU stopped");
        unsigned main = (cortex_emu_get_gpio_output(machine, 0) >> 10) & 1u;
        unsigned complementary = (cortex_emu_get_gpio_output(machine, 1) >> 1) & 1u;
        unsigned expected_main = (tick >= (paired ? 6u : 4u) && tick < 20) || (tick >= (paired ? 34u : 32u) && tick < 40);
        unsigned expected_complementary = paired && ((tick >= 2 && tick < 4) || (tick >= 22 && tick < 32) || tick >= 42);
        if (main != expected_main || complementary != expected_complementary) die("TIM1 partial-remap complementary dead time");
        if (tick == 12) {
            if (!(cortex_emu_read32(machine, tim1) & 0x10u)) die("TIM1 DIR must be down at the top boundary");
            cortex_emu_write32(machine, tim1 + 0x3c, 8);
        }
        if (tick == 24 && (cortex_emu_read32(machine, tim1) & 0x10u)) die("TIM1 DIR must be up at the zero boundary");
    }
    cortex_emu_write32(machine, tim1 + 0x44, 2);
    if (cortex_emu_get_gpio_output(machine, 1) & 2u) die("TIM1 MOE must release PB1");
    cortex_emu_destroy(machine);
}

static void test_mrs_apsr(void) {
    for (uint32_t profile = 0; profile < 2; profile++) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("APSR test allocation");
        cortex_emu_configure(machine, profile ? CORTEX_EMU_CORE_M0 : CORTEX_EMU_CORE_M3, 0x08000000, 16384, 0x20000000, 2048, 8000000);
        if (profile && !cortex_emu_set_mm32f0010(machine, 1)) die("APSR test profile");
        cortex_emu_load_flash(machine, 0, 0x20000800);
        cortex_emu_load_flash(machine, 4, 0x08000009);
        cortex_emu_load_flash(machine, 8, 0x8000f3ef);
        cortex_emu_reset(machine);
        cortex_emu_set_reg(machine, 16, 0xf90f00abu);
        if (!cortex_emu_step(machine) || cortex_emu_get_reg(machine, 0) != 0xf80f0000u) die("MRS APSR exposed non-APSR xPSR bits");
        cortex_emu_destroy(machine);
    }
}

static void test_f103_adc_profile(void) {
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("F103 allocation");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M0, 0x08000000, 65536, 0x20000000, 20480, 8000000);
    if (cortex_emu_set_device(machine, CORTEX_EMU_DEVICE_STM32F103) == 0) die("F103 accepted non-M3 core");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M3, 0x08000000, 65536, 0x20000000, 20480, 8000000);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x40012408u, 1);
    if (cortex_emu_read32(machine, 0x40012400u) != 3) die("generic ADC compatibility");
    if (cortex_emu_set_device(machine, CORTEX_EMU_DEVICE_STM32F103)) die("F103 profile selection");
    cortex_emu_reset(machine);
    cortex_emu_set_adc_channel_value(machine, 17, 1501);
    cortex_emu_write32(machine, 0x40012434u, 17);
    cortex_emu_write32(machine, 0x40012408u, 0x008e0001u);
    if (cortex_emu_read32(machine, 0x40012400u)) die("F103 ADC flags before trigger");
    cortex_emu_write32(machine, 0x40012408u, 0x00de0001u);
    if (cortex_emu_read32(machine, 0x40012400u) != 0x12u || cortex_emu_read32(machine, 0x4001244cu) != 1501 ||
        cortex_emu_read32(machine, 0x40012400u) != 0x10u)
        die("F103 ADC conversion status");
    cortex_emu_write32(machine, 0x40012400u, 0);
    if (cortex_emu_read32(machine, 0x40012400u)) die("F103 ADC status clear");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M0, 0x08000000, 65536, 0x20000000, 20480, 8000000);
    if (cortex_emu_get_device(machine) != CORTEX_EMU_DEVICE_GENERIC) die("F103 profile survived incompatible core");
    cortex_emu_destroy(machine);
}

static void test_mm32f0010(void) {
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("MM32F0010 allocation");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M0, 0x08000000, 16384, 0x20000000, 2048, 8000000);
    if (!cortex_emu_set_mm32f0010(machine, 1)) die("MM32F0010 profile selection");
    cortex_emu_write32(machine, 0x40021014u, 1u << 6);
    cortex_emu_write32(machine, 0x40023010u, 0x12345678);
    cortex_emu_write32(machine, 0x40023008u, 1);
    if (cortex_emu_read32(machine, 0x40023010u) || cortex_emu_read32(machine, 0x40023000u) != 0xffffffffu) die("MM32 CRC fixed reset seed");
    cortex_emu_write32(machine, 0x4002101cu, 1u << 30);
    cortex_emu_write32(machine, 0x40010410u, 1);
    if (cortex_emu_read32(machine, 0x40010414u) != 1 || cortex_emu_read32(machine, 0xe000e200u))
        die("MM32 masked software EXTI still latches pending");
    cortex_emu_write32(machine, 0x40010414u, 1);
    if (cortex_emu_read32(machine, 0x40010410u) || cortex_emu_read32(machine, 0x40010414u))
        die("MM32 EXTI pending clear releases software trigger");

    cortex_emu_write32(machine, 0x40021014u, 1u << 18);
    cortex_emu_write32(machine, 0x4800040cu, 0xffffffffu);
    if (cortex_emu_read32(machine, 0x4800040cu) != 3u) die("MM32F0010 GPIOB implemented output bits");
    cortex_emu_load_flash(machine, 0, 0x20000800);
    cortex_emu_load_flash(machine, 4, 0x080000c1);
    cortex_emu_load_flash(machine, 0xc0, 0xe7fee7fe);
    cortex_emu_reset(machine);
    cortex_emu_load_flash(machine, 0x40, 0x080000c1);
    cortex_emu_load_flash(machine, 0x44, 0x080000c1);
    cortex_emu_write32(machine, 0xe000e400u, 0xc0);
    cortex_emu_write32(machine, 0xe000e100u, 3);
    cortex_emu_write32(machine, 0xe000e200u, 1);
    cortex_emu_step(machine);
    if (cortex_emu_get_active_exception(machine) != 16) die("MM32 IRQ0 entry");
    cortex_emu_write32(machine, 0xe000e200u, 2);
    cortex_emu_step(machine);
    if (cortex_emu_get_active_exception(machine) != 17) die("MM32 IRQ1 preemption");
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000e014u, 7);
    cortex_emu_write32(machine, 0xe000e010u, 5);
    cortex_emu_run(machine, 100);
    cortex_emu_write32(machine, 0xe000e010u, 0);
    (void)cortex_emu_read32(machine, 0xe000e018u);
    if (cortex_emu_read32(machine, 0xe000e010u) != 65536 || cortex_emu_read32(machine, 0xe000e010u))
        die("MM32 SysTick COUNTFLAG persistence");
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x40021014u, 1u << 18);
    cortex_emu_write32(machine, 0x48000410u, 0xffffffffu);
    if (cortex_emu_read32(machine, 0x4800040cu) != 3u) die("MM32 GPIOB set priority");
    cortex_emu_write32(machine, 0x4002101cu, 0x201000);
    if (cortex_emu_read32(machine, 0x40013008u) != 1 || cortex_emu_read32(machine, 0x40013010u) ||
        cortex_emu_read32(machine, 0x4000540cu) != 1)
        die("MM32 serial reset values");
    cortex_emu_write32(machine, 0x4002101cu, 0x20100cu);
    cortex_emu_write32(machine, 0x40005414u, 0);
    cortex_emu_write32(machine, 0x40005418u, 0);
    if (cortex_emu_read32(machine, 0x40005414u) != 6 || cortex_emu_read32(machine, 0x40005418u) != 8)
        die("MM32 standard I2C minimum counts");
    cortex_emu_write32(machine, 0x40014018u, 0xffff);
    cortex_emu_write32(machine, 0x4001401cu, 0xffff);
    if (cortex_emu_read32(machine, 0x40014018u) != 255 || cortex_emu_read32(machine, 0x4001401cu)) die("MM32 TIM14 CCMR width");
    for (unsigned cms = 1; cms <= 2; ++cms) {
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0x4002101cu, 0x20100cu);
        cortex_emu_write32(machine, 0x40012c2cu, 31);
        cortex_emu_write32(machine, 0x40012c14u, 1);
        cortex_emu_write32(machine, 0x40012c10u, 0);
        cortex_emu_write32(machine, 0x40012c00u, (cms << 5) | 1);
        cortex_emu_run(machine, 300);
        if (cortex_emu_read32(machine, 0x40012c10u) != (cms == 1 ? 1u : 0x1001fu)) die("MM32 TIM1 compare at zero");
        cortex_emu_write32(machine, 0x40012c00u, 0);
        cortex_emu_write32(machine, 0x40012c30u, 1);
        cortex_emu_write32(machine, 0x40012c14u, 1);
        cortex_emu_write32(machine, 0x40012c10u, 0);
        cortex_emu_write32(machine, 0x40012c00u, (cms << 5) | 9);
        cortex_emu_run(machine, 300);
        if ((cortex_emu_read32(machine, 0x40012c00u) & 1) || cortex_emu_read32(machine, 0x40012c24u) ||
            !(cortex_emu_read32(machine, 0x40012c10u) & 1))
            die("MM32 TIM1 one pulse stops on second boundary");
    }
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x4002101cu, 8);
    cortex_emu_write32(machine, 0x4001402cu, 99);
    cortex_emu_write32(machine, 0x40014014u, 1);
    cortex_emu_write32(machine, 0x40014010u, 0);
    cortex_emu_write32(machine, 0x40014000u, 1);
    cortex_emu_run(machine, 1000);
    if (cortex_emu_read32(machine, 0x40014010u) != 3u) die("MM32F0010 TIM14 single compare channel");
    cortex_emu_write32(machine, 0x40014000u, 0);
    for (uint32_t events = 0; events < 256; ++events) {
        cortex_emu_write32(machine, 0x40014010u, 0);
        cortex_emu_write32(machine, 0x40014014u, events);
        if (cortex_emu_read32(machine, 0x40014010u) != (events & 0xa3u)) die("MM32F0010 TIM14 software events");
    }
    cortex_emu_reset(machine);
    cortex_emu_load_flash(machine, 0, 0x20000800);
    cortex_emu_load_flash(machine, 4, 0x080000c1);
    cortex_emu_load_flash(machine, 0xc0, 0x30012001);
    cortex_emu_load_flash(machine, 0xc4, 0xe7fe46c0);
    cortex_emu_reset(machine);
    if (cortex_emu_get_hclk_hz(machine) != 8000000) die("MM32F0010 reset clock");
    if (cortex_emu_read32(machine, 0x40013400u) != 0x8c4350d1u) die("MM32F0010 chip ID");
    if (cortex_emu_read32(machine, 0x40013404u) != 0) die("MM32F0010 chip ID boundary");
    for (int step = 0; step < 4; step++) {
        uint32_t cycles = cortex_emu_step(machine);
        printf("MM32F0010TRACE:%d:%u", step, cycles);
        for (int reg = 0; reg < 21; reg++) printf(":%u", cortex_emu_get_reg(machine, reg));
        printf(":%u:%u\n", cortex_emu_get_fault_count(machine), cortex_emu_get_active_exception(machine));
    }
    if (cortex_emu_get_reg(machine, 0) != 2 || cortex_emu_get_fault_count(machine)) die("MM32F0010 instruction trace");

    const uint32_t irq_vectors[] = {0x080000d1u, 0x080000d0u, 0u, 0u};
    for (unsigned index = 0; index < sizeof(irq_vectors) / sizeof(irq_vectors[0]); index++) {
        uint32_t irq_vector = irq_vectors[index];
        uint32_t hardfault_vector = index == 3 ? 0u : 0x080000d5u;
        cortex_emu_load_flash(machine, 0x0c, hardfault_vector);
        cortex_emu_load_flash(machine, 0x8c, irq_vector);
        cortex_emu_load_flash(machine, 0xd0, 0xe7fe202au);
        cortex_emu_load_flash(machine, 0xd4, 0xe7fe2013u);
        cortex_emu_reset(machine);
        uint32_t faults_before = cortex_emu_get_fault_count(machine);
        cortex_emu_write32(machine, 0xe000e100u, 1u << 19);
        cortex_emu_write32(machine, 0xe000e200u, 1u << 19);
        if (cortex_emu_step(machine) != 16 || cortex_emu_get_active_exception(machine) != 35 ||
            cortex_emu_get_reg(machine, 15) != (irq_vector & ~1u) || cortex_emu_get_fault_count(machine) != faults_before)
            die("MM32F0010 IRQ entry");
        cortex_emu_step(machine);
        if (irq_vector & 1u) {
            if (cortex_emu_get_reg(machine, 0) != 42 || cortex_emu_get_active_exception(machine) != 35 ||
                cortex_emu_get_fault_count(machine) != faults_before)
                die("MM32F0010 valid IRQ vector");
            continue;
        }
        if (cortex_emu_get_reg(machine, 0) || cortex_emu_get_active_exception(machine) != 3 ||
            cortex_emu_get_fault_count(machine) != faults_before + 1 || cortex_emu_get_fault_code(machine) != CORTEX_EMU_FAULT_INVALID_PC ||
            cortex_emu_get_reg(machine, 14) != 0xfffffff1u || cortex_emu_read32(machine, 0x200007f8u) != 0x080000c0u ||
            cortex_emu_read32(machine, 0x200007d8u) != irq_vector || (cortex_emu_read32(machine, 0x200007dcu) & 0x010001ffu) != 35u)
            die("MM32F0010 invalid IRQ vector must fault before executing");
        cortex_emu_step(machine);
        if (hardfault_vector) {
            if (cortex_emu_get_reg(machine, 0) != 19 || cortex_emu_get_fault_count(machine) != faults_before + 1 ||
                cortex_emu_is_lockup(machine))
                die("MM32F0010 valid HardFault vector");
        } else if (cortex_emu_get_reg(machine, 0) || cortex_emu_get_fault_count(machine) != faults_before + 2 ||
                   !cortex_emu_is_lockup(machine) || cortex_emu_step(machine)) {
            die("MM32F0010 invalid HardFault vector must lock up");
        }
    }

    /* SYSCFG_CFGR1.MEM_MODE == 3 remaps 0x00000000 and exception vectors to SRAM */
    cortex_emu_load_flash(machine, 0x8cu, 0u);
    cortex_emu_load_flash(machine, 0xd0u, 0xe7fe202au);
    cortex_emu_reset(machine);
    uint32_t remap_faults = cortex_emu_get_fault_count(machine);
    cortex_emu_write32(machine, 0x4002101cu, 1u << 30); /* RCC_APB1ENR.SYSCFGEN */
    cortex_emu_write32(machine, 0x2000008cu, 0x080000d1u);
    cortex_emu_write32(machine, 0x40010000u, 3u); /* SYSCFG_CFGR1 MEM_MODE=3 (SRAM) */
    if (cortex_emu_read32(machine, 0x8cu) != 0x080000d1u) die("MM32F0010 SYSCFG SRAM alias readback");
    cortex_emu_write32(machine, 0xe000e100u, 1u << 19);
    cortex_emu_write32(machine, 0xe000e200u, 1u << 19);
    if (cortex_emu_step(machine) != 16 || cortex_emu_get_active_exception(machine) != 35 || cortex_emu_get_reg(machine, 15) != 0x080000d0u)
        die("MM32F0010 SYSCFG SRAM vector fetch");
    cortex_emu_step(machine);
    if (cortex_emu_get_reg(machine, 0) != 42u || cortex_emu_get_fault_count(machine) != remap_faults)
        die("MM32F0010 SYSCFG SRAM remapped IRQ execution");

    /* ADC1 multi-slot CHANY0/CHANY1 scan (ANY_CR=1, ANYCFG=2 -> CH6, CH2, CH5) */
    cortex_emu_load_flash(machine, 0x0cu, 0x080000d5u); /* HardFault */
    cortex_emu_load_flash(machine, 0x70u, 0x080000d1u); /* IRQ 12 (ADC) */
    cortex_emu_load_flash(machine, 0xc0u, 0xe7fe46c0u); /* NOP; B . */
    cortex_emu_load_flash(machine, 0xd0u, 0xe7fe2033u); /* MOVS R0, #0x33; B . */
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x4002101cu, 1u << 9); /* RCC_APB1ENR.ADCEN */
    cortex_emu_write32(machine, 0x40012404u, 1u);      /* ADCFG: ADEN=1 */
    cortex_emu_write32(machine, 0x4001245cu, 0x526u);  /* CHANY0: slot0=CH6, slot1=CH2, slot2=CH5 */
    cortex_emu_write32(machine, 0x40012464u, 2u);      /* ANYCFG: 3 channels */
    cortex_emu_write32(machine, 0x40012468u, 1u);      /* ANY_CR: CHANY_MDEN=1 */
    cortex_emu_set_adc_channel_value(machine, 6, 0x111u);
    cortex_emu_set_adc_channel_value(machine, 2, 0x222u);
    cortex_emu_set_adc_channel_value(machine, 5, 0x333u);
    cortex_emu_write32(machine, 0xe000e100u, 1u << 12);       /* NVIC enable IRQ 12 */
    cortex_emu_write32(machine, 0x40012408u, (3u << 8) | 1u); /* ADCR: scan | ADST | ADIE */
    if ((cortex_emu_read32(machine, 0x40012414u) & 1u) != 0u) die("MM32F0010 ADC ADIF must not set before scan completes");

    int saw_ch6_mid_scan = 0, saw_ch2_mid_scan = 0;
    for (int step = 0; step < 500; step++) {
        cortex_emu_step(machine);
        uint32_t adsta = cortex_emu_read32(machine, 0x40012414u);
        if ((adsta & 1u) == 0u) {
            if (cortex_emu_get_active_exception(machine) == 28) die("MM32F0010 ADC IRQ12 fired before final slot");
            if ((cortex_emu_read32(machine, 0x40012408u) & (1u << 8)) == 0u) die("MM32F0010 ADC ADST cleared mid-scan");
            if (adsta & (1u << (8u + 6u))) saw_ch6_mid_scan = 1;
            if (adsta & (1u << (8u + 2u))) saw_ch2_mid_scan = 1;
        } else {
            break;
        }
    }
    if (!saw_ch6_mid_scan || !saw_ch2_mid_scan) die("MM32F0010 ADC must advance slots sequentially before ADIF");
    if ((cortex_emu_read32(machine, 0x40012414u) & 1u) == 0u || (cortex_emu_read32(machine, 0x40012408u) & (1u << 8)) != 0u)
        die("MM32F0010 ADC ADIF set and ADST cleared after 3 slots");
    if (cortex_emu_get_active_exception(machine) != 28) {
        cortex_emu_step(machine);
        if (cortex_emu_get_active_exception(machine) != 28) die("MM32F0010 ADC IRQ12 must fire after final slot");
    }
    uint32_t ch6 = cortex_emu_read32(machine, 0x40012430u); /* CH6DR */
    uint32_t ch2 = cortex_emu_read32(machine, 0x40012420u); /* CH2DR */
    uint32_t ch5 = cortex_emu_read32(machine, 0x4001242cu); /* CH5DR */
    if ((ch6 & 0xffffu) != 0x111u || !(ch6 & (1u << 21)) || (ch2 & 0xffffu) != 0x222u || !(ch2 & (1u << 21)) || (ch5 & 0xffffu) != 0x333u ||
        !(ch5 & (1u << 21)))
        die("MM32F0010 ADC CH6DR/CH2DR/CH5DR values and VALID bits");

    /* CHANY1 (0x60) slots >= 8 when ANYCFG >= 8 */
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x4002101cu, 1u << 9);
    cortex_emu_write32(machine, 0x40012404u, 1u);
    cortex_emu_write32(machine, 0x4001245cu, 0x00000000u); /* slots 0..7 = CH0 */
    cortex_emu_write32(machine, 0x40012460u, 0x00000007u); /* slot 8 = CH7 */
    cortex_emu_write32(machine, 0x40012464u, 8u);          /* ANYCFG = 8 (9 slots) */
    cortex_emu_write32(machine, 0x40012468u, 1u);          /* ANY_CR = 1 */
    cortex_emu_set_adc_channel_value(machine, 0, 0x0aau);
    cortex_emu_set_adc_channel_value(machine, 7, 0x777u);
    cortex_emu_write32(machine, 0x40012408u, 3u << 8);
    for (int step = 0; step < 1500 && !(cortex_emu_read32(machine, 0x40012414u) & 1u); step++) cortex_emu_step(machine);
    uint32_t ch7 = cortex_emu_read32(machine, 0x40012434u); /* CH7DR */
    if (!(cortex_emu_read32(machine, 0x40012414u) & 1u) || (ch7 & 0xffffu) != 0x777u || !(ch7 & (1u << 21)))
        die("MM32F0010 ADC CHANY1 slot 8 conversion");

    /* Single slot in programmable sequence mode. */
    {
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0x4002101cu, 1u << 9);
        cortex_emu_write32(machine, 0x40012404u, 1u);
        cortex_emu_write32(machine, 0x4001245cu, 0x523u); /* slot 0 = CH3 */
        cortex_emu_write32(machine, 0x40012464u, 2u);
        cortex_emu_write32(machine, 0x40012468u, 1u);
        cortex_emu_set_adc_channel_value(machine, 3, 0x456u);
        cortex_emu_set_adc_channel_value(machine, 2, 0x999u);
        cortex_emu_write32(machine, 0x40012408u, 1u << 8);
        for (int step = 0; step < 300 && !(cortex_emu_read32(machine, 0x40012414u) & 1u); step++) cortex_emu_step(machine);
        uint32_t ch3 = cortex_emu_read32(machine, 0x40012424u); /* CH3DR */
        uint32_t ch2_unused = cortex_emu_read32(machine, 0x40012420u);
        if (!(cortex_emu_read32(machine, 0x40012414u) & 1u) || (ch3 & 0xffffu) != 0x456u || !(ch3 & (1u << 21)) ||
            (ch2_unused & (1u << 21)))
            die("MM32F0010 ADC single conversion ignores subsequent slots");
    }

    /* The former mask scan test assumed a writable register at +0x0c. */
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x4002101cu, 1u << 9);
    cortex_emu_write32(machine, 0x40012404u, 0x71u);
    cortex_emu_write32(machine, 0x4001240cu, 0x12u);
    cortex_emu_write32(machine, 0x40012408u, 257u);
    cortex_emu_run(machine, 1000);
    if (cortex_emu_read32(machine, 0x4001240cu) || (cortex_emu_read32(machine, 0x40012414u) & 1u) ||
        !(cortex_emu_read32(machine, 0x40012408u) & 256u))
        die("MM32F0010 ADC inactive mask scan");

    cortex_emu_destroy(machine);
}

static void test_v7m_configurable_faults(void) {
    const uint32_t cores[] = {CORTEX_EMU_CORE_M3, CORTEX_EMU_CORE_M4, CORTEX_EMU_CORE_M7, CORTEX_EMU_CORE_M33};
    for (unsigned i = 0; i < sizeof(cores) / sizeof(cores[0]); i++) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("v7m fault allocation");
        cortex_emu_configure(machine, cores[i], 0x08000000u, 32768u, 0x20000000u, 4096u, 48000000u);
        cortex_emu_load_flash(machine, 0x00u, 0x20001000u);
        cortex_emu_load_flash(machine, 0x04u, 0x080000c1u);
        cortex_emu_load_flash(machine, 0x0cu, 0x080000d1u); /* HardFault */
        cortex_emu_load_flash(machine, 0x18u, 0x080000d5u); /* UsageFault */
        cortex_emu_load_flash(machine, 0x40u, 0x080000d8u); /* IRQ0 even vector -> INVSTATE */
        cortex_emu_load_flash(machine, 0xc0u, 0xe7fe46c0u); /* NOP; B . */
        cortex_emu_load_flash(machine, 0xd0u, 0xe7fe2013u); /* MOVS R0, #19; B . */
        cortex_emu_load_flash(machine, 0xd4u, 0xe7fe202au); /* MOVS R0, #42; B . */
        cortex_emu_load_flash(machine, 0xd8u, 0xe7fe2099u); /* MOVS R0, #0x99; B . (must not run) */

        /* 1. Escalates to HardFault with UFSR.INVSTATE + HFSR.FORCED when USGFAULTENA=0 */
        cortex_emu_reset(machine);
        if (cores[i] == CORTEX_EMU_CORE_M33 && cortex_emu_read32(machine, 0xe000ed00u) != 0x410fd214u) die("M33 CPUID");
        cortex_emu_write32(machine, 0xe000e100u, 1u);
        cortex_emu_write32(machine, 0xe000e200u, 1u);
        cortex_emu_step(machine);
        if (cortex_emu_get_active_exception(machine) != 3 || cortex_emu_get_fault_count(machine) != 1 ||
            (cortex_emu_read32(machine, 0xe000ed28u) & (1u << 17)) == 0 || (cortex_emu_read32(machine, 0xe000ed2cu) & (1u << 30)) == 0 ||
            cortex_emu_get_reg(machine, 0) != 0)
            die("v7m even IRQ vector must escalate to HardFault with INVSTATE and FORCED");
        cortex_emu_step(machine);
        if (cortex_emu_get_reg(machine, 0) != 19u) die("v7m HardFault handler execution");

        /* W1C clears CFSR and HFSR */
        cortex_emu_write32(machine, 0xe000ed28u, 1u << 17);
        cortex_emu_write32(machine, 0xe000ed2cu, 1u << 30);
        if (cortex_emu_read32(machine, 0xe000ed28u) || cortex_emu_read32(machine, 0xe000ed2cu)) die("v7m CFSR/HFSR W1C");

        /* 2. Enters UsageFault directly when USGFAULTENA=1 and priority preempts IRQ0 */
        cortex_emu_reset(machine);
        uint32_t faults_before = cortex_emu_get_fault_count(machine);
        cortex_emu_write32(machine, 0xe000ed24u, 1u << 18);    /* SHCSR.USGFAULTENA */
        cortex_emu_write32(machine, 0xe000ed18u, 0x00100000u); /* UsageFault prio 0x10 */
        cortex_emu_write32(machine, 0xe000e400u, 0x00000020u); /* IRQ0 prio 0x20 */
        cortex_emu_write32(machine, 0xe000e100u, 1u);
        cortex_emu_write32(machine, 0xe000e200u, 1u);
        cortex_emu_step(machine);
        if (cortex_emu_get_active_exception(machine) != 6 || cortex_emu_get_fault_count(machine) != faults_before ||
            (cortex_emu_read32(machine, 0xe000ed24u) & (1u << 3)) == 0 || (cortex_emu_read32(machine, 0xe000ed28u) & (1u << 17)) == 0 ||
            (cortex_emu_read32(machine, 0xe000ed2cu) & (1u << 30)) != 0)
            die("v7m UsageFault must handle INVSTATE when enabled and higher priority");
        cortex_emu_step(machine);
        if (cortex_emu_get_reg(machine, 0) != 42u) die("v7m UsageFault handler execution");

        /* 3. Escalates to HardFault when UsageFault priority cannot preempt active IRQ */
        cortex_emu_reset(machine);
        faults_before = cortex_emu_get_fault_count(machine);
        cortex_emu_write32(machine, 0xe000ed24u, 1u << 18);
        cortex_emu_write32(machine, 0xe000ed18u, 0x00200000u); /* UsageFault prio 0x20 */
        cortex_emu_write32(machine, 0xe000e400u, 0x00000010u); /* IRQ0 prio 0x10 (higher) */
        cortex_emu_write32(machine, 0xe000e100u, 1u);
        cortex_emu_write32(machine, 0xe000e200u, 1u);
        cortex_emu_step(machine);
        if (cortex_emu_get_active_exception(machine) != 3 || cortex_emu_get_fault_count(machine) != faults_before + 1u ||
            (cortex_emu_read32(machine, 0xe000ed2cu) & (1u << 30)) == 0)
            die("v7m lower-priority UsageFault must escalate to HardFault");

        /* 4. Invalid HardFault vector locks up */
        cortex_emu_load_flash(machine, 0x0cu, 0u);
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000e100u, 1u);
        cortex_emu_write32(machine, 0xe000e200u, 1u);
        cortex_emu_step(machine);
        cortex_emu_step(machine);
        if (!cortex_emu_is_lockup(machine) || cortex_emu_step(machine)) die("v7m invalid HardFault vector must lock up");

        /* 5. Out-of-range guest SRAM read raises precise BusFault with BFAR and faulting stacked PC */
        cortex_emu_load_flash(machine, 0x0cu, 0x080000d1u); /* HardFault */
        cortex_emu_load_flash(machine, 0x14u, 0x080000d5u); /* BusFault */
        cortex_emu_load_flash(machine, 0xc0u, 0xe7fe6800u); /* LDR R0, [R0, #0]; B . */
        cortex_emu_reset(machine);
        faults_before = cortex_emu_get_fault_count(machine);
        cortex_emu_set_reg(machine, 0, 0x20001000u); /* just past 4 KiB SRAM */
        cortex_emu_step(machine);
        if (cortex_emu_get_active_exception(machine) != 3 || cortex_emu_get_fault_count(machine) != faults_before + 1u ||
            (cortex_emu_read32(machine, 0xe000ed28u) & ((1u << 9) | (1u << 15))) != ((1u << 9) | (1u << 15)) ||
            cortex_emu_read32(machine, 0xe000ed38u) != 0x20001000u || (cortex_emu_read32(machine, 0xe000ed2cu) & (1u << 30)) == 0 ||
            cortex_emu_read32(machine, cortex_emu_get_reg(machine, 13) + 24u) != 0x080000c0u)
            die("v7m out-of-range SRAM read must escalate to HardFault with PRECISERR/BFAR");

        cortex_emu_reset(machine);
        faults_before = cortex_emu_get_fault_count(machine);
        cortex_emu_write32(machine, 0xe000ed24u, 1u << 17); /* SHCSR.BUSFAULTENA */
        cortex_emu_set_reg(machine, 0, 0x20001004u);
        cortex_emu_step(machine);
        if (cortex_emu_get_active_exception(machine) != 5 || cortex_emu_get_fault_count(machine) != faults_before ||
            (cortex_emu_read32(machine, 0xe000ed24u) & (1u << 1)) == 0 ||
            (cortex_emu_read32(machine, 0xe000ed28u) & ((1u << 9) | (1u << 15))) != ((1u << 9) | (1u << 15)) ||
            cortex_emu_read32(machine, 0xe000ed38u) != 0x20001004u ||
            cortex_emu_read32(machine, cortex_emu_get_reg(machine, 13) + 24u) != 0x080000c0u)
            die("v7m out-of-range SRAM read must enter BusFault when enabled");

        cortex_emu_destroy(machine);
    }
}

static void test_m33_stack_limit_and_basepri_max(void) {
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("M33 stack limit allocation");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M33, 0x08000000u, 32768u, 0x20000000u, 4096u, 48000000u);
    cortex_emu_load_flash(machine, 0x00u, 0x20000f00u); /* initial SP */
    cortex_emu_load_flash(machine, 0x04u, 0x080000c1u);
    cortex_emu_load_flash(machine, 0x0cu, 0x080000f1u); /* HardFault */
    cortex_emu_load_flash(machine, 0x18u, 0x080000f5u); /* UsageFault */
    cortex_emu_load_flash(machine, 0xc0u, 0x880af380u); /* MSR MSPLIM, R0 */
    cortex_emu_load_flash(machine, 0xc4u, 0x810af3efu); /* MRS R1, MSPLIM */
    cortex_emu_load_flash(machine, 0xc8u, 0x8812f382u); /* MSR BASEPRI_MAX, R2 */
    cortex_emu_load_flash(machine, 0xccu, 0x8812f382u); /* MSR BASEPRI_MAX, R2 */
    cortex_emu_load_flash(machine, 0xd0u, 0x8312f3efu); /* MRS R3, BASEPRI_MAX */
    cortex_emu_load_flash(machine, 0xd4u, 0xe7feb5ffu); /* PUSH {R0-R7, LR}; B . */
    cortex_emu_load_flash(machine, 0xf0u, 0xe7fe2013u);
    cortex_emu_load_flash(machine, 0xf4u, 0xe7fe202au);

    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000ed24u, 1u << 18); /* SHCSR.USGFAULTENA */
    cortex_emu_set_reg(machine, 0, 0x20000ee5u);        /* unaligned -> rounds down to 0x20000ee0 (32B below SP) */
    cortex_emu_step(machine);                           /* MSR MSPLIM, R0 */
    cortex_emu_step(machine);                           /* MRS R1, MSPLIM */
    if (cortex_emu_get_reg(machine, 1) != 0x20000ee0u) die("M33 MSPLIM 8-byte alignment and readback");

    cortex_emu_set_reg(machine, 2, 0x40u);
    cortex_emu_step(machine); /* BASEPRI_MAX <- 0x40 */
    cortex_emu_set_reg(machine, 2, 0x80u);
    cortex_emu_step(machine); /* BASEPRI_MAX ignores lower priority 0x80 */
    cortex_emu_step(machine); /* MRS R3, BASEPRI_MAX */
    if (cortex_emu_get_reg(machine, 3) != 0x40u) die("BASEPRI_MAX priority monotonicity");

    cortex_emu_step(machine); /* PUSH {R0-R7, LR} (36B) < MSPLIM, 32B frame fits -> UsageFault UFSR.STKOF */
    if (cortex_emu_get_active_exception(machine) != 6 || (cortex_emu_read32(machine, 0xe000ed28u) & (1u << 20)) == 0)
        die("M33 MSPLIM violation must raise UsageFault with UFSR.STKOF");

    /* When exception stacking itself crosses MSPLIM, escalate directly to HardFault without recursing */
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000ed24u, 1u << 18);
    cortex_emu_set_reg(machine, 0, 0x20000f00u);
    cortex_emu_step(machine); /* MSR MSPLIM, R0 */
    cortex_emu_step(machine); /* MRS R1, MSPLIM */
    cortex_emu_step(machine); /* BASEPRI_MAX */
    cortex_emu_step(machine); /* BASEPRI_MAX */
    cortex_emu_step(machine); /* MRS */
    cortex_emu_step(machine); /* PUSH -> stacking crosses MSPLIM -> HardFault */
    if (cortex_emu_get_active_exception(machine) != 3 || (cortex_emu_read32(machine, 0xe000ed28u) & (1u << 20)) == 0 ||
        (cortex_emu_read32(machine, 0xe000ed2cu) & (1u << 30)) == 0)
        die("M33 MSPLIM stacking overflow must escalate to HardFault");

    /* Thumb-32 PUSH.W {R0-R8, LR} (40B) violates MSPLIM before mutating SP -> UsageFault UFSR.STKOF */
    cortex_emu_load_flash(machine, 0xd4u, 0x41ffe92du); /* STMDB SP!, {R0-R8, LR} */
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000ed24u, 1u << 18);
    cortex_emu_set_reg(machine, 0, 0x20000ee0u); /* 32B below SP */
    cortex_emu_step(machine);
    cortex_emu_step(machine);
    cortex_emu_step(machine);
    cortex_emu_step(machine);
    cortex_emu_step(machine);
    cortex_emu_step(machine);
    if (cortex_emu_get_active_exception(machine) != 6 || (cortex_emu_read32(machine, 0xe000ed28u) & (1u << 20)) == 0)
        die("M33 PUSH.W MSPLIM violation must raise UsageFault UFSR.STKOF");

    /* CCR.DIV_0_TRP raises UsageFault UFSR.DIVBYZERO, and SDIV(INT32_MIN, -1) returns INT32_MIN */
    cortex_emu_load_flash(machine, 0xc0u, 0xf2f1fb90u); /* SDIV R2, R0, R1 */
    cortex_emu_load_flash(machine, 0xc4u, 0xf3f1fbb0u); /* UDIV R3, R0, R1 */
    cortex_emu_reset(machine);
    cortex_emu_set_reg(machine, 0, 0x80000000u);
    cortex_emu_set_reg(machine, 1, 0xffffffffu);
    cortex_emu_step(machine);
    if (cortex_emu_get_reg(machine, 2) != 0x80000000u) die("SDIV INT32_MIN / -1 overflow handling");

    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000ed24u, 1u << 18); /* SHCSR.USGFAULTENA */
    cortex_emu_write32(machine, 0xe000ed14u, 0x210u);   /* CCR.STKALIGN | CCR.DIV_0_TRP */
    cortex_emu_set_reg(machine, 0, 10u);
    cortex_emu_set_reg(machine, 1, 0u);
    cortex_emu_step(machine);
    if (cortex_emu_get_active_exception(machine) != 6 || (cortex_emu_read32(machine, 0xe000ed28u) & (1u << 25)) == 0)
        die("SDIV by zero with CCR.DIV_0_TRP must raise UsageFault DIVBYZERO");

    cortex_emu_destroy(machine);
}

static void test_mpu_enforcement(void) {
    const uint32_t cores[] = {CORTEX_EMU_CORE_M3, CORTEX_EMU_CORE_M4, CORTEX_EMU_CORE_M7, CORTEX_EMU_CORE_M33};
    for (unsigned i = 0; i < sizeof(cores) / sizeof(cores[0]); i++) {
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("MPU test allocation");
        cortex_emu_configure(machine, cores[i], 0x08000000u, 32768u, 0x20000000u, 4096u, 48000000u);
        cortex_emu_load_flash(machine, 0x00u, 0x20001000u);
        cortex_emu_load_flash(machine, 0x04u, 0x080000c1u);
        cortex_emu_load_flash(machine, 0x0cu, 0x080000f1u); /* HardFault */
        cortex_emu_load_flash(machine, 0x10u, 0x080000f5u); /* MemManage */
        cortex_emu_load_flash(machine, 0xc0u, 0xe7fe6001u); /* STR R1, [R0, #0]; B . */
        cortex_emu_load_flash(machine, 0xf0u, 0xe7fe2013u);
        cortex_emu_load_flash(machine, 0xf4u, 0xe7fe202au);

        cortex_emu_reset(machine);
        if (cortex_emu_read32(machine, 0xe000ed90u) != (8u << 8)) die("MPU_TYPE DREGION");
        cortex_emu_write32(machine, 0xe000ed24u, 1u << 16); /* SHCSR.MEMFAULTENA */
        cortex_emu_write32(machine, 0x20000100u, 0x11223344u);

        /* Region 0: 0x20000100..0x200001FF read-only + XN */
        cortex_emu_write32(machine, 0xe000ed98u, 0u);
        if (cores[i] == CORTEX_EMU_CORE_M33) {
            cortex_emu_write32(machine, 0xe000ed9cu, 0x20000100u | (2u << 1) | 1u); /* AP=RO priv, XN=1 */
            cortex_emu_write32(machine, 0xe000eda0u, 0x200001e0u | 1u);             /* RLAR EN=1 */
        } else {
            cortex_emu_write32(machine, 0xe000ed9cu, 0x20000100u);
            cortex_emu_write32(machine, 0xe000eda0u, (1u << 28) | (5u << 24) | (7u << 1) | 1u); /* XN, AP=priv RO, 256B, EN */
        }
        cortex_emu_write32(machine, 0xe000ed94u, 5u); /* MPU_CTRL: ENABLE | PRIVDEFENA */

        /* 1. Write to RO region raises MemManage DACCVIOL + MMFAR without modifying SRAM */
        cortex_emu_set_reg(machine, 0, 0x20000100u);
        cortex_emu_set_reg(machine, 1, 0xdeadbeefu);
        cortex_emu_step(machine);
        if (cortex_emu_get_active_exception(machine) != 4 ||
            (cortex_emu_read32(machine, 0xe000ed28u) & ((1u << 1) | (1u << 7))) != ((1u << 1) | (1u << 7)) ||
            cortex_emu_read32(machine, 0xe000ed34u) != 0x20000100u || cortex_emu_read32(machine, 0x20000100u) != 0x11223344u)
            die("MPU RO write must raise MemManage DACCVIOL with MMFAR");

        /* 2. Fetch from XN region raises MemManage IACCVIOL */
        cortex_emu_reset(machine);
        cortex_emu_write32(machine, 0xe000ed24u, 1u << 16);
        cortex_emu_write32(machine, 0xe000ed98u, 0u);
        if (cores[i] == CORTEX_EMU_CORE_M33) {
            cortex_emu_write32(machine, 0xe000ed9cu, 0x20000100u | (1u << 1) | 1u); /* RW, XN=1 */
            cortex_emu_write32(machine, 0xe000eda0u, 0x200001e0u | 1u);
        } else {
            cortex_emu_write32(machine, 0xe000ed9cu, 0x20000100u);
            cortex_emu_write32(machine, 0xe000eda0u, (1u << 28) | (3u << 24) | (7u << 1) | 1u);
        }
        cortex_emu_write32(machine, 0xe000ed94u, 5u);
        cortex_emu_set_reg(machine, 15, 0x20000100u);
        cortex_emu_step(machine);
        if (cortex_emu_get_active_exception(machine) != 4 || (cortex_emu_read32(machine, 0xe000ed28u) & 1u) == 0)
            die("MPU XN fetch must raise MemManage IACCVIOL");

        cortex_emu_destroy(machine);
    }
}

static void test_mcu_support_matrix(void) {
    if (CORTEX_EMU_MCU_MATRIX_COUNT != sizeof(cortex_emu_mcu_matrix) / sizeof(cortex_emu_mcu_matrix[0])) die("MCU matrix count mismatch");
    for (uint32_t i = 0; i < CORTEX_EMU_MCU_MATRIX_COUNT; i++) {
        const cortex_emu_mcu_support_t *mcu = &cortex_emu_mcu_matrix[i];
        if (!mcu->id || !mcu->name || !mcu->flash_size || !mcu->sram_size || !mcu->irq_count) die("MCU matrix geometry missing");
        if (mcu->feature_ready > mcu->feature_total || mcu->peripheral_ready > mcu->peripheral_count || mcu->af_ready > mcu->af_count)
            die("MCU matrix coverage counts invalid");
        for (uint32_t p = 0; p < mcu->peripheral_count; p++) {
            if (!mcu->peripherals[p].name || !mcu->peripherals[p].base || !mcu->peripherals[p].size ||
                mcu->peripherals[p].status > CORTEX_EMU_SUPPORT_VERIFIED)
                die("MCU matrix peripheral descriptor invalid");
        }
        for (uint32_t a = 0; a < mcu->af_count; a++) {
            if (!mcu->afs[a].pin || !mcu->afs[a].af || !mcu->afs[a].peripheral || !mcu->afs[a].signal ||
                mcu->afs[a].status > CORTEX_EMU_SUPPORT_VERIFIED)
                die("MCU matrix AF descriptor invalid");
        }
        cortex_emu_t *machine = cortex_emu_create();
        if (!machine) die("MCU matrix emulator allocation");
        if (mcu->device_type == CORTEX_EMU_DEVICE_RP2350) {
            if (cortex_emu_configure_rp2350(machine, mcu->flash_size)) die("MCU matrix RP2350 configure");
        } else if (mcu->flash_size > 524288u || mcu->sram_size > 131072u) {
            if (cortex_emu_configure_memory(machine, mcu->core_type, mcu->flash_base, mcu->flash_size, mcu->sram_base, mcu->sram_size,
                                            mcu->reset_clock_hz))
                die("MCU matrix extended memory configure");
            if (cortex_emu_set_device(machine, mcu->device_type)) die("MCU matrix extended device select");
        } else {
            cortex_emu_configure(machine, mcu->core_type, mcu->flash_base, mcu->flash_size, mcu->sram_base, mcu->sram_size,
                                 mcu->reset_clock_hz);
            if (mcu->device_type == CORTEX_EMU_DEVICE_MM32F0010) {
                if (!cortex_emu_set_mm32f0010(machine, 1)) die("MCU matrix MM32F0010 select");
            } else if (cortex_emu_set_device(machine, mcu->device_type)) {
                die("MCU matrix device select");
            }
        }
        if (cortex_emu_get_device(machine) != mcu->device_type) die("MCU matrix active device mismatch");
        cortex_emu_destroy(machine);
    }

    /* Exercise new target bring-up peripherals: STM32H743, STM32H723, STM32G431, STM32WB55, Air105 */
    cortex_emu_t *h7 = cortex_emu_create();
    if (cortex_emu_configure_memory(h7, CORTEX_EMU_CORE_M7, 0x08000000u, 2097152u, 0x20000000u, 131072u, 64000000u) ||
        cortex_emu_set_device(h7, CORTEX_EMU_DEVICE_STM32H743))
        die("H743 configure/select");
    cortex_emu_load_flash(h7, 0u, 0x20020000u);
    cortex_emu_load_flash(h7, 4u, 0x08000401u);
    cortex_emu_load_flash(h7, (16u + 149u) * 4u, 0x08000405u);
    cortex_emu_load_flash(h7, 0x400u, 0xe7fee7feu);
    cortex_emu_load_flash(h7, 0x404u, 0xe7fe202au);
    cortex_emu_reset(h7);
    cortex_emu_write32(h7, 0x58024400u, (1u << 24) | (1u << 16) | 1u);
    if ((cortex_emu_read32(h7, 0x58024400u) & ((1u << 25) | (1u << 17) | (1u << 2))) != ((1u << 25) | (1u << 17) | (1u << 2)))
        die("H743 RCC CR ready mirrors");
    if ((cortex_emu_read32(h7, 0x58024818u) & (1u << 13)) == 0u) die("H743 PWR D3CR VOSRDY");
    cortex_emu_write32(h7, 0x58020014u, 0x1234u);
    if (cortex_emu_read32(h7, 0x58020014u) != 0x1234u) die("H743 GPIOA ODR");
    cortex_emu_write32(h7, 0xe000e110u, 1u << 21); /* IRQ 149 */
    cortex_emu_trigger_irq(h7, 149u);
    cortex_emu_step(h7);
    if (cortex_emu_get_active_exception(h7) != 165) die("H743 IRQ 149 dispatch");
    cortex_emu_destroy(h7);

    cortex_emu_t *h723 = cortex_emu_create();
    if (cortex_emu_configure_memory(h723, CORTEX_EMU_CORE_M7, 0x08000000u, 1048576u, 0x20000000u, 131072u, 64000000u) ||
        cortex_emu_set_device(h723, CORTEX_EMU_DEVICE_STM32H723))
        die("H723 configure/select");
    cortex_emu_load_flash(h723, 0u, 0x20020000u);
    cortex_emu_load_flash(h723, 4u, 0x08000401u);
    cortex_emu_load_flash(h723, (16u + 163u) * 4u, 0x08000405u);
    cortex_emu_load_flash(h723, 0x400u, 0xe7fee7feu);
    cortex_emu_load_flash(h723, 0x404u, 0xe7fe202au);
    cortex_emu_reset(h723);
    cortex_emu_write32(h723, 0xe000e114u, 1u << 3); /* IRQ 163 */
    cortex_emu_trigger_irq(h723, 163u);
    cortex_emu_step(h723);
    if (cortex_emu_get_active_exception(h723) != 179) die("H723 IRQ 163 dispatch");
    cortex_emu_destroy(h723);

    cortex_emu_t *wb = cortex_emu_create();
    if (cortex_emu_configure_memory(wb, CORTEX_EMU_CORE_M4, 0x08000000u, 1048576u, 0x20000000u, 262144u, 4000000u) ||
        cortex_emu_set_device(wb, CORTEX_EMU_DEVICE_STM32WB55))
        die("WB55 configure/select");
    cortex_emu_reset(wb);
    cortex_emu_write32(wb, 0x58000000u, (1u << 24) | (1u << 16) | 1u);
    if ((cortex_emu_read32(wb, 0x58000000u) & ((1u << 25) | (1u << 17) | 2u)) != ((1u << 25) | (1u << 17) | 2u))
        die("WB55 RCC CR ready mirrors");
    cortex_emu_destroy(wb);

    cortex_emu_t *air = cortex_emu_create();
    if (cortex_emu_configure_memory(air, CORTEX_EMU_CORE_M4, 0x01000000u, 4194304u, 0x20000000u, 655360u, 12000000u) ||
        cortex_emu_set_device(air, CORTEX_EMU_DEVICE_AIR105))
        die("Air105 configure/select");
    cortex_emu_load_flash(air, 0u, 0x200a0000u);
    cortex_emu_load_flash(air, 4u, 0x01000201u);
    cortex_emu_load_flash(air, (16u + 51u) * 4u, 0x01000205u);
    cortex_emu_load_flash(air, 0x200u, 0xe7fee7feu);
    cortex_emu_load_flash(air, 0x204u, 0xe7fe202au);
    cortex_emu_reset(air);
    if (cortex_emu_read32(air, 0x4001F02Cu) != 102000u || cortex_emu_read32(air, 0x4001F030u) != 51000u)
        die("Air105 SYSCTRL HCLK/PCLK 1ms values");
    cortex_emu_write32(air, 0x4001D024u, 1u << 3); /* GPIOC BSRR set PC3 */
    if ((cortex_emu_read32(air, 0x4001D020u) & (1u << 3)) == 0u) die("Air105 GPIOC BSRR set");
    cortex_emu_write32(air, 0x4001D024u, 1u << 19); /* GPIOC BSRR reset PC3 */
    if ((cortex_emu_read32(air, 0x4001D020u) & (1u << 3)) != 0u) die("Air105 GPIOC BSRR reset");
    if (cortex_emu_read32(air, 0x40016014u) != 0x60u) die("Air105 UART0 LSR ready");
    if (cortex_emu_read32(air, 0x4001E004u) == cortex_emu_read32(air, 0x4001E004u)) die("Air105 TRNG advances");
    cortex_emu_write32(air, 0xe000e104u, 1u << 19); /* IRQ 51 (SPI5) */
    cortex_emu_trigger_irq(air, 51u);
    cortex_emu_step(air);
    if (cortex_emu_get_active_exception(air) != 67) die("Air105 IRQ 51 dispatch");
    cortex_emu_destroy(air);

    /* Cortex-M55 STM32N657X0: CPUID, 194-IRQ NVIC, RCC/PWR/GPIO bring-up */
    cortex_emu_t *n6 = cortex_emu_create();
    if (cortex_emu_configure_memory(n6, CORTEX_EMU_CORE_M55, 0x24000000u, 1048576u, 0x20000000u, 131072u, 64000000u) ||
        cortex_emu_set_device(n6, CORTEX_EMU_DEVICE_STM32N657))
        die("STM32N657 configure/select");
    cortex_emu_load_flash(n6, 0u, 0x20020000u);
    cortex_emu_load_flash(n6, 4u, 0x24000401u);
    cortex_emu_load_flash(n6, (16u + 193u) * 4u, 0x24000405u);
    cortex_emu_load_flash(n6, 0x400u, 0xe7fee7feu);
    cortex_emu_load_flash(n6, 0x404u, 0xe7fe202au);
    cortex_emu_reset(n6);
    if (cortex_emu_read32(n6, 0xe000ed00u) != 0x410FD221u) die("M55 CPUID");
    cortex_emu_write32(n6, 0x46028000u, (1u << 24) | (1u << 16) | 1u);
    if ((cortex_emu_read32(n6, 0x46028000u) & ((1u << 25) | (1u << 17) | (1u << 2))) != ((1u << 25) | (1u << 17) | (1u << 2)))
        die("STM32N657 RCC CR ready mirrors");
    if ((cortex_emu_read32(n6, 0x46024820u) & (1u << 16)) == 0u) die("STM32N657 PWR VOSCR.ACTVOSRDY");
    cortex_emu_write32(n6, 0x46020014u, 0x4321u);
    if (cortex_emu_read32(n6, 0x46020014u) != 0x4321u) die("STM32N657 GPIOA ODR");
    cortex_emu_write32(n6, 0xe000e118u, 1u << 1); /* IRQ 193 */
    cortex_emu_trigger_irq(n6, 193u);
    cortex_emu_step(n6);
    if (cortex_emu_get_active_exception(n6) != 209) die("STM32N657 IRQ 193 dispatch");
    cortex_emu_destroy(n6);

    /* Cortex-M85 Renesas RA8M1: CPUID, PRCR-protected SYSTEM clocks, ICU IELSR, PORT, SCI, 96-IRQ NVIC */
    cortex_emu_t *ra8 = cortex_emu_create();
    if (cortex_emu_configure_memory(ra8, CORTEX_EMU_CORE_M85, 0x02000000u, 2097152u, 0x22000000u, 1048576u, 20000000u) ||
        cortex_emu_set_device(ra8, CORTEX_EMU_DEVICE_RA8M1))
        die("RA8M1 configure/select");
    cortex_emu_load_flash(ra8, 0u, 0x22100000u);
    cortex_emu_load_flash(ra8, 4u, 0x02000401u);
    cortex_emu_load_flash(ra8, (16u + 95u) * 4u, 0x02000405u);
    cortex_emu_load_flash(ra8, 0x400u, 0xe7fee7feu);
    cortex_emu_load_flash(ra8, 0x404u, 0xe7fe202au);
    cortex_emu_reset(ra8);
    if (cortex_emu_read32(ra8, 0xe000ed00u) != 0x410FD231u) die("M85 CPUID");
    cortex_emu_write32(ra8, 0x4001E026u, 5u); /* locked while PRCR.PRC0=0 */
    if (cortex_emu_read32(ra8, 0x4001E026u) != 0u) die("RA8M1 PRCR clock lock");
    cortex_emu_write32(ra8, 0x4001E3FEu, 0xA501u); /* unlock PRC0 */
    cortex_emu_write32(ra8, 0x4001E026u, 5u);      /* select PLL */
    cortex_emu_write32(ra8, 0x4001E02Au, 0u);      /* PLLCR.PLLSTP=0 -> PLLSF=1 */
    if (cortex_emu_read32(ra8, 0x4001E026u) != 5u || (cortex_emu_read32(ra8, 0x4001E03Cu) & 0x20u) == 0u)
        die("RA8M1 SYSTEM clock unlock and PLL ready");
    cortex_emu_write32(ra8, 0x40006300u, 0x00000123u); /* IELSR0 */
    if (cortex_emu_read32(ra8, 0x40006300u) != 0x00000123u) die("RA8M1 ICU IELSR0");
    cortex_emu_write32(ra8, 0x40400008u, 1u << 6); /* PORT0 POSR set pin 6 */
    if ((cortex_emu_read32(ra8, 0x40400004u) & (1u << 6)) == 0u) die("RA8M1 PORT0 POSR");
    if (cortex_emu_read32(ra8, 0x40358048u) != 0x60000000u) die("RA8M1 SCI0 CSR ready");
    cortex_emu_write32(ra8, 0xe000e108u, 1u << 31); /* IRQ 95 */
    cortex_emu_trigger_irq(ra8, 95u);
    cortex_emu_step(ra8);
    if (cortex_emu_get_active_exception(ra8) != 111) die("RA8M1 IRQ 95 dispatch");
    cortex_emu_destroy(ra8);
}

static void test_wcet_profiler(void) {
    cortex_emu_t *m = cortex_emu_create();
    if (!m) die("WCET profiler allocation");
    cortex_emu_configure(m, CORTEX_EMU_CORE_M0PLUS, 0x08000000u, 32768u, 0x20000000u, 6144u, 48000000u);
    if (cortex_emu_set_device(m, CORTEX_EMU_DEVICE_STM32C0)) die("WCET profiler device select");
    cortex_emu_load_flash(m, 0x00u, 0x20001800u);
    cortex_emu_load_flash(m, 0x04u, 0x08000041u);
    /* 0x40: MOVS R0, #4 (2004); BL +0x1A -> 0x60 (F000 F80D); BLX R4 (47A0); B . (E7FE) */
    cortex_emu_load_flash(m, 0x40u, 0xf0002004u);
    cortex_emu_load_flash(m, 0x44u, 0x47a0f80du);
    cortex_emu_load_flash(m, 0x48u, 0xe7fee7feu);
    /* 0x60 (worker): SUBS R0, #1 (3801); BNE 0x60 (D1FD); BX LR (4770) */
    cortex_emu_load_flash(m, 0x60u, 0xd1fd3801u);
    cortex_emu_load_flash(m, 0x64u, 0x46c04770u);
    /* 0x70 (indirect target): ADDS R1, #1 (3101); BX LR (4770) */
    cortex_emu_load_flash(m, 0x70u, 0x47703101u);

    cortex_emu_reset(m);
    cortex_emu_set_reg(m, 4, 0x08000071u);
    cortex_emu_set_wcet_enabled(m, 1u);
    cortex_emu_run(m, 100u);
    if (cortex_emu_wcet_routine_count(m) != 2u || cortex_emu_wcet_loop_count(m) != 1u || cortex_emu_wcet_edge_count(m) != 1u)
        die("WCET profiler counts");
    if (cortex_emu_wcet_routine_get(m, 0u, 0u) != 0x08000060u || cortex_emu_wcet_routine_get(m, 0u, 1u) != 1u ||
        cortex_emu_wcet_routine_get(m, 0u, 3u) == 0u)
        die("WCET profiler routine timing");
    if (cortex_emu_wcet_loop_get(m, 0u, 0u) != 0x08000062u || cortex_emu_wcet_loop_get(m, 0u, 1u) != 0x08000060u ||
        cortex_emu_wcet_loop_get(m, 0u, 4u) != 4u)
        die("WCET profiler loop bound");
    if (cortex_emu_wcet_edge_get(m, 0u, 0u) != 0x08000046u || cortex_emu_wcet_edge_get(m, 0u, 1u) != 0x08000070u ||
        cortex_emu_wcet_edge_get(m, 0u, 2u) != 1u)
        die("WCET profiler indirect edge");
    cortex_emu_destroy(m);
}

static uint32_t dummy_custom_cb(cortex_emu_t *emu, void *ctx, uint32_t op, uint32_t addr, uint32_t width, uint32_t val) {
    (void)emu;
    (void)op;
    (void)width;
    (void)val;
    uint32_t *hits = (uint32_t *)ctx;
    (*hits)++;
    return addr ^ 0x55AAu;
}

static void test_rtc_bkp_syscfg_and_custom_cores(void) {
    /* 1. Custom device callbacks on M7 and M33 */
    const uint32_t custom_cores[] = {CORTEX_EMU_CORE_M33, CORTEX_EMU_CORE_M7};
    for (unsigned i = 0; i < 2; i++) {
        cortex_emu_t *m = cortex_emu_create();
        uint32_t hits = 0;
        cortex_emu_configure(m, custom_cores[i], 0x08000000u, 32768u, 0x20000000u, 4096u, 48000000u);
        if (cortex_emu_set_custom_device(m, CORTEX_EMU_CUSTOM_ABI_VERSION, dummy_custom_cb, &hits)) die("M7/M33 custom device select");
        if (cortex_emu_read32(m, 0x40001234u) != (0x40001234u ^ 0x55AAu) || hits == 0) die("M7/M33 custom MMIO read");
        cortex_emu_destroy(m);
    }

    /* 2. STM32F103 RTC + BKP */
    cortex_emu_t *f1 = cortex_emu_create();
    cortex_emu_configure(f1, CORTEX_EMU_CORE_M3, 0x08000000u, 65536u, 0x20000000u, 20480u, 8000000u);
    if (cortex_emu_set_device(f1, CORTEX_EMU_DEVICE_STM32F103)) die("F103 RTC/BKP select");
    cortex_emu_reset(f1);
    cortex_emu_write32(f1, 0x40006C04u, 0xBEEFu);
    if (cortex_emu_read32(f1, 0x40006C04u) != 0u) die("F103 BKP clock gate");
    cortex_emu_write32(f1, 0x4002101Cu, 1u << 27); /* RCC_APB1ENR.BKPEN */
    cortex_emu_write32(f1, 0x40006C04u, 0xBEEFu);
    if (cortex_emu_read32(f1, 0x40006C04u) != 0xBEEFu) die("F103 BKP DR1 write/read");
    cortex_emu_write32(f1, 0x40002818u, 0x1234u); /* ignored while CNF=0 */
    if (cortex_emu_read32(f1, 0x40002818u) != 0u) die("F103 RTC requires CNF");
    cortex_emu_write32(f1, 0x40002804u, 0x10u); /* CRL.CNF=1 */
    cortex_emu_write32(f1, 0x40002818u, 0x1234u);
    cortex_emu_write32(f1, 0x4000281Cu, 0x5678u);
    if (cortex_emu_read32(f1, 0x40002818u) != 0x1234u || cortex_emu_read32(f1, 0x4000281Cu) != 0x5678u) die("F103 RTC CNT write/read");
    cortex_emu_destroy(f1);

    /* 3. STM32C011 RTC, GPIOC/GPIOF, PWR, WWDG, SPI1, and SYSCFG ITLINE */
    cortex_emu_t *c0 = cortex_emu_create();
    cortex_emu_configure(c0, CORTEX_EMU_CORE_M0PLUS, 0x08000000u, 32768u, 0x20000000u, 6144u, 12000000u);
    if (cortex_emu_set_device(c0, CORTEX_EMU_DEVICE_STM32C0)) die("C011 RTC select");
    cortex_emu_reset(c0);
    if (cortex_emu_read32(c0, 0x4000280Cu) != 0x07u) die("C011 RTC ICSR reset");
    cortex_emu_write32(c0, 0x4000280Cu, 0x80u); /* locked */
    if (cortex_emu_read32(c0, 0x4000280Cu) & 0x40u) die("C011 RTC WPR lock");
    cortex_emu_write32(c0, 0x40002824u, 0xCAu);
    cortex_emu_write32(c0, 0x40002824u, 0x53u);
    cortex_emu_write32(c0, 0x4000280Cu, 0x80u); /* INIT=1 -> INITF=1 */
    if ((cortex_emu_read32(c0, 0x4000280Cu) & 0x40u) == 0) die("C011 RTC INITF");
    cortex_emu_write32(c0, 0x40002800u, 0x00123456u);
    cortex_emu_write32(c0, 0x40002804u, 0x00263218u);
    cortex_emu_write32(c0, 0x4000280Cu, 0u);
    if (cortex_emu_read32(c0, 0x40002800u) != 0x00123456u || cortex_emu_read32(c0, 0x4000280Cu) != 0x17u) die("C011 RTC TR/INITS");
    if (cortex_emu_read32(c0, 0x50000800u) != 0xF0000000u || cortex_emu_read32(c0, 0x50001400u) != 0x30u) die("C011 GPIOC/F MODER reset");
    cortex_emu_write32(c0, 0x40021034u, (1u << 2) | (1u << 5));
    cortex_emu_write32(c0, 0x50001414u, 0x5u);
    if (cortex_emu_read32(c0, 0x50001414u) != 0x4u) die("C011 GPIOF PF2 mask");
    if (cortex_emu_read32(c0, 0x40007000u) != 0x08u || cortex_emu_read32(c0, 0x40007008u) != 0x8000u ||
        cortex_emu_read32(c0, 0x40007014u) != 0x80u)
        die("C011 PWR reset");
    cortex_emu_write32(c0, 0x40007020u, 0x15u);
    if (cortex_emu_read32(c0, 0x40007020u) != 0x15u) die("C011 PWR PUCRA");
    cortex_emu_write32(c0, 0x40002C04u, 0x2D5u);
    if (cortex_emu_read32(c0, 0x40002C04u) != 0x255u) die("C011 WWDG CFR mask");
    if (cortex_emu_read32(c0, 0x40013004u) != 0x0700u) die("C011 SPI1 CR2 reset");
    cortex_emu_write32(c0, 0x40021040u, (1u << 15) | 1u);
    cortex_emu_write32(c0, 0x4000200Cu, 1u);
    cortex_emu_write32(c0, 0x40002014u, 1u);
    if (cortex_emu_read32(c0, 0x400100CCu) != 1u) die("C011 SYSCFG ITLINE19 set");
    cortex_emu_write32(c0, 0x40002010u, 0u);
    if (cortex_emu_read32(c0, 0x400100CCu) != 0u) die("C011 SYSCFG ITLINE19 clear");
    cortex_emu_destroy(c0);

    /* 4. STM32F401 SYSCFG + EXTI */
    cortex_emu_t *f4 = cortex_emu_create();
    cortex_emu_configure(f4, CORTEX_EMU_CORE_M4, 0x08000000u, 262144u, 0x20000000u, 65536u, 16000000u);
    if (cortex_emu_set_device(f4, CORTEX_EMU_DEVICE_STM32F401)) die("F401 SYSCFG/EXTI select");
    cortex_emu_reset(f4);
    cortex_emu_write32(f4, 0x40023844u, 1u << 14); /* RCC_APB2ENR.SYSCFGEN */
    cortex_emu_write32(f4, 0x40013808u, 0x0012u);  /* SYSCFG_EXTICR1 */
    if (cortex_emu_read32(f4, 0x40013808u) != 0x0012u) die("F401 SYSCFG EXTICR1");
    cortex_emu_write32(f4, 0x40013C00u, 1u); /* EXTI_IMR line 0 */
    cortex_emu_write32(f4, 0x40013C10u, 1u); /* EXTI_SWIER line 0 */
    if ((cortex_emu_read32(f4, 0x40013C14u) & 1u) == 0) die("F401 EXTI PR pending");
    cortex_emu_write32(f4, 0x40013C14u, 1u); /* rc_w1 clear */
    if (cortex_emu_read32(f4, 0x40013C14u) != 0u) die("F401 EXTI PR clear");
    cortex_emu_destroy(f4);
}

static void test_f103_usart3(void) {
    cortex_emu_t *emu = cortex_emu_create();
    if (!emu) die("USART3 allocation");
    cortex_emu_configure(emu, CORTEX_EMU_CORE_M3, 0x08000000, 65536, 0x20000000, 20480, 8000000);
    if (cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_STM32F103)) die("USART3 profile");
    cortex_emu_reset(emu);
    const uint32_t base = 0x40004800u, tx = 1u << 10, rx = 1u << 11;
    cortex_emu_write32(emu, 0x40021018u, 8);
    cortex_emu_write32(emu, 0x40010c04u, 0x44444b44u);
    cortex_emu_write32(emu, 0x4002101cu, 1u << 17);
    cortex_emu_write32(emu, base + 8, 32);
    cortex_emu_write32(emu, 0x4002101cu, 3u << 17);
    if (cortex_emu_read32(emu, base + 8)) die("USART3 accepted gated write");
    cortex_emu_write32(emu, base + 8, 16);
    cortex_emu_write32(emu, base + 12, 0x200cu);
    if (!(cortex_emu_get_gpio_output(emu, 1) & tx)) die("USART3 PB10 idle");
    cortex_emu_set_gpio_input(emu, 1, rx);
    cortex_emu_write32(emu, base + 4, 0xa5);
    for (unsigned bit = 0; bit < 10; ++bit) {
        unsigned level = !!(cortex_emu_get_gpio_output(emu, 1) & tx);
        if (level != (((0x100u | 0xa5u) << 1 >> bit) & 1u)) die("USART3 PB10 frame");
        cortex_emu_set_gpio_input(emu, 1, level ? rx : 0);
        emu_uart_tick(emu, 16);
    }
    if ((cortex_emu_read32(emu, base) & 0xefu) != 0xe0u || cortex_emu_read32(emu, base + 4) != 0xa5 ||
        (cortex_emu_read32(emu, base) & 0x20u) || cortex_emu_read32(emu, 0x40004408u))
        die("USART3 PB11 receive, RXNE clear or USART2 isolation");
    cortex_emu_destroy(emu);
}

static void test_f103_gpio_lock(void) {
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("F103 GPIO allocation");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M3, 0x08000000, 65536, 0x20000000, 20480, 8000000);
    if (cortex_emu_set_device(machine, CORTEX_EMU_DEVICE_STM32F103)) die("F103 GPIO profile selection");
    cortex_emu_reset(machine);
    const uint32_t crl = 0x40010800u, lock = 0x40010818u;
    cortex_emu_write32(machine, 0x40021018u, 4);
    if (cortex_emu_read32(machine, crl) != 0x44444444u || cortex_emu_read32(machine, lock)) die("F103 GPIO initial state");
    cortex_emu_write32(machine, lock, 0x10001u);
    cortex_emu_write32(machine, lock, 1);
    cortex_emu_write32(machine, lock, 0x10001u);
    if (cortex_emu_read32(machine, lock) != 0x10001u || cortex_emu_read32(machine, lock) != 0x10001u) die("F103 GPIO lock readback");
    cortex_emu_write32(machine, crl, 0x44444488u);
    if (cortex_emu_read32(machine, crl) != 0x44444484u) die("F103 GPIO lock filtered write");
    cortex_emu_reset(machine);
    if (cortex_emu_read32(machine, lock)) die("F103 GPIO reset clears lock");
    cortex_emu_destroy(machine);
}

static void test_extended_memory(void) {
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("large memory instance allocation failed");
    const uint32_t flash = 0x10000000u, sram = 0x20000000u, flash_size = 4u << 20, sram_size = 520u << 10;
    if (cortex_emu_configure_memory(machine, CORTEX_EMU_CORE_M3, flash, flash_size, sram, sram_size, 150000000u))
        die("large memory configuration failed");
    cortex_emu_load_flash(machine, flash_size - 4, 0x12345678u);
    cortex_emu_write32(machine, sram + sram_size - 4, 0xaabbccddu);
    cortex_emu_write32(machine, flash + flash_size - 4, 0);
    cortex_emu_write16(machine, sram + sram_size - 1, 0);
    if (cortex_emu_read32(machine, flash + flash_size - 4) != 0x12345678u ||
        cortex_emu_read32(machine, sram + sram_size - 4) != 0xaabbccddu || cortex_emu_read32(machine, flash) != 0xffffffffu ||
        cortex_emu_read32(machine, 0) || cortex_emu_read32(machine, sram + sram_size - 3))
        die("large memory isolation or bounds failed");
    if (!cortex_emu_configure_memory(machine, CORTEX_EMU_CORE_M3, flash, flash_size, flash + 4, sram_size, 0) ||
        cortex_emu_read32(machine, flash + flash_size - 4) != 0x12345678u)
        die("overlapping configuration corrupted memory");
    cortex_emu_load_flash(machine, 0, sram + sram_size);
    cortex_emu_load_flash(machine, 4, flash + 9);
    cortex_emu_load_flash(machine, 8, 0xe7fe202au);
    cortex_emu_reset(machine);
    cortex_emu_step(machine);
    if (cortex_emu_get_reg(machine, 0) != 42 || cortex_emu_get_reg(machine, 13) != sram + sram_size)
        die("extended flash reset or instruction fetch failed");
    cortex_emu_destroy(machine);
}

static void test_extended_irq_count(void) {
    const uint32_t flash = 0x10000000u, sram = 0x20000000u;
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_memory(machine, CORTEX_EMU_CORE_M3, flash, 4096, sram, 4096, 0) ||
        cortex_emu_configure_irq_count(machine, 52) || !cortex_emu_configure_irq_count(machine, 257))
        die("extended IRQ configuration");
    cortex_emu_load_flash(machine, 0, sram + 4096);
    cortex_emu_load_flash(machine, 4, flash + 0x201);
    cortex_emu_load_flash(machine, 16 * 4, flash + 0x201);
    cortex_emu_load_flash(machine, (16 + 51) * 4, flash + 0x205);
    cortex_emu_load_flash(machine, 0x200, 0xe7fee7fe);
    cortex_emu_load_flash(machine, 0x204, 0xe7fe202au);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000e100, 1);
    cortex_emu_write32(machine, 0xe000e104, UINT32_MAX);
    cortex_emu_write32(machine, 0xe000e400, 0x80);
    cortex_emu_write32(machine, 0xe000e430, 0x40000000);
    cortex_emu_write32(machine, 0xe000e434, UINT32_MAX);
    cortex_emu_trigger_irq(machine, 0);
    cortex_emu_trigger_irq(machine, 51);
    cortex_emu_trigger_irq(machine, 52);
    if (cortex_emu_read32(machine, 0xe000e104) != 0x000fffffu || cortex_emu_read32(machine, 0xe000e204) != 0x00080000u ||
        cortex_emu_read32(machine, 0xe000e434))
        die("extended IRQ masks");
    cortex_emu_step(machine);
    if ((cortex_emu_get_reg(machine, 16) & 0x1ffu) != 67 || cortex_emu_read32(machine, 0xe000e204) || cortex_emu_get_fault_count(machine))
        die("extended IRQ arbitration");
    if (cortex_emu_configure_irq_count(machine, 53)) die("partial priority register configuration");
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000e434, UINT32_MAX);
    if (cortex_emu_read32(machine, 0xe000e434) != 0xffu) die("unused priority lanes are not masked");
    if (cortex_emu_configure_irq_count(machine, 64)) die("64-IRQ configuration");
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000e104, UINT32_MAX);
    cortex_emu_trigger_irq(machine, 63);
    if (cortex_emu_read32(machine, 0xe000e104) != UINT32_MAX || cortex_emu_read32(machine, 0xe000e204) != 0x80000000u)
        die("full second IRQ bank");
    if (cortex_emu_configure_irq_count(machine, 128)) die("128-IRQ configuration");
    cortex_emu_load_flash(machine, (16 + 84) * 4, flash + 0x205);
    cortex_emu_load_flash(machine, (16 + 127) * 4, flash + 0x205);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000e108, 1u << 20); /* IRQ 84 */
    cortex_emu_trigger_irq(machine, 84);
    if (cortex_emu_read32(machine, 0xe000e208) != (1u << 20)) die("bank 2 IRQ 84 pending");
    cortex_emu_step(machine);
    if ((cortex_emu_get_reg(machine, 16) & 0x1ffu) != 100u || cortex_emu_read32(machine, 0xe000e208)) die("bank 2 IRQ 84 dispatch");
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0xe000e10c, 0x80000000u); /* IRQ 127 */
    cortex_emu_trigger_irq(machine, 127);
    cortex_emu_step(machine);
    if ((cortex_emu_get_reg(machine, 16) & 0x1ffu) != 143u || cortex_emu_read32(machine, 0xe000e20c)) die("bank 3 IRQ 127 dispatch");
    cortex_emu_destroy(machine);
}

static void put_image_word(uint8_t *bytes, uint32_t word) {
    for (uint32_t index = 0; index < 4; index++) bytes[index] = (uint8_t)(word >> (index * 8));
}

static cortex_emu_t *create_image_backing(void) {
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_memory(machine, CORTEX_EMU_CORE_M3, 0x10000000u, 4u << 20, 0x20000000u, 520u << 10, 150000000u))
        die("image backing setup");
    return machine;
}

static void test_image_loaders(void) {
    const uint32_t flash = 0x10000000u, sram = 0x20000000u, family = 0xe48bff59u;
    cortex_emu_t *machine = create_image_backing();
    uint8_t elf[120] = {0x7f, 'E', 'L', 'F', 1, 1, 1};
    put_image_word(elf + 16, 0x00280002);
    put_image_word(elf + 20, 1);
    put_image_word(elf + 28, 52);
    elf[40] = 52;
    elf[42] = 32;
    elf[44] = 2;
    for (uint32_t index = 0; index < 2; index++) {
        uint8_t *header = elf + 52 + index * 32;
        put_image_word(header, 1);
        put_image_word(header + 4, 116 + index * 2);
        put_image_word(header + 8, sram + index * 2);
        put_image_word(header + 12, flash + index * 2);
        put_image_word(header + 16, 2);
        put_image_word(header + 20, 4);
    }
    put_image_word(elf + 116, 0x12345678);
    if (cortex_emu_load_elf_flash(machine, elf, sizeof(elf) - 1) != -1 || cortex_emu_read32(machine, flash) != 0xffffffffu)
        die("truncated ELF changed flash");
    if (cortex_emu_load_elf_flash(machine, elf, sizeof(elf)) || cortex_emu_read32(machine, flash) != 0x12345678u ||
        cortex_emu_read32(machine, sram))
        die("ELF did not use physical load addresses");

    uint8_t uf2[1024] = {0};
    for (uint32_t index = 0; index < 2; index++) {
        uint8_t *block = uf2 + index * 512;
        put_image_word(block, 0x0a324655);
        put_image_word(block + 4, 0x9e5d5157);
        put_image_word(block + 8, 0x2000);
        put_image_word(block + 12, flash + index * 4);
        put_image_word(block + 16, 4);
        put_image_word(block + 20, index);
        put_image_word(block + 24, 2);
        put_image_word(block + 28, family);
        put_image_word(block + 32, 0xdecafbad);
        put_image_word(block + 508, 0x0ab16f30);
    }
    put_image_word(uf2 + 512 + 12, flash + (4u << 20) - 2);
    if (cortex_emu_load_uf2_flash(machine, uf2, sizeof(uf2), family) != -1 || cortex_emu_read32(machine, flash) != 0x12345678u)
        die("out-of-range UF2 changed flash");
    put_image_word(uf2 + 512 + 12, flash + 4);
    if (cortex_emu_load_uf2_flash(machine, uf2, sizeof(uf2), family + 1) != -1 ||
        cortex_emu_load_uf2_flash(machine, uf2, sizeof(uf2), family) || cortex_emu_read32(machine, flash) != 0xdecafbadu ||
        cortex_emu_read32(machine, flash + 4) != 0xdecafbadu)
        die("UF2 family check or import failed");
    cortex_emu_destroy(machine);
}

static uint8_t *read_image(const char *path, uint32_t *size) {
    FILE *file = fopen(path, "rb");
    if (!file || fseek(file, 0, SEEK_END)) die("cannot open image");
    long length = ftell(file);
    if (length <= 0 || (unsigned long)length > UINT32_MAX || fseek(file, 0, SEEK_SET)) die("invalid image length");
    *size = (uint32_t)length;
    uint8_t *image = malloc(*size);
    if (!image || fread(image, 1, *size, file) != *size || fclose(file)) die("cannot read image");
    return image;
}

static void test_archived_probe_images(const char *elf_path, const char *uf2_path) {
    const uint32_t flash = 0x10000000u, flash_end = flash + 0xdc10u;
    cortex_emu_t *elf_machine = create_image_backing(), *uf2_machine = create_image_backing();
    uint32_t elf_size, uf2_size;
    uint8_t *elf = read_image(elf_path, &elf_size), *uf2 = read_image(uf2_path, &uf2_size);
    if (cortex_emu_load_elf_flash(elf_machine, elf, elf_size) || cortex_emu_load_uf2_flash(uf2_machine, uf2, uf2_size, 0xe48bff59u))
        die("archived image import failed");
    if (cortex_emu_read32(elf_machine, flash) != 0x20082000u || cortex_emu_read32(elf_machine, flash + 4) != 0x1000015du)
        die("archived vector table differs");
    for (uint32_t address = flash; address < flash_end; address++) {
        if (cortex_emu_read8(elf_machine, address) != cortex_emu_read8(uf2_machine, address)) die("archived ELF and UF2 disagree");
    }
    free(elf);
    free(uf2);
    cortex_emu_destroy(elf_machine);
    cortex_emu_destroy(uf2_machine);
    printf("Archived Cortex-probe images agree on %u flash bytes; no instructions executed\n", flash_end - flash);
}

static void test_rp2350_startup(void) {
    const uint32_t stack = 0x20001000u;
    static const uint8_t rom[0x8000] = {0x12, 0x34, 0x56, 0x78, [0x10] = 0x01, 0x48, 0x01, 0x68, 0xfe, 0xe7, 0, 0, 0x58, 0x00, 0x00, 0xd0};
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_rp2350(machine, 4u << 20)) die("RP2350 configuration");
    if (cortex_emu_load_rp2350_rom(machine, rom, sizeof(rom))) die("RP2350 ROM import");
    cortex_emu_load_flash(machine, 0, stack);
    cortex_emu_load_flash(machine, 4, 0x10000009u);
    cortex_emu_load_flash(machine, 8, 0xfb04f85du);
    cortex_emu_load_flash(machine, 12, 0xbf0c2000u);
    cortex_emu_load_flash(machine, 16, 0x22632140u);
    cortex_emu_load_flash(machine, 20, 0xe7fe2141u);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, stack, 0x1000000du);
    cortex_emu_step(machine);
    if (cortex_emu_get_reg(machine, 15) != 0x1000000cu || cortex_emu_get_reg(machine, 13) != stack + 4)
        die("post-indexed LDR PC must write back SP");
    for (unsigned instruction = 0; instruction < 4; ++instruction) cortex_emu_step(machine);
    if (cortex_emu_get_reg(machine, 1) != 64 || cortex_emu_get_reg(machine, 2) != 0)
        die("Thumb MOV immediate inside ITE must preserve the condition flags");
    cortex_emu_write8(machine, 0, 0);
    cortex_emu_write16(machine, 2, 0);
    cortex_emu_write32(machine, 0, 0);
    if (cortex_emu_read32(machine, 0) != 0x78563412u || cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_KIND))
        die("RP2350 ROM writes must neither mutate the ROM nor fault");
    cortex_emu_write32(machine, 0x4002a004u, 0x1000u);
    cortex_emu_write32(machine, 0x4003b004u, 0x100u);
    if (cortex_emu_read32(machine, 0x40028004u) != 0x101fu || cortex_emu_read32(machine, 0x40038004u) != 0x16u)
        die("RP2350 GPIO atomic aliases");
    if (cortex_emu_read32(machine, 0xd0000050u) != 2) die("RP2350 FIFO reset status");
    for (unsigned word = 0; word < 9; ++word) cortex_emu_write32(machine, 0xd0000054u, 0xfeed0000u + word);
    if (cortex_emu_read32(machine, 0xd0000050u) != 4) die("RP2350 FIFO full and overflow status");
    cortex_emu_write32(machine, 0xd0000050u, 4);
    if (cortex_emu_start_rp2350_core1(machine, 0x11)) die("RP2350 core 1 test entry");
    double before = cortex_emu_get_rp2350_time(machine);
    cortex_emu_step(machine);
    if (cortex_emu_get_rp2350_time(machine) != before || cortex_emu_get_rp2350_next_core(machine) != 1)
        die("RP2350 common time must wait for the other core");
    for (unsigned instruction = 0; instruction < 8; ++instruction) cortex_emu_step(machine);
    if (cortex_emu_get_rp2350_core_reg(machine, 0, 1) != 65 || cortex_emu_get_rp2350_core_reg(machine, 1, 1) != 0xfeed0000u ||
        cortex_emu_read32(machine, 0xd0000050u) != 2)
        die("RP2350 cores must have independent registers and a peer-visible FIFO");
    cortex_emu_read32(machine, 0xd0000060u);
    if (cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_KIND) != CORTEX_EMU_RP2350_STOP_READ ||
        cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_ADDRESS) != 0xd0000060u)
        die("RP2350 must report unimplemented SIO access");
    cortex_emu_destroy(machine);
}

static void test_rp2350_shared_flash_fetch(void) {
    static const uint8_t rom[0x8000] = {
        [0x10] = 0x00, [0x11] = 0x48, [0x12] = 0x00, [0x13] = 0x47, [0x14] = 0x09, [0x15] = 0x00, [0x16] = 0x00, [0x17] = 0x10};
    cortex_emu_t *emu = cortex_emu_create();
    if (!emu || cortex_emu_configure_rp2350(emu, 4u << 20) || cortex_emu_load_rp2350_rom(emu, rom, sizeof(rom)))
        die("RP2350 shared flash setup");
    cortex_emu_load_flash(emu, 0, 0x20001000u);
    cortex_emu_load_flash(emu, 4, 0x10000009u);
    cortex_emu_load_flash(emu, 8, 0xe7fe2263u);
    cortex_emu_reset(emu);
    if (cortex_emu_start_rp2350_core1(emu, 0x11)) die("RP2350 core 1 startup");
    cortex_emu_snapshot_t *snapshot = NULL;
    if (cortex_emu_snapshot_create(emu, &snapshot) != EMU_OK) die("RP2350 multicore snapshot");
    for (unsigned i = 0; i < 12; ++i) cortex_emu_step(emu);
    if (cortex_emu_get_rp2350_core_reg(emu, 1, 2) != 99) die("RP2350 core 1 must fetch shared flash");
    double elapsed = cortex_emu_get_rp2350_time(emu);
    if (cortex_emu_snapshot_restore(emu, snapshot) != EMU_OK) die("RP2350 multicore restore");
    for (unsigned i = 0; i < 12; ++i) cortex_emu_step(emu);
    if (cortex_emu_get_rp2350_core_reg(emu, 1, 2) != 99 || cortex_emu_get_rp2350_time(emu) != elapsed)
        die("RP2350 multicore snapshot replay");
    cortex_emu_reset(emu);
    if (cortex_emu_snapshot_restore(emu, snapshot) != EMU_INVALID) die("Reset must invalidate snapshots");
    cortex_emu_snapshot_destroy(snapshot);
    cortex_emu_destroy(emu);
}

typedef struct {
    uint32_t values[2], ticks, read_bias;
} profile_state_t;

static uint32_t profile_test_handler(cortex_emu_t *emu, void *context, uint32_t operation, uint32_t address, uint32_t width,
                                     uint32_t value) {
    profile_state_t *state = context;
    unsigned slot = address == 0x40004400u;
    (void)emu;
    (void)width;
    if (operation == CORTEX_EMU_CUSTOM_READ) return state->values[slot] + (slot ? 0u : state->read_bias);
    if (operation == CORTEX_EMU_CUSTOM_WRITE) state->values[slot] = value;
    if (operation == CORTEX_EMU_CUSTOM_RESET) {
        state->values[slot] = 0;
        if (!slot) state->ticks = 0;
    }
    if (operation == CORTEX_EMU_CUSTOM_TICK) state->ticks += value;
    return 0;
}

static void test_runtime_profiles(void) {
    const uint32_t primary = 0x40021000u, unrelated = 0x40004400u, disabled = 0x40012400u;
    const uint32_t unmapped = 0x40023000u, host = CORTEX_EMU_PROFILE_HOST;
    static const cortex_emu_profile_instance_t defaults[] = {
        {0x40021000u, 16, {2, 2, 2, 2, 6}},
        {0x40004400u, 16, {2, 2, 2, 0, 0}},
        {0x40012400u, 16, {2, 2, 2, 0, 0}},
    };
    static const cortex_emu_profile_instance_t overrides[] = {
        {0x40021000u, 16, {2, -1, -1, 0, 0}},
        {0x40012400u, 16, {0, 0, 0, 0, 0}},
    };
    const cortex_emu_profile_t family = {CORTEX_EMU_PROFILE_VERSION, 3, defaults};
    const cortex_emu_profile_t device = {CORTEX_EMU_PROFILE_VERSION, 2, overrides};
    profile_state_t states[2] = {{{0}, 0, 0}, {{0}, 0, 7}};
    cortex_emu_t *machines[2];
    for (unsigned index = 0; index < 2; ++index) {
        cortex_emu_t *machine = machines[index] = cortex_emu_create();
        if (!machine) die("runtime profile allocation");
        cortex_emu_configure(machine, index ? CORTEX_EMU_CORE_M0 : CORTEX_EMU_CORE_M3, 0x08000000u, 16384, 0x20000000u, 2048, 8000000);
        cortex_emu_load_flash(machine, 0, 0x20000800u);
        cortex_emu_load_flash(machine, 4, 0x08000009u);
        cortex_emu_load_flash(machine, 8, 0xe7fee7feu);
        if (cortex_emu_load_profile(machine, &family, index ? &device : NULL) ||
            cortex_emu_profile_set_callback(machine, profile_test_handler, &states[index]))
            die("runtime profile load");
        cortex_emu_reset(machine);
        if (cortex_emu_profile_binding(machine, primary, 4, CORTEX_EMU_CUSTOM_READ) != (int)host ||
            cortex_emu_read32(machine, primary) != states[index].read_bias ||
            cortex_emu_profile_binding(machine, unmapped, 4, CORTEX_EMU_CUSTOM_READ) != -1)
            die("runtime profile ownership");
        cortex_emu_write32(machine, unmapped, 99);
        cortex_emu_write32(machine, primary, 12 + index);
        cortex_emu_write32(machine, unrelated, 22 + index);
        cortex_emu_step(machine);
        if (cortex_emu_read32(machine, primary) != 12 + index + states[index].read_bias ||
            cortex_emu_read32(machine, unrelated) != 22 + index || cortex_emu_read32(machine, unmapped) ||
            (index ? states[index].ticks != 0 : states[index].ticks == 0))
            die("runtime profile operations");
    }
    cortex_emu_write32(machines[1], disabled, 99);
    if (cortex_emu_read32(machines[1], disabled) || cortex_emu_read32(machines[0], unrelated) != 22 ||
        cortex_emu_profile_binding(machines[1], disabled, 4, CORTEX_EMU_CUSTOM_READ) != 0 ||
        cortex_emu_profile_raise_irq(machines[0], primary) || cortex_emu_profile_raise_irq(machines[1], primary) != -1 ||
        !(cortex_emu_read32(machines[0], 0xe000e200u) & (1u << 5)))
        die("runtime profile disable, isolation or IRQ routing");
    cortex_emu_reset(machines[0]);
    if (cortex_emu_read32(machines[0], primary) || cortex_emu_read32(machines[1], primary) != 20) die("runtime profile reset isolation");
    for (unsigned index = 0; index < 2; ++index) cortex_emu_destroy(machines[index]);
}

static void test_rp2350_watchdog(void) {
    const uint32_t ctrl = 0x400d8000u, load = ctrl + 4, reason = ctrl + 8, scratch = ctrl + 12;
    const uint32_t wdsel = 0x40018008u, tick = 0x40108030u;
    const uint32_t enabled = 1u << 30, pause_mask = 7u << 24;
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_rp2350(machine, 4u << 20)) die("RP2350 watchdog configuration");
    cortex_emu_load_flash(machine, 0, 0x20001000u);
    cortex_emu_load_flash(machine, 4, 0x10000009u);
    cortex_emu_load_flash(machine, 8, 0x1044ec40u);
    cortex_emu_load_flash(machine, 12, 0xe7fee7feu);
    cortex_emu_reset(machine);
    if (cortex_emu_read32(machine, ctrl) != pause_mask || cortex_emu_read32(machine, reason)) die("RP2350 watchdog cold reset defaults");
    const uint32_t pad = 0x40038004u, gpio_status = 0x40028000u, gpio_in = 0xd0000004u;
    cortex_emu_set_rp2350_gpio_drive(machine, 1, 1);
    if (cortex_emu_read32(machine, gpio_in) & 1u) die("RP2350 isolated pad must not sample external drive");
    cortex_emu_write32(machine, pad, 0x44u);
    if (!(cortex_emu_read32(machine, gpio_in) & 1u) || cortex_emu_read32(machine, gpio_status) != (1u << 17))
        die("RP2350 external high must override pull-down without asserting output enable");
    cortex_emu_write32(machine, pad, 0x48u);
    cortex_emu_set_rp2350_gpio_drive(machine, 1, 0);
    if (cortex_emu_read32(machine, gpio_in) & 1u) die("RP2350 external low must override pull-up");
    cortex_emu_set_rp2350_gpio_drive(machine, 0, 0);
    if (!(cortex_emu_read32(machine, gpio_in) & 1u)) die("RP2350 released external drive must restore pull-up");
    cortex_emu_set_rp2350_gpio_drive(machine, 1, 1);
    for (unsigned word = 0; word < 8; ++word) cortex_emu_write32(machine, scratch + 4 * word, 0xfeed0000u + word);
    cortex_emu_write32(machine, wdsel, 0x01fffff3u);
    cortex_emu_write32(machine, 0x40028004u, 5);
    cortex_emu_write32(machine, 0xe000ed88u, 3);
    cortex_emu_set_reg(machine, 0, 1);
    cortex_emu_step(machine);
    if (!(cortex_emu_read32(machine, 0x40028000u) & (1u << 13))) die("RP2350 GPIO status must reflect active output enable");
    cortex_emu_write32(machine, tick + 4, 4);
    cortex_emu_write32(machine, load, 0xff000003u);
    cortex_emu_write32(machine, ctrl, enabled | pause_mask);
    cortex_emu_set_rp2350_run_control(machine, 1u);
    cortex_emu_run(machine, 16);
    if (cortex_emu_read32(machine, ctrl) != (enabled | pause_mask | 3u)) die("RP2350 watchdog tick disabled or LOAD mask");
    cortex_emu_write32(machine, tick, 1);
    if (cortex_emu_read32(machine, tick + 8) != 4) die("RP2350 watchdog tick divider starts at CYCLES");
    for (unsigned pause = 2; pause < 5; ++pause) {
        cortex_emu_set_rp2350_run_control(machine, 1u | (1u << pause));
        cortex_emu_run(machine, 16);
        if (cortex_emu_read32(machine, ctrl) != (enabled | pause_mask | 3u)) die("RP2350 watchdog debug/JTAG pause");
    }
    cortex_emu_set_rp2350_run_control(machine, 1u);
    cortex_emu_run(machine, 11);
    if (cortex_emu_read32(machine, tick + 8) != 1) die("RP2350 watchdog tick COUNT shows remaining reference cycles");
    if ((cortex_emu_read32(machine, ctrl) & 0xffffffu) != 1 || cortex_emu_read32(machine, reason))
        die("RP2350 watchdog must count one unit per tick");
    cortex_emu_run(machine, 1);
    if (cortex_emu_read32(machine, reason) != 1 || cortex_emu_read32(machine, ctrl) != pause_mask ||
        cortex_emu_read32(machine, 0xd0000030u) || (cortex_emu_read32(machine, 0x40028000u) & (1u << 13)))
        die("RP2350 watchdog timeout must reset GPIO and latch TIMER");
    cortex_emu_write32(machine, pad, 0x44u);
    if (!(cortex_emu_read32(machine, gpio_in) & 1u)) die("RP2350 watchdog reset must preserve external drive");
    for (unsigned word = 0; word < 8; ++word)
        if (cortex_emu_read32(machine, scratch + 4 * word) != 0xfeed0000u + word) die("RP2350 watchdog must retain scratch");
    cortex_emu_write32(machine, wdsel, 0x01fffff3u);
    cortex_emu_write32(machine, ctrl + 0x2000u, 1u << 31);
    if (cortex_emu_read32(machine, ctrl) & (1u << 31)) die("RP2350 watchdog TRIGGER must self-clear");
    cortex_emu_step(machine);
    if (cortex_emu_read32(machine, reason) != 2 || cortex_emu_read32(machine, scratch + 28) != 0xfeed0007u)
        die("RP2350 watchdog forced reset must latch FORCE and retain scratch");
    cortex_emu_reset(machine);
    if (cortex_emu_read32(machine, reason) || cortex_emu_read32(machine, scratch + 28))
        die("RP2350 cold reset must clear watchdog retention");
    cortex_emu_destroy(machine);
}

static void test_rp2350_pio_dma(void) {
    const uint32_t pio = 0x50200000u, dma = 0x50000000u, target = 0x20081ff8u;
    const uint32_t busy = 1u << 26;
    static const uint16_t program[] = {0x80a0, 0xa047, 0x4048, 0x0082, 0x0004};
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_rp2350(machine, 4u << 20)) die("RP2350 configuration");
    cortex_emu_load_flash(machine, 0, 0x20001000u);
    cortex_emu_load_flash(machine, 4, 0x10000009u);
    cortex_emu_load_flash(machine, 8, 0xe7fee7feu);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x40023000u, (1u << 11) | 4u);
    cortex_emu_write32(machine, pio + 0xd0u, 0x00050000u);
    for (unsigned index = 0; index < sizeof(program) / sizeof(*program); ++index)
        cortex_emu_write32(machine, pio + 0x48u + index * 4u, program[index]);
    cortex_emu_write32(machine, pio + 0x10u, 3);
    cortex_emu_write32(machine, dma, pio + 0x20u);
    cortex_emu_write32(machine, dma + 4u, target + 4u);
    cortex_emu_write32(machine, dma + 8u, 1);
    cortex_emu_write32(machine, dma + 0x10u, 0x83349u);
    for (unsigned channel = 1; channel <= 2; ++channel) {
        uint32_t base = dma + channel * 64u;
        cortex_emu_write32(machine, base, pio + 0x20u);
        cortex_emu_write32(machine, base + 4u, target);
        cortex_emu_write32(machine, base + 8u, 2);
        cortex_emu_write32(machine, base + 0x10u, 0x80049u | (channel << 13));
    }
    cortex_emu_write32(machine, dma + 0xc8u, 1);
    if (cortex_emu_read32(machine, dma + 12u) & busy) die("RP2350 DMA non-triggering control alias must not start a transfer");
    cortex_emu_write32(machine, dma + 0x450u, 0xdu);
    if (cortex_emu_read32(machine, dma + 0x450u) || !(cortex_emu_read32(machine, dma + 12u) & busy) ||
        !(cortex_emu_read32(machine, dma + 0x8cu) & busy) || (cortex_emu_read32(machine, dma + 0xccu) & busy))
        die("RP2350 DMA multi-trigger must start both selected enabled channels and ignore a disabled channel");
    cortex_emu_write32(machine, dma + 0x464u, 4);
    cortex_emu_snapshot_t *snapshot = NULL;
    if (cortex_emu_snapshot_create(machine, &snapshot) != EMU_OK) die("RP2350 active DMA snapshot");
    for (unsigned instruction = 0; instruction < 8; ++instruction) cortex_emu_step(machine);
    if (!(cortex_emu_read32(machine, dma + 12u) & busy) || (cortex_emu_read32(machine, dma + 0x8cu) & busy) ||
        cortex_emu_read32(machine, dma + 0x88u) != 2 || cortex_emu_read32(machine, target + 4u))
        die("RP2350 DMA must wait for a PIO RX request");
    cortex_emu_write32(machine, pio, 1);
    for (unsigned instruction = 0; instruction < 16; ++instruction) cortex_emu_step(machine);
    if (cortex_emu_snapshot_restore(machine, snapshot) != EMU_OK) die("RP2350 active DMA restore");
    for (unsigned instruction = 0; instruction < 8; ++instruction) cortex_emu_step(machine);
    cortex_emu_write32(machine, pio, 1);
    for (unsigned instruction = 0; instruction < 16; ++instruction) cortex_emu_step(machine);
    cortex_emu_snapshot_destroy(snapshot);
    if (cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_KIND) || cortex_emu_read32(machine, target + 4u) != 0x00010203u ||
        cortex_emu_read32(machine, dma + 4u) != target || cortex_emu_read32(machine, dma) != pio + 0x20u ||
        cortex_emu_read32(machine, dma + 8u) || (cortex_emu_read32(machine, dma + 12u) & busy) ||
        cortex_emu_read32(machine, dma + 0x400u) != 1 || !(cortex_emu_read32(machine, dma + 0x4cu) & busy) ||
        cortex_emu_read32(machine, dma + 0x48u) != 2 || cortex_emu_read32(machine, target))
        die("RP2350 PIO RX DMA must write the final SRAM word, wrap, and chain without reusing its DREQ");
    cortex_emu_write32(machine, dma + 0x400u, 2);
    if (cortex_emu_read32(machine, dma + 0x400u) != 1) die("RP2350 DMA must acknowledge only selected flags");
    cortex_emu_write32(machine, dma + 0x400u, 1);
    cortex_emu_write32(machine, dma + 0x464u, 2);
    if (cortex_emu_read32(machine, dma + 0x400u) || (cortex_emu_read32(machine, dma + 0x4cu) & busy))
        die("RP2350 DMA must clear acknowledged flags and abort the waiting channel");
    cortex_emu_write32(machine, dma + 4u, target + 8u);
    cortex_emu_write32(machine, dma + 0x450u, 1);
    cortex_emu_step(machine);
    if (cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_KIND)) die("RP2350 DMA must not access the destination before DREQ");
    cortex_emu_write32(machine, pio + 0xd8u, 0);
    cortex_emu_write32(machine, pio + 0x10u, 3);
    for (unsigned instruction = 0; instruction < 16; ++instruction) cortex_emu_step(machine);
    if (cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_KIND) != CORTEX_EMU_RP2350_STOP_WRITE ||
        cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_ADDRESS) != target + 8u ||
        cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_WIDTH) != 4u ||
        cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_VALUE) != 0x00010203u || cortex_emu_read32(machine, dma + 8u) != 1 ||
        (cortex_emu_read32(machine, pio + 0xcu) & 0xf0u) != 0x10u)
        die("RP2350 DMA must report the first invalid destination, without retiring the transfer");
    cortex_emu_destroy(machine);
}

static void test_rp2350_pio_pin_capture(void) {
    const uint32_t pio = 0x50200000u, dma = 0x50000000u, target = 0x20000000u;
    const uint32_t pads = 0x40038004u, pinctrl = pio + 0xdcu;
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_rp2350(machine, 4u << 20)) die("RP2350 configuration");
    cortex_emu_load_flash(machine, 0, 0x20001000u);
    cortex_emu_load_flash(machine, 4, 0x10000009u);
    cortex_emu_load_flash(machine, 8, 0xe7fee7feu);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x40023000u, (1u << 11) | 4u);
    cortex_emu_write32(machine, pads + 6u * 4u, 0x48u);
    cortex_emu_write32(machine, pads + 7u * 4u, 0x44u);
    cortex_emu_write32(machine, pio + 0x48u, 0x4002u);
    cortex_emu_write32(machine, pio + 0x4cu, 0x0001u);
    cortex_emu_write32(machine, pinctrl, 6u << 15);
    cortex_emu_write32(machine, pio + 0xd0u, (2u << 20) | (1u << 16));
    cortex_emu_write32(machine, dma, pio + 0x20u);
    cortex_emu_write32(machine, dma + 4u, target);
    cortex_emu_write32(machine, dma + 8u, 2);
    cortex_emu_write32(machine, dma + 12u, 0x80049u);
    cortex_emu_write32(machine, pio, 1);
    for (unsigned instruction = 0; instruction < 8; ++instruction) cortex_emu_step(machine);
    if (cortex_emu_read32(machine, target) != 1 || cortex_emu_read32(machine, dma + 8u) != 1)
        die("RP2350 PIO IN PINS must sample pulled-high GPIO6 as bit zero");
    cortex_emu_write32(machine, pads + 6u * 4u, 0x44u);
    cortex_emu_write32(machine, pads + 7u * 4u, 0x48u);
    cortex_emu_write32(machine, pio + 0xd8u, 0);
    for (unsigned instruction = 0; instruction < 8; ++instruction) cortex_emu_step(machine);
    if (cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_KIND) || cortex_emu_read32(machine, target + 4u) != 2 ||
        cortex_emu_read32(machine, dma + 0x400u) != 1)
        die("RP2350 PIO IN PINS must sample pulled-high GPIO7 as bit one in the next DMA word");
    cortex_emu_destroy(machine);
}

static void test_f103_input_capture_counter_wrap(void) {
    const uint32_t tim3 = 0x40000400u;
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine) die("STM32 configuration");
    cortex_emu_configure(machine, CORTEX_EMU_CORE_M3, 0x08000000u, 65536u, 0x20000000u, 20480u, 8000000u);
    if (cortex_emu_set_device(machine, CORTEX_EMU_DEVICE_STM32F103) || cortex_emu_load_device_profile(machine))
        die("STM32F103 timer profile");
    cortex_emu_load_flash(machine, 0, 0x20005000u);
    cortex_emu_load_flash(machine, 4, 0x08000009u);
    cortex_emu_load_flash(machine, 8, 0xe7fee7feu);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x4002101cu, 2);
    cortex_emu_write32(machine, tim3 + 24, 0x100);
    cortex_emu_write32(machine, tim3 + 32, 0x10);
    cortex_emu_write32(machine, tim3 + 36, 0xfffe);
    cortex_emu_write32(machine, tim3, 1);
    cortex_emu_run(machine, 16);
    const uint32_t count = cortex_emu_read32(machine, tim3 + 36);
    if (count >= 0xfffe || (cortex_emu_read32(machine, tim3 + 16) & 4)) die("TIM3 input capture must not fire on wrap");
    cortex_emu_set_gpio_input(machine, 0, 1u << 7);
    if (!(cortex_emu_read32(machine, tim3 + 16) & 4) || cortex_emu_read32(machine, tim3 + 56) != count)
        die("TIM3 input capture must latch CNT on PA7 rising edge");
    if (cortex_emu_read32(machine, tim3 + 16) & 4) die("TIM3 CCR2 read must clear CC2IF in input mode");
    cortex_emu_destroy(machine);
}

static void test_rp2350_pio_set_pindirs(void) {
    const uint32_t pio = 0x50300000u, gpio16 = 0x40028080u, gpio17 = gpio16 + 8u;
    const uint32_t oe = 1u << 13, input = 1u << 17;
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_rp2350(machine, 4u << 20)) die("RP2350 configuration");
    cortex_emu_write32(machine, 0x40038044u, 0x48u);
    cortex_emu_write32(machine, pio + 0x168u, 16);
    cortex_emu_write32(machine, pio + 0xdcu, 2u << 26);
    cortex_emu_write32(machine, pio + 0xd8u, 0xe081u);
    cortex_emu_write32(machine, gpio16 + 4u, 6);
    if ((cortex_emu_read32(machine, gpio16) & (oe | input)) != input)
        die("RP2350 PIO pin direction must only appear on the selected block");
    cortex_emu_write32(machine, gpio16 + 4u, 7);
    cortex_emu_write32(machine, gpio17 + 4u, 7);
    if ((cortex_emu_read32(machine, gpio16) & (oe | input)) != oe || (cortex_emu_read32(machine, gpio17) & oe))
        die("RP2350 SET PINDIRS must map the immediate bits");
    cortex_emu_write32(machine, pio + 0xd8u, 0xe082u);
    if ((cortex_emu_read32(machine, gpio16) & (oe | input)) != input || !(cortex_emu_read32(machine, gpio17) & oe) ||
        cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_KIND))
        die("RP2350 SET PINDIRS must clear the previous direction bit");
    cortex_emu_destroy(machine);
}

static void test_rp2350_pio_clocked_output(void) {
    const uint32_t pio = 0x50200000u;
    const uint32_t program[] = {0xa52bu, 0xa0c1u, 0x8000u, 0x80a0u, 0xa0c5u, 0x8000u, 0x6001u, 0xe081u, 0xe080u, 0x0009u};
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_rp2350(machine, 4u << 20)) die("RP2350 configuration");
    cortex_emu_load_flash(machine, 0, 0x20001000u);
    cortex_emu_load_flash(machine, 4, 0x10000009u);
    cortex_emu_load_flash(machine, 8, 0xe7fee7feu);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x40023000u, 1u << 11);
    cortex_emu_write32(machine, pio + 0xccu, 0x0001f010u);
    cortex_emu_write32(machine, pio + 0xdcu, (1u << 26) | (1u << 20));
    for (unsigned index = 0; index < sizeof(program) / sizeof(program[0]); ++index)
        cortex_emu_write32(machine, pio + 0x48u + index * 4u, program[index]);
    cortex_emu_write32(machine, pio + 0x10u, 1);
    cortex_emu_write32(machine, pio, 1);
    for (unsigned step = 0; step < 2; ++step) cortex_emu_step(machine);
    if (!(cortex_emu_read32(machine, pio + 4u) & 0x100u)) die("RP2350 PIO delay must defer FIFO publication");
    for (unsigned step = 0; step < 14; ++step) cortex_emu_step(machine);
    if (cortex_emu_read32(machine, pio + 0x20u) != UINT32_MAX || cortex_emu_read32(machine, pio + 0x20u) != UINT32_MAX ||
        !(cortex_emu_read32(machine, pio + 4u) & 0x100u) || cortex_emu_read32(machine, pio + 0x3cu) != 1 ||
        cortex_emu_read32(machine, pio + 0x40u))
        die("RP2350 PIO clocked output and CPU FIFO readback");
    cortex_emu_destroy(machine);
}

static void test_rp2350_pio_gpio_wait_and_output(void) {
    const uint32_t pio = 0x50200000u, dma = 0x50000000u, source = 0x20000000u;
    const uint32_t program[] = {0x2087u, 0x80a0u, 0x6082u, 0x6022u, 0xa0c1u, 0x8020u, 0x2007u, 0xa0e3u, 0x6082u, 0x0009u};
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_rp2350(machine, 4u << 20)) die("RP2350 configuration");
    cortex_emu_load_flash(machine, 0, 0x20001000u);
    cortex_emu_load_flash(machine, 4, 0x10000009u);
    cortex_emu_load_flash(machine, 8, 0xe7fee7feu);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x40023000u, (1u << 11) | 4u);
    cortex_emu_write32(machine, 0x40038020u, 0x40u);
    cortex_emu_write32(machine, pio + 0xd0u, 1u << 19);
    cortex_emu_write32(machine, pio + 0xdcu, (2u << 20) | (2u << 26));
    cortex_emu_write32(machine, pio + 0xd8u, 0xe002u);
    if (cortex_emu_read32(machine, pio + 0x3cu) != 2) die("RP2350 forced SET PINS");
    for (unsigned index = 0; index < sizeof(program) / sizeof(program[0]); ++index)
        cortex_emu_write32(machine, pio + 0x48u + index * 4u, program[index]);
    cortex_emu_set_rp2350_gpio_drive(machine, 1u << 7, 0);
    cortex_emu_write32(machine, source, 13);
    cortex_emu_write32(machine, dma, source);
    cortex_emu_write32(machine, dma + 4u, pio + 0x10u);
    cortex_emu_write32(machine, dma + 8u, 5);
    cortex_emu_write32(machine, dma + 12u, 0x19u);
    cortex_emu_write32(machine, pio, 1);
    for (unsigned step = 0; step < 12; ++step) cortex_emu_step(machine);
    if (!(cortex_emu_read32(machine, pio + 4u) & 0x100u) || cortex_emu_read32(machine, pio + 0x40u) ||
        cortex_emu_read32(machine, dma + 8u) != 1 || cortex_emu_read32(machine, dma) != source + 16u)
        die("RP2350 WAIT GPIO must stall at the opposite pad level");
    cortex_emu_set_rp2350_gpio_drive(machine, 1u << 7, 1u << 7);
    for (unsigned step = 0; step < 12; ++step) cortex_emu_step(machine);
    if (cortex_emu_read32(machine, pio + 0x40u) != 1 || cortex_emu_read32(machine, pio + 0x20u) != 3 ||
        cortex_emu_read32(machine, dma + 8u) || cortex_emu_read32(machine, dma) != source + 20u)
        die("RP2350 OUT PINDIRS, OUT X and blocking PUSH");
    cortex_emu_set_rp2350_gpio_drive(machine, 1u << 7, 0);
    for (unsigned step = 0; step < 12; ++step) cortex_emu_step(machine);
    if (cortex_emu_read32(machine, pio + 0x40u) || cortex_emu_get_rp2350_stop(machine, CORTEX_EMU_RP2350_STOP_KIND))
        die("RP2350 MOV OSR and OUT PINDIRS release");
    cortex_emu_destroy(machine);
}

static void test_rp2350_pio_neighbor_control(void) {
    const uint32_t first = 0x50200000u, middle = 0x50300000u, last = 0x50400000u;
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_rp2350(machine, 4u << 20)) die("RP2350 configuration");
    cortex_emu_write32(machine, first + 0x2000u, 0x05240101u);
    if (cortex_emu_read32(machine, first) != 1 || cortex_emu_read32(machine, middle) != 2 || cortex_emu_read32(machine, last) != 4)
        die("RP2350 PIO neighbor enable must wrap the block order");
    cortex_emu_write32(machine, first + 0x2000u, 0x03040000u);
    if (cortex_emu_read32(machine, first) != 1 || cortex_emu_read32(machine, middle) != 2 || cortex_emu_read32(machine, last) != 0)
        die("RP2350 PIO neighbor disable must take precedence");
    cortex_emu_destroy(machine);
}

static void test_rp2350_timer_alarm(void) {
    const uint32_t timer = 0x400b0000u, pending = 0xe000e200u;
    cortex_emu_t *machine = cortex_emu_create();
    if (!machine || cortex_emu_configure_rp2350(machine, 4u << 20)) die("RP2350 configuration");
    cortex_emu_load_flash(machine, 0, 0x20001000u);
    cortex_emu_load_flash(machine, 4, 0x10000009u);
    cortex_emu_load_flash(machine, 8, 0xe7fee7feu);
    cortex_emu_reset(machine);
    cortex_emu_write32(machine, 0x40023000u, 1u << 23);
    cortex_emu_write32(machine, 0x4010801cu, 1);
    cortex_emu_write32(machine, 0x40108018u, 1);
    cortex_emu_write32(machine, timer + 0x14u, 2);
    cortex_emu_write32(machine, timer + 0x40u, 2);
    if (cortex_emu_read32(machine, timer + 0x20u) != 2) die("RP2350 alarm must arm on write");
    for (unsigned step = 0; step < 512; ++step) cortex_emu_step(machine);
    if (cortex_emu_read32(machine, timer + 0x20u) || cortex_emu_read32(machine, timer + 0x3cu) != 2 ||
        cortex_emu_read32(machine, timer + 0x48u) != 2 || !(cortex_emu_read32(machine, pending) & 2))
        die("RP2350 alarm must disarm and raise its interrupt at compare");
    cortex_emu_write32(machine, timer + 0x3cu, 2);
    if (cortex_emu_read32(machine, timer + 0x48u)) die("RP2350 alarm raw IRQ must clear on write-one");
    cortex_emu_destroy(machine);
}

static void test_stm32c0_uart_fifo(void) {
    cortex_emu_t *emu = cortex_emu_create();
    if (!emu) die("STM32C0 UART FIFO allocation");
    cortex_emu_configure(emu, CORTEX_EMU_CORE_M0PLUS, 0x08000000u, 32768u, 0x20000000u, 6144u, 48000000u);
    if (cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_STM32C0)) die("STM32C0 UART device select");
    cortex_emu_load_flash(emu, 0x00u, 0x20001800u);
    cortex_emu_load_flash(emu, 0x04u, 0x08000009u);
    cortex_emu_load_flash(emu, 0x08u, 0xE7FEE7FEu);
    cortex_emu_reset(emu);

    const uint32_t uart = 0x40013800u;
    const uint32_t ispr = 0xE000E200u;
    const uint32_t icpr = 0xE000E280u;
    const uint32_t irq27 = 1u << 27;

    /* Enable USART1 clock, set BRR = 104, enable FIFO + UE + RE + TE */
    cortex_emu_write32(emu, 0x40021040u, 1u << 14);
    cortex_emu_write32(emu, uart + 0x0Cu, 104u);
    cortex_emu_write32(emu, uart + 0x00u, 0x2000000Du); /* FIFOEN | TE | RE | UE */

    /* 1. Error-interrupt gating + fault injection API */
    /* PE (bit 0) must NOT pend on CR3.EIE alone, MUST pend on CR1.PEIE (bit 8) */
    cortex_emu_write32(emu, uart + 0x08u, 1u); /* CR3.EIE = 1 */
    cortex_emu_write32(emu, icpr, irq27);
    cortex_emu_uart_inject_error(emu, 0u, 0x01u); /* PE */
    if (!(cortex_emu_read32(emu, uart + 0x1Cu) & 0x01u)) die("UART inject PE did not set ISR.PE");
    if (cortex_emu_read32(emu, ispr) & irq27) die("UART PE must not pend IRQ on CR3.EIE alone");
    cortex_emu_write32(emu, uart + 0x00u, 0x2000010Du); /* + CR1.PEIE (bit 8) */
    if (!(cortex_emu_read32(emu, ispr) & irq27)) die("UART PE must pend IRQ when CR1.PEIE is set");
    cortex_emu_write32(emu, uart + 0x20u, 0x01u); /* ICR.PECF */
    cortex_emu_write32(emu, uart + 0x00u, 0x2000000Du);
    cortex_emu_write32(emu, icpr, irq27);

    /* FE (bit 1) and NE (bit 2) pend on CR3.EIE */
    cortex_emu_write32(emu, uart + 0x08u, 0u);    /* CR3.EIE = 0 */
    cortex_emu_uart_inject_error(emu, 0u, 0x06u); /* FE | NE */
    if ((cortex_emu_read32(emu, uart + 0x1Cu) & 0x06u) != 0x06u) die("UART inject FE|NE failed");
    if (cortex_emu_read32(emu, ispr) & irq27) die("UART FE|NE must not pend when CR3.EIE=0");
    cortex_emu_write32(emu, uart + 0x08u, 1u); /* CR3.EIE = 1 */
    if (!(cortex_emu_read32(emu, ispr) & irq27)) die("UART FE|NE must pend when CR3.EIE=1");
    cortex_emu_write32(emu, uart + 0x20u, 0x06u);
    cortex_emu_write32(emu, uart + 0x08u, 0u);
    cortex_emu_write32(emu, icpr, irq27);

    /* ORE (bit 3) pends on CR1.RXNEIE (bit 5) or CR3.RXFTIE (bit 28) even when CR3.EIE=0 */
    cortex_emu_uart_inject_error(emu, 0u, 0x08u); /* ORE */
    if (cortex_emu_read32(emu, ispr) & irq27) die("UART ORE must not pend with all IEs disabled");
    cortex_emu_write32(emu, uart + 0x00u, 0x2000002Du); /* + CR1.RXNEIE */
    if (!(cortex_emu_read32(emu, ispr) & irq27)) die("UART ORE must pend when CR1.RXNEIE is set");
    cortex_emu_write32(emu, uart + 0x00u, 0x2000000Du);
    cortex_emu_write32(emu, icpr, irq27);
    /* Disable UE to update CR3.RXFTIE (bit 28 is protected while UE=1), then re-enable UE */
    cortex_emu_write32(emu, uart + 0x00u, 0x2000000Cu);
    cortex_emu_write32(emu, uart + 0x08u, 0x10000000u); /* CR3.RXFTIE = 1, EIE = 0 */
    cortex_emu_write32(emu, uart + 0x00u, 0x2000000Du);
    cortex_emu_write32(emu, icpr, irq27);
    cortex_emu_uart_inject_error(emu, 0u, 0x08u);
    if (!(cortex_emu_read32(emu, ispr) & irq27)) die("UART ORE must pend when CR3.RXFTIE is set");
    cortex_emu_write32(emu, uart + 0x20u, 0x08u);
    cortex_emu_write32(emu, uart + 0x00u, 0x2000000Cu);
    cortex_emu_write32(emu, uart + 0x08u, 0u);
    cortex_emu_write32(emu, uart + 0x00u, 0x2000000Du);
    cortex_emu_write32(emu, icpr, irq27);

    /* RTOF (bit 11) pends on CR1.RTOIE (bit 26) */
    cortex_emu_uart_inject_error(emu, 0u, 0x800u); /* RTOF */
    if (!(cortex_emu_read32(emu, uart + 0x1Cu) & 0x800u)) die("UART inject RTOF failed");
    if (cortex_emu_read32(emu, ispr) & irq27) die("UART RTOF must not pend when CR1.RTOIE=0");
    cortex_emu_write32(emu, uart + 0x00u, 0x2400000Du); /* + CR1.RTOIE */
    if (!(cortex_emu_read32(emu, ispr) & irq27)) die("UART RTOF must pend when CR1.RTOIE=1");
    cortex_emu_write32(emu, uart + 0x20u, 0x800u);
    cortex_emu_write32(emu, uart + 0x00u, 0x2000000Du);
    cortex_emu_write32(emu, icpr, irq27);

    /* Inject mask ignores non-error bits and honors CR3.OVRDIS (bit 12) */
    cortex_emu_write32(emu, uart + 0x08u, 0x1000u); /* CR3.OVRDIS = 1 */
    cortex_emu_uart_inject_error(emu, 0u, 0xFFFFFFFFu);
    uint32_t isr_after_ovrdis = cortex_emu_read32(emu, uart + 0x1Cu);
    if ((isr_after_ovrdis & 0x80Fu) != 0x807u) die("UART inject must mask to PE|FE|NE|ORE|RTOF and honor OVRDIS");
    if (isr_after_ovrdis & 0x00020010u) die("UART inject must not set IDLE or CMF");
    cortex_emu_write32(emu, uart + 0x08u, 0u);

    /* 2. USART_ICR write masking preserves read-only status bits */
    cortex_emu_uart_receive(emu, 0u, 0x41u);
    cortex_emu_write32(emu, uart + 0x20u, 0xFFFFFFFFu);
    uint32_t isr_after_icr = cortex_emu_read32(emu, uart + 0x1Cu);
    if (isr_after_icr & 0x00123B5Fu) die("UART ICR 0xFFFFFFFF must clear clearable flags");
    if ((isr_after_icr & 0x00E000A0u) != 0x00E000A0u) die("UART ICR 0xFFFFFFFF must preserve RXFNE|TXFNF|TEACK|REACK|TXFE");
    if (cortex_emu_read32(emu, uart + 0x24u) != 0x41u) die("UART RDR byte mismatch");

    /* 3. USART_ISR.IDLE (bit 4) + CR1.IDLEIE + ICR.IDLECF */
    cortex_emu_write32(emu, uart + 0x00u, 0x2000001Du); /* + CR1.IDLEIE */
    cortex_emu_write32(emu, uart + 0x20u, 0x10u);
    cortex_emu_write32(emu, icpr, irq27);
    cortex_emu_uart_receive(emu, 0u, 0x55u);
    emu_uart_tick(emu, 500u);
    if (cortex_emu_read32(emu, uart + 0x1Cu) & 0x10u) die("UART IDLE fired before 10 bit periods");
    /* Receiving another byte reloads the idle timer */
    cortex_emu_uart_receive(emu, 0u, 0x56u);
    emu_uart_tick(emu, 900u);
    if (cortex_emu_read32(emu, uart + 0x1Cu) & 0x10u) die("UART IDLE did not reload on second RX byte");
    emu_uart_tick(emu, 140u); /* 900 + 140 = 1040 = 10 * BRR(104) */
    if (!(cortex_emu_read32(emu, uart + 0x1Cu) & 0x10u)) die("UART IDLE did not set after 10 bit periods");
    if (!(cortex_emu_read32(emu, ispr) & irq27)) die("UART IDLE did not pend IRQ when IDLEIE=1");
    cortex_emu_write32(emu, uart + 0x20u, 0x10u); /* ICR.IDLECF */
    cortex_emu_write32(emu, icpr, irq27);
    emu_uart_tick(emu, 2000u);
    if (cortex_emu_read32(emu, uart + 0x1Cu) & 0x10u) die("UART IDLE must not re-fire without new RX byte");
    (void)cortex_emu_read32(emu, uart + 0x24u);
    (void)cortex_emu_read32(emu, uart + 0x24u);
    cortex_emu_write32(emu, uart + 0x00u, 0x2000000Du);

    /* 4. CR2.ADD / ISR.CMF (bit 17) + CR1.CMIE (bit 14) + ICR.CMCF */
    cortex_emu_write32(emu, uart + 0x04u, 0x7Eu << 24); /* CR2.ADD = 0x7E */
    cortex_emu_write32(emu, uart + 0x00u, 0x2000400Du); /* + CR1.CMIE */
    cortex_emu_write32(emu, uart + 0x20u, 1u << 17);
    cortex_emu_write32(emu, icpr, irq27);
    cortex_emu_uart_receive(emu, 0u, 0x33u);
    if (cortex_emu_read32(emu, uart + 0x1Cu) & (1u << 17)) die("UART CMF set on non-matching byte");
    if (cortex_emu_read32(emu, ispr) & irq27) die("UART CMF IRQ pended on non-matching byte");
    cortex_emu_uart_receive(emu, 0u, 0x7Eu);
    if (!(cortex_emu_read32(emu, uart + 0x1Cu) & (1u << 17))) die("UART CMF not set on matching ADD byte");
    if (!(cortex_emu_read32(emu, ispr) & irq27)) die("UART CMF did not pend IRQ when CMIE=1");
    cortex_emu_write32(emu, uart + 0x20u, 1u << 17);
    if (cortex_emu_read32(emu, uart + 0x1Cu) & (1u << 17)) die("UART ICR.CMCF did not clear CMF");

    /* 5. Mid-shift TX abort on reset */
    if (cortex_emu_uart_tx_aborted_on_reset(emu, 0u) != 0u) die("UART tx_aborted_on_reset not initially 0");
    cortex_emu_write32(emu, uart + 0x28u, 0xAAu);
    emu_uart_tick(emu, 100u); /* shift started, 940 cycles remaining */
    cortex_emu_reset(emu);
    if (cortex_emu_uart_tx_aborted_on_reset(emu, 0u) != 1u) die("UART mid-shift TX abort on reset not counted");
    cortex_emu_reset(emu);
    if (cortex_emu_uart_tx_aborted_on_reset(emu, 0u) != 1u) die("UART idle reset must not increment tx_aborted_on_reset");

    cortex_emu_destroy(emu);
}

static void test_stm32f103_timer_bus_timing(void) {
    cortex_emu_t *emu = cortex_emu_create();
    if (!emu) die("STM32F103 timer bus allocation");
    cortex_emu_configure(emu, CORTEX_EMU_CORE_M3, 0x08000000u, 65536u, 0x20000000u, 20480u, 8000000u);
    if (cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_STM32F103) != 0) die("STM32F103 timer bus device select");
    cortex_emu_load_flash(emu, 0, 0x20005000u);
    cortex_emu_load_flash(emu, 4, 0x20000801u);

    /* LDR r1,[r0]; STR r2,[r0], from SRAM. Give APB1 and APB2 different dividers. */
    cortex_emu_reset(emu);
    cortex_emu_write32(emu, 0x20000800u, 0x60026801u);
    cortex_emu_write32(emu, 0x40021004u, (4u << 8) | (5u << 11));
    cortex_emu_write32(emu, 0x40021018u, 1u << 11);
    cortex_emu_write32(emu, 0x4002101cu, 1u);
    cortex_emu_set_reg(emu, 2, 63u);

    cortex_emu_set_reg(emu, 0, 0x40000028u);
    if (cortex_emu_step(emu) != 6u || cortex_emu_step(emu) != 5u || cortex_emu_read32(emu, 0x40000028u) != 63u)
        die("STM32F103 APB1 TIM2 word timing at divide-by-two");
    cortex_emu_set_reg(emu, 15, 0x20000800u);
    cortex_emu_set_reg(emu, 0, 0x40012c28u);
    if (cortex_emu_step(emu) != 10u || cortex_emu_step(emu) != 9u || cortex_emu_read32(emu, 0x40012c28u) != 63u)
        die("STM32F103 APB2 TIM1 word timing at divide-by-four");
    cortex_emu_set_reg(emu, 15, 0x20000800u);
    cortex_emu_set_reg(emu, 0, 0x20000880u);
    if (cortex_emu_step(emu) != 2u || cortex_emu_step(emu) != 2u) die("STM32F103 timer bus penalty must not affect SRAM");
    cortex_emu_destroy(emu);
}

static void test_stm32f103_sram_frontend_and_irq(void) {
    const uint32_t vtor = 0x20000400u;
    const uint32_t entry = 0x20000800u;
    const uint32_t top = 0x20005000u;
    cortex_emu_t *emu = cortex_emu_create();
    if (!emu) die("STM32F103 timing allocation");
    cortex_emu_configure(emu, CORTEX_EMU_CORE_M3, 0x08000000u, 65536u, 0x20000000u, 20480u, 64000000u);
    if (cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_STM32F103) != 0) die("STM32F103 timing device select");
    cortex_emu_load_flash(emu, 0, top);
    cortex_emu_load_flash(emu, 4, entry | 1u);
    cortex_emu_reset(emu);
    cortex_emu_write32(emu, entry, 0x8000f3afu);     /* NOP.W */
    cortex_emu_write32(emu, entry + 4, 0xbf00e000u); /* B over NOP */
    if (cortex_emu_step(emu) != 2u || cortex_emu_step(emu) != 4u || cortex_emu_get_reg(emu, 15) != entry + 8)
        die("STM32F103 SRAM instruction fetch and taken branch");

    cortex_emu_write32(emu, vtor + 22 * 4, (entry + 0x20) | 1u);
    cortex_emu_write32(emu, vtor + 23 * 4, (entry + 0x40) | 1u);
    cortex_emu_write32(emu, entry + 0x20, 0xbf004770u); /* BX LR */
    cortex_emu_write32(emu, entry + 0x40, 0xbf004770u);
    cortex_emu_write32(emu, 0xe000ed08u, vtor);
    cortex_emu_write32(emu, 0xe000e100u, 0xc0);
    cortex_emu_write32(emu, 0xe000e200u, 0xc0);
    if (cortex_emu_step(emu) != 18u || cortex_emu_get_active_exception(emu) != 22 || cortex_emu_get_reg(emu, 13) != top - 32)
        die("STM32F103 SRAM exception entry and stacked frame");
    if (cortex_emu_step(emu) != 13u || cortex_emu_get_active_exception(emu) != 23 || cortex_emu_get_reg(emu, 13) != top - 32)
        die("STM32F103 SRAM tail chain reuses the stacked frame");
    if (cortex_emu_step(emu) != 12u || cortex_emu_get_active_exception(emu) != 0 || cortex_emu_get_reg(emu, 13) != top ||
        cortex_emu_get_reg(emu, 15) != entry + 8)
        die("STM32F103 SRAM exception return");
    cortex_emu_destroy(emu);
}

static void test_stm32f103_flash_prefetch_snapshot(void) {
    cortex_emu_t *emu = cortex_emu_create();
    if (!emu) die("STM32F103 prefetch allocation");
    cortex_emu_configure(emu, CORTEX_EMU_CORE_M3, 0x08000000u, 65536u, 0x20000000u, 20480u, 64000000u);
    if (cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_STM32F103) != 0) die("STM32F103 prefetch device select");
    cortex_emu_load_flash(emu, 0, 0x20005000u);
    cortex_emu_load_flash(emu, 4, 0x08000009u);
    for (uint32_t offset = 8; offset < 56; offset += 4) {
        cortex_emu_load_flash(emu, offset, 0x8000f3afu); /* NOP.W */
    }
    cortex_emu_reset(emu);
    cortex_emu_write32(emu, 0x40022000u, 0x12u);
    const unsigned draws[] = {3, 1, 2, 1, 2, 1, 2, 1, 3, 1, 2, 1};
    for (unsigned i = 0; i < 6; i++)
        if (cortex_emu_step(emu) != draws[i]) die("STM32F103 initial Flash prefetch timing");
    cortex_emu_snapshot_t *snapshot = NULL;
    if (cortex_emu_snapshot_create(emu, &snapshot) != EMU_OK) die("STM32F103 Flash prefetch snapshot");
    for (int pass = 0; pass < 2; pass++) {
        for (unsigned i = 6; i < sizeof(draws) / sizeof(draws[0]); i++)
            if (cortex_emu_step(emu) != draws[i]) die("STM32F103 Flash prefetch timing across consecutive line fills");
        if (pass == 0 && cortex_emu_snapshot_restore(emu, snapshot) != EMU_OK) die("STM32F103 Flash prefetch snapshot restore");
    }
    cortex_emu_snapshot_destroy(snapshot);
    cortex_emu_destroy(emu);
}

static void test_stm32c0_buffered_apb_writes(void) {
    cortex_emu_t *emu = cortex_emu_create();
    if (!emu) die("STM32C0 APB write test allocation");
    cortex_emu_configure(emu, CORTEX_EMU_CORE_M0PLUS, 0x08000000u, 32768u, 0x20000000u, 6144u, 12000000u);
    if (cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_STM32C0) != 0) die("STM32C0 APB write device select");
    cortex_emu_load_flash(emu, 0x00u, 0x20001800u);
    cortex_emu_load_flash(emu, 0x04u, 0x08000009u);
    /* STR R1,[R0]; STR R1,[R0]; STR R1,[R0]; LDR R2,[R0]; B . */
    cortex_emu_load_flash(emu, 0x08u, 0x60016001u);
    cortex_emu_load_flash(emu, 0x0Cu, 0x68026001u);
    cortex_emu_load_flash(emu, 0x10u, 0xE7FEE7FEu);

    const uint32_t ppre_bits[4] = {0u, 4u, 5u, 6u};
    const uint32_t expected_second[4] = {3u, 5u, 9u, 17u};
    const uint32_t expected_third[4] = {2u, 4u, 8u, 16u};
    const uint32_t expected_read[4] = {5u, 7u, 17u, 37u};

    for (uint32_t i = 0; i < 4u; i++) {
        cortex_emu_reset(emu);
        cortex_emu_write32(emu, 0x4002103Cu, 2u); /* TIM3EN */
        cortex_emu_write32(emu, 0x40021008u, ppre_bits[i] << 12);
        cortex_emu_set_reg(emu, 0, 0x4000043Cu); /* TIM3->CCR3 */
        cortex_emu_set_reg(emu, 1, 2u);
        uint32_t c1 = cortex_emu_step(emu);
        uint32_t c2 = cortex_emu_step(emu);
        uint32_t c3 = cortex_emu_step(emu);
        uint32_t c4 = cortex_emu_step(emu);
        if (c1 != 2u) die("STM32C0 isolated APB write must be posted in 2 cycles");
        if (c2 != expected_second[i]) die("STM32C0 second back-to-back APB write stall mismatch");
        if (c3 != expected_third[i]) die("STM32C0 third back-to-back APB write steady-state mismatch");
        if (c4 != expected_read[i]) die("STM32C0 APB read after posted write drain mismatch");
    }
    cortex_emu_destroy(emu);
}

static void test_stm32c0_ioport_and_dma_contention(void) {
    cortex_emu_t *emu = cortex_emu_create();
    if (!emu) die("STM32C0 contention test allocation");
    cortex_emu_configure(emu, CORTEX_EMU_CORE_M0PLUS, 0x08000000u, 32768u, 0x20000000u, 6144u, 12000000u);
    if (cortex_emu_set_device(emu, CORTEX_EMU_DEVICE_STM32C0) != 0) die("STM32C0 contention device select");
    cortex_emu_load_flash(emu, 0x00u, 0x20001800u);
    cortex_emu_load_flash(emu, 0x04u, 0x08000009u);
    /* 8x LDR R2,[R0] followed by B . */
    cortex_emu_load_flash(emu, 0x08u, 0x68026802u);
    cortex_emu_load_flash(emu, 0x0Cu, 0x68026802u);
    cortex_emu_load_flash(emu, 0x10u, 0x68026802u);
    cortex_emu_load_flash(emu, 0x14u, 0x68026802u);
    cortex_emu_load_flash(emu, 0x18u, 0xE7FEE7FEu);

    /* 1. Single-cycle GPIO IOPORT read (0x50000010) */
    cortex_emu_reset(emu);
    cortex_emu_write32(emu, 0x40021034u, 1u); /* GPIOAEN */
    cortex_emu_set_reg(emu, 0, 0x50000010u);
    uint64_t t0 = cortex_emu_get_total_cycles(emu);
    for (int i = 0; i < 8; i++) cortex_emu_step(emu);
    if (cortex_emu_get_total_cycles(emu) - t0 != 8u) die("STM32C0 GPIO IOPORT LDR must take 1 cycle");

    /* 2. DMA SRAM->SRAM stalls CPU SRAM LDR but not CPU APB LDR */
    cortex_emu_reset(emu);
    cortex_emu_write32(emu, 0x40021038u, 1u); /* DMA1EN */
    cortex_emu_write32(emu, 0x4002103Cu, 2u); /* TIM3EN */
    cortex_emu_write32(emu, 0x4002000Cu, 1024u);
    cortex_emu_write32(emu, 0x40020010u, 0x20000200u);
    cortex_emu_write32(emu, 0x40020014u, 0x20000300u);
    cortex_emu_write32(emu, 0x40020008u, 0x4A01u);
    cortex_emu_set_reg(emu, 0, 0x20000100u);
    t0 = cortex_emu_get_total_cycles(emu);
    for (int i = 0; i < 8; i++) cortex_emu_step(emu);
    uint64_t sram_dma_cycles = cortex_emu_get_total_cycles(emu) - t0;
    if (sram_dma_cycles <= 16u) die("STM32C0 DMA SRAM->SRAM must contend with CPU SRAM LDR");

    /* 3. DMA APB->SRAM stalls CPU APB LDR */
    cortex_emu_reset(emu);
    cortex_emu_write32(emu, 0x40021038u, 1u); /* DMA1EN */
    cortex_emu_write32(emu, 0x4002103Cu, 2u); /* TIM3EN */
    cortex_emu_write32(emu, 0x4002000Cu, 1024u);
    cortex_emu_write32(emu, 0x40020010u, 0x4000042Cu);
    cortex_emu_write32(emu, 0x40020014u, 0x20000300u);
    cortex_emu_write32(emu, 0x40020008u, 0x4A01u);
    cortex_emu_set_reg(emu, 0, 0x4000042Cu);
    t0 = cortex_emu_get_total_cycles(emu);
    for (int i = 0; i < 8; i++) cortex_emu_step(emu);
    uint64_t apb_dma_cycles = cortex_emu_get_total_cycles(emu) - t0;
    if (apb_dma_cycles <= 32u) die("STM32C0 DMA APB->SRAM must contend with CPU APB LDR");

    /* 4. FLASH_CR.LOCK=1 re-locks both LOCK and OPTLOCK */
    cortex_emu_reset(emu);
    cortex_emu_write32(emu, 0x40022008u, 0x45670123u);
    cortex_emu_write32(emu, 0x40022008u, 0xCDEF89ABu);
    cortex_emu_write32(emu, 0x4002200Cu, 0x08192A3Bu);
    cortex_emu_write32(emu, 0x4002200Cu, 0x4C5D6E7Fu);
    if ((cortex_emu_read32(emu, 0x40022014u) & 0xC0000000u) != 0u) die("STM32C0 FLASH unlock failed");
    cortex_emu_write32(emu, 0x40022014u, 0x80000000u);
    if ((cortex_emu_read32(emu, 0x40022014u) & 0xC0000000u) != 0xC0000000u) die("STM32C0 FLASH LOCK must also set OPTLOCK");

    /* 5. External-pin EXTI rising/falling edge via GPIOA PA2 */
    cortex_emu_reset(emu);
    cortex_emu_write32(emu, 0x40021034u, 1u);
    cortex_emu_write32(emu, 0x50000000u, 0x10u); /* PA2 output */
    cortex_emu_write32(emu, 0x40021800u, 4u);    /* RTSR1 bit 2 */
    cortex_emu_write32(emu, 0x40021804u, 4u);    /* FTSR1 bit 2 */
    cortex_emu_write32(emu, 0x40021880u, 4u);    /* IMR1 bit 2 */
    cortex_emu_write32(emu, 0x50000018u, 4u);    /* PA2 high -> rising */
    if ((cortex_emu_read32(emu, 0x4002180Cu) & 4u) != 4u) die("STM32C0 EXTI RPR1 did not latch rising edge");
    cortex_emu_write32(emu, 0x50000028u, 4u); /* PA2 low -> falling */
    if ((cortex_emu_read32(emu, 0x40021810u) & 4u) != 4u) die("STM32C0 EXTI FPR1 did not latch falling edge");

    /* 6. STM32C0 Option-Byte OPTSTRT + OBL_LAUNCH + NVM (0x1FFF7800) positive & negative tests */
    cortex_emu_reset(emu);
    uint32_t resets0 = cortex_emu_get_reset_count(emu);
    /* Negative: locked writes & locked OPTSTRT / OBL_LAUNCH must be ignored */
    cortex_emu_write32(emu, 0x40022020u, 0xFFFFFEBBu);
    cortex_emu_write32(emu, 0x40022014u, 1u << 17);
    cortex_emu_write32(emu, 0x40022014u, 1u << 27);
    if (cortex_emu_get_reset_count(emu) != resets0) die("Locked OBL_LAUNCH must not reset");
    if ((cortex_emu_read32(emu, 0x1FFF7800u) & 0xFFu) != 0xAAu) die("Locked OPTSTRT must not alter OB NVM");
    /* Negative: staged OPTR/WRP1AR write WITHOUT OPTSTRT must not alter OB NVM */
    cortex_emu_write32(emu, 0x40022008u, 0x45670123u);
    cortex_emu_write32(emu, 0x40022008u, 0xCDEF89ABu);
    cortex_emu_write32(emu, 0x4002200Cu, 0x08192A3Bu);
    cortex_emu_write32(emu, 0x4002200Cu, 0x4C5D6E7Fu);
    cortex_emu_write32(emu, 0x40022020u, 0xFFFFFEBBu); /* RDP Level 1 staged */
    cortex_emu_write32(emu, 0x4002202Cu, 0x00010000u); /* WRP pages 0..1 staged */
    if ((cortex_emu_read32(emu, 0x1FFF7800u) & 0xFFu) != 0xAAu) die("Staged OPTR without OPTSTRT must not alter NVM");
    /* Positive: OPTSTRT commits OPTR + WRP1AR and complements to NVM without resetting */
    cortex_emu_write32(emu, 0x40022014u, 1u << 17); /* OPTSTRT */
    if (cortex_emu_get_reset_count(emu) != resets0) die("OPTSTRT alone must not reset MCU");
    if (cortex_emu_read32(emu, 0x1FFF7800u) != 0xFFFFFEBBu) die("OPTSTRT must commit OPTR to 0x1FFF7800");
    if (cortex_emu_read32(emu, 0x1FFF7804u) != ~0xFFFFFEBBu) die("OPTSTRT must commit ~OPTR to 0x1FFF7804");
    if (cortex_emu_read32(emu, 0x1FFF7818u) != 0x00010000u) die("OPTSTRT must commit WRP1AR to 0x1FFF7818");
    if (cortex_emu_read32(emu, 0x1FFF781Cu) != ~0x00010000u) die("OPTSTRT must commit ~WRP1AR to 0x1FFF781C");
    /* Positive: unlocked OBL_LAUNCH resets and loads NVM into active registers */
    cortex_emu_write32(emu, 0x40022014u, 1u << 27); /* OBL_LAUNCH while unlocked */
    if (cortex_emu_get_reset_count(emu) != resets0 + 1u) die("Unlocked OBL_LAUNCH must trigger reset");
    if ((cortex_emu_read32(emu, 0x40022020u) & 0xFFu) != 0xBBu) die("RDP Level 1 must persist across OBL_LAUNCH");
    if ((cortex_emu_read32(emu, 0x40022014u) & 0xC0000000u) != 0xC0000000u) die("OBL_LAUNCH reset must re-lock FLASH_CR");
    /* Positive: RDP Level 1 -> Level 0 regression mass-erases flash */
    cortex_emu_write32(emu, 0x40022008u, 0x45670123u);
    cortex_emu_write32(emu, 0x40022008u, 0xCDEF89ABu);
    cortex_emu_write32(emu, 0x4002200Cu, 0x08192A3Bu);
    cortex_emu_write32(emu, 0x4002200Cu, 0x4C5D6E7Fu);
    cortex_emu_write32(emu, 0x40022020u, 0xFFFFFEAAu); /* RDP Level 0 */
    cortex_emu_write32(emu, 0x40022014u, 1u << 17);    /* OPTSTRT -> mass erase */
    if (cortex_emu_read32(emu, 0x08000000u) != 0xFFFFFFFFu) die("RDP 1->0 regression must mass erase flash");

    cortex_emu_destroy(emu);
}

typedef struct {
    emu_execution_event_t events[4];
    unsigned count;
} production_trace_test_t;
static void record_production_trace(void *context, const emu_execution_event_t *event) {
    production_trace_test_t *trace = context;
    if (trace->count < 4) trace->events[trace->count++] = *event;
}
static void test_production_trace(void) {
    cortex_emu_t *emu = cortex_emu_create();
    production_trace_test_t trace = {0};
    if (!emu) die("trace allocation");
    cortex_emu_configure(emu, CORTEX_EMU_CORE_M0, 0x08000000u, 16384, 0x20000000u, 2048, 8000000);
    cortex_emu_load_flash(emu, 0, 0x20000800u);
    cortex_emu_load_flash(emu, 4, 0x08000009u);
    cortex_emu_load_flash(emu, 8, 0xe7fe2001u);
    cortex_emu_reset(emu);
    cortex_emu_set_execution_trace(emu, record_production_trace, &trace);
    cortex_emu_run(emu, 4);
    if (trace.count < 2 || trace.events[0].address != 0x08000008u || trace.events[0].length != 2 || trace.events[0].outcome != EMU_INSN ||
        trace.events[1].address != 0x0800000au)
        die("production trace must describe executed instructions");
    cortex_emu_set_execution_trace(emu, NULL, NULL);
    cortex_emu_destroy(emu);
}

int main(int argc, char **argv) {
    test_mcu_support_matrix();
    test_wcet_profiler();
    test_mpu_enforcement();
    test_rtc_bkp_syscfg_and_custom_cores();
    test_stm32c0_uart_fifo();
    test_stm32f103_timer_bus_timing();
    test_stm32f103_sram_frontend_and_irq();
    test_stm32f103_flash_prefetch_snapshot();
    test_stm32c0_buffered_apb_writes();
    test_stm32c0_ioport_and_dma_contention();
    if (argc == 3) {
        test_archived_probe_images(argv[1], argv[2]);
        return 0;
    }
    if (argc != 1) die("expected no arguments or the archived Cortex-probe ELF and UF2 paths");
    test_extended_memory();
    test_extended_irq_count();
    test_production_trace();
    test_rp2350_startup();
    test_rp2350_shared_flash_fetch();
    test_rp2350_watchdog();
    test_runtime_profiles();
    test_rp2350_pio_dma();
    test_rp2350_pio_pin_capture();
    test_rp2350_pio_set_pindirs();
    test_rp2350_pio_clocked_output();
    test_rp2350_pio_gpio_wait_and_output();
    test_rp2350_pio_neighbor_control();
    test_rp2350_timer_alarm();
    test_image_loaders();
    test_mrs_apsr();
    test_thumb2_uxtb();
    test_m33_smlabb_lr();
    test_smla_halfwords();
    test_parallel_arithmetic();
    test_dual_multiply();
    test_generic_fpu();
    test_packed_saturation();
    test_pkh_without_dsp();
    test_erased_thumb32();
    test_unimplemented_stop();
    test_f103_tim1_output_compare();
    test_f103_tim1_complementary_preload(1);
    test_f103_tim1_complementary_preload(0);
    test_f103_input_capture_counter_wrap();
    test_f103_adc_profile();
    test_f103_gpio_lock();
    test_f103_usart3();
    test_mm32f0010();
    test_v7m_configurable_faults();
    test_m33_stack_limit_and_basepri_max();
    cortex_emu_t *emu = cortex_emu_create();
    if (!emu) die("cortex_emu_create returned NULL");

    /* Configure: Cortex-M3, flash at 0x08000000 (128KB), SRAM at 0x20000000 (8KB) */
    cortex_emu_configure(emu, CORTEX_EMU_CORE_M3, 0x08000000, 128 * 1024, 0x20000000, 8 * 1024, 48000000);

    /*
     * Flash image:
     *   Word 0 (offset 0x00): Initial SP = 0x20002000
     *   Word 1 (offset 0x04): Reset vector = 0x08000009 (entry at +8, Thumb)
     *   Word 2 (offset 0x08): 0x46C046C0  = two 16-bit NOPs (MOV R8,R8)
     *   Word 3 (offset 0x0C): 0xE7FEE7FE  = two 16-bit infinite-loop branches
     */
    cortex_emu_load_flash(emu, 0x00, 0x20002000u); /* initial SP */
    cortex_emu_load_flash(emu, 0x04, 0x08000009u); /* reset vector, Thumb bit set */
    cortex_emu_load_flash(emu, 0x08, 0x46C046C0u); /* NOP; NOP */
    cortex_emu_load_flash(emu, 0x0C, 0xE7FEE7FEu); /* B .; B . */

    /* Reset: loads SP from word 0, PC from word 1 */
    cortex_emu_reset(emu);

    /* After reset, SP should be 0x20002000 and PC should be 0x08000008 */
    uint32_t sp = cortex_emu_get_reg(emu, 13);
    uint32_t pc = cortex_emu_get_reg(emu, 15);
    printf("After reset: SP=0x%08X PC=0x%08X\n", sp, pc);
    if (sp != 0x20002000u) die("SP after reset wrong");
    if (pc != 0x08000008u) die("PC after reset wrong");

    /* Run 10 steps */
    for (int i = 0; i < 10; i++) {
        uint32_t cycles = cortex_emu_step(emu);
        if (cortex_emu_is_lockup(emu)) die("CPU entered lockup");
        if (cortex_emu_get_fault_count(emu) > 0) die("hard fault occurred");
        (void)cycles;
    }

    printf("PC after 10 steps: 0x%08X\n", cortex_emu_get_reg(emu, 15));
    printf("Hard fault count: %u\n", cortex_emu_get_fault_count(emu));

    if (cortex_emu_get_fault_count(emu) != 0) die("unexpected hard fault");

    cortex_emu_destroy(emu);
    for (uint32_t core = 0; core < 4; core++) {
        for (uint32_t profile = 0; profile < 2; profile++) {
            cortex_emu_t *machine = cortex_emu_create();
            if (!machine) die("trace allocation failed");
            cortex_emu_configure(machine, core, 0x08000000, 32768, 0x20000000, 6144, 48000000);
            cortex_emu_set_stm32c0(machine, profile);
            cortex_emu_load_flash(machine, 0, 0x200017E0);
            cortex_emu_load_flash(machine, 4, 0x08000009);
            cortex_emu_load_flash(machine, 8, 0x8410F3EF);
            cortex_emu_load_flash(machine, 12, 0xF3832301);
            cortex_emu_load_flash(machine, 16, 0xF3EF8810);
            cortex_emu_load_flash(machine, 20, 0xE7FE8510);
            cortex_emu_reset(machine);
            for (uint32_t step = 0; step < 4; step++) {
                uint32_t cycles = cortex_emu_step(machine);
                printf("TRACE:%u:%u:%u:%u", core, profile, step, cycles);
                for (uint32_t reg = 0; reg < 21; reg++) printf(":%u", cortex_emu_get_reg(machine, reg));
                printf(":%u:%u\n", cortex_emu_get_fault_count(machine), cortex_emu_get_active_exception(machine));
            }
            if (cortex_emu_get_fault_count(machine) || cortex_emu_get_reg(machine, 4) != 0 || cortex_emu_get_reg(machine, 5) != 1)
                die("PRIMASK instruction trace failed");
            cortex_emu_destroy(machine);
        }
    }
    printf("PASS\n");
    return 0;
}
