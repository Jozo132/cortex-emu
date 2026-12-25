/* SPDX-License-Identifier: MIT */
/* RP2350A ARM Cortex-M33 multicore, feature, and WCET/RTA timing qualification probe.
 * Runs identically on live RP2350A Rev A2 silicon (loaded to SRAM 0x20000000 via ADIv6 SWD)
 * and in Cortex-emu (WASM & Native C) for deterministic replay and timing calibration.
 */
#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))

/* Fixed SRAM layout */
#define REPORT_BASE    0x20010000u
#define INPUT_SEED     0x20010800u
#define INPUT_FLAGS    0x20010804u /* bit0: enable core1 dual-core tests, bit1: enable 150MHz PLL test */
#define CORE1_MAILBOX  0x20010900u
#define SCRATCH_SRAM   0x20011000u
#define DMA_SRC_BUF    0x20012000u
#define DMA_DST_BUF    0x20012400u
#define MPU_TEST_PAGE  0x20013000u

/* CoreSight / Cortex-M33 PPB */
#define DWT_CTRL       REG32(0xE0001000u)
#define DWT_CYCCNT     REG32(0xE0001004u)
#define SCB_ICSR       REG32(0xE000ED04u)
#define SCB_VTOR       REG32(0xE000ED08u)
#define SCB_SHPR1      REG32(0xE000ED18u)
#define SCB_SHCSR      REG32(0xE000ED24u)
#define SCB_CFSR       REG32(0xE000ED28u)
#define SCB_CPACR      REG32(0xE000ED88u)
#define DEMCR          REG32(0xE000EDFCu)
#define NVIC_ISER0     REG32(0xE000E100u)
#define NVIC_ICER0     REG32(0xE000E180u)
#define NVIC_ISPR0     REG32(0xE000E200u)
#define NVIC_ICPR0     REG32(0xE000E280u)
#define NVIC_IPR(n)    (*(volatile uint8_t *)(uintptr_t)(0xE000E400u + (n)))
#define NVIC_STIR      REG32(0xE000EF00u)
#define FPCCR          REG32(0xE000EF34u)
#define MPU_TYPE       REG32(0xE000ED90u)
#define MPU_CTRL       REG32(0xE000ED94u)
#define MPU_RNR        REG32(0xE000ED98u)
#define MPU_RBAR       REG32(0xE000ED9Cu)
#define MPU_RLAR       REG32(0xE000EDA0u)
#define MPU_MAIR0      REG32(0xE000EDC0u)

/* RP2350 Peripherals */
#define SYSINFO_CHIP_ID 0x40000000u
#define CLOCKS_BASE     0x40010000u
#define PSM_BASE        0x40018000u
#define RESETS_BASE     0x40020000u
#define IO_BANK0_BASE   0x40028000u
#define PADS_BANK0_BASE 0x40038000u
#define XOSC_BASE       0x40048000u
#define PLL_SYS_BASE    0x40050000u
#define PLL_USB_BASE    0x40058000u
#define UART0_BASE      0x40070000u
#define UART1_BASE      0x40078000u
#define SPI0_BASE       0x40080000u
#define SPI1_BASE       0x40088000u
#define I2C0_BASE       0x40090000u
#define I2C1_BASE       0x40098000u
#define ADC_BASE        0x400A0000u
#define PWM_BASE        0x400A8000u
#define TIMER0_BASE     0x400B0000u
#define TIMER1_BASE     0x400B8000u
#define HSTX_CTRL_BASE  0x400C0000u
#define WATCHDOG_BASE   0x400D8000u
#define TICKS_BASE      0x40108000u
#define TRNG_BASE       0x400F0000u
#define SHA256_BASE     0x400F8000u
#define DMA_BASE        0x50000000u
#define USB_DPRAM_BASE  0x50100000u
#define PIO0_BASE       0x50200000u
#define PIO1_BASE       0x50300000u
#define PIO2_BASE       0x50400000u
#define HSTX_FIFO_BASE  0x50600000u
#define SIO_BASE        0xD0000000u

typedef struct {
    uint32_t magic;
    uint32_t status;
    uint32_t count;
    uint32_t fault;
    struct {
        uint32_t id;
        uint32_t value;
    } entries[120];
} report_t;

#define REPORT ((volatile report_t *)(uintptr_t)REPORT_BASE)

static volatile uint32_t g_irq0_hits = 0;
static volatile uint32_t g_irq1_hits = 0;
static volatile uint32_t g_irq_nested = 0;
static volatile uint32_t g_irq_fp_sum = 0;
static volatile uint32_t g_memmanage_hits = 0;
static volatile uint32_t g_usagefault_hits = 0;
static volatile uint32_t g_core1_doorbell_hits = 0;

static void record(uint32_t id, uint32_t value) {
    uint32_t idx = REPORT->count;
    if (idx < 120u) {
        REPORT->entries[idx].id = id;
        REPORT->entries[idx].value = value;
        REPORT->count = idx + 1u;
    }
}

static uint32_t xorshift32(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    *s = x;
    return x;
}

