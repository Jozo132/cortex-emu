#include <stdint.h>

#define WORD(address) (*(volatile uint32_t *)(uintptr_t)(address))
#define REPORT ((volatile uint32_t *)0x20001000u)

void probe_start(void);
void probe_main(void);
void probe_fault(void);

__attribute__((section(".vectors"), used)) const uintptr_t vectors[48] = {
    [0] = 0x20001800u,
    [1] = (uintptr_t)probe_start,
    [2] = (uintptr_t)probe_fault,
    [3] = (uintptr_t)probe_fault,
};

__attribute__((naked)) void probe_start(void) {
    __asm volatile(".syntax unified\ncpsid i\nldr r0, =0x20001800\nmov sp, r0\nbl probe_main\nb .\n.ltorg");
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

static uint32_t wait_bits(uint32_t address, uint32_t mask, uint32_t expected) {
    for (uint32_t budget = 0u; budget < 100000u; budget++) {
        if ((WORD(address) & mask) == expected) return 1u;
    }
    return 0u;
}

void probe_main(void) {
    REPORT[0] = 0xC011CAFEu;
    REPORT[1] = 1u;
    REPORT[2] = 0u;
    REPORT[3] = 0u;

    /* 1. TIM14 (0x40002000, APBENR2 bit 15, IRQ 19) */
    WORD(0x40021040u) |= (1u << 15);
    WORD(0x40021030u) |= (1u << 15);
    WORD(0x40021030u) &= ~(1u << 15);
    record(0x8000u, WORD(0x4000202Cu));
    WORD(0x40002028u) = 0u;
    WORD(0x4000202Cu) = 39u;
    WORD(0x40002014u) = 1u;
    WORD(0x40002010u) = 0u;
    WORD(0x4000200Cu) = 1u;
    WORD(0xE000E280u) = (1u << 19);
    WORD(0x40002000u) = 1u;
    for (volatile uint32_t i = 0u; i < 200u; i++) {
    }
    WORD(0x40002000u) = 0u;
    record(0x8001u, WORD(0x40002010u) & 1u);
    record(0x8002u, (WORD(0xE000E200u) >> 19) & 1u);
    WORD(0xE000E280u) = (1u << 19);

    /* 2. TIM16 (0x40014400, IRQ 21) & TIM17 (0x40014800, IRQ 22) */
    WORD(0x40021040u) |= (1u << 17) | (1u << 18);
    WORD(0x40021030u) |= (1u << 17) | (1u << 18);
    WORD(0x40021030u) &= ~((1u << 17) | (1u << 18));
    record(0x8010u, WORD(0x4001442Cu));
    record(0x8020u, WORD(0x4001482Cu));
    WORD(0x4001442Cu) = 49u;
    WORD(0x40014414u) = 1u;
    WORD(0x40014410u) = 0u;
    WORD(0x4001440Cu) = 1u;
    WORD(0xE000E280u) = (1u << 21);
    WORD(0x40014400u) = 9u;
    record(0x8011u, wait_bits(0x40014400u, 1u, 0u));
    record(0x8012u, WORD(0x40014410u) & 1u);
    record(0x8013u, (WORD(0xE000E200u) >> 21) & 1u);
    WORD(0xE000E280u) = (1u << 21);
    WORD(0x4001482Cu) = 49u;
    WORD(0x40014814u) = 1u;
    WORD(0x40014810u) = 0u;
    WORD(0x4001480Cu) = 1u;
    WORD(0xE000E280u) = (1u << 22);
    WORD(0x40014800u) = 9u;
    record(0x8021u, wait_bits(0x40014800u, 1u, 0u));
    record(0x8022u, WORD(0x40014810u) & 1u);
    record(0x8023u, (WORD(0xE000E200u) >> 22) & 1u);
    WORD(0xE000E280u) = (1u << 22);

    /* 3. GPIOC (0x50000800, IOPENR bit 2) & GPIOF (0x50001400, IOPENR bit 5) */
    WORD(0x40021034u) |= (1u << 2) | (1u << 5);
    __asm volatile("dsb\nisb" ::: "memory");
    record(0x8100u, WORD(0x50000800u));
    WORD(0x50000814u) = (1u << 14);
    record(0x8101u, WORD(0x50000814u));
    WORD(0x50000818u) = (1u << 30);
    record(0x8102u, WORD(0x50000814u));
    WORD(0x40021034u) &= ~(1u << 2);
    (void)WORD(0x40021034u);
    WORD(0x50000814u) = (1u << 14);
    WORD(0x40021034u) |= (1u << 2);
    (void)WORD(0x40021034u);
    record(0x8103u, WORD(0x50000814u));
    record(0x8110u, WORD(0x50001400u));
    WORD(0x50001414u) = 0x5u;
    record(0x8111u, WORD(0x50001414u));
    WORD(0x50001428u) = 0x4u;
    record(0x8112u, WORD(0x50001414u));
    WORD(0x40021034u) &= ~(1u << 5);
    (void)WORD(0x40021034u);
    WORD(0x50001414u) = 0x4u;
    WORD(0x40021034u) |= (1u << 5);
    (void)WORD(0x40021034u);
    record(0x8113u, WORD(0x50001414u));

    /* 4. SYSCFG (0x40010000, APBENR2 bit 0) & ITLINE19/21/22 */
    WORD(0x40021040u) |= 1u;
    __asm volatile("dsb\nisb" ::: "memory");
    uint32_t cfgr1_orig = WORD(0x40010000u);
    record(0x8200u, cfgr1_orig & ~3u);
    WORD(0x40010000u) = (cfgr1_orig & 3u) | (1u << 16);
    record(0x8201u, WORD(0x40010000u) & ~3u);
    WORD(0x40010000u) = cfgr1_orig;
    record(0x8202u, WORD(0x400100CCu));
    record(0x8203u, WORD(0x400100D4u));
    record(0x8204u, WORD(0x400100D8u));
    WORD(0x40002010u) = 0u;
    WORD(0x40014410u) = 0u;
    WORD(0x40014810u) = 0u;
    record(0x8205u, WORD(0x400100CCu));
    record(0x8206u, WORD(0x400100D4u));
    record(0x8207u, WORD(0x400100D8u));

    /* 5. PWR (0x40007000, APBENR1 bit 28) */
    WORD(0x4002103Cu) |= (1u << 28);
    __asm volatile("dsb\nisb" ::: "memory");
    record(0x8300u, WORD(0x40007000u));
    record(0x8301u, WORD(0x40007008u));
    record(0x8302u, WORD(0x4000700Cu));
    record(0x8303u, WORD(0x40007010u));
    record(0x8304u, WORD(0x40007014u));
    WORD(0x40007020u) = 0x15u;
    WORD(0x40007024u) = 0x2Au;
    record(0x8305u, WORD(0x40007020u));
    record(0x8306u, WORD(0x40007024u));
    WORD(0x40007020u) = 0u;
    WORD(0x40007024u) = 0u;

    /* 6. WWDG (0x40002C00) & IWDG (0x40003000) */
    WORD(0x4002103Cu) |= (1u << 11);
    __asm volatile("dsb\nisb" ::: "memory");
    record(0x8400u, WORD(0x40002C00u));
    record(0x8401u, WORD(0x40002C04u));
    record(0x8402u, WORD(0x40002C08u));
    WORD(0x40002C04u) = 0x2D5u;
    record(0x8403u, WORD(0x40002C04u));
    WORD(0x40002C04u) = 0x3A55u;
    record(0x8404u, WORD(0x40002C04u));
    WORD(0x40002C04u) = 0x7Fu;
    record(0x8410u, WORD(0x40003004u));
    record(0x8411u, WORD(0x40003008u));
    record(0x8412u, WORD(0x4000300Cu));
    record(0x8413u, WORD(0x40003010u));

    /* 7. SPI1 (0x40013000, APBENR2 bit 12) */
    WORD(0x40021040u) |= (1u << 12);
    WORD(0x40021030u) |= (1u << 12);
    WORD(0x40021030u) &= ~(1u << 12);
    record(0x8500u, WORD(0x40013000u));
    record(0x8501u, WORD(0x40013004u));
    record(0x8502u, WORD(0x40013008u));
    record(0x8503u, WORD(0x40013010u));
    WORD(0x40013004u) = (1u << 12) | (7u << 8);
    WORD(0x40013000u) = (1u << 9) | (1u << 8) | (1u << 6) | (1u << 2);
    record(0x8504u, WORD(0x40013000u));
    record(0x8505u, WORD(0x40013004u));
    record(0x8506u, WORD(0x40013008u));
    WORD(0x40013000u) = 0u;

    /* 8. I2C1 (0x40005400, APBENR1 bit 21) */
    WORD(0x4002103Cu) |= (1u << 21);
    WORD(0x4002102Cu) |= (1u << 21);
    WORD(0x4002102Cu) &= ~(1u << 21);
    record(0x8600u, WORD(0x40005400u));
    record(0x8601u, WORD(0x40005418u));
    WORD(0x40005410u) = 0x00303D5Bu;
    WORD(0x40005408u) = 0x8054u;
    WORD(0x4000540Cu) = 0x80A0u;
    record(0x8602u, WORD(0x40005410u));
    record(0x8603u, WORD(0x40005408u));
    record(0x8604u, WORD(0x4000540Cu));
    WORD(0x40005400u) = 1u;
    record(0x8605u, WORD(0x40005418u));
    WORD(0x40005400u) = 0u;

    /* 9. RTC (0x40002800, APBENR1 bit 10, LSI clock) */
    WORD(0x4002103Cu) |= (1u << 10);
    WORD(0x40021060u) |= 1u;
    record(0x8700u, wait_bits(0x40021060u, 2u, 2u));
    WORD(0x4002105Cu) = (1u << 15) | (2u << 8);
    __asm volatile("dsb\nisb" ::: "memory");
    record(0x8701u, WORD(0x4000280Cu));
    WORD(0x4000280Cu) = (1u << 7);
    record(0x8702u, (WORD(0x4000280Cu) >> 6) & 1u);
    WORD(0x40002824u) = 0xCAu;
    WORD(0x40002824u) = 0x53u;
    WORD(0x4000280Cu) = (1u << 7);
    record(0x8703u, wait_bits(0x4000280Cu, 1u << 6, 1u << 6));
    WORD(0x40002818u) = (1u << 5);
    WORD(0x40002810u) = 0x007F00FFu;
    WORD(0x40002800u) = 0x00123456u;
    WORD(0x40002804u) = 0x00263218u;
    WORD(0x40002840u) = 0x00123450u;
    WORD(0x4000280Cu) = 0u;
    for (volatile uint32_t i = 0u; i < 5000u; i++) {
    }
    record(0x8704u, WORD(0x40002800u));
    record(0x8705u, WORD(0x40002804u));
    record(0x8706u, WORD(0x40002810u));
    record(0x8707u, WORD(0x40002840u));
    record(0x8708u, WORD(0x4000280Cu));
    WORD(0x40002824u) = 0xFFu;

    /* 10. DMAMUX1 (0x40020800) */
    WORD(0x40021038u) |= 1u;
    record(0x8800u, WORD(0x40020800u));
    WORD(0x40020800u) = 5u;
    WORD(0x40020804u) = 50u;
    WORD(0x40020808u) = 51u;
    record(0x8801u, WORD(0x40020800u));
    record(0x8802u, WORD(0x40020804u));
    record(0x8803u, WORD(0x40020808u));

    /* 11. FLASH IAP on Page 15 (0x08007800): unlock, erase, 64-bit PG, PROGERR, re-erase, lock */
    record(0x8900u, WORD(0x40022000u) & ~0x10000u);
    record(0x8901u, WORD(0x40022014u));
    WORD(0x40022008u) = 0x45670123u;
    WORD(0x40022008u) = 0xCDEF89ABu;
    record(0x8902u, WORD(0x40022014u));
    WORD(0x40022010u) = 0x0000C3FBu;
    WORD(0x40022014u) = (15u << 3) | (1u << 1) | (1u << 16);
    record(0x8903u, wait_bits(0x40022010u, 1u << 16, 0u));
    WORD(0x40022014u) = 0u;
    record(0x8904u, WORD(0x40022010u));
    record(0x8905u, WORD(0x08007800u));
    record(0x8906u, WORD(0x08007804u));
    WORD(0x40022014u) = (1u << 24) | 1u;
    WORD(0x08007800u) = 0x11223344u;
    WORD(0x08007804u) = 0x55667788u;
    record(0x8907u, wait_bits(0x40022010u, 1u << 16, 0u));
    record(0x8908u, WORD(0x40022010u));
    WORD(0x40022010u) = 1u;
    record(0x8909u, WORD(0x08007800u));
    record(0x890Au, WORD(0x08007804u));
    WORD(0x08007800u) = 0xAABBCCDDu;
    WORD(0x08007804u) = 0xEEFF0011u;
    wait_bits(0x40022010u, 1u << 16, 0u);
    record(0x890Bu, WORD(0x40022010u));
    WORD(0x40022010u) = 0x0000C3FBu;
    WORD(0x40022014u) = (15u << 3) | (1u << 1) | (1u << 16);
    wait_bits(0x40022010u, 1u << 16, 0u);
    WORD(0x40022014u) = (1u << 31);
    record(0x890Cu, WORD(0x40022014u));

    REPORT[1] = 2u;
    for (;;) __asm volatile("nop");
}
