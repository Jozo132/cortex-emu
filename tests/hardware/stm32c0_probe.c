#include <stdint.h>

#define WORD(address) (*(volatile uint32_t *)(uintptr_t)(address))
#define REPORT ((volatile uint32_t *)0x20001000u)
#define SCRATCH ((volatile uint32_t *)0x20001500u)

void probe_start(void);
void probe_main(void);
void probe_exception(void);
void probe_fault(void);

__attribute__((section(".vectors"), used)) const uintptr_t vectors[48] = {
    [0] = 0x20001800u,
    [1] = (uintptr_t)probe_start,
    [2] = (uintptr_t)probe_fault,
    [3] = (uintptr_t)probe_fault,
    [11] = (uintptr_t)probe_exception,
    [14] = (uintptr_t)probe_exception,
    [15] = (uintptr_t)probe_exception,
    [16] = (uintptr_t)probe_exception,
#ifdef PROBE_EXTENDED
    [21] = (uintptr_t)probe_exception,
#endif
};

__attribute__((naked)) void probe_start(void) {
    __asm volatile(".syntax unified\ncpsid i\nldr r0, =0x20001800\nmov sp, r0\nbl probe_main\nb .\n.ltorg");
}

void probe_exception(void) {
    uint32_t ipsr;
    __asm volatile("mrs %0, ipsr" : "=r"(ipsr));
#ifdef PROBE_EXTENDED
    if (ipsr == 21u) WORD(0x4002180Cu) = 1u;
#endif
    SCRATCH[5] = ipsr;
    SCRATCH[4]++;
}

void probe_fault(void) {
    REPORT[3] = 1u;
    REPORT[1] = 3u;
    for (;;) __asm volatile("nop");
}

static void record(uint32_t id, uint32_t value) {
    uint32_t index = REPORT[2];
    if (index >= 120u) {
        REPORT[3] = 2u;
        REPORT[1] = 3u;
        for (;;) __asm volatile("nop");
    }
    REPORT[4u + index * 2u] = id;
    REPORT[5u + index * 2u] = value;
    REPORT[2] = index + 1u;
}

static void snapshot(uint32_t id, uint32_t address) { record(id, WORD(address)); }

#ifdef PROBE_ARBITRATION
static void probe_arbitration(void) {
    WORD(0x40021038u) |= 1u;
    for (uint32_t scenario = 0u; scenario < 4u; scenario++) {
        SCRATCH[4] = 0u;
        for (uint32_t channel = 0u; channel < 3u; channel++) {
            uint32_t base = 0x40020008u + channel * 0x14u;
            WORD(base) = 0u;
            WORD(base + 0x04u) = 4096u;
            WORD(base + 0x08u) = 0x20001500u + channel * 4u;
            WORD(base + 0x0Cu) = 0x20001510u;
            SCRATCH[channel] = channel + 1u;
        }
        WORD(0x40020004u) = 0xFFFu;
        for (uint32_t reverse = 3u; reverse > 0u; reverse--) {
            uint32_t channel = reverse - 1u;
            uint32_t priority = scenario == channel + 1u ? 3u : 0u;
            WORD(0x40020008u + channel * 0x14u) = 0x4A01u | (priority << 12);
        }
        uint32_t budget = 100000u;
        while ((WORD(0x40020000u) & 0x222u) != 0x222u && --budget) {
        }
        record(0x7300u + scenario * 4u, SCRATCH[4]);
        record(0x7301u + scenario * 4u, budget != 0u);
        record(0x7302u + scenario * 4u, WORD(0x40020000u) & 0xFFFu);
        record(0x7303u + scenario * 4u, WORD(0x4002000Cu) + WORD(0x40020020u) + WORD(0x40020034u));
        WORD(0x40020008u) = 0u;
        WORD(0x4002001Cu) = 0u;
        WORD(0x40020030u) = 0u;
    }
    WORD(0x40020008u) = 0u;
    WORD(0x4002001Cu) = 0u;
    WORD(0x40020030u) = 0u;
}
#endif

