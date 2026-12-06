'use strict';

const assert = require('node:assert/strict');
const { test } = require('node:test');
const { hasPath, messageLocations, addedLocations } = require('../scripts/git-checks.cjs');

const unix = (...parts) => ['', ...parts].join('/');
const samples = [unix('home', 'dev', 'repo'), unix('mnt', 'drive', 'repo'), unix('media', 'dev', 'repo'),
    unix('Users', 'dev', 'repo'), unix('Volumes', 'work', 'repo'), ['D:', 'Users', 'dev', 'repo'].join('\\'),
    ['', '', 'workstation', 'repo', 'src'].join('\\'), ['', '', 'workstation', 'repo', 'src'].join('/')];

test('checkout paths are disallowed across platforms, including escaped path strings', () => {
    for (const sample of samples) {
        assert.ok(hasPath(`Open ${sample}`));
        assert.ok(hasPath(JSON.stringify(sample)));
    }
    assert.ok(hasPath(`Compiler option -I${samples[0]}`));
    assert.ok(hasPath(`file://${samples[0]}`));
    assert.ok(hasPath(['file:', '', 'workstation', 'repo'].join('/')));
});

test('repository-relative paths, network URLs and system tools are allowed', () => {
    for (const sample of ['../home/dev/repo', 'fixtures/Users/dev', 'tools/cortex-emu',
        'https://example.test/home/dev', 'ssh://workstation/repo', 'git@host:owner/repo.git',
        'C:\\Program Files\\LLVM\\bin', '/usr/bin/clang-format', '/opt/llvm/bin']) assert.ok(!hasPath(sample));
});

test('report only subjects, body lines, and newly added diff locations', () => {
    const [home, mount] = samples;
    assert.deepEqual(messageLocations(`Subject ${home}\n\nBody ${mount}\nOther`), ['subject', 'message line 3']);
    assert.deepEqual(addedLocations(`diff --git a/doc b/doc\n--- a/doc\n+++ b/doc\n@@ -2 +2,2 @@\n-${home}\n+clean\n+${mount}`), ['doc:3']);
    assert.deepEqual(addedLocations(`@@ -3 +3,0 @@\n-${home}`), []);
});