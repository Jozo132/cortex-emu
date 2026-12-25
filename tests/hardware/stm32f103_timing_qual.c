#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))
#define REG8(addr) (*(volatile uint8_t *)(addr))

#define REPORT_BASE 0x20003000u
#define INPUT_SEED 0x200034E0u
#define DMA_SRC 0x20003500u
#define DMA_DST 0x20003600u

/* Cortex-M3 SCS / DWT / NVIC */
#define DEMCR REG32(0xE000EDFCu)
#define DWT_CTRL REG32(0xE0001000u)
#define DWT_CYCCNT REG32(0xE0001004u)
#define NVIC_ISER0 REG32(0xE000E100u)
#define NVIC_ICER0 REG32(0xE000E180u)
#define NVIC_ISPR0 REG32(0xE000E200u)
#define NVIC_ICPR0 REG32(0xE000E280u)
#define NVIC_IPR_BASE 0xE000E400u
#define SCB_VTOR REG32(0xE000ED08u)

/* STM32F103C8 RCC / FLASH / TIM1 / TIM2 / GPIOA / DMA1 */
#define RCC_CR REG32(0x40021000u)
#define RCC_CFGR REG32(0x40021004u)
#define RCC_AHBENR REG32(0x40021014u)
#define RCC_APB2ENR REG32(0x40021018u)
#define RCC_APB1ENR REG32(0x4002101Cu)
#define FLASH_ACR REG32(0x40022000u)
#define GPIOA_IDR REG32(0x40010808u)
#define TIM1_CR1 REG32(0x40012C00u)
#define TIM1_CNT REG32(0x40012C24u)
#define TIM1_PSC REG32(0x40012C28u)
#define TIM1_ARR REG32(0x40012C2Cu)
#define TIM2_CR1 REG32(0x40000000u)
#define TIM2_CNT REG32(0x40000024u)
#define TIM2_PSC REG32(0x40000028u)
#define TIM2_ARR REG32(0x4000002Cu)
#define DMA1_ISR REG32(0x40020000u)
#define DMA1_IFCR REG32(0x40020004u)
#define DMA1_CCR1 REG32(0x40020008u)
#define DMA1_CNDTR1 REG32(0x4002000Cu)
#define DMA1_CPAR1 REG32(0x40020010u)
#define DMA1_CMAR1 REG32(0x40020014u)

typedef struct {
    uint32_t magic;
    uint32_t status;
    uint32_t count;
    uint32_t fault;
    struct {
        uint32_t id;
        uint32_t value;
    } entries[120];
} probe_report_t;

#define REPORT ((volatile probe_report_t *)REPORT_BASE)

static volatile uint32_t irq_mode;
static volatile uint32_t irq_hits;
static volatile uint32_t sram_scratch[4];

static void record(uint32_t id, uint32_t value) {
    uint32_t idx = REPORT->count;
    if (idx < 120u) {
        REPORT->entries[idx].id = id;
        REPORT->entries[idx].value = value;
        REPORT->count = idx + 1u;
    }
}

static void dwt_enable(void) {
    DEMCR |= (1u << 24); /* TRCENA */
    DWT_CYCCNT = 0u;
    DWT_CTRL |= 1u; /* CYCCNTENA */
    __asm volatile("dsb\n isb" ::: "memory");
}

static inline uint32_t t_start(void) {
    __asm volatile("dsb\n isb" ::: "memory");
    return DWT_CYCCNT;
}

static inline uint32_t t_elapsed(uint32_t t0) {
    __asm volatile("dsb" ::: "memory");
    return DWT_CYCCNT - t0;
}

static void switch_to_hsi_8mhz(uint32_t prftbe) {
    /* Switch SYSCLK to HSI (8 MHz) */
    RCC_CFGR &= ~3u;
    while (((RCC_CFGR >> 2) & 3u) != 0u) {
    }
    /* Turn off PLL so PLLMUL can be changed cleanly */
    RCC_CR &= ~(1u << 24);
    while (RCC_CR & (1u << 25)) {
    }
    /* HPRE=/1, PPRE1=/1, PPRE2=/1 */
    RCC_CFGR &= ~((0xFu << 4) | (0x7u << 8) | (0x7u << 11));
    FLASH_ACR = (prftbe ? (1u << 4) : 0u) | 0u; /* 0-WS */
    __asm volatile("dsb\n isb" ::: "memory");
}

