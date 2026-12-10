'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { performance } = require('node:perf_hooks');

const ROOT = path.resolve(__dirname, '..');
const DEFAULT_WASM = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');
const DEFAULT_BASELINE = path.join(ROOT, '.benchmark-baseline.json');

const CORE_M0PLUS = 1;
const CORE_M4 = 3;
const CORE_M85 = 7;

const DEVICE_STM32F401 = 1;
const DEVICE_STM32C0 = 2;
const DEVICE_RA8M1 = 13;

function loadWords(ex, handle, baseOffset, words) {
    for (let i = 0; i < words.length; i++) {
        ex.cortex_emu_load_flash(handle, baseOffset + i * 4, words[i] >>> 0);
    }
}

function createWorkloads(scale = 1) {
    const iters = (n) => Math.max(1000, Math.round(n * scale));
    return [
        {
            id: 'thumb16-alu-m0plus',
            description: 'Cortex-M0+ (STM32C0) Thumb-16 ALU & branch loop',
            minMcyclesPerSec: 10,
            setup(ex) {
                const count = iters(200000);
                const handle = ex.cortex_emu_create();
                ex.cortex_emu_configure(handle, CORE_M0PLUS, 0x08000000, 32768, 0x20000000, 6144, 48000000);
                ex.cortex_emu_set_device(handle, DEVICE_STM32C0);
                ex.cortex_emu_load_flash(handle, 0x00, 0x20001800);
                ex.cortex_emu_load_flash(handle, 0x04, 0x08000041);
                // 0x40: ADDS R0, R0, R1 (1840); EORS R0, R2 (4050)
                // 0x44: ADDS R1, #1     (3101); SUBS R3, #1 (3B01)
                // 0x48: BNE  0x40       (D1FA); B .         (E7FE)
                loadWords(ex, handle, 0x40, [0x40501840, 0x3b013101, 0xe7fed1fa]);
                ex.cortex_emu_reset(handle);
                ex.cortex_emu_set_reg(handle, 0, 1);
                ex.cortex_emu_set_reg(handle, 1, 0);
                ex.cortex_emu_set_reg(handle, 2, 0x1357);
                ex.cortex_emu_set_reg(handle, 3, count);
                return { handle, budget: count * 8 + 1000, expectedStopPc: 0x0800004a };
            },
            verify(ex, state) {
                if (ex.cortex_emu_get_fault_count(state.handle) !== 0) throw new Error('unexpected fault');
                if ((ex.cortex_emu_get_reg(state.handle, 3) >>> 0) !== 0) throw new Error('loop did not complete');
                if ((ex.cortex_emu_get_reg(state.handle, 15) >>> 0) !== state.expectedStopPc) throw new Error('wrong stop PC');
                return ex.cortex_emu_get_reg(state.handle, 0) >>> 0;
            },
        },
        {
            id: 'thumb32-sram-dsp-m4',
            description: 'Cortex-M4 Thumb-32 SRAM load/store + DSP (SMLABB/SADD16)',
            minMcyclesPerSec: 8,
            setup(ex) {
                const count = iters(100000);
                const handle = ex.cortex_emu_create();
                ex.cortex_emu_configure(handle, CORE_M4, 0x08000000, 65536, 0x20000000, 16384, 84000000);
                ex.cortex_emu_load_flash(handle, 0x00, 0x20004000);
                ex.cortex_emu_load_flash(handle, 0x04, 0x08000041);
                // 0x40: STR R0, [R4, #0] (6020); LDR R5, [R4, #0] (6825)
                // 0x44: SMLABB R0, R5, R1, R2 (FB15 2001)
                // 0x48: SADD16 R2, R0, R1     (FA90 F201)
                // 0x4C: SUBS R3, #1 (3B01); BNE 0x40 (D1F7)
                // 0x50: B . (E7FE)
                loadWords(ex, handle, 0x40, [0x68256020, 0x2001fb15, 0xf201fa90, 0xd1f73b01, 0xe7fee7fe]);
                ex.cortex_emu_reset(handle);
                ex.cortex_emu_set_reg(handle, 0, 0x00120034);
                ex.cortex_emu_set_reg(handle, 1, 0x00050007);
                ex.cortex_emu_set_reg(handle, 2, 0);
                ex.cortex_emu_set_reg(handle, 3, count);
                ex.cortex_emu_set_reg(handle, 4, 0x20000100);
                return { handle, budget: count * 12 + 1000, expectedStopPc: 0x08000050 };
            },
            verify(ex, state) {
                if (ex.cortex_emu_get_fault_count(state.handle) !== 0) throw new Error('unexpected fault');
                if ((ex.cortex_emu_get_reg(state.handle, 3) >>> 0) !== 0) throw new Error('loop did not complete');
                if ((ex.cortex_emu_get_reg(state.handle, 15) >>> 0) !== state.expectedStopPc) throw new Error('wrong stop PC');
                return (ex.cortex_emu_get_reg(state.handle, 0) ^ ex.cortex_emu_get_reg(state.handle, 2)) >>> 0;
            },
        },
        {
            id: 'fpu-sp-m4f',
            description: 'Cortex-M4F (STM32F401) SoftFloat FPU (VADD.F32 + VMUL.F32)',
            minMcyclesPerSec: 4,
            setup(ex) {
                const count = iters(50000);
                const handle = ex.cortex_emu_create();
                ex.cortex_emu_configure(handle, CORE_M4, 0x08000000, 262144, 0x20000000, 65536, 84000000);
                ex.cortex_emu_set_device(handle, DEVICE_STM32F401);
                ex.cortex_emu_load_flash(handle, 0x00, 0x20010000);
                ex.cortex_emu_load_flash(handle, 0x04, 0x08000041);
                // 0x40: VMOV S0, R0 (EE00 0A10); VMOV S1, R1 (EE00 1A90); VMOV S2, R2 (EE01 2A10)
                // 0x4C: VADD.F32 S0, S0, S1 (EE30 0A20)
                // 0x50: VMUL.F32 S0, S0, S2 (EE20 0A01)
                // 0x54: SUBS R3, #1 (3B01); BNE 0x4C (D1F9)
                // 0x58: VMOV R0, S0 (EE10 0A10)
                // 0x5C: B . (E7FE)
                loadWords(ex, handle, 0x40, [
                    0x0a10ee00, 0x1a90ee00, 0x2a10ee01,
                    0x0a20ee30, 0x0a01ee20, 0xd1f93b01,
                    0x0a10ee10, 0xe7fee7fe,
                ]);
                ex.cortex_emu_reset(handle);
                ex.cortex_emu_write32(handle, 0xe000ed88, 0x00f00000); // CPACR CP10/CP11 full access
                ex.cortex_emu_set_reg(handle, 0, 0x3f800000); // 1.0f
                ex.cortex_emu_set_reg(handle, 1, 0x3e800000); // 0.25f
                ex.cortex_emu_set_reg(handle, 2, 0x3f7ff972); // ~0.9999f
                ex.cortex_emu_set_reg(handle, 3, count);
                return { handle, budget: count * 10 + 1000, expectedStopPc: 0x0800005c };
            },
            verify(ex, state) {
                if (ex.cortex_emu_get_fault_count(state.handle) !== 0) throw new Error('unexpected fault');
                if ((ex.cortex_emu_get_reg(state.handle, 3) >>> 0) !== 0) throw new Error('loop did not complete');
                if ((ex.cortex_emu_get_reg(state.handle, 15) >>> 0) !== state.expectedStopPc) throw new Error('wrong stop PC');
                const bits = ex.cortex_emu_get_reg(state.handle, 0) >>> 0;
                if (bits === 0x3f800000 || bits === 0) throw new Error('FPU result did not advance');
                return bits;
            },
        },
        {
            id: 'mmio-irq-storm-c0',
            description: 'Cortex-M0+ (STM32C0) GPIO MMIO + SysTick IRQ entry/exit',
            minMcyclesPerSec: 6,
            setup(ex) {
                const count = iters(50000);
                const handle = ex.cortex_emu_create();
                ex.cortex_emu_configure(handle, CORE_M0PLUS, 0x08000000, 32768, 0x20000000, 6144, 48000000);
                ex.cortex_emu_set_device(handle, DEVICE_STM32C0);
                ex.cortex_emu_load_flash(handle, 0x00, 0x20001800);
                ex.cortex_emu_load_flash(handle, 0x04, 0x08000041);
                ex.cortex_emu_load_flash(handle, 0x3c, 0x08000061); // SysTick handler
                // 0x40: STR R1, [R0, #0] (6001); EORS R1, R2 (4051)
                // 0x44: SUBS R3, #1      (3B01); BNE 0x40    (D1FB)
                // 0x48: B .              (E7FE)
                loadWords(ex, handle, 0x40, [0x40516001, 0xd1fb3b01, 0xe7fee7fe]);
                // 0x60: ADDS R4, #1 (3401); BX LR (4770)
                loadWords(ex, handle, 0x60, [0x47703401]);
                ex.cortex_emu_reset(handle);
                ex.cortex_emu_write32(handle, 0x40021034, 1);    // RCC IOPENR GPIOA
                ex.cortex_emu_write32(handle, 0x50000000, 1);    // GPIOA MODER PA0 output
                ex.cortex_emu_write32(handle, 0xe000e014, 199);  // SysTick RELOAD
                ex.cortex_emu_write32(handle, 0xe000e018, 0);    // SysTick VAL
                ex.cortex_emu_write32(handle, 0xe000e010, 7);    // ENABLE | TICKINT | CLKSOURCE
                ex.cortex_emu_set_reg(handle, 0, 0x50000014);    // GPIOA ODR
                ex.cortex_emu_set_reg(handle, 1, 1);
                ex.cortex_emu_set_reg(handle, 2, 1);
                ex.cortex_emu_set_reg(handle, 3, count);
                ex.cortex_emu_set_reg(handle, 4, 0);
                return { handle, budget: count * 16 + 10000, expectedStopPc: 0x08000048 };
            },
            verify(ex, state) {
                if (ex.cortex_emu_get_fault_count(state.handle) !== 0) throw new Error('unexpected fault');
                if ((ex.cortex_emu_get_reg(state.handle, 3) >>> 0) !== 0) throw new Error('loop did not complete');
                const irqs = ex.cortex_emu_get_reg(state.handle, 4) >>> 0;
                if (irqs === 0) throw new Error('SysTick IRQ never fired');
                return irqs;
            },
        },
        {
            id: 'extmem-mpu-m85',
            description: 'Cortex-M85 (RA8M1) extended memory + PMSAv8 MPU active',
            minMcyclesPerSec: 6,
            setup(ex) {
                const count = iters(100000);
                const handle = ex.cortex_emu_create();
                if (ex.cortex_emu_configure_memory(handle, CORE_M85, 0x02000000, 2097152, 0x22000000, 1048576, 20000000) !== 0 ||
                    ex.cortex_emu_set_device(handle, DEVICE_RA8M1) !== 0) {
                    throw new Error('RA8M1 configure failed');
                }
                ex.cortex_emu_load_flash(handle, 0x00, 0x22100000);
                ex.cortex_emu_load_flash(handle, 0x04, 0x02000041);
                // 0x40: STR R0, [R4, #0] (6020); LDR R1, [R4, #0] (6821)
                // 0x44: ADDS R0, R0, R1  (1840); ADDS R0, #1      (3001)
                // 0x48: SUBS R3, #1      (3B01); BNE 0x40         (D1FA)
                // 0x4C: B .              (E7FE)
                loadWords(ex, handle, 0x40, [0x68216020, 0x30011840, 0xd1fa3b01, 0xe7fee7fe]);
                ex.cortex_emu_reset(handle);
                // Enable PMSAv8 MPU with region 0 covering SRAM RW+XN and PRIVDEFENA for flash
                ex.cortex_emu_write32(handle, 0xe000ed98, 0);
                ex.cortex_emu_write32(handle, 0xe000ed9c, 0x22000000 | (1 << 1) | 1); // RW, XN=1
                ex.cortex_emu_write32(handle, 0xe000eda0, 0x220fffe0 | 1);            // RLAR EN=1
                ex.cortex_emu_write32(handle, 0xe000ed94, 5);                         // ENABLE | PRIVDEFENA
                ex.cortex_emu_set_reg(handle, 0, 1);
                ex.cortex_emu_set_reg(handle, 3, count);
                ex.cortex_emu_set_reg(handle, 4, 0x22000100);
                return { handle, budget: count * 10 + 1000, expectedStopPc: 0x0200004c };
            },
            verify(ex, state) {
                if (ex.cortex_emu_get_fault_count(state.handle) !== 0) throw new Error('unexpected fault');
                if ((ex.cortex_emu_get_reg(state.handle, 3) >>> 0) !== 0) throw new Error('loop did not complete');
                if ((ex.cortex_emu_get_reg(state.handle, 15) >>> 0) !== state.expectedStopPc) throw new Error('wrong stop PC');
                return ex.cortex_emu_get_reg(state.handle, 0) >>> 0;
            },
        },
    ];
}

