'use strict';

const fs = require('node:fs');
const path = require('node:path');
const { execFileSync } = require('node:child_process');

const ROOT = path.resolve(__dirname, '..');
const MATRIX = JSON.parse(fs.readFileSync(path.join(ROOT, 'coverage', 'mcu-matrix.json'), 'utf8'));

const LOCAL_CANDIDATES = {
    'datasheets/mm32f0010-ds.pdf': [
        path.resolve(ROOT, '../BLDC_mcu_research/MM32F0010_MCU_C2686112.pdf'),
    ],
};

function isPdf(filePath) {
    if (!fs.existsSync(filePath)) return false;
    const fd = fs.openSync(filePath, 'r');
    try {
        const header = Buffer.alloc(5);
        const bytes = fs.readSync(fd, header, 0, 5, 0);
        return bytes === 5 && header.toString('ascii') === '%PDF-';
    } finally {
        fs.closeSync(fd);
    }
}

function downloadPdf(url, dest) {
    if (!url || !url.endsWith('.pdf')) return false;
    const temp = dest + '.download';
    try {
        execFileSync('curl.exe', ['-fsSL', '--max-time', '45', '-A', 'Mozilla/5.0', url, '-o', temp], { stdio: 'pipe' });
        if (isPdf(temp)) {
            fs.renameSync(temp, dest);
            return true;
        }
    } catch {
        // Ignore network/vendor-bot rejections and report missing cleanly
    } finally {
        if (fs.existsSync(temp)) fs.unlinkSync(temp);
    }
    return false;
}

fs.mkdirSync(path.join(ROOT, 'datasheets'), { recursive: true });

let present = 0;
let missing = 0;

for (const mcu of MATRIX.mcus) {
    for (const ds of mcu.datasheets) {
        const dest = path.join(ROOT, ds.filename);
        if (isPdf(dest)) {
            console.log(`  ok   ${ds.filename} (${ds.documentId})`);
            present++;
            continue;
        }
        let populated = false;
        for (const candidate of LOCAL_CANDIDATES[ds.filename] || []) {
            if (isPdf(candidate)) {
                fs.copyFileSync(candidate, dest);
                console.log(`  copy ${ds.filename} (${ds.documentId})`);
                populated = true;
                break;
            }
        }
        if (!populated && downloadPdf(ds.url, dest)) {
            console.log(`  get  ${ds.filename} (${ds.documentId})`);
            populated = true;
        }
        if (populated) {
            present++;
        } else {
            console.log(`  miss ${ds.filename} (${ds.documentId}) -> ${ds.url}`);
            missing++;
        }
    }
}

console.log(`\nDatasheets present: ${present}, missing: ${missing} (all PDFs gitignored under datasheets/).`);
