'use strict';

const fs = require('fs');
const path = require('path');
const { execFileSync } = require('child_process');

const root = path.resolve(__dirname, '..');
const registerType = /\bemu_reg_offset_t\b/;
const comparisons = new Set(['==', '!=', '<', '>', '<=', '>=']);
const arithmetic = new Set(['+', '-', '&', '|', '^']);

function analyzeSource(source, filename = path.join(root, 'register-check.c')) {
    filename = path.resolve(filename);
    const ast = JSON.parse(execFileSync(process.env.CLANG || 'clang',
        ['-x', 'c', '-std=c99', '-fsyntax-only', '-I' + path.join(root, 'include'),
            '-I' + path.join(root, 'src'), '-I' + path.join(root, 'third_party/softfloat/include'),
            '-iquote', path.dirname(filename), '-Xclang', '-ast-dump=json', '-'],
        { input: source, encoding: 'utf8', stdio: ['pipe', 'pipe', 'pipe'], maxBuffer: 128 * 1024 * 1024 }));
    const declarations = new Map();
    const diagnostics = new Map();
    const buffers = new Map([[filename, Buffer.from(source)]]);
    const mainNodes = ast.inner.filter(node => {
        const location = node.loc?.expansionLoc || node.loc;
        return location?.offset !== undefined && !location.includedFrom &&
            (!location.file || location.file === '<stdin>');
    });
    function index(node) {
        if (node.id) declarations.set(node.id, node);
        for (const child of node.inner || []) index(child);
    }
    mainNodes.forEach(index);
    function isRegister(node) {
        if (!node) return false;
        if (['ParenExpr', 'ImplicitCastExpr'].includes(node.kind)) return (node.inner || []).some(isRegister);
        if (node.kind === 'BinaryOperator') return arithmetic.has(node.opcode) && (node.inner || []).some(isRegister);
        if (registerType.test(node.type?.qualType || '')) return true;
        if (!['CStyleCastExpr', 'UnaryOperator'].includes(node.kind)) return false;
        return (node.inner || []).some(isRegister);
    }
    function literals(node, visited = new Set()) {
        if (!node) return;
        if (node.kind === 'CallExpr') return;
        if (node.kind === 'BinaryOperator' && ['*', '/', '%', '<<', '>>'].includes(node.opcode)) return;
        if (node.kind === 'IntegerLiteral') {
            const point = node.range.begin.spellingLoc || node.range.begin;
            const file = point.file && point.file !== '<stdin>' ? path.resolve(point.file) : filename;
            if (!buffers.has(file)) buffers.set(file, fs.readFileSync(file));
            const buffer = buffers.get(file);
            const literal = buffer.subarray(point.offset, point.offset + point.tokLen).toString();
            if (/^0[xX][\da-fA-F]{2,}[uUlL]*$/.test(literal)) return;
            const suggestion = '0x' + BigInt(node.value).toString(16).toUpperCase().padStart(2, '0') +
                (literal.match(/[uUlL]+$/)?.[0] || '');
            const prefix = buffer.subarray(0, point.offset).toString();
            const line = prefix.split('\n').length;
            const column = prefix.length - prefix.lastIndexOf('\n');
            diagnostics.set(file + ':' + point.offset, { file, line, column, literal, suggestion,
                offset: point.offset, length: point.tokLen });
            return;
        }
        if (node.kind === 'DeclRefExpr') {
            const declaration = declarations.get(node.referencedDecl?.id);
            if (declaration && !visited.has(declaration.id) &&
                (declaration.kind === 'EnumConstantDecl' ||
                    (declaration.kind === 'VarDecl' && /\bconst\b/.test(declaration.type?.qualType || '')))) {
                visited.add(declaration.id);
                for (const child of declaration.inner || []) literals(child, visited);
            }
            return;
        }
        const children = node.kind === 'ConditionalOperator' ? node.inner.slice(1) : node.inner || [];
        for (const child of children) literals(child, visited);
    }
    function walk(node, registerSwitch = false) {
        const children = node.inner || [];
        if (node.kind === 'SwitchStmt') registerSwitch = isRegister(children.at(-2));
        if (node.kind === 'CaseStmt' && registerSwitch) literals(children[0]);
        if (node.kind === 'VarDecl' && registerType.test(node.type?.qualType || '')) children.forEach(child => literals(child));
        if (node.kind === 'BinaryOperator') {
            if (node.opcode === '=' && isRegister(children[0])) literals(children[1]);
            if (comparisons.has(node.opcode) && children.some(isRegister)) children.forEach(child => literals(child));
            if (arithmetic.has(node.opcode) && children.some(isRegister)) children.forEach(child => literals(child));
        }
        for (const child of children) walk(child, registerSwitch);
    }
    mainNodes.forEach(node => walk(node));
    return [...diagnostics.values()].sort((left, right) => left.file.localeCompare(right.file) || left.offset - right.offset);
}

function main() {
    const requested = process.argv.slice(2);
    const files = requested.length ? requested.map(file => path.resolve(file)) :
        fs.readdirSync(path.join(root, 'src')).filter(file => file.endsWith('.c')).map(file => path.join(root, 'src', file));
    let warnings = 0;
    for (const file of files) {
        for (const diagnostic of analyzeSource(fs.readFileSync(file, 'utf8'), file)) {
            console.error(`${diagnostic.file}:${diagnostic.line}:${diagnostic.column}: warning: register offset '${diagnostic.literal}' must use hexadecimal; use ${diagnostic.suggestion} [register-hex]`);
            warnings++;
        }
    }
    console.log(`Register style: ${files.length} files checked, ${warnings} warnings.`);
    process.exitCode = warnings ? 1 : 0;
}

module.exports = { analyzeSource };
if (require.main === module) {
    try { main(); } catch (error) {
        console.error('Register style error: ' + error.message);
        process.exitCode = 1;
    }
}