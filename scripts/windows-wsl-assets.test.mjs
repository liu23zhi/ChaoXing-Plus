import assert from 'node:assert/strict';
import { spawnSync } from 'node:child_process';
import { cp, mkdir, mkdtemp, readFile, rm, symlink, writeFile } from 'node:fs/promises';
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
  await writeFile(path.join(bin, 'uname'), '#!/bin/sh\ncase "$1" in -s) echo Linux;; -r) echo 6.1.0;; *) exit 86;; esac\n', { mode: 0o755 });
  const { WSL_DISTRO_NAME, WSL_INTEROP, WSLENV, ...linuxEnv } = process.env;
  for (const name of ['cmd.exe', 'powershell.exe', 'npm', 'wslpath']) {
    await writeFile(path.join(bin, name), '#!/bin/sh\necho "tripwire: ${0##*/}" >&2\nexit 86\n', { mode: 0o755 });
  }
  await writeFile(path.join(share, 'build.windows.mjs'),
    "if (process.argv[2] !== '--release') process.exit(87); console.log('fixture:assets');\n");
  function run(...args) {
    const result = spawnSync('bash', ['./build-windows.sh', ...args], {
      cwd: native, encoding: 'utf8', timeout: 15000,
      env: { ...linuxEnv, PATH: `${bin}:${process.env.PATH}` }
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

test('WSL 默认委托 Windows CMD，显式资产模式不调用 Windows 工具', { skip: process.platform !== 'linux' }, async (t) => {
  const root = await mkdtemp(path.join(tmpdir(), 'cx wsl build-'));
  t.after(() => rm(root, { recursive: true, force: true }));
  const native = path.join(root, 'windows', 'native-source');
  const share = path.join(root, 'windows', 'share-file');
  const binding = path.join(root, 'node_modules', 'rolldown');
  const bin = path.join(root, 'bin');
  const cmdTrace = path.join(root, 'cmd-trace.txt');
  await Promise.all([native, share, binding, bin].map((dir) => mkdir(dir, { recursive: true })));
  await cp('windows/native-source/build-windows.sh', path.join(native, 'build-windows.sh'));
  // A private PATH and an explicit fake wslpath also isolate this test on a real WSL host.
  await symlink(process.execPath, path.join(bin, 'node'));
  for (const program of ['bash', 'dirname', 'basename']) {
    const result = spawnSync('sh', ['-c', 'command -v "$1"', '--', program], { encoding: 'utf8' });
    assert.equal(result.status, 0, result.stderr);
    await symlink(result.stdout.trim(), path.join(bin, program));
  }
  async function executable(name, body) {
    await writeFile(path.join(bin, name), '#!/bin/sh\n' + body + '\n', { mode: 0o755 });
  }
  await executable('uname', 'case "$1" in -s) echo Linux;; -r) echo 6.18.33-microsoft-standard-WSL2;; *) exit 86;; esac');
  await executable('wslpath', [
    'case "$1" in',
    '  -w|-aw|-wa) test "$2" = "$CX_FIXTURE_ROOT" && printf "%s\\n" "$CX_FIXTURE_WSLPATH" ;;',
    '  -u|-au|-ua) printf "%s\\n" "$CX_FIXTURE_ROOT/unavailable/cmd.exe" ;;',
    '  *) exit 86 ;;',
    'esac',
  ].join('\n'));
  await executable('cmd.exe', [
    'printf "%s\\n" "$PWD" "$@" "$CX_CI_SKIP_BUILD_PAUSE" "$WSLENV" > "$CX_FIXTURE_CMD_TRACE"',
    'exit "$CX_FIXTURE_CMD_RC"',
  ].join('\n'));
  await writeFile(path.join(share, 'build.windows.mjs'),
    "if (process.argv[2] !== '--release') process.exit(87); console.log('fixture:assets');\n");
  await writeFile(path.join(binding, 'package.json'), '{"exports":{"./parseAst":"./parse.mjs"}}');
  await writeFile(path.join(binding, 'parse.mjs'), 'export {};\n');

  const { WSL_DISTRO_NAME, WSL_INTEROP, WSLENV, ...linuxEnv } = process.env;
  async function run(args, overrides = {}) {
    await rm(cmdTrace, { force: true });
    const result = spawnSync('bash', ['./build-windows.sh', ...args], {
      cwd: native, encoding: 'utf8', timeout: 15000, env: {
        ...linuxEnv, PATH: bin, WSL_DISTRO_NAME: 'FixtureWSL', WSLENV: 'FIXTURE_PRESERVED/u',
        CX_FIXTURE_ROOT: root, CX_FIXTURE_CMD_TRACE: cmdTrace,
        CX_FIXTURE_CMD_RC: '0', CX_FIXTURE_WSLPATH: 'C:\\fixture root',
        ...overrides,
      },
    });
    assert.ifError(result.error);
    return { status: result.status, output: `${result.stdout}\n${result.stderr}` };
  }

  async function assertDelegated(args, command, expectedStatus = 0, overrides = {}) {
    const result = await run(args, { CX_FIXTURE_CMD_RC: String(expectedStatus), ...overrides });
    assert.equal(result.status, expectedStatus, result.output);
    assert.doesNotMatch(result.output, /fixture:assets/u, result.output);
    const lines = (await readFile(cmdTrace, 'utf8')).trimEnd().split('\n');
    assert.deepEqual(lines.slice(0, 5), [root, '/d', '/c', command, '1']);
    assert.ok(lines[5].split(':').includes('CX_CI_SKIP_BUILD_PAUSE/w'), lines[5]);
    assert.ok(lines[5].split(':').includes('FIXTURE_PRESERVED/u'), lines[5]);
  }

  const nativeBuild = String.raw`call windows\native-source\build-windows.cmd`;
  await assertDelegated([], `${nativeBuild} < NUL`);
  await assertDelegated(['--skip-tests'], `${nativeBuild} --skip-tests < NUL`, 47);
  await assertDelegated([], `${nativeBuild} < NUL`, 0, { WSL_DISTRO_NAME: '' });

  const assets = await run(['--assets-only'], { CX_FIXTURE_CMD_RC: '86' });
  assert.equal(assets.status, 0, assets.output);
  assert.match(assets.output, /fixture:assets/u);
  await assert.rejects(readFile(cmdTrace, 'utf8'), { code: 'ENOENT' });

  const unc = await run([], { CX_FIXTURE_WSLPATH: String.raw`\\wsl.localhost\FixtureWSL\home\checkout` });
  assert.notEqual(unc.status, 0, unc.output);
  assert.match(unc.output, /盘|drive|UNC/iu);
  assert.doesNotMatch(unc.output, /fixture:assets/u);
  await assert.rejects(readFile(cmdTrace, 'utf8'), { code: 'ENOENT' });

  await rm(path.join(bin, 'cmd.exe'));
  const unavailable = await run([]);
  assert.notEqual(unavailable.status, 0, unavailable.output);
  assert.match(unavailable.output, /cmd\.exe|interop|互操作/iu);
  assert.doesNotMatch(unavailable.output, /fixture:assets/u);
  await assert.rejects(readFile(cmdTrace, 'utf8'), { code: 'ENOENT' });
});
