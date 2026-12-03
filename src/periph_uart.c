#include "cortex_emu_internal.h"

typedef struct {
    uint32_t base;
    uint32_t clock_mask;
    uint32_t gpio_port;
    uint32_t gpio_pin;
    uint32_t gpio_af;
    int timed_sr_dr;
} uart_profile_t;

static const uart_profile_t generic_uarts[UART_COUNT] = {
    { 0x40013800u, 0, 0, 0, 0, 0 }, { 0x40004400u, 0, 0, 0, 0, 0 }
};
static const uart_profile_t stm32f401_uarts[UART_COUNT] = {
    { 0, 0, 0, 0, 0, 0 }, { 0x40004400u, 0x20000u, 0, 2, 7, 1 }
};

static const uart_profile_t *uart_profiles(const cortex_emu_t *emu) {
    return emu->device_type == CORTEX_EMU_DEVICE_STM32F401 ? stm32f401_uarts : generic_uarts;
}

int32_t emu_uart_index(const cortex_emu_t *emu, uint32_t addr) {
    const uart_profile_t *profiles = uart_profiles(emu);
    for (int32_t uart = 0; uart < UART_COUNT; uart++) {
        uint32_t base = profiles[uart].base;
        if (base && addr >= base && addr < base + 0x400u) return uart;
    }
    return -1;
}

uint32_t emu_uart_read(cortex_emu_t *emu, uint32_t addr) {
    int32_t u = emu_uart_index(emu, addr);
    if (u < 0) return 0;
    const uart_profile_t *profile = &uart_profiles(emu)[u];
    uint32_t reg = addr - profile->base;
    if (profile->timed_sr_dr) {
        if ((reg & 3u) || reg > 0x18u) { emu->unhandled_peripheral = addr; emu->halted = 1; return 0; }
        if (!(emu->rcc_apb1enr & profile->clock_mask)) return 0;
        switch (reg) {
        case 0x00: return emu->uart_isr[u];
        case 0x04: return emu->uart_rdr[u];
        case 0x08: return emu->uart_brr[u];
        case 0x0c: return emu->uart_cr1[u];
        case 0x10: return emu->uart_cr2[u];
        case 0x14: return emu->uart_cr3[u];
        case 0x18: return emu->uart_gtpr[u];
        }
    }
    if (reg == 0x00) return emu->uart_cr1[u];
    if (reg == 0x04) return emu->uart_cr2[u];
    if (reg == 0x08) return emu->uart_cr3[u];
    if (reg == 0x0C) return emu->uart_brr[u];
    if (reg == 0x10) return emu->uart_gtpr[u];
    if (reg == 0x14) return emu->uart_rtor[u];
    if (reg == 0x18) return emu->uart_rqr[u];
    if (reg == 0x1C) return emu->uart_isr[u];
    if (reg == 0x20) return emu->uart_icr[u];
    if (reg == 0x24) {
        uint32_t val = emu->uart_rdr[u];
        emu->uart_isr[u] &= ~(1u << 5);  /* clear RXNE */
        return val;
    }
    if (reg == 0x28) return emu->uart_tdr[u];
    return 0;
}

void emu_uart_write(cortex_emu_t *emu, uint32_t addr, uint32_t val) {
    int32_t u = emu_uart_index(emu, addr);
    if (u < 0) return;
    const uart_profile_t *profile = &uart_profiles(emu)[u];
    uint32_t reg = addr - profile->base;
    if (profile->timed_sr_dr) {
        if ((reg & 3u) || reg > 0x18u) { emu->unhandled_peripheral = addr; emu->halted = 1; return; }
        if (!(emu->rcc_apb1enr & profile->clock_mask)) return;
        if (reg == 0x04u && (emu->uart_cr1[u] & 0x2008u) == 0x2008u && emu->uart_brr[u] && !emu->uart_tx_pending[u]) {
            emu->uart_tdr[u] = val & 0xffu;
            emu->uart_tx_pending[u] = 1;
            emu->uart_isr[u] &= ~0xc0u;
        } else if (reg == 0x08u && !(val & ~0xffffu) && !emu->uart_tx_remaining[u] && !emu->uart_tx_pending[u]) emu->uart_brr[u] = val;
        else if (reg == 0x0cu && !(val & ~0x2008u) && !emu->uart_tx_remaining[u] && !emu->uart_tx_pending[u]) emu->uart_cr1[u] = val;
        else if ((reg == 0x10u || reg == 0x14u || reg == 0x18u) && val == 0) return;
        else { emu->unhandled_peripheral = addr; emu->halted = 1; }
        return;
    }
    if (reg == 0x00) { emu->uart_cr1[u] = val; return; }
    if (reg == 0x04) { emu->uart_cr2[u] = val; return; }
    if (reg == 0x08) { emu->uart_cr3[u] = val; return; }
    if (reg == 0x0C) { emu->uart_brr[u] = val; return; }
    if (reg == 0x10) { emu->uart_gtpr[u] = val; return; }
    if (reg == 0x14) { emu->uart_rtor[u] = val; return; }
    if (reg == 0x18) { emu->uart_rqr[u] = val; return; }
    if (reg == 0x20) {
        emu->uart_isr[u] &= ~val;  /* ICR: write-1-to-clear */
        return;
    }
    if (reg == 0x28) {
        emu->uart_tdr[u] = val & 0x1FFu;
        /* Store in TX buffer */
        int32_t count = emu->uart_tx_count[u];
        if (count < UART_TX_BUF_SIZE) {
            int32_t head = emu->uart_tx_head[u];
            emu->uart_tx_buf[u * UART_TX_BUF_SIZE + head] = (uint8_t)(val & 0xFF);
            emu->uart_tx_head[u] = (head + 1) % UART_TX_BUF_SIZE;
            emu->uart_tx_count[u] = count + 1;
        }
        emu->uart_isr[u] |= (1u << 7) | (1u << 6);  /* TXE | TC */
        uint32_t cr1 = emu->uart_cr1[u];
        if ((cr1 & (1u << 7)) || (cr1 & (1u << 6))) {
            uint32_t irq = (u == 0) ? 27u : 28u;
            emu->nvic_pending |= (1u << irq);
        }
        return;
    }
}

