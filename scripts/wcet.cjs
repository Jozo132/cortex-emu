'use strict';

const fs = require('node:fs');
const path = require('node:path');

const ROOT = path.resolve(__dirname, '..');
const DEFAULT_WASM = path.join(ROOT, 'wasm', 'dist', 'cortex_emu.wasm');
const MATRIX_PATH = path.join(ROOT, 'coverage', 'mcu-matrix.json');

const CORE_ENUM = {
    CORTEX_EMU_CORE_M0: 0,
    CORTEX_EMU_CORE_M0PLUS: 1,
    CORTEX_EMU_CORE_M3: 2,
    CORTEX_EMU_CORE_M4: 3,
    CORTEX_EMU_CORE_M33: 4,
    CORTEX_EMU_CORE_M7: 5,
    CORTEX_EMU_CORE_M55: 6,
    CORTEX_EMU_CORE_M85: 7,
};

const DEVICE_ENUM = {
    CORTEX_EMU_DEVICE_GENERIC: 0,
    CORTEX_EMU_DEVICE_STM32F401: 1,
    CORTEX_EMU_DEVICE_STM32C0: 2,
    CORTEX_EMU_DEVICE_MM32F0010: 3,
    CORTEX_EMU_DEVICE_STM32F103: 4,
    CORTEX_EMU_DEVICE_CUSTOM: 5,
    CORTEX_EMU_DEVICE_RP2350: 6,
    CORTEX_EMU_DEVICE_STM32H743: 7,
    CORTEX_EMU_DEVICE_STM32H723: 8,
    CORTEX_EMU_DEVICE_STM32G431: 9,
    CORTEX_EMU_DEVICE_STM32WB55: 10,
    CORTEX_EMU_DEVICE_AIR105: 11,
    CORTEX_EMU_DEVICE_STM32N657: 12,
    CORTEX_EMU_DEVICE_RA8M1: 13,
};

function parseElf32(buffer) {
    if (buffer.length < 52 || buffer.readUInt32LE(0) !== 0x464c457f || buffer[4] !== 1 || buffer[5] !== 1) {
        return null;
    }
    const phoff = buffer.readUInt32LE(28);
    const shoff = buffer.readUInt32LE(32);
    const phentsize = buffer.readUInt16LE(42);
    const phnum = buffer.readUInt16LE(44);
    const shentsize = buffer.readUInt16LE(46);
    const shnum = buffer.readUInt16LE(48);

    const segments = [];
    for (let i = 0; i < phnum; i++) {
        const off = phoff + i * phentsize;
        if (off + 32 > buffer.length) break;
        const type = buffer.readUInt32LE(off);
        if (type !== 1) continue; // PT_LOAD
        const fileOff = buffer.readUInt32LE(off + 4);
        const vaddr = buffer.readUInt32LE(off + 8);
        const paddr = buffer.readUInt32LE(off + 12);
        const filesz = buffer.readUInt32LE(off + 16);
        if (filesz === 0 || fileOff + filesz > buffer.length) continue;
        segments.push({ addr: paddr || vaddr, data: buffer.subarray(fileOff, fileOff + filesz) });
    }

    const sections = [];
    for (let i = 0; i < shnum; i++) {
        const off = shoff + i * shentsize;
        if (off + 40 > buffer.length) break;
        sections.push({
            type: buffer.readUInt32LE(off + 4),
            offset: buffer.readUInt32LE(off + 16),
            size: buffer.readUInt32LE(off + 20),
            link: buffer.readUInt32LE(off + 24),
            entsize: buffer.readUInt32LE(off + 36),
        });
    }

    const symbols = [];
    for (const sec of sections) {
        if (sec.type !== 2 || !sec.entsize) continue; // SHT_SYMTAB
        const strSec = sections[sec.link];
        if (!strSec || strSec.offset + strSec.size > buffer.length) continue;
        const strTab = buffer.subarray(strSec.offset, strSec.offset + strSec.size);
        for (let pos = sec.offset; pos + 16 <= sec.offset + sec.size && pos + 16 <= buffer.length; pos += sec.entsize) {
            const nameOff = buffer.readUInt32LE(pos);
            const value = buffer.readUInt32LE(pos + 4);
            const size = buffer.readUInt32LE(pos + 8);
            const info = buffer[pos + 12];
            if ((info & 0x0f) !== 2 || value === 0) continue; // STT_FUNC
            let end = nameOff;
            while (end < strTab.length && strTab[end] !== 0) end++;
            const name = strTab.subarray(nameOff, end).toString('utf8');
            if (name) symbols.push({ name, addr: (value & ~1) >>> 0, size });
        }
    }
    symbols.sort((a, b) => a.addr - b.addr);
    return { segments, symbols };
}

