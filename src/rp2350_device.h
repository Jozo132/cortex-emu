/* SPDX-License-Identifier: MIT */
#ifndef RP2350_DEVICE_H
#define RP2350_DEVICE_H
#include <stdint.h>
#include "emu_machine.h"
#include "rp2350_periph.h"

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
typedef struct rp2350_device_s {
    uint64_t clock_now;
    unsigned io_fault_pending;
    uint32_t io_fault_kind, io_fault_address, io_fault_width, io_fault_value;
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
    uint32_t core1_off, core1_power_pending;
    uint64_t irq_cache[2];
    uint32_t irq_valid;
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
    uint32_t rp2350_doorbell[2];
    uint32_t rp2350_riscv_softirq;
    uint32_t rp2350_mtime_ctrl;
    uint64_t rp2350_mtime;
    uint64_t rp2350_mtime_phase;
    uint64_t rp2350_mtimecmp[2];
    uint32_t rp2350_archsel;
    uint32_t rp2350_interp_accum[2][2][2];
    uint32_t rp2350_interp_base[2][2][3];
    uint32_t rp2350_interp_ctrl[2][2][2];
    uint64_t prev_irq_lines[2];
    uint8_t prev_mtip[2];
    uint8_t prev_msip[2];
    uint8_t is_riscv_mode;
    rp2350_periph_state_t periph;
} rp2350_device_t;
/* SIO access independent of the processor implementation. */
emu_result_t rp2350_sio_access(void *, uint32_t core, emu_access_t, uint64_t address, unsigned width, uint64_t *value);
extern const emu_device_ops_t rp2350_sio_ops;
unsigned rp2350_pio_fifo_capacity(const rp2350_pio_sm_t *, int tx);
void rp2350_pio_set_pins(uint32_t *, const rp2350_pio_sm_t *, unsigned value);
uint32_t rp2350_gpio_status(const rp2350_device_t *, unsigned pin);
unsigned rp2350_gpio_input(const rp2350_device_t *, unsigned pin);
int rp2350_pio_step(rp2350_device_t *, rp2350_pio_t *, unsigned index);
void rp2350_dma_trigger(rp2350_device_t *, unsigned channel);
typedef struct {
    /* 0 is a read fault, 1 a write fault, 2 an unsupported peripheral operation. */
    unsigned kind;
    uint32_t address, width, value;
} rp2350_io_fault_t;
int rp2350_advance_io(rp2350_device_t *, uint64_t cycles, const emu_bus_t *, rp2350_io_fault_t *);
void rp2350_usb_reset(rp2350_device_t *);
uint32_t rp2350_usb_interrupts(const rp2350_device_t *);
uint32_t rp2350_usb_masked_interrupts(const rp2350_device_t *);
int rp2350_usb_addressed(const rp2350_device_t *, uint32_t address);
uint32_t rp2350_xosc_status(const rp2350_device_t *, uint64_t now);
int rp2350_pll_lock(const rp2350_device_t *, uint64_t now, uint32_t pll);
uint32_t rp2350_watchdog_tick_count(const rp2350_device_t *);
int rp2350_timed_active(const rp2350_device_t *);
void rp2350_advance_timers(rp2350_device_t *, uint64_t cycles);
int rp2350_register_read(rp2350_device_t *, uint32_t core, uint64_t now, uint32_t address, uint32_t *value);
int rp2350_register_write(rp2350_device_t *, uint32_t core, uint64_t now, uint32_t address, uint32_t value);
void rp2350_device_reset(rp2350_device_t *);
extern const emu_device_ops_t rp2350_device_ops;
static inline uint64_t rp2350_interrupt_lines(const rp2350_device_t *d, uint32_t core) {
    uint32_t usb = (d->rp2350_usb_regs[0x50 / 4] & 0x80000u ? 0x1000u : 0) | (d->rp2350_usb_regs[0x50 / 4] & 0x20000u ? 0x10000u : 0) |
                   (d->rp2350_usb_regs[0x58 / 4] ? 0x10u : 0) | (d->rp2350_usb_sof_pending ? 0x20000u : 0);
    uint64_t lines = ((usb & d->rp2350_usb_regs[0x90 / 4]) | d->rp2350_usb_regs[0x94 / 4]) ? (UINT64_C(1) << 14) : 0;
    for (unsigned timer = 0; timer < 2; ++timer)
        lines |= (uint64_t)(((d->rp2350_timer_intr[timer] & d->rp2350_timer_inte[timer]) | d->rp2350_timer_intf[timer]) & 15u) << (timer * 4);
    for (unsigned dma_irq = 0; dma_irq < 4; ++dma_irq)
        if (d->rp2350_dma_intr & d->rp2350_dma_inte[dma_irq]) lines |= UINT64_C(1) << (10u + dma_irq);
    if (d->rp2350_fifo_count[core] || d->rp2350_fifo_errors[core]) lines |= UINT64_C(1) << 25;
    if (d->rp2350_doorbell[core]) lines |= UINT64_C(1) << 26;
    lines |= rp2350_periph_irq_lines(&d->periph);
    return lines;
}
static inline uint64_t rp2350_cached_interrupt_lines(rp2350_device_t *d, uint32_t core) {
    if (!(d->irq_valid & (1u << core))) {
        d->irq_cache[core] = rp2350_interrupt_lines(d, core);
        d->irq_valid |= 1u << core;
    }
    return d->irq_cache[core];
}
#endif
