#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))

#define REPORT_BASE 0x20001000u
#define INPUT_SEED 0x200014E0u
#define DMA_SRC 0x20001500u
#define DMA_DST 0x20001600u

/* Cortex-M0+ SCS / SysTick / NVIC */
#define SYST_CSR REG32(0xE000E010u)
#define SYST_RVR REG32(0xE000E014u)
#define SYST_CVR REG32(0xE000E018u)
#define NVIC_ISER REG32(0xE000E100u)
#define NVIC_ICER REG32(0xE000E180u)
#define NVIC_ISPR REG32(0xE000E200u)
#define NVIC_ICPR REG32(0xE000E280u)
#define NVIC_IPR4 REG32(0xE000E410u)
#define SCB_VTOR REG32(0xE000ED08u)

/* STM32C011 RCC / FLASH / TIM3 / GPIOA / DMA1 */
#define RCC_CR REG32(0x40021000u)
#define RCC_CFGR REG32(0x40021008u)
#define RCC_AHBENR REG32(0x40021038u)
#define RCC_IOPENR REG32(0x40021034u)
#define RCC_APBENR1 REG32(0x4002103Cu)
#define FLASH_ACR REG32(0x40022000u)
#define GPIOA_IDR REG32(0x50000010u)
#define TIM3_CR1 REG32(0x40000400u)
#define TIM3_PSC REG32(0x40000428u)
#define TIM3_ARR REG32(0x4000042Cu)
#define TIM3_CNT REG32(0x40000424u)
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

static void systick_reset(void) {
    SYST_CSR = 0u;
    SYST_RVR = 0x00FFFFFFu;
    SYST_CVR = 0u;
    SYST_CSR = 5u; /* ENABLE | CLKSOURCE=HCLK */
}

static inline uint32_t t_start(void) {
    SYST_CVR = 0u;
    __asm volatile("dsb\n isb" ::: "memory");
    return SYST_CVR;
}

static inline uint32_t t_elapsed(uint32_t t0) {
    uint32_t t1 = SYST_CVR;
    return (t0 - t1) & 0x00FFFFFFu;
}

static void set_clock_48mhz_1ws(uint32_t prften, uint32_t icen) {
    FLASH_ACR = (FLASH_ACR & ~(0x7u | (1u << 8) | (1u << 9))) | 1u | (prften ? (1u << 8) : 0u) | (icen ? (1u << 9) : 0u);
    while ((FLASH_ACR & 0x7u) != 1u) {
    }
    /* HSIDIV = /1 (bits 13:11 = 0) -> 48 MHz */
    RCC_CR &= ~(0x7u << 11);
    RCC_CFGR &= ~((0xFu << 8) | (0x7u << 12)); /* HPRE=/1, PPRE=/1 */
    __asm volatile("dsb\n isb" ::: "memory");
}

static void set_clock_12mhz_0ws(void) {
    RCC_CR = (RCC_CR & ~(0x7u << 11)) | (2u << 11); /* HSIDIV = /4 -> 12 MHz */
    RCC_CFGR &= ~((0xFu << 8) | (0x7u << 12));
    FLASH_ACR = (FLASH_ACR & ~(0x7u | (1u << 8) | (1u << 9))); /* 0-WS, PRFTEN=0, ICEN=0 */
    while ((FLASH_ACR & 0x7u) != 0u) {
    }
    __asm volatile("dsb\n isb" ::: "memory");
}

static void set_apb_div(uint32_t ppre_bits) {
    RCC_CFGR = (RCC_CFGR & ~(0x7u << 12)) | ((ppre_bits & 0x7u) << 12);
    __asm volatile("dsb\n isb" ::: "memory");
}

__attribute__((noinline)) static uint32_t leaf_noop(uint32_t x) {
    __asm volatile("" : "+r"(x));
    return x;
}