function median(values) {
    const sorted = [...values].sort((a, b) => a - b);
    const mid = Math.floor(sorted.length / 2);
    return sorted.length % 2 === 1 ? sorted[mid] : (sorted[mid - 1] + sorted[mid]) / 2;
}

async function runBenchmarks(options = {}) {
    const wasmPath = options.wasmPath || DEFAULT_WASM;
    const runs = options.runs ?? 5;
    const warmup = options.warmup ?? 1;
    const scale = options.scale ?? 1;

    if (!fs.existsSync(wasmPath)) {
        throw new Error(`WASM binary not found at ${wasmPath}. Run "npm run build" first.`);
    }

    const wasmBytes = fs.readFileSync(wasmPath);
    const { instance } = await WebAssembly.instantiate(wasmBytes, { env: { cortex_emu_custom_v1: () => 0 } });
    const ex = instance.exports;
    const workloads = createWorkloads(scale);
    const results = [];

    for (const workload of workloads) {
        const samplesMs = [];
        let cyclesExecuted = 0;
        let checksum = 0;

        for (let iteration = 0; iteration < warmup + runs; iteration++) {
            ex.initialize();
            const state = workload.setup(ex);
            const t0 = performance.now();
            const executed = ex.cortex_emu_run(state.handle, state.budget) >>> 0;
            const elapsedMs = performance.now() - t0;
            const currentChecksum = workload.verify(ex, state);
            ex.cortex_emu_destroy(state.handle);

            if (iteration === 0) {
                checksum = currentChecksum;
                cyclesExecuted = executed;
            } else if (currentChecksum !== checksum) {
                throw new Error(`Non-deterministic checksum in ${workload.id}: ${currentChecksum} !== ${checksum}`);
            }

            if (iteration >= warmup) {
                samplesMs.push(elapsedMs);
            }
        }

        const medianMs = median(samplesMs);
        const minMs = Math.min(...samplesMs);
        const mcyclesPerSec = medianMs > 0 ? (cyclesExecuted / 1e6) / (medianMs / 1e3) : 0;

        results.push({
            id: workload.id,
            description: workload.description,
            cycles: cyclesExecuted,
            checksum: '0x' + checksum.toString(16).padStart(8, '0'),
            medianMs: Number(medianMs.toFixed(3)),
            minMs: Number(minMs.toFixed(3)),
            mcyclesPerSec: Number(mcyclesPerSec.toFixed(2)),
            minMcyclesPerSec: workload.minMcyclesPerSec,
        });
    }

    return {
        timestamp: new Date().toISOString(),
        nodeVersion: process.version,
        wasmPath: path.relative(ROOT, wasmPath).replace(/\\/g, '/'),
        wasmBytes: wasmBytes.length,
        runs,
        warmup,
        scale,
        results,
    };
}