function resolveSymbol(symbols, addr) {
    let best = null;
    for (const sym of symbols) {
        if (sym.addr === addr) return sym.name;
        if (sym.addr <= addr && sym.size > 0 && addr < sym.addr + sym.size) best = sym;
    }
    if (best) return `${best.name}+0x${(addr - best.addr).toString(16)}`;
    return `sub_0x${addr.toString(16)}`;
}

function discoverVectors(ex, handle, flashBase, flashSize, sramBase, sramSize, irqCount) {
    const vectors = [];
    const total = 16 + irqCount;
    for (let exc = 1; exc < total; exc++) {
        const raw = ex.cortex_emu_read32(handle, (flashBase + exc * 4) >>> 0) >>> 0;
        if (raw === 0 || raw === 0xffffffff || (raw & 1) === 0) continue;
        const addr = (raw & ~1) >>> 0;
        const inFlash = addr >= flashBase && addr < flashBase + flashSize;
        const inSram = addr >= sramBase && addr < sramBase + sramSize;
        if (!inFlash && !inSram) continue;
        vectors.push({ exception: exc, irq: exc >= 16 ? exc - 16 : null, addr });
    }
    return vectors;
}

/**
 * Fixed-priority Response-Time Analysis (RTA):
 *   R_i = C_i + sum_{j in hp(i)} ceil(R_i / T_j) * C_j
 * @param {Array<{id: string, priority: number, wcetCycles: number, periodCycles: number, deadlineCycles?: number}>} tasks
 */
function computeResponseTimeAnalysis(tasks) {
    const ordered = [...tasks].sort((a, b) => a.priority - b.priority);
    const out = [];
    for (let i = 0; i < ordered.length; i++) {
        const task = ordered[i];
        const deadline = task.deadlineCycles ?? task.periodCycles;
        let r = task.wcetCycles;
        let schedulable = true;
        for (let iter = 0; iter < 100; iter++) {
            let interference = 0;
            for (let j = 0; j < i; j++) {
                const hp = ordered[j];
                if (hp.priority < task.priority && hp.periodCycles > 0) {
                    interference += Math.ceil(r / hp.periodCycles) * hp.wcetCycles;
                }
            }
            const next = task.wcetCycles + interference;
            if (next === r) break;
            r = next;
            if (deadline > 0 && r > deadline) {
                schedulable = false;
                break;
            }
        }
        out.push({
            id: task.id,
            priority: task.priority,
            wcetCycles: task.wcetCycles,
            responseCycles: r,
            deadlineCycles: deadline,
            utilizationPct: deadline > 0 ? Number(((r / deadline) * 100).toFixed(2)) : null,
            schedulable,
        });
    }
    return out;
}

function loadMcuDescriptor(mcuId) {
    const matrix = JSON.parse(fs.readFileSync(MATRIX_PATH, 'utf8'));
    const entry = matrix.mcus.find(m => m.id === mcuId);
    if (!entry) throw new Error(`Unknown MCU id "${mcuId}". Available: ${matrix.mcus.map(m => m.id).join(', ')}`);
    return entry;
}

