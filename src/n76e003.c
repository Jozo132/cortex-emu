/* SPDX-License-Identifier: MIT */
#include "emu_machine_internal.h"
#include "n76e003_i2c.h"
#include "n76e003_spi.h"
#include "n76e003_uart.h"
#include <stdlib.h>
#include <string.h>

enum {
    APROM_MAX = 18 * 1024,
    XRAM_SIZE = 768,
    TCON = 0,
    TMOD = 1,
    TL0 = 2,
    TH0 = 4,
    CKCON = 6,
    TIMER_IRQ_DELAY = 6,
    TIMER2_OVERFLOW_IRQ_DELAY = 5,
};

typedef struct {
    uint8_t run, mode, invert, route, prescale;
    uint16_t period, duty, active_period, active_duty;
    unsigned phase;
} n76e003_pwm_t;

typedef struct {
    uint8_t latch[4], mode1[4], mode2[4], external[4], external_mask[4];
    uint8_t timer[7], prescale[2], deferred, pending_index, pending_value, pending_mask;
    uint8_t irq_delay[2];
    uint8_t ext_sample, ext_delay[2], ext_pending[2], pin_irq[4], pin_levels, pin_delay;
    uint8_t timer_sample, timer_output, p2s, split_prescale;
    uint8_t t2con, t2mod, t2start, t2stop, t2irq, t2match; // Pending compare in compare mode, capture reload hold otherwise.
    uint16_t t2prescale;
    uint8_t capcon[3], capmux[2], cap_pin[3], cap_stable[3], cap_delay[3];
    uint16_t timer2, reload2, capture[3];
    uint8_t t3con, t3prescale, t3start, t3irq;
    uint16_t timer3, reload3;
    n76e003_spi_t spi;
    struct {
        uint8_t control[3], disconnect, channel, trigger_state;
        uint16_t result, threshold, delay, clocks, warmup;
        uint16_t reference_mv, bandgap_mv, input_mv[8];
        uint8_t analog;
    } adc;
    n76e003_pwm_t pwm;
    uint32_t sysclk_hz;
    uint32_t wkt_phase;
    uint16_t wkt_div_phase;
    uint8_t wkt_control, wkt_reload, wkt_counter;
    n76e003_uart_t uart[2];
    uint64_t timer1_overflows;
    uint8_t pcon, uart0_swap;
    uint32_t wdt_phase;
    uint16_t wdt_counter;
    uint8_t wdt_control;
    n76e003_i2c_t i2c;
    uint32_t bod_settle, bod_elapsed;
    uint8_t bod_control, bod_mode;
    _Alignas(8) uint8_t ckdiv, oscillator, clock_changed;
    _Alignas(8) struct {
        uint16_t duty[6], active[6];
        uint8_t primary, dead_enable, dead_count, brake, held, input, flag, pending, debounce;
        uint8_t starting, flag_delay, stop, first_period, pin_write, brake_pending, initialized;
    } channels;
    _Alignas(8) uint32_t bod_sample_phase;
    uint8_t adc_start_pending;
    _Alignas(8) struct {
        uint8_t chip, enable, low, high, data, command, modified;
        uint32_t stall;
    } iap;
    _Alignas(8) struct {
        uint8_t pwm_intc, pwm_events, clo_level, i2toc;
        uint32_t i2toc_count;
        uint8_t cken;
    } ext;
} n76e003_io_t;

// Device snapshots taken before the peripheral expansion used this layout.
typedef struct {
    uint8_t latch[4], mode1[4], mode2[4], external[4], external_mask[4];
    uint8_t timer[7], prescale[2], deferred, pending_index, pending_value, pending_mask;
    uint8_t irq_delay[2];
    uint8_t t0_sample;
    uint8_t t2con, t2mod, t2prescale, t2start, capcon[3], capmux, cap_pin, cap_stable[2], cap_delay[2];
    uint16_t timer2, capture[2];
    n76e003_pwm_t pwm;
} n76e003_legacy_io_t;

typedef struct {
    n76e003_io_t io;
    uint8_t aprom[APROM_MAX];
} n76e003_device_t;

static void reset_io(void *ptr) {
    n76e003_io_t *g = ptr;
    memset(&g->iap, 0, sizeof(g->iap));
    memset(&g->ext, 0, sizeof(g->ext));
    g->ext.cken = 0x30;
    g->iap.command = 0x30;
    g->ckdiv = g->oscillator = g->clock_changed = 0;
    memset(g->latch, 0xff, sizeof(g->latch));
    g->mode1[0] = g->mode1[1] = 0xff;
    g->mode1[2] = g->mode1[3] = 1;
    memset(g->mode2, 0, sizeof(g->mode2));
    memset(g->timer, 0, sizeof(g->timer));
    memset(g->prescale, 0, sizeof(g->prescale));
    memset(g->irq_delay, 0, sizeof(g->irq_delay));
    g->deferred = g->pending_index = g->pending_value = 0;
    g->pending_mask = 0;
    g->ext_sample = 3;
    memset(g->ext_delay, 0, sizeof(g->ext_delay));
    memset(g->ext_pending, 0, sizeof(g->ext_pending));
    memset(g->pin_irq, 0, sizeof(g->pin_irq));
    g->pin_levels = 0xff;
    g->pin_delay = 0;
    g->timer_sample = 0x21;
    g->timer_output = g->p2s = g->split_prescale = 0;
    g->t2con = g->t2mod = g->t2prescale = g->t2start = g->t2stop = g->t2irq = g->t2match = 0;
    g->t3con = g->t3prescale = g->t3start = g->t3irq = 0;
    g->timer2 = g->reload2 = g->timer3 = g->reload3 = 0;
    memset(g->capcon, 0, sizeof(g->capcon));
    memset(g->capmux, 0, sizeof(g->capmux));
    memset(g->cap_pin, 1, sizeof(g->cap_pin));
    memset(g->cap_stable, 1, sizeof(g->cap_stable));
    memset(g->cap_delay, 0, sizeof(g->cap_delay));
    memset(g->capture, 0, sizeof(g->capture));
    memset(&g->spi, 0, sizeof(g->spi));
    memset(g->adc.control, 0, sizeof(g->adc.control));
    g->adc.disconnect = g->adc.channel = g->adc.trigger_state = 0;
    g->adc.result = g->adc.threshold = g->adc.delay = g->adc.clocks = g->adc.warmup = 0;
    memset(&g->channels, 0, sizeof(g->channels));
    memset(&g->pwm, 0, sizeof(g->pwm));
    g->wkt_phase = g->wkt_div_phase = g->wkt_control = g->wkt_reload = g->wkt_counter = 0;
    memset(g->uart, 0, sizeof(g->uart));
    g->uart[0].last_rx = g->uart[1].last_rx = 1;
    g->pcon = 0x10;
    g->uart0_swap = 0;
    g->timer1_overflows = 0;
    g->wdt_control = 7;
    g->wdt_counter = 0;
    g->wdt_phase = 0;
    g->i2c = (n76e003_i2c_t){.status = 0xf8, .clock = 9};
    g->bod_control = 0xb4;
    g->adc_start_pending = 0;
    g->bod_sample_phase = 0;
    g->bod_mode = 1;
    g->bod_settle = g->sysclk_hz / 5000;
    g->bod_elapsed = 0;
}

static uint8_t port_mask(unsigned port) { return port >= 2 ? 1 : 0xff; }

static unsigned pwm_period_ticks(const n76e003_io_t *g) {
    return (g->pwm.mode & 0x10) && g->pwm.active_period ? 2u * g->pwm.active_period : g->pwm.active_period + 1u;
}

// Dead time counts SYSCLK even when Timer 1 supplies the PWM clock.
static unsigned pwm_clock_cycles(const n76e003_io_t *g) {
    if ((g->timer[CKCON] & 0x40) && (g->timer[TMOD] & 0x70) == 0x20)
        return (256u - g->timer[TH0 + 1]) * ((g->timer[CKCON] & 0x10) ? 1u : 12u);
    return 1;
}

static unsigned pwm_clock_age(const n76e003_io_t *g) {
    if (pwm_clock_cycles(g) == 1) return 0;
    unsigned ticks = (uint8_t)(g->timer[TL0 + 1] - g->timer[TH0 + 1]);
    return (g->timer[CKCON] & 0x10) ? ticks : ticks * 12u + g->prescale[1];
}

static unsigned pwm_level(const n76e003_io_t *g, unsigned channel) {
    if (g->channels.held) return (g->channels.brake >> channel) & 1;
    unsigned mode = g->pwm.mode >> 6;
    unsigned source = g->pwm.mode & 0x20 ? channel & 1 : channel;
    if (mode) source &= ~1u;
    unsigned duty = source == 2 ? g->pwm.active_duty : g->channels.active[source];
    unsigned period = pwm_period_ticks(g);
    if (duty > period) duty = period;
    unsigned phase = g->pwm.phase;
    // Output follows compare by one SYSCLK, or two through the Timer 1 clock path.
    unsigned fraction = g->pwm.prescale;
    if (!g->channels.starting && pwm_clock_age(g) < 2) {
        if (!fraction) {
            phase = phase ? phase - 1 : period - 1;
            fraction = 1u << (g->pwm.mode & 7);
        }
        --fraction;
    }
    int center = (g->pwm.mode & 0x10) != 0;
    int high = phase < duty || (center && phase >= period - duty);
    if (mode == 1) {
        unsigned rising = center ? period - duty : 0;
        if (channel & 1) {
            high = !high;
            rising = duty;
        }
        if (high && (g->channels.dead_enable & (1u << (channel / 2)))) {
            unsigned delay = 1u + g->channels.dead_count + ((g->channels.dead_enable & 0x10u) << 4);
            unsigned age = ((phase + period - rising) % period) << (g->pwm.mode & 7);
            high = (uint64_t)(age + fraction) * pwm_clock_cycles(g) >= delay;
        }
    }
    return (high && g->pwm.run) != ((g->pwm.invert >> channel) & 1);
}

static uint8_t pwm_outputs(const n76e003_io_t *g, unsigned port, uint8_t latch) {
    // Encoded as port * 8 + pin. PIOCON0 and PIOCON1 can drive both routes.
    static const uint8_t pins[2][6] = {{10, 9, 8, 0, 1, 3}, {255, 12, 5, 4, 255, 13}};
    for (unsigned bank = 0; bank < 2; ++bank) {
        unsigned mask = bank ? g->pwm.route : g->channels.primary;
        for (unsigned i = 0; mask && i < 6; ++i, mask >>= 1) {
            unsigned pin = pins[bank][i];
            if ((mask & 1) && pin / 8 == port) {
                unsigned bit = 1u << (pin % 8);
                latch = (uint8_t)((latch & ~bit) | (pwm_level(g, i) ? bit : 0));
            }
        }
    }
    return latch;
}

