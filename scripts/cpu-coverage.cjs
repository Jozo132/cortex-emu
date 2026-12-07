'use strict';

const { readFileSync } = require('node:fs');
const { join } = require('node:path');
const architectures = ['armv6-m', 'armv7-m', 'armv7e-m', 'armv8-m-baseline', 'armv8-m-mainline', 'armv8.1-m-mainline'];
const tracked = ['SMLABB', 'SMLABT', 'SMLATB', 'SMLATT', 'SMULBB', 'SMULBT', 'SMULTB', 'SMULTT', 'SSAT16', 'USAT16'];
for (const prefix of ['S', 'Q', 'SH', 'U', 'UQ', 'UH'])
    for (const form of ['ADD8', 'ADD16', 'ASX', 'SUB8', 'SUB16', 'SAX']) tracked.push(prefix + form);
tracked.push('SMLAD', 'SMLADX', 'SMUAD', 'SMUADX', 'SMLSD', 'SMLSDX', 'SMUSD', 'SMUSDX',
    'SMLALD', 'SMLALDX', 'SMLSLD', 'SMLSLDX', 'USAD8', 'USADA8', 'SMLAWB', 'SMLAWT', 'SMULWB', 'SMULWT',
    'SMMLA', 'SMMLAR', 'SMMUL', 'SMMULR', 'SMMLS', 'SMMLSR', 'SMLALBB', 'SMLALBT', 'SMLALTB', 'SMLALTT');
const assert = (condition, message) => { if (!condition) throw new Error(message); };
function validate(data) {
    assert(data.schemaVersion === 1 && data.inventoryComplete === false, 'Invalid or prematurely complete CPU inventory');
    assert(JSON.stringify(data.architectures.map(item => item.id)) === JSON.stringify(architectures), 'Missing architecture inventory');
    assert(data.architectures.every(item => item.inventory === 'incomplete'), 'An architecture inventory requires independent completion review');
    assert(Array.isArray(data.limitations) && data.limitations.length > 0, 'CPU limitations must be recorded');
    assert(data.references.armv7m && data.references.armv8m, 'Architecture references are required');
    const identifiers = new Set();
    for (const entry of data.entries) {
        assert(!identifiers.has(entry.id), `Duplicate encoding ${entry.id}`);
        identifiers.add(entry.id);
        assert(entry.id === `${entry.mnemonic}-${entry.encoding}` && entry.requires, `Invalid encoding ${entry.id}`);
        assert(['partial', 'complete', 'unimplemented', 'unknown'].includes(entry.implementation), `Invalid implementation ${entry.id}`);
        for (const field of ['conformance', 'differential', 'silicon'])
            assert(['untested', 'partial', 'verified'].includes(entry[field]), `Invalid ${field} for ${entry.id}`);
        assert(entry.implementation !== 'complete' || entry.conformance === 'verified', `Unverified complete encoding ${entry.id}`);
    }
    for (const mnemonic of tracked) {
        const entry = data.entries.find(item => item.id === `${mnemonic}-T1`);
        assert(entry && ['partial', 'complete'].includes(entry.implementation), `Lost tracked implementation ${mnemonic}`);
        assert(entry.conformance !== 'untested', `Lost tracked conformance ${mnemonic}`);
        if (tracked.indexOf(mnemonic) >= 10) assert(entry.differential !== 'untested', `Lost tracked differential ${mnemonic}`);
    }
    for (const id of ['VLDR-single-imm', 'VSTR-single-imm', 'VMOV-single-register', 'VABS-single-register', 'VNEG-single-register',
        'VADD-single-register', 'VSUB-single-register', 'VMUL-single-register', 'VDIV-single-register', 'VSQRT-single-register',
        'VCMP-single-register-or-zero', 'VCMPE-single-register-or-zero', 'VFMA-single-register', 'VFMS-single-register',
        'VFNMA-single-register', 'VFNMS-single-register', 'VMLA-single-register', 'VMLS-single-register', 'VNMLA-single-register',
        'VNMLS-single-register', 'VNMUL-single-register', 'VCVT-single-integer', 'VCVT-single-fixed', 'VCVTR-single-integer']) {
        const entry = data.entries.find(item => item.id === id);
        assert(entry && ['partial', 'complete'].includes(entry.implementation) && entry.conformance !== 'untested' &&
            entry.differential !== 'untested', `Lost tracked floating-point coverage ${id}`);
    }
}
if (require.main === module) {
    const data = JSON.parse(readFileSync(join(__dirname, '../coverage/instructions.json'), 'utf8'));
    validate(data);
    if (!process.argv.includes('--check')) {
        console.log('# CPU instruction coverage\n\nInventory incomplete; architecture coverage percentages are unavailable.\n');
        console.log('| Architecture | Inventory |\n| --- | --- |');
        for (const architecture of data.architectures) console.log(`| ${architecture.id} | ${architecture.inventory} |`);
        console.log('\n| Encoding | Required extension | Implementation | Conformance | Differential | Silicon |');
        console.log('| --- | --- | --- | --- | --- | --- |');
        for (const entry of data.entries)
            console.log(`| ${entry.id} | ${entry.requires} | ${entry.implementation} | ${entry.conformance} | ${entry.differential} | ${entry.silicon} |`);
        console.log('\n## Known limitations\n');
        for (const limitation of data.limitations) console.log(`- ${limitation}`);
    }
}
module.exports = { validate };