static void set_clock_pll(uint32_t pllmul_bits, uint32_t ws, uint32_t prftbe, uint32_t ppre1_bits, uint32_t ppre2_bits) {
    switch_to_hsi_8mhz(prftbe);
    FLASH_ACR = (prftbe ? (1u << 4) : 0u) | (ws & 0x7u);
    /* PLLSRC=0 (HSI/2 = 4 MHz), PLLMUL, PPRE1, PPRE2 */
    uint32_t cfgr = RCC_CFGR;
    cfgr &= ~((0xFu << 18) | (1u << 16) | (0x7u << 8) | (0x7u << 11) | (0xFu << 4));
    cfgr |= ((pllmul_bits & 0xFu) << 18) | ((ppre1_bits & 0x7u) << 8) | ((ppre2_bits & 0x7u) << 11);
    RCC_CFGR = cfgr;
    RCC_CR |= (1u << 24); /* PLLON */
    while (!(RCC_CR & (1u << 25))) {
    }
    RCC_CFGR = (RCC_CFGR & ~3u) | 2u; /* SW = PLL */
    while (((RCC_CFGR >> 2) & 3u) != 2u) {
    }
    __asm volatile("dsb\n isb" ::: "memory");
}

static void set_apb_divs(uint32_t ppre1_bits, uint32_t ppre2_bits) {
    uint32_t cfgr = RCC_CFGR;
    cfgr &= ~((0x7u << 8) | (0x7u << 11));
    cfgr |= ((ppre1_bits & 0x7u) << 8) | ((ppre2_bits & 0x7u) << 11);
    RCC_CFGR = cfgr;
    __asm volatile("dsb\n isb" ::: "memory");
}

__attribute__((noinline)) static uint32_t leaf_noop(uint32_t x) {
    __asm volatile("" : "+r"(x));
    return x;
}

static void irq28_handler(void) {
    irq_hits++;
    if (irq_mode == 1u) {
        /* Tail-chain: pend IRQ29 (equal priority) before returning */
        irq_mode = 0u;
        NVIC_ISPR0 = (1u << 29);
    } else if (irq_mode == 2u) {
        /* Nesting: pend IRQ29 (higher priority) -> preempts immediately */
        irq_mode = 0u;
        NVIC_ISPR0 = (1u << 29);
        __asm volatile("dsb\n isb\n nop\n nop" ::: "memory");
    }
}

static void irq29_handler(void) { irq_hits += 10u; }

static void default_handler(void) {
    REPORT->fault = 1u;
    REPORT->status = 3u;
    for (;;) {
    }
}