#ifdef PROBE_EXTENDED
static void probe_extended(void) {
    WORD(0x40021038u) |= 0x1001u;
    __asm volatile("dsb\nisb" ::: "memory");
    snapshot(0x7000u, 0x40023000u);
    snapshot(0x7001u, 0x40023008u);
    snapshot(0x7002u, 0x40023010u);
    snapshot(0x7003u, 0x40023014u);
    WORD(0x40023004u) = 0x1234ABCDu;
    snapshot(0x7004u, 0x40023004u);
    const uint32_t values[] = {0u, 0xFFFFFFFFu, 0x12345678u, 0x87654321u};
    for (uint32_t index = 0u; index < 4u; index++) {
        WORD(0x40023000u) = values[index];
        snapshot(0x7010u + index, 0x40023000u);
    }
    const uint32_t polynomials[] = {0x04C11DB7u, 0x1021u, 0x07u, 0x09u};
    for (uint32_t index = 0u; index < 4u; index++) {
        WORD(0x40023014u) = polynomials[index];
        WORD(0x40023010u) = 0xFFFFFFFFu;
        WORD(0x40023008u) = (index << 3) | 1u;
        WORD(0x40023000u) = 0x12345678u;
        snapshot(0x7020u + index, 0x40023000u);
        snapshot(0x7024u + index, 0x40023014u);
    }
    WORD(0x40023014u) = 0x04C11DB7u;
    for (uint32_t index = 0u; index < 4u; index++) {
        WORD(0x40023008u) = (index << 5) | 0x81u;
        WORD(0x40023000u) = 0x12345678u;
        snapshot(0x7030u + index, 0x40023000u);
    }
    WORD(0x40023008u) = 1u;
    *(volatile uint8_t *)(uintptr_t)0x40023000u = 0x12u;
    snapshot(0x7040u, 0x40023000u);
    *(volatile uint16_t *)(uintptr_t)0x40023000u = 0x3456u;
    snapshot(0x7041u, 0x40023000u);

    WORD(0x40021880u) = 0u;
    WORD(0x40021800u) = 0u;
    WORD(0x40021804u) = 0u;
    WORD(0x4002180Cu) = 0xFFFFu;
    WORD(0x40021810u) = 0xFFFFu;
    WORD(0xE000E280u) = 0xE0u;
    snapshot(0x7100u, 0x40021880u);
    WORD(0x40021808u) = 1u;
    __asm volatile("dsb\nisb\nnop\nnop" ::: "memory");
    record(0x7101u, WORD(0x40021808u) & 1u);
    record(0x7102u, WORD(0x4002180Cu) & 1u);
    record(0x7103u, WORD(0xE000E200u) & 0xE0u);
    WORD(0x40021880u) = 1u;
    WORD(0xE000E100u) = 0x20u;
    __asm volatile("dsb\nisb\nnop\nnop" ::: "memory");
    record(0x7104u, WORD(0xE000E200u) & 0xE0u);
    WORD(0x40021808u) = 1u;
    __asm volatile("dsb\nisb\nnop\nnop" ::: "memory");
    record(0x7107u, WORD(0x40021808u) & 1u);
    record(0x7108u, WORD(0x4002180Cu) & 1u);
    record(0x7109u, WORD(0x40021810u) & 1u);
    record(0x710Au, WORD(0xE000E200u) & 0xE0u);
    WORD(0x4002180Cu) = 1u;
    __asm volatile("dsb\nisb" ::: "memory");
    record(0x7105u, WORD(0x40021808u) & 1u);
    record(0x7106u, WORD(0x4002180Cu) & 1u);
    WORD(0xE000E280u) = 0x20u;
    SCRATCH[4] = 0u;
    SCRATCH[5] = 0u;
    __asm volatile("dsb\nisb" ::: "memory");
    WORD(0x40021808u) = 1u;
    __asm volatile("cpsie i\ndsb\nisb\n.rept 64\nnop\n.endr\ncpsid i" ::: "memory");
    record(0x7110u, SCRATCH[4]);
    record(0x7111u, SCRATCH[5]);
    record(0x7112u, WORD(0x4002180Cu) & 1u);
    WORD(0x40021880u) = 0u;
    WORD(0xE000E180u) = 0x20u;
    WORD(0xE000E280u) = 0xE0u;

    for (uint32_t width = 0u; width < 3u; width++) {
        for (uint32_t index = 0u; index < 8u; index++) {
            WORD(0x20001580u + index * 4u) = 0x10203040u + index * 0x01010101u;
            WORD(0x200015C0u + index * 4u) = 0u;
        }
        WORD(0x40020008u) = 0u;
        WORD(0x40020004u) = 15u;
        WORD(0x4002000Cu) = 8u;
        WORD(0x40020010u) = 0x20001580u;
        WORD(0x40020014u) = 0x200015C0u;
        WORD(0x40020008u) = 0x40C1u | (width << 8) | (width << 10);
        uint32_t budget = 20000u;
        while (!(WORD(0x40020000u) & 2u) && --budget) {
        }
        record(0x7200u + width * 0x10u, budget != 0u);
        record(0x7201u + width * 0x10u, WORD(0x40020000u) & 15u);
        snapshot(0x7202u + width * 0x10u, 0x4002000Cu);
        snapshot(0x7203u + width * 0x10u, 0x40020010u);
        snapshot(0x7204u + width * 0x10u, 0x40020014u);
        snapshot(0x7205u + width * 0x10u, 0x200015C0u);
        snapshot(0x7206u + width * 0x10u, 0x200015C4u);
        snapshot(0x7207u + width * 0x10u, 0x200015DCu);
        record(0x7208u + width * 0x10u, WORD(0x40020008u) & 1u);
        WORD(0x40020008u) = 0u;
    }
}
#endif

