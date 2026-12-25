/* SPDX-License-Identifier: MIT */
/* RP2350A RISC-V Hazard3 multicore, ISA extensions, peripheral, and WCET/RTA timing qualification probe.
 * Runs identically on live RP2350A Rev A2 silicon (ARCHSEL=0x3, loaded to SRAM 0x20000000 via ADIv6 APB-AP 0xa000 SBA)
 * and in Cortex-emu (WASM & Native C) for deterministic replay and timing calibration.
 */
#include <stdint.h>

#define REG32(a) (*(volatile uint32_t *)(uintptr_t)(a))

/* Fixed SRAM layout */
#define REPORT_BASE    0x20010000u
#define INPUT_SEED     0x20010800u
#define INPUT_FLAGS    0x20010804u /* bit0: enable Hart 1 dual-core tests */
#define HART1_MAILBOX  0x20010900u
#define SCRATCH_SRAM   0x20011000u
#define DMA_SRC_BUF    0x20012000u
#define DMA_DST_BUF    0x20012400u
#define ATOMIC_WORD    0x20012800u

/* RP2350 Peripherals */
#define SYSINFO_CHIP_ID 0x40000000u
#define RESETS_BASE     0x40020000u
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
/* SIO RISC-V specific registers */
#define SIO_RISCV_SOFTIRQ (SIO_BASE + 0x1A0u)
#define SIO_MTIME_CTRL    (SIO_BASE + 0x1A4u)
#define SIO_MTIME         (SIO_BASE + 0x1B0u)
#define SIO_MTIMEH        (SIO_BASE + 0x1B4u)
#define SIO_MTIMECMP      (SIO_BASE + 0x1B8u)
#define SIO_MTIMECMPH     (SIO_BASE + 0x1BCu)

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

static volatile uint32_t g_msip_hits = 0;
static volatile uint32_t g_mtip_hits = 0;
static volatile uint32_t g_xh3_hits = 0;
static volatile uint32_t g_ecall_hits = 0;
static volatile uint32_t g_hart1_msip_hits = 0;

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

static inline uint32_t read_mcycle(void) {
    uint32_t v;
    __asm__ volatile("csrr %0, mcycle" : "=r"(v));
    return v;
}

static inline uint32_t read_mhartid(void) {
    uint32_t v;
    __asm__ volatile("csrr %0, mhartid" : "=r"(v));
    return v;
}

__attribute__((noinline)) static uint32_t tiny_leaf(uint32_t x) {
    __asm__ volatile("" : "+r"(x));
    return x + 1u;
}

void hart0_main(void);
void hart1_main(void);
void trap_handler_c(uint32_t mcause, uint32_t mepc);

/* Entry point: dispatches Hart 0 and Hart 1 by mhartid */
__attribute__((section(".text.start"), naked))
void _start(void) {
    __asm__ volatile(
        "csrr t0, mhartid\n"
        "bnez t0, 1f\n"
        "li sp, 0x20030000\n"
        "tail hart0_main\n"
        "1:\n"
        "li sp, 0x20034000\n"
        "tail hart1_main\n"
    );
}

/* Aligned trap entry for both Hart 0 and Hart 1 */
__attribute__((aligned(4), naked))
void trap_entry(void) {
    __asm__ volatile(
        "addi sp, sp, -64\n"
        "sw ra, 0(sp)\n"
        "sw t0, 4(sp)\n"
        "sw t1, 8(sp)\n"
        "sw t2, 12(sp)\n"
        "sw a0, 16(sp)\n"
        "sw a1, 20(sp)\n"
        "sw a2, 24(sp)\n"
        "sw a3, 28(sp)\n"
        "sw a4, 32(sp)\n"
        "sw a5, 36(sp)\n"
        "sw a6, 40(sp)\n"
        "sw a7, 44(sp)\n"
        "sw t3, 48(sp)\n"
        "sw t4, 52(sp)\n"
        "sw t5, 56(sp)\n"
        "sw t6, 60(sp)\n"
        "csrr a0, mcause\n"
        "csrr a1, mepc\n"
        "call trap_handler_c\n"
        "lw ra, 0(sp)\n"
        "lw t0, 4(sp)\n"
        "lw t1, 8(sp)\n"
        "lw t2, 12(sp)\n"
        "lw a0, 16(sp)\n"
        "lw a1, 20(sp)\n"
        "lw a2, 24(sp)\n"
        "lw a3, 28(sp)\n"
        "lw a4, 32(sp)\n"
        "lw a5, 36(sp)\n"
        "lw a6, 40(sp)\n"
        "lw a7, 44(sp)\n"
        "lw t3, 48(sp)\n"
        "lw t4, 52(sp)\n"
        "lw t5, 56(sp)\n"
        "lw t6, 60(sp)\n"
        "addi sp, sp, 64\n"
        "mret\n"
    );
}

