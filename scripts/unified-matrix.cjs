#!/usr/bin/env node
'use strict';

const fs = require('fs');
const path = require('path');
const assert = require('node:assert/strict');
const {summarize} = require('./mcu-matrix.cjs');

const ROOT = path.resolve(__dirname, '..');
const COV = path.join(ROOT, 'coverage');
const OUT = path.join(COV, 'unified-support-matrix.json');
const README = path.join(ROOT, 'README.md');
const REPORT = path.join(COV, 'offline-test-report.md');
const cortexOfflineScopes = {
    stm32c011: 'RTC, GPIO, power, SPI, USART and bus timing cases',
    stm32f103c8: 'SRAM fetch and exception timing, Flash prefetch snapshot, timer output and APB timing, ADC, GPIO, RTC and backup registers',
    stm32f401rc: 'SYSCFG and EXTI cases',
    mm32f0010: 'Device-specific native peripheral and timing cases',
    rp2350a: 'Dual-core startup, flash fetch, watchdog, PIO/DMA and timer alarm cases',
    stm32h743vit6: 'Clock and power readiness, GPIO readback and IRQ dispatch',
    stm32h723vgt6: 'IRQ dispatch',
    stm32wb55cg: 'Clock readiness',
    air105: 'Clock divisors, GPIO, UART status and IRQ dispatch',
    stm32n657x0: 'CPUID, clock and power readiness, GPIO readback and IRQ dispatch',
    ra8m1: 'CPUID, protected clocks, ICU, GPIO, SCI status and IRQ dispatch',
    nrf52840: 'FICR/UICR, CLOCK, GPIO P0/P1, TIMER0-4, RTC0-2, GPIOTE/PPI, ECB AES-128, SAADC, PWM0-3, UARTE0-1, SPIM0-3, NVMC and RADIO',
    w600: 'CLK/RST 40/80 MHz, PMU/RTC, DMA Ch0-7, QSPI Flash, Crypto (AES-128/SHA-1/MD5/CRC-32/RNG), GPIOA/GPIOB, TIMER0-5, WDG, UART0-2, LSPI, I2C, PWM, SD_ADC and 2.4 GHz 802.11 b/g/n Wi-Fi MAC/BBP/RF',
};

const cortexWasmTests = {
    stm32c011: deviceCases('scripts/test.js', 'Clock, flash, ADC and DMA register behavior'),
    stm32f103c8: deviceCases('tests/regression.test.cjs', 'SRAM and Flash ELF execution, Flash and DMA timing, timer and NVIC avalanche replay, and SPI1/SPI2 plus USART1/2 traffic, SPI2 master DMA, ADC2 regular and dual conversion, Flash programming and erase, CAN1 internal loopback and watchdog resets'),
    stm32f401rc: deviceCases('tests/regression.test.cjs', 'HSI SRAM, branch and IRQ timing, precise fault, FPU, DMA and UART polling, CRC, SPI and timer modes'),
    mm32f0010: deviceCases('scripts/test.js', 'Clock and IRQ behavior, TIM14 and instruction trace parity'),
    rp2350a: deviceCases('tests/rp2350-peripherals.test.cjs', 'Dual-core Cortex-M33 silicon replay, PMSAv8 MPU, FPU/DSP, SIO FIFO/Doorbell/Spinlock/Interpolator, DMA, PIO, SHA256, TRNG, PWM, UART, SPI, I2C, ADC and HSTX'),
    nrf52840: deviceCases('tests/nrf52840.test.cjs', 'Cortex-M4F 1 MiB Flash / 256 KiB SRAM, FICR/UICR, CLOCK, GPIO P0/P1, GPIOTE+PPI, TIMER0-4, RTC0-2, ECB NIST AES-128, SAADC EasyDMA, PWM0-3, UARTE0-1, SPIM0-3, NVMC Flash erase/write and BLE RADIO'),
    w600: deviceCases('tests/w600.test.cjs', 'Cortex-M3 r2p1 1 MiB QSPI Flash / 288 KiB SRAM, CLK 40/80 MHz, PMU/RTC, DMA, QSPI Flash, Hardware Crypto, RSA Montgomery commands and IRQ 38 (functional only), GPIOA/GPIOB, TIMER0-5, WDG, UART0-2, LSPI, I2C, PWM, SD_ADC, 2.4 GHz 802.11 Wi-Fi MAC/BBP/RF and calibrated WCET/RTA timing'),
};
const testBackends = {'native-c': 'Native C', wasm: 'WASM'};