function compareAgainstBaseline(report, baseline, maxRegressionPct = 20) {
    const failures = [];
    const baselineById = new Map((baseline?.results || []).map(r => [r.id, r]));

    for (const entry of report.results) {
        if (entry.mcyclesPerSec < entry.minMcyclesPerSec) {
            failures.push(
                `${entry.id}: ${entry.mcyclesPerSec} Mcycles/s fell below floor ${entry.minMcyclesPerSec} Mcycles/s`
            );
        }
        const prev = baselineById.get(entry.id);
        if (prev && prev.mcyclesPerSec > 0) {
            const dropPct = ((prev.mcyclesPerSec - entry.mcyclesPerSec) / prev.mcyclesPerSec) * 100;
            if (dropPct > maxRegressionPct) {
                failures.push(
                    `${entry.id}: ${entry.mcyclesPerSec} Mcycles/s regressed by ${dropPct.toFixed(1)}% vs baseline ${prev.mcyclesPerSec} Mcycles/s (max ${maxRegressionPct}%)`
                );
            }
        }
    }
    return failures;
}

function formatTable(report, baseline = null) {
    const baselineById = new Map((baseline?.results || []).map(r => [r.id, r]));
    const lines = [
        `# cortex-emu WASM Runtime Benchmark (${(report.wasmBytes / 1024).toFixed(0)} KB WASM, Node ${report.nodeVersion}, ${report.runs} runs)`,
        '',
        '| Workload | Cycles | Median (ms) | Throughput (Mcycles/s) | Delta vs Baseline | Checksum |',
        '| --- | ---: | ---: | ---: | ---: | --- |',
    ];
    for (const r of report.results) {
        const prev = baselineById.get(r.id);
        let delta = 'n/a';
        if (prev && prev.mcyclesPerSec > 0) {
            const pct = ((r.mcyclesPerSec - prev.mcyclesPerSec) / prev.mcyclesPerSec) * 100;
            delta = `${pct >= 0 ? '+' : ''}${pct.toFixed(1)}%`;
        }
        lines.push(`| ${r.id} | ${r.cycles.toLocaleString('en-US')} | ${r.medianMs.toFixed(2)} | ${r.mcyclesPerSec.toFixed(2)} | ${delta} | \`${r.checksum}\` |`);
    }
    return lines.join('\n') + '\n';
}

