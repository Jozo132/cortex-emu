#include <stdint.h>

#define REG32(addr) (*(volatile uint32_t *)(addr))

#define REPORT_BASE 0x20000700u
#define INPUT_SEED 0x2000078Cu

/* Cortex-M0 SCS / SysTick / NVIC */
#define SYST_CSR REG32(0xE000E010u)
#define SYST_RVR REG32(0xE000E014u)
#define SYST_CVR REG32(0xE000E018u)
#define NVIC_ISER REG32(0xE000E100u)
#define NVIC_ICER REG32(0xE000E180u)
#define NVIC_ISPR REG32(0xE000E200u)
#define NVIC_ICPR REG32(0xE000E280u)
#define NVIC_IPR0 REG32(0xE000E400u)

/* MM32F0010 RCC / FLASH / SYSCFG / TIM3 / GPIOA */
#define RCC_CR REG32(0x40021000u)
#define RCC_CFGR REG32(0x40021004u)
#define RCC_AHBENR REG32(0x40021014u)
#define RCC_APB1ENR REG32(0x4002101Cu)
#define FLASH_ACR REG32(0x40022000u)
#define SYSCFG_CFGR1 REG32(0x40010000u)
#define GPIOA_IDR REG32(0x48000008u)
#define TIM3_CR1 REG32(0x40000400u)
#define TIM3_CNT REG32(0x40000424u)
#define TIM3_PSC REG32(0x40000428u)
#define TIM3_ARR REG32(0x4000042Cu)

typedef struct {
    uint32_t magic;
    uint32_t status;
    uint32_t count;
    uint32_t fault;
    uint32_t values[28];
} probe_report_t;

#define REPORT ((volatile probe_report_t *)REPORT_BASE)

static volatile uint32_t irq_mode;
static volatile uint32_t irq_hits;
static volatile uint32_t sram_scratch[4];

__attribute__((noinline)) static void record(uint32_t value) {
    uint32_t idx = REPORT->count;
    if (idx < 28u) {
        REPORT->values[idx] = value;
        REPORT->count = idx + 1u;
    }
}

static void systick_reset(void) {
    SYST_CSR = 0u;
    SYST_RVR = 0x00FFFFFFu;
    SYST_CVR = 0u;
    SYST_CSR = 5u; /* ENABLE | CLKSOURCE=HCLK */
}

__attribute__((noinline)) static uint32_t t_start(void) {
    SYST_CVR = 0u;
    __asm volatile("dsb\n isb" ::: "memory");
    return SYST_CVR;
}

__attribute__((noinline)) static uint32_t t_elapsed(uint32_t t0) {
    uint32_t t1 = SYST_CVR;
    return (t0 - t1) & 0x00FFFFFFu;
}

static void set_clock_48mhz_1ws(void) {
    FLASH_ACR = (FLASH_ACR & ~0x7u) | 1u;
    /* SW = 2 (HSI 48 MHz), HPRE = 0 (/1), PPRE1 = 0 (/1) */
    RCC_CFGR = (RCC_CFGR & ~((3u << 0) | (0xFu << 4) | (7u << 8))) | 2u;
    while ((RCC_CFGR & (3u << 2)) != (2u << 2)) {
    }
    __asm volatile("dsb\n isb" ::: "memory");
}

static void set_clock_8mhz_0ws(void) {
    /* SW = 0 (HSI/6 = 8 MHz), HPRE = 0 (/1), PPRE1 = 0 (/1) */
    RCC_CFGR &= ~((3u << 0) | (0xFu << 4) | (7u << 8));
    while ((RCC_CFGR & (3u << 2)) != 0u) {
    }
    FLASH_ACR &= ~0x7u;
    __asm volatile("dsb\n isb" ::: "memory");
}

static void set_apb1_div(uint32_t ppre1_bits) {
    RCC_CFGR = (RCC_CFGR & ~(7u << 8)) | ((ppre1_bits & 7u) << 8);
    __asm volatile("dsb\n isb" ::: "memory");
}

__attribute__((noinline)) static uint32_t leaf_noop(uint32_t x) {
    __asm volatile("" : "+r"(x));
    return x;
}

static void irq0_handler(void) {
    irq_hits++;
    if (irq_mode == 1u) {
        irq_mode = 0u;
        NVIC_ISPR = (1u << 1);
    } else if (irq_mode == 2u) {
        irq_mode = 0u;
        NVIC_ISPR = (1u << 1);
        __asm volatile("dsb\n isb\n nop\n nop" ::: "memory");
    }
}

static void irq1_handler(void) { irq_hits += 10u; }

static void default_handler(void) {
    REPORT->fault = 1u;
    REPORT->status = 3u;
    for (;;) {
    }
}