function deviceCases(suite, scope) {
    return {suite, scope, label: 'Device cases'};
}

function coreCases(suite, scope) {
    return {suite, scope, label: 'Core cases'};
}

function readJson(file) {
    return JSON.parse(fs.readFileSync(path.join(COV, file), 'utf8'));
}

function deviceInventories(device) {
    const peripherals = device.peripherals.filter(entry => entry.status !== 'absent')
        .map(entry => ({status: entry.status === 'virtual_interface_not_rf' ? 'partial' : entry.status}));
    return {
        peripheralInventory: summarize(peripherals),
        alternateFunctionInventory: device.alternateFunctions && summarize(device.alternateFunctions),
    };
}

function buildUnifiedMatrix() {
    const cortexMcu = readJson('mcu-matrix.json');
    const cortexInsns = readJson('instructions.json');
    const riscvInsns = readJson('riscv-instructions.json');
    const xtensaInsns = readJson('xtensa-instructions.json');
    const ch32v003 = readJson('ch32v003-matrix.json');
    const ch32v208 = readJson('ch32v208-matrix.json');
    const ch32v307 = readJson('ch32v307-matrix.json');
    const esp32c3 = readJson('esp32c3-matrix.json');
    const esp8266 = readJson('esp8266-matrix.json');
    const esp32 = readJson('esp32-matrix.json');
    const n76e003 = readJson('n76e003-matrix.json');
    const bl2028n = readJson('bl2028n.json');
    const cortexCalibration = new Set(['stm32c011', 'stm32f103c8', 'mm32f0010', 'rp2350a']);

    const riscvExtensionList = Object.values(riscvInsns.extensions || {});
    const riscvInstructionCount = riscvExtensionList.reduce(
        (sum, ext) => sum + (Array.isArray(ext && ext.instructions) ? ext.instructions.length : 0),
        0
    );

    function riscvCpu(model) {
        const profile = riscvInsns.processorModels[model];
        return {unit: 'configured extensions', ready: profile.enabledExtensions.length};
    }

    function xtensaCpu(variant) {
        const applicable = xtensaInsns.instructionGroups.filter(group => group[variant] !== 'unsupported_traps');
        return {unit: 'instruction groups', ...summarize(applicable.map(group => ({status: group[variant]})))};
    }

    return {
        schemaVersion: 1,
        generatedBy: 'scripts/unified-matrix.cjs',
        architectures: [
            {
                id: 'armv5te',
                offlineSuite: 'tests/test_armv5.c',
                backend: 'src/backend_armv5.c',
                instructionInventory: 'coverage/bl2028n.json',
                implementation: 'partial',
                independentConformance: 'Synthetic ARM and Thumb cases and a single OEM MOV comparison',
                timingCalibration: 'BL2028N instruction RAM loops with fixed, sequential and paired data loads',
            },
            {
                id: 'cortex-m',
                offlineSuite: 'tests/test_basic.c',
                backend: 'src/backend_cortex_m.c',
                instructionInventory: 'coverage/instructions.json',
                instructionEntries: Array.isArray(cortexInsns.entries) ? cortexInsns.entries.length : 0,
                implementation: 'implemented',
                independentConformance: 'compiler-differential-arm-none-eabi-gcc (qemu-system-arm not provisioned locally)',
                timingCalibration: 'Scope-specific silicon calibration for STM32C011, STM32F103, STM32F401, MM32F0010 and RP2350A',
                nativeAndWasmParity: 'verified',
            },
            {
                id: 'riscv32',
                offlineSuite: 'tests/test_riscv.c',
                backend: 'src/backend_riscv.c',
                instructionInventory: 'coverage/riscv-instructions.json',
                instructionEntries: riscvInstructionCount,
                extensionGroups: riscvExtensionList.length,
                implementation: 'implemented',
                independentConformance: 'compiler-differential-clang-rv32-vs-x86_64-gcc (sail/spike/qemu-system-riscv32 not provisioned locally)',
                timingCalibration: 'RP2350A Hazard3 dual-core silicon calibration and CH32V003 selected 32-bit branch/load windows',
                nativeAndWasmParity: 'verified',
            },
            {
                id: 'xtensa',
                offlineSuite: 'tests/test_xtensa.c',
                backend: 'src/backend_xtensa.c',
                instructionInventory: 'coverage/xtensa-instructions.json',
                instructionGroups: Array.isArray(xtensaInsns.instructionGroups) ? xtensaInsns.instructionGroups.length : 0,
                implementation: 'implemented',
                independentConformance: 'unit-verified (xtensa-lx106-elf-gcc, xtensa-esp32-elf-gcc, qemu-system-xtensa not provisioned locally)',
                timingCalibration: 'datasheet-estimated',
                nativeAndWasmParity: 'verified',
            },
            {
                id: 'mcs51',
                offlineSuite: 'tests/test_mcs51.c',
                backend: 'src/backend_mcs51.c',
                instructionInventory: 'coverage/n76e003-matrix.json',
                instructionEntries: n76e003.opcodeEncodings,
                implementation: 'implemented',
                independentConformance: 'N76E003 single-step comparison and opcode timing measurements',
                timingCalibration: 'N76E003 instruction and Timer 0–3 silicon measurements',
                nativeAndWasmParity: 'tested-in-scope',
            },
        ],
        devices: [
            ...cortexMcu.mcus.map((m) => ({
                id: m.id,
                name: m.name,
                architecture: 'cortex-m',
                core: m.core || m.coreEnum,
                cpuInventory: summarize(m.cpuFeatures),
                offlineTests: {
                    'native-c': cortexOfflineScopes[m.id] ?
                        deviceCases('tests/test_basic.c', cortexOfflineScopes[m.id]) :
                        {suite: 'tests/test_basic.c', scope: 'Profile selection and inventory checks', label: 'Profile checks'},
                    wasm: cortexWasmTests[m.id],
                },
                ...deviceInventories(m),
                inventory: 'coverage/mcu-matrix.json',
                peripheralStatus: m.status || 'unimplemented',
                ...(m.siliconQualification ? { siliconQualification: m.siliconQualification } : {}),
                siliconEvidence: m.id === 'stm32f103c8' ? 'docs/stm32f103-timing.md' :
                    m.id === 'stm32f401rc' ? 'docs/stm32f401-timing.md' :
                    m.id === 'nrf52840' ? 'docs/nrf52840-timing.md' :
                    m.id === 'w600' ? 'docs/w600-timing.md' : cortexCalibration.has(m.id)
                    ? 'README.md#recorded-cortex-m-calibration' : undefined,
                timingCalibration: ['stm32f401rc', 'nrf52840', 'w600'].includes(m.id) ? 'partial-silicon-calibration' :
                    cortexCalibration.has(m.id) ? 'silicon-calibrated-recorded' : 'datasheet-estimated',
                sdkCompatibility: 'standalone-c-arm-none-eabi-gcc-verified',
            })),
            {
                id: 'bl2028n',
                name: 'Beken BL2028N',
                architecture: 'armv5te',
                core: 'ARM968E-S (family reference)',
                inventory: 'coverage/bl2028n.json',
                cpuInventory: {unit: 'capability groups', ...summarize(bl2028n.capabilities.cpuFeatures)},
                ...deviceInventories(bl2028n.capabilities),
                capabilityChecks: [...bl2028n.capabilities.cpuFeatures, ...bl2028n.capabilities.peripherals],
                comparisons: bl2028n.capabilities.comparisons,
                peripheralStatus: 'partial',
                siliconEvidence: 'coverage/bl2028n-timing.json',
                timingCalibration: 'partial-silicon-calibration',
                offlineTests: {
                    'native-c': deviceCases('tests/test_armv5.c', 'ARM/Thumb execution, 174 downloader reads, 360 GPIO mode checks, 18 isolated DMA transfers, concurrent DMA, UART mux gates, timer capture, watchdog retention, serial registers and radio controls'),
                    wasm: deviceCases('tests/armv5.test.cjs', 'Seeded integer multiply and timer stalls, GPIO, UART, physical flash mapping, random input, calibrated timer replay and conditional WCET/RTA with unresolved timer bounds'),
                },
            },
            {
                id: 'n76e003',
                name: 'N76E003AT20',
                architecture: 'mcs51',
                core: '8051 (1T)',
                cpuInventory: {unit: 'opcode encodings', ready: n76e003.opcodeEncodings},
                ...deviceInventories(n76e003),
                offlineTests: {
                    'native-c': deviceCases('tests/test_mcs51.c', 'Opcode metadata, CPU and register behavior, GPIO, Timer 0–3, IC6 capture, PWM pairing and brake, internal clocks, APROM programming, ADC, SPI, I²C master, asynchronous UART, wake-up timer, watchdog, brown-out comparator and interrupt delivery'),
                    wasm: deviceCases('tests/wcet.test.cjs', 'Native opcode metadata, timer interrupt WCET, annotated response-time analysis and clock or APROM invalidation'),
                },
                inventory: 'coverage/n76e003-matrix.json',
                peripheralStatus: 'partial',
                siliconEvidence: 'coverage/n76e003-peripheral-evidence.md',
                timingCalibration: 'partial-silicon-calibration',
            },
            {
                id: 'rp2350-rv',
                name: 'RP2350 (Hazard3)',
                cpuInventory: riscvCpu('hazard3'),
                // Hazard3 harts share the RP2350A peripheral bus, pads and AF routing.
                ...deviceInventories(cortexMcu.mcus.find(m => m.id === 'rp2350a')),
                peripheralInventorySource: 'coverage/mcu-matrix.json#rp2350a',
                offlineTests: {
                    'native-c': coreCases('tests/test_riscv.c', 'Hazard3 instruction execution, atomics and interrupt handling'),
                    wasm: deviceCases('tests/riscv-rp2350.test.cjs', 'Hazard3 execution, ELF/UF2 boot, peripherals and dual-core synchronization'),
                },
                siliconQualification: riscvInsns.processorModels.hazard3.siliconQualification,
                architecture: 'riscv32',
                core: 'Hazard3',
                coreDetails: 'Hazard3 RV32IMAC + Zba/Zbb/Zbs/Zbkb/Zcb/Zcmp/Xh3bextm (dual-core)',
                inventory: 'coverage/riscv-instructions.json',
                peripheralStatus: 'implemented',
                siliconEvidence: 'tests/hardware/rp2350-rv-timing-qualification.json',
                timingCalibration: 'silicon-calibrated-recorded',
                sdkCompatibility: 'standalone-c-clang-rv32-verified (ELF+UF2)',
            },
            {
                id: ch32v003.id,
                name: ch32v003.name,
                cpuInventory: riscvCpu(ch32v003.processorModel),
                offlineTests: {
                    'native-c': deviceCases('tests/test_riscv.c', 'RV32E registers, CHIPID, flash aliasing, Xwchc and missing boot ROM behavior'),
                    wasm: deviceCases(ch32v003.benchQualification.offlineSuite, 'QingKe V2A ISA, PFIC, SysTick loop timing, flash aliasing, snapshots, and seeded timer AF, ADC timing and serial cases'),
                },
                architecture: ch32v003.architecture,
                core: 'QingKe V2A',
                coreDetails: 'QingKe V2A (RV32EC + Xwchc)',
                inventory: 'coverage/ch32v003-matrix.json',
                peripheralStatus: 'implemented',
                ...deviceInventories(ch32v003),
                timingCalibration: ch32v003.timingCalibration,
                siliconQualification: ch32v003.siliconQualification,
                benchQualification: ch32v003.benchQualification,
                sdkCompatibility: 'standalone-c-clang-rv32ec-xwchc-verified',
            },
            {
                id: ch32v307.id,
                name: ch32v307.name,
                cpuInventory: riscvCpu(ch32v307.processorModel),
                offlineTests: {
                    'native-c': deviceCases('tests/test_riscv.c', 'Register file, CHIPID, illegal instruction handling and unmapped access faults'),
                    wasm: deviceCases('tests/ch32v307.test.cjs', 'QingKe V4F execution and device peripheral cases'),
                },
                ...deviceInventories(ch32v307),
                siliconQualification: ch32v307.siliconQualification,
                architecture: 'riscv32',
                core: 'QingKe V4F',
                coreDetails: ch32v307.core || 'QingKe V4F (RV32IMACF + Xwchc)',
                inventory: 'coverage/ch32v307-matrix.json',
                peripheralStatus: 'implemented-with-partial-hs-bus',
                timingCalibration: 'datasheet-estimated',
                sdkCompatibility: 'standalone-c-clang-rv32imacf-xwchc-verified',
            },
            {
                id: ch32v208.id,
                name: ch32v208.name,
                cpuInventory: riscvCpu(ch32v208.processorModel),
                offlineTests: {
                    'native-c': deviceCases('tests/test_riscv.c', 'QingKe V4C RV32IMAC register file and instruction cases'),
                    wasm: deviceCases('tests/ch32v208.test.cjs', 'QingKe V4C execution, CH579 ETH/USBD peripherals, and WCET/RTA cases'),
                },
                ...deviceInventories(ch32v208),
                siliconQualification: ch32v208.siliconQualification,
                architecture: 'riscv32',
                core: 'QingKe V4C',
                coreDetails: ch32v208.core || 'QingKe V4C (RV32IMAC + Xwchc)',
                inventory: 'coverage/ch32v208-matrix.json',
                peripheralStatus: 'partial',
                timingCalibration: ch32v208.timingCalibration,
                sdkCompatibility: 'standalone-c-clang-rv32imac-xwchc-verified',
            },
            {
                id: esp32c3.id,
                name: esp32c3.name,
                cpuInventory: riscvCpu(esp32c3.processorModel),
                offlineTests: {
                    'native-c': deviceCases('tests/test_riscv.c', 'IRAM and DRAM aliasing, missing ROM and unmapped access faults'),
                    wasm: deviceCases('tests/esp32c3.test.cjs', 'RISC-V execution, peripheral state and image loading'),
                },
                ...deviceInventories(esp32c3),
                siliconQualification: esp32c3.siliconQualification,
                architecture: 'riscv32',
                core: 'RV32IMC',
                coreDetails: esp32c3.core || 'ESP32-C3 (RV32IMC + Zicsr + Zifencei + PMP + INTC)',
                inventory: 'coverage/esp32c3-matrix.json',
                peripheralStatus: 'implemented-rsa-aes-sha-hmac-ds-unimplemented',
                timingCalibration: 'datasheet-estimated',
                sdkCompatibility: 'standalone-c-clang-rv32imc-verified (ELF+ESP-0xE9)',
            },
            {
                id: esp8266.mcu,
                name: esp8266.family,
                cpuInventory: xtensaCpu('lx106'),
                offlineTests: {
                    'native-c': coreCases('tests/test_xtensa.c', 'LX106 instruction density, feature gating and region protection'),
                    wasm: deviceCases('tests/esp8266.test.cjs', 'LX106 execution, ROM boot and virtual peripheral cases'),
                },
                siliconEvidence: 'docs/esp8266-iq-estimator.md#silicon-evidence',
                ...deviceInventories(esp8266),
                architecture: 'xtensa',
                core: 'LX106',
                coreDetails: esp8266.core,
                inventory: 'coverage/esp8266-matrix.json',
                peripheralStatus: 'implemented-with-virtual-wifi-no-rf',
                timingCalibration: 'datasheet-estimated',
                sdkCompatibility: 'blocked-external-xtensa-lx106-elf-gcc-unavailable',
            },
            {
                id: esp32.mcu,
                name: esp32.family,
                cpuInventory: xtensaCpu('lx6'),
                offlineTests: {
                    'native-c': coreCases('tests/test_xtensa.c', 'LX6 register windows, loops, floating point and atomic operations'),
                    wasm: deviceCases('tests/esp32.test.cjs', 'LX6 execution, boot, peripheral and multicore cases'),
                },
                ...deviceInventories(esp32),
                architecture: 'xtensa',
                core: 'LX6',
                coreDetails: esp32.core,
                inventory: 'coverage/esp32-matrix.json',
                peripheralStatus: 'implemented-rsa-aes-sha-ledc-mcpwm-rmt-pcnt-i2c-virtual-wifi',
                timingCalibration: 'datasheet-estimated',
                sdkCompatibility: 'blocked-external-xtensa-esp32-elf-gcc-unavailable',
            },
        ],
        externalBlockers: [
            'qemu-system-arm, qemu-system-riscv32, qemu-system-xtensa, spike, and sail_riscv_sim are not installed in this environment',
            'xtensa-lx106-elf-gcc and xtensa-esp32-elf-gcc toolchains are not installed in this environment',
            'Upstream vendor SDK repositories (STM32Cube, Pico SDK, WCH EVT, ch32fun, ESP-IDF, ESP8266 RTOS SDK, FreeRTOS, Zephyr) are not checked out locally',
            'CH32V003 has a recorded silicon comparison. Broader RISC-V and Xtensa silicon timing calibration remains open.',
        ],
    };
}