async function analyzeFirmware(options) {
    const wasmPath = options.wasmPath || DEFAULT_WASM;
    const mcu = loadMcuDescriptor(options.mcu || 'stm32c011');
    const maxCycles = options.cycles ?? 200000;
    const clockHz = options.clockHz || mcu.memory.resetClockHz;
    const deadlineUs = options.deadlineUs || 0;

    const firmwareBytes = Buffer.isBuffer(options.firmware) ? options.firmware : fs.readFileSync(options.firmwarePath);
    const wasmBytes = fs.readFileSync(wasmPath);
    const { instance } = await WebAssembly.instantiate(wasmBytes, { env: { cortex_emu_custom_v1: () => 0 } });
    const ex = instance.exports;
    ex.initialize();

    const handle = ex.cortex_emu_create();
    const core = CORE_ENUM[mcu.coreEnum];
    const device = DEVICE_ENUM[mcu.deviceEnum];
    const flashBase = Number.parseInt(mcu.memory.flashBase, 16) >>> 0;
    const sramBase = Number.parseInt(mcu.memory.sramBase, 16) >>> 0;

    if (device === DEVICE_ENUM.CORTEX_EMU_DEVICE_RP2350) {
        if (ex.cortex_emu_configure_rp2350(handle, mcu.memory.flashSize) !== 0) throw new Error('RP2350 configure failed');
    } else if (mcu.memory.flashSize > 524288 || mcu.memory.sramSize > 131072) {
        if (ex.cortex_emu_configure_memory(handle, core, flashBase, mcu.memory.flashSize, sramBase, mcu.memory.sramSize, clockHz) !== 0 ||
            ex.cortex_emu_set_device(handle, device) !== 0) {
            throw new Error(`Extended memory configure/select failed for ${mcu.id}`);
        }
    } else {
        ex.cortex_emu_configure(handle, core, flashBase, mcu.memory.flashSize, sramBase, mcu.memory.sramSize, clockHz);
        if (device === DEVICE_ENUM.CORTEX_EMU_DEVICE_MM32F0010) {
            if (!ex.cortex_emu_set_mm32f0010(handle, 1)) throw new Error('MM32F0010 select failed');
        } else if (ex.cortex_emu_set_device(handle, device) !== 0) {
            throw new Error(`Device select failed for ${mcu.id}`);
        }
    }

    const elf = parseElf32(firmwareBytes);
    const symbols = elf ? elf.symbols : [];
    if (elf) {
        for (const seg of elf.segments) {
            if (seg.addr < flashBase || seg.addr + seg.data.length > flashBase + mcu.memory.flashSize) continue;
            const baseOff = seg.addr - flashBase;
            for (let i = 0; i < seg.data.length; i += 4) {
                let word = 0;
                for (let b = 0; b < 4 && i + b < seg.data.length; b++) word |= seg.data[i + b] << (b * 8);
                ex.cortex_emu_load_flash(handle, baseOff + i, word >>> 0);
            }
        }
    } else {
        for (let i = 0; i < firmwareBytes.length && i + 4 <= mcu.memory.flashSize; i += 4) {
            let word = 0;
            for (let b = 0; b < 4 && i + b < firmwareBytes.length; b++) word |= firmwareBytes[i + b] << (b * 8);
            ex.cortex_emu_load_flash(handle, i, word >>> 0);
        }
    }

    const vectors = discoverVectors(ex, handle, flashBase, mcu.memory.flashSize, sramBase, mcu.memory.sramSize, mcu.memory.irqCount);
    ex.cortex_emu_reset(handle);
    ex.cortex_emu_set_wcet_enabled(handle, 1);

    if (typeof options.beforeRun === 'function') options.beforeRun(ex, handle);
    const cyclesExecuted = ex.cortex_emu_run(handle, maxCycles) >>> 0;

    const routines = [];
    const rCount = ex.cortex_emu_wcet_routine_count(handle) >>> 0;
    for (let i = 0; i < rCount; i++) {
        const entryPc = ex.cortex_emu_wcet_routine_get(handle, i, 0) >>> 0;
        const callCount = ex.cortex_emu_wcet_routine_get(handle, i, 1) >>> 0;
        const minCycles = ex.cortex_emu_wcet_routine_get(handle, i, 2) >>> 0;
        const maxCyclesR = ex.cortex_emu_wcet_routine_get(handle, i, 3) >>> 0;
        const maxSelfCycles = ex.cortex_emu_wcet_routine_get(handle, i, 4) >>> 0;
        const totalLo = ex.cortex_emu_wcet_routine_get(handle, i, 5) >>> 0;
        const totalHi = ex.cortex_emu_wcet_routine_get(handle, i, 6) >>> 0;
        const excNum = ex.cortex_emu_wcet_routine_get(handle, i, 7) >>> 0;
        const totalCycles = totalHi * 0x100000000 + totalLo;
        const maxUs = Number(((maxCyclesR / clockHz) * 1e6).toFixed(3));
        routines.push({
            name: resolveSymbol(symbols, entryPc),
            entryPc: '0x' + entryPc.toString(16),
            exception: excNum,
            isIsr: excNum > 0,
            calls: callCount,
            bcetCycles: minCycles,
            wcetCycles: maxCyclesR,
            maxSelfCycles,
            avgCycles: callCount > 0 ? Number((totalCycles / callCount).toFixed(1)) : 0,
            wcetUs: maxUs,
            deadlinePct: deadlineUs > 0 ? Number(((maxUs / deadlineUs) * 100).toFixed(2)) : null,
        });
    }
    routines.sort((a, b) => b.wcetCycles - a.wcetCycles);

    const loops = [];
    const lCount = ex.cortex_emu_wcet_loop_count(handle) >>> 0;
    for (let i = 0; i < lCount; i++) {
        const branchPc = ex.cortex_emu_wcet_loop_get(handle, i, 0) >>> 0;
        const targetPc = ex.cortex_emu_wcet_loop_get(handle, i, 1) >>> 0;
        loops.push({
            enclosing: resolveSymbol(symbols, targetPc),
            headerPc: '0x' + targetPc.toString(16),
            branchPc: '0x' + branchPc.toString(16),
            executions: ex.cortex_emu_wcet_loop_get(handle, i, 2) >>> 0,
            minIters: ex.cortex_emu_wcet_loop_get(handle, i, 3) >>> 0,
            maxIters: ex.cortex_emu_wcet_loop_get(handle, i, 4) >>> 0,
            totalIters: ex.cortex_emu_wcet_loop_get(handle, i, 5) >>> 0,
        });
    }
    loops.sort((a, b) => b.maxIters - a.maxIters);

    const indirectEdges = [];
    const eCount = ex.cortex_emu_wcet_edge_count(handle) >>> 0;
    for (let i = 0; i < eCount; i++) {
        const srcPc = ex.cortex_emu_wcet_edge_get(handle, i, 0) >>> 0;
        const dstPc = ex.cortex_emu_wcet_edge_get(handle, i, 1) >>> 0;
        indirectEdges.push({
            from: resolveSymbol(symbols, srcPc),
            srcPc: '0x' + srcPc.toString(16),
            to: resolveSymbol(symbols, dstPc),
            dstPc: '0x' + dstPc.toString(16),
            count: ex.cortex_emu_wcet_edge_get(handle, i, 2) >>> 0,
        });
    }

    const faults = ex.cortex_emu_get_fault_count(handle) >>> 0;
    ex.cortex_emu_destroy(handle);

    return {
        mcu: mcu.id,
        mcuName: mcu.name,
        clockHz,
        cyclesExecuted,
        deadlineUs,
        faults,
        vectorsDetected: vectors.length,
        routines,
        loops,
        indirectEdges,
    };
}