static inline void dwt_enable(void) {
    DEMCR |= (1u << 24);
    DWT_CYCCNT = 0u;
    DWT_CTRL |= 1u;
}

static inline uint32_t dwt_now(void) { return DWT_CYCCNT; }

__attribute__((noinline)) static uint32_t tiny_leaf(uint32_t x) {
    __asm__ volatile("" : "+r"(x));
    return x + 1u;
}

/* Handlers */
void Reset_Handler(void);
void Core1_Entry(void);

void Default_Handler(void) {
    REPORT->fault = 0xBAD00000u | (SCB_ICSR & 0x1FFu);
    REPORT->status = 3u;
    for (;;) {}
}

__attribute__((naked)) void MemManage_Trampoline(void) {
    __asm__ volatile(
        ".syntax unified\n"
        "ldr r0, =0xE000ED94\n" /* MPU_CTRL = 0 */
        "movs r1, #0\n"
        "str r1, [r0]\n"
        "dsb\n"
        "isb\n"
        "ldr r0, =0xE000ED28\n" /* SCB_CFSR = 0xFF */
        "movs r1, #0xFF\n"
        "str r1, [r0]\n"
        "ldr r0, =g_memmanage_hits\n"
        "ldr r1, [r0]\n"
        "adds r1, r1, #1\n"
        "str r1, [r0]\n"
        "ldr r0, [sp, #24]\n" /* stacked PC */
        "adds r0, r0, #2\n"   /* skip 16-bit str */
        "str r0, [sp, #24]\n"
        "bx lr\n"
        ".ltorg\n"
    );
}

void IRQ0_Handler(void) {
    g_irq0_hits++;
    if (g_irq1_hits == 0u && (NVIC_ISER0 & (1u << 1))) {
        /* If IRQ1 is enabled for nesting test, trigger it now */
        if (REG32(SCRATCH_SRAM + 64u) == 0xCAFEu) {
            NVIC_STIR = 1u;
            __asm__ volatile("dsb; isb");
            if (g_irq1_hits > 0u) g_irq_nested = 1u;
        }
    }
}

void IRQ1_Handler(void) {
    g_irq1_hits++;
}

void IRQ2_FP_Handler(void) {
    /* Use FPU inside ISR to exercise FP-active EXC_RETURN (0xFFFFFFE9) */
    float a = 1.5f, b = 2.25f, c;
    __asm__ volatile("vadd.f32 %0, %1, %2" : "=t"(c) : "t"(a), "t"(b));
    g_irq_fp_sum = (uint32_t)(c * 100.0f);
}

void IRQ26_Doorbell_Handler(void) {
    if (REG32(SIO_BASE + 0x00u) == 1u) {
        g_core1_doorbell_hits++;
        REG32(SIO_BASE + 0x18Cu) = 1u; /* DOORBELL_IN_CLR */
    }
}

__attribute__((section(".vectors"), used))
void (*const g_vectors[80])(void) = {
    (void (*)(void))0x20030000u, /* 0: Initial MSP */
    Reset_Handler,               /* 1: Reset */
    Default_Handler,             /* 2: NMI */
    Default_Handler,             /* 3: HardFault */
    MemManage_Trampoline,        /* 4: MemManage */
    Default_Handler,             /* 5: BusFault */
    Default_Handler,             /* 6: UsageFault */
    0, 0, 0, 0,
    Default_Handler,             /* 11: SVCall */
    Default_Handler,             /* 12: DebugMon */
    0,
    Default_Handler,             /* 14: PendSV */
    Default_Handler,             /* 15: SysTick */
    IRQ0_Handler,                /* 16: IRQ0 */
    IRQ1_Handler,                /* 17: IRQ1 */
    IRQ2_FP_Handler,             /* 18: IRQ2 */
    [16 + 26] = IRQ26_Doorbell_Handler,
    [79] = Core1_Entry,          /* Metadata slot: Core 1 entry address */
};