static uint8_t output_latch(const n76e003_io_t *g, unsigned port) {
    uint8_t latch = g->latch[port];
    if (port == 0) {
        uint8_t routed = (g->p2s & 4 ? 0x20 : 0) | (g->p2s & 8 ? 1 : 0);
        latch = (latch & ~routed) | (g->timer_output & routed);
    }
    if (port == 1 && (g->timer[CKCON] & 2)) latch = (uint8_t)((latch & ~2u) | (g->ext.clo_level ? 2u : 0));
    if (g->pwm.route || g->channels.primary) latch = pwm_outputs(g, port, latch);
    if (port == 0 && !(g->uart[0].control >> 6) && g->uart[0].tx_remaining) {
        unsigned data_bit = g->uart0_swap ? 0x40u : 0x80u;
        unsigned clk_bit = g->uart0_swap ? 0x80u : 0x40u;
        if (!(g->uart[0].tx_frame & 1)) latch &= (uint8_t)~data_bit;
        if (g->uart[0].tx_phase < ((g->uart[0].control & 0x20u) ? 1u : 6u)) latch &= (uint8_t)~clk_bit;
    } else if (port < 2 && g->uart[port].tx_remaining && !(g->uart[port].tx_frame & 1))
        latch &= (uint8_t) ~(port == 0 && g->uart0_swap ? 0x80u : 0x40u);
    if (g->i2c.control & 0x40) {
        int remap = g->i2c.control & 1;
        if (g->i2c.scl_low && port == (remap ? 0u : 1u)) latch &= (uint8_t) ~(remap ? 4u : 8u);
        if (g->i2c.sda_low && port == 1) latch &= (uint8_t) ~(remap ? 0x40u : 0x10u);
    }
    return n76e003_spi_output(&g->spi, port, latch);
}

static uint8_t driven(const n76e003_io_t *g, unsigned port) {
    uint8_t m1 = g->mode1[port], m2 = g->mode2[port];
    uint8_t push_pull = (uint8_t)(~m1 & m2);
    uint8_t quasi_or_open = (uint8_t) ~(m1 ^ m2);
    return (uint8_t)((push_pull | (quasi_or_open & ~output_latch(g, port))) & port_mask(port));
}

static uint8_t pad_levels(const n76e003_io_t *g, unsigned port) {
    uint8_t outputs = driven(g, port);
    uint8_t inputs = (uint8_t)((g->external[port] & g->external_mask[port]) | ~g->external_mask[port]);
    return (uint8_t)(((output_latch(g, port) & outputs) | (inputs & ~outputs)) & port_mask(port));
}

// AIN0 through AIN7, in CHSEL and AINDIDS bit order.
static const uint8_t adc_port[] = {1, 3, 0, 0, 0, 0, 0, 1};
static const uint8_t adc_pin[] = {7, 0, 7, 6, 5, 4, 3, 1};

static uint8_t levels(const n76e003_io_t *g, unsigned port) {
    uint8_t bits = pad_levels(g, port);
    if (g->adc.disconnect) {
        for (unsigned channel = 0; channel < 8; ++channel)
            if (adc_port[channel] == port && (g->adc.disconnect & (1u << channel))) bits &= (uint8_t) ~(1u << adc_pin[channel]);
    }
    return bits;
}

static void write_timer(n76e003_io_t *io, unsigned index, uint8_t value) {
    if (index == TCON) {
        uint8_t old = io->timer[TCON];
        for (unsigned pin = 0; pin < 2; ++pin) {
            unsigned edge = 1u << (pin * 2), flag = edge << 1;
            if (!(value & edge)) value = (value & ~flag) | (old & flag);
            if (!(value & flag))
                io->ext_delay[pin] = 0;
            else if (!(old & flag))
                io->ext_delay[pin] = TIMER_IRQ_DELAY;
        }
        for (unsigned timer = 0; timer < 2; ++timer) {
            unsigned run = 0x10u << (timer * 2);
            unsigned flag = run << 1;
            if ((value & run) && !(old & run) && !(timer && (io->timer[TMOD] & 3) == 3)) io->prescale[timer] = 0;
            if (!(value & flag))
                io->irq_delay[timer] = 0;
            else if (!(old & flag))
                io->irq_delay[timer] = TIMER_IRQ_DELAY;
        }
        if ((value & ~old) & 0x40) io->split_prescale = 0;
    }
    if (index == TMOD && ((value & 3) == 3) && ((io->timer[TMOD] & 3) != 3)) io->prescale[1] = 0;
    if (index == CKCON) {
        uint8_t changed = io->timer[CKCON] ^ value;
        if (changed & 0x08) io->prescale[0] = 0;
        if (changed & 0x10) io->prescale[1] = io->split_prescale = 0;
    }
    io->timer[index] = value;
}

static emu_result_t timer_access(n76e003_io_t *g, unsigned index, emu_access_t access, uint64_t *value, uint8_t mask) {
    if (access != EMU_WRITE) {
        *value = g->timer[index];
        return EMU_OK;
    }
    const uint8_t data = (uint8_t)*value & mask;
    if (index == CKCON && (data & ~0x5au)) return EMU_UNSUPPORTED;
    if (g->deferred) {
        g->pending_index = (uint8_t)(index + 1);
        g->pending_value = data;
        g->pending_mask = mask;
    } else
        write_timer(g, index, (g->timer[index] & ~mask) | data);
    return EMU_OK;
}

static void raise_timer_flag(n76e003_io_t *g, unsigned timer, uint64_t since_wrap, uint64_t wraps) {
    unsigned flag = 0x20u << (timer * 2);
    if (!(g->timer[TCON] & flag) && since_wrap < TIMER_IRQ_DELAY) g->irq_delay[timer] = (uint8_t)(TIMER_IRQ_DELAY - since_wrap);
    g->timer[TCON] |= flag;
    if (wraps & 1u) g->timer_output ^= timer ? 1 : 0x20;
}

static void count_timer(n76e003_io_t *g, unsigned timer, uint64_t increments, uint64_t elapsed, unsigned divider, unsigned phase) {
    unsigned mode = (g->timer[TMOD] >> (timer * 4)) & 3u;
    uint8_t *low = &g->timer[TL0 + timer], *high = &g->timer[TH0 + timer];
    unsigned initial = mode == 0 ? ((unsigned)*high << 5) | (*low & 31u) : mode == 1 ? ((unsigned)*high << 8) | *low : *low;
    unsigned modulus = mode == 0 ? 8192u : mode == 1 ? 65536u : 256u;
    unsigned value = (initial + (unsigned)(increments % modulus)) % modulus;
    if (increments >= modulus - initial) {
        unsigned reload = mode == 2 ? *high : 0;
        uint64_t after = increments - (modulus - initial);
        uint64_t wraps = 1 + after / (modulus - reload);
        if (timer) g->timer1_overflows += wraps;
        // In Timer 0 split mode, standalone Timer 1 still counts but TH0
        // owns TF1 and the T1 toggle output.
        if (!timer || (g->timer[TMOD] & 3) != 3) {
            uint64_t since_wrap = elapsed - ((modulus - initial) * divider - phase);
            raise_timer_flag(g, timer, since_wrap, wraps);
        }
        value = reload + (unsigned)(after % (modulus - reload));
    }
    if (mode == 0) {
        // The entire TL register increments on this part. Only its low five
        // bits carry into TH or participate in the 13-bit overflow condition.
        *low = (uint8_t)(*low + increments);
        *high = (uint8_t)(value >> 5);
    } else {
        *low = (uint8_t)value;
        if (mode == 1) *high = (uint8_t)(value >> 8);
    }
}

static int timer_running(const n76e003_io_t *g, unsigned timer) {
    unsigned mode = (g->timer[TMOD] >> (timer * 4)) & 15u;
    int split = (g->timer[TMOD] & 3) == 3;
    int run = timer && split ? (mode & 3) != 3 : (g->timer[TCON] & (0x10u << (timer * 2))) != 0;
    if (timer && (mode & 3) == 3) return 0;
    return run && (!(mode & 8) || (timer ? levels(g, 1) & 0x80 : levels(g, 3) & 1));
}

static void advance_timer(n76e003_io_t *g, unsigned timer, uint64_t elapsed) {
    uint8_t delay = g->irq_delay[timer];
    g->irq_delay[timer] = elapsed < delay ? (uint8_t)(delay - elapsed) : 0;
    if (timer && (g->timer[TMOD] & 3) == 3 && (g->timer[TCON] & 0x40)) {
        unsigned divider = g->timer[CKCON] & 16 ? 1 : 12;
        unsigned phase = g->split_prescale;
        unsigned fraction = (unsigned)(elapsed % divider) + phase;
        uint64_t ticks = elapsed / divider + fraction / divider;
        g->split_prescale = (uint8_t)(fraction % divider);
        unsigned start = g->timer[TH0], distance = 256u - start;
        if (ticks >= distance) raise_timer_flag(g, 1, elapsed - (distance * divider - phase), 1 + (ticks - distance) / 256u);
        g->timer[TH0] = (uint8_t)(start + ticks);
    }
    if (!timer_running(g, timer) || (g->timer[TMOD] & (4u << (timer * 4)))) return;
    unsigned divider = g->timer[CKCON] & (0x08u << timer) ? 1 : 12;
    unsigned phase = g->prescale[timer];
    unsigned fraction = (unsigned)(elapsed % divider) + phase;
    g->prescale[timer] = (uint8_t)(fraction % divider);
    count_timer(g, timer, elapsed / divider + fraction / divider, elapsed, divider, phase);
}

static void sample_timer_inputs(n76e003_io_t *g) {
    uint8_t level = levels(g, 0) & 0x21;
    uint8_t falling = g->timer_sample & ~level;
    g->timer_sample = level;
    for (unsigned timer = 0; timer < 2; ++timer)
        if ((falling & (timer ? 1 : 0x20)) && (g->timer[TMOD] & (4u << (timer * 4))) && timer_running(g, timer))
            count_timer(g, timer, 1, 1, 1, 0);
}

static uint8_t pin_irq_edge_mask(uint8_t control) {
    return (uint8_t)(((control >> 2) & 15u) | ((control & 0x40) ? 0x30u : 0) | ((control & 0x80) ? 0xc0u : 0));
}