function formatWcetReport(report) {
    const lines = [
        `# cortex-emu WCET Analysis (${report.mcuName}, ${(report.clockHz / 1e6).toFixed(1)} MHz, ${report.cyclesExecuted.toLocaleString('en-US')} cycles)`,
        '',
        `- Vectors detected: ${report.vectorsDetected}, Routines profiled: ${report.routines.length}, Loops detected: ${report.loops.length}, Indirect edges: ${report.indirectEdges.length}, Faults: ${report.faults}`,
        '',
        '## Auto-Detected Routines & ISRs',
        '',
        '| Routine | Entry | Kind | Calls | BCET (cyc) | WCET (cyc) | Max Self (cyc) | WCET (us) |',
        '| --- | --- | --- | ---: | ---: | ---: | ---: | ---: |',
    ];
    for (const r of report.routines) {
        lines.push(`| ${r.name} | \`${r.entryPc}\` | ${r.isIsr ? `EXC ${r.exception}` : 'func'} | ${r.calls} | ${r.bcetCycles} | ${r.wcetCycles} | ${r.maxSelfCycles} | ${r.wcetUs.toFixed(2)} |`);
    }
    if (report.loops.length > 0) {
        lines.push('', '## Auto-Detected Loops', '', '| Enclosing | Header | Back-Edge | Execs | Min Iters | Max Iters | Total Iters |', '| --- | --- | --- | ---: | ---: | ---: | ---: |');
        for (const l of report.loops) {
            lines.push(`| ${l.enclosing} | \`${l.headerPc}\` | \`${l.branchPc}\` | ${l.executions} | ${l.minIters} | ${l.maxIters} | ${l.totalIters} |`);
        }
    }
    if (report.indirectEdges.length > 0) {
        lines.push('', '## Indirect Call / Branch Edges', '', '| Caller | Source PC | Callee | Target PC | Count |', '| --- | --- | --- | --- | ---: |');
        for (const e of report.indirectEdges) {
            lines.push(`| ${e.from} | \`${e.srcPc}\` | ${e.to} | \`${e.dstPc}\` | ${e.count} |`);
        }
    }
    return lines.join('\n') + '\n';
}