void trap_handler_c(uint32_t mcause, uint32_t mepc) {
    uint32_t hart = read_mhartid();
    if (mcause == 0x80000003u) { /* MSIP */
        if (hart == 0u) {
            g_msip_hits++;
            REG32(SIO_RISCV_SOFTIRQ) = (1u << 8); /* CORE0_CLR */
        } else {
            g_hart1_msip_hits++;
            REG32(SIO_RISCV_SOFTIRQ) = (1u << 9); /* CORE1_CLR */
        }
        return;
    }
    if (mcause == 0x80000007u) { /* MTIP */
        g_mtip_hits++;
        REG32(SIO_MTIMECMPH) = 0xFFFFFFFFu;
        REG32(SIO_MTIMECMP) = 0xFFFFFFFFu;
        return;
    }
    if (mcause == 0x8000000Bu) { /* MEIP (Xh3irq) */
        g_xh3_hits++;
        /* Clear forced IRQ0 in MEIFA (CSR 0xBE2): window 0, bit 0 -> clear bit 16 */
        __asm__ volatile("csrw 0xBE2, %0" :: "r"(0u));
        return;
    }
    if (mcause == 11u) { /* M-mode ecall */
        g_ecall_hits++;
        __asm__ volatile("csrw mepc, %0" :: "r"(mepc + 4u));
        return;
    }
    REPORT->fault = mcause;
    REPORT->status = 3u;
    for (;;) {}
}

void hart1_main(void) {
    g_hart1_msip_hits = 0u;
    __asm__ volatile("csrw mtvec, %0" :: "r"((uintptr_t)trap_entry));
    __asm__ volatile("csrw mie, %0" :: "r"(1u << 3)); /* MSIE */
    __asm__ volatile("csrsi mstatus, 8");             /* MIE */

    REG32(HART1_MAILBOX + 0x00u) = (read_mhartid() << 16) | (REG32(SIO_BASE + 0x00u) & 0xFFFFu);
    REG32(HART1_MAILBOX + 0x04u) = 0xC0DE0001u;

    /* 1. SIO FIFO ping-pong */
    while ((REG32(SIO_BASE + 0x50u) & 1u) == 0u) {}
    uint32_t v = REG32(SIO_BASE + 0x58u);
    REG32(SIO_BASE + 0x54u) = v ^ 0xA5A55A5Au;

    /* 2. Wait for MSIP cross-hart software interrupt from Hart 0 */
    while (g_hart1_msip_hits == 0u) {}
    REG32(HART1_MAILBOX + 0x08u) = g_hart1_msip_hits;

    /* 3. Hardware Spinlock 7 contention: 200 locked increments */
    while (REG32(HART1_MAILBOX + 0x10u) == 0u) {}
    for (uint32_t i = 0; i < 200u; ++i) {
        while (REG32(SIO_BASE + 0x100u + 7u * 4u) == 0u) {}
        REG32(HART1_MAILBOX + 0x14u) = REG32(HART1_MAILBOX + 0x14u) + 1u;
        __asm__ volatile("fence rw, rw");
        REG32(SIO_BASE + 0x100u + 7u * 4u) = 1u;
    }
    REG32(HART1_MAILBOX + 0x18u) = 1u;

    /* 4. Dual-core RISC-V A-extension AMOADD.W contention: 200 atomic increments */
    while (REG32(HART1_MAILBOX + 0x1Cu) == 0u) {}
    volatile uint32_t *atom = (volatile uint32_t *)(uintptr_t)ATOMIC_WORD;
    for (uint32_t i = 0; i < 200u; ++i) {
        uint32_t prev;
        __asm__ volatile("amoadd.w %0, %1, (%2)" : "=r"(prev) : "r"(1u), "r"(atom) : "memory");
    }
    REG32(HART1_MAILBOX + 0x20u) = 1u;

    /* 5. SRAM bank contention loop while Hart 0 measures */
    while (REG32(HART1_MAILBOX + 0x24u) == 0u) {}
    volatile uint32_t *bank = (volatile uint32_t *)(uintptr_t)(SCRATCH_SRAM + 128u);
    while (REG32(HART1_MAILBOX + 0x24u) == 1u) {
        bank[0] = bank[0] + 1u;
        bank[1] = bank[1] + 1u;
        bank[2] = bank[2] + 1u;
        bank[3] = bank[3] + 1u;
    }
    REG32(HART1_MAILBOX + 0x28u) = 0xD0AE0001u;
    for (;;) { __asm__ volatile("wfi"); }
}