void emu_uart_reset(cortex_emu_t *emu) {
    for (int u = 0; u < UART_COUNT; u++) {
    emu->uart_tx_remaining[u] = 0; emu->uart_tx_pending[u] = 0;
    emu->uart_tx_shift[u] = 0; emu->uart_tx_pin_active[u] = 0;
        emu->uart_cr1[u] = 0;  emu->uart_cr2[u] = 0;
        emu->uart_cr3[u] = 0;  emu->uart_brr[u] = 0;
        emu->uart_gtpr[u] = 0; emu->uart_rtor[u] = 0;
        emu->uart_rqr[u] = 0;
        emu->uart_isr[u] = 0x000000C0u;  /* TXE=1, TC=1 at reset */
        emu->uart_icr[u] = 0; emu->uart_rdr[u] = 0;
        emu->uart_tdr[u] = 0;
        emu->uart_tx_head[u] = 0;
        emu->uart_tx_tail[u] = 0;
        emu->uart_tx_count[u] = 0;
    }
}

static int uart_tx_pin_active(const cortex_emu_t *emu, const uart_profile_t *profile) {
    uint32_t port = profile->gpio_port, pin = profile->gpio_pin;
    uint32_t alternate = pin < 8u ? emu->gpio_afrl[port] : emu->gpio_afrh[port];
    return (emu->rcc_ahb1enr & (1u << port)) && ((emu->gpio_moder[port] >> (pin * 2u)) & 3u) == 2u &&
           ((alternate >> ((pin & 7u) * 4u)) & 15u) == profile->gpio_af;
}

static void uart_tick_timed(cortex_emu_t *emu, int32_t u, const uart_profile_t *profile, uint32_t cycles) {
    while (cycles) {
        if (!emu->uart_tx_remaining[u] && emu->uart_tx_pending[u]) {
            uint32_t prescaler = (emu->rcc_cfgr >> 10) & 7u;
            uint32_t divider = prescaler < 4u ? 1u : 1u << (prescaler - 3u);
            emu->uart_tx_shift[u] = emu->uart_tdr[u] & 0xffu;
            emu->uart_tx_pending[u] = 0;
            emu->uart_tx_pin_active[u] = uart_tx_pin_active(emu, profile);
            emu->uart_tx_remaining[u] = emu->uart_brr[u] * divider * 10u;
            emu->uart_isr[u] |= 0x80u;
        }
        if (!emu->uart_tx_remaining[u]) return;
        if (!uart_tx_pin_active(emu, profile)) emu->uart_tx_pin_active[u] = 0;
        if (cycles < emu->uart_tx_remaining[u]) {
            emu->uart_tx_remaining[u] -= cycles;
            return;
        }
        cycles -= emu->uart_tx_remaining[u];
        emu->uart_tx_remaining[u] = 0;
        if (emu->uart_tx_pin_active[u]) {
            if (emu->uart_tx_count[u] >= UART_TX_BUF_SIZE) {
                emu->unhandled_peripheral = profile->base + 4u; emu->halted = 1; return;
            }
            int32_t head = emu->uart_tx_head[u];
            emu->uart_tx_buf[u * UART_TX_BUF_SIZE + head] = (uint8_t)emu->uart_tx_shift[u];
            emu->uart_tx_head[u] = (head + 1) % UART_TX_BUF_SIZE;
            emu->uart_tx_count[u]++;
        }
        if (!emu->uart_tx_pending[u]) emu->uart_isr[u] |= 0x40u;
    }
}

void emu_uart_tick(cortex_emu_t *emu, uint32_t cycles) {
    const uart_profile_t *profiles = uart_profiles(emu);
    for (int32_t u = 0; u < UART_COUNT; u++) {
        const uart_profile_t *profile = &profiles[u];
        if (profile->base && profile->timed_sr_dr && (emu->rcc_apb1enr & profile->clock_mask))
            uart_tick_timed(emu, u, profile, cycles);
        if (emu->halted) return;
    }
}
