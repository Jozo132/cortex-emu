'use strict';

const path = require('node:path');
const fs = require('node:fs');
const { execFileSync } = require('node:child_process');

// Keep the WCH compiler and linker together without changing the WASM toolchain.
const local = path.resolve(__dirname, '../build/llvm22/bin');
const dir = process.env.WCH_LLVM_BIN || (fs.existsSync(local) ? local : null);
function tool(name) {
    const file = process.platform === 'win32' ? name + '.exe' : name;
    if (dir) return path.resolve(dir, file);
    try {
        execFileSync(process.platform === 'win32' ? 'where' : 'which', [file], { stdio: 'pipe' });
        return file;
    } catch (error) {
        if (error.status === 1) return null;
        throw error;
    }
}

module.exports = { CLANG: tool('clang'), LLD: tool('ld.lld') };