function replaceReadmeBlock(readme, readmeStart, readmeEnd, body) {
    const start = readme.indexOf(readmeStart);
    const end = readme.indexOf(readmeEnd);
    assert(start >= 0 && end > start && start === readme.lastIndexOf(readmeStart) &&
        end === readme.lastIndexOf(readmeEnd), 'Expected one ordered support marker pair');
    const block = '\n\n' + body + '\n\n';
    const newline = readme.includes('\r\n') ? '\r\n' : '\n';
    return readme.slice(0, start + readmeStart.length) + block.replaceAll('\n', newline) + readme.slice(end);
}

function offlineTestLink(device, backend, linkBase = '', label) {
    const coverage = device.offlineTests?.[backend];
    return coverage ? `[${label ?? coverage.label}](${linkBase}coverage/offline-test-report.md#${device.id}-${backend})` : '—';
}

function renderDeviceCoverage(matrix, linkBase = '') {
    assert.equal(matrix.schemaVersion, 1);
    assert.equal(new Set(matrix.devices.map(device => device.id)).size, matrix.devices.length, 'Duplicate device in unified inventory');
    const architectures = new Map(matrix.architectures.map(architecture => [architecture.id, architecture]));
    const fraction = inventory => inventory ? `${inventory.ready}/${inventory.total}` : '—';
    const lines = [
        'Fractions count applicable inventory entries marked `implemented` or `verified`. Peripheral gaps count partial or unimplemented entries, including virtual interfaces with limited coverage. RISC-V CPU features count configured extensions. Xtensa CPU features count applicable instruction groups. ARMv5TE counts capability groups and package signal routes, including virtual UART links.',
        '',
        '**Native C** and **WASM** link to offline scope. **Core cases** exercise the processor model. **Profile checks** exercise device selection and inventory. **Device cases** exercise target behavior. **Silicon agreement** links to physical observations. A dash marks an unlisted inventory or evidence link.',
        '',
        '| Target | Architecture | Core | CPU features | Peripherals | AF routes | Peripheral gaps | Native C | WASM | Silicon agreement | Model timing |',
        '| --- | --- | --- | ---: | ---: | ---: | ---: | --- | --- | --- | --- |',
    ];
    for (const device of matrix.devices) {
        const architecture = architectures.get(device.architecture);
        const {cpuInventory: cpu, peripheralInventory: peripheral, benchQualification: bench} = device;
        const cpuCount = cpu?.total === undefined ? cpu?.ready : fraction(cpu);
        const cpuCell = cpu?.unit ?
            `[${cpuCount} ${cpu.unit}](${linkBase}${architecture.instructionInventory})` : fraction(cpu);
        const core = device.core.replace(/^CORTEX_EMU_CORE_/, '').replace('PLUS', '+');
        const gaps = peripheral ? peripheral.partial + peripheral.unimplemented : '—';
        const checks = device.capabilityChecks;
        const nativeLabel = checks && `${checks.filter(entry => entry.native).length}/${checks.length} groups`;
        const offline = Object.keys(testBackends).map(backend =>
            offlineTestLink(device, backend, linkBase, backend === 'native-c' ? nativeLabel : undefined));
        const observations = checks ? ` · [${checks.filter(entry => entry.silicon).length} groups](#${device.id}-checks)` : '';
        const silicon = bench ? `[Partial comparison](${bench.report})`
            : device.siliconEvidence ? `[Recorded cases](${linkBase}${device.siliconEvidence})${observations}` : '—';
        const name = device.name.replaceAll('|', '&#124;');
        const peripheralCell = ['n76e003', 'bl2028n'].includes(device.id)
            ? `${fraction(peripheral)} · ${peripheral.partial} partial` : fraction(peripheral);
        lines.push(`| [${name}](${linkBase}${device.inventory}) | ${device.architecture} | ${core} | ` +
            `${cpuCell} | ${peripheralCell} | ${fraction(device.alternateFunctionInventory)} | ${gaps} | ${offline.join(' | ')} | ${silicon} | ${device.timingCalibration} |`);
    }
    for (const device of matrix.devices.filter(entry => entry.capabilityChecks)) {
        lines.push('', `<a id="${device.id}-checks"></a>`, '<details>', `<summary>${device.name} capability checks</summary>`, '',
            'Each group counts once when at least one case is recorded. The native cases exercise the model. Silicon observations apply only to the listed behavior at the recorded revision. Campaigns overlap.', '',
            ...device.comparisons.map(c => `- ${c.scope} matched ${c.matched}/${c.total} checks at \`${c.revision}\`.`),
            '', '| Capability | Model | Native case | Silicon observation |', '| --- | --- | --- | --- |');
        for (const entry of device.capabilityChecks) {
            lines.push(`| ${entry.id} | ${entry.status} | ${entry.native ? '\`' + entry.native + '\`' : '—'} | ${entry.silicon ?? '—'} |`);
        }
        lines.push('', '</details>');
    }
    return lines.join('\n');
}

