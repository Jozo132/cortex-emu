'use strict';

const fs = require('fs');
const path = require('path');
const { spawnSync, execFileSync } = require('child_process');

const root = path.resolve(__dirname, '..');
const version = '21.1.7';
const args = process.argv.slice(2);
if (args.some(argument => argument !== '--check' && argument !== '--warn') ||
    (args.includes('--warn') && !args.includes('--check'))) {
    throw new Error('Usage: node scripts/format.js [--check [--warn]]');
}
const windowsPath = path.join(process.env.ProgramFiles || 'C:/Program Files', 'LLVM/bin/clang-format.exe');
const formatter = process.env.CLANG_FORMAT ||
    (process.platform === 'win32' && fs.existsSync(windowsPath) ? windowsPath : 'clang-format');

function run(parameters) {
    const result = spawnSync(formatter, parameters, { cwd: root, encoding: 'utf8' });
    if (result.error) {
        throw new Error('Install clang-format ' + version + ' or set CLANG_FORMAT: ' + result.error.message);
    }
    return result;
}

const actual = run(['--version']);
if (actual.status !== 0 || actual.stdout.match(/\bversion (\d+\.\d+\.\d+)\b/)?.[1] !== version) {
    throw new Error('Expected clang-format ' + version + '; found: ' + actual.stdout.trim());
}
const files = [...new Set(execFileSync('git',
    ['ls-files', '-z', '--cached', '--others', '--exclude-standard', '--', '*.c', '*.h'],
    { cwd: root, encoding: 'utf8' }).split('\0').filter(file => file && !file.startsWith('third_party/softfloat/')))].sort();
if (files.length === 0) throw new Error('No C/header files found.');
const check = args.includes('--check');
const result = run([...(check ? ['--dry-run', ...(args.includes('--warn') ? [] : ['--Werror'])] : ['-i']), '--style=file', ...files]);
process.stdout.write(result.stdout);
process.stderr.write(result.stderr);
if (result.status !== 0) process.exit(result.status || 1);
console.log((check ? 'Checked ' : 'Formatted ') + files.length + ' C/header files with clang-format ' + version + '.');