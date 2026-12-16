/* SPDX-License-Identifier: MIT */
#ifndef RP2350_DEVICE_H
#define RP2350_DEVICE_H
#include <stdint.h>
#include "emu_machine.h"

typedef struct {
    uint32_t clkdiv, execctrl, shiftctrl, pinctrl;
    uint32_t phase, x, y, isr, osr;
    uint32_t tx[8], rx[8];
    unsigned pc, delay, shift_count, tx_head, tx_count, rx_head, rx_count;
} rp2350_pio_sm_t;

typedef struct {
    uint32_t gpio_base, control, debug, pin_dirs, pin_values;
    uint16_t program[32];
    rp2350_pio_sm_t sm[4];
} rp2350_pio_t;

/* Physical state shared by both processors, independent of the ISA. */
typedef struct {
    uint32_t rp2350_fifo[2][8];
    uint8_t rp2350_fifo_head[2];
    uint8_t rp2350_fifo_count[2];
    uint8_t rp2350_fifo_errors[2];
    uint32_t rp2350_spinlocks;
    uint8_t rp2350_rom[0x8000];
    uint32_t rp2350_rom_loaded;
    uint8_t rp2350_bootram[1024];
    uint32_t rp2350_bootlocks;
    uint32_t rp2350_reset;
    uint32_t rp2350_wdsel;
    uint32_t rp2350_sie_ctrl;
    uint8_t rp2350_usb_dpram[4096];
    uint32_t rp2350_usb_regs[39];
    uint64_t rp2350_usb_frame_phase;
    int rp2350_usb_sof_pending;
    rp2350_pio_t rp2350_pio[3];
    uint32_t rp2350_dma_channel[16][5];
    uint32_t rp2350_dma_busy, rp2350_dma_intr, rp2350_dma_inte[4];
    uint32_t rp2350_resus_ctrl;
    uint32_t rp2350_xosc_ctrl;
    uint32_t rp2350_xosc_startup;
    uint64_t rp2350_xosc_enabled_at;
    uint32_t rp2350_clocks[6][2];
    uint32_t rp2350_pll[2][4];
    uint64_t rp2350_pll_changed_at[2];
    uint32_t rp2350_ticks[6][2];
    uint32_t rp2350_watchdog_ctrl, rp2350_watchdog_time, rp2350_watchdog_reason;
    uint32_t rp2350_watchdog_scratch[8], rp2350_watchdog_select, rp2350_watchdog_pending;
    uint32_t rp2350_run_control;
    uint64_t rp2350_watchdog_phase;
    uint32_t rp2350_gpio_ctrl[30];
    uint32_t rp2350_gpio_pad[30];
    uint32_t rp2350_gpio_out;
    uint32_t rp2350_gpio_oe;
    uint32_t rp2350_gpio_external_mask;
    uint32_t rp2350_gpio_external_levels;
    uint32_t rp2350_timer_armed[2];
    uint32_t rp2350_timer_alarm[2][4], rp2350_timer_intr[2], rp2350_timer_intf[2];
    uint32_t rp2350_timer_inte[2];
    uint64_t rp2350_timer_count[2];
    uint64_t rp2350_timer_phase[2];
} rp2350_device_t;
/* SIO access independent of the processor implementation. */
emu_result_t rp2350_sio_access(void *, uint32_t core, emu_access_t, uint64_t address, unsigned width, uint64_t *value);
extern const emu_device_ops_t rp2350_sio_ops;
#endif