static void sample_pin_interrupts(n76e003_io_t *g, uint64_t elapsed) {
    uint8_t sample = (levels(g, 3) & 1u) | ((levels(g, 1) >> 6) & 2u);
    for (unsigned pin = 0; pin < 2; ++pin) {
        unsigned edge = 1u << (pin * 2), flag = edge << 1;
        unsigned delay = g->ext_delay[pin];
        g->ext_delay[pin] = elapsed < delay ? (uint8_t)(delay - elapsed) : 0;
        if (!(g->timer[TCON] & edge)) {
            if (!(sample & (1u << pin))) {
                if (!(g->timer[TCON] & flag)) g->ext_delay[pin] = TIMER_IRQ_DELAY;
                g->timer[TCON] |= flag;
            } else {
                g->timer[TCON] &= (uint8_t)~flag;
                g->ext_delay[pin] = 0;
            }
        } else {
            unsigned pending = g->ext_pending[pin];
            if (pending && elapsed >= pending) {
                if (!(g->timer[TCON] & flag)) {
                    uint64_t age = elapsed - pending;
                    g->ext_delay[pin] = age < 2 ? (uint8_t)(2 - age) : 0;
                }
                g->timer[TCON] |= flag;
            }
            g->ext_pending[pin] = elapsed < pending ? (uint8_t)(pending - elapsed) : 0;
            if (((g->ext_sample & ~sample) & (1u << pin)) && !g->ext_pending[pin]) g->ext_pending[pin] = 4;
        }
        if (!(g->timer[TCON] & edge)) g->ext_pending[pin] = 0;
    }
    g->ext_sample = sample;

    unsigned port = g->pin_irq[0] & 3u;
    uint8_t current = levels(g, port), valid = port_mask(port);
    uint8_t edge = pin_irq_edge_mask(g->pin_irq[0]);
    uint8_t polarity = (uint8_t)((current & g->pin_irq[2]) | (~current & g->pin_irq[1]));
    uint8_t flag = (uint8_t)((g->pin_irq[3] & edge) | (polarity & ((current ^ g->pin_levels) | ~edge)));
    unsigned delay = g->pin_delay;
    g->pin_delay = elapsed < delay ? (uint8_t)(delay - elapsed) : 0;
    if (!g->pin_irq[3] && (flag & valid)) g->pin_delay = TIMER_IRQ_DELAY;
    g->pin_irq[3] = flag & valid;
    g->pin_levels = current;
}

static uint8_t capture_level(const n76e003_io_t *g, unsigned channel) {
    static const uint8_t route_port[] = {1, 1, 1, 0, 0, 0, 0, 0, 1};
    static const uint8_t route_bit[] = {2, 1, 0, 0, 4, 1, 3, 5, 5};
    unsigned pin = (g->capmux[channel / 2] >> ((channel & 1u) * 4)) & 15u;
    if (pin >= sizeof(route_bit)) pin = 0;
    return (levels(g, route_port[pin]) >> route_bit[pin]) & 1;
}

static void capture_edges(n76e003_io_t *g, unsigned channels) {
    unsigned fired = 0;
    for (unsigned channel = 0; channel < 3; ++channel) {
        if (!(channels & (1u << channel))) continue;
        uint8_t level = g->cap_pin[channel];
        if (g->cap_stable[channel] == level) continue;
        g->cap_stable[channel] = level;
        unsigned polarity = (g->capcon[1] >> (channel * 2)) & 3u;
        if (polarity == 2 || polarity == level) {
            g->capture[channel] = g->timer2;
            fired |= 1u << channel;
        }
    }
    g->capcon[0] |= fired;
    if (fired && !(g->t2con & 1u)) {
        unsigned trigger = g->t2mod & 3;
        if (g->t2mod & 8)
            g->timer2 = 0;
        else if ((g->t2mod & 0x80) && trigger && (fired & (1u << (trigger - 1)))) {
            g->timer2 = g->reload2;
            // A capture reload occupies the following SYSCLK at full rate.
            g->t2match = (g->t2con & 4) && !(g->t2mod & 0x70);
        }
    }
}

static void advance_timer2_counter(n76e003_io_t *g, uint64_t elapsed) {
    static const unsigned dividers[] = {1, 4, 16, 32, 64, 128, 256, 512};
    unsigned divider = dividers[(g->t2mod >> 4) & 7u];
    unsigned delay = g->t2irq;
    g->t2irq = elapsed < delay ? (uint8_t)(delay - elapsed) : 0;
    if (!(g->t2con & 4)) return;
    if (g->t2con & 1u) {
        for (uint64_t clock = 0; clock < elapsed; ++clock) {
            int clear = 0;
            if (g->t2match) {
                unsigned age = (unsigned)((elapsed - clock - 1) < TIMER_IRQ_DELAY ? elapsed - clock - 1 : TIMER_IRQ_DELAY);
                if (!(g->t2con & 0x80)) g->t2irq = (uint8_t)(TIMER_IRQ_DELAY - age);
                g->t2con |= 0x80;
                clear = (g->t2mod & 4) != 0;
                g->t2match = 0;
            }
            if (clear) g->timer2 = 0;
            if (++g->t2prescale == divider) {
                g->t2prescale = 0;
                if (!clear && ++g->timer2 == g->reload2) g->t2match = 1;
            }
        }
        return;
    }
    if (g->t2match && elapsed) {
        g->t2match = 0;
        --elapsed;
    }
    unsigned phase = g->t2prescale;
    unsigned fraction = (unsigned)(elapsed % divider) + phase;
    uint64_t increments = elapsed / divider + fraction / divider;
    g->t2prescale = (uint16_t)(fraction % divider);
    if (!increments) return;
    unsigned match = 65536u - g->timer2;
    if (increments >= match) {
        if (!(g->t2con & 0x80)) {
            uint64_t age = elapsed - (match * divider - phase);
            if (age < TIMER2_OVERFLOW_IRQ_DELAY) g->t2irq = (uint8_t)(TIMER2_OVERFLOW_IRQ_DELAY - age);
        }
        g->t2con |= 0x80;
        if ((g->t2mod & 0x83u) == 0x80u) {
            g->timer2 = (uint16_t)(g->reload2 + (increments - match) % (65536u - g->reload2));
            return;
        }
    }
    g->timer2 = (uint16_t)(g->timer2 + increments);
}

static void advance_capture(n76e003_io_t *g, uint64_t elapsed) {
    // Capture filters expire at a specific clock, potentially partway
    // through an instruction. Latch simultaneous channels before reloading.
    if (g->t2start && elapsed) elapsed = 1;
    int stopping = g->t2stop;
    if (stopping && elapsed) {
        --elapsed;
        g->t2con |= 4;
    }
    g->t2start = g->t2stop = 0;
    while (elapsed) {
        uint64_t interval = elapsed;
        for (unsigned channel = 0; channel < 3; ++channel)
            if (g->cap_delay[channel] && g->cap_delay[channel] < interval) interval = g->cap_delay[channel];
        advance_timer2_counter(g, interval);
        unsigned ready = 0;
        for (unsigned channel = 0; channel < 3; ++channel) {
            if (!g->cap_delay[channel]) continue;
            g->cap_delay[channel] -= (uint8_t)interval;
            if (!g->cap_delay[channel]) ready |= 1u << channel;
        }
        if (ready) capture_edges(g, ready);
        elapsed -= interval;
    }
    unsigned immediate = 0;
    for (unsigned channel = 0; channel < 3; ++channel) {
        uint8_t current = capture_level(g, channel);
        if (!(g->capcon[0] & (0x10u << channel))) {
            g->cap_delay[channel] = 0;
            g->cap_stable[channel] = current;
        } else if (current != g->cap_pin[channel]) {
            if (g->capcon[2] & (0x10u << channel))
                g->cap_delay[channel] = current != g->cap_stable[channel] ? 4 : 0;
            else
                immediate |= 1u << channel;
        }
        g->cap_pin[channel] = current;
    }
    if (immediate) capture_edges(g, immediate);
    if (stopping) g->t2con &= (uint8_t)~4u;
}

static uint64_t advance_timer3(n76e003_io_t *g, uint64_t elapsed) {
    unsigned delay = g->t3irq;
    g->t3irq = elapsed < delay ? (uint8_t)(delay - elapsed) : 0;
    if (!(g->t3con & 8u)) return 0;
    if (g->t3start && elapsed) {
        // At SYSCLK a stopped terminal count carries into the restart
        // even after a reload write. The new interval still starts in full.
        if (g->t3start == 2) {
            g->t3con |= 0x10;
            g->t3irq = TIMER_IRQ_DELAY - 1;
        }
        elapsed = 1;
    }
    g->t3start = 0;
    unsigned divisor = 1u << (g->t3con & 7u);
    unsigned phase = g->t3prescale;
    unsigned fraction = (unsigned)(elapsed % divisor) + phase;
    uint64_t increments = elapsed / divisor + fraction / divisor;
    g->t3prescale = (uint8_t)(fraction % divisor);
    unsigned distance = 65536u - g->timer3;
    if (increments >= distance) {
        if (!(g->t3con & 0x10)) {
            uint64_t age = elapsed - (distance * divisor - phase);
            if (age < TIMER_IRQ_DELAY) g->t3irq = (uint8_t)(TIMER_IRQ_DELAY - age);
        }
        g->t3con |= 0x10;
        g->timer3 = (uint16_t)(g->reload3 + (increments - distance) % (65536u - g->reload3));
        return 1 + (increments - distance) / (65536u - g->reload3);
    } else {
        g->timer3 = (uint16_t)(g->timer3 + increments);
    }
    return 0;
}

static void pwm_load(n76e003_io_t *g) {
    memcpy(g->channels.active, g->channels.duty, sizeof(g->channels.duty));
    g->channels.pending = 0;
    g->pwm.active_period = g->pwm.period;
    g->pwm.active_duty = g->pwm.duty;
    g->pwm.phase %= pwm_period_ticks(g);
}

static void pwm_brake(n76e003_io_t *g) {
    g->pwm.phase = g->pwm.prescale = 0;
    g->channels.held = 1;
    g->channels.brake |= 0x80;
    g->pwm.run = 0;
}