static void irq16_handler(void) {
    irq_hits++;
    if (irq_mode == 1u) {
        /* Tail-chain: pend IRQ19 (equal priority) before returning */
        irq_mode = 0u;
        NVIC_ISPR = (1u << 19);
    } else if (irq_mode == 2u) {
        /* Nesting: pend IRQ19 (higher priority) -> preempts immediately */
        irq_mode = 0u;
        NVIC_ISPR = (1u << 19);
        __asm volatile("dsb\n isb\n nop\n nop" ::: "memory");
    }
}

static void irq19_handler(void) { irq_hits += 10u; }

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
    uint32_t acc = 0u, tmp;
    uint32_t t0 = t_start();
    __asm volatile(".rept 32\n"
                   "ldr %0, [%2, #0]\n"
                   ".endr\n"
                   : "=&l"(tmp), "+l"(acc)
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
    DMA1_CCR1 = 0u;
    DMA1_IFCR = 0xFu;
    DMA1_CPAR1 = DMA_SRC;
    DMA1_CMAR1 = DMA_DST;
    DMA1_CNDTR1 = 64u;
    TIM3_CR1 = 1u;

    uint32_t acc = s;
    uint32_t t0 = t_start();
    DMA1_CCR1 = (1u << 14) | (2u << 10) | (2u << 8) | (1u << 7) | (1u << 6) | 1u;
    for (uint32_t i = 0; i < iters; i++) {
        s = s * 1664525u + 1013904223u;
        acc ^= s;
        sram_scratch[i & 3u] = acc;
        acc += sram_scratch[(i + 1u) & 3u];
        if (i & 1u)
            TIM3_ARR = 0x1000u + (i & 7u);
        else
            acc ^= TIM3_ARR;
    }
    while (!(DMA1_ISR & 2u)) {
    }
    uint32_t dt = t_elapsed(t0);
    DMA1_CCR1 = 0u;
    DMA1_IFCR = 0xFu;
    TIM3_CR1 = 0u;
    record(0x7601u, dt);
    record(0x7602u, acc);
}