__attribute__((noinline)) static uint32_t measure_alu_8(void) {
    uint32_t v = 1u;
    uint32_t t0 = t_start();
    __asm volatile(".syntax unified\n"
                   ".rept 8\n"
                   "adds %0, #1\n"
                   ".endr\n"
                   : "+l"(v)::"cc");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[0] = v;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_muls_8(void) {
    uint32_t v = 3u, k = 5u;
    uint32_t t0 = t_start();
    __asm volatile(".syntax unified\n"
                   ".rept 8\n"
                   "muls %0, %1, %0\n"
                   ".endr\n"
                   : "+l"(v)
                   : "l"(k)
                   : "cc");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[0] = v;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_branch_taken_8(void) {
    uint32_t a = 0u;
    uint32_t t0 = t_start();
    __asm volatile(".rept 8\n"
                   "cmp %0, #0\n"
                   "beq 1f\n"
                   "nop\n"
                   "1:\n"
                   ".endr\n" ::"l"(a)
                   : "cc");
    return t_elapsed(t0);
}

__attribute__((noinline)) static uint32_t measure_branch_nottaken_8(void) {
    uint32_t a = 0u;
    uint32_t t0 = t_start();
    __asm volatile(".rept 8\n"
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

__attribute__((noinline)) static uint32_t measure_ldr_8(const volatile uint32_t *p) {
    uint32_t tmp;
    uint32_t t0 = t_start();
    __asm volatile(".rept 8\n"
                   "ldr %0, [%1, #0]\n"
                   ".endr\n"
                   : "=&l"(tmp)
                   : "l"(p)
                   : "memory");
    uint32_t dt = t_elapsed(t0);
    sram_scratch[1] = tmp;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_str_8(volatile uint32_t *p) {
    uint32_t val = 0x5Au;
    uint32_t t0 = t_start();
    __asm volatile(".rept 8\n"
                   "str %0, [%1, #0]\n"
                   ".endr\n" ::"l"(val),
                   "l"(p)
                   : "memory");
    return t_elapsed(t0);
}

__attribute__((noinline)) static uint32_t measure_sram_mixed_8(volatile uint32_t *p) {
    uint32_t v = 1u;
    uint32_t t0 = t_start();
    __asm volatile(".syntax unified\n"
                   ".rept 8\n"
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

__attribute__((noinline)) static uint32_t measure_flash_seq_8(uint32_t base) {
    uint32_t tmp;
    uint32_t t0 = t_start();
    __asm volatile(".set off, 0\n"
                   ".rept 8\n"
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

__attribute__((noinline)) static uint32_t measure_flash_strided_16(uint32_t base) {
    uint32_t tmp, acc = 0u;
    uint32_t t0 = t_start();
    for (uint32_t i = 0; i < 16u; i++) {
        tmp = REG32(base + i * 16u);
        acc ^= tmp;
    }
    uint32_t dt = t_elapsed(t0);
    sram_scratch[2] = acc;
    return dt;
}

__attribute__((noinline)) static uint32_t measure_apb_isolated_write_8(volatile uint32_t *p) {
    uint32_t val = 1u;
    uint32_t t0 = t_start();
    __asm volatile(".rept 8\n"
                   "str %0, [%1, #0]\n"
                   "nop\n"
                   "nop\n"
                   "nop\n"
                   ".endr\n" ::"l"(val),
                   "l"(p)
                   : "memory");
    return t_elapsed(t0);
}

static void run_irq_tests(void) {
    /* Remap SRAM to 0x00000000 so Cortex-M0 fetches SRAM vectors */
    RCC_APB1ENR |= (1u << 30); /* SYSCFG */
    SYSCFG_CFGR1 = 3u;
    __asm volatile("dsb\n isb" ::: "memory");

    NVIC_ICER = 0xFFFFFFFFu;
    NVIC_ICPR = 0xFFFFFFFFu;
    NVIC_IPR0 = (0x80u << 0) | (0x80u << 8); /* IRQ0=prio 2, IRQ1=prio 2 */
    NVIC_ISER = (1u << 0) | (1u << 1);
    __asm volatile("cpsie i" ::: "memory");

    /* 0x7401: single IRQ0 */
    irq_mode = 0u;
    irq_hits = 0u;
    uint32_t t0 = t_start();
    NVIC_ISPR = (1u << 0);
    __asm volatile("dsb\n isb" ::: "memory");
    record(t_elapsed(t0));

    /* 0x7402: tail-chained IRQ0 -> IRQ1 (equal priority) */
    irq_mode = 1u;
    irq_hits = 0u;
    t0 = t_start();
    NVIC_ISPR = (1u << 0);
    __asm volatile("dsb\n isb" ::: "memory");
    record(t_elapsed(t0));

    /* 0x7403: nested preempting IRQ0 -> IRQ1 (IRQ1 higher priority) */
    NVIC_IPR0 = (0xC0u << 0) | (0x00u << 8); /* IRQ0=prio 3, IRQ1=prio 0 */
    irq_mode = 2u;
    irq_hits = 0u;
    t0 = t_start();
    NVIC_ISPR = (1u << 0);
    __asm volatile("dsb\n isb" ::: "memory");
    record(t_elapsed(t0));

    /* 0x7404: pending-while-masked CPSIE I */
    irq_mode = 0u;
    irq_hits = 0u;
    __asm volatile("cpsid i" ::: "memory");
    NVIC_ISPR = (1u << 0);
    __asm volatile("dsb\n isb" ::: "memory");
    t0 = t_start();
    __asm volatile("cpsie i\n dsb\n isb" ::: "memory");
    record(t_elapsed(t0));

    __asm volatile("cpsid i" ::: "memory");
    NVIC_ICER = 0xFFFFFFFFu;
    NVIC_ICPR = 0xFFFFFFFFu;
}

static void run_seeded_mixed(uint32_t seed) {
    uint32_t s = seed ? seed : 0x12345678u;
    uint32_t acc = 0x811C9DC5u;
    sram_scratch[0] = 0u;
    sram_scratch[1] = 0u;
    sram_scratch[2] = 0u;
    sram_scratch[3] = 0u;
    uint32_t t0 = t_start();
    for (uint32_t i = 0; i < 16u; i++) {
        s ^= s << 13;
        s ^= s >> 17;
        s ^= s << 5;
        sram_scratch[i & 3u] = s;
        TIM3_PSC = s & 0xFFu;
        uint32_t fl = REG32(0x08000000u + ((s & 0x3Fu) << 2));
        acc = (acc ^ (sram_scratch[(i + 1u) & 3u] + fl)) * 16777619u;
    }
    uint32_t dt = t_elapsed(t0);
    record(dt);
    record(acc);
}

void Reset_Handler(void) {
    __asm volatile("cpsid i" ::: "memory");
    REPORT->magic = 0x0010CAFEu;
    REPORT->status = 1u;
    REPORT->count = 0u;
    REPORT->fault = 0u;

    RCC_AHBENR |= (1u << 17); /* GPIOA */
    RCC_APB1ENR |= (1u << 5); /* TIM3 */
    TIM3_CR1 = 0u;
    TIM3_PSC = 0u;
    TIM3_ARR = 0xFFFFu;
    TIM3_CNT = 0u;
    TIM3_CR1 = 1u;

    set_clock_48mhz_1ws();
    systick_reset();

    /* CPU @ 48 MHz (SRAM) */
    record(measure_alu_8());
    record(measure_muls_8());
    record(measure_branch_taken_8());
    record(measure_branch_nottaken_8());
    record(measure_calls_16());

    /* SRAM @ 48 MHz */
    record(measure_ldr_8(&sram_scratch[3]));
    record(measure_str_8(&sram_scratch[3]));
    record(measure_sram_mixed_8(&sram_scratch[3]));

    /* Flash data reads @ 48 MHz 1-WS & 8 MHz 0-WS */
    record(measure_flash_seq_8(0x08000000u));
    record(measure_flash_strided_16(0x08000000u));
    set_clock_8mhz_0ws();
    record(measure_flash_seq_8(0x08000000u));
    set_clock_48mhz_1ws();

    /* APB1 (TIM3) @ /1, /2, /4 */
    set_apb1_div(0u); /* /1 -> 48 MHz */
    record(measure_ldr_8(&TIM3_CNT));
    record(measure_str_8(&TIM3_PSC));
    set_apb1_div(4u); /* /2 -> 24 MHz */
    record(measure_ldr_8(&TIM3_CNT));
    record(measure_str_8(&TIM3_PSC));
    set_apb1_div(5u); /* /4 -> 12 MHz */
    record(measure_ldr_8(&TIM3_CNT));
    record(measure_str_8(&TIM3_PSC));
    record(measure_apb_isolated_write_8(&TIM3_PSC));
    set_apb1_div(0u);

    /* AHB GPIOA_IDR @ 48 MHz */
    record(measure_ldr_8(&GPIOA_IDR));

    /* NVIC interrupts @ 48 MHz */
    run_irq_tests();

    /* Seeded mixed workload @ 48 MHz */
    run_seeded_mixed(REG32(INPUT_SEED));

    REPORT->status = 2u;
    for (;;) {
        __asm volatile("nop");
    }
}

__attribute__((section(".isr_vector"), used)) const uint32_t g_pfnVectors[18] = {
    0x20000800u,
    (uint32_t)Reset_Handler,
    (uint32_t)default_handler, /* NMI */
    (uint32_t)default_handler, /* HardFault */
    0,
    0,
    0,
    0,
    0,
    0,
    0,
    (uint32_t)default_handler, /* SVCall */
    0,
    0,
    (uint32_t)default_handler, /* PendSV */
    (uint32_t)default_handler, /* SysTick */
    (uint32_t)irq0_handler,    /* IRQ0 */
    (uint32_t)irq1_handler,    /* IRQ1 */
};