static void pwm_control(n76e003_io_t *g, uint8_t data) {
    g->channels.flag &= data;
    if ((data & 0x80) && !(g->channels.brake & 0x80)) g->channels.held = 0;
    if (data & 0x10) g->pwm.phase = g->pwm.prescale = 0;
    // The initial compare after a zero-phase start can set PWMF even
    // when dead time suppresses the subsequent steady-state pulses.
    if (!g->pwm.run && (data & 0x80)) g->channels.first_period = !g->pwm.phase;
    // With undivided SYSCLK the first combined LOAD and RUN consumes LOAD immediately.
    int cold = !g->channels.initialized;
    if (!(data & 0xc0)) g->channels.pending = 0;
    if (data & 0x40) {
        if (!g->pwm.run && (!(data & 0x80) || !g->pwm.phase)) pwm_load(g);
        if ((g->pwm.run || (data & 0x80)) && (!cold || (g->pwm.mode & 7) || (g->timer[CKCON] & 0x40)))
            g->channels.pending = 0x40;
    }
    if (!(data & 0x80)) g->channels.starting = g->channels.flag_delay = 0;
    if (!g->pwm.run && (data & 0x80) && g->deferred) g->channels.starting = 1;
    g->pwm.run = g->channels.held ? 0 : data & 0x80;
    if (cold && g->pwm.run && !g->channels.active[0]) g->channels.flag_delay = 2;
    if (data & 0xc0) g->channels.initialized = 1;
}

static void advance_pwm(n76e003_io_t *g, uint64_t elapsed) {
    if (g->channels.brake_pending) {
        pwm_brake(g);
        g->channels.brake_pending = 0;
    }
    // A P1.4 latch write takes effect at the instruction boundary.
    // The FBD flag precedes the stop by one clock on this path.
    if (g->channels.pin_write) {
        g->channels.pin_write = 0;
        g->channels.debounce = 0;
    } else if (g->pwm.mode & 8) {
        unsigned internal = driven(g, 1) & 0x10;
        unsigned limit = internal ? 9 : 8;
        unsigned input = (levels(g, 1) >> 4) & 1;
        if (input == g->channels.input) {
            g->channels.debounce = 0;
        } else if (elapsed + g->channels.debounce >= limit) {
            int pending = internal && elapsed + g->channels.debounce == limit;
            g->channels.debounce = 0;
            g->channels.input = (uint8_t)input;
            if (input == ((g->channels.brake >> 6) & 1)) {
                if (pending) {
                    g->channels.brake |= 0x80;
                    g->channels.brake_pending = 1;
                } else {
                    pwm_brake(g);
                }
            }
        } else {
            g->channels.debounce += (uint8_t)elapsed;
        }
    }
    uint64_t cycles = elapsed;
    if (g->timer[CKCON] & 0x40) elapsed = g->timer1_overflows;
    if (!g->pwm.run) return;
    if (g->channels.starting == 1) {
        g->channels.starting = 2;
        return;
    }
    if (elapsed) g->channels.starting = 0;
    unsigned divider = 1u << (g->pwm.mode & 7);
    if (g->channels.flag_delay) {
        if (cycles >= g->channels.flag_delay) {
            g->channels.flag = 0x20;
            g->channels.flag_delay = 0;
        } else {
            g->channels.flag_delay -= (uint8_t)cycles;
        }
    }
    unsigned initial = g->pwm.prescale;
    unsigned fraction = (unsigned)(elapsed % divider) + g->pwm.prescale;
    uint64_t ticks = elapsed / divider + fraction / divider;
    g->pwm.prescale = (uint8_t)(fraction % divider);
    unsigned period = pwm_period_ticks(g);
    int center = (g->pwm.mode & 0x10) != 0;
    g->ext.pwm_events = 0;
    if (ticks) {
        if (center && g->pwm.active_period) {
            unsigned d_mid = g->pwm.active_period > g->pwm.phase ? g->pwm.active_period - g->pwm.phase
                                                                 : period - g->pwm.phase + g->pwm.active_period;
            if (ticks >= d_mid) g->ext.pwm_events |= 1;
        }
        if (ticks >= period - g->pwm.phase) g->ext.pwm_events |= 2;
    }
    // PWMF follows PWMINTC (default falling edge of PWM0), including output inversion.
    unsigned int_type = (g->ext.pwm_intc >> 4) & 3u;
    unsigned int_ch = g->ext.pwm_intc & 7u;
    if (int_ch > 5) int_ch = 0;
    unsigned duty = int_ch == 2 ? g->pwm.active_duty : g->channels.active[int_ch];
    unsigned width = duty * divider * (center ? 2u : 1u);
    unsigned dead = 1u + g->channels.dead_count + ((g->channels.dead_enable & 0x10u) << 4);
    int suppressed = (g->pwm.mode >> 6) == 1 && (g->channels.dead_enable & (1u << (int_ch / 2))) &&
                     (uint64_t)width * pwm_clock_cycles(g) <= dead;
    int inv = (g->pwm.invert >> int_ch) & 1;
    int valid = 0;
    unsigned edge = 0;
    if (int_type == 3) {
        valid = 1;
        edge = 0;
    } else if (int_type == 2 && center) {
        valid = g->pwm.active_period > 0;
        edge = g->pwm.active_period - 1;
    } else if (int_type == 1) {
        valid = duty && duty <= g->pwm.active_period && (!suppressed || g->channels.first_period);
        edge = inv ? duty : (center ? period - duty : 0);
    } else {
        valid = duty && duty <= g->pwm.active_period && (!suppressed || g->channels.first_period);
        edge = inv ? (center ? period - duty : 0) : duty;
    }
    if (valid) {
        unsigned distance = edge > g->pwm.phase ? edge - g->pwm.phase : period - g->pwm.phase + edge;
        unsigned match = distance * divider - initial;
        if (elapsed >= match) {
            uint64_t age = (elapsed - match) * pwm_clock_cycles(g) + pwm_clock_age(g);
            unsigned delay = pwm_clock_cycles(g) == 1 ? 2 : 3;
            if (age >= delay)
                g->channels.flag = 0x20;
            else
                g->channels.flag_delay = (uint8_t)(delay - age);
        }
    }
    if (ticks >= period - g->pwm.phase) g->channels.first_period = 0;
    if (g->channels.pending && ticks >= period - g->pwm.phase) {
        ticks -= period - g->pwm.phase;
        g->pwm.phase = 0;
        pwm_load(g);
        period = pwm_period_ticks(g);
    }
    g->pwm.phase = (g->pwm.phase + (unsigned)(ticks % period)) % period;
}

static emu_result_t access_word_byte(uint16_t *reg, unsigned shift, emu_access_t access, uint64_t *value) {
    if (access == EMU_WRITE)
        *reg = (uint16_t)((*reg & ~(255u << shift)) | ((uint8_t)*value << shift));
    else
        *value = (uint8_t)(*reg >> shift);
    return EMU_OK;
}

static emu_result_t pwm_access(n76e003_io_t *g, unsigned sfr, emu_access_t access, uint64_t *value) {
    uint8_t data = (uint8_t)*value;
    if (sfr == 0xf9 || sfr == 0xfa) {
        uint8_t *reg = sfr == 0xf9 ? &g->channels.dead_enable : &g->channels.dead_count;
        if (access == EMU_WRITE)
            *reg = data & (sfr == 0xf9 ? 0x17 : 0xff);
        else
            *value = *reg;
    } else if ((sfr >= 0xd1 && sfr <= 0xd5) || (sfr >= 0xd9 && sfr <= 0xdd)) {
        unsigned index = sfr & 7;
        unsigned channel = index - 2;
        uint16_t *reg = index == 1 ? &g->pwm.period : channel == 2 ? &g->pwm.duty : &g->channels.duty[channel];
        return access_word_byte(reg, sfr & 8 ? 0 : 8, access, value);
    } else if (access != EMU_WRITE) {
        switch (sfr) {
            case 0xd8: *value = g->pwm.run | g->channels.flag | g->channels.pending; break;
            case 0xdf: *value = g->pwm.mode; break;
            case 0xd6: *value = g->pwm.invert; break;
            case 0xd7: *value = g->channels.brake; break;
            case 0xde: *value = g->channels.primary; break;
        }
    } else {
        switch (sfr) {
            case 0xd8:
                if (data & 15u) return EMU_UNSUPPORTED;
                if (g->deferred && g->pwm.run && !(data & 0x80))
                    g->channels.stop = 0x80 | data;
                else
                    pwm_control(g, data);
                break;
            case 0xdf:
                if (((data & 0xc0) == 0xc0) || (g->pwm.run && g->pwm.mode != data)) return EMU_UNSUPPORTED;
                if ((data & 8) && !(g->pwm.mode & 8)) {
                    g->channels.input = (levels(g, 1) >> 4) & 1;
                    g->channels.debounce = 0;
                }
                if ((g->pwm.mode & 0x10) && !(data & 0x10) && g->pwm.phase > g->pwm.active_period)
                    g->pwm.phase = pwm_period_ticks(g) - g->pwm.phase;
                g->pwm.mode = data;
                g->pwm.prescale = 0;
                break;
            case 0xd6: g->pwm.invert = data & 0x3f; break;
            case 0xd7: g->channels.brake = data & (0x7f | g->channels.brake); break;
            case 0xde: g->channels.primary = data & 0x3f; break;
        }
    }
    return EMU_OK;
}

static void adc_start(n76e003_io_t *g, unsigned delay, int software) {
    if (!(g->adc.control[1] & 1) || (g->adc.control[0] & 0xc0)) return;
    g->adc.channel = g->adc.control[0] & 15u;
    g->adc.control[0] |= 0x40;
    // The software request takes effect at the end of the triggering
    // instruction. MOV direct,#imm and SETB then have the same residual time.
    g->adc_start_pending = software && g->deferred;
    // Driven rail inputs completed earlier than intermediate samples.
    // Use the slow observed boundary for unconnected and analog inputs.
    unsigned conversion = 32;
    unsigned channel = g->adc.channel;
    if (software && channel < 8 && !(g->adc.analog & (1u << channel))) {
        unsigned port = adc_port[channel], mask = 1u << adc_pin[channel];
        if ((driven(g, port) | g->external_mask[port]) & mask)
            conversion = (pad_levels(g, port) & mask) ? 29 : 30;
    }
    g->adc.clocks = (uint16_t)(conversion + g->adc.warmup + delay);
}