/* Core 1 worker: participates in SIO FIFO, spinlock contention, doorbell, and SRAM contention */
void Core1_Entry(void) {
    /* Set VTOR on Core 1 and enable Doorbell IRQ 26 */
    g_core1_doorbell_hits = 0u;
    SCB_VTOR = 0x20000000u;
    NVIC_ISER0 = (1u << 26);
    __asm__ volatile("cpsie i");

    /* Signal Core 1 alive and report SIO.CPUID */
    REG32(CORE1_MAILBOX + 0x00u) = REG32(SIO_BASE + 0x00u); /* should be 1 */
    REG32(CORE1_MAILBOX + 0x04u) = 0xC0DE0001u;

    /* 1. SIO FIFO ping-pong */
    while ((REG32(SIO_BASE + 0x50u) & 1u) == 0u) {}
    uint32_t v = REG32(SIO_BASE + 0x58u);
    REG32(SIO_BASE + 0x54u) = v ^ 0xA5A55A5Au;

    /* 2. Wait for Doorbell 0 from Core 0 */
    while (g_core1_doorbell_hits == 0u) {}
    REG32(CORE1_MAILBOX + 0x08u) = g_core1_doorbell_hits;

    /* 3. Spinlock 7 contention: 200 locked increments */
    while (REG32(CORE1_MAILBOX + 0x10u) == 0u) {}
    for (uint32_t i = 0; i < 200u; ++i) {
        while (REG32(SIO_BASE + 0x100u + 7u * 4u) == 0u) {}
        REG32(CORE1_MAILBOX + 0x14u) = REG32(CORE1_MAILBOX + 0x14u) + 1u;
        __asm__ volatile("dmb");
        REG32(SIO_BASE + 0x100u + 7u * 4u) = 1u;
    }
    REG32(CORE1_MAILBOX + 0x18u) = 1u;

    /* 4. SRAM bank contention loop while Core 0 measures */
    while (REG32(CORE1_MAILBOX + 0x20u) == 0u) {}
    volatile uint32_t *bank = (volatile uint32_t *)(uintptr_t)(SCRATCH_SRAM + 128u);
    while (REG32(CORE1_MAILBOX + 0x20u) == 1u) {
        bank[0] = bank[0] + 1u;
        bank[1] = bank[1] + 1u;
        bank[2] = bank[2] + 1u;
        bank[3] = bank[3] + 1u;
    }
    REG32(CORE1_MAILBOX + 0x24u) = 0xD0AE0001u;
    for (;;) { __asm__ volatile("wfi"); }
}

