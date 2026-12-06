'use strict';

const { execFileSync, spawnSync } = require('node:child_process');
const fs = require('node:fs');
const os = require('node:os');
const path = require('node:path');

const root = path.resolve(__dirname, '..');
const portable = /(?:^|[^\w./\\-])(?:-[IL])?(?:\/(?:home|root|mnt|media|Volumes|Users|workspace|workspaces)\/[\w.$~-]|[a-z]:\/+(?:Users|Documents and Settings|workspaces?)\/+[\w.$~-]|(?:\\{2,}|\/{2})[\w.-]+[\\/]+[\w.$~-])/i;
const hasPath = text => {
    const local = text.replace(/\b([a-z][a-z\d+.-]*):\/\/[^\s<>"'`]+/gi,
        (url, scheme) => scheme.toLowerCase() === 'file' ? url.slice(url[7] === '/' ? 7 : 5) : scheme.length === 1 ? url : 'URL');
    return portable.test(local) || portable.test(local.replace(/\\+/g, '/'));
};
const redacted = text => hasPath(text) ? '[checkout path redacted]' : text.replace(/[\x00-\x1f\x7f-\x9f]/g, '?');
const git = (...args) => execFileSync('git', args, { cwd: root, encoding: 'utf8', maxBuffer: 128 * 1024 * 1024 });
function run(command, args, options = {}) {
    const result = spawnSync(command, args, { cwd: root, stdio: 'inherit', ...options });
    if (result.error) throw result.error;
    if (result.status !== 0) throw new Error(`${command} check failed (${result.signal || result.status})`);
}

function messageLocations(message) {
    return message.split(/\r?\n/).flatMap((line, index) => hasPath(line) ?
        [index === 0 ? 'subject' : `message line ${index + 1}`] : []);
}

function addedLocations(diff) {
    let file = '', line = 0, inHunk = false;
    const locations = [];
    for (const row of diff.split('\n')) {
        if (row.startsWith('diff --git ')) inHunk = false;
        if (!inHunk && row.startsWith('+++ ')) file = row.slice(4).trimEnd().replace(/^b\//, '');
        const hunk = row.match(/^@@ -\d+(?:,\d+)? \+(\d+)(?:,\d+)? @@/);
        if (hunk) { line = Number(hunk[1]); inHunk = true; }
        else if (inHunk && row.startsWith('+')) {
            if (hasPath(row.slice(1))) locations.push(`${redacted(file)}:${line}`);
            ++line;
        } else if (inHunk && row.startsWith(' ')) ++line;
    }
    return locations;
}

function revisions(input, remote) {
    const updates = input.trim().split('\n').filter(Boolean).map(line => line.split(/\s+/));
    const zero = oid => /^0+$/.test(oid);
    const positive = updates.filter(([, oid]) => !zero(oid));
    if (!positive.length) return { commits: [], tips: [] };
    const commit = oid => {
        const result = spawnSync('git', ['rev-parse', '--verify', `${oid}^{commit}`], { cwd: root, encoding: 'utf8' });
        return result.status === 0 ? result.stdout.trim() : null;
    };
    const tips = [...new Set(positive.map(([, oid]) => commit(oid)))];
    if (tips.includes(null)) throw new Error('Outgoing refs must resolve to commits');
    const known = new Set();
    if (positive.some(([, , , old]) => zero(old))) {
        for (const row of git('ls-remote', '--', remote).trim().split('\n').filter(Boolean)) {
            const oid = commit(row.split(/\s+/)[0]);
            if (oid) known.add(oid);
        }
    }
    for (const [, , , old] of positive) {
        if (!zero(old)) {
            const oid = commit(old);
            if (!oid) throw new Error('A remote boundary is missing locally; fetch before pushing');
            known.add(oid);
        }
    }
    const commits = git('rev-list', '--reverse', '--topo-order', ...tips, '--not', ...known).trim().split('\n').filter(Boolean);
    return { commits, tips };
}

function validateTip(tip) {
    const temporary = fs.mkdtempSync(path.join(os.tmpdir(), 'cortex-push-'));
    const checkout = path.join(temporary, 'checkout');
    const noHooks = ['-c', `core.hooksPath=${path.join(temporary, 'no-hooks')}`];
    const env = { ...process.env };
    for (const name of git('rev-parse', '--local-env-vars').trim().split('\n')) delete env[name];
    try {
        console.error(`Local CI: ${tip.slice(0, 12)}`);
        run('git', [...noHooks, 'clone', '--quiet', '--shared', '--no-checkout', '--', root, checkout], { env });
        run('git', [...noHooks, 'checkout', '--quiet', '--detach', tip], { cwd: checkout, env });
        run(process.execPath, ['scripts/ci.cjs'], { cwd: checkout, env });
    } finally {
        fs.rmSync(temporary, { recursive: true, force: true });
    }
}

function install() {
    const directory = path.resolve(root, git('rev-parse', '--git-path', 'hooks').trim());
    const quote = value => "'" + value.replace(/'/g, "'\\''") + "'";
    const shellPath = value => process.platform === 'win32' ? value.replace(/\\/g, '/') : value;
    const marker = '# cortex versioned hook dispatcher';
    fs.mkdirSync(directory, { recursive: true });
    for (const hook of ['commit-msg', 'pre-push']) {
        const target = path.join(directory, hook);
        const previous = `${target}.before-cortex`;
        if (!fs.existsSync(target) && fs.existsSync(previous)) throw new Error(`Resolve the saved ${hook} hook before installing`);
        if (fs.existsSync(target) && !fs.readFileSync(target, 'utf8').startsWith(`#!/bin/sh\n${marker}\n`)) {
            if (fs.existsSync(previous)) throw new Error(`Refusing to overwrite the saved ${hook} hook`);
            fs.renameSync(target, previous);
        }
        const exported = ['CLANG_FORMAT', 'PICO_SDK_PATH'].filter(name => process.env[name]).map(name =>
            `if [ -z "\${${name}:-}" ]; then ${name}=${quote(shellPath(process.env[name]))}; fi\nexport ${name}\n`).join('');
        const node = shellPath(process.execPath);
        fs.writeFileSync(target, `#!/bin/sh\n${marker}\n${exported}PATH=${quote(path.posix.dirname(node))}:"$PATH"\nexport PATH\n` +
            `exec ${quote(node)} scripts/git-checks.cjs dispatch ${hook} ${quote(shellPath(previous))} "$@"\n`, { mode: 0o755 });
        fs.chmodSync(target, 0o755);
    }
    console.log('Installed commit-msg and pre-push (existing hooks are chained).');
}

function main([mode, first, second, ...args]) {
    if (mode === 'install') return install();
    if (mode === 'dispatch') {
        const input = first === 'pre-push' ? fs.readFileSync(0) : undefined;
        const options = { input, stdio: [input ? 'pipe' : 'inherit', 'inherit', 'inherit'] };
        if (fs.existsSync(second) && (process.platform === 'win32' || fs.statSync(second).mode & 0o111))
            run('sh', ['-c', 'exec "$0" "$@"', second, ...args], options);
        run('sh', [`.githooks/${first}`, ...args], options);
        return;
    }
    const diffArgs = ['--no-color', '--no-ext-diff', '--no-textconv', '--find-renames', '--src-prefix=a/', '--dst-prefix=b/', '-U0'];
    if (mode === 'commit-msg') {
        const message = fs.readFileSync(first, 'utf8');
        const locations = messageLocations(message);
        locations.push(...addedLocations(git('diff', '--cached', ...diffArgs)));
        if (locations.length) throw new Error(`Checkout path redacted in ${locations.join(', ')}. Use repository-relative paths.`);
        return;
    }
    if (mode !== 'pre-push') throw new Error('Expected commit-msg, pre-push, or install');
    const { commits, tips } = revisions(fs.readFileSync(0, 'utf8'), second || first);
    console.error(`Outgoing commits (${commits.length}):`);
    let rejected = false;
    for (const oid of commits) {
        const subject = redacted(git('show', '-s', '--format=%s', oid).trim());
        const short = oid.slice(0, 12);
        console.error(`  ${short} ${subject}`);
        const locations = messageLocations(git('show', '-s', '--format=%B', oid));
        const parent = git('rev-list', '--parents', '-n', '1', oid).trim().split(' ')[1];
        locations.push(...addedLocations(parent ? git('diff', ...diffArgs, parent, oid) :
            git('diff-tree', '--root', '--no-commit-id', '-r', '-p', ...diffArgs, oid)));
        for (const location of locations) console.error(`  ${short} ${subject}: ${location}: [checkout path redacted]`);
        rejected ||= locations.length > 0;
    }
    if (rejected) throw new Error('Outgoing commits contain checkout paths. Use repository-relative paths.');
    for (const tip of tips) validateTip(tip);
}

module.exports = { hasPath, messageLocations, addedLocations };
if (require.main === module) {
    try { main(process.argv.slice(2)); }
    catch (error) { console.error(`Git checks: ${redacted(error.message)}`); process.exitCode = 1; }
}