static void advance_adc(n76e003_io_t *g, uint64_t elapsed) {
    unsigned warmup = g->adc.warmup;
    g->adc.warmup = elapsed < warmup ? (uint16_t)(warmup - elapsed) : 0;
    if (g->adc_start_pending) {
        g->adc_start_pending = 0;
        g->adc.clocks -= (uint16_t)(warmup - g->adc.warmup);
    } else if (g->adc.clocks && elapsed >= g->adc.clocks) {
        unsigned channel = g->adc.channel;
        unsigned full = g->adc.reference_mv;
        unsigned input;
        if (channel == 8)
            input = g->adc.bandgap_mv;
        else if (g->adc.analog & (1u << channel))
            input = g->adc.input_mv[channel];
        else
            input = pad_levels(g, adc_port[channel]) & (1u << adc_pin[channel]) ? full : 0;
        g->adc.result = (uint16_t)(input >= full ? 4095 : (4095u * input + full / 2) / full);
        g->adc.control[0] = (g->adc.control[0] & 0x3f) | 0x80;
        g->adc.clocks = 0;
    } else if (g->adc.clocks) {
        g->adc.clocks -= (uint16_t)elapsed;
    }

    // The comparator sees the latched result even before the next conversion.
    if (g->adc.control[2] & 0x20) {
        int compare = (g->adc.result >= g->adc.threshold) != ((g->adc.control[2] & 0x40) != 0);
        if (compare && (g->adc.control[2] & 0x80)) pwm_brake(g);
        g->adc.control[2] = (g->adc.control[2] & ~0x10u) | (compare ? 0x10 : 0);
    }
    unsigned source = (g->adc.control[0] >> 4) & 3u;
    unsigned trigger = (g->adc.control[1] >> 2) & 3u;
    unsigned pin = source < 3 ? pwm_level(g, source * 2) : g->adc.control[1] & 0x40 ? (levels(g, 1) >> 3) & 1u : (levels(g, 0) >> 4) & 1u;
    if (g->adc.control[1] & 2) {
        int fire = 0;
        if (source < 3 && trigger == 2)
            fire = (g->pwm.mode & 0x10) ? (g->ext.pwm_events & 1) != 0 : (pin != g->adc.trigger_state && pin == 0);
        else if (source < 3 && trigger == 3)
            fire = (g->ext.pwm_events & 2) != 0;
        else if (source < 3 && trigger == 1 && !(g->pwm.mode & 0x10) && !((g->pwm.invert >> (source * 2)) & 1))
            fire = (g->ext.pwm_events & 2) != 0;
        else
            fire = pin != g->adc.trigger_state && trigger == pin;
        if (fire) adc_start(g, source == 3 ? 2u + g->adc.delay : 2u * g->adc.delay, 0);
    }
    g->adc.trigger_state = (uint8_t)pin;
}

static emu_result_t adc_access(n76e003_io_t *g, unsigned sfr, emu_access_t access, uint64_t *value) {
    uint8_t data = access == EMU_WRITE ? (uint8_t)*value : 0;
    if (sfr == 0xc2 || sfr == 0xc3) {
        if (access == EMU_WRITE) return EMU_UNSUPPORTED;
        *value = sfr == 0xc2 ? g->adc.result & 15u : g->adc.result >> 4;
        return EMU_OK;
    }
    if (sfr == 0xce || sfr == 0xcf) {
        unsigned shift = (sfr & 1u) * 4;
        unsigned mask = shift ? 0xff : 15;
        if (access == EMU_WRITE)
            g->adc.threshold = (uint16_t)((g->adc.threshold & ~(mask << shift)) | ((data & mask) << shift));
        else
            *value = (g->adc.threshold >> shift) & mask;
        return EMU_OK;
    }
    if (sfr == 0xe3) {
        if (access == EMU_WRITE)
            g->adc.delay = (g->adc.delay & 0x100u) | data;
        else
            *value = (uint8_t)g->adc.delay;
        return EMU_OK;
    }
    if (sfr == 0xf6) {
        if (access == EMU_WRITE)
            g->adc.disconnect = data;
        else
            *value = g->adc.disconnect;
        return EMU_OK;
    }
    unsigned index = sfr == 0xe8 ? 0 : sfr - 0xe0;
    if (access != EMU_WRITE) {
        *value = g->adc.control[index];
        return EMU_OK;
    }
    if (index == 0) {
        if ((data & 15u) > 8) return EMU_UNSUPPORTED;
        g->adc.control[0] = (data & ~0x40u) | (g->adc.control[0] & 0x40);
        if (data & 0x40) adc_start(g, 0, 1);
    } else if (index == 1) {
        unsigned source = (g->adc.control[0] >> 4) & 3u;
        if ((data & 2) && source == 3 && (data & 8)) return EMU_UNSUPPORTED;
        if ((data & 1) && !(g->adc.control[1] & 1)) g->adc.warmup = 240;
        if (!(data & 1)) {
            g->adc.clocks = g->adc.warmup = 0;
            g->adc.control[0] &= (uint8_t)~0x40u;
        }
        g->adc.control[1] = data & 0x4f;
    } else {
        g->adc.control[2] = (data & 0xe1) | ((data & 0x20) ? g->adc.control[2] & 0x10 : 0);
        g->adc.delay = (g->adc.delay & 0xffu) | ((data & 1u) << 8);
    }
    return EMU_OK;
}

static unsigned clock_divisor(const n76e003_io_t *g) { return g->ckdiv ? 2u * g->ckdiv : 1u; }

static unsigned system_hz(const n76e003_io_t *g) {
    unsigned hz = (g->oscillator ? 10000u : g->sysclk_hz) / clock_divisor(g);
    return hz ? hz : 1;
}

static uint64_t lirc_ticks(uint64_t elapsed, const n76e003_io_t *g, uint32_t *remainder) {
    elapsed *= clock_divisor(g);
    if (g->oscillator) return elapsed;
    uint32_t sysclk = g->sysclk_hz;
    uint64_t fraction = elapsed % sysclk * 10000 + *remainder;
    *remainder = (uint32_t)(fraction % sysclk);
    return elapsed / sysclk * 10000 + fraction / sysclk;
}

static void advance_wkt(n76e003_io_t *g, uint64_t elapsed) {
    static const uint16_t divisors[] = {1, 4, 16, 64, 256, 512, 1024, 2048};
    if (!(g->wkt_control & 8)) return;
    uint64_t lirc = lirc_ticks(elapsed, g, &g->wkt_phase);
    uint16_t divider = divisors[g->wkt_control & 7];
    lirc += g->wkt_div_phase;
    uint64_t ticks = lirc / divider;
    g->wkt_div_phase = (uint16_t)(lirc % divider);
    unsigned until_overflow = 256u - g->wkt_counter;
    if (ticks >= until_overflow) {
        g->wkt_control |= 0x10;
        g->wkt_counter = (uint8_t)(g->wkt_reload + (ticks - until_overflow) % (256u - g->wkt_reload));
    } else {
        g->wkt_counter += (uint8_t)ticks;
    }
}

static void advance_wdt(n76e003_io_t *g, uint64_t elapsed) {
    if (!(g->wdt_control & 0x80)) return;
    unsigned selection = g->wdt_control & 7;
    unsigned period = 64u << (selection ? selection + 1 : 0);
    uint64_t ticks = lirc_ticks(elapsed, g, &g->wdt_phase);
    if (ticks) g->wdt_control &= (uint8_t)~0x40u;
    if (ticks >= period - g->wdt_counter) g->wdt_control |= 0x20;
    g->wdt_counter = (uint16_t)((ticks % period + g->wdt_counter) % period);
}

static emu_result_t wdt_access(n76e003_io_t *g, emu_access_t access, uint64_t *value) {
    if (access != EMU_WRITE) {
        *value = g->wdt_control;
    } else {
        uint8_t old = g->wdt_control;
        uint8_t next = (uint8_t)*value;
        if (((old ^ next) & 0x87u) || (next & 0x40u)) {
            g->wdt_counter = 0;
            g->wdt_phase = 0;
        }
        g->wdt_control = (next & 0xd7u) | (old & next & 0x28u);
        if (!(next & 0x80u)) g->wdt_control &= (uint8_t)~0x40u;
    }
    return EMU_OK;
}

static unsigned bod_threshold(uint8_t control) {
    static const uint16_t millivolts[] = {4400, 3700, 2700, 2200};
    return millivolts[(control >> 4) & 3u];
}

static void advance_bod(n76e003_io_t *g, uint64_t elapsed) {
    if (!(g->bod_control & 0x80) || elapsed <= g->bod_settle) {
        g->bod_settle = elapsed < g->bod_settle ? (uint32_t)(g->bod_settle - elapsed) : 0;
        return;
    }
    elapsed -= g->bod_settle;
    g->bod_settle = 0;
    unsigned power = (g->bod_mode >> 1) & 3;
    unsigned hz = system_hz(g);
    if (power) {
        // LPBOD samples every 16, 64 or 256 nominal LIRC ticks. Carry the
        // sampling phase across threshold writes, independently of the filter.
        unsigned ticks = 16u << (2 * (power - 1));
        unsigned period = (unsigned)(((uint64_t)hz * ticks + 9999) / 10000);
        uint64_t phase = g->bod_sample_phase + elapsed;
        g->bod_sample_phase = (uint32_t)(phase % period);
        if (!g->bod_elapsed) {
            if (phase < period) return;
            elapsed = phase - period + 1;
        }
    }
    unsigned below = g->bod_control & 1u;
    unsigned threshold = bod_threshold(g->bod_control) + (below ? 50 : 0);
    if ((g->adc.reference_mv < threshold) == below) {
        g->bod_elapsed = 0;
        return;
    }
    unsigned analog_delay = (hz - 1) / 1000000 + 1;
    unsigned filter = power || g->oscillator ? (hz - 1) / 5000 + 1 : 32;
    unsigned required = analog_delay + (!below && (g->bod_mode & 1) ? filter : 0);
    if (g->bod_elapsed < required && elapsed < required - g->bod_elapsed) {
        g->bod_elapsed += (uint32_t)elapsed;
        return;
    }
    g->bod_elapsed = 0;
    g->bod_control ^= 1;
    g->bod_control |= 8;
}

static emu_result_t bod_access(n76e003_io_t *g, unsigned sfr, emu_access_t access, uint64_t *value) {
    if (access != EMU_WRITE) {
        *value = sfr == 0xa3 ? g->bod_control : g->bod_mode;
    } else if (sfr == 0xab) {
        if ((*value ^ g->bod_mode) & 6u) g->bod_sample_phase = 0;
        g->bod_mode = (uint8_t)*value & 7u;
        g->bod_elapsed = 0;
    } else {
        uint8_t data = (uint8_t)*value;
        if ((data & 0x84u) == 0x84u && g->adc.reference_mv < bod_threshold(data)) return EMU_UNSUPPORTED;
        if ((data & 0x80) && !(g->bod_control & 0x80)) g->bod_settle = system_hz(g) / 5000;
        if ((data ^ g->bod_control) & 0xb0u) g->bod_elapsed = 0;
        g->bod_control = (data & 0xb4u) | (g->bod_control & data & 0x0au) | (g->bod_control & (data >> 7));
    }
    return EMU_OK;
}

