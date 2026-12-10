'use strict';

const assert = require('node:assert/strict');
const test = require('node:test');
const { runBenchmarks, compareAgainstBaseline, formatTable } = require('../scripts/benchmark.cjs');

test('WASM runtime benchmark executes all workloads cleanly and detects regressions', async () => {
    const report = await runBenchmarks({ runs: 2, warmup: 0, scale: 0.1 });
    assert.equal(report.results.length, 5);
    for (const entry of report.results) {
        assert.ok(entry.cycles > 0, `${entry.id} executed cycles`);
        assert.ok(entry.mcyclesPerSec > 0, `${entry.id} positive throughput`);
        assert.match(entry.checksum, /^0x[0-9a-f]{8}$/, `${entry.id} checksum format`);
    }

    assert.deepEqual(compareAgainstBaseline(report, report, 25), []);
    assert.match(formatTable(report, report), /thumb16-alu-m0plus/);

    const syntheticBaseline = structuredClone(report);
    syntheticBaseline.results[0].mcyclesPerSec = report.results[0].mcyclesPerSec * 2;
    const regressionFailures = compareAgainstBaseline(report, syntheticBaseline, 25);
    assert.equal(regressionFailures.length, 1);
    assert.match(regressionFailures[0], /regressed by/);

    const slowReport = structuredClone(report);
    slowReport.results[1].mcyclesPerSec = 0.5;
    const floorFailures = compareAgainstBaseline(slowReport, null, 25);
    assert.equal(floorFailures.length, 1);
    assert.match(floorFailures[0], /fell below floor/);
});