void reset_handler(void) {
    __asm volatile("cpsid i");
    REPORT->magic = 0xC011CAFEu;
    REPORT->status = 1u;
    REPORT->count = 0u;
    REPORT->fault = 0u;

    SCB_VTOR = 0x20000000u;
    RCC_AHBENR |= 1u;  /* DMA1EN */
    RCC_IOPENR |= 1u;  /* GPIOAEN */
    RCC_APBENR1 |= 2u; /* TIM3EN */
    TIM3_ARR = 0xFFFFu;
    TIM3_PSC = 0u;

    for (uint32_t i = 0; i < 64u; i++) REG32(DMA_SRC + i * 4u) = 0xA5000000u | i;
    sram_scratch[0] = 0x12345678u;

    set_clock_48mhz_1ws(1u, 1u);
    systick_reset();

    /* 1. CPU @ 48 MHz (SRAM) */
    record(0x7001u, measure_alu_32());
    record(0x7002u, measure_muls_32());
    record(0x7003u, measure_branch_taken_16());
    record(0x7004u, measure_branch_nottaken_16());
    record(0x7005u, measure_calls_16());

    /* 2. SRAM load/store & mixed @ 48 MHz */
    record(0x7101u, measure_sram_ldr_32(&sram_scratch[0]));
    record(0x7102u, measure_sram_str_32(&sram_scratch[0]));
    record(0x7103u, measure_sram_mixed_16(&sram_scratch[0]));

    /* 3. Flash @ 48 MHz (1-WS, PRFTEN/ICEN combinations) & 12 MHz (0-WS) */
    set_clock_48mhz_1ws(0u, 0u);
    record(0x7201u, measure_flash_seq_32(0x08000000u));
    set_clock_48mhz_1ws(1u, 0u);
    record(0x7202u, measure_flash_seq_32(0x08000000u));
    set_clock_48mhz_1ws(1u, 1u);
    record(0x7203u, measure_flash_seq_32(0x08000000u));
    set_clock_48mhz_1ws(1u, 0u);
    record(0x7204u, measure_flash_strided_32(0x08000000u));
    set_clock_12mhz_0ws();
    record(0x7205u, measure_flash_seq_32(0x08000000u));

    /* Back to 48 MHz 1-WS PRFTEN=1 ICEN=1 */
    set_clock_48mhz_1ws(1u, 1u);

    /* 4. APB dividers & IOPORT @ 48 MHz */
    set_apb_div(0u); /* /1 = 48 MHz */
    record(0x7301u, measure_apb_read_32(&TIM3_CNT));
    record(0x7302u, measure_apb_write_32(&TIM3_PSC));
    set_apb_div(4u); /* /2 = 24 MHz */
    record(0x7303u, measure_apb_read_32(&TIM3_CNT));
    record(0x7304u, measure_apb_write_32(&TIM3_PSC));
    set_apb_div(5u); /* /4 = 12 MHz */
    record(0x7305u, measure_apb_read_32(&TIM3_CNT));
    record(0x7306u, measure_apb_write_32(&TIM3_PSC));
    record(0x7307u, measure_apb_isolated_write_16(&TIM3_PSC));
    set_apb_div(0u);
    record(0x7308u, measure_apb_read_32(&GPIOA_IDR));

    /* 5. Interrupts @ 48 MHz (SRAM vectors: IRQ16=TIM3, IRQ19=TIM14) */
    NVIC_ICER = 0xFFFFFFFFu;
    NVIC_ICPR = 0xFFFFFFFFu;
    NVIC_IPR4 = (0x80u << 0) | (0x80u << 24); /* IRQ16=prio2, IRQ19=prio2 (equal) */
    NVIC_ISER = (1u << 16) | (1u << 19);
    __asm volatile("cpsie i");

    /* 5a. Single IRQ */
    irq_mode = 0u;
    irq_hits = 0u;
    uint32_t t0 = t_start();
    NVIC_ISPR = (1u << 16);
    __asm volatile("dsb\n isb" ::: "memory");
    record(0x7401u, t_elapsed(t0));

    /* 5b. Tail-chained back-to-back IRQs (equal priority) */
    irq_mode = 1u;
    irq_hits = 0u;
    t0 = t_start();
    NVIC_ISPR = (1u << 16);
    __asm volatile("dsb\n isb" ::: "memory");
    record(0x7402u, t_elapsed(t0));

    /* 5c. Preempting nested IRQ (IRQ19 prio 0 > IRQ16 prio 2) */
    NVIC_IPR4 = (0x80u << 0) | (0x00u << 24);
    irq_mode = 2u;
    irq_hits = 0u;
    t0 = t_start();
    NVIC_ISPR = (1u << 16);
    __asm volatile("dsb\n isb" ::: "memory");
    record(0x7403u, t_elapsed(t0));

    /* 5d. Pending while masked -> CPSIE I */
    irq_mode = 0u;
    irq_hits = 0u;
    __asm volatile("cpsid i");
    NVIC_ISPR = (1u << 16);
    __asm volatile("dsb\n isb" ::: "memory");
    t0 = t_start();
    __asm volatile("cpsie i\n isb" ::: "memory");
    record(0x7404u, t_elapsed(t0));
    __asm volatile("cpsid i");
    NVIC_ICER = (1u << 16) | (1u << 19);

    /* 6. DMA contention & transfer widths @ 48 MHz */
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

__attribute__((section(".vectors"), used)) const uint32_t vectors[40] = {
    [0] = 0x20001800u,
    [1] = (uint32_t)reset_handler,
    [2] = (uint32_t)default_handler,  /* NMI */
    [3] = (uint32_t)default_handler,  /* HardFault */
    [11] = (uint32_t)default_handler, /* SVCall */
    [14] = (uint32_t)default_handler, /* PendSV */
    [15] = (uint32_t)default_handler, /* SysTick */
    [32] = (uint32_t)irq16_handler,   /* IRQ 16 (TIM3) */
    [35] = (uint32_t)irq19_handler,   /* IRQ 19 (TIM14) */
};