#ifdef PROBE_TIMING
#define TIMING_TEXT(value) #value
#define TIMING_WINDOW(name, count)                                                                                                         \
    __attribute__((noinline)) static uint32_t name(uint32_t address, uint32_t mode, uint32_t counter) {                                    \
        uint32_t start, finish, scratch;                                                                                                   \
        __asm volatile(                                                                                                                    \
            "ldr %[start], [%[counter]]\ncmp %[mode], #0\nbne 1f\n.rept " TIMING_TEXT(                                                     \
                count) "\nnop\n.endr\nb 3f\n1:\ncmp %[mode], #1\nbne 2f\n.rept " TIMING_TEXT(count) "\nldr %[scratch], "                   \
                                                                                                    "[%[address]]\n.endr\nb "              \
                                                                                                    "3f\n2:\n.rept " TIMING_TEXT(          \
                                                                                                        count) "\nstr %[mode], "           \
                                                                                                               "[%[address]]\n.endr\n3:"   \
                                                                                                               "\nldr %[finish], "         \
                                                                                                               "[%[counter]]"              \
            : [start] "=&l"(start), [finish] "=&l"(finish), [scratch] "=&l"(scratch)                                                       \
            : [address] "l"(address), [mode] "l"(mode), [counter] "l"(counter)                                                             \
            : "cc", "memory");                                                                                                             \
        return start - finish;                                                                                                             \
    }
TIMING_WINDOW(timing_short, 16)
TIMING_WINDOW(timing_long, 64)

static void timing_pair(uint32_t id, uint32_t address, uint32_t mode, uint32_t counter) {
    uint32_t short_window = timing_short(address, mode, counter);
    uint32_t long_window = timing_long(address, mode, counter);
    if (counter != 0xE000E018u) {
        short_window = 0u - short_window;
        long_window = 0u - long_window;
    }
    record(id, short_window & 0xFFFFFFu);
    record(id + 1u, long_window & 0xFFFFFFu);
    record(id + 2u, (long_window - short_window) & 0xFFFFFFu);
}