void hart0_main(void) {
    REPORT->magic = 0xC011CAFEu;
    REPORT->status = 1u;
    REPORT->count = 0u;
    REPORT->fault = 0u;

    g_msip_hits = 0u;
    g_mtip_hits = 0u;
    g_xh3_hits = 0u;
    g_ecall_hits = 0u;

    __asm__ volatile("csrw mtvec, %0" :: "r"((uintptr_t)trap_entry));
    /* Enable mcycle counter (clear mcountinhibit bit 0) */
    __asm__ volatile("csrw mcountinhibit, zero");

    /* Release resets for all peripherals */
    uint32_t rst_mask = (1u << 0) | (1u << 2) | (1u << 3) | (1u << 4) | (1u << 5) |
                        (1u << 6) | (1u << 11) | (1u << 12) | (1u << 13) | (1u << 16) |
                        (1u << 17) | (1u << 18) | (1u << 19) | (1u << 23) | (1u << 24) |
                        (1u << 25) | (1u << 26) | (1u << 27) | (1u << 28);
    REG32(RESETS_BASE + 0x00u) &= ~rst_mask;
    while ((REG32(RESETS_BASE + 0x08u) & rst_mask) != rst_mask) {}

    uint32_t seed = REG32(INPUT_SEED);
    if (seed == 0u) seed = 0x11112222u;
    uint32_t flags = REG32(INPUT_FLAGS);

    /* 0x8000..0x8001: CHIP_ID, misa, marchid */
    record(0x8000u, REG32(SYSINFO_CHIP_ID));
    uint32_t misa = 0, marchid = 0;
    __asm__ volatile("csrr %0, misa" : "=r"(misa));
    __asm__ volatile("csrr %0, marchid" : "=r"(marchid));
    record(0x8001u, (misa & 0xFFFF0000u) | (marchid & 0xFFFFu));

    uint32_t s = seed;
    uint32_t a = xorshift32(&s), b = xorshift32(&s);
    uint32_t t0, t1;

    /* 0x8002: 8x add */
    t0 = read_mcycle();
    __asm__ volatile(
        "add %0, %0, %1\n add %0, %0, %1\n add %0, %0, %1\n add %0, %0, %1\n"
        "add %0, %0, %1\n add %0, %0, %1\n add %0, %0, %1\n add %0, %0, %1\n"
        : "+r"(a) : "r"(b));
    t1 = read_mcycle();
    record(0x8002u, t1 - t0);

    /* 0x8003: 8x mul (M ext) */
    t0 = read_mcycle();
    __asm__ volatile(
        "mul %0, %0, %1\n mul %0, %0, %1\n mul %0, %0, %1\n mul %0, %0, %1\n"
        "mul %0, %0, %1\n mul %0, %0, %1\n mul %0, %0, %1\n mul %0, %0, %1\n"
        : "+r"(a) : "r"(b));
    t1 = read_mcycle();
    record(0x8003u, t1 - t0);

    /* 0x8004: 8x divu (M ext, seeded) */
    uint32_t num = 0x87654321u ^ seed;
    uint32_t den = (seed & 0xFFu) | 3u;
    uint32_t q = 0;
    t0 = read_mcycle();
    __asm__ volatile(
        "divu %0, %1, %2\n divu %0, %1, %2\n divu %0, %1, %2\n divu %0, %1, %2\n"
        "divu %0, %1, %2\n divu %0, %1, %2\n divu %0, %1, %2\n divu %0, %1, %2\n"
        : "=&r"(q) : "r"(num), "r"(den));
    t1 = read_mcycle();
    record(0x8004u, t1 - t0);

    /* 0x8005: 8x taken beq */
    t0 = read_mcycle();
    __asm__ volatile(
        "beq zero, zero, 1f\n 1: beq zero, zero, 2f\n 2: beq zero, zero, 3f\n 3: beq zero, zero, 4f\n 4:\n"
        "beq zero, zero, 5f\n 5: beq zero, zero, 6f\n 6: beq zero, zero, 7f\n 7: beq zero, zero, 8f\n 8:\n");
    t1 = read_mcycle();
    record(0x8005u, t1 - t0);

    /* 0x8006: 8x not-taken bne */
    t0 = read_mcycle();
    __asm__ volatile(
        "bne zero, zero, 1f\n 1: bne zero, zero, 2f\n 2: bne zero, zero, 3f\n 3: bne zero, zero, 4f\n 4:\n"
        "bne zero, zero, 5f\n 5: bne zero, zero, 6f\n 6: bne zero, zero, 7f\n 7: bne zero, zero, 8f\n 8:\n");
    t1 = read_mcycle();
    record(0x8006u, t1 - t0);

    /* 0x8007: 8x jal + ret */
    uint32_t acc = a;
    t0 = read_mcycle();
    acc = tiny_leaf(acc); acc = tiny_leaf(acc); acc = tiny_leaf(acc); acc = tiny_leaf(acc);
    acc = tiny_leaf(acc); acc = tiny_leaf(acc); acc = tiny_leaf(acc); acc = tiny_leaf(acc);
    t1 = read_mcycle();
    record(0x8007u, t1 - t0);

    /* 0x8008 / 0x8018: Zba + Zbb + Zbs + Zbkb bitmanip instructions */
    uint32_t bm0 = 0x12345678u ^ seed, bm1 = 0x00F0A55Au, bm_out = 0;
    t0 = read_mcycle();
    __asm__ volatile(
        "sh2add %0, %1, %2\n"
        "clz %0, %0\n"
        "ctz %0, %1\n"
        "cpop %0, %1\n"
        "rol %0, %1, %2\n"
        "rev8 %0, %0\n"
        "bset %0, %0, %2\n"
        "pack %0, %0, %2\n"
        "brev8 %0, %0\n"
        "zip %0, %0\n"
        : "=&r"(bm_out) : "r"(bm0), "r"(bm1));
    t1 = read_mcycle();
    record(0x8008u, t1 - t0);
    record(0x8018u, bm_out);

    /* 0x8009 / 0x8019: Zcb compressed instructions */
    uint32_t zc = 0x12345678u;
    t0 = read_mcycle();
    __asm__ volatile(
        "zext.b %0, %0\n"
        "sext.b %0, %0\n"
        "zext.h %0, %0\n"
        "sext.h %0, %0\n"
        "not %0, %0\n"
        "mul %0, %0, %1\n"
        : "+r"(zc) : "r"(bm1));
    t1 = read_mcycle();
    record(0x8009u, t1 - t0);
    record(0x8019u, zc);

    /* 0x800A / 0x801A: A-extension LR.W/SC.W + AMOADD/AMOXOR/AMOMAX */
    volatile uint32_t *atom = (volatile uint32_t *)(uintptr_t)ATOMIC_WORD;
    *atom = 100u;
    uint32_t ao0 = 0, ao1 = 0, sc_res = 1;
    t0 = read_mcycle();
    __asm__ volatile(
        "amoadd.w %0, %3, (%2)\n"
        "amoxor.w %1, %3, (%2)\n"
        "lr.w t0, (%2)\n"
        "addi t0, t0, 7\n"
        "sc.w %4, t0, (%2)\n"
        : "=&r"(ao0), "=&r"(ao1), "+r"(atom), "+r"(bm1), "=&r"(sc_res) :: "t0", "memory");
    t1 = read_mcycle();
    record(0x800Au, t1 - t0);
    record(0x801Au, (*atom ^ ao0 ^ ao1) + sc_res);

    /* 0x8101..0x8105: SRAM lw/sw, SIO lw, APB lw */
    volatile uint32_t *mem = (volatile uint32_t *)(uintptr_t)SCRATCH_SRAM;
    mem[0] = a; mem[1] = b; mem[2] = q; mem[3] = bm_out;
    uint32_t r0 = 0;
    t0 = read_mcycle();
    __asm__ volatile(
        "lw %0, 0(%1)\n lw %0, 4(%1)\n lw %0, 8(%1)\n lw %0, 12(%1)\n"
        "lw %0, 0(%1)\n lw %0, 4(%1)\n lw %0, 8(%1)\n lw %0, 12(%1)\n"
        : "=&r"(r0) : "r"(mem));
    t1 = read_mcycle();
    record(0x8101u, t1 - t0);

    t0 = read_mcycle();
    __asm__ volatile(
        "sw %0, 0(%1)\n sw %0, 4(%1)\n sw %0, 8(%1)\n sw %0, 12(%1)\n"
        "sw %0, 0(%1)\n sw %0, 4(%1)\n sw %0, 8(%1)\n sw %0, 12(%1)\n"
        :: "r"(r0), "r"(mem) : "memory");
    t1 = read_mcycle();
    record(0x8102u, t1 - t0);

    volatile uint32_t *sio = (volatile uint32_t *)(uintptr_t)SIO_BASE;
    t0 = read_mcycle();
    __asm__ volatile(
        "lw %0, 0(%1)\n lw %0, 0(%1)\n lw %0, 0(%1)\n lw %0, 0(%1)\n"
        "lw %0, 0(%1)\n lw %0, 0(%1)\n lw %0, 0(%1)\n lw %0, 0(%1)\n"
        : "=&r"(r0) : "r"(sio));
    t1 = read_mcycle();
    record(0x8104u, t1 - t0);

    volatile uint32_t *tmr = (volatile uint32_t *)(uintptr_t)(TIMER0_BASE + 0x0Cu);
    t0 = read_mcycle();
    __asm__ volatile(
        "lw %0, 0(%1)\n lw %0, 0(%1)\n lw %0, 0(%1)\n lw %0, 0(%1)\n"
        "lw %0, 0(%1)\n lw %0, 0(%1)\n lw %0, 0(%1)\n lw %0, 0(%1)\n"
        : "=&r"(r0) : "r"(tmr));
    t1 = read_mcycle();
    record(0x8105u, t1 - t0);

    /* 0x8401..0x8404: Hazard3 Traps & Interrupts (MSIP, MTIP, Xh3irq, ecall) */
    __asm__ volatile("csrw mie, %0" :: "r"((1u << 3) | (1u << 7) | (1u << 11))); /* MSIE | MTIE | MEIE */
    __asm__ volatile("csrsi mstatus, 8"); /* MIE */

    /* 0x8401: MSIP self-interrupt */
    t0 = read_mcycle();
    REG32(SIO_RISCV_SOFTIRQ) = (1u << 0); /* CORE0_SET */
    while (g_msip_hits == 0u) {}
    t1 = read_mcycle();
    record(0x8401u, t1 - t0);

    /* 0x8402: MTIME/MTIMECMP MTIP interrupt */
    REG32(SIO_MTIME_CTRL) = 1u | (1u << 1); /* EN | FULLSPEED */
    REG32(SIO_MTIMEH) = 0u;
    REG32(SIO_MTIME) = 0u;
    REG32(SIO_MTIMECMPH) = 0u;
    REG32(SIO_MTIMECMP) = 20u;
    t0 = read_mcycle();
    while (g_mtip_hits == 0u) {}
    t1 = read_mcycle();
    record(0x8402u, t1 - t0);

    /* 0x8403: Xh3irq external IRQ0 force via MEIEA (0xBE0) + MEIFA (0xBE2) */
    __asm__ volatile("csrw 0xBE0, %0" :: "r"((1u << 16) | 0u)); /* enable IRQ0 (bit 0 in window 0) */
    t0 = read_mcycle();
    __asm__ volatile("csrw 0xBE2, %0" :: "r"((1u << 16) | 0u)); /* force IRQ0 */
    while (g_xh3_hits == 0u) {}
    t1 = read_mcycle();
    __asm__ volatile("csrw 0xBE0, zero");
    record(0x8403u, t1 - t0);

    /* 0x8404: Synchronous ecall trap */
    t0 = read_mcycle();
    __asm__ volatile("ecall");
    t1 = read_mcycle();
    record(0x8404u, t1 - t0);

    record(0x8410u, (g_msip_hits & 0xFFu) | ((g_mtip_hits & 0xFFu) << 8) |
                    ((g_xh3_hits & 0xFFu) << 16) | ((g_ecall_hits & 0xFFu) << 24));

    /* 0x8501..0x8505: Dual-core Hazard3 (Hart 0 + Hart 1) */
    if (flags & 1u) {
        uint32_t wait = 0u;
        while (REG32(HART1_MAILBOX + 0x04u) != 0xC0DE0001u && wait < 500000u) wait++;
        uint32_t h1_id = REG32(HART1_MAILBOX + 0x00u);

        /* SIO FIFO ping-pong */
        REG32(SIO_BASE + 0x54u) = 0x2468ACE0u;
        while ((REG32(SIO_BASE + 0x50u) & 1u) == 0u) {}
        uint32_t fifo_reply = REG32(SIO_BASE + 0x58u);
        record(0x8501u, (h1_id == 0x00010001u && fifo_reply == (0x2468ACE0u ^ 0xA5A55A5Au)) ? 1u : 0u);

        /* Cross-hart RISCV_SOFTIRQ (MSIP) from Hart 0 -> Hart 1 */
        REG32(SIO_RISCV_SOFTIRQ) = (1u << 1); /* CORE1_SET */
        wait = 0u;
        while (REG32(HART1_MAILBOX + 0x08u) == 0u && wait < 500000u) wait++;
        record(0x8504u, REG32(HART1_MAILBOX + 0x08u));

        /* Hardware Spinlock 7 dual-core contention: 200 + 200 = 400 */
        REG32(HART1_MAILBOX + 0x14u) = 0u;
        REG32(HART1_MAILBOX + 0x18u) = 0u;
        REG32(HART1_MAILBOX + 0x10u) = 1u;
        for (uint32_t i = 0; i < 200u; ++i) {
            while (REG32(SIO_BASE + 0x100u + 7u * 4u) == 0u) {}
            REG32(HART1_MAILBOX + 0x14u) = REG32(HART1_MAILBOX + 0x14u) + 1u;
            __asm__ volatile("fence rw, rw");
            REG32(SIO_BASE + 0x100u + 7u * 4u) = 1u;
        }
        while (REG32(HART1_MAILBOX + 0x18u) == 0u) {}
        record(0x8502u, REG32(HART1_MAILBOX + 0x14u));

        /* Dual-core A-extension AMOADD.W contention: 200 + 200 = 400 */
        *atom = 0u;
        REG32(HART1_MAILBOX + 0x20u) = 0u;
        REG32(HART1_MAILBOX + 0x1Cu) = 1u;
        for (uint32_t i = 0; i < 200u; ++i) {
            uint32_t prev;
            __asm__ volatile("amoadd.w %0, %1, (%2)" : "=r"(prev) : "r"(1u), "r"(atom) : "memory");
        }
        while (REG32(HART1_MAILBOX + 0x20u) == 0u) {}
        record(0x8503u, *atom);

        /* Dual-core SRAM bank contention timing */
        volatile uint32_t *bank = (volatile uint32_t *)(uintptr_t)(SCRATCH_SRAM + 128u);
        t0 = read_mcycle();
        for (uint32_t i = 0; i < 16u; ++i) {
            bank[4] = bank[4] + 1u; bank[5] = bank[5] + 1u;
            bank[6] = bank[6] + 1u; bank[7] = bank[7] + 1u;
        }
        uint32_t solo_cyc = read_mcycle() - t0;
        REG32(HART1_MAILBOX + 0x24u) = 1u;
        for (volatile uint32_t d = 0; d < 20u; ++d) {}
        t0 = read_mcycle();
        for (uint32_t i = 0; i < 16u; ++i) {
            bank[4] = bank[4] + 1u; bank[5] = bank[5] + 1u;
            bank[6] = bank[6] + 1u; bank[7] = bank[7] + 1u;
        }
        uint32_t cont_cyc = read_mcycle() - t0;
        REG32(HART1_MAILBOX + 0x24u) = 2u;
        while (REG32(HART1_MAILBOX + 0x28u) != 0xD0AE0001u) {}
        record(0x8505u, (solo_cyc << 16) | (cont_cyc & 0xFFFFu));
    }

    /* 0x8506: DMA 64x32-bit word (256 B) SRAM-to-SRAM transfer */
    for (uint32_t i = 0; i < 64u; ++i) {
        REG32(DMA_SRC_BUF + i * 4u) = (seed ^ (i * 0x01010101u));
        REG32(DMA_DST_BUF + i * 4u) = 0u;
    }
    REG32(DMA_BASE + 0x00u) = DMA_SRC_BUF;
    REG32(DMA_BASE + 0x04u) = DMA_DST_BUF;
    REG32(DMA_BASE + 0x08u) = 64u;
    t0 = read_mcycle();
    REG32(DMA_BASE + 0x0Cu) = (0x3Fu << 17) | (1u << 5) | (1u << 4) | (2u << 2) | 1u;
    while (REG32(DMA_BASE + 0x0Cu) & (1u << 26)) {}
    t1 = read_mcycle();
    record(0x8506u, t1 - t0);

    /* 0x8601/0x8602: Seeded mixed workload */
    uint32_t mix = seed ^ 0x5A3C96E1u;
    t0 = read_mcycle();
    for (uint32_t i = 0; i < 16u; ++i) {
        mix = (mix * 1664525u + 1013904223u) ^ REG32(DMA_DST_BUF + ((i & 15u) * 4u));
        mem[i & 3u] = mix;
        mix ^= mem[(i + 1u) & 3u];
    }
    t1 = read_mcycle();
    record(0x8601u, t1 - t0);
    record(0x8602u, mix ^ acc ^ q ^ bm_out);

    /* 0x8610: All 12 RP2350 peripheral groups under Hazard3 RISC-V */
    uint32_t periph_pass = 0u;
    static const uint32_t abc[16] = {0x80636261u,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0x18000000u};
    REG32(SHA256_BASE + 0x00u) = (1u << 0) | (1u << 12);
    for (uint32_t i = 0; i < 16u; ++i) {
        while (!(REG32(SHA256_BASE + 0x00u) & 2u)) {}
        REG32(SHA256_BASE + 0x04u) = abc[i];
    }
    while (!(REG32(SHA256_BASE + 0x00u) & 4u)) {}
    if (REG32(SHA256_BASE + 0x08u) == 0xBA7816BFu && REG32(SHA256_BASE + 0x24u) == 0xF20015ADu) periph_pass |= (1u << 0);

    REG32(TRNG_BASE + 0x140u) = 1u;
    for (volatile uint32_t d = 0; d < 32u; ++d) {}
    REG32(TRNG_BASE + 0x108u) = 0xFu;
    REG32(TRNG_BASE + 0x138u) = 0xEu;
    REG32(TRNG_BASE + 0x130u) = 17u;
    REG32(TRNG_BASE + 0x12Cu) = 1u;
    for (uint32_t w = 0; w < 100000u && !REG32(TRNG_BASE + 0x110u); ++w) {}
    uint32_t trng_v = REG32(TRNG_BASE + 0x114u) | REG32(TRNG_BASE + 0x128u);
    if (trng_v != 0u && REG32(TRNG_BASE + 0x110u) == 0u) periph_pass |= (1u << 1);
    REG32(TRNG_BASE + 0x12Cu) = 0u;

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

    REG32(PWM_BASE + 0x00u) = 0u;
    REG32(PWM_BASE + 0x04u) = 0x10u;
    REG32(PWM_BASE + 0x08u) = 0u;
    REG32(PWM_BASE + 0x10u) = 100u;
    REG32(PWM_BASE + 0xF4u) = 1u;
    REG32(PWM_BASE + 0x00u) = 1u;
    while (!(REG32(PWM_BASE + 0xF4u) & 1u)) {}
    REG32(PWM_BASE + 0x00u) = 0u;
    periph_pass |= (1u << 5);

    REG32(ADC_BASE + 0x00u) = 3u;
    while (!(REG32(ADC_BASE + 0x00u) & (1u << 8))) {}
    REG32(ADC_BASE + 0x00u) = 3u | (4u << 12) | (1u << 2);
    while (!(REG32(ADC_BASE + 0x00u) & (1u << 8))) {}
    uint32_t adc_v = REG32(ADC_BASE + 0x04u);
    if (adc_v > 100u && adc_v < 4096u) periph_pass |= (1u << 6);

    REG32(HSTX_CTRL_BASE + 0x00u) = (1u << 28) | (16u << 16) | (2u << 8);
    REG32(HSTX_FIFO_BASE + 0x04u) = 0x12345678u;
    REG32(HSTX_FIFO_BASE + 0x04u) = 0x9ABCDEF0u;
    REG32(HSTX_CTRL_BASE + 0x00u) |= 1u;
    while (!(REG32(HSTX_FIFO_BASE + 0x00u) & (1u << 9))) {}
    REG32(HSTX_CTRL_BASE + 0x00u) = 0u;
    periph_pass |= (1u << 7);

    uint32_t pio_ok = 1u;
    for (uint32_t p = 0; p < 3u; ++p) {
        uint32_t pb = (p == 0u) ? PIO0_BASE : (p == 1u ? PIO1_BASE : PIO2_BASE);
        REG32(pb + 0x00u) = 0u;
        REG32(pb + 0x48u) = 0x80A0u;
        REG32(pb + 0x4Cu) = 0xA0C7u;
        REG32(pb + 0x50u) = 0x8020u;
        REG32(pb + 0xC8u) = (1u << 16);
        REG32(pb + 0xCCu) = (2u << 12);
        REG32(pb + 0x10u) = 0xDEADBEEFu ^ p;
        REG32(pb + 0x00u) = 1u;
        while (REG32(pb + 0x04u) & (1u << 8)) {}
        if (REG32(pb + 0x20u) != (0xDEADBEEFu ^ p)) pio_ok = 0u;
        REG32(pb + 0x00u) = 0u;
    }
    if (pio_ok) periph_pass |= (1u << 8);

    REG32(TICKS_BASE + 0x18u + 0x04u) = 12u; REG32(TICKS_BASE + 0x18u) = 1u;
    REG32(TICKS_BASE + 0x24u + 0x04u) = 12u; REG32(TICKS_BASE + 0x24u) = 1u;
    uint32_t tm0 = REG32(TIMER0_BASE + 0x28u);
    uint32_t tm1 = REG32(TIMER1_BASE + 0x28u);
    for (volatile uint32_t d = 0; d < 200u; ++d) {}
    if (REG32(TIMER0_BASE + 0x28u) != tm0 && REG32(TIMER1_BASE + 0x28u) != tm1) periph_pass |= (1u << 9);

    REG32(WATCHDOG_BASE + 0x0Cu) = 0x51C01234u;
    REG32(USB_DPRAM_BASE + 0x100u) = 0xCAFEBABEu;
    if (REG32(WATCHDOG_BASE + 0x0Cu) == 0x51C01234u && REG32(USB_DPRAM_BASE + 0x100u) == 0xCAFEBABEu)
        periph_pass |= (1u << 10);

    REG32(SIO_BASE + 0xACu) = (0u << 0) | (0u << 5) | (31u << 10);
    REG32(SIO_BASE + 0x80u) = 100u;
    REG32(SIO_BASE + 0x88u) = 23u;
    if (REG32(SIO_BASE + 0xA0u) == 123u) periph_pass |= (1u << 11);

    record(0x8610u, periph_pass);

    REPORT->status = 2u;
    for (;;) { __asm__ volatile("wfi"); }
}
