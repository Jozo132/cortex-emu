#include <stdint.h>

#define REG(address) (*(volatile uint32_t *)(address))
#define RCC 0x40021000u
#define DWT_CYCCNT REG(0xe0001004u)
#define DMA 0x40020008u
#define ROUNDS 192u
#define TRANSFERS 2048u
#define DMA_WORDS 256u
#define DMA_ROUNDS 384u
#define STAMP 0xa2f033eeu
#define MAX_CYCLES 12000000u

typedef struct {
    uint32_t seed, mask, done, failure, cycles, rounds;
    uint32_t sent[4], signatures[4], timer[3], nested, misc_count, misc_expected, irq_signature, irq_expected;
    uint32_t overlap, spi2_status, timer_order, fault_pc, fault_status, spurious_timers;
} report_t;
static volatile report_t *const report = (void *)0x20000200u;
static volatile uint32_t *const vectors = (void *)0x20000000u;
static volatile uint32_t *const counts = (void *)0x20000300u;
static volatile uint32_t *const source = (void *)0x20002800u;
static volatile uint32_t *const destination = (void *)0x20003000u;
static const uint32_t timer_bases[] = {0x40000000u, 0x40000400u, 0x40000800u};
static const uint32_t timer_limit[] = {48, 39, 31};
static const uint32_t ports[] = {0x40013000u, 0x40003800u, 0x40013800u, 0x40004400u};
static volatile uint32_t *const depth = (void *)0x200003c0u;