static void probe_timing(void) {
    WORD(0xE000E014u) = 0xFFFFFFu;
    WORD(0xE000E018u) = 0u;
    WORD(0xE000E010u) = 5u;
    __asm volatile("dsb\nisb" ::: "memory");
    for (uint32_t mode = 0u; mode < 3u; mode++) timing_pair(0x6000u + mode * 4u, 0x20001580u, mode, 0xE000E018u);
    WORD(0x4002103Cu) |= 2u;
    WORD(0x40000428u) = 0u;
    WORD(0x4000042Cu) = 0xFFFFu;
    WORD(0x40000414u) = 1u;
    WORD(0x40000400u) = 1u;
    const uint32_t prescalers[] = {0u, 4u, 5u, 6u};
    for (uint32_t index = 0u; index < 4u; index++) {
        WORD(0x40021008u) = prescalers[index] << 12;
        __asm volatile("dsb\nisb\nnop\nnop" ::: "memory");
        timing_pair(0x6100u + index * 0x20u, 0x4000042Cu, 1u, 0xE000E018u);
        timing_pair(0x6110u + index * 0x20u, 0x4000043Cu, 2u, 0xE000E018u);
        timing_pair(0x6200u + index * 4u, 0x20001580u, 0u, 0x40000424u);
    }
    WORD(0x40000400u) = 0u;
    WORD(0x40021008u) = 0u;
    WORD(0xE000E010u) = 1u;
    WORD(0xE000E018u) = 0u;
    __asm volatile("dsb\nisb" ::: "memory");
    timing_pair(0x6300u, 0x20001580u, 0u, 0xE000E018u);
    WORD(0xE000E010u) = 0u;
}
#endif

#ifdef PROBE_IO
static uint32_t wait_bits(uint32_t address, uint32_t mask, uint32_t expected) {
    for (uint32_t budget = 0u; budget < 20000u; budget++) {
        if ((WORD(address) & mask) == expected) return 1u;
    }
    return 0u;
}