static void run_timing_benchmarks(uint32_t seed, uint32_t id_offset) {
    uint32_t s = seed ? seed : 0x11112222u;
    uint32_t a = xorshift32(&s), b = xorshift32(&s);
    uint32_t t0, t1;

    /* 0x7001: 8x ADDS */
    t0 = dwt_now();
    __asm__ volatile(
        "adds %0, %0, %1\n adds %0, %0, %1\n adds %0, %0, %1\n adds %0, %0, %1\n"
        "adds %0, %0, %1\n adds %0, %0, %1\n adds %0, %0, %1\n adds %0, %0, %1\n"
        : "+l"(a) : "l"(b) : "cc");
    t1 = dwt_now();
    record(0x7001u + id_offset, t1 - t0);

    /* 0x7002: 8x MULS */
    t0 = dwt_now();
    __asm__ volatile(
        "muls %0, %1, %0\n muls %0, %1, %0\n muls %0, %1, %0\n muls %0, %1, %0\n"
        "muls %0, %1, %0\n muls %0, %1, %0\n muls %0, %1, %0\n muls %0, %1, %0\n"
        : "+l"(a) : "l"(b) : "cc");
    t1 = dwt_now();
    record(0x7002u + id_offset, t1 - t0);

    /* 0x7003: 8x taken BEQ */
    t0 = dwt_now();
    __asm__ volatile(
        "movs r2, #0\n cmp r2, #0\n"
        "beq 1f\n 1: beq 2f\n 2: beq 3f\n 3: beq 4f\n 4:\n"
        "beq 5f\n 5: beq 6f\n 6: beq 7f\n 7: beq 8f\n 8:\n"
        ::: "r2", "cc");
    t1 = dwt_now();
    record(0x7003u + id_offset, t1 - t0);

    /* 0x7004: 8x not-taken BEQ */
    t0 = dwt_now();
    __asm__ volatile(
        "movs r2, #1\n cmp r2, #0\n"
        "beq 1f\n 1: beq 2f\n 2: beq 3f\n 3: beq 4f\n 4:\n"
        "beq 5f\n 5: beq 6f\n 6: beq 7f\n 7: beq 8f\n 8:\n"
        ::: "r2", "cc");
    t1 = dwt_now();
    record(0x7004u + id_offset, t1 - t0);

    /* 0x7005: 8x BL + BX LR */
    uint32_t acc = a;
    t0 = dwt_now();
    acc = tiny_leaf(acc); acc = tiny_leaf(acc); acc = tiny_leaf(acc); acc = tiny_leaf(acc);
    acc = tiny_leaf(acc); acc = tiny_leaf(acc); acc = tiny_leaf(acc); acc = tiny_leaf(acc);
    t1 = dwt_now();
    record(0x7005u + id_offset, t1 - t0);

    /* 0x7006: 8x UDIV (seeded non-zero divisor) */
    uint32_t num = 0x87654321u ^ seed;
    uint32_t den = (seed & 0xFFu) | 3u;
    uint32_t q = 0;
    t0 = dwt_now();
    __asm__ volatile(
        "udiv %0, %1, %2\n udiv %0, %1, %2\n udiv %0, %1, %2\n udiv %0, %1, %2\n"
        "udiv %0, %1, %2\n udiv %0, %1, %2\n udiv %0, %1, %2\n udiv %0, %1, %2\n"
        : "=&r"(q) : "r"(num), "r"(den));
    t1 = dwt_now();
    record(0x7006u + id_offset, t1 - t0);

    /* 0x7007: DSP instructions (MLA, SADD16, QADD, SSAT, USAD8) */
    uint32_t d0 = 0x00100020u, d1 = 0x00050008u, d2 = 0;
    t0 = dwt_now();
    __asm__ volatile(
        "sadd16 %0, %1, %2\n"
        "qadd %0, %0, %1\n"
        "ssat %0, #16, %0\n"
        "usad8 %0, %1, %2\n"
        "mla %0, %1, %2, %0\n"
        "sadd16 %0, %0, %2\n"
        "qadd %0, %0, %1\n"
        "mla %0, %1, %2, %0\n"
        : "=&r"(d2) : "r"(d0), "r"(d1));
    t1 = dwt_now();
    record(0x7007u + id_offset, t1 - t0);
    if (id_offset == 0u) record(0x7017u, d2);

    /* 0x7008: 8x FPU VADD/VMUL/VFMA */
    float f0 = 1.25f + (float)(seed & 7u) * 0.25f;
    float f1 = 2.5f;
    t0 = dwt_now();
    __asm__ volatile(
        "vadd.f32 %0, %0, %1\n vmul.f32 %0, %0, %1\n vfma.f32 %0, %1, %1\n vadd.f32 %0, %0, %1\n"
        "vadd.f32 %0, %0, %1\n vmul.f32 %0, %0, %1\n vfma.f32 %0, %1, %1\n vadd.f32 %0, %0, %1\n"
        : "+t"(f0) : "t"(f1));
    t1 = dwt_now();
    record(0x7008u + id_offset, t1 - t0);
    if (id_offset == 0u) {
        uint32_t fbits;
        __asm__ volatile("vmov %0, %1" : "=r"(fbits) : "t"(f0));
        record(0x7018u, fbits);
    }

    /* 0x7009: 4x VDIV.F32 + 4x VSQRT.F32 */
    float f2 = 17.5f, f3 = 3.25f;
    t0 = dwt_now();
    __asm__ volatile(
        "vdiv.f32 %0, %0, %1\n vsqrt.f32 %0, %0\n vdiv.f32 %0, %0, %1\n vsqrt.f32 %0, %0\n"
        "vdiv.f32 %0, %0, %1\n vsqrt.f32 %0, %0\n vdiv.f32 %0, %0, %1\n vsqrt.f32 %0, %0\n"
        : "+t"(f2) : "t"(f3));
    t1 = dwt_now();
    record(0x7009u + id_offset, t1 - t0);

    /* 0x7101..0x7103: SRAM LDR / STR / mixed */
    volatile uint32_t *mem = (volatile uint32_t *)(uintptr_t)SCRATCH_SRAM;
    mem[0] = a; mem[1] = b; mem[2] = q; mem[3] = d2;
    uint32_t r0 = 0;
    t0 = dwt_now();
    __asm__ volatile(
        "ldr %0, [%1, #0]\n ldr %0, [%1, #4]\n ldr %0, [%1, #8]\n ldr %0, [%1, #12]\n"
        "ldr %0, [%1, #0]\n ldr %0, [%1, #4]\n ldr %0, [%1, #8]\n ldr %0, [%1, #12]\n"
        : "=&r"(r0) : "r"(mem));
    t1 = dwt_now();
    record(0x7101u + id_offset, t1 - t0);

    t0 = dwt_now();
    __asm__ volatile(
        "str %0, [%1, #0]\n str %0, [%1, #4]\n str %0, [%1, #8]\n str %0, [%1, #12]\n"
        "str %0, [%1, #0]\n str %0, [%1, #4]\n str %0, [%1, #8]\n str %0, [%1, #12]\n"
        :: "r"(r0), "r"(mem) : "memory");
    t1 = dwt_now();
    record(0x7102u + id_offset, t1 - t0);

    /* 0x7104: 8x SIO read (single-cycle bus) */
    volatile uint32_t *sio = (volatile uint32_t *)(uintptr_t)SIO_BASE;
    t0 = dwt_now();
    __asm__ volatile(
        "ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n"
        "ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n"
        : "=&r"(r0) : "r"(sio));
    t1 = dwt_now();
    record(0x7104u + id_offset, t1 - t0);

    /* 0x7105: 8x APB read (TIMER0 TIMELR) */
    volatile uint32_t *tmr = (volatile uint32_t *)(uintptr_t)(TIMER0_BASE + 0x0Cu);
    t0 = dwt_now();
    __asm__ volatile(
        "ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n"
        "ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n ldr %0, [%1, #0]\n"
        : "=&r"(r0) : "r"(tmr));
    t1 = dwt_now();
    record(0x7105u + id_offset, t1 - t0);

    /* 0x7401..0x7405: NVIC IRQ timing (single, tail-chained, nested, masked, FP-active) */
    NVIC_ICER0 = 0x7u;
    NVIC_ICPR0 = 0x7u;
    NVIC_IPR(0) = 0x40u;
    NVIC_IPR(1) = 0x40u;
    NVIC_IPR(2) = 0x40u;
    NVIC_ISER0 = 0x7u;
    REG32(SCRATCH_SRAM + 64u) = 0u;

    /* 0x7401: Single IRQ round-trip */
    g_irq0_hits = 0u;
    t0 = dwt_now();
    NVIC_STIR = 0u;
    __asm__ volatile("dsb; isb");
    t1 = dwt_now();
    record(0x7401u + id_offset, t1 - t0);

    /* 0x7402: Tail-chained IRQ0 -> IRQ1 (same priority, both pended while masked) */
    g_irq0_hits = 0u; g_irq1_hits = 0u;
    __asm__ volatile("cpsid i");
    NVIC_ISPR0 = (1u << 0) | (1u << 1);
    t0 = dwt_now();
    __asm__ volatile("cpsie i; dsb; isb");
    t1 = dwt_now();
    record(0x7402u + id_offset, t1 - t0);

    /* 0x7403: Nested preempting IRQ0 (prio 0x40) -> IRQ1 (prio 0x00) */
    NVIC_IPR(0) = 0x40u;
    NVIC_IPR(1) = 0x00u;
    g_irq0_hits = 0u; g_irq1_hits = 0u; g_irq_nested = 0u;
    REG32(SCRATCH_SRAM + 64u) = 0xCAFEu;
    t0 = dwt_now();
    NVIC_STIR = 0u;
    __asm__ volatile("dsb; isb");
    t1 = dwt_now();
    REG32(SCRATCH_SRAM + 64u) = 0u;
    record(0x7403u + id_offset, t1 - t0);

    /* 0x7405: FP-active EXC_RETURN IRQ round-trip */
    g_irq_fp_sum = 0u;
    t0 = dwt_now();
    NVIC_STIR = 2u;
    __asm__ volatile("dsb; isb");
    t1 = dwt_now();
    record(0x7405u + id_offset, t1 - t0);
    if (id_offset == 0u) {
        record(0x7410u, (g_irq_nested << 16) | (g_irq_fp_sum & 0xFFFFu));
    }
    NVIC_ICER0 = 0x7u;

    /* 0x7505: DMA 256-byte SRAM-to-SRAM transfer cycles */
    for (uint32_t i = 0; i < 64u; ++i) {
        REG32(DMA_SRC_BUF + i * 4u) = (seed ^ (i * 0x01010101u));
        REG32(DMA_DST_BUF + i * 4u) = 0u;
    }
    REG32(DMA_BASE + 0x00u) = DMA_SRC_BUF;
    REG32(DMA_BASE + 0x04u) = DMA_DST_BUF;
    REG32(DMA_BASE + 0x08u) = 64u; /* 64 x 32-bit words = 256 bytes */
    t0 = dwt_now();
    REG32(DMA_BASE + 0x0Cu) = (0x3Fu << 17) | (1u << 5) | (1u << 4) | (2u << 2) | 1u; /* UNPACED, INCR_W, INCR_R, 32-bit, EN */
    while (REG32(DMA_BASE + 0x0Cu) & (1u << 26)) {}
    t1 = dwt_now();
    record(0x7505u + id_offset, t1 - t0);

    /* 0x7601/0x7602: Seeded mixed workload cycles & deterministic checksum */
    uint32_t mix = seed ^ 0x5A3C96E1u;
    t0 = dwt_now();
    for (uint32_t i = 0; i < 16u; ++i) {
        mix = (mix * 1664525u + 1013904223u) ^ REG32(DMA_DST_BUF + ((i & 15u) * 4u));
        mem[i & 3u] = mix;
        mix ^= mem[(i + 1u) & 3u];
    }
    t1 = dwt_now();
    record(0x7601u + id_offset, t1 - t0);
    record(0x7602u + id_offset, mix ^ acc ^ q ^ d2);
}