function parseArgValue(args, flag, fallback) {
    const idx = args.indexOf(flag);
    return idx >= 0 && idx + 1 < args.length ? args[idx + 1] : fallback;
}

if (require.main === module) {
    (async () => {
        const args = process.argv.slice(2);
        const runs = Number(parseArgValue(args, '--runs', '5'));
        const warmup = Number(parseArgValue(args, '--warmup', '1'));
        const scale = Number(parseArgValue(args, '--scale', '1'));
        const maxRegressionPct = Number(parseArgValue(args, '--max-regression', '25'));
        const baselinePath = path.resolve(parseArgValue(args, '--baseline', DEFAULT_BASELINE));
        const wasmPath = path.resolve(parseArgValue(args, '--wasm', DEFAULT_WASM));

        const report = await runBenchmarks({ wasmPath, runs, warmup, scale });

        let baseline = null;
        if (fs.existsSync(baselinePath) && !args.includes('--save-baseline')) {
            baseline = JSON.parse(fs.readFileSync(baselinePath, 'utf8'));
        }

        if (args.includes('--save-baseline')) {
            fs.writeFileSync(baselinePath, JSON.stringify(report, null, 2) + '\n', 'utf8');
            console.log(`Saved benchmark baseline to ${path.relative(ROOT, baselinePath)}`);
        }

        if (args.includes('--json')) {
            process.stdout.write(JSON.stringify(report, null, 2) + '\n');
        } else {
            process.stdout.write(formatTable(report, baseline));
        }

        if (args.includes('--check')) {
            const failures = compareAgainstBaseline(report, baseline, maxRegressionPct);
            if (failures.length > 0) {
                for (const failure of failures) console.error(`BENCHMARK REGRESSION: ${failure}`);
                process.exit(1);
            }
        }
    })().catch((err) => {
        console.error(err);
        process.exit(1);
    });
}

module.exports = { runBenchmarks, compareAgainstBaseline, formatTable };