static void probe_io(void) {
    uint32_t base = WORD(0x200014E0u);
    uint32_t pins = WORD(0x200014E4u) & 0xFFFFu;
    if (base != 0x50000000u || !pins || (pins & 0xE000u)) {
        REPORT[3] = 3u;
        return;
    }
    WORD(0x40021034u) |= 1u;
    uint32_t fields = 0u;
    uint32_t outputs = 0u;
    for (uint32_t pin = 0u; pin < 16u; pin++) {
        if (pins & (1u << pin)) {
            fields |= 3u << (pin * 2u);
            outputs |= 1u << (pin * 2u);
        }
    }
    WORD(base + 0x28u) = pins;
    WORD(base) = (WORD(base) & ~fields) | outputs;
    record(0x5000u, WORD(base) & fields);
    WORD(base + 0x04u) &= ~pins;
    record(0x5001u, WORD(base + 0x04u) & pins);
    WORD(base + 0x08u) = (WORD(base + 0x08u) & ~fields) | fields;
    record(0x5002u, WORD(base + 0x08u) & fields);
    WORD(base + 0x0Cu) = (WORD(base + 0x0Cu) & ~fields) | outputs;
    record(0x5003u, WORD(base + 0x0Cu) & fields);
    WORD(base + 0x18u) = pins;
    record(0x5004u, WORD(base + 0x14u) & pins);
    record(0x5005u, WORD(base + 0x10u) & pins);
    WORD(base + 0x18u) = pins | (pins << 16);
    record(0x5006u, WORD(base + 0x14u) & pins);
    WORD(base + 0x28u) = pins;
    record(0x5007u, WORD(base + 0x14u) & pins);
    record(0x5008u, WORD(base + 0x10u) & pins);
    WORD(base + 0x14u) = pins;
    record(0x5009u, WORD(base + 0x14u) & pins);
    WORD(base + 0x14u) = 0u;
    record(0x500Au, WORD(base + 0x14u) & pins);
    snapshot(0x500Bu, base + 0x18u);
    snapshot(0x500Cu, base + 0x28u);
    WORD(base) |= fields;
    record(0x500Du, WORD(base + 0x10u) & pins);
    WORD(base + 0x14u) = pins;
    WORD(0x40021034u) &= ~1u;
    record(0x500Eu, WORD(base + 0x14u) & pins);
    WORD(base + 0x14u) = 0u;
    WORD(0x40021034u) |= 1u;
    record(0x500Fu, WORD(base + 0x14u) & pins);
    WORD(base + 0x28u) = pins;

    WORD(0x40021034u) |= 2u;
    WORD(0x50000420u) &= 0x00FFFFFFu;
    WORD(0x50000400u) = (WORD(0x50000400u) & ~0xF000u) | 0xA000u;
    record(0x5100u, WORD(0x50000400u) & 0xF000u);
    record(0x5101u, WORD(0x50000420u) & 0xFF000000u);
    WORD(0x40021040u) |= 0x4000u;
    WORD(0x40021030u) |= 0x4000u;
    WORD(0x40021030u) &= ~0x4000u;
    WORD(0x4001380Cu) = 104u;
    snapshot(0x5102u, 0x4001380Cu);
    WORD(0x40013800u) = 9u;
    record(0x5103u, wait_bits(0x4001381Cu, 1u << 21, 1u << 21));
    record(0x5104u, WORD(0x4001381Cu) & 0xC0u);
    WORD(0x40013820u) = 1u << 6;
    record(0x5105u, WORD(0x4001381Cu) & 0x40u);
    WORD(0x40013828u) = 0x55u;
    record(0x5106u, wait_bits(0x4001381Cu, 0xC0u, 0xC0u));
    WORD(0x40013800u) = 13u;
    record(0x5107u, wait_bits(0x4001381Cu, 3u << 21, 3u << 21));
    WORD(0x40013800u) = 0u;
    record(0x5108u, wait_bits(0x4001381Cu, 3u << 21, 0u));
    WORD(0x40013800u) = 0x2000000Du;
    WORD(0x40013808u) = 0x10000000u;
    record(0x5400u, WORD(0x4001381Cu) & 0x0D8000E8u);
    WORD(0xE000E280u) = 1u << 27;
    WORD(0x40013808u) = 0x10800000u;
    record(0x5401u, wait_bits(0xE000E200u, 1u << 27, 1u << 27));
    WORD(0x40013808u) = 0x10000000u;
    (void)WORD(0x40013808u);
    __asm volatile("dsb\nisb\nnop\nnop" ::: "memory");
    WORD(0xE000E280u) = 1u << 27;
    __asm volatile("dsb\nisb" ::: "memory");
    record(0x5402u, WORD(0xE000E200u) & (1u << 27));
    WORD(0x40013828u) = 0xC3u;
    record(0x5403u, wait_bits(0x4001381Cu, 0xC0u, 0xC0u));
    record(0x5404u, WORD(0x4001381Cu) & 0x0D8000E8u);
    WORD(0x40013820u) = 0x40u;
    record(0x5405u, WORD(0x4001381Cu) & 0x40u);
    WORD(0x40013818u) = 8u;
    record(0x5406u, WORD(0x4001381Cu) & 0x5000020u);
    WORD(0x40013808u) = 0x14000000u;
    snapshot(0x5407u, 0x40013808u);
    WORD(0x40013800u) = 0u;
    WORD(0x50000400u) |= 0xF000u;

    WORD(0x50000000u) |= 0xF000u;
    WORD(0x5000000Cu) &= ~0xF000u;
    WORD(0x40021040u) |= 0x100000u;
    WORD(0x40021030u) |= 0x100000u;
    WORD(0x40021030u) &= ~0x100000u;
    WORD(0x40012410u) = 0x40000000u;
    WORD(0x40012414u) = 7u;
    WORD(0x40012408u) = 1u << 28;
    for (volatile uint32_t settle = 0u; settle < 1000u; settle++) {
    }
    WORD(0x40012408u) |= 1u << 31;
    record(0x5200u, wait_bits(0x40012408u, 1u << 31, 0u));
    record(0x5201u, (WORD(0x40012400u) >> 11) & 1u);
    WORD(0x40012400u) = 0xFFFFFFFFu;
    WORD(0x40012408u) |= 1u;
    record(0x5202u, wait_bits(0x40012400u, 1u, 1u));
    for (uint32_t channel = 6u; channel <= 7u; channel++) {
        uint32_t id = 0x5210u + (channel - 6u) * 0x10u;
        WORD(0x40012428u) = 1u << channel;
        WORD(0x40012400u) = 0xFFFFFFFFu;
        WORD(0x40012408u) |= 4u;
        record(id, wait_bits(0x40012400u, 0x0Cu, 0x0Cu));
        record(id + 1u, WORD(0x40012440u) <= 4095u);
        record(id + 2u, WORD(0x40012400u) & 4u);
        record(id + 3u, WORD(0x40012408u) & 4u);
    }
    WORD(0x40012408u) |= 2u;
    record(0x5230u, wait_bits(0x40012408u, 3u, 0u));
    WORD(0x40021038u) |= 1u;
    WORD(0x40020808u) = 5u;
    WORD(0x40020034u) = 2u;
    WORD(0x40020038u) = 0x40012440u;
    WORD(0x4002003Cu) = 0x20001540u;
    WORD(0x40020030u) = 0xAA1u;
    WORD(0x20001540u) = 0xFFFFFFFFu;
    WORD(0x20001544u) = 0xFFFFFFFFu;
    WORD(0x4001240Cu) = 0x203003u;
    WORD(0x40012410u) = 0x4000000Du;
    WORD(0x40012414u) = 7u;
    WORD(0x40012428u) = 0xFFFFFF76u;
    WORD(0x40012400u) = 0xFFFFFFFFu;
    WORD(0x40012408u) = 0x10000001u;
    wait_bits(0x40012400u, 1u, 1u);
    WORD(0x40012408u) = 0x10000004u;
    record(0x5300u, WORD(0x40012408u) & 1u);
    record(0x5301u, wait_bits(0x40020000u, 0x200u, 0x200u));
    record(0x5302u, WORD(0x20001540u) <= 65520u);
    record(0x5303u, WORD(0x20001544u) <= 65520u);
    record(0x5304u, WORD(0x40020030u) & 1u);
    record(0x5305u, WORD(0x4002003Cu) == 0x20001540u);
    record(0x5306u, WORD(0x40020038u) == 0x40012440u);
    WORD(0x40020004u) = 0x100u;
    record(0x5307u, wait_bits(0x40020000u, 0x200u, 0x200u));
    WORD(0x40012408u) = 0x10000010u;
    record(0x5308u, wait_bits(0x40012408u, 0x14u, 0u));
    WORD(0x40020030u) = 0u;
    WORD(0x40020004u) = 0x100u;
    record(0x5309u, WORD(0x40020000u) & 0xF00u);
    WORD(0x40012408u) = 0x10000002u;
    record(0x530Au, wait_bits(0x40012408u, 3u, 0u));
    WORD(0x40021040u) |= 0x800u;
    WORD(0x40021030u) |= 0x800u;
    WORD(0x40021030u) &= ~0x800u;
    WORD(0x40012C2Cu) = 9u;
    WORD(0x40012C14u) = 1u;
    __asm volatile("dsb\nisb" ::: "memory");
    record(0x5500u, WORD(0x40012C10u) & 1u);
    WORD(0x40012C00u) = 2u;
    WORD(0x40012C10u) = 0u;
    WORD(0x40012C14u) = 1u;
    record(0x5501u, WORD(0x40012C10u) & 1u);
    WORD(0x40012C00u) = 4u;
    WORD(0x40012C14u) = 1u;
    record(0x5502u, WORD(0x40012C10u) & 1u);
    WORD(0x40012C00u) = 0x10u;
    WORD(0x40012C14u) = 1u;
    __asm volatile("dsb\nisb" ::: "memory");
    snapshot(0x5503u, 0x40012C24u);
    WORD(0x40012C00u) = 8u;
    WORD(0x40012C2Cu) = 99u;
    WORD(0x40012C14u) = 1u;
    WORD(0x40012C00u) = 9u;
    record(0x5504u, wait_bits(0x40012C00u, 1u, 0u));
    snapshot(0x5505u, 0x40012C24u);
    WORD(0x40012C00u) = 0u;
    WORD(0x40012C10u) = 0u;
    WORD(0x40012C0Cu) = 1u;
    WORD(0xE000E280u) = 1u << 13;
    WORD(0x40012C14u) = 1u;
    record(0x5506u, wait_bits(0xE000E200u, 1u << 13, 1u << 13));
    WORD(0x40012C0Cu) = 0u;
    WORD(0x40012C10u) = 0u;
    if (base == 0x50000000u && (pins & 4u)) {
        WORD(base) = (WORD(base) & ~0x30u) | 0x20u;
        WORD(base + 0x20u) = (WORD(base + 0x20u) & ~0xF00u) | 0x500u;
        WORD(0x40012C1Cu) = 0x68u;
        WORD(0x40012C3Cu) = 40u;
        WORD(0x40012C20u) = 0x100u;
        WORD(0x40012C44u) = 0x8400u;
        WORD(0x40012C14u) = 1u;
        record(0x5600u, wait_bits(base + 0x10u, 4u, 4u));
        WORD(0x40012C24u) = 50u;
        record(0x5601u, wait_bits(base + 0x10u, 4u, 0u));
        WORD(0x40012C3Cu) = 70u;
        record(0x5602u, WORD(base + 0x10u) & 4u);
        WORD(0x40012C14u) = 1u;
        WORD(0x40012C24u) = 50u;
        record(0x5603u, wait_bits(base + 0x10u, 4u, 4u));
        WORD(0x40012C20u) = 0x300u;
        record(0x5604u, wait_bits(base + 0x10u, 4u, 0u));
        WORD(0x40012C44u) = 0x400u;
        record(0x5605u, wait_bits(base + 0x10u, 4u, 0u));
        WORD(base) |= 0x30u;
    }
    WORD(0x40021040u) &= ~0x800u;
}
#endif