static emu_result_t wkt_access(n76e003_io_t *g, unsigned sfr, emu_access_t access, uint64_t *value) {
    if (access != EMU_WRITE) {
        *value = sfr == 0x86 ? g->wkt_reload : g->wkt_control;
    } else if (sfr == 0x86) {
        if (g->wkt_control & 8) return EMU_UNSUPPORTED;
        g->wkt_reload = (uint8_t)*value;
    } else {
        uint8_t control = (uint8_t)*value & 0x1f;
        if ((control & 8) && !(g->wkt_control & 8)) {
            g->wkt_counter = g->wkt_reload;
            g->wkt_phase = 0;
        }
        if ((g->wkt_control ^ control) & 15) g->wkt_div_phase = 0;
        g->wkt_control = control;
    }
    return EMU_OK;
}

static void timer_request(const emu_bus_t *bus, uint32_t core, unsigned source, unsigned flag, unsigned delay) {
    // The four-timer priority sweep separates the last two arbitration
    // clocks from the delay before an isolated request can start entry.
    if (delay) source |= MCS51_IRQ_CONTENDER;
    bus->interrupt(bus->context, core, source, flag && delay <= 2);
}

static void prepare_sfr(void *ptr, const emu_bus_t *bus, uint32_t core) {
    n76e003_io_t *g = ptr;
    for (unsigned timer = 0; timer < 2; ++timer) {
        timer_request(bus, core, 2 + timer * 2, g->timer[TCON] & (0x20u << (timer * 2)), g->irq_delay[timer]);
    }
    bus->interrupt(bus->context, core, 1, (g->timer[TCON] & 2) && !g->ext_delay[0]);
    bus->interrupt(bus->context, core, 3, (g->timer[TCON] & 8) && !g->ext_delay[1]);
    bus->interrupt(bus->context, core, 5, (g->uart[0].control & 3u) != 0);
    bus->interrupt(bus->context, core, 8, g->pin_irq[3] && !g->pin_delay);
    bus->interrupt(bus->context, core, 9, (g->bod_control & 8u) != 0);
    timer_request(bus, core, 6, g->t2con & 0x80, g->t2irq);
    bus->interrupt(bus->context, core, 7, ((g->i2c.control & 8u) != 0) || ((g->ext.i2toc & 1u) != 0));
    bus->interrupt(bus->context, core, 10, (g->spi.status & 0xb0u) != 0);
    bus->interrupt(bus->context, core, 11, (g->wdt_control & 0x20u) != 0);
    bus->interrupt(bus->context, core, 12, (g->adc.control[0] & 0x80u) != 0);
    bus->interrupt(bus->context, core, 13, (g->capcon[0] & 7) != 0);
    bus->interrupt(bus->context, core, 14, g->channels.flag != 0);
    bus->interrupt(bus->context, core, 15, (g->channels.brake & 0x80) != 0);
    bus->interrupt(bus->context, core, 16, (g->uart[1].control & 3u) != 0);
    timer_request(bus, core, 17, g->t3con & 0x10, g->t3irq);
    bus->interrupt(bus->context, core, 18, (g->wkt_control & 0x10) != 0);
    g->deferred = 1;
}

static void advance_sfr(void *ptr, uint64_t elapsed) {
    n76e003_io_t *g = ptr;
    if (g->pcon & 2u) {
        if (elapsed) {
            sample_pin_interrupts(g, elapsed);
            advance_wkt(g, elapsed);
            advance_wdt(g, elapsed);
            advance_bod(g, elapsed);
        }
        g->pending_index = g->deferred = 0;
        g->timer1_overflows = 0;
        return;
    }
    if (elapsed && g->pending_index && g->pending_index != CKCON + 1) {
        unsigned index = g->pending_index - 1;
        // Timer control and counter writes take effect one clock before the
        // instruction boundary. Starts and clock selection apply at the boundary.
        advance_timer(g, 0, elapsed - 1);
        advance_timer(g, 1, elapsed - 1);
        uint8_t value = (g->timer[index] & ~g->pending_mask) | g->pending_value;
        uint8_t start = index == TCON ? (value & ~g->timer[TCON]) & 0x50 : 0;
        int split_start = index == TMOD && (value & 3) == 3 && (g->timer[TMOD] & 3) != 3;
        if (!split_start) write_timer(g, index, value & ~start);
        advance_timer(g, 0, 1);
        advance_timer(g, 1, 1);
        if (start) write_timer(g, TCON, g->timer[TCON] | start);
        if (split_start) write_timer(g, TMOD, value);
    } else {
        advance_timer(g, 0, elapsed);
        advance_timer(g, 1, elapsed);
        if (g->pending_index) write_timer(g, g->pending_index - 1, g->pending_value);
    }
    // The GPIO-level model samples once per instruction boundary. Stable
    // external transitions and GPIO-generated edges are counted on P0.5.
    if (elapsed) {
        if (g->timer[CKCON] & 2) g->ext.clo_level ^= (uint8_t)(elapsed & 1u);
        advance_pwm(g, elapsed);
        if (g->channels.stop) {
            pwm_control(g, g->channels.stop & 0x7f);
            g->channels.stop = 0;
        }
        sample_timer_inputs(g);
        sample_pin_interrupts(g, elapsed);
        advance_capture(g, elapsed);
        uint64_t timer3_overflows = advance_timer3(g, elapsed);
        uint8_t port0 = levels(g, 0);
        for (unsigned i = 0; i < 2; ++i) {
            unsigned mode = g->uart[i].control >> 6;
            unsigned doubled = (i ? g->t3con : g->pcon) & 0x80u;
            int fixed = mode == 2;
            uint64_t ticks = !mode ? elapsed : fixed ? elapsed : i || (g->t3con & 0x20u) ? timer3_overflows : g->timer1_overflows;
            unsigned divider = !mode ? ((g->uart[i].control & 0x20u) ? 2u : 12u) : fixed ? (doubled ? 32 : 64) : (i || doubled ? 16 : 32);
            unsigned pin = i ? 2 : g->uart0_swap ? 6 : 7;
            n76e003_uart_advance(&g->uart[i], ticks, divider, (port0 >> pin) & 1u);
        }
        advance_adc(g, elapsed);
        advance_wkt(g, elapsed);
        advance_wdt(g, elapsed);
        advance_bod(g, elapsed);
        if (g->i2c.control & 0x40) {
            // Read the released open-drain line independently of this controller's driver.
            unsigned remap = g->i2c.control & 1u;
            unsigned scl_port = remap ? 0 : 1;
            unsigned scl_mask = remap ? 4 : 8;
            unsigned sda_mask = remap ? 0x40 : 0x10;
            int scl = !((g->external_mask[scl_port] & ~g->external[scl_port]) & scl_mask);
            int sda = !((g->external_mask[1] & ~g->external[1]) & sda_mask);
            n76e003_i2c_advance(&g->i2c, elapsed, scl, sda);
            if (g->ext.i2toc & 4u) {
                uint32_t limit = (g->ext.i2toc & 2u) ? 65536u : 16384u;
                uint64_t next = (uint64_t)g->ext.i2toc_count + elapsed;
                if (next >= limit) {
                    g->ext.i2toc |= 1u;
                    g->ext.i2toc_count = (uint32_t)(next % limit);
                } else {
                    g->ext.i2toc_count = (uint32_t)next;
                }
            }
        }
        n76e003_spi_advance(&g->spi, elapsed, levels(g, 0), levels(g, 1));
    }
    g->pending_index = g->deferred = 0;
    g->timer1_overflows = 0;
}

static emu_result_t timer2_access(n76e003_io_t *g, unsigned sfr, emu_access_t access, uint64_t *value) {
    if (sfr >= 0xe4 && sfr <= 0xe7) return access_word_byte(&g->capture[(sfr - 0xe4) / 2], (sfr & 1) * 8, access, value);
    if (sfr == 0xed || sfr == 0xee) return access_word_byte(&g->capture[2], (sfr - 0xed) * 8, access, value);
    if (sfr == 0xca || sfr == 0xcb) return access_word_byte(&g->reload2, (sfr & 1) * 8, access, value);
    if (sfr == 0xcc || sfr == 0xcd) {
        if (access == EMU_WRITE && !(g->t2con & 1)) g->t2match = 0;
        return access_word_byte(&g->timer2, (sfr & 1) * 8, access, value);
    }
    uint8_t *reg = sfr == 0xc8 ? &g->t2con : sfr == 0xc9 ? &g->t2mod : sfr >= 0xf1 ? &g->capmux[sfr - 0xf1] : &g->capcon[sfr - 0x92];
    if (access != EMU_WRITE) {
        *value = *reg;
        return EMU_OK;
    }
    uint8_t data = (uint8_t)*value;
    if (sfr == 0xc8) {
        data &= 0x85;
        if ((data & 4) && !(*reg & 4)) {
            g->t2prescale = 0;
            g->t2start = g->deferred;
        }
        if (!(data & 4) && (*reg & 4)) g->t2stop = g->deferred;
        if (((data ^ *reg) & 1) || !(data & 4)) g->t2match = 0;
        if (!(data & 0x80)) g->t2irq = 0;
    } else if (sfr == 0xc9 && (data & 0x70) != (*reg & 0x70)) {
        g->t2prescale = 0;
    } else if (sfr == 0x92) {
        data &= 0x77;
        for (unsigned channel = 0; channel < 3; ++channel)
            if (!(data & (0x10u << channel))) g->cap_delay[channel] = 0;
    } else if (sfr == 0x93) {
        data &= 0x3f;
    } else if (sfr == 0x94) {
        data &= 0x70;
    } else if (sfr == 0xf2) {
        data &= 0x0f;
    }
    *reg = data;
    return EMU_OK;
}

static emu_result_t timer3_access(n76e003_io_t *g, unsigned sfr, emu_access_t access, uint64_t *value) {
    if (sfr != 0xc4) {
        if (access == EMU_WRITE && (g->t3con & 8)) return EMU_UNSUPPORTED;
        return access_word_byte(&g->reload3, (sfr - 0xc5) * 8, access, value);
    }
    if (access == EMU_WRITE) {
        uint8_t next = (uint8_t)*value;
        // An overflow on the stop clock survives a simultaneous flag clear.
        if (g->deferred && (g->t3con & 8) && !(next & 8)) {
            // The flag also wins over a clear in the first two clocks
            // after overflow, before the request reaches arbitration.
            if (g->t3irq < TIMER_IRQ_DELAY - 1) g->t3con &= (uint8_t)~0x10u;
            advance_timer3(g, 1);
            next |= g->t3con & 0x10;
        }
        if ((next & 8u) && !(g->t3con & 8u)) {
            int carry = g->timer3 == 0xffff && !(next & 7);
            g->timer3 = g->reload3;
            g->t3prescale = 0;
            g->t3start = g->deferred ? 1 + carry : 0;
        } else if ((next ^ g->t3con) & 7u) {
            g->t3prescale = 0;
        }
        if (!(next & 0x10)) g->t3irq = 0;
        g->t3con = next;
    } else {
        // A running timer exposes TF3 one SYSCLK after the reload.
        // Arbitration and stop-clock collisions use the original event.
        *value = g->t3con;
        if ((g->t3con & 8) && g->t3irq == TIMER_IRQ_DELAY) *value &= ~0x10u;
    }
    return EMU_OK;
}

