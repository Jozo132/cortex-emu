'use strict';

const assert = require('node:assert/strict');
const { test } = require('node:test');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');
const { spawnSync } = require('node:child_process');
const { analyzeSource } = require('../scripts/check_registers');
const prefix = 'typedef unsigned int emu_reg_offset_t;\n';
const check = source => analyzeSource(prefix + source);

test('register comparisons warn on decimal offsets and preserve ordinary values', () => {
    const diagnostics = check('int f(emu_reg_offset_t reg, unsigned value) { return reg == 4 && value == 4; }');
    assert.equal(diagnostics.length, 1);
    assert.equal(diagnostics[0].literal, '4');
    assert.equal(diagnostics[0].suggestion, '0x04');
    assert.equal(diagnostics[0].line, 2);
});

test('hexadecimal offsets with at least two digits and C suffixes are accepted', () => {
    assert.deepEqual(check('int f(emu_reg_offset_t reg) { return reg == 0x04u || reg == 0xABCDUL; }'), []);
});

test('reversed comparisons and single-digit hex offsets are checked', () => {
    assert.deepEqual(check('int f(emu_reg_offset_t reg) { return 4 == reg || reg == 0x8; }')
        .map(item => item.suggestion), ['0x04', '0x08']);
});

test('register switch cases are checked without flagging returned payloads or nested ordinary switches', () => {
    const diagnostics = check('int f(emu_reg_offset_t reg, int value) { switch(reg) { case 4: switch(value) { case 2: return 7; } break; case 0x08: return 4; } return 0; }');
    assert.deepEqual(diagnostics.map(item => item.literal), ['4']);
});

test('typed initializers and assignments are checked without flagging increments', () => {
    assert.deepEqual(check('void f(void) { emu_reg_offset_t reg = 4U; reg = 8; reg++; }')
        .map(item => item.suggestion), ['0x04U', '0x08']);
});

test('named enum and const offset definitions cannot hide decimal literals', () => {
    assert.deepEqual(check('enum { STATUS = 4 }; const unsigned DATA = 8; int f(emu_reg_offset_t reg) { return reg == STATUS || reg == DATA; }')
        .map(item => item.suggestion), ['0x04', '0x08']);
});

test('comments, strings and unrelated integers are ignored', () => {
    assert.deepEqual(check('int f(int value) { const char *text = "reg == 4"; /* reg == 8 */ return value == 4; }'), []);
});

test('const-returning functions do not turn device selection and profile payloads into offsets', () => {
    assert.deepEqual(check('enum { DEVICE = 2 }; struct profile { unsigned base, pin; }; ' +
        'const struct profile *pick(unsigned device) { static const struct profile item = {0x40000000u, 6u}; ' +
        'return device == DEVICE ? &item : &item; } ' +
        'unsigned f(unsigned address) { const struct profile *profile = pick(2); ' +
        'emu_reg_offset_t reg = address - profile->base; return reg == 0x04; }'), []);
});

test('macro spelling is checked and duplicate uses produce one warning', () => {
    assert.deepEqual(check('#define STATUS 4\nint f(emu_reg_offset_t reg) { return reg == STATUS || reg != STATUS; }')
        .map(item => item.suggestion), ['0x04']);
});

test('scaling counts and derived channel indices are not byte offsets', () => {
    assert.deepEqual(check('#define CHANNELS 5\nint f(emu_reg_offset_t reg) { return reg < 0x08 + CHANNELS * 0x14 || reg / 0x14 == 3; }'), []);
});

test('register alignment masks are hexadecimal without constraining payload masks', () => {
    assert.deepEqual(check('int f(emu_reg_offset_t reg, unsigned value) { return (reg & 3u) || (value & 3u); }')
        .map(item => item.suggestion), ['0x03u']);
});

test('CLI reports header-macro warnings for Problems and fails until corrected', () => {
    const directory = fs.mkdtempSync(path.join(os.tmpdir(), 'register-style-'));
    try {
        const header = path.join(directory, 'registers.h');
        const file = path.join(directory, 'registers.c');
        fs.writeFileSync(header, '#define STATUS 4\n');
        fs.writeFileSync(file, prefix + '#include "registers.h"\nint f(emu_reg_offset_t reg) { return reg == STATUS; }');
        const script = path.resolve(__dirname, '../scripts/check_registers.js');
        const invalid = spawnSync(process.execPath, [script, file], { encoding: 'utf8' });
        assert.equal(invalid.status, 1);
        assert(invalid.stderr.includes(header + ':1:16: warning:'));
        assert(invalid.stderr.includes('use 0x04 [register-hex]'));
        fs.writeFileSync(header, '#define STATUS 0x04\n');
        const valid = spawnSync(process.execPath, [script, file], { encoding: 'utf8' });
        assert.equal(valid.status, 0, valid.stderr);
        assert(valid.stdout.includes('0 warnings'));
    } finally {
        fs.rmSync(directory, { recursive: true, force: true });
    }
});