void Reset_Handler(void) {
    /* Initialize report */
    REPORT->magic = 0xC011CAFEu;
    REPORT->status = 1u;
    REPORT->count = 0u;
    REPORT->fault = 0u;

    /* Set VTOR to SRAM vector table, disable SysTick and stale NVIC IRQs */
    REG32(0xE000E010u) = 0u; /* SYST_CSR = 0 */
    NVIC_ICER0 = 0xFFFFFFFFu;
    REG32(0xE000E184u) = 0xFFFFFFFFu; /* NVIC_ICER1 */
    NVIC_ICPR0 = 0xFFFFFFFFu;
    REG32(0xE000E284u) = 0xFFFFFFFFu; /* NVIC_ICPR1 */
    SCB_VTOR = 0x20000000u;
    /* Enable FPU (CP10/CP11 full access) */
    SCB_CPACR |= (0xFu << 20);
    __asm__ volatile("dsb; isb");
    /* Enable MemManage fault handler (clear any stale active bits) */
    SCB_SHCSR = (1u << 16);

    /* Release resets for all peripherals */
    uint32_t rst_mask = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) |
                        (1u << 6) | (1u << 11) | (1u << 12) | (1u << 13) | (1u << 16) |
                        (1u << 17) | (1u << 18) | (1u << 19) | (1u << 23) | (1u << 24) |
                        (1u << 25) | (1u << 26) | (1u << 27) | (1u << 28);
    REG32(RESETS_BASE + 0x00u) &= ~rst_mask;
    while ((REG32(RESETS_BASE + 0x08u) & rst_mask) != rst_mask) {}

    /* Enable DWT_CYCCNT */
    dwt_enable();

    uint32_t seed = REG32(INPUT_SEED);
    if (seed == 0u) seed = 0x11112222u;
    uint32_t flags = REG32(INPUT_FLAGS);

    /* Record CHIP_ID and Core 0 SIO.CPUID */
    record(0x7000u, REG32(SYSINFO_CHIP_ID));

    /* 1. Run core + bus + IRQ + DMA + mixed timing benchmarks at base clock (12 MHz XOSC / boot clock) */
    run_timing_benchmarks(seed, 0u);

    /* 2. PMSAv8 MPU functional test: protect MPU_TEST_PAGE as Read-Only and verify MemManage fires */
    g_memmanage_hits = 0u;
    REG32(MPU_TEST_PAGE) = 0x12345678u;
    MPU_CTRL = 0u;
    MPU_MAIR0 = 0x000000FFu; /* Attr0 = Normal WBWA */
    MPU_RNR = 0u;
    /* RBAR: base=MPU_TEST_PAGE, AP=10 (RO priv), XN=1 */
    MPU_RBAR = (MPU_TEST_PAGE & ~0x1Fu) | (2u << 1) | 1u;
    /* RLAR: limit=MPU_TEST_PAGE+0xFF, AttrIdx=0, EN=1 */
    MPU_RLAR = ((MPU_TEST_PAGE + 0xE0u) & ~0x1Fu) | 1u;
    MPU_CTRL = (1u << 2) | 1u; /* PRIVDEFENA | ENABLE */
    __asm__ volatile("dsb; isb");
    /* Issue a 16-bit STR to MPU_TEST_PAGE; MemManage_Trampoline will disable MPU and skip it */
    {
        uint32_t addr = MPU_TEST_PAGE;
        uint32_t val = 0xDEADBEEFu;
        __asm__ volatile(".syntax unified\n str.n %1, [%0]\n" :: "l"(addr), "l"(val) : "memory");
    }
    record(0x7407u, (g_memmanage_hits << 16) | (REG32(MPU_TEST_PAGE) == 0x12345678u ? 1u : 0u));

    /* 3. MSPLIM register R/W verification */
    uint32_t msplim_rb = 0u;
    __asm__ volatile(
        "ldr r0, =0x20020000\n"
        "msr msplim, r0\n"
        "mrs %0, msplim\n"
        "movs r0, #0\n"
        "msr msplim, r0\n"
        : "=r"(msplim_rb) :: "r0");
    record(0x7406u, msplim_rb);

    /* 4. Multicore tests (when host started Core 1 at Core1_Entry) */
    if (flags & 1u) {
        /* Wait for Core 1 ready */
        uint32_t wait = 0u;
        while (REG32(CORE1_MAILBOX + 0x04u) != 0xC0DE0001u && wait < 500000u) wait++;
        uint32_t c1_id = REG32(CORE1_MAILBOX + 0x00u);

        /* SIO FIFO ping-pong */
        REG32(SIO_BASE + 0x54u) = 0x13579BDFu;
        while ((REG32(SIO_BASE + 0x50u) & 1u) == 0u) {}
        uint32_t fifo_reply = REG32(SIO_BASE + 0x58u);
        record(0x7501u, (c1_id == 1u && fifo_reply == (0x13579BDFu ^ 0xA5A55A5Au)) ? 1u : 0u);

        /* Ring Doorbell 0 on Core 1 */
        REG32(SIO_BASE + 0x180u) = 1u;
        wait = 0u;
        while (REG32(CORE1_MAILBOX + 0x08u) == 0u && wait < 500000u) wait++;
        record(0x7503u, REG32(CORE1_MAILBOX + 0x08u));

        /* Spinlock 7 dual-core contention: 200 increments each = 400 exact */
        REG32(CORE1_MAILBOX + 0x14u) = 0u;
        REG32(CORE1_MAILBOX + 0x18u) = 0u;
        REG32(CORE1_MAILBOX + 0x10u) = 1u; /* go! */
        for (uint32_t i = 0; i < 200u; ++i) {
            while (REG32(SIO_BASE + 0x100u + 7u * 4u) == 0u) {}
            REG32(CORE1_MAILBOX + 0x14u) = REG32(CORE1_MAILBOX + 0x14u) + 1u;
            __asm__ volatile("dmb");
            REG32(SIO_BASE + 0x100u + 7u * 4u) = 1u;
        }
        while (REG32(CORE1_MAILBOX + 0x18u) == 0u) {}
        record(0x7502u, REG32(CORE1_MAILBOX + 0x14u)); /* expect 400 */

        /* Dual-core SRAM contention timing: Core 0 64x SRAM R/W while Core 1 hammers same bank */
        volatile uint32_t *bank = (volatile uint32_t *)(uintptr_t)(SCRATCH_SRAM + 128u);
        uint32_t t0 = dwt_now();
        for (uint32_t i = 0; i < 16u; ++i) {
            bank[4] = bank[4] + 1u; bank[5] = bank[5] + 1u;
            bank[6] = bank[6] + 1u; bank[7] = bank[7] + 1u;
        }
        uint32_t solo_cyc = dwt_now() - t0;
        REG32(CORE1_MAILBOX + 0x20u) = 1u; /* start Core 1 hammer */
        for (volatile uint32_t d = 0; d < 20u; ++d) {}
        t0 = dwt_now();
        for (uint32_t i = 0; i < 16u; ++i) {
            bank[4] = bank[4] + 1u; bank[5] = bank[5] + 1u;
            bank[6] = bank[6] + 1u; bank[7] = bank[7] + 1u;
        }
        uint32_t cont_cyc = dwt_now() - t0;
        REG32(CORE1_MAILBOX + 0x20u) = 2u; /* stop Core 1 */
        while (REG32(CORE1_MAILBOX + 0x24u) != 0xD0AE0001u) {}
        record(0x7504u, (solo_cyc << 16) | (cont_cyc & 0xFFFFu));
    }

    /* 5. All RP2350A peripherals quick functional verification */
    uint32_t periph_pass = 0u;

    /* Bit 0: SHA256 NIST "abc" */
    static const uint32_t abc[16] = {0x80636261u,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x18000000u};
    REG32(SHA256_BASE + 0x00u) = (1u << 0) | (1u << 12);
    for (uint32_t i = 0; i < 16u; ++i) {
        while (!(REG32(SHA256_BASE + 0x00u) & 2u)) {}
        REG32(SHA256_BASE + 0x04u) = abc[i];
    }
    while (!(REG32(SHA256_BASE + 0x00u) & 4u)) {}
    if (REG32(SHA256_BASE + 0x08u) == 0xBA7816BFu && REG32(SHA256_BASE + 0x24u) == 0xF20015ADu) periph_pass |= (1u << 0);

    /* Bit 1: TRNG */
    REG32(TRNG_BASE + 0x140u) = 1u;
    for (volatile uint32_t d = 0; d < 32u; ++d) {}
    REG32(TRNG_BASE + 0x108u) = 0xFu; /* TRNG_ICR clear */
    REG32(TRNG_BASE + 0x138u) = 0xEu; /* bypass VNC/CRNGT/AUTOCORR */
    REG32(TRNG_BASE + 0x130u) = 17u;
    REG32(TRNG_BASE + 0x12Cu) = 1u;
    for (uint32_t w = 0; w < 100000u && !REG32(TRNG_BASE + 0x110u); ++w) {}
    uint32_t trng_v = REG32(TRNG_BASE + 0x114u) | REG32(TRNG_BASE + 0x128u);
    if (trng_v != 0u && REG32(TRNG_BASE + 0x110u) == 0u) periph_pass |= (1u << 1);
    REG32(TRNG_BASE + 0x12Cu) = 0u;

    /* Bit 2: UART0 & UART1 loopback */
    uint32_t u_ok = 1u;
    for (uint32_t u = 0; u < 2u; ++u) {
        uint32_t ub = u ? UART1_BASE : UART0_BASE;
        REG32(ub + 0x30u) = 0u;
        REG32(ub + 0x24u) = 1u; REG32(ub + 0x28u) = 0u;
        REG32(ub + 0x2Cu) = 0x70u;
        REG32(ub + 0x30u) = (1u << 0) | (1u << 7) | (1u << 8) | (1u << 9);
        REG32(ub + 0x00u) = 0x5Au + u;
        while (REG32(ub + 0x18u) & (1u << 4)) {}
        if ((REG32(ub + 0x00u) & 0xFFu) != (0x5Au + u)) u_ok = 0u;
        REG32(ub + 0x30u) = 0u;
    }
    if (u_ok) periph_pass |= (1u << 2);

    /* Bit 3: SPI0 & SPI1 loopback */
    uint32_t sp_ok = 1u;
    for (uint32_t sp = 0; sp < 2u; ++sp) {
        uint32_t sb = sp ? SPI1_BASE : SPI0_BASE;
        REG32(sb + 0x04u) = 0u;
        REG32(sb + 0x10u) = 2u;
        REG32(sb + 0x00u) = 7u;
        REG32(sb + 0x04u) = 3u;
        REG32(sb + 0x08u) = 0xA5u + sp;
        while (!(REG32(sb + 0x0Cu) & (1u << 2))) {}
        if ((REG32(sb + 0x08u) & 0xFFu) != (0xA5u + sp)) sp_ok = 0u;
        REG32(sb + 0x04u) = 0u;
    }
    if (sp_ok) periph_pass |= (1u << 3);

    /* Bit 4: I2C0 & I2C1 enabled status */
    uint32_t i2c_ok = 1u;
    for (uint32_t k = 0; k < 2u; ++k) {
        uint32_t ib = k ? I2C1_BASE : I2C0_BASE;
        REG32(ib + 0x6Cu) = 0u;
        REG32(ib + 0x00u) = 0x63u;
        REG32(ib + 0x04u) = 0x55u;
        REG32(ib + 0x6Cu) = 1u;
        if (REG32(ib + 0x70u) != 6u) i2c_ok = 0u;
        REG32(ib + 0x6Cu) = 0u;
    }
    if (i2c_ok) periph_pass |= (1u << 4);

    /* Bit 5: PWM slice 0 wrap */
    REG32(PWM_BASE + 0x00u) = 0u;
    REG32(PWM_BASE + 0x04u) = 0x10u;
    REG32(PWM_BASE + 0x08u) = 0u;
    REG32(PWM_BASE + 0x10u) = 100u;
    REG32(PWM_BASE + 0xF4u) = 1u;
    REG32(PWM_BASE + 0x00u) = 1u;
    while (!(REG32(PWM_BASE + 0xF4u) & 1u)) {}
    REG32(PWM_BASE + 0x00u) = 0u;
    periph_pass |= (1u << 5);

    /* Bit 6: ADC temp sensor */
    REG32(ADC_BASE + 0x00u) = 3u;
    while (!(REG32(ADC_BASE + 0x00u) & (1u << 8))) {}
    REG32(ADC_BASE + 0x00u) = 3u | (4u << 12) | (1u << 2);
    while (!(REG32(ADC_BASE + 0x00u) & (1u << 8))) {}
    uint32_t adc_v = REG32(ADC_BASE + 0x04u);
    if (adc_v > 100u && adc_v < 4096u) periph_pass |= (1u << 6);

    /* Bit 7: HSTX FIFO drain */
    REG32(HSTX_CTRL_BASE + 0x00u) = (1u << 28) | (16u << 16) | (2u << 8);
    REG32(HSTX_FIFO_BASE + 0x04u) = 0x12345678u;
    REG32(HSTX_FIFO_BASE + 0x04u) = 0x9ABCDEF0u;
    REG32(HSTX_CTRL_BASE + 0x00u) |= 1u;
    while (!(REG32(HSTX_FIFO_BASE + 0x00u) & (1u << 9))) {}
    REG32(HSTX_CTRL_BASE + 0x00u) = 0u;
    periph_pass |= (1u << 7);

    /* Bit 8: PIO0, PIO1, PIO2 SM0 pull->push loopback */
    uint32_t pio_ok = 1u;
    for (uint32_t p = 0; p < 3u; ++p) {
        uint32_t pb = (p == 0u) ? PIO0_BASE : (p == 1u ? PIO1_BASE : PIO2_BASE);
        REG32(pb + 0x00u) = 0u;
        REG32(pb + 0x48u) = 0x80A0u; /* pull block */
        REG32(pb + 0x4Cu) = 0xA0C7u; /* mov isr, osr */
        REG32(pb + 0x50u) = 0x8020u; /* push block */
        REG32(pb + 0xC8u) = (1u << 16); /* CLKDIV = 1.0 */
        REG32(pb + 0xCCu) = (2u << 12); /* WRAP = 2, WRAP_BOTTOM = 0 */
        REG32(pb + 0x10u) = 0xDEADBEEFu ^ p; /* TXF0 */
        REG32(pb + 0x00u) = 1u; /* SM0 EN */
        while (REG32(pb + 0x04u) & (1u << 8)) {} /* wait RXEMPTY0 clear */
        if (REG32(pb + 0x20u) != (0xDEADBEEFu ^ p)) pio_ok = 0u;
        REG32(pb + 0x00u) = 0u;
    }
    if (pio_ok) periph_pass |= (1u << 8);

    /* Bit 9: TIMER0 & TIMER1 ticking */
    REG32(TICKS_BASE + 0x18u + 0x04u) = 12u; REG32(TICKS_BASE + 0x18u) = 1u; /* TIMER0 tick */
    REG32(TICKS_BASE + 0x24u + 0x04u) = 12u; REG32(TICKS_BASE + 0x24u) = 1u; /* TIMER1 tick */
    uint32_t tm0 = REG32(TIMER0_BASE + 0x28u);
    uint32_t tm1 = REG32(TIMER1_BASE + 0x28u);
    for (volatile uint32_t d = 0; d < 200u; ++d) {}
    if (REG32(TIMER0_BASE + 0x28u) != tm0 && REG32(TIMER1_BASE + 0x28u) != tm1) periph_pass |= (1u << 9);

    /* Bit 10: WATCHDOG scratch + USB DPRAM */
    REG32(WATCHDOG_BASE + 0x0Cu) = 0x51C01234u;
    REG32(USB_DPRAM_BASE + 0x100u) = 0xCAFEBABEu;
    if (REG32(WATCHDOG_BASE + 0x0Cu) == 0x51C01234u && REG32(USB_DPRAM_BASE + 0x100u) == 0xCAFEBABEu)
        periph_pass |= (1u << 10);

    /* Bit 11: SIO INTERP0 lane0/1 + peek */
    REG32(SIO_BASE + 0xACu) = (0u << 0) | (0u << 5) | (31u << 10); /* CTRL_LANE0 */
    REG32(SIO_BASE + 0x80u) = 100u; /* ACCUM0 */
    REG32(SIO_BASE + 0x88u) = 23u;  /* BASE0 */
    if (REG32(SIO_BASE + 0xA0u) == 123u) periph_pass |= (1u << 11);

    record(0x7610u, periph_pass);

    /* Done! */
    REPORT->status = 2u;
    for (;;) { __asm__ volatile("wfi"); }
}