static inline void barrier(void) { __asm__ volatile("dsb; isb" ::: "memory"); }
static inline void disable(void) { __asm__ volatile("cpsid i" ::: "memory"); }
static inline void enable(void) { __asm__ volatile("cpsie i" ::: "memory"); }
static inline unsigned active_exception(void) {
    unsigned ipsr;
    __asm__ volatile("mrs %0,ipsr" : "=r"(ipsr));
    return ipsr;
}
static uint32_t next(uint32_t value) {
    value ^= value << 13;
    value ^= value >> 17;
    return value ^ (value << 5);
}
static uint32_t digest(uint32_t hash, uint32_t value) { return (hash ^ value) * 16777619u; }
static void stop(uint32_t failure) {
    disable();
    report->failure = failure;
    for (unsigned i = 0; i < 3; i++) REG(timer_bases[i]) = 0;
    REG(DMA) = 0;
    report->done = STAMP;
    barrier();
    for (;;) __asm__ volatile("nop");
}
static void fault(void) {
    report->fault_pc = active_exception();
    report->fault_status = REG(0xe000ed28u);
    stop(1);
}
static void timer_handler(void) {
    const unsigned i = active_exception() - 44;
    if (!(REG(timer_bases[i] + 0x10) & 1u)) {
        report->spurious_timers++;
        return;
    }
    REG(timer_bases[i] + 0x10) = 0;
    if (*depth) report->nested++;
    (*depth)++;
    const unsigned n = ++report->timer[i];
    report->timer_order = digest(report->timer_order, i);
    if (i == 2 && n <= timer_limit[i]) {
        /* Pending during the low priority blocking handler exercises preemption. */
        REG(0xe000e204u) = 1u << (40u - 32u);
    }
    volatile uint32_t work = n;
    for (unsigned k = 0; k < 32 + 28 * i; k++) work = next(work + k);
    if (n >= timer_limit[i]) {
        REG(timer_bases[i]) = 0;
        REG(timer_bases[i] + 0x0c) = 0;
    }
    (*depth)--;
    barrier();
}
static void avalanche_handler(void) {
    const unsigned irq = active_exception() - 16;
    counts[irq]++;
    if (irq == 40) {
        if (*depth) report->nested++;
        return;
    }
    if (irq == 0) REG(0xe000e204u) = 1u << (40u - 32u);
    report->misc_count++;
    report->irq_signature += 0x9e3779b9u * (irq + 1);
}
static void pin(unsigned port, unsigned pin, unsigned mode) {
    const uint32_t addr = port + 4u * (pin / 8u);
    const unsigned shift = 4u * (pin % 8u);
    REG(addr) = (REG(addr) & ~(15u << shift)) | mode << shift;
}
static void configure(void) {
    REG(RCC + 0x04) = 4u << 8; /* HSI, APB1/2 split, APB1 timers double their clock. */
    REG(0x40022000u) = 16;
    REG(RCC + 0x14) = 1;
    REG(RCC + 0x18) = (1u << 2) | (1u << 3) | (1u << 12) | (1u << 14);
    REG(RCC + 0x1c) = 7u | (1u << 14) | (1u << 17);
    for (unsigned i = 0; i < 60; i++) vectors[i] = (uint32_t)(uintptr_t)fault;
    for (unsigned irq = 0; irq < 43; irq++) {
        vectors[irq + 16] = (uint32_t)(uintptr_t)avalanche_handler;
        *(volatile uint8_t *)(0xe000e400u + irq) = 0x50 + (irq % 8) * 16;
        counts[irq] = 0;
    }
    *depth = 0;
    REG(0xe000ed08u) = 0x20000000u;
    REG(0xe000ed0cu) = 0x05fa0000u;
    *(volatile uint8_t *)(0xe000e400u + 40) = 0;
    for (unsigned i = 0; i < 3; i++) {
        vectors[44 + i] = (uint32_t)(uintptr_t)timer_handler;
        *(volatile uint8_t *)(0xe000e41cu + i) = 0x20 + (i * 16u);
        REG(timer_bases[i]) = 0;
        REG(timer_bases[i] + 0x28) = 0;
        REG(timer_bases[i] + 0x2c) = 2330 + i * 1738;
        REG(timer_bases[i] + 0x14) = 1;
        REG(timer_bases[i] + 0x10) = 0;
        REG(timer_bases[i] + 0x0c) = 1;
    }
    REG(0xe000e280u) = UINT32_MAX;
    REG(0xe000e284u) = UINT32_MAX;
    REG(0xe000e100u) = 0xffffffffu;
    REG(0xe000e104u) = 0x00000107u;
    REG(0xe000edfcu) |= 1u << 24;
    DWT_CYCCNT = 0;
    REG(0xe0001000u) = 1;
    /* PA5/SCK and PA7/MOSI, PA9/USART1_TX, PA2/USART2_TX.
       PB13/PB15 are SPI2 outputs, independent from the wired bus. */
    if (report->mask & 1u) {
        pin(0x40010800u, 5, 10);
        pin(0x40010800u, 7, 10);
    }
    if (report->mask & 2u) {
        pin(0x40010c00u, 13, 10);
        pin(0x40010c00u, 15, 10);
    }
    if (report->mask & 4u) pin(0x40010800u, 9, 10);
    if (report->mask & 8u) pin(0x40010800u, 2, 10);
    for (unsigned i = 0; i < 4; i++) {
        report->signatures[i] = 2166136261u;
        if (!(report->mask & (1u << i))) continue;
        if (i < 2) {
            REG(ports[i] + 0x00) = 0x344u | i * 8u;
        } else {
            REG(ports[i] + 0x08) = i == 2 ? 80 : 56;
            REG(ports[i] + 0x0c) = 0x2008u;
        }
    }
    for (unsigned i = 0; i < DMA_WORDS; i++) {
        source[i] = next(report->seed + i);
        destination[i] = 0;
    }
    for (unsigned i = 0; i < 3; i++) REG(timer_bases[i]) = 1;
}
static unsigned service_lanes(void) {
    unsigned busy = 0;
    for (unsigned i = 0; i < 4; i++) {
        if (!(report->mask & (1u << i))) continue;
        const uint32_t base = ports[i];
        const uint32_t sr = REG(base + (i < 2 ? 8u : 0u));
        const uint32_t n = report->sent[i];
        if (i < 2 && (sr & 1u)) (void)REG(base + 0x0c);
        if (n < TRANSFERS && (sr & (i < 2 ? 2u : 128u))) {
            const uint8_t byte = (uint8_t)next(report->seed + n * 0x12345u + i * 0x54321u);
            REG(base + (i < 2 ? 0x0cu : 4u)) = byte;
            report->signatures[i] = digest(report->signatures[i], byte);
            report->sent[i] = n + 1;
        }
    }
    /* Sample the independent shifters after all lanes have been fed. */
    for (unsigned i = 0; i < 4; i++) {
        if (!(report->mask & (1u << i))) continue;
        const uint32_t status = REG(ports[i] + (i < 2 ? 8u : 0u));
        if (i < 2 ? (status & 0x80u) : !(status & 0x40u)) busy |= 1u << i;
    }
    if ((busy & (busy - 1u)) != 0 && REG(DMA + 4)) report->overlap++;
    report->spi2_status = REG(ports[1] + 8);
    return busy;
}
static void send_avalanche(uint32_t sequence) {
    uint32_t low = (sequence | 1u) & 0x0fffffffu;
    uint32_t high = (sequence >> 16) & 7u;
    for (unsigned irq = 0; irq < 35; irq++) {
        const uint32_t bit = 1u << (irq & 31u);
        if ((irq < 32 ? low : high) & bit) {
            report->misc_expected++;
            report->irq_expected += 0x9e3779b9u * (irq + 1);
        }
    }
    disable();
    REG(0xe000e200u) = low;
    REG(0xe000e204u) = high;
    enable();
    barrier();
}
static void start_dma(void) {
    REG(DMA) = 0;
    REG(DMA - 4) = 15;
    REG(DMA + 4) = DMA_WORDS;
    REG(DMA + 8) = (uint32_t)(uintptr_t)source;
    REG(DMA + 12) = (uint32_t)(uintptr_t)destination;
    REG(DMA) = 0x4ac1u;
}
__attribute__((section(".entry"))) void entry(void) {
    disable();
    configure();
    enable();
    uint32_t state = report->seed;
    unsigned busy = 0, dma_rounds = 0;
    for (;;) {
        if (dma_rounds < DMA_ROUNDS && !REG(DMA + 4)) {
            if (dma_rounds && destination[0] != source[0]) stop(4);
            source[0] = next(report->seed + dma_rounds);
            start_dma();
            dma_rounds++;
        }
        busy = service_lanes();
        if (DWT_CYCCNT >= MAX_CYCLES) {
            report->cycles = DWT_CYCCNT;
            stop(2);
        }
        if (report->rounds < ROUNDS && report->misc_count == report->misc_expected) {
            state = next(state);
            send_avalanche(state);
            report->rounds++;
        }
        if (report->rounds != ROUNDS || report->misc_count != report->misc_expected || dma_rounds < DMA_ROUNDS || REG(DMA + 4)) continue;
        if (report->timer[0] != timer_limit[0] || report->timer[1] != timer_limit[1] || report->timer[2] != timer_limit[2]) continue;
        if (busy) continue;
        unsigned lane;
        for (lane = 0; lane < 4; lane++)
            if ((report->mask & (1u << lane)) && report->sent[lane] < TRANSFERS) break;
        if (lane != 4) continue;
        report->cycles = DWT_CYCCNT;
        if (report->irq_signature != report->irq_expected) stop(3);
        for (unsigned i = 0; i < DMA_WORDS; i++)
            if (destination[i] != source[i]) stop(4);
        stop(0);
    }
}
