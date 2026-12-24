'use strict';

const assert = require('node:assert/strict');
const { spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { test } = require('node:test');

test('format warnings do not fail, but strict checks and formatter failures do', () => {
    const root = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-format-test-'));
    try {
        fs.mkdirSync(path.join(root, 'scripts'));
        fs.copyFileSync(path.join(__dirname, '../scripts/format.js'), path.join(root, 'scripts/format.js'));
        fs.writeFileSync(path.join(root, 'sample.c'), 'int main(){return 0;}\n');
        const git = spawnSync('git', ['init', '-q'], { cwd: root });
        assert.equal(git.status, 0, String(git.stderr));
        const formatterEnv = { ...process.env, CLANG_FORMAT: process.env.CORTEX_REAL_CLANG_FORMAT || process.env.CLANG_FORMAT || 'clang-format' };
        const run = (args, env = formatterEnv) => spawnSync(process.execPath, ['scripts/format.js', ...args],
            { cwd: root, env, encoding: 'utf8' });
        const warning = run(['--check', '--warn']);
        assert.equal(warning.status, 0, warning.stderr);
        assert.match(warning.stderr, /warning:.*clang-formatted/);
        const strict = run(['--check']);
        assert.notEqual(strict.status, 0);
        assert.match(strict.stderr, /error:.*clang-formatted/);
        const missing = run(['--check', '--warn'], { ...process.env, CLANG_FORMAT: path.join(root, 'missing-formatter') });
        assert.notEqual(missing.status, 0);
    } finally {
        fs.rmSync(root, { recursive: true, force: true });
    }
});