// The measured CONFIG reserves the top KiB for LDROM. Only emulate APROM
// operations in the qualified 16 MHz configuration. The mapped code storage
// participates in machine snapshots and remains read-only to ordinary stores.
static emu_result_t iap_access(n76e003_io_t *g, unsigned sfr, emu_access_t access, uint64_t *value) {
    uint8_t *reg;
    switch (sfr) {
        case 0x9f: reg = &g->iap.chip; break;
        case 0xa5: reg = &g->iap.enable; break;
        case 0xa6: reg = &g->iap.low; break;
        case 0xa7: reg = &g->iap.high; break;
        case 0xae: reg = &g->iap.data; break;
        case 0xaf: reg = &g->iap.command; break;
        case 0xa4: {
            if (access != EMU_WRITE) {
                *value = 0;
                return EMU_OK;
            }
            g->iap.stall = 0;
            if (!(*value & 1) || !(g->iap.chip & 1)) return EMU_OK;
            unsigned address = (g->iap.high << 8) | g->iap.low;
            uint8_t *flash = ((n76e003_device_t *)g)->aprom;
            if (g->iap.command == 0x00 || g->iap.command == 0x0b || g->iap.command == 0x0c || g->iap.command == 0xc0 ||
                g->iap.command == 0x04) {
                if (g->iap.command == 0x00) {
                    if (address >= 0x4400) return EMU_UNSUPPORTED;
                    g->iap.data = flash[address];
                } else if (g->iap.command == 0x0b) {
                    g->iap.data = 0xda;
                } else if (g->iap.command == 0x0c) {
                    g->iap.data = (address & 1) ? 0x36 : 0x50;
                } else if (g->iap.command == 0xc0) {
                    static const uint8_t cfg[5] = {0xef, 0xfe, 0xff, 0xff, 0xff};
                    g->iap.data = address < 5 ? cfg[address] : 0xff;
                } else {
                    g->iap.data = 0xff;
                }
                g->iap.stall = 15; // 27 measured clocks less 12 for TA, trigger and counter control.
                return EMU_OK;
            }
            if (g->iap.command != 0x21 && g->iap.command != 0x22) return EMU_UNSUPPORTED;
            if (system_hz(g) != 16000000 || address >= 0x4400) return EMU_UNSUPPORTED;
            if (!g->iap.enable || (g->bod_control & 0x81) == 0x81) {
                g->iap.chip |= 0x40;
                return EMU_OK;
            }
            if (g->iap.command == 0x22) {
                memset(flash + (address & ~127u), 0xff, 128);
                g->iap.stall = 80929; // 80941 measured clocks less 12 for TA, trigger and counter control.
            } else {
                flash[address] &= g->iap.data;
                g->iap.stall = 334; // 346 measured clocks less the same 12-clock sequence.
            }
            g->iap.modified = 1;
            return EMU_OK;
        }
        default: return EMU_UNSUPPORTED;
    }
    if (access != EMU_WRITE) {
        *value = *reg;
    } else if (sfr == 0x9f) {
        if (*value & ~0x41u) return EMU_UNSUPPORTED;
        *reg = (uint8_t)*value & (1 | (*reg & 0x40));
    } else {
        if (sfr == 0xa5 && (*value & ~1u)) return EMU_UNSUPPORTED;
        *reg = (uint8_t)*value;
    }
    return EMU_OK;
}

static emu_result_t io_access(void *ptr, uint32_t core, emu_access_t access, uint64_t address, unsigned width, uint64_t *value) {
    (void)core;
    n76e003_io_t *g = ptr;
    unsigned offset = (unsigned)(address - EMU_N76E003_DATA_BASE);
    if (offset == EMU_N76E003_IAP_CYCLES_OFFSET && (width == 4 || width == 1) && access == EMU_READ) {
        *value = width == 4 ? g->iap.stall : g->iap.modified;
        return EMU_OK;
    }
    if (offset >= EMU_N76E003_IAP_CYCLES_OFFSET) return EMU_UNSUPPORTED;
    if (offset == EMU_MCS51_TCON_MASKED_WRITE_OFFSET) {
        if (width != 2 || access != EMU_WRITE) return EMU_UNSUPPORTED;
        return timer_access(g, TCON, access, value, (uint8_t)(*value >> 8));
    }
    if (width != 1 || access == EMU_FETCH) return EMU_UNSUPPORTED;
    if (offset == EMU_N76E003_CLOCK_CHANGED_OFFSET) {
        if (access != EMU_READ) return EMU_UNSUPPORTED;
        *value = g->clock_changed;
        return EMU_OK;
    }
    if (offset == EMU_MCS51_TIMER_IRQ_ACK_OFFSET) {
        if (access != EMU_WRITE || !*value || *value > 18) return EMU_UNSUPPORTED;
        // Only sources with a hardware auto-clear change when acknowledged.
        if (*value == 2 || *value == 4) write_timer(g, TCON, g->timer[TCON] & (*value == 2 ? ~0x20u : ~0x80u));
        if (*value == 1 || *value == 3) {
            unsigned edge = *value == 1 ? 1 : 4;
            if (g->timer[TCON] & edge) write_timer(g, TCON, g->timer[TCON] & (uint8_t) ~(edge << 1));
        }
        if (*value == 17) {
            g->t3con &= (uint8_t)~0x10u;
            g->t3irq = 0;
        }
        return EMU_OK;
    }
    unsigned sfr = 0x80 | (offset & 0x7f);
    if (offset >= EMU_MCS51_SFR_OFFSET + 128 && offset < EMU_MCS51_PORT_LATCH_OFFSET) {
        if (sfr == 0xb7) {
            if (access == EMU_WRITE)
                g->ext.pwm_intc = (uint8_t)*value & 0x37u;
            else
                *value = g->ext.pwm_intc;
            return EMU_OK;
        }
        if (sfr == 0xf3) return n76e003_spi_access(&g->spi, 0x1f3, access, value);
        if (sfr == 0xc4 || sfr == 0xc5 || sfr == 0xcc || sfr == 0xcd)
            return access_word_byte(&g->channels.duty[4 + (sfr & 1)], sfr & 8 ? 0 : 8, access, value);
        if (sfr == 0xd2 || sfr == 0xd3 || sfr == 0xda || sfr == 0xdb) return pwm_access(g, sfr, access, value);
        if (sfr != 0xc6 || (access == EMU_WRITE && (*value & ~0x2eu))) return EMU_UNSUPPORTED;
        if (access == EMU_WRITE)
            g->pwm.route = (uint8_t)*value;
        else
            *value = g->pwm.route;
        return EMU_OK;
    }
    if ((sfr & 15u) == 0 && sfr <= 0xb0) {
        unsigned port = (sfr - 0x80) >> 4;
        if (access == EMU_WRITE) {
            if (offset >= EMU_MCS51_PORT_LATCH_OFFSET) return EMU_UNSUPPORTED;
            if (port == 1 && g->deferred && (g->pwm.mode & 8) && ((g->latch[1] ^ *value) & 0x10))
                g->channels.pin_write = 1;
            g->latch[port] = (uint8_t)*value;
        } else {
            *value = offset >= EMU_MCS51_PORT_LATCH_OFFSET ? g->latch[port] : levels(g, port);
        }
        return EMU_OK;
    }
    if (sfr >= 0x88 && sfr <= 0x8e && offset < EMU_MCS51_SFR_OFFSET + 128) return timer_access(g, sfr - 0x88, access, value, 0xff);
    if (sfr == 0x86 || sfr == 0x8f) return wkt_access(g, sfr, access, value);
    if (sfr >= 0x95 && sfr <= 0x97) {
        if (access != EMU_WRITE) {
            *value = sfr == 0x95 ? g->ckdiv : sfr == 0x96 ? 0x30 | g->oscillator : g->ext.cken;
        } else if (sfr == 0x97) {
            uint8_t next = (uint8_t)*value & 0xf1u;
            if ((g->ext.cken ^ next) & 0xf0u) g->clock_changed = 1;
            g->ext.cken = next;
        } else if (sfr == 0x96) {
            uint8_t next = (uint8_t)*value & 6u;
            if ((next & 2u) && !(g->ext.cken & 0xc0u)) {
                g->ext.cken |= 1u;
            } else if (next & 2u) {
                g->ext.cken |= 1u; // Unstabilized external clock sets CKSWTF while recording OSC=2.
            }
            if (g->oscillator != next) g->clock_changed = 1;
            g->oscillator = next;
        } else {
            uint8_t next = (uint8_t)*value;
            if (g->ckdiv != next) g->clock_changed = 1;
            g->ckdiv = next;
        }
        return EMU_OK;
    }
    if (sfr == 0x9f || (sfr >= 0xa4 && sfr <= 0xa7) || sfr == 0xae || sfr == 0xaf) return iap_access(g, sfr, access, value);
    if (sfr == 0xaa) return wdt_access(g, access, value);
    if (sfr == 0xa3 || sfr == 0xab) return bod_access(g, sfr, access, value);
    if (sfr == 0xbf) {
        if (access != EMU_WRITE) {
            *value = g->ext.i2toc;
        } else {
            uint8_t next = (uint8_t)*value & 7u;
            if (!(next & 4u) || ((g->ext.i2toc ^ next) & 6u)) g->ext.i2toc_count = 0;
            g->ext.i2toc = next;
        }
        return EMU_OK;
    }
    if ((sfr >= 0xbc && sfr <= 0xbe) || sfr == 0xc0 || sfr == 0xc1) return n76e003_i2c_access(&g->i2c, sfr, access, value);
    if (sfr == 0x87 || sfr == 0xa2) {
        uint8_t *reg = sfr == 0x87 ? &g->pcon : &g->uart0_swap;
        if (access != EMU_WRITE)
            *value = *reg;
        else
            *reg = (uint8_t)*value;
        return EMU_OK;
    }
    if (sfr == 0x98 || sfr == 0x99 || sfr == 0xa9 || sfr == 0xb9)
        return n76e003_uart_access(&g->uart[0], sfr, g->pcon & 0x40u, access, value);
    if (sfr == 0xf8 || sfr == 0x9a || sfr == 0xba || sfr == 0xbb)
        return n76e003_uart_access(&g->uart[1], sfr, g->t3con & 0x40u, access, value);
    if ((sfr >= 0x92 && sfr <= 0x94) || (sfr >= 0xe4 && sfr <= 0xe7) || (sfr >= 0xc8 && sfr <= 0xcd) || sfr == 0xed || sfr == 0xee ||
        sfr == 0xf1 || sfr == 0xf2)
        return timer2_access(g, sfr, access, value);
    if (sfr == 0xc2 || sfr == 0xc3 || sfr == 0xce || sfr == 0xcf || (sfr >= 0xe1 && sfr <= 0xe3) || sfr == 0xe8 || sfr == 0xf6)
        return adc_access(g, sfr, access, value);
    if (sfr >= 0xf3 && sfr <= 0xf5) return n76e003_spi_access(&g->spi, sfr, access, value);
    if (sfr >= 0xc4 && sfr <= 0xc6) return timer3_access(g, sfr, access, value);
    if ((sfr >= 0xd1 && sfr <= 0xdf) || sfr == 0xf9 || sfr == 0xfa) return pwm_access(g, sfr, access, value);
    if (sfr >= 0xe9 && sfr <= 0xec) {
        uint8_t *reg = &g->pin_irq[sfr - 0xe9];
        if (access != EMU_WRITE) {
            *value = *reg;
        } else if (sfr == 0xec) {
            uint8_t edge = pin_irq_edge_mask(g->pin_irq[0]);
            *reg = (*reg & ~edge) | ((uint8_t)*value & edge);
        } else {
            *reg = (uint8_t)*value;
            if (sfr == 0xe9) g->pin_levels = levels(g, *reg & 3);
        }
        return EMU_OK;
    }
    uint8_t *reg;
    switch (sfr) {
        case 0xb1: reg = &g->mode1[0]; break;
        case 0xb2: reg = &g->mode2[0]; break;
        case 0xb3: reg = &g->mode1[1]; break;
        case 0xb4: reg = &g->mode2[1]; break;
        case 0xb5: reg = &g->p2s; break;
        case 0xac: reg = &g->mode1[3]; break;
        case 0xad: reg = &g->mode2[3]; break;
        default: return EMU_UNSUPPORTED;
    }
    if (access == EMU_WRITE)
        *reg = (uint8_t)*value;
    else
        *value = *reg;
    return EMU_OK;
}