__attribute__((noinline)) static uint32_t measure_alu_32(void) {
    uint32_t v = 1u;
    uint32_t t0 = t_start();
    __asm volatile(".syntax unified\n"
                   ".rept 32\n"
                   "adds %0, #1\n"
                   ".endr\n"
                   : "+l"(v)::"cc");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[0] = v;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_muls_32(void) {
    uint32_t v = 3u, k = 5u;
    uint32_t t0 = t_start();
    __asm volatile(".syntax unified\n"
                   ".rept 32\n"
                   "muls %0, %1, %0\n"
                   ".endr\n"
                   : "+l"(v)
                   : "l"(k)
                   : "cc");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[0] = v;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_umull_16(void) {
    uint32_t lo = 3u, hi = 0u, a = 0x12345679u, b = 0x9E3779B9u;
    uint32_t t0 = t_start();
    __asm volatile(".syntax unified\n"
                   ".rept 16\n"
                   "umull %0, %1, %2, %3\n"
                   ".endr\n"
                   : "=&r"(lo), "=&r"(hi)
                   : "r"(a), "r"(b));
    uint32_t dt = t_elapsed(t0);
    sram_scratch[0] = lo ^ hi;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_udiv_16(void) {
    uint32_t q = 0u, n = 0x12345678u, d = 0x1357u;
    uint32_t t0 = t_start();
    __asm volatile(".syntax unified\n"
                   ".rept 16\n"
                   "udiv %0, %1, %2\n"
                   ".endr\n"
                   : "=&r"(q)
                   : "r"(n), "r"(d));
    uint32_t dt = t_elapsed(t0);
    sram_scratch[0] = q;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_branch_taken_16(void) {
    uint32_t a = 0u;
    uint32_t t0 = t_start();
    __asm volatile(".rept 16\n"
                   "cmp %0, #0\n"
                   "beq 1f\n"
                   "nop\n"
                   "1:\n"
                   ".endr\n" ::"l"(a)
                   : "cc");
    return t_elapsed(t0);
}

__attribute__((noinline)) static uint32_t measure_branch_nottaken_16(void) {
    uint32_t a = 0u;
    uint32_t t0 = t_start();
    __asm volatile(".rept 16\n"
                   "cmp %0, #1\n"
                   "beq 1f\n"
                   "nop\n"
                   "1:\n"
                   ".endr\n" ::"l"(a)
                   : "cc");
    return t_elapsed(t0);
}

__attribute__((noinline)) static uint32_t measure_calls_16(void) {
    uint32_t v = 7u;
    uint32_t t0 = t_start();
    for (uint32_t i = 0; i < 16u; i++) v = leaf_noop(v);
    uint32_t dt = t_elapsed(t0);
    sram_scratch[0] = v;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_sram_ldr_32(const volatile uint32_t *p) {
    uint32_t tmp;
    uint32_t t0 = t_start();
    __asm volatile(".rept 32\n"
                   "ldr %0, [%1, #0]\n"
                   ".endr\n"
                   : "=&l"(tmp)
                   : "l"(p)
                   : "memory");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[1] = tmp;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_sram_str_32(volatile uint32_t *p) {
    uint32_t val = 0x5Au;
    uint32_t t0 = t_start();
    __asm volatile(".rept 32\n"
                   "str %0, [%1, #0]\n"
                   ".endr\n" ::"l"(val),
                   "l"(p)
                   : "memory");
    return t_elapsed(t0);
}

__attribute__((noinline)) static uint32_t measure_sram_mixed_16(volatile uint32_t *p) {
    uint32_t v = 1u;
    uint32_t t0 = t_start();
    __asm volatile(".syntax unified\n"
                   ".rept 16\n"
                   "str %0, [%1, #0]\n"
                   "ldr %0, [%1, #0]\n"
                   "adds %0, #1\n"
                   ".endr\n"
                   : "+l"(v)
                   : "l"(p)
                   : "cc", "memory");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[1] = v;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_flash_seq_32(uint32_t base) {
    uint32_t tmp;
    uint32_t t0 = t_start();
    __asm volatile(".set off, 0\n"
                   ".rept 32\n"
                   "ldr %0, [%1, #off]\n"
                   ".set off, off + 4\n"
                   ".endr\n"
                   : "=&l"(tmp)
                   : "l"(base)
                   : "memory");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[2] = tmp;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_flash_strided_32(uint32_t base) {
    uint32_t tmp, p = base;
    uint32_t t0 = t_start();
    __asm volatile(".syntax unified\n"
                   ".rept 32\n"
                   "ldr %0, [%1, #0]\n"
                   "adds %1, #16\n"
                   ".endr\n"
                   : "=&l"(tmp), "+l"(p)::"cc", "memory");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[2] = tmp;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_apb_read_32(volatile uint32_t *reg) {
    uint32_t tmp;
    uint32_t t0 = t_start();
    __asm volatile(".rept 32\n"
                   "ldr %0, [%1, #0]\n"
                   ".endr\n"
                   : "=&l"(tmp)
                   : "l"(reg)
                   : "memory");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[3] = tmp;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_apb_write_32(volatile uint32_t *reg) {
    uint32_t val = 0u;
    uint32_t t0 = t_start();
    __asm volatile(".rept 32\n"
                   "str %0, [%1, #0]\n"
                   ".endr\n" ::"l"(val),
                   "l"(reg)
                   : "memory");
    return t_elapsed(t0);
}

__attribute__((noinline)) static uint32_t measure_apb_isolated_write_16(volatile uint32_t *reg) {
    uint32_t val = 0u;
    uint32_t t0 = t_start();
    __asm volatile(".rept 16\n"
                   "str %0, [%1, #0]\n"
                   "nop\n"
                   "nop\n"
                   "nop\n"
                   ".endr\n" ::"l"(val),
                   "l"(reg)
                   : "memory");
    return t_elapsed(t0);
}

__attribute__((noinline)) static uint32_t measure_sram_ldr_64_dma(const volatile uint32_t *p, uint32_t ccr_bits, uint32_t count) {
    DMA1_CCR1 = 0u;
    DMA1_IFCR = 0xFu;
    DMA1_CPAR1 = DMA_SRC;
    DMA1_CMAR1 = DMA_DST;
    DMA1_CNDTR1 = count;
    uint32_t tmp;
    uint32_t t0 = t_start();
    if (ccr_bits) DMA1_CCR1 = ccr_bits;
    __asm volatile(".rept 64\n"
                   "ldr %0, [%1, #0]\n"
                   ".endr\n"
                   : "=&l"(tmp)
                   : "l"(p)
                   : "memory");
    uint32_t dt = t_elapsed(t0);
    if (ccr_bits) {
        while (!(DMA1_ISR & 2u)) {
        }
        DMA1_CCR1 = 0u;
        DMA1_IFCR = 0xFu;
    }
    sram_scratch[3] = tmp;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_dma_complete_32(uint32_t count) {
    DMA1_CCR1 = 0u;
    DMA1_IFCR = 0xFu;
    DMA1_CPAR1 = DMA_SRC;
    DMA1_CMAR1 = DMA_DST;
    DMA1_CNDTR1 = count;
    uint32_t t0 = t_start();
    DMA1_CCR1 = (1u << 14) | (2u << 10) | (2u << 8) | (1u << 7) | (1u << 6) | 1u; /* MEM2MEM 32-bit */
    while (!(DMA1_ISR & 2u)) {
    }
    uint32_t dt = t_elapsed(t0);
    DMA1_CCR1 = 0u;
    DMA1_IFCR = 0xFu;
    return dt;
}

static void run_seeded_concurrent(uint32_t seed) {
    uint32_t s = seed ? seed : 0x13579BDFu;
    uint32_t iters = 8u + (s & 0x1Fu); /* 8..39 iterations */
    sram_scratch[0] = 0x11111111u;
    sram_scratch[1] = 0x22222222u;
    sram_scratch[2] = 0x33333333u;
    sram_scratch[3] = 0x44444444u;
    DMA1_CCR1 = 0u;
    DMA1_IFCR = 0xFu;
    DMA1_CPAR1 = DMA_SRC;
    DMA1_CMAR1 = DMA_DST;
    DMA1_CNDTR1 = 64u;
    TIM2_CR1 = 1u;

    uint32_t acc = s;
    uint32_t t0 = t_start();
    DMA1_CCR1 = (1u << 14) | (2u << 10) | (2u << 8) | (1u << 7) | (1u << 6) | 1u;
    for (uint32_t i = 0; i < iters; i++) {
        s = s * 1664525u + 1013904223u;
        acc ^= s;
        sram_scratch[i & 3u] = acc;
        acc += sram_scratch[(i + 1u) & 3u];
        if (i & 1u)
            TIM2_ARR = 0x1000u + (i & 7u);
        else
            acc ^= TIM2_ARR;
    }
    while (!(DMA1_ISR & 2u)) {
    }
    uint32_t dt = t_elapsed(t0);
    DMA1_CCR1 = 0u;
    DMA1_IFCR = 0xFu;
    TIM2_CR1 = 0u;
    record(0x7601u, dt);
    record(0x7602u, acc);
}

void reset_handler(void) {
    __asm volatile("cpsid i");
    REPORT->magic = 0xF103CAFEu;
    REPORT->status = 1u;
    REPORT->count = 0u;
    REPORT->fault = 0u;

    SCB_VTOR = 0x20000000u;
    RCC_AHBENR |= 1u;                 /* DMA1EN */
    RCC_APB2ENR |= (1u << 2) | (1u << 11); /* IOPAEN | TIM1EN */
    RCC_APB1ENR |= 1u;                /* TIM2EN */
    TIM1_ARR = 0xFFFFu;
    TIM1_PSC = 0u;
    TIM2_ARR = 0xFFFFu;
    TIM2_PSC = 0u;

    for (uint32_t i = 0; i < 64u; i++) REG32(DMA_SRC + i * 4u) = 0xA5000000u | i;
    sram_scratch[0] = 0x12345678u;

    /* 64 MHz PLL (HSI/2 * 16), 2-WS Flash, PRFTBE=1, APB1=/2 (32MHz), APB2=/1 (64MHz) */
    set_clock_pll(14u, 2u, 1u, 4u, 0u);
    dwt_enable();

    /* 1. CPU @ 64 MHz (SRAM) */
    record(0x7001u, measure_alu_32());
    record(0x7002u, measure_muls_32());
    record(0x7003u, measure_branch_taken_16());
    record(0x7004u, measure_branch_nottaken_16());
    record(0x7005u, measure_calls_16());
    record(0x7006u, measure_umull_16());
    record(0x7007u, measure_udiv_16());

    /* 2. SRAM load/store & mixed @ 64 MHz */
    record(0x7101u, measure_sram_ldr_32(&sram_scratch[0]));
    record(0x7102u, measure_sram_str_32(&sram_scratch[0]));
    record(0x7103u, measure_sram_mixed_16(&sram_scratch[0]));

    /* 3. Flash data reads @ 64 MHz (2-WS), 32 MHz (1-WS), 8 MHz (0-WS) */
    set_clock_pll(14u, 2u, 0u, 4u, 0u); /* 64 MHz 2-WS PRFTBE=0 */
    record(0x7201u, measure_flash_seq_32(0x08000000u));
    set_clock_pll(14u, 2u, 1u, 4u, 0u); /* 64 MHz 2-WS PRFTBE=1 */
    record(0x7202u, measure_flash_seq_32(0x08000000u));
    record(0x7203u, measure_flash_strided_32(0x08000000u));
    set_clock_pll(6u, 1u, 1u, 0u, 0u); /* 32 MHz 1-WS PRFTBE=1 */
    record(0x7204u, measure_flash_seq_32(0x08000000u));
    switch_to_hsi_8mhz(0u); /* 8 MHz 0-WS PRFTBE=0 */
    record(0x7205u, measure_flash_seq_32(0x08000000u));

    /* Back to 64 MHz 2-WS PRFTBE=1 */
    set_clock_pll(14u, 2u, 1u, 4u, 0u);

    /* 4. APB2 (TIM1) & APB1 (TIM2) dividers & GPIOA @ 64 MHz */
    set_apb_divs(4u, 0u); /* APB1=/2 (32MHz), APB2=/1 (64MHz) */
    record(0x7301u, measure_apb_read_32(&TIM1_CNT));
    record(0x7302u, measure_apb_write_32(&TIM1_PSC));
    record(0x7303u, measure_apb_read_32(&TIM2_CNT));
    record(0x7304u, measure_apb_write_32(&TIM2_PSC));
    set_apb_divs(5u, 5u); /* APB1=/4 (16MHz), APB2=/4 (16MHz) */
    record(0x7305u, measure_apb_read_32(&TIM2_CNT));
    record(0x7306u, measure_apb_write_32(&TIM2_PSC));
    record(0x7307u, measure_apb_isolated_write_16(&TIM2_PSC));
    set_apb_divs(4u, 0u);
    record(0x7308u, measure_apb_read_32(&GPIOA_IDR));

    /* 5. Interrupts @ 64 MHz (SRAM vectors: IRQ28=TIM2, IRQ29=TIM3) */
    NVIC_ICER0 = 0xFFFFFFFFu;
    NVIC_ICPR0 = 0xFFFFFFFFu;
    REG8(NVIC_IPR_BASE + 28u) = 0x80u; /* prio 8 */
    REG8(NVIC_IPR_BASE + 29u) = 0x80u; /* equal prio 8 */
    NVIC_ISER0 = (1u << 28) | (1u << 29);
    __asm volatile("cpsie i");

    /* 5a. Single IRQ */
    irq_mode = 0u;
    irq_hits = 0u;
    uint32_t t0 = t_start();
    NVIC_ISPR0 = (1u << 28);
    __asm volatile("dsb\n isb" ::: "memory");
    record(0x7401u, t_elapsed(t0));

    /* 5b. Tail-chained back-to-back IRQs (equal priority) */
    irq_mode = 1u;
    irq_hits = 0u;
    t0 = t_start();
    NVIC_ISPR0 = (1u << 28);
    __asm volatile("dsb\n isb" ::: "memory");
    record(0x7402u, t_elapsed(t0));

    /* 5c. Preempting nested IRQ (IRQ29 prio 0 > IRQ28 prio 8) */
    REG8(NVIC_IPR_BASE + 29u) = 0x00u;
    irq_mode = 2u;
    irq_hits = 0u;
    t0 = t_start();
    NVIC_ISPR0 = (1u << 28);
    __asm volatile("dsb\n isb" ::: "memory");
    record(0x7403u, t_elapsed(t0));

    /* 5d. Pending while masked -> CPSIE I */
    irq_mode = 0u;
    irq_hits = 0u;
    __asm volatile("cpsid i");
    NVIC_ISPR0 = (1u << 28);
    __asm volatile("dsb\n isb" ::: "memory");
    t0 = t_start();
    __asm volatile("cpsie i\n isb" ::: "memory");
    record(0x7404u, t_elapsed(t0));
    __asm volatile("cpsid i");
    NVIC_ICER0 = (1u << 28) | (1u << 29);

    /* 6. DMA1 contention & transfer widths @ 64 MHz */
    record(0x7501u, measure_sram_ldr_64_dma(&sram_scratch[0], 0u, 0u));
    record(0x7502u, measure_sram_ldr_64_dma(&sram_scratch[0], (1u << 14) | (2u << 10) | (2u << 8) | (1u << 7) | (1u << 6) | 1u, 64u));
    record(0x7503u, measure_sram_ldr_64_dma(&sram_scratch[0], (1u << 14) | (1u << 10) | (1u << 8) | (1u << 7) | (1u << 6) | 1u, 128u));
    record(0x7504u, measure_sram_ldr_64_dma(&sram_scratch[0], (1u << 14) | (0u << 10) | (0u << 8) | (1u << 7) | (1u << 6) | 1u, 256u));
    record(0x7505u, measure_dma_complete_32(64u));

    /* 7. Seeded concurrent workload */
    run_seeded_concurrent(REG32(INPUT_SEED));

    REPORT->status = 2u;
    for (;;) {
        __asm volatile("nop");
    }
}

__attribute__((section(".vectors"), used)) const uint32_t vectors[48] = {
    [0] = 0x20005000u,
    [1] = (uint32_t)reset_handler,
    [2] = (uint32_t)default_handler,  /* NMI */
    [3] = (uint32_t)default_handler,  /* HardFault */
    [4] = (uint32_t)default_handler,  /* MemManage */
    [5] = (uint32_t)default_handler,  /* BusFault */
    [6] = (uint32_t)default_handler,  /* UsageFault */
    [11] = (uint32_t)default_handler, /* SVCall */
    [14] = (uint32_t)default_handler, /* PendSV */
    [15] = (uint32_t)default_handler, /* SysTick */
    [44] = (uint32_t)irq28_handler,   /* IRQ 28 (TIM2) */
    [45] = (uint32_t)irq29_handler,   /* IRQ 29 (TIM3) */
};