function parseArg(args, flag, fallback) {
    const idx = args.indexOf(flag);
    return idx >= 0 && idx + 1 < args.length ? args[idx + 1] : fallback;
}

if (require.main === module) {
    (async () => {
        const args = process.argv.slice(2);
        const firmwarePath = args.find(a => !a.startsWith('-'));
        if (!firmwarePath) {
            console.error('Usage: node scripts/wcet.cjs <firmware.elf|firmware.bin> [--mcu stm32c011] [--cycles 200000] [--clock 48000000] [--deadline-us 500] [--json] [--check]');
            process.exit(1);
        }
        const report = await analyzeFirmware({
            firmwarePath: path.resolve(firmwarePath),
            mcu: parseArg(args, '--mcu', 'stm32c011'),
            cycles: Number(parseArg(args, '--cycles', '200000')),
            clockHz: Number(parseArg(args, '--clock', '0')) || undefined,
            deadlineUs: Number(parseArg(args, '--deadline-us', '0')),
        });
        if (args.includes('--json')) {
            process.stdout.write(JSON.stringify(report, null, 2) + '\n');
        } else {
            process.stdout.write(formatWcetReport(report));
        }
        if (args.includes('--check') && report.deadlineUs > 0) {
            const violations = report.routines.filter(r => r.wcetUs > report.deadlineUs);
            if (violations.length > 0) {
                for (const v of violations) {
                    console.error(`WCET DEADLINE EXCEEDED: ${v.name} (${v.wcetUs} us > ${report.deadlineUs} us)`);
                }
                process.exit(1);
            }
        }
    })().catch((err) => {
        console.error(err);
        process.exit(1);
    });
}

module.exports = { analyzeFirmware, parseElf32, computeResponseTimeAnalysis, formatWcetReport };
