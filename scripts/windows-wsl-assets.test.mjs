import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { cp, mkdir, mkdtemp, rm, symlink, writeFile } from 'node:fs/promises';
import { tmpdir } from 'node:os';
import path from 'node:path';
import test from 'node:test';

test('Linux 资产构建不访问 Windows 工具，也不把原生打包判为成功', { skip: process.platform !== 'linux' }, async (t) => {
  const root = await mkdtemp(path.join(tmpdir(), 'cx-wsl-assets-'));
  t.after(() => rm(root, { recursive: true, force: true }));
  const native = path.join(root, 'windows', 'native-source');
  const share = path.join(root, 'windows', 'share-file');
  const binding = path.join(root, 'node_modules', 'rolldown');
  const bin = path.join(root, 'bin');
  await Promise.all([native, share, bin].map((dir) => mkdir(dir, { recursive: true })));
  await cp('windows/native-source/build-windows.sh', path.join(native, 'build-windows.sh'));
  await symlink(process.execPath, path.join(bin, 'node'));
  for (const name of ['cmd.exe', 'powershell.exe', 'npm']) {
    await writeFile(path.join(bin, name), '#!/bin/sh\necho "tripwire: ${0##*/}" >&2\nexit 86\n', { mode: 0o755 });
  }
  await writeFile(path.join(share, 'build.windows.mjs'),
    "if (process.argv[2] !== '--release') process.exit(87); console.log('fixture:assets');\n");
  function run(...args) {
    const result = spawnSync('bash', ['./build-windows.sh', ...args], {
      cwd: native, encoding: 'utf8', timeout: 15000,
      env: { ...process.env, PATH: `${bin}:${process.env.PATH}` }
    });
    assert.ifError(result.error);
    const output = `${result.stdout}\n${result.stderr}`;
    assert.doesNotMatch(output, /tripwire:/u, output);
    return { status: result.status, output };
  }

  const unknown = run('--unknown');
  assert.equal(unknown.status, 2, unknown.output);
  assert.match(unknown.output, /未知参数：--unknown/u);
  assert.doesNotMatch(unknown.output, /fixture:assets/u);
  const missing = run();
  assert.equal(missing.status, 1, missing.output);
  assert.match(missing.output, /npm ci --include=dev --include=optional/u);
  assert.doesNotMatch(missing.output, /fixture:assets/u);

  await mkdir(binding, { recursive: true });
  await writeFile(path.join(binding, 'package.json'), '{"exports":{"./parseAst":"./parse.mjs"}}');
  await writeFile(path.join(binding, 'parse.mjs'), 'export {};\n');
  for (const args of [[], ['--assets-only']]) {
    const assets = run(...args);
    assert.equal(assets.status, 0, assets.output);
    assert.match(assets.output, /fixture:assets/u);
    assert.match(assets.output, /dist-windows/u);
    assert.match(assets.output, /不会生成.*EXE/u);
  }
});