function updateReadmeMatrix(readme, matrix) {
    const lines = [
        '[Unified support matrix](coverage/unified-support-matrix.json) · ' +
            `${matrix.architectures.length} architectures and ${matrix.devices.length} device profiles`,
        '',
        renderDeviceCoverage(matrix),
    ];
    for (const device of matrix.devices.filter(device => device.benchQualification)) {
        const bench = device.benchQualification;
        lines.push('', `**${device.name} silicon comparison.** ${bench.siliconAgreement}. ${bench.timingEvidence} [Report](${bench.report})${bench.timingReport ? ` [Timing](${bench.timingReport})` : ''}`);
    }
    lines.push('', 'Regenerate with `node scripts/unified-matrix.cjs --generate`.');
    return replaceReadmeBlock(readme, '<!-- unified-support:start -->', '<!-- unified-support:end -->', lines.join('\n'));
}

function renderOfflineReport(matrix) {
    const source = file => {
        assert(/^(tests|scripts)\//.test(file) && fs.existsSync(path.join(ROOT, file)), `Missing offline suite: ${file}`);
        return `[${path.basename(file)}](../${file})`;
    };
    const lines = [
        '# Offline test coverage',
        '',
        'Generated by `node scripts/unified-matrix.cjs --generate` from the device and architecture inventories.',
        'Native C executes the compiled emulator on the host. WASM exercises its WebAssembly build. Entries identify suite scope. Silicon qualification appears separately in the support matrix.',
        '',
        'Build and run native tests with `cmake -S . -B build && cmake --build build && ctest --test-dir build --output-on-failure`.',
        'Run the WASM suite with `npm test` from the Cortex-emu root. Compiler-dependent cases require the compiler named in their suite.',
    ];
    for (const architecture of matrix.architectures) {
        lines.push('', `## ${architecture.id}`, '', `Core suite: ${source(architecture.offlineSuite)}.`);
        for (const device of matrix.devices.filter(device => device.architecture === architecture.id)) {
            lines.push('', `<a id="${device.id}"></a>`, `### ${device.name}`);
            if (device.coreDetails) lines.push('', device.coreDetails);
            for (const [backend, name] of Object.entries(testBackends)) {
                const coverage = device.offlineTests?.[backend];
                lines.push('', `<a id="${device.id}-${backend}"></a>`,
                    `**${name}.** ${coverage ? `${coverage.scope}. ${source(coverage.suite)}` : 'Device coverage unrecorded.'}`);
            }
        }
    }
    return lines.join('\n') + '\n';
}

if (require.main === module) {
    const matrix = buildUnifiedMatrix();
    const serialized = JSON.stringify(matrix, null, 2) + '\n';
    const readme = fs.readFileSync(README, 'utf8');
    const next = updateReadmeMatrix(readme, matrix);
    const report = renderOfflineReport(matrix);
    if (process.argv.includes('--check')) {
        const stale = (file, expected) => !fs.existsSync(file) || fs.readFileSync(file, 'utf8').replaceAll('\r\n', '\n') !== expected;
        if (stale(OUT, serialized) || stale(REPORT, report) || next !== readme) {
            console.error('Unified matrix, README, or offline report is out of date. Run node scripts/unified-matrix.cjs --generate.');
            process.exit(1);
        }
        console.log(`OK unified-support-matrix.json and README (${matrix.architectures.length} architectures, ${matrix.devices.length} devices)`);
    } else {
        fs.writeFileSync(OUT, serialized, 'utf8');
        if (next !== readme) fs.writeFileSync(README, next, 'utf8');
        fs.writeFileSync(REPORT, report, 'utf8');
        console.log(`Generated ${path.relative(ROOT, OUT)} and README (${matrix.architectures.length} architectures, ${matrix.devices.length} devices)`);
    }
}

module.exports = {buildUnifiedMatrix, renderDeviceCoverage, offlineTestLink, renderOfflineReport, updateReadmeMatrix};