static emu_result_t io_save(const void *ptr, void *data, size_t *size) {
    if (!size) return EMU_INVALID;
    if (data && *size < sizeof(n76e003_io_t)) return EMU_INVALID;
    *size = sizeof(n76e003_io_t);
    if (data) memcpy(data, ptr, *size);
    return EMU_OK;
}

static emu_result_t io_restore(void *ptr, const void *data, size_t size) {
    if (!data) return EMU_INVALID;
    if (size == sizeof(n76e003_io_t)) {
        memcpy(ptr, data, size);
        return EMU_OK;
    }
    n76e003_io_t *g = ptr;
    if (size == offsetof(n76e003_io_t, ext) || size == offsetof(n76e003_io_t, iap) ||
        size == offsetof(n76e003_io_t, bod_sample_phase) ||
        size == offsetof(n76e003_io_t, channels) || size == offsetof(n76e003_io_t, ckdiv)) {
        reset_io(g);
        memcpy(g, data, size);
        return EMU_OK;
    }
    size_t before_bod = offsetof(n76e003_io_t, bod_settle);
    if (size == (before_bod + 7u) / 8u * 8u) {
        reset_io(g);
        memcpy(g, data, before_bod);
        return EMU_OK;
    }
    size_t before_i2c = offsetof(n76e003_io_t, i2c);
    if (size == (before_i2c + 7u) / 8u * 8u) {
        reset_io(g);
        memcpy(g, data, before_i2c);
        return EMU_OK;
    }
    size_t before_wdt = offsetof(n76e003_io_t, wdt_phase);
    if (size == (before_wdt + 7u) / 8u * 8u) {
        reset_io(g);
        memcpy(g, data, before_wdt);
        return EMU_OK;
    }
    size_t before_uart = offsetof(n76e003_io_t, uart);
    if (size == (before_uart + 3u) / 4u * 4u) {
        reset_io(g);
        memcpy(g, data, before_uart);
        return EMU_OK;
    }
    if (size != sizeof(n76e003_legacy_io_t)) return EMU_INVALID;
    n76e003_legacy_io_t old;
    memcpy(&old, data, size);
    reset_io(g);
    _Static_assert(offsetof(n76e003_io_t, ext_sample) == offsetof(n76e003_legacy_io_t, t0_sample), "I/O snapshot prefix");
    memcpy(g, &old, offsetof(n76e003_legacy_io_t, t0_sample));
    g->timer_sample = (g->timer_sample & ~0x20u) | old.t0_sample;
    g->t2con = old.t2con;
    g->t2mod = old.t2mod;
    g->t2prescale = old.t2prescale;
    g->t2start = old.t2start;
    g->capmux[0] = old.capmux;
    g->cap_pin[0] = g->cap_pin[1] = old.cap_pin;
    memcpy(g->capcon, old.capcon, sizeof(old.capcon));
    memcpy(g->cap_stable, old.cap_stable, sizeof(old.cap_stable));
    memcpy(g->cap_delay, old.cap_delay, sizeof(old.cap_delay));
    g->timer2 = old.timer2;
    memcpy(g->capture, old.capture, sizeof(old.capture));
    g->pwm = old.pwm;
    return EMU_OK;
}

static void n76e003_destroy(void *ptr) { free(ptr); }

emu_machine_t *emu_n76e003_create(const void *image, size_t size, uint32_t clock_hz) {
    if ((!image && size) || size > APROM_MAX || !clock_hz) return NULL;
    emu_machine_t *m = emu_machine_create(clock_hz);
    if (!m) return NULL;
    n76e003_device_t *d = calloc(1, sizeof(*d));
    if (!d) {
        emu_machine_destroy(m);
        return NULL;
    }
    m->owned_device = d;
    m->owned_device_free = n76e003_destroy;
    memset(d->aprom, 0xff, sizeof(d->aprom));
    if (size) memcpy(d->aprom, image, size);
    d->io.adc.reference_mv = 3300;
    d->io.adc.bandgap_mv = 1220;
    d->io.sysclk_hz = clock_hz;
    reset_io(&d->io);
    static const emu_device_ops_t io_ops = {.access = io_access,
                                            .reset = reset_io,
                                            .advance = advance_sfr,
                                            .prepare_core = prepare_sfr,
                                            .save = io_save,
                                            .restore = io_restore};
    const emu_cpu_config_t cfg = {
        .architecture = EMU_ARCH_MCS51,
        .model = EMU_MCS51_MODEL_N76E003,
        .clock_hz = clock_hz,
        .code_size = APROM_MAX,
        .data_base = EMU_N76E003_DATA_BASE,
        .data_size = 256,
    };
    uint32_t core;
    if (emu_machine_map_memory(m, 0, d->aprom, sizeof(d->aprom), 0) != EMU_OK ||
        emu_machine_map_ram(m, EMU_N76E003_DATA_BASE, 256, 1) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET, 128, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_SFR_OFFSET + 128, 128, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_PORT_LATCH_OFFSET, 128, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_TIMER_IRQ_ACK_OFFSET, 2, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_MCS51_TCON_MASKED_WRITE_OFFSET, 2, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_device(m, EMU_N76E003_DATA_BASE + EMU_N76E003_IAP_CYCLES_OFFSET, 4, &io_ops, &d->io) != EMU_OK ||
        emu_machine_map_ram(m, EMU_N76E003_DATA_BASE + EMU_MCS51_XDATA_OFFSET, XRAM_SIZE, 1) != EMU_OK ||
        emu_machine_add_cpu(m, emu_mcs51_backend(), &cfg, 0, &core) != EMU_OK) {
        emu_machine_destroy(m);
        return NULL;
    }
    return m;
}

emu_result_t emu_n76e003_load_aprom(emu_machine_t *m, const void *image, size_t size) {
    if (!m || m->owned_device_free != n76e003_destroy || !image || !size || size > APROM_MAX) return EMU_INVALID;
    n76e003_device_t *d = m->owned_device;
    memcpy(d->aprom, image, size);
    memset(d->aprom + size, 0xff, APROM_MAX - size);
    return EMU_OK;
}

emu_result_t emu_n76e003_set_gpio_input(emu_machine_t *m, unsigned port, uint8_t mask, uint8_t bits) {
    if (!m || m->owned_device_free != n76e003_destroy || port > 3 || (mask & ~port_mask(port))) return EMU_INVALID;
    n76e003_io_t *g = &((n76e003_device_t *)m->owned_device)->io;
    g->external_mask[port] = mask;
    g->external[port] = bits & mask;
    return EMU_OK;
}

emu_result_t emu_n76e003_get_gpio(const emu_machine_t *m, unsigned port, uint8_t *pins, uint8_t *strong_output) {
    if (!m || m->owned_device_free != n76e003_destroy || port > 3 || !pins || !strong_output) return EMU_INVALID;
    const n76e003_io_t *g = &((const n76e003_device_t *)m->owned_device)->io;
    *pins = levels(g, port);
    *strong_output = driven(g, port);
    return EMU_OK;
}

emu_result_t emu_n76e003_set_analog_input(emu_machine_t *m, unsigned channel, uint16_t millivolts) {
    if (!m || m->owned_device_free != n76e003_destroy || channel >= 8) return EMU_INVALID;
    n76e003_io_t *g = &((n76e003_device_t *)m->owned_device)->io;
    if (millivolts > 5500 && millivolts != UINT16_MAX) return EMU_INVALID;
    if (millivolts == UINT16_MAX) {
        g->adc.analog &= (uint8_t) ~(1u << channel);
    } else {
        g->adc.analog |= (uint8_t)(1u << channel);
        g->adc.input_mv[channel] = millivolts;
    }
    return EMU_OK;
}

emu_result_t emu_n76e003_set_supply(emu_machine_t *m, uint16_t millivolts) {
    if (!m || m->owned_device_free != n76e003_destroy || !millivolts || millivolts > 5500) return EMU_INVALID;
    n76e003_io_t *g = &((n76e003_device_t *)m->owned_device)->io;
    if ((g->bod_control & 0x84u) == 0x84u && millivolts < bod_threshold(g->bod_control)) return EMU_UNSUPPORTED;
    g->adc.reference_mv = millivolts;
    return EMU_OK;
}