static void pending_exception(uint32_t request, uint32_t address, uint32_t expected) {
    WORD(address) = request;
    __asm volatile("cpsie i\ndsb\nisb" ::: "memory");
    for (volatile uint32_t budget = 10000u; SCRATCH[4] != expected && budget; budget--) {
    }
    __asm volatile("cpsid i" ::: "memory");
}

__attribute__((used)) void probe_main(void) {
    REPORT[0] = 0xC011CAFEu;
    REPORT[1] = 1u;
    REPORT[2] = 0u;
    REPORT[3] = 0u;
    WORD(0xE000ED08u) = 0x20000000u;
    WORD(0xE000E010u) = 0u;
    WORD(0xE000E180u) = 0xFFFFFFFFu;
    WORD(0xE000E280u) = 0xFFFFFFFFu;
    WORD(0xE000ED04u) = (1u << 25) | (1u << 27);
#ifdef PROBE_ARBITRATION
    probe_arbitration();
#elif defined(PROBE_EXTENDED)
    probe_extended();
#elif defined(PROBE_TIMING)
    probe_timing();
#elif defined(PROBE_IO)
    probe_io();
#else
    SCRATCH[0] = 0x12345678u;
    record(0x1000u, *(volatile uint8_t *)SCRATCH);
    record(0x1001u, *(volatile uint16_t *)SCRATCH);
    *((volatile uint8_t *)SCRATCH + 1u) = 0xABu;
    record(0x1002u, SCRATCH[0]);
    *((volatile uint16_t *)SCRATCH + 1u) = 0xCDEFu;
    record(0x1003u, SCRATCH[0]);
    record(0x1004u, __builtin_bswap32(SCRATCH[0]));
    SCRATCH[1] = 0x10203u;
    record(0x1005u, SCRATCH[0] * SCRATCH[1]);
    uint32_t result, flags;
    uint32_t operand = 0x7FFFFFFFu;
    __asm volatile(".syntax unified\nadds %0, %0, #1\nmrs %1, apsr" : "+l"(operand), "=r"(flags) : : "cc");
    record(0x1006u, operand);
    record(0x1007u, flags & 0xF0000000u);
    __asm volatile("mrs %0, primask" : "=r"(result));
    record(0x1008u, result);
    SCRATCH[0] = 0x87654321u;
    const uint32_t shifts[] = {0u, 1u, 7u, 16u, 31u};
    for (uint32_t index = 0u; index < 5u; index++) {
        uint32_t shift = shifts[index];
        record(0x1100u + index * 3u, SCRATCH[0] << shift);
        record(0x1101u + index * 3u, SCRATCH[0] >> shift);
        record(0x1102u + index * 3u, (uint32_t)((int32_t)SCRATCH[0] >> shift));
    }
    record(0x1120u, (uint32_t)(int32_t)(int8_t)(SCRATCH[0] >> 24));
    record(0x1121u, (uint32_t)(int32_t)(int16_t)(SCRATCH[0] >> 16));

    snapshot(0x2000u, 0x40021000u);
    snapshot(0x2001u, 0x40021008u);
    snapshot(0x2002u, 0x40021034u);
    snapshot(0x2003u, 0x4002103Cu);
    snapshot(0x2004u, 0x40021040u);
    record(0x2100u, WORD(0x40022000u) & 0x0307u);
    snapshot(0x2101u, 0x40022014u);
    record(0x2102u, WORD(0x40022010u) & 0xC3FBu);

    WORD(0xE000E400u) = 0xFF55AA00u;
    snapshot(0x3000u, 0xE000E400u);
    WORD(0xE000E400u) = 0u;
    WORD(0xE000E100u) = 1u;
    snapshot(0x3001u, 0xE000E100u);
    WORD(0xE000E180u) = 1u;
    snapshot(0x3002u, 0xE000E100u);
    WORD(0xE000E200u) = 1u;
    snapshot(0x3003u, 0xE000E200u);
    WORD(0xE000E280u) = 1u;
    snapshot(0x3004u, 0xE000E200u);
    SCRATCH[4] = 0u;
    SCRATCH[5] = 0u;
    __asm volatile("cpsie i\nsvc #0\ncpsid i" ::: "memory");
    record(0x3010u, SCRATCH[4]);
    record(0x3011u, SCRATCH[5]);
    pending_exception(1u << 28, 0xE000ED04u, 2u);
    record(0x3012u, SCRATCH[4]);
    record(0x3013u, SCRATCH[5]);
    pending_exception(1u << 26, 0xE000ED04u, 3u);
    record(0x3014u, SCRATCH[4]);
    record(0x3015u, SCRATCH[5]);
    WORD(0xE000E100u) = 1u;
    pending_exception(1u, 0xE000E200u, 4u);
    WORD(0xE000E180u) = 1u;
    record(0x3016u, SCRATCH[4]);
    record(0x3017u, SCRATCH[5]);

    const uint32_t bases[] = {0x40000400u, 0x40012C00u, 0x40002000u, 0x40014400u, 0x40014800u};
    for (uint32_t timer = 0u; timer < 5u; timer++) {
        uint32_t enable = timer == 0u ? 0x4002103Cu : 0x40021040u;
        uint32_t reset = timer == 0u ? 0x4002102Cu : 0x40021030u;
        const uint32_t masks[] = {0x02u, 0x0800u, 0x8000u, 0x20000u, 0x40000u};
        uint32_t bit = masks[timer];
        uint32_t base = bases[timer];
        uint32_t id = 0x4000u + timer * 0x10u;
        WORD(enable) |= bit;
        WORD(reset) |= bit;
        WORD(reset) &= ~bit;
        WORD(base) = 0u;
        snapshot(id, base + 0x2Cu);
        WORD(base + 0x28u) = 47u;
        WORD(base + 0x2Cu) = 999u;
        WORD(base + 0x14u) = 1u;
        snapshot(id + 1u, base + 0x28u);
        snapshot(id + 2u, base + 0x2Cu);
        record(id + 3u, WORD(base + 0x10u) & 1u);
        WORD(base + 0x10u) = 0u;
        record(id + 4u, WORD(base + 0x10u) & 1u);
        WORD(base + 0x24u) = 123u;
        snapshot(id + 5u, base + 0x24u);
        WORD(reset) |= bit;
        WORD(reset) &= ~bit;
        snapshot(id + 6u, base + 0x28u);
        snapshot(id + 7u, base + 0x2Cu);
        WORD(base + 0x28u) = 0x12345678u;
        snapshot(id + 8u, base + 0x28u);
        WORD(base + 0x2Cu) = 0x12345678u;
        snapshot(id + 9u, base + 0x2Cu);
        WORD(base + 0x24u) = 0x12345678u;
        snapshot(id + 10u, base + 0x24u);
        WORD(enable) &= ~bit;
        snapshot(id + 11u, base + 0x24u);
        WORD(base + 0x24u) = 0x0099u;
        WORD(enable) |= bit;
        snapshot(id + 12u, base + 0x24u);
        WORD(enable) &= ~bit;
    }
#endif
    __asm volatile("dsb\nisb" ::: "memory");
    REPORT[1] = 2u;
    for (;;) __asm volatile("nop");
}