'use strict';

const { spawnSync } = require('node:child_process');

if (process.versions.node.split('.')[0] !== '22') throw new Error('Local CI requires Node 22');
const npm = process.platform === 'win32' ? 'npm.cmd' : 'npm';
for (const script of ['format:warn', 'lint:registers', 'test:style', 'test:coverage', 'test:matrix', 'test:targets']) {
    const result = spawnSync(npm, ['run', script], { stdio: 'inherit', shell: process.platform === 'win32' });
    if (result.error) throw result.error;
    if (result.status !== 0) process.exit(result.status || 1);
}
const hooks = spawnSync(process.execPath, ['--test', 'tests/git-checks.test.cjs', 'tests/format.test.cjs'], { stdio: 'inherit' });
if (hooks.error) throw hooks.error;
if (hooks.status !== 0) process.exit(hooks.status